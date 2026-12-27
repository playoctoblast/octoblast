// app20/lansrv/src/replay_rec.cpp -- see replay_rec.h (net/blt2-net/src/replay_store.rs, function for function where the
// LAN host's folder needs it).
#include "replay_rec.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <tuple>

#if !defined(_WIN32) && !defined(__SWITCH__)
#include <unistd.h>
#endif
#if defined(__SWITCH__)
#include <switch.h>   // 3.7 Y-CILA PP-3: the writer's libnx thread
#elif defined(__ORBIS__) || defined(__PROSPERO__)
#include <pthread.h>  // 3.7 Y-CILA PP-3: the writer's pthread with an explicit stack
#endif

#include "app/json.h"
#include "lobby.h"   // clean_name (lobby.rs)
#include "splr_dec.h"
#include "wm_net_crypto.h"

namespace lansrv::b5 {

namespace fs = std::filesystem;
using spect::Item;
using spect::SpecAssoc;

namespace {

constexpr const char* ENGINE_NAMES[3] = {"jit-a64", "interp", "jit-x64"};   // proto/lobby.rs ENGINES

Id sha_final(wmnet::Sha256& h) {
  Id o{};
  h.final(o.data());
  return o;
}

bool id_valid(const std::string& s) {
  if (s.size() != 64) return false;
  for (char c : s)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  return true;
}

std::optional<Id> id_of(const std::string& s) {
  if (!id_valid(s)) return std::nullopt;
  Id id{};
  for (size_t i = 0; i < 32; ++i) {
    auto nib = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    id[i] = static_cast<uint8_t>(nib(s[2 * i]) << 4 | nib(s[2 * i + 1]));
  }
  return id;
}

// String::from_utf16_lossy: unpaired surrogates become U+FFFD
std::string from_utf16_lossy(const std::vector<uint16_t>& u) {
  std::string out;
  auto put = [&](uint32_t cp) {
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  };
  for (size_t i = 0; i < u.size(); ++i) {
    const uint16_t c = u[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < u.size() && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
      put(0x10000 + ((uint32_t(c) - 0xD800) << 10) + (uint32_t(u[i + 1]) - 0xDC00));
      ++i;
    } else if (c >= 0xD800 && c <= 0xDFFF) {
      put(0xFFFD);
    } else {
      put(c);
    }
  }
  return out;
}

// The k-th record of the file (k = 0: SPEC_OPEN) as it is stored: (record type, body) (replay_store.rs stored_record)
std::pair<uint8_t, std::vector<uint8_t>> stored_record(const Capture& cap, size_t k, uint32_t last_n) {
  if (k == 0) {
    spect::SpecOpen o = cap.open;
    o.first_n = 0;
    o.live_n = last_n;
    o.spec_flags = 0;
    return {spect::srt::SPEC_OPEN, spect::open_body(o)};
  }
  const Item& it = cap.items[k - 1];
  switch (it.k) {
    case Item::K::Batch:
      return {spect::srt::SPEC_SETS, spect::sets_body(cap.open.ds_epoch, it.first_n, it.count, it.flags, cap.open.codec, it.t_us,
                                                      last_n, it.data)};
    case Item::K::Setup: {
      std::vector<uint8_t> b = it.data;
      sanitize_setup(&b);
      return {spect::srt::SPEC_SETUP, spect::setup_body(cap.open.ds_epoch, it.at_n, b)};
    }
    case Item::K::Assoc: {
      SpecAssoc a = it.assoc;
      sanitize_assoc(&a);
      return {spect::srt::SPEC_ASSOC, spect::assoc_body(a)};
    }
    case Item::K::Event:
      break;
  }
  return {spect::srt::SPEC_EVENT, spect::event_body(it.event)};
}

void le16(std::vector<uint8_t>* o, uint16_t v) {
  o->push_back(static_cast<uint8_t>(v));
  o->push_back(static_cast<uint8_t>(v >> 8));
}

// The walk (replay_store.rs SetWalk): SPLR decoded record by record, consecutive from 0, the session's epoch and
// data_len, the slot rules; SHA-256 of every set, of the id window and of a prefix
class SetWalk {
 public:
  SetWalk(const spect::SpecOpen& open, std::optional<uint32_t> prefix_upto)
      : epoch_(open.ds_epoch), data_len_(open.data_len), prefix_upto_(prefix_upto) {
    if (prefix_upto_ && *prefix_upto_ == 0) {
      wmnet::Sha256 h;
      prefix_hash_ = sha_final(h);
    }
  }
  bool push(const Item& s, uint8_t codec, std::string* why) {
    if (codec != splr::Splr1::CODEC_ID) return fail(why, "codec " + std::to_string(codec));
    if (s.first_n != next_n_) return fail(why, "gap: sets from " + std::to_string(s.first_n) + " after " + std::to_string(next_n_));
    const uint32_t chunk = s.first_n / spect::CHUNK_SETS;
    if ((s.flags & spect::sets_flags::CHUNK_START) || !chunk_ || *chunk_ != chunk) dec_.reset();
    chunk_ = chunk;
    buf_.clear();
    if (dec_.decode(s.data.data(), s.data.size(), s.count, buf_) != splr::DecError::Ok) {
      chunk_.reset();
      return fail(why, "SPLR decode at " + std::to_string(s.first_n));
    }
    for (const splr::Set& x : buf_) {
      if (x.epoch != epoch_ || x.n != next_n_) return fail(why, "set " + std::to_string(x.n) + " where " + std::to_string(next_n_) + " was due");
      if (x.data_len != data_len_ || (x.bitmap != 0 && !wmnet::ds_slots_ok(x.bitmap, x.data_len)))
        return fail(why, "set " + std::to_string(x.n) + " breaks the slot rules");
      canon_.clear();
      x.canonical(&canon_);
      all_.update(canon_.data(), canon_.size());
      if (x.n >= ID_WIN_FROM && x.n < ID_WIN_TO) win_.update(canon_.data(), canon_.size());
      if (prefix_upto_ && x.n < *prefix_upto_) {
        prefix_.update(canon_.data(), canon_.size());
        if (x.n + 1 == *prefix_upto_) prefix_hash_ = sha_final(prefix_);
      }
      ++next_n_;
    }
    return true;
  }
  WalkResult finish() {
    WalkResult r;
    r.sets = next_n_;
    r.all = sha_final(all_);
    if (next_n_ >= ID_WIN_TO) r.window = sha_final(win_);
    r.prefix = prefix_hash_;
    return r;
  }

