// app20/lansrv/src/replay_points.cpp -- see replay_points.h (net/blt2-net/src/replay_points.rs and relay_b5.rs's point policy,
// function for function; comments that explain a decision are the Rust module's).
#include "replay_points.h"

#include <cstring>
#include <filesystem>
#include <system_error>

#if !defined(_WIN32) && !defined(__SWITCH__)
#include <unistd.h>
#endif

#include "seed_wire.h"

namespace lansrv::rpnt {

namespace fs = std::filesystem;

namespace {

uint16_t u16_at(const uint8_t* b) { return uint16_t(b[0] | (b[1] << 8)); }
uint32_t u32_at(const uint8_t* b) {
  return uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24);
}
void put32(uint8_t* b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b[i] = static_cast<uint8_t>(v >> (8 * i));
}
Id sha(const uint8_t* b, size_t n) {
  Id o{};
  wmnet::sha256(b, n, o.data());
  return o;
}

std::array<uint8_t, HEAD> head_bytes(uint32_t ds_epoch) {
  std::array<uint8_t, HEAD> h{};
  std::memcpy(h.data(), MAGIC, 8);
  h[8] = static_cast<uint8_t>(VERSION);
  h[9] = static_cast<uint8_t>(VERSION >> 8);
  put32(h.data() + 12, ds_epoch);
  return h;
}

std::array<uint8_t, RECORD> record_head(size_t i, uint32_t n, uint8_t kind, uint32_t base, const std::vector<uint8_t>& c) {
  std::array<uint8_t, RECORD> r{};
  std::memcpy(r.data(), RECORD_MAGIC, 4);
  put32(r.data() + 4, n);
  r[8] = kind;
  put32(r.data() + 12, base);
  put32(r.data() + 16, static_cast<uint32_t>(c.size()));
  put32(r.data() + 20, static_cast<uint32_t>(i));
  const Id s = sha(c.data(), c.size());
  std::memcpy(r.data() + 28, s.data(), 32);
  return r;
}

void set_why(const char** why, const char* w) {
  if (why) *why = w;
}

}  // namespace

Id state_sha(const std::vector<uint8_t>& b) {
  Id o{};
  if (b.size() >= seed::BOX_STATE_SHA + 32) std::memcpy(o.data(), b.data() + seed::BOX_STATE_SHA, 32);
  return o;
}

Id base_sha(const std::vector<uint8_t>& b) {
  Id o{};
  if (b.size() >= seed::BOX_BASE_SHA + 32) std::memcpy(o.data(), b.data() + seed::BOX_BASE_SHA, 32);
  return o;
}

std::optional<BoxInfo> check_box(uint32_t ds_epoch, uint32_t n, const std::vector<uint8_t>& b, const char** why) {
  if (b.size() < seed::SEED_BOX_HEAD || b.size() > POINT_MAX) return set_why(why, "size"), std::nullopt;
  const auto h = seed::box_head(b);
  if (!h) return set_why(why, "magic"), std::nullopt;
  if (h->version != 1) return set_why(why, "version"), std::nullopt;
  if (h->point != seed::point::R) return set_why(why, "not a round start"), std::nullopt;
  if (h->epoch != ds_epoch || h->n != n) return set_why(why, "key"), std::nullopt;
  if (size_t(h->total) != b.size()) return set_why(why, "total"), std::nullopt;
  BoxInfo out;
  if (h->kind == KIND_FULL) {
    if (h->base_epoch != 0 || h->base_n != 0) return set_why(why, "full with a base"), std::nullopt;
    out.kind = KIND_FULL;
    return out;
  }
  if (h->kind == KIND_DELTA) {
    if (h->base_epoch != ds_epoch || h->base_n >= n) return set_why(why, "delta base"), std::nullopt;
    out.kind = KIND_DELTA;
    out.base = std::make_pair(h->base_epoch, h->base_n);
    return out;
  }
  return set_why(why, "kind"), std::nullopt;
}

