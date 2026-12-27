// app20/app/replay/replay_index.cpp -- see replay_index.h ([REPLAY-IDX], docs/v35/REPLAY-IDX.md).
#include "app/replay/replay_index.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>

#include "app/lobby_chan.h"
#include "app/replay/replay_format.h"
#include "zstd.h"

namespace blt2::replay {

namespace fs = std::filesystem;

namespace {

constexpr char kMagic[8] = {'B', 'L', 'T', '2', 'R', 'I', 'X', '1'};
constexpr const char* kExt = ".bri";

void put_u32(std::vector<uint8_t>& o, uint32_t v) {
  for (int i = 0; i < 4; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
void put_u64(std::vector<uint8_t>& o, uint64_t v) {
  for (int i = 0; i < 8; ++i) o.push_back(uint8_t(v >> (8 * i)));
}
uint32_t get_u32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint64_t get_u64(const uint8_t* p) { return uint64_t(get_u32(p)) | uint64_t(get_u32(p + 4)) << 32; }

bool hex64(const std::string& s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}
bool engine_ok(const std::string& e) { return e == "interp" || e == "jit"; }
bool tag_ok(const std::string& t) {
  return !t.empty() && t.size() <= 32 &&
         std::all_of(t.begin(), t.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}
bool digits(const std::string& v, size_t maxlen = 20) {
  return !v.empty() && v.size() <= maxlen && std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; });
}

bool read_file(const fs::path& p, std::vector<uint8_t>* out, uint64_t max) {
  std::error_code ec;
  const uintmax_t sz = fs::file_size(p, ec);
  if (ec || sz > max) return false;
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  out->resize(size_t(sz));
  if (sz > 0 && !f.read(reinterpret_cast<char*>(out->data()), std::streamsize(sz))) return false;
  return true;
}

// the most an entry file may be: kIndexMaxBlobs blobs of kMaxChunkBytes compressed, plus the heads
uint64_t max_entry_bytes() { return uint64_t(kIndexMaxBlobs) * (ZSTD_compressBound(size_t(kMaxChunkBytes)) + 64) + kIndexMaxHead + 64; }

}  // namespace

std::vector<uint8_t> index_encode(const IndexKey& k, const IndexIdent& id, const IndexInfo& info,
                                  const std::vector<SeedBlob>& blobs, int level) {
  std::vector<uint8_t> o(kMagic, kMagic + 8);
  put_u32(o, uint32_t(kIndexFileVersion));
  char head[1024];
  const int hl = std::snprintf(head, sizeof head,
                               "content %s\nstatic %s\nclass %s\nengine %s\nepoch %u\nn %u\nround %d\nreplay_size %llu\n",
                               k.content.c_str(), id.static_id.c_str(), id.class_id.c_str(), id.engine.c_str(), k.ds_epoch, k.n,
                               info.round, (unsigned long long)info.replay_size);
  const size_t hlen = hl > 0 ? std::min(size_t(hl), sizeof head - 1) : 0;
  put_u32(o, uint32_t(hlen));
  o.insert(o.end(), head, head + hlen);
  put_u32(o, fmt::crc32(head, hlen));
  put_u32(o, uint32_t(blobs.size()));
  for (const SeedBlob& b : blobs) {
    o.push_back(uint8_t(b.tag.size()));
    o.insert(o.end(), b.tag.begin(), b.tag.end());
    const size_t bound = ZSTD_compressBound(b.bytes.size());
    std::vector<uint8_t> c(bound > 0 ? bound : 1);
    const size_t cl = ZSTD_compress(c.data(), c.size(), b.bytes.data(), b.bytes.size(), level);
    if (ZSTD_isError(cl)) return {};
    put_u64(o, uint64_t(b.bytes.size()));
    put_u64(o, uint64_t(cl));
    put_u32(o, fmt::crc32(b.bytes.data(), b.bytes.size()));
    o.insert(o.end(), c.begin(), c.begin() + std::ptrdiff_t(cl));
  }
  put_u32(o, fmt::crc32(o.data(), o.size()));
  return o;
}

namespace {
// magic, version, the head (its CRC and its keys): shared by index_decode and prune (which reads only the file's start).
// `n` = the bytes available; *after = the offset after the head's CRC.
bool parse_head(const uint8_t* f, size_t n, size_t* after, IndexKey* k, IndexIdent* id, IndexInfo* info, std::string* why) {
  const auto fail = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  if (n < 16) return fail("too short");
  if (std::memcmp(f, kMagic, 8) != 0) return fail("not an index entry");
  if (get_u32(f + 8) != uint32_t(kIndexFileVersion)) return fail("another entry version");
  size_t p = 12;
  const uint32_t hlen = get_u32(f + p);
  p += 4;
  if (hlen == 0 || hlen > kIndexMaxHead || hlen + 4 > n - p) return fail("head length");
  const std::string head(reinterpret_cast<const char*>(f + p), hlen);
  p += hlen;
  if (fmt::crc32(head.data(), head.size()) != get_u32(f + p)) return fail("head crc");
  p += 4;
  std::map<std::string, std::string> kv;
  {
    std::istringstream in(head);
    std::string line;
    while (std::getline(in, line)) {
      const size_t sp = line.find(' ');
      if (sp == std::string::npos || sp == 0) return fail("head syntax");
      const std::string key = line.substr(0, sp);
      if (kv.count(key) != 0) return fail("head key twice");
      kv[key] = line.substr(sp + 1);
    }
  }
  for (const char* req : {"content", "static", "class", "engine", "epoch", "n", "round", "replay_size"})
    if (kv.count(req) == 0) return fail("head key missing");
  if (!hex64(kv["content"]) || !hex64(kv["static"]) || !hex64(kv["class"]) || !engine_ok(kv["engine"])) return fail("head value");
  if (!digits(kv["epoch"], 10) || !digits(kv["n"], 10) || !digits(kv["round"], 4) || !digits(kv["replay_size"])) return fail("head number");
  const unsigned long long ep = std::strtoull(kv["epoch"].c_str(), nullptr, 10), nn = std::strtoull(kv["n"].c_str(), nullptr, 10);
  if (ep > 0xFFFFFFFFull || nn > 0xFFFFFFFFull) return fail("head number");
  if (k) {
    k->content = kv["content"];
    k->ds_epoch = uint32_t(ep);
    k->n = uint32_t(nn);
  }
  if (id) {
    id->static_id = kv["static"];
    id->class_id = kv["class"];
    id->engine = kv["engine"];
  }
  if (info) {
    info->round = int(std::strtol(kv["round"].c_str(), nullptr, 10));
    info->replay_size = std::strtoull(kv["replay_size"].c_str(), nullptr, 10);
  }
  *after = p;
  return true;
}
}  // namespace

bool index_decode(const std::vector<uint8_t>& f, IndexKey* k, IndexIdent* id, IndexInfo* info, std::vector<SeedBlob>* blobs,
                  std::string* why) {
  const auto fail = [&](const char* w) {
    if (why) *why = w;
    return false;
  };
  if (f.size() < 8 + 4 + 4 + 4 + 4 + 4) return fail("too short");
  if (std::memcmp(f.data(), kMagic, 8) != 0) return fail("not an index entry");
  // the whole-file CRC first: a flipped or cut byte anywhere is found before anything is decompressed
  if (fmt::crc32(f.data(), f.size() - 4) != get_u32(f.data() + f.size() - 4)) return fail("file crc");
  const size_t end = f.size() - 4;
  size_t p = 0;
  if (!parse_head(f.data(), end, &p, k, id, info, why)) return false;
  if (p + 4 > end) return fail("blob count");
  const uint32_t nb = get_u32(f.data() + p);
  p += 4;
  if (nb == 0 || nb > kIndexMaxBlobs) return fail("blob count");
  if (blobs) blobs->clear();
  ZSTD_DCtx* dctx = blobs ? ZSTD_createDCtx() : nullptr;
  struct Free {
    ZSTD_DCtx* d;
    ~Free() {
      if (d) ZSTD_freeDCtx(d);
    }
  } fr{dctx};
  for (uint32_t i = 0; i < nb; ++i) {
    if (p + 1 > end) return fail("blob head");
    const size_t tl = f[p++];
    if (p + tl + 8 + 8 + 4 > end) return fail("blob head");
    SeedBlob b;
    b.tag.assign(reinterpret_cast<const char*>(f.data() + p), tl);
    p += tl;
    if (!tag_ok(b.tag)) return fail("blob tag");
    const uint64_t raw = get_u64(f.data() + p), comp = get_u64(f.data() + p + 8);
    const uint32_t crc = get_u32(f.data() + p + 16);
    p += 20;
    if (raw > kMaxChunkBytes || comp == 0 || comp > ZSTD_compressBound(size_t(kMaxChunkBytes)) || comp > end - p) return fail("blob length");
    const uint8_t* c = f.data() + p;
    p += size_t(comp);
    if (!blobs) continue;
    if (ZSTD_findFrameCompressedSize(c, size_t(comp)) != size_t(comp)) return fail("blob frame");
    const unsigned long long cs = ZSTD_getFrameContentSize(c, size_t(comp));
    if (cs == ZSTD_CONTENTSIZE_UNKNOWN || cs == ZSTD_CONTENTSIZE_ERROR || cs != raw) return fail("blob frame size");
    b.bytes.resize(size_t(raw) > 0 ? size_t(raw) : 1);
    const size_t d = ZSTD_decompressDCtx(dctx, b.bytes.data(), b.bytes.size(), c, size_t(comp));
    if (ZSTD_isError(d) || d != raw) return fail("blob data");
    b.bytes.resize(size_t(raw));
    if (fmt::crc32(b.bytes.data(), b.bytes.size()) != crc) return fail("blob crc");
    blobs->push_back(std::move(b));
  }
  if (p != end) return fail("trailing bytes");
  return true;
}

std::string replay_content_id(const std::string& path) {
  std::vector<uint8_t> b;
  if (!read_file(fs::u8path(path), &b, kIndexMaxReplayBytes) || b.empty()) return {};
  const app::lchan::Key32 h = app::lchan::sha256(std::string(b.begin(), b.end()));
  static const char* kHex = "0123456789abcdef";
  std::string s;
  s.reserve(64);
  for (uint8_t x : h) {
    s.push_back(kHex[x >> 4]);
    s.push_back(kHex[x & 15]);
  }
  return s;
}

// ───────────────────────────────────────────── the store ─────────────────────────────────────────────

struct RoundIndex::Pending {
  IndexKey key;
  IndexIdent id;
  IndexInfo info;
  std::vector<SeedBlob> blobs;
  std::string path;
};

RoundIndex::RoundIndex(std::string dir, uint64_t cap_bytes) : dir_(std::move(dir)), cap_(cap_bytes) {
  th_ = std::thread([this] { worker(); });
}

RoundIndex::~RoundIndex() {
  {
    std::lock_guard<std::mutex> l(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  if (th_.joinable()) th_.join();
}

std::string RoundIndex::path_for(const IndexKey& k, const std::string& engine) const {
  return (fs::u8path(dir_) / (k.content + "_" + std::to_string(k.ds_epoch) + "_" + std::to_string(k.n) + "_" + engine + kExt)).u8string();
}

bool RoundIndex::has(const IndexKey& k, const IndexIdent& id) const {
  if (!hex64(k.content) || !engine_ok(id.engine)) return false;
  const std::string p = path_for(k, id.engine);
  {
    std::lock_guard<std::mutex> l(mu_);
    if (in_flight_.count(p) != 0) return true;
  }
  std::error_code ec;
  return fs::is_regular_file(fs::u8path(p), ec);
}

bool RoundIndex::load(const IndexKey& k, const IndexIdent& id, std::vector<SeedBlob>* blobs, std::string* why) {
  blobs->clear();
  if (!hex64(k.content) || !engine_ok(id.engine)) {
    if (why) *why = "no key";
    return false;
  }
  const std::string p = path_for(k, id.engine);
  {
    std::lock_guard<std::mutex> l(mu_);
    if (in_flight_.count(p) != 0) {   // still being written: as if missing (the next press finds it)
      if (why) *why = "missing";
      return false;
    }
  }
  const fs::path fp = fs::u8path(p);
  std::error_code ec;
  if (!fs::is_regular_file(fp, ec)) {
    if (why) *why = "missing";
    return false;
  }
  std::vector<uint8_t> f;
  IndexKey fk;
  IndexIdent fid;
  IndexInfo finfo;
  std::string w;
  bool ok = read_file(fp, &f, max_entry_bytes());
  if (!ok) w = "unreadable";
  else ok = index_decode(f, &fk, &fid, &finfo, blobs, &w);
  if (ok && (fk.content != k.content || fk.ds_epoch != k.ds_epoch || fk.n != k.n)) {
    ok = false;
    w = "another replay or round";
  }
  if (ok && (fid.static_id != id.static_id || fid.class_id != id.class_id || fid.engine != id.engine)) {
    ok = false;
    w = "another build, BIOS or engine";
  }
  std::lock_guard<std::mutex> l(mu_);
  ++st_.loads;
  if (!ok) {
    blobs->clear();
    ++st_.load_bad;
    fs::remove(fp, ec);   // a bad entry never comes back: the next playback stores a good one
    if (why) *why = w;
    return false;
  }
  fs::last_write_time(fp, fs::file_time_type::clock::now(), ec);   // least recently used goes first
  return true;
}

bool RoundIndex::store(const IndexKey& k, const IndexIdent& id, const IndexInfo& info, std::vector<SeedBlob> blobs) {
  if (!hex64(k.content) || !engine_ok(id.engine) || !hex64(id.static_id) || !hex64(id.class_id)) return false;
  auto pd = std::make_unique<Pending>();
  pd->key = k;
  pd->id = id;
  pd->info = info;
  pd->blobs = std::move(blobs);
  pd->path = path_for(k, id.engine);
  {
    std::lock_guard<std::mutex> l(mu_);
    if (in_flight_.count(pd->path) != 0) return false;
    if (q_.size() >= 2) {   // at most two 19 MiB states wait in memory; the round is stored on a later playback
      ++st_.store_dropped;
      return false;
    }
    in_flight_.insert(pd->path);
    q_.push_back(std::move(pd));
  }
  cv_.notify_all();
  return true;
}

void RoundIndex::worker() {
  for (;;) {
    std::unique_ptr<Pending> pd;
    {
      std::unique_lock<std::mutex> l(mu_);
      cv_.wait(l, [this] { return stop_ || !q_.empty(); });
      if (q_.empty()) return;   // stop_ and nothing left
      pd = std::move(q_.front());
      q_.pop_front();
    }
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t raw = 0;
    for (const SeedBlob& b : pd->blobs) raw += b.bytes.size();
    const std::vector<uint8_t> bytes = index_encode(pd->key, pd->id, pd->info, pd->blobs, fmt::kLevelSeed);
    pd->blobs.clear();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    bool ok = !bytes.empty();
    std::error_code ec;
    const fs::path fp = fs::u8path(pd->path), tmp = fs::u8path(pd->path + ".tmp");
    if (ok) {
      fs::create_directories(fs::u8path(dir_), ec);
      std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
      ok = bool(o) && bool(o.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())));
      o.close();
      ok = ok && !o.fail();
      if (ok) {
        fs::rename(tmp, fp, ec);
        ok = !ec;
      }
      if (!ok) fs::remove(tmp, ec);
    }
    {
      std::lock_guard<std::mutex> l(mu_);
      in_flight_.erase(pd->path);
      if (ok) {
        ++st_.stored;
        st_.last_entry_bytes = bytes.size();
        st_.last_raw_bytes = raw;
        st_.last_compress_ms = ms;
      } else {
        ++st_.store_failed;
      }
    }
    if (ok) prune_to_cap();
  }
}

void RoundIndex::flush() {
  for (;;) {
    {
      std::lock_guard<std::mutex> l(mu_);
      if (q_.empty() && in_flight_.empty()) return;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
}

void RoundIndex::drop(const IndexKey& k, const std::string& engine) {
  if (!hex64(k.content) || !engine_ok(engine)) return;
  std::error_code ec;
  fs::remove(fs::u8path(path_for(k, engine)), ec);
}

namespace {
struct EntryFile {
  fs::path path;
  std::string name;
  uint64_t size = 0;
  fs::file_time_type t;
};
// the .bri files of the folder (and stale .tmp files of a write that never finished: older than a minute)
std::vector<EntryFile> entries_in(const std::string& dir, std::vector<fs::path>* stale_tmp) {
  std::vector<EntryFile> v;
  std::error_code ec;
  const fs::path d = fs::u8path(dir);
  if (!fs::is_directory(d, ec)) return v;
  for (fs::directory_iterator it(d, ec), e; !ec && it != e; it.increment(ec)) {
    if (!it->is_regular_file(ec)) continue;
    const std::string n = it->path().filename().u8string();
    if (n.size() > 8 && n.compare(n.size() - 8, 8, ".bri.tmp") == 0) {
      const auto t = fs::last_write_time(it->path(), ec);
      if (stale_tmp && !ec && t < fs::file_time_type::clock::now() - std::chrono::minutes(1)) stale_tmp->push_back(it->path());
      continue;
    }
    if (n.size() <= 4 || n.compare(n.size() - 4, 4, kExt) != 0) continue;
    EntryFile f;
    f.path = it->path();
    f.name = n;
    f.size = uint64_t(it->file_size(ec));
    f.t = fs::last_write_time(it->path(), ec);
    v.push_back(std::move(f));
  }
  return v;
}
}  // namespace

int RoundIndex::drop_content(const std::string& content) {
  if (!hex64(content)) return 0;
  int n = 0;
  std::error_code ec;
  for (const EntryFile& f : entries_in(dir_, nullptr))
    if (f.name.compare(0, 65, content + "_") == 0 && fs::remove(f.path, ec)) ++n;
  return n;
}

uint64_t RoundIndex::total_bytes() const {
  uint64_t t = 0;
  for (const EntryFile& f : entries_in(dir_, nullptr)) t += f.size;
  return t;
}

int RoundIndex::prune_to_cap() {
  std::vector<fs::path> stale;
  std::vector<EntryFile> v = entries_in(dir_, &stale);
  int n = 0;
  std::error_code ec;
  for (const fs::path& p : stale)
    if (fs::remove(p, ec)) ++n;
  uint64_t total = 0;
  for (const EntryFile& f : v) total += f.size;
  std::sort(v.begin(), v.end(), [](const EntryFile& a, const EntryFile& b) { return a.t < b.t; });   // oldest use first
  for (const EntryFile& f : v) {
    if (total <= cap_) break;
    if (fs::remove(f.path, ec)) ++n;
    total -= std::min(total, f.size);
  }
  std::lock_guard<std::mutex> l(mu_);
  st_.pruned += uint64_t(n);
  return n;
}

int RoundIndex::prune(const std::vector<uint64_t>& replay_sizes) {
  const std::set<uint64_t> sizes(replay_sizes.begin(), replay_sizes.end());
  int n = 0;
  std::error_code ec;
  for (const EntryFile& f : entries_in(dir_, nullptr)) {
    // the head is at the start of the file: read just that (no state is read or decompressed)
    std::vector<uint8_t> b(16 + kIndexMaxHead + 4);
    bool keep = false;
    {
      std::ifstream in(f.path, std::ios::binary);
      in.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
      const size_t got = in ? b.size() : size_t(std::max<std::streamsize>(0, in.gcount()));
      IndexInfo info;
      size_t after = 0;
      keep = parse_head(b.data(), got, &after, nullptr, nullptr, &info, nullptr) && sizes.count(info.replay_size) != 0;
    }
    if (!keep && fs::remove(f.path, ec)) ++n;
  }
  {
    std::lock_guard<std::mutex> l(mu_);
    st_.pruned += uint64_t(n);
  }
  return n + prune_to_cap();
}

RoundIndex::Stats RoundIndex::stats() const {
  std::lock_guard<std::mutex> l(mu_);
  return st_;
}

}  // namespace blt2::replay