 private:
  static bool fail(std::string* why, const std::string& w) {
    if (why) *why = w;
    return false;
  }
  splr::Decoder dec_;
  std::optional<uint32_t> chunk_;
  uint32_t epoch_;
  uint16_t data_len_;
  uint32_t next_n_ = 0;
  wmnet::Sha256 all_, win_, prefix_;
  std::optional<uint32_t> prefix_upto_;
  std::optional<Id> prefix_hash_;
  std::vector<splr::Set> buf_;
  std::vector<uint8_t> canon_;
};

}  // namespace

// ------------------------------------------------------------------ sanitising

void sanitize_setup(std::vector<uint8_t>* block) {
  if (block->size() != spect::SETUP_BYTES) return;
  for (size_t aid = 0; aid < 8; ++aid) std::memset(block->data() + SETUP_ENTRY * aid + SETUP_TOKEN_OFF, 0, SETUP_TOKEN_LEN);
}

Mac virtual_mac(uint8_t kind, uint8_t aid) { return {0x02, 0x00, 0xB5, 0x00, kind, aid}; }

Mac stable_mac(uint16_t k) { return {0x02, 0x00, 0xB5, 0x02, static_cast<uint8_t>(k >> 8), static_cast<uint8_t>(k)}; }

bool is_stable_mac(const Mac& m) { return m[0] == 0x02 && m[1] == 0x00 && m[2] == 0xB5 && m[3] == 0x02 && (m[4] != 0 || m[5] != 0); }

void sanitize_assoc(SpecAssoc* a) {
  for (auto& t : a->tables) {
    for (uint8_t aid = 0; aid < 8; ++aid) {
      if (!(t.aid_mask & (1u << aid))) continue;
      const Mac mac = t.entries[aid].first;
      t.entries[aid] = {is_stable_mac(mac) ? mac : virtual_mac(t.kind, aid), std::array<uint8_t, 30>{}};
    }
  }
}

size_t sanitize_assoc_stable(SpecAssoc* a, std::vector<Mac>* map) {
  size_t overflow = 0;
  for (auto& t : a->tables) {
    for (uint8_t aid = 0; aid < 8; ++aid) {
      if (!(t.aid_mask & (1u << aid))) continue;
      const Mac real = t.entries[aid].first;
      std::optional<size_t> k;
      for (size_t i = 0; i < map->size(); ++i)
        if ((*map)[i] == real) {
          k = i;
          break;
        }
      if (!k && map->size() < STABLE_MACS_MAX) {
        map->push_back(real);
        k = map->size() - 1;
      }
      Mac mac;
      if (k) {
        mac = stable_mac(static_cast<uint16_t>(*k + 1));
      } else {
        ++overflow;
        mac = virtual_mac(t.kind, aid);
      }
      t.entries[aid] = {mac, std::array<uint8_t, 30>{}};
    }
  }
  return overflow;
}

std::vector<Player> setup_players(const std::vector<uint8_t>& block) {
  std::vector<Player> out;
  if (block.size() != spect::SETUP_BYTES) return out;
  const uint8_t members = static_cast<uint8_t>(block[SETUP_MEMBERS_OFF] | 1);
  for (uint8_t aid = 0; aid < 8; ++aid) {
    if (!(members & (1u << aid))) continue;
    const size_t o = SETUP_ENTRY * aid + SETUP_NAME_OFF;
    std::vector<uint16_t> units;
    for (size_t i = 0; i < SETUP_NAME_UNITS; ++i) {
      const uint16_t u = static_cast<uint16_t>(block[o + 2 * i] | (block[o + 2 * i + 1] << 8));
      if (u == 0) break;
      units.push_back(u);
    }
    out.push_back(Player{aid, clean_name(from_utf16_lossy(units))});
  }
  return out;
}

Id match_id(uint32_t ds_epoch, const std::vector<uint8_t>& block, const Id& window) {
  wmnet::Sha256 h;
  h.update("blt2-match 1", 12);
  const uint8_t e[4] = {static_cast<uint8_t>(ds_epoch), static_cast<uint8_t>(ds_epoch >> 8), static_cast<uint8_t>(ds_epoch >> 16),
                        static_cast<uint8_t>(ds_epoch >> 24)};
  h.update(e, 4);
  if (block.size() == spect::SETUP_BYTES) {
    h.update(&block[SETUP_MEMBERS_OFF], 1);
    h.update(&block[SETUP_RULE_OFF], 2);
    h.update(&block[SETUP_SEED_OFF], 4);
  } else {
    const uint8_t z[7] = {};
    h.update(z, 7);
  }
  h.update(window.data(), window.size());
  return sha_final(h);
}

uint64_t duration_ms(uint32_t sets) { return static_cast<uint64_t>(std::round(double(sets) * 1000.0 / DS_FRAME_HZ)); }

std::string hex(const uint8_t* b, size_t n) {
  static const char* d = "0123456789abcdef";
  std::string s;
  s.reserve(2 * n);
  for (size_t i = 0; i < n; ++i) {
    s.push_back(d[b[i] >> 4]);
    s.push_back(d[b[i] & 15]);
  }
  return s;
}

// ------------------------------------------------------------------ the file

bool walk_sets(const Capture& cap, std::optional<uint32_t> prefix_upto, WalkResult* out, std::string* why) {
  SetWalk w(cap.open, prefix_upto);
  for (const Item& it : cap.items)
    if (it.k == Item::K::Batch && !w.push(it, cap.open.codec, why)) return false;
  *out = w.finish();
  return true;
}

std::optional<Prepared> prepare(const Capture& cap, uint64_t created_unix, Refuse* why, std::string* detail) {
  auto refuse = [&](Refuse r, const std::string& d) -> std::optional<Prepared> {
    if (why) *why = r;
    if (detail) *detail = d;
    return std::nullopt;
  };
  WalkResult w;
  std::string wd;
  if (!walk_sets(cap, std::nullopt, &w, &wd)) return refuse(Refuse::Bad, wd);
  const std::vector<uint8_t>* block = nullptr;
  for (const Item& it : cap.items)
    if (it.k == Item::K::Setup) {
      block = &it.data;
      break;
    }
  if (!block) return refuse(Refuse::NoSetup, "no setup block");
  if (w.sets < MIN_SETS) return refuse(Refuse::TooShort, std::to_string(w.sets) + " sets");
  const Id id = match_id(cap.open.ds_epoch, *block, *w.window);
  // the header, serde's field order (replay_store.rs ReplayHeader): rev / key / sim as REPLAY-SIMID says; no newcomers,
  // no src / by (a LAN recording is the server's own kind of file; the internet server writes those on an upload)
  using blt2::app::json::quote;
  const bool sim = cap.sim8.has_value();
  std::string j = "{\"format\":2,\"rev\":" + std::to_string(sim ? HEADER_REV_SIM : HEADER_REV) + ",\"key\":" +
                  (sim ? "\"sim8\"" : "\"watch8\"") + ",\"match_id\":\"" + hex(id.data(), 32) + "\",\"created_unix\":" +
                  std::to_string(created_unix) + ",\"ds_epoch\":" + std::to_string(cap.open.ds_epoch) + ",\"sets\":" +
                  std::to_string(w.sets) + ",\"duration_ms\":" + std::to_string(duration_ms(w.sets)) + ",\"sets_sha256\":\"" +
                  hex(w.all.data(), 32) + "\",\"players\":[";
  bool first = true;
  for (const Player& p : setup_players(*block)) {
    j += std::string(first ? "" : ",") + "{\"aid\":" + std::to_string(p.aid) + ",\"name\":" + quote(p.name) + "}";
    first = false;
  }
  j += "],\"watch\":\"" + hex(cap.watch8.data(), 8) + "\"";
  if (sim) j += ",\"sim\":\"" + hex(cap.sim8->data(), 8) + "\"";
  j += std::string(",\"engine\":\"") + (cap.open.host_engine < 3 ? ENGINE_NAMES[cap.open.host_engine] : "jit-a64") + "\"";
  j += std::string(",\"end\":\"") + (cap.end == END_CLOSE ? "close" : "room_closed") + "\"";
  j += ",\"records\":" + std::to_string(1 + cap.items.size()) + "}";
  if (MAGIC_LEN + 2 + j.size() > HEADER_MAX) return refuse(Refuse::Bad, "header too long");
  Prepared p;
  p.id = id;
  p.head.assign(MAGIC2, MAGIC2 + MAGIC_LEN);
  p.head.push_back(' ');
  p.head.insert(p.head.end(), j.begin(), j.end());
  p.head.push_back('\n');
  p.size = p.head.size() + TRAILER_LEN;
  const uint32_t last_n = w.sets - 1;
  for (size_t k = 0; k <= cap.items.size(); ++k) {
    const auto r = stored_record(cap, k, last_n);
    if (r.second.size() > 0xFFFF) return refuse(Refuse::Bad, "record " + std::to_string(r.first) + " too long");
    p.size += 3 + r.second.size();
  }
  p.sets = w.sets;
  p.sets_sha256 = w.all;
  p.created_unix = created_unix;
  p.walk = w;
  return p;
}

Id write_records(const Capture& cap, const Prepared& p, const std::function<bool(const uint8_t*, size_t)>& put, bool* ok) {
  wmnet::Sha256 h;
  bool good = true;
  auto out = [&](const uint8_t* b, size_t n) {
    h.update(b, n);
    good = good && put(b, n);
  };
  out(p.head.data(), p.head.size());
  const uint32_t last_n = p.sets - 1;
  std::vector<uint8_t> hdr;
  for (size_t k = 0; k <= cap.items.size() && good; ++k) {
    const auto r = stored_record(cap, k, last_n);
    hdr.clear();
    hdr.push_back(r.first);
    le16(&hdr, static_cast<uint16_t>(r.second.size()));
    out(hdr.data(), hdr.size());
    out(r.second.data(), r.second.size());
  }
  const Id sha = sha_final(h);
  const uint8_t tr[3] = {TRAILER, 32, 0};
  good = good && put(tr, 3) && put(sha.data(), sha.size());
  if (ok) *ok = good;
  return sha;
}

std::optional<std::vector<uint8_t>> build_file(const Capture& cap, uint64_t created_unix, Refuse* why, std::string* detail) {
  auto p = prepare(cap, created_unix, why, detail);
  if (!p) return std::nullopt;
  std::vector<uint8_t> bytes;
  bytes.reserve(p->size);
  bool ok = false;
  write_records(cap, *p, [&](const uint8_t* b, size_t n) {
    bytes.insert(bytes.end(), b, b + n);
    return true;
  }, &ok);
  return bytes;
}

// ------------------------------------------------------------------ the store

const char* outcome_name(Outcome o) {
  switch (o) {
    case Outcome::Stored: return "stored";
    case Outcome::Extended: return "extended";
    case Outcome::Exists: return "exists";
    case Outcome::Conflict: return "conflict";
    case Outcome::Refused: return "not stored";
    case Outcome::WriteError: return "write error";
  }
  return "?";
}

uint64_t unix_now() {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

namespace {

// Header and trailer of one stored file (replay_store.rs load_entry / parse_header, format 2 as this writer makes it,
// format 1 as the Rust store reads it)
std::optional<Entry> load_entry(const fs::path& path, const Id& id) {
  FILE* f = std::fopen(path.u8string().c_str(), "rb");
  if (!f) return std::nullopt;
  Entry e;
  std::optional<Entry> res;
  do {
    if (std::fseek(f, 0, SEEK_END) != 0) break;
    const long len = std::ftell(f);
    if (len < 0) break;
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> head(std::min<size_t>(HEADER_MAX, static_cast<size_t>(len)));
    if (std::fread(head.data(), 1, head.size(), f) != head.size()) break;
    if (head.size() < MAGIC_LEN + 2 || head[MAGIC_LEN] != ' ') break;
    int format = 0;
    if (std::memcmp(head.data(), "BLT2SRP1", MAGIC_LEN) == 0) format = 1;
    if (std::memcmp(head.data(), MAGIC2, MAGIC_LEN) == 0) format = 2;
    if (!format) break;
    const auto nl = std::find(head.begin(), head.end(), '\n');
    if (nl == head.end()) break;
    blt2::app::json::Value v;
    if (!blt2::app::json::parse(std::string(head.begin() + MAGIC_LEN + 1, nl), v, nullptr) || !v.is_object()) break;
    const auto* mid = v.find("match_id");
    const auto* fm = v.find("format");
    const auto* cu = v.find("created_unix");
    const auto* st = v.find("sets");
    const auto* ss = v.find("sets_sha256");
    if (!mid || !mid->is_string() || mid->as_string() != hex(id.data(), 32) || !fm || !fm->is_int() || fm->as_int() != format ||
        !cu || !cu->is_int() || cu->as_int() < 0 || !st || !st->is_int() || st->as_int() < MIN_SETS || st->as_int() > 0xFFFFFFFFll ||
        !ss || !ss->is_string() || !id_valid(ss->as_string()))
      break;
    const size_t body_at = static_cast<size_t>(nl - head.begin()) + 1;
    if (static_cast<uint64_t>(len) < body_at + TRAILER_LEN) break;
    uint8_t tr[TRAILER_LEN];
    if (std::fseek(f, len - static_cast<long>(TRAILER_LEN), SEEK_SET) != 0 || std::fread(tr, 1, TRAILER_LEN, f) != TRAILER_LEN) break;
    if (tr[0] != TRAILER || tr[1] != 32 || tr[2] != 0) break;
    e.id = id;
    e.created_unix = static_cast<uint64_t>(cu->as_int());
    e.bytes = static_cast<uint64_t>(len);
    e.sets = static_cast<uint32_t>(st->as_int());
    e.sets_sha256 = *id_of(ss->as_string());
    std::memcpy(e.sha256.data(), tr + 3, 32);
    res = e;
  } while (false);
  std::fclose(f);
  return res;
}

// The folder (and tmp/). No chmod: the app's data folder is already private to it, and chmod is not among the PS4's
// verified imports (ps4/audit/imports_fw900.txt); the Rust store's 0700 is a server's concern (shared machines).
void mkdir_private(const fs::path& p, std::error_code& ec) { fs::create_directories(p, ec); }

}  // namespace

std::unique_ptr<Store> Store::open(const StoreConfig& cfg, std::string* err, uint64_t now_unix) {
  auto s = open_folder(cfg, err);
  if (s) s->load(now_unix);
  return s;
}

std::unique_ptr<Store> Store::open_folder(const StoreConfig& cfg, std::string* err) {
  std::error_code ec;
  const fs::path dir = fs::u8path(cfg.dir);
  mkdir_private(dir, ec);
  if (!ec) mkdir_private(dir / "tmp", ec);
  if (ec) {
    if (err) *err = ec.message();
    return nullptr;
  }
  return std::unique_ptr<Store>(new Store(cfg));
}

void Store::load(uint64_t now_unix) {
  std::error_code ec;
  const fs::path dir = fs::u8path(cfg_.dir);
  for (fs::directory_iterator it(dir / "tmp", ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    std::error_code rm;
    if (name.size() > 5 && name.compare(name.size() - 5, 5, ".part") == 0 && fs::remove(it->path(), rm)) ++counters.tmp_removed;
  }
  rescan();
  sweep(now_unix);
}

std::string Store::path_of(const Id& id) const { return (fs::u8path(cfg_.dir) / (hex(id.data(), 32) + SUFFIX)).u8string(); }

void Store::insert(const Entry& e) {
  erase(e.id);
  total_ += e.disk_bytes();   // 3.7 Y-NOKTA: the `.b5r` and its `.b5p`
  order_.insert({e.created_unix, e.id});
  by_id_[e.id] = e;
}

void Store::erase(const Id& id) {
  auto it = by_id_.find(id);
  if (it == by_id_.end()) return;
  order_.erase({it->second.created_unix, id});
  total_ -= it->second.disk_bytes();
  by_id_.erase(it);
}

std::pair<size_t, uint64_t> Store::usage() const { return {by_id_.size(), total_}; }

std::optional<Entry> Store::entry(const Id& id) const {
  auto it = by_id_.find(id);
  if (it == by_id_.end()) return std::nullopt;
  return it->second;
}

void Store::rescan() {
  std::map<Id, uint64_t> on_disk;
  std::map<Id, uint64_t> points;   // 3.7 Y-NOKTA: the `.b5p` files (replay_store.rs rescan)
  std::error_code ec;
  const fs::path dir = fs::u8path(cfg_.dir);
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().u8string();
    if (name.size() != 64 + 4) continue;
    const bool b5p = name.compare(64, 4, rpnt::SUFFIX) == 0;
    if (!b5p && name.compare(64, 4, SUFFIX) != 0) continue;
    const auto id = id_of(name.substr(0, 64));
    std::error_code e2;
    if (!id || !it->is_regular_file(e2)) continue;
    const auto sz = it->file_size(e2);
    if (!e2) (b5p ? points : on_disk)[*id] = sz;
  }
  std::vector<std::tuple<Id, uint64_t, std::optional<uint64_t>>> known;
  for (const auto& [id, e] : by_id_)
    known.emplace_back(id, e.bytes, e.points ? std::optional<uint64_t>(e.points->first) : std::nullopt);
  for (const auto& [id, bytes, pts] : known) {
    auto d = on_disk.find(id);
    if (d == on_disk.end() || d->second != bytes) {
      erase(id);
      if (d == on_disk.end()) ++counters.removed_outside;
    } else {
      // 3.7 Y-NOKTA: its `.b5p` came, went or changed: the entry is loaded again with it
      auto pp = points.find(id);
      const std::optional<uint64_t> now_pts = pp == points.end() ? std::nullopt : std::optional<uint64_t>(pp->second);
      if (now_pts != pts) erase(id);
    }
  }
  // 3.7 Y-NOKTA: a `.b5p` whose `.b5r` went (the owner's tool) goes too
  for (const auto& [id, len] : points) {
    if (on_disk.count(id)) continue;
    std::error_code ign;
    fs::remove(fs::u8path(points_path(id)), ign);
  }
  for (const auto& [id, len] : on_disk) {
    auto k = by_id_.find(id);
    if (k != by_id_.end() && k->second.bytes == len) continue;
    if (auto e = load_entry(fs::u8path(path_of(id)), id)) {
      ++counters.loaded;
      // 3.7 Y-NOKTA (replay_store.rs load_points): the `.b5p` by its trailer; one that is not ours for this id is removed
      if (points.count(id)) {
        const auto t = rpnt::read_trailer(points_path(id));
        if (t && t->match_id == id) {
          e->points = std::make_pair(t->len, t->sha256);
        } else {
          std::error_code ign;
          fs::remove(fs::u8path(points_path(id)), ign);
          ++counters.points_bad_files;
        }
      }
      insert(*e);
    } else {
      ++counters.bad_files;
    }
  }
}

std::string Store::points_path(const Id& id) const {
  return (fs::u8path(cfg_.dir) / (hex(id.data(), 32) + rpnt::SUFFIX)).u8string();
}

void Store::point(uint32_t room, const rpnt::PointBox& p) {
  auto it = streams_.find(room);
  if (it != streams_.end() && it->second.s->ds_epoch() != p.ds_epoch) {
    it->second.s->abort();
    streams_.erase(it);
    ++counters.streams_aborted;
  }
  it = streams_.find(room);
  if (it == streams_.end()) {
    const fs::path tmp = fs::u8path(cfg_.dir) / "tmp" /
                         ("room" + std::to_string(room) + "." + std::to_string(p.ds_epoch) + "." +
                          std::to_string(static_cast<unsigned long long>(unix_now())) + "." + std::to_string(tmp_seq_++) + ".s.part");
    auto s = rpnt::Stream::create(tmp.u8string(), p.ds_epoch);
    if (!s) {
      ++counters.points_errors;
      return;
    }
    it = streams_.emplace(room, OpenStream{std::move(s), 0}).first;
  }
  it->second.last_unix = unix_now();
  switch (it->second.s->append(p)) {
    case rpnt::Skip::None: ++counters.points_streamed; break;
    case rpnt::Skip::Io: ++counters.points_errors; break;
    default: ++counters.points_dropped; break;
  }
}

void Store::point_abort(uint32_t room) {
  auto it = streams_.find(room);
  if (it == streams_.end()) return;
  it->second.s->abort();
  streams_.erase(it);
  ++counters.streams_aborted;
}

std::pair<size_t, uint64_t> Store::streams_usage() const {
  uint64_t b = 0;
  for (const auto& [r, o] : streams_) b += o.s->bytes();
  return {streams_.size(), b};
}

void Store::streams_sweep(uint64_t now_unix) {
  for (auto it = streams_.begin(); it != streams_.end();) {
    if (it->second.last_unix + STREAM_IDLE_SECS <= now_unix) {
      it->second.s->abort();
      it = streams_.erase(it);
      ++counters.streams_aborted;
    } else {
      ++it;
    }
  }
}

std::unique_ptr<rpnt::Stream> Store::take_stream(const Capture& cap) {
  if (!cap.points_room) return nullptr;
  auto it = streams_.find(*cap.points_room);
  if (it == streams_.end()) return nullptr;
  std::unique_ptr<rpnt::Stream> s = std::move(it->second.s);
  streams_.erase(it);
  if (s->ds_epoch() == cap.open.ds_epoch && s->count() > 0) return s;
  s->abort();
  ++counters.streams_aborted;
  return nullptr;
}

std::optional<std::pair<uint64_t, Id>> Store::finish_points(std::unique_ptr<rpnt::Stream> s, const Id& id) {
  auto r = s->finish(id, points_path(id), testing::rename_fn);
  if (r) {
    ++counters.points_written;
  } else {
    ++counters.points_errors;
  }
  return r;
}

std::optional<std::vector<uint8_t>> Store::read_points(const Id& id) const {
  std::FILE* f = std::fopen(points_path(id).c_str(), "rb");
  if (!f) return std::nullopt;
  std::vector<uint8_t> b;
  uint8_t buf[1 << 15];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0 && uint64_t(b.size() + n) <= rpnt::MATCH_MAX) b.insert(b.end(), buf, buf + n);
  std::fclose(f);
  const auto p = rpnt::parse(b);
  if (!p || p->match_id != std::optional<Id>(id)) return std::nullopt;
  return b;
}

bool Store::remove_id(const Id& id) {
  std::error_code ec;
  const fs::path p = fs::u8path(path_of(id));
  const bool ok = fs::remove(p, ec) || !ec;   // not there = gone
  if (ok) {
    // the companions a Rust store may have left beside it (round points, voice markers) go with it
    std::error_code ign;
    fs::remove(fs::u8path(cfg_.dir) / (hex(id.data(), 32) + ".b5p"), ign);
    fs::remove(fs::u8path(cfg_.dir) / (hex(id.data(), 32) + ".b5t"), ign);
    erase(id);
  }
  return ok;
}

void Store::sweep(uint64_t now_unix) {
  const uint64_t max_age = cfg_.max_age_days > UINT64_MAX / 86400 ? UINT64_MAX : cfg_.max_age_days * 86400;
  for (;;) {
    if (order_.empty()) break;
    const auto [created, id] = *order_.begin();
    const bool aged = (created > UINT64_MAX - max_age ? UINT64_MAX : created + max_age) < now_unix;
    if (!aged && total_ <= cfg_.max_bytes && by_id_.size() <= cfg_.max_files) break;
    if (!remove_id(id)) erase(id);   // a file that cannot be deleted leaves the index anyway
    if (aged) {
      ++counters.evicted_age;
    } else {
      ++counters.evicted_cap;
    }
  }
}

bool Store::make_room(uint64_t bytes, const Id& keep) {
  if (bytes > cfg_.max_bytes || cfg_.max_files == 0) return false;
  for (;;) {
    auto k = by_id_.find(keep);
    const uint64_t held = k == by_id_.end() ? 0 : k->second.disk_bytes();
    const size_t others = by_id_.size() - (k == by_id_.end() ? 0 : 1);
    if (total_ - held + bytes <= cfg_.max_bytes && others < cfg_.max_files) return true;
    std::optional<Id> victim;
    for (const auto& o : order_)
      if (o.second != keep) {
        victim = o.second;
        break;
      }
    if (!victim) return false;
    if (!remove_id(*victim)) erase(*victim);
    ++counters.evicted_cap;
  }
}

namespace testing {
int (*rename_fn)(const char* from, const char* to) = &std::rename;
}

bool Store::write_atomic(const Capture& cap, const Prepared& p, Id* sha, std::string* err) {
  const fs::path tmp = fs::u8path(cfg_.dir) / "tmp" /
                       (hex(p.id.data(), 8) + "." + std::to_string(static_cast<unsigned long long>(unix_now())) + "." +
                        std::to_string(tmp_seq_++) + ".part");
  std::error_code ign;
  FILE* f = std::fopen(tmp.u8string().c_str(), "wb");
  if (!f) {
    if (err) *err = "cannot create the temporary file";
    return false;
  }
  std::vector<uint8_t> buf;
  buf.reserve(64 << 10);
  bool io = true;
  auto put = [&](const uint8_t* b, size_t n) {
    if (buf.size() + n > buf.capacity()) {
      io = io && std::fwrite(buf.data(), 1, buf.size(), f) == buf.size();
      buf.clear();
    }
    if (n >= buf.capacity()) {
      io = io && std::fwrite(b, 1, n, f) == n;
    } else {
      buf.insert(buf.end(), b, b + n);
    }
    return io;
  };
  bool ok = false;
  *sha = write_records(cap, p, put, &ok);
  io = io && ok && (buf.empty() || std::fwrite(buf.data(), 1, buf.size(), f) == buf.size());
  io = io && std::fflush(f) == 0;
#if !defined(_WIN32) && !defined(__SWITCH__)
  io = io && fsync(fileno(f)) == 0;
#endif
  io = (std::fclose(f) == 0) && io;
  if (io) {
    std::error_code e2;
    io = fs::file_size(tmp, e2) == p.size && !e2;
  }
  if (io) {
    const fs::path dst = fs::u8path(path_of(p.id));
#if defined(_WIN32)
    fs::remove(dst, ign);   // std::rename does not replace on Windows (only an extended recording replaces its file)
#endif
    io = testing::rename_fn(tmp.u8string().c_str(), dst.u8string().c_str()) == 0;
    // the Switch's fsdev does not rename onto an existing file either (session/switch/save_file_switch.cpp, G06 F5): an
    // extended recording replaces its shorter file in two steps there; the longer one is still in tmp/ until the rename
    if (!io && fs::exists(dst, ign)) {
      fs::remove(dst, ign);
      io = testing::rename_fn(tmp.u8string().c_str(), dst.u8string().c_str()) == 0;
    }
  }
  if (!io) {
    fs::remove(tmp, ign);
    if (err) *err = "write failed";
  }
  return io;
}

Outcome Store::ingest(const Capture& cap, uint64_t now_unix, Id* id_out, std::string* detail) {
  // 3.7 Y-NOKTA: the session's point stream (dropped on every path that stores no `.b5r`)
  std::unique_ptr<rpnt::Stream> stream = take_stream(cap);
  auto drop_stream = [&]() {
    if (!stream) return;
    stream->abort();
    stream.reset();
    ++counters.streams_aborted;
  };
  Refuse why = Refuse::None;
  std::string d;
  auto p = prepare(cap, now_unix, &why, &d);
  if (!p) {
    drop_stream();
    switch (why) {
      case Refuse::NoSetup: ++counters.refused_no_setup; break;
      case Refuse::TooShort: ++counters.refused_short; break;
      case Refuse::TooLarge: ++counters.refused_large; break;
      default: ++counters.refused_bad; break;
    }
    if (detail) *detail = d;
    return Outcome::Refused;
  }
  const Id id = p->id;
  if (id_out) *id_out = id;
  if (p->size > cfg_.file_max) {
    drop_stream();
    ++counters.refused_large;
    if (detail) *detail = "too large: " + std::to_string(p->size);
    return Outcome::Refused;
  }
  // the same match once: a longer recording with the same overlap replaces it, anything else is dropped
  bool extended = false;
  if (auto old = entry(id)) {
    if (old->sets >= p->sets) {
      drop_stream();
      ++counters.exists;
      return Outcome::Exists;
    }
    WalkResult w;
    std::string wd;
    walk_sets(cap, old->sets, &w, &wd);
    if (!(w.prefix && *w.prefix == old->sets_sha256)) {
      drop_stream();
      ++counters.conflict;
      return Outcome::Conflict;
    }
    extended = true;
  }
  // 3.7 Y-NOKTA (replay_store.rs H-322): the room for the `.b5r` and its points together; without room for both, the `.b5r`
  // alone as before
  if (stream && !make_room(p->size + stream->bytes() + rpnt::TRAILER, id)) drop_stream();
  if (!make_room(p->size, id)) {
    drop_stream();
    ++counters.refused_large;
    if (detail) *detail = "no room";
    return Outcome::Refused;
  }
  Id sha{};
  std::string werr;
  if (!write_atomic(cap, *p, &sha, &werr)) {
    drop_stream();
    ++counters.write_errors;
    if (detail) *detail = werr;
    return Outcome::WriteError;
  }
  // the points after the `.b5r` (a crash between the two leaves the `.b5r` alone); a longer recording of the same match
  // without points keeps the earlier `.b5p` (its points lie on the common sets)
  std::optional<std::pair<uint64_t, Id>> points;
  if (auto o = entry(id)) points = o->points;
  if (stream) {
    std::error_code ign;
    fs::remove(fs::u8path(points_path(id)), ign);
    points = finish_points(std::move(stream), id);
  }
  Entry e;
  e.id = id;
  e.created_unix = p->created_unix;
  e.bytes = p->size;
  e.sets = p->sets;
  e.sets_sha256 = p->sets_sha256;
  e.sha256 = sha;
  e.points = points;
  insert(e);
  if (extended) {
    ++counters.extended;
    return Outcome::Extended;
  }
  ++counters.stored;
  return Outcome::Stored;
}

// ------------------------------------------------------------------ the writer thread

// 3.7 Y-CILA PP-3: the writer's thread on a console (std::thread elsewhere)
struct Writer::NativeThread {
#if defined(__SWITCH__)
  Thread t{};
#elif defined(__ORBIS__) || defined(__PROSPERO__)
  pthread_t t{};
#endif
  bool live = false;
};

bool Writer::spawn() {
#if defined(__SWITCH__)
  // the pthread default priority (0x3B, below the main and emulation threads' 0x2C); on_start may pin it (the LAN host's
  // worker hook: the server's core)
  nth_ = std::make_unique<NativeThread>();
  auto entry = +[](void* p) { static_cast<Writer*>(p)->loop(); };
  Result rc = threadCreate(&nth_->t, entry, this, nullptr, WRITER_STACK, 0x3B, -2);
  if (R_FAILED(rc)) return false;
  if (R_FAILED(threadStart(&nth_->t))) {
    threadClose(&nth_->t);
    return false;
  }
  nth_->live = true;
  return true;
#elif defined(__ORBIS__) || defined(__PROSPERO__)
  // one attribute object per process, never destroyed (pthread_attr_destroy is not in the PS4 import list; the LAN host's
  // server thread and the voice threads do the same); the size is set again before each create
  static std::mutex amu;
  static pthread_attr_t attr;
  static bool attr_ok = false;
  std::lock_guard<std::mutex> g(amu);
  if (!attr_ok) attr_ok = pthread_attr_init(&attr) == 0;
  const int rs = attr_ok ? pthread_attr_setstacksize(&attr, WRITER_STACK) : -1;
  nth_ = std::make_unique<NativeThread>();
  auto entry = +[](void* p) -> void* {
    static_cast<Writer*>(p)->loop();
    return nullptr;
  };
  nth_->live = pthread_create(&nth_->t, rs == 0 ? &attr : nullptr, entry, this) == 0;
  return nth_->live;
#else
  th_ = std::thread([this] { loop(); });
  return true;
#endif
}

void Writer::join() {
  if (th_.joinable()) th_.join();
#if defined(__SWITCH__)
  if (nth_ && nth_->live) {
    threadWaitForExit(&nth_->t);
    threadClose(&nth_->t);
    nth_->live = false;
  }
#elif defined(__ORBIS__) || defined(__PROSPERO__)
  if (nth_ && nth_->live) {
    pthread_join(nth_->t, nullptr);
    nth_->live = false;
  }
#endif
}

Writer::Writer(std::unique_ptr<Store> store, std::function<void()> on_start, std::function<void(const std::string&)> log,
               std::function<void(Store&)> on_store)
    : store_(std::move(store)), on_start_(std::move(on_start)), log_(std::move(log)), on_store_(std::move(on_store)) {
  if (!spawn()) {
    // no console thread: the plain one (as before 3.7 Y-CILA) rather than no recording
    if (log_) log_("[replays] the writer thread could not be made with its own stack; a default thread writes");
    th_ = std::thread([this] { loop(); });
  }
}

Writer::~Writer() {
  {
    std::lock_guard<std::mutex> g(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  join();
}

bool Writer::offer(Capture&& cap) {
  std::lock_guard<std::mutex> g(mu_);
  ++offered_;
  const size_t n = std::max<size_t>(cap.bytes, 1);
  if (stop_ || queued_ + n > INFLIGHT_BYTES_MAX || q_.size() - q_points_ >= QUEUE_ITEMS_MAX) {
    ++dropped_;
    return false;
  }
  queued_ += n;
  Item it;
  it.cap = std::move(cap);
  q_.push_back(std::move(it));
  cv_.notify_all();
  return true;
}

bool Writer::offer_point(PointMsg&& m) {
  std::lock_guard<std::mutex> g(mu_);
  const size_t n = m.abort ? 0 : std::max<size_t>(m.point.data ? m.point.data->size() : 0, 1);
  if (stop_ || q_points_ >= POINT_QUEUE_ITEMS || (n && queued_ + n > INFLIGHT_BYTES_MAX)) return false;
  queued_ += n;
  ++q_points_;
  Item it;
  it.pt = std::move(m);
  q_.push_back(std::move(it));
  cv_.notify_all();
  return true;
}

size_t Writer::queued_bytes() const {
  std::lock_guard<std::mutex> g(mu_);
  return queued_;
}
uint64_t Writer::offered() const {
  std::lock_guard<std::mutex> g(mu_);
  return offered_;
}
uint64_t Writer::dropped() const {
  std::lock_guard<std::mutex> g(mu_);
  return dropped_;
}

void Writer::flush() {
  std::unique_lock<std::mutex> g(mu_);
  idle_cv_.wait(g, [this] { return q_.empty() && !busy_; });
}

StoreCounters Writer::store_counters() const {
  std::lock_guard<std::mutex> g(store_mu_);
  return store_ ? store_->counters : StoreCounters{};
}

std::pair<size_t, uint64_t> Writer::store_usage() const {
  std::lock_guard<std::mutex> g(store_mu_);
  return store_ ? store_->usage() : std::pair<size_t, uint64_t>{0, 0};
}

void Writer::loop() {
  if (on_start_) on_start_();
  std::unique_lock<std::mutex> g(mu_);
  if (on_store_) {   // 3.7 Y-CILA: the folder's load (and its line) before the first item; busy_ keeps flush() waiting
    busy_ = true;
    g.unlock();
    {
      std::lock_guard<std::mutex> sg(store_mu_);
      on_store_(*store_);
    }
    g.lock();
    busy_ = false;
  }
  auto last_rescan = std::chrono::steady_clock::now(), last_sweep = last_rescan;
  for (;;) {
    cv_.wait_for(g, std::chrono::seconds(1), [this] { return stop_ || !q_.empty(); });
    while (!q_.empty()) {
      Item item = std::move(q_.front());
      q_.pop_front();
      busy_ = true;
      size_t done = 0;   // the bytes this item held in queued_, given back once it is written
      if (!item.cap) {
        --q_points_;
        if (!item.pt.abort) done = std::max<size_t>(item.pt.point.data ? item.pt.point.data->size() : 0, 1);
      } else {
        done = std::max<size_t>(item.cap->bytes, 1);
      }
      // 3.7 Y-CILA (REV-1): the write runs without the queue's lock, so offer() / queued_bytes() from the relay thread
      // never wait for it; the store is this thread's alone (store_mu_ only for the tests' counter reads)
      g.unlock();
      {
        std::lock_guard<std::mutex> sg(store_mu_);
        if (!item.cap) {   // 3.7 Y-NOKTA: a round point (or a stream's end), written as it comes
          if (item.pt.abort) store_->point_abort(item.pt.room);
          else store_->point(item.pt.room, item.pt.point);
        } else {
          Capture& cap = *item.cap;
          Id id{};
          std::string detail;
          const Outcome out = store_->ingest(cap, unix_now(), &id, &detail);
          if (log_) {
            const auto u = store_->usage();
            std::string line = std::string("[replays] ") + outcome_name(out);
            if (out != Outcome::Refused && out != Outcome::WriteError) line += " " + hex(id.data(), 8);
            if (!detail.empty()) line += " (" + detail + ")";
            if (cap.points_room) {   // 3.7 Y-NOKTA: whether its round points went beside it
              const auto e = store_->entry(id);
              line += std::string(" points=") + (e && e->points ? std::to_string(e->points->first) : std::string("none"));
            }
            line += " files=" + std::to_string(u.first) + " bytes=" + std::to_string(u.second);
            log_(line);
          }
        }
      }
      g.lock();
      queued_ -= std::min(queued_, done);
      busy_ = false;
    }
    idle_cv_.notify_all();
    if (stop_) break;
    const auto now = std::chrono::steady_clock::now();
    const bool rescan = now - last_rescan >= std::chrono::seconds(RESCAN_SECS);
    const bool sweep = now - last_sweep >= std::chrono::seconds(SWEEP_SECS);
    if (rescan) last_rescan = now;
    if (sweep) last_sweep = now;
    if (rescan || sweep) {
      g.unlock();
      {
        std::lock_guard<std::mutex> sg(store_mu_);
        if (rescan) store_->rescan();
        if (sweep) {
          store_->sweep(unix_now());
          store_->streams_sweep(unix_now());   // 3.7 Y-NOKTA
        }
      }
      g.lock();
    }
  }
}

}  // namespace lansrv::b5