// ------------------------------------------------------------------ the strict reader (replay_points.rs read_records / parse)

namespace {

// the head and the whole records up to `end`; *stop = why the records stopped before `end` (empty: they did not)
bool read_records(const std::vector<uint8_t>& b, size_t end, Points* p, std::string* stop, std::string* why) {
  if (b.size() < HEAD || std::memcmp(b.data(), MAGIC, 8) != 0) return *why = "magic", false;
  if (u16_at(b.data() + 8) != VERSION) return *why = "version", false;
  if (u16_at(b.data() + 10) != 0) return *why = "reserved", false;
  p->ds_epoch = u32_at(b.data() + 12);
  std::vector<std::pair<uint32_t, Id>> chain;
  size_t at = HEAD;
  while (at < end) {
    const size_t i = p->entries.size();
    auto fail = [&](const std::string& w) {
      *stop = w + " (record " + std::to_string(i) + ")";
      return false;
    };
    bool ok = true;
    Entry e;
    do {
      if (i >= POINTS_MAX) { ok = fail("too many"); break; }
      if (at + RECORD > end) { ok = fail("torn record"); break; }
      const uint8_t* r = b.data() + at;
      if (std::memcmp(r, RECORD_MAGIC, 4) != 0) { ok = fail("record magic"); break; }
      const uint32_t n = u32_at(r + 4);
      const uint8_t kind = r[8];
      if (r[9] != 0 || u16_at(r + 10) != 0 || u32_at(r + 24) != 0 || u32_at(r + 60) != 0) { ok = fail("record reserved"); break; }
      if (size_t(u32_at(r + 20)) != i) { ok = fail("record index"); break; }
      const uint32_t base = u32_at(r + 12);
      const size_t len = u32_at(r + 16);
      if (len < seed::SEED_BOX_HEAD || len > POINT_MAX) { ok = fail("record length"); break; }
      const size_t offset = at + RECORD;
      if (offset + len > end) { ok = fail("torn container"); break; }
      if (uint64_t(offset + len) > MATCH_MAX) { ok = fail("too large"); break; }
      const std::vector<uint8_t> c(b.begin() + static_cast<long>(offset), b.begin() + static_cast<long>(offset + len));
      Id s{};
      std::memcpy(s.data(), r + 28, 32);
      if (sha(c.data(), c.size()) != s) { ok = fail("sha"); break; }
      const char* cw = nullptr;
      const auto info = check_box(p->ds_epoch, n, c, &cw);
      if (!info) { ok = fail(cw ? cw : "container"); break; }
      if (info->kind != kind) { ok = fail("record kind"); break; }
      if (!p->entries.empty() && p->entries.back().n >= n) { ok = fail("order"); break; }
      std::optional<size_t> bix;
      if (!info->base && base == NO_BASE) {
        bix.reset();
      } else if (info->base && size_t(base) < i) {
        const Id bs = base_sha(c);
        std::optional<size_t> found;
        for (size_t k = chain.size(); k-- > 0;)
          if (chain[k].first == info->base->second && chain[k].second == bs) {
            found = k;
            break;
          }
        if (found != std::optional<size_t>(base)) { ok = fail("base"); break; }
        bix = base;
      } else {
        ok = fail("base");
        break;
      }
      e.ds_epoch = p->ds_epoch;
      e.n = n;
      e.kind = kind;
      e.base = bix;
      e.offset = offset;
      e.len = len;
      e.sha256 = s;
      chain.emplace_back(n, state_sha(c));
    } while (false);
    if (!ok) break;
    at = e.offset + e.len;
    p->entries.push_back(e);
  }
  p->body = at;
  return true;
}

}  // namespace

std::optional<Points> parse(const std::vector<uint8_t>& b, std::string* why) {
  std::string w, stop;
  auto bad = [&](const std::string& x) -> std::optional<Points> {
    if (why) *why = x;
    return std::nullopt;
  };
  if (uint64_t(b.size()) > MATCH_MAX) return bad("too large");
  if (b.size() < HEAD + TRAILER) return bad("short");
  const size_t body = b.size() - TRAILER;
  const uint8_t* t = b.data() + body;
  if (std::memcmp(t, TRAILER_MAGIC, 8) != 0 || u32_at(t + 12) != 0) return bad("trailer");
  if (sha(b.data(), b.size() - 32) != [&] { Id x{}; std::memcpy(x.data(), t + 48, 32); return x; }()) return bad("trailer sha");
  Points p;
  if (!read_records(b, body, &p, &stop, &w)) return bad(w);
  if (!stop.empty()) return bad(stop);
  if (p.body != body) return bad("length");
  if (p.entries.empty()) return bad("empty");
  if (size_t(u32_at(t + 8)) != p.entries.size()) return bad("count");
  Id id{};
  std::memcpy(id.data(), t + 16, 32);
  p.match_id = id;
  return p;
}

std::optional<Trailer> read_trailer(const std::string& path) {
  std::FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return std::nullopt;
  std::optional<Trailer> res;
  do {
    if (std::fseek(f, 0, SEEK_END) != 0) break;
    const long len = std::ftell(f);
    if (len < 0 || uint64_t(len) < uint64_t(HEAD + RECORD + seed::SEED_BOX_HEAD + TRAILER) || uint64_t(len) > MATCH_MAX) break;
    uint8_t h[HEAD];
    if (std::fseek(f, 0, SEEK_SET) != 0 || std::fread(h, 1, HEAD, f) != HEAD) break;
    if (std::memcmp(h, MAGIC, 8) != 0 || u16_at(h + 8) != VERSION) break;
    uint8_t t[TRAILER];
    if (std::fseek(f, len - static_cast<long>(TRAILER), SEEK_SET) != 0 || std::fread(t, 1, TRAILER, f) != TRAILER) break;
    if (std::memcmp(t, TRAILER_MAGIC, 8) != 0 || u32_at(t + 12) != 0 || u32_at(t + 8) == 0) break;
    Trailer tr;
    tr.count = u32_at(t + 8);
    std::memcpy(tr.match_id.data(), t + 16, 32);
    std::memcpy(tr.sha256.data(), t + 48, 32);
    tr.len = static_cast<uint64_t>(len);
    res = tr;
  } while (false);
  std::fclose(f);
  return res;
}

// ------------------------------------------------------------------ the stream (replay_points.rs Stream)

std::unique_ptr<Stream> Stream::create(const std::string& path, uint32_t ds_epoch) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) return nullptr;
  std::unique_ptr<Stream> s(new Stream());
  s->path_ = path;
  s->f_ = f;
  s->ds_epoch_ = ds_epoch;
  const auto h = head_bytes(ds_epoch);
  if (!s->put(h.data(), h.size())) {
    s->abort();
    return nullptr;
  }
  s->hash_.update(h.data(), h.size());
  s->bytes_ = HEAD;
  return s;
}

std::unique_ptr<Stream> Stream::memory(uint32_t ds_epoch) {
  std::unique_ptr<Stream> s(new Stream());
  s->mem_ = new std::vector<uint8_t>();
  s->ds_epoch_ = ds_epoch;
  const auto h = head_bytes(ds_epoch);
  s->put(h.data(), h.size());
  s->hash_.update(h.data(), h.size());
  s->bytes_ = HEAD;
  return s;
}

Stream::~Stream() {
  if (f_) std::fclose(f_);
  delete mem_;
}

bool Stream::put(const uint8_t* b, size_t n) {
  if (mem_) {
    mem_->insert(mem_->end(), b, b + n);
    return true;
  }
  return f_ && std::fwrite(b, 1, n, f_) == n;
}

std::optional<std::pair<uint32_t, Id>> Stream::last() const {
  if (keys_.empty()) return std::nullopt;
  return keys_.back();
}

std::optional<size_t> Stream::base_of(uint32_t base_n, const Id& s) const {
  for (size_t k = keys_.size(); k-- > 0;)
    if (keys_[k].first == base_n && keys_[k].second == s) return k;
  return std::nullopt;
}

Skip Stream::append(const PointBox& p) {
  if (broken_) return Skip::Io;
  if (!p.data) return Skip::Container;
  const std::vector<uint8_t>& c = *p.data;
  const size_t i = keys_.size();
  const auto info = check_box(p.ds_epoch, p.n, c);
  if (!info) return Skip::Container;
  if (p.ds_epoch != ds_epoch_ || (!keys_.empty() && keys_.back().first >= p.n)) return Skip::Order;
  uint32_t base = NO_BASE;
  if (info->base) {
    const auto ix = base_of(info->base->second, base_sha(c));
    if (!ix) return Skip::NoBase;
    base = static_cast<uint32_t>(*ix);
  }
  const uint64_t add = RECORD + c.size();
  if (i >= POINTS_MAX || bytes_ + add + TRAILER > MATCH_MAX) return Skip::Full;
  const auto r = record_head(i, p.n, info->kind, base, c);
  if (!put(r.data(), r.size()) || !put(c.data(), c.size())) {
    broken_ = true;
    return Skip::Io;
  }
  hash_.update(r.data(), r.size());
  hash_.update(c.data(), c.size());
  bytes_ += add;
  keys_.emplace_back(p.n, state_sha(c));
  return Skip::None;
}

namespace {
std::array<uint8_t, TRAILER - 32> trailer_head(size_t count, const Id& match_id) {
  std::array<uint8_t, TRAILER - 32> t{};
  std::memcpy(t.data(), TRAILER_MAGIC, 8);
  put32(t.data() + 8, static_cast<uint32_t>(count));
  std::memcpy(t.data() + 16, match_id.data(), 32);
  return t;
}
}  // namespace

std::optional<std::pair<uint64_t, Id>> Stream::finish(const Id& match_id, const std::string& dest,
                                                      int (*rename_fn)(const char*, const char*)) {
  bool ok = !broken_ && !keys_.empty() && f_ != nullptr;
  Id h{};
  if (ok) {
    const auto t = trailer_head(keys_.size(), match_id);
    hash_.update(t.data(), t.size());
    hash_.final(h.data());
    ok = put(t.data(), t.size()) && put(h.data(), h.size());
    ok = std::fflush(f_) == 0 && ok;
#if !defined(_WIN32) && !defined(__SWITCH__)
    ok = ok && fsync(fileno(f_)) == 0;
#endif
    ok = (std::fclose(f_) == 0) && ok;
    f_ = nullptr;
  }
  std::error_code ign;
  if (ok) {
#if defined(_WIN32)
    fs::remove(fs::u8path(dest), ign);   // std::rename does not replace on Windows
#endif
    auto rn = rename_fn ? rename_fn : &std::rename;
    ok = rn(path_.c_str(), dest.c_str()) == 0;
    if (!ok && fs::exists(fs::u8path(dest), ign)) {   // the Switch's fsdev: never onto an existing file
      fs::remove(fs::u8path(dest), ign);
      ok = rn(path_.c_str(), dest.c_str()) == 0;
    }
  }
  if (!ok) {
    abort();
    return std::nullopt;
  }
  return std::make_pair(bytes_ + TRAILER, h);
}

std::optional<std::vector<uint8_t>> Stream::finish_memory(const Id& match_id) {
  if (!mem_ || broken_ || keys_.empty()) return std::nullopt;
  const auto t = trailer_head(keys_.size(), match_id);
  hash_.update(t.data(), t.size());
  Id h{};
  hash_.final(h.data());
  put(t.data(), t.size());
  put(h.data(), h.size());
  std::vector<uint8_t> out = std::move(*mem_);
  mem_->clear();
  broken_ = true;   // finished: nothing more goes in
  return out;
}

void Stream::abort() {
  if (f_) {
    std::fclose(f_);
    f_ = nullptr;
  }
  if (!path_.empty()) {
    std::error_code ign;
    fs::remove(fs::u8path(path_), ign);
  }
  broken_ = true;
}

std::optional<std::vector<uint8_t>> build(const Id& match_id, const std::vector<PointBox>& pts, size_t* dropped) {
  if (dropped) *dropped = 0;
  if (pts.empty()) return std::nullopt;
  auto s = Stream::memory(pts.front().ds_epoch);
  for (const auto& p : pts)
    if (s->append(p) != Skip::None && dropped) ++*dropped;
  return s->finish_memory(match_id);
}

// ------------------------------------------------------------------ the relay's point policy (relay_b5.rs)

std::optional<std::pair<uint32_t, uint32_t>> Track::pending_key() const {
  if (!pending_) return std::nullopt;
  return std::make_pair(pending_->ds_epoch, pending_->n);
}

bool Track::point_emit(const PointBox& p, bool full, const Emit& emit, uint64_t* sent, uint64_t* dropped) {
  const uint64_t add = RECORD + (p.data ? p.data->size() : 0);
  if (count_ >= POINTS_MAX || bytes_ + add + TRAILER > MATCH_MAX || (last_ && last_->first >= p.n)) {
    ++*dropped;
    return false;
  }
  last_ = std::make_pair(p.n, state_sha(*p.data));
  since_full_ = full ? 0 : since_full_ + 1;
  ++count_;
  bytes_ += add;
  ++*sent;
  // the writer may refuse it (its queue is full): the stream lacks it, so the next point must be a full one (the Rust relay
  // learns it from its loop, replay_point_lost; the point still counts as handed over there, as here)
  if (emit && !emit(p)) lost(dropped);
  return true;
}

void Track::round_start(uint32_t n, const Bytes& data, const Emit& emit, uint64_t* sent, uint64_t* dropped) {
  if ((last_ && last_->first >= n) || (pending_ && pending_->n > n)) {
    ++*dropped;
    return;
  }
  std::optional<PointBox> older;
  if (pending_ && pending_->n < n) older = std::move(pending_);
  pending_.reset();
  const bool first = !last_ && !older;
  PointBox r{epoch_, n, data};
  if (older) point_emit(*older, true, emit, sent, dropped);
  if (first) {
    point_emit(r, true, emit, sent, dropped);
  } else {
    pending_ = std::move(r);
  }
}

bool Track::replay_point(uint32_t ds_epoch, uint32_t n, const Bytes& data, const Emit& emit, uint64_t* sent, uint64_t* dropped) {
  bool base_ok = false;
  if (epoch_ == ds_epoch && data && last_) {
    if (const auto h = seed::box_head(*data)) base_ok = h->base_n == last_->first && base_sha(*data) == last_->second;
  }
  // 3.7 R-TEKRAR (H-376): only the replay point of the round start that waits (same key); a P without its R is dropped
  if (!base_ok || !(pending_ && pending_->n == n)) {
    ++*dropped;
    return false;
  }
  PointBox r = std::move(*pending_);
  pending_.reset();
  const bool due = since_full_ + 1 >= FULL_EVERY;
  if (due) return point_emit(r, true, emit, sent, dropped);
  return point_emit(PointBox{ds_epoch, n, data}, false, emit, sent, dropped);
}

bool Track::close(std::optional<uint32_t> ds_epoch, const Emit& emit, uint64_t* sent, uint64_t* dropped) {
  const bool take = ds_epoch == std::optional<uint32_t>(epoch_);
  if (take && pending_) {
    PointBox p = std::move(*pending_);
    pending_.reset();
    point_emit(p, true, emit, sent, dropped);
  }
  return take && count_ > 0;
}

}  // namespace lansrv::rpnt
