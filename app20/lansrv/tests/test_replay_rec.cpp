// app20/lansrv/tests/test_replay_rec.cpp -- 3.7 P-YEREL-LANSRV: the LAN server's match recording (replay_rec.h, splr_dec.h).
//   - the SPLR decoder against the 13 golden vectors shared with Rust and the apps (net/blt2-net/tests/golden/splr_v1_vectors.txt);
//   - a synthetic session (encoded by the relay's own encoder) through prepare / build_file: the file's frame (magic, header
//     JSON, records, trailer SHA-256), the sanitising (no friend token, no real MAC, no SSID), the match id's inputs;
//   - the folder: stored, the same match again (exists), a longer recording of it (extended), another stream under the same id
//     (conflict), too short, the caps (oldest first), a file removed from outside (rescan), leftover .part files;
//   - the writer thread: offer, flush, the queue's byte budget.
// The byte-for-byte equality with the Rust writer is the relay vector relay_b5_lan.txt (test_relay.cpp, from vectors/gen).
#include <condition_variable>
#include <cstdio>
#include <future>
#include <mutex>
#include <cstring>
#include <filesystem>

#include "app/json.h"
#include "relay_spect.h"
#include "replay_points.h"
#include "replay_rec.h"
#include "splr_dec.h"
#include "test_main.h"
#include "wm_net_crypto.h"

using namespace lansrv;
namespace fs = std::filesystem;

namespace {

std::string rust_golden(const std::string& name) {
#ifdef LANSRV_RUST_GOLDEN_DIR
  return std::string(LANSRV_RUST_GOLDEN_DIR) + "/" + name;
#else
  return "../../net/blt2-net/tests/golden/" + name;
#endif
}

std::vector<std::string> lines_of(const std::string& text) {
  std::vector<std::string> v;
  size_t a = 0;
  while (a < text.size()) {
    size_t e = text.find('\n', a);
    if (e == std::string::npos) e = text.size();
    std::string l = text.substr(a, e - a);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    v.push_back(l);
    a = e + 1;
  }
  return v;
}

std::string sha_hex(const std::vector<uint8_t>& b) {
  uint8_t o[32];
  wmnet::sha256(b.data(), b.size(), o);
  return b5::hex(o, 32);
}

// ---- a synthetic session

constexpr uint32_t EPOCH = 7;
constexpr uint16_t DL = 32;

std::vector<uint8_t> set_data(uint32_t n, uint16_t bitmap, uint32_t variant) {
  std::vector<uint8_t> d;
  uint32_t rng = 0x11dba800u;
  for (uint32_t i = 0; i < n; ++i) rng = rng * 0x5D588B65u + 0x269EC3u;
  for (int a = 0; a < 8; ++a) {
    if (!((bitmap >> a) & 1)) continue;
    std::vector<uint8_t> r(DL, 0);
    r[3] = 0x03;
    r[7] = 0x09;
    std::memcpy(&r[12], &rng, 4);
    r[5] = static_cast<uint8_t>(((n / 37) + a + variant) & 0x31);   // keys change now and then
    d.insert(d.end(), r.begin(), r.end());
  }
  return d;
}

std::vector<uint8_t> setup_block() {
  std::vector<uint8_t> b(spect::SETUP_BYTES, 0);
  auto name = [&](uint8_t aid, const char16_t* s) {
    for (size_t i = 0; s[i] && i < 10; ++i) {
      b[0x24 * aid + 2 + 2 * i] = static_cast<uint8_t>(s[i]);
      b[0x24 * aid + 3 + 2 * i] = static_cast<uint8_t>(s[i] >> 8);
    }
    for (size_t i = 0; i < 12; ++i) b[0x24 * aid + 0x18 + i] = static_cast<uint8_t>(0xA0 + i);   // a "friend token"
  };
  name(0, u"Ali");
  name(1, u"Ve\"liç");
  b[0x120] = 0x02;            // members (aid 0 is added by the reader)
  b[0x122] = 0x05;            // rule
  b[0x124] = 0x78;            // seed
  b[0x125] = 0x56;
  return b;
}

b5::Capture make_capture(uint32_t sets, uint32_t variant = 0, bool sim = false) {
  b5::Capture c;
  c.open.ds_epoch = EPOCH;
  c.open.bss_epoch = 3;
  c.open.port = 15;
  c.open.l = 2;
  c.open.aid_bitmap = 0x03;
  c.open.data_len = DL;
  c.open.ds_flags = 0;
  c.open.host_engine = 0;
  c.open.codec = splr::Splr1::CODEC_ID;
  c.watch8 = {1, 2, 3, 4, 5, 6, 7, 8};
  if (sim) c.sim8 = std::array<uint8_t, 8>{9, 8, 7, 6, 5, 4, 3, 2};
  spect::Item a;
  a.k = spect::Item::K::Assoc;
  a.assoc.ds_epoch = EPOCH;
  spect::AssocTable t;
  t.bss_epoch = 3;
  t.aid_mask = 0x03;
  t.kind = spect::table_kind::MATCH;
  t.entries[0].first = {0x00, 0x09, 0xbf, 0x11, 0x22, 0x33};   // a "real" MAC
  t.entries[0].second.fill(0x5a);
  t.entries[1].first = {0x00, 0x09, 0xbf, 0x44, 0x55, 0x66};
  a.assoc.tables.push_back(t);
  std::vector<b5::Mac> map;
  b5::sanitize_assoc_stable(&a.assoc, &map);
  c.items.push_back(a);
  spect::Item s;
  s.k = spect::Item::K::Setup;
  s.data = setup_block();
  c.items.push_back(s);
  splr::Splr1 enc;
  for (uint32_t first = 0; first < sets;) {
    const uint32_t cnt = std::min<uint32_t>({60, sets - first, spect::CHUNK_SETS - first % spect::CHUNK_SETS});
    if (first % spect::CHUNK_SETS == 0) enc.reset();
    for (uint32_t n = first; n < first + cnt; ++n) enc.push(EPOCH, n, 0x03, DL, set_data(n, 0x03, variant));
    spect::Item b;
    b.k = spect::Item::K::Batch;
    b.first_n = first;
    b.count = static_cast<uint16_t>(cnt);
    b.flags = static_cast<uint8_t>((first % spect::CHUNK_SETS == 0 ? spect::sets_flags::CHUNK_START : 0) |
                                   ((first + cnt) % spect::CHUNK_SETS == 0 ? spect::sets_flags::CHUNK_END : 0));
    b.t_us = 1000000 + uint64_t(first) * 16715;
    b.data = enc.take_batch();
    c.items.push_back(b);
    first += cnt;
  }
  spect::Item e;
  e.k = spect::Item::K::Event;
  e.event.ds_epoch = EPOCH;
  e.event.n = sets - 1;
  e.event.kind = spect::ev::CLOSE;
  e.event.aid = spect::ev::NO_AID;
  c.items.push_back(e);
  c.last_n = sets - 1;
  for (const auto& it : c.items) c.bytes += it.bytes();
  return c;
}

struct TmpDir {
  fs::path p;
  explicit TmpDir(const char* tag) {
    std::error_code ec;
    p = fs::temp_directory_path(ec) / ("lansrv_b5_" + std::string(tag) + "_" + std::to_string(b5::unix_now()) + "_" +
                                      std::to_string(reinterpret_cast<uintptr_t>(this) & 0xFFFF));
    fs::remove_all(p, ec);
    fs::create_directories(p, ec);
  }
  ~TmpDir() {
    std::error_code ec;
    if (!p.empty() && p.filename().u8string().rfind("lansrv_b5_", 0) == 0) fs::remove_all(p, ec);
  }
  std::string s() const { return p.u8string(); }
};

std::vector<uint8_t> read_all(const fs::path& p) {
  const std::string t = lt::read_file(p.u8string());
  return std::vector<uint8_t>(t.begin(), t.end());
}

size_t b5r_count(const fs::path& d) {
  size_t n = 0;
  std::error_code ec;
  for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
    if (it->path().extension() == ".b5r") ++n;
  return n;
}

}  // namespace

TEST(replay_rec, splr_decoder_golden_vectors) {
  const std::string text = lt::read_file(rust_golden("splr_v1_vectors.txt"));
  int vectors = 0;
  std::string name, sha;
  size_t count = 0;
  std::vector<std::string> streams;
  for (const auto& l : lines_of(text)) {
    if (l.rfind("VECTOR ", 0) == 0) {
      name = l.substr(7);
      streams.clear();
    } else if (l.rfind("SETS ", 0) == 0) {
      count = std::stoul(l.substr(5));
    } else if (l.rfind("SHA256 ", 0) == 0) {
      sha = l.substr(7);
    } else if (l.rfind("ENCODED ", 0) == 0) {
      streams.push_back(l.substr(8));
    } else if (l.rfind("SINGLE_BATCH ", 0) == 0) {
      streams.push_back(l.substr(13));
    } else if (l == "END") {
      ++vectors;
      for (const auto& st : streams) {
        const std::vector<uint8_t> enc = lt::unhex(st);
        splr::Decoder d;
        std::vector<splr::Set> out;
        std::vector<uint8_t> canon;
        bool ok = true;
        for (size_t done = 0; done < count && ok;) {
          const size_t c = std::min<size_t>(count - done, splr::CHUNK_SETS_DEC);
          ok = d.decode(enc.data(), enc.size(), c, out) == splr::DecError::Ok;
          done += c;
        }
        CHECK(ok);
        for (const auto& s : out) s.canonical(&canon);
        if (sha_hex(canon) != sha) lt::fail(__FILE__, __LINE__, "vector " + name + ": canonical sha differs");
      }
    }
  }
  CHECK_EQ(vectors, 13);
}

TEST(replay_rec, splr_decoder_refuses_garbage) {
  splr::Decoder d;
  std::vector<splr::Set> out;
  const uint8_t junk[] = {0x20, 0x01, 0x05};   // a run first
  CHECK(d.decode(junk, sizeof junk, 1, out) != splr::DecError::Ok);
  d.reset();
  CHECK(d.decode(nullptr, 0, 0, out) == splr::DecError::Count);
  CHECK(d.decode(nullptr, 0, 601, out) == splr::DecError::Count);
}

TEST(replay_rec, file_frame_header_and_sanitising) {
  const b5::Capture cap = make_capture(700);
  b5::Refuse why = b5::Refuse::None;
  std::string detail;
  auto f = b5::build_file(cap, 1765800000, &why, &detail);
  CHECK(f.has_value());
  if (!f) return;
  const std::vector<uint8_t>& b = *f;
  CHECK(b.size() > 8 + 35);
  CHECK(std::memcmp(b.data(), "BLT2SRP2 ", 9) == 0);
  // trailer: 0x00, 32, 0, SHA-256 of everything before it
  const size_t body = b.size() - 35;
  CHECK_EQ(int(b[body]), 0);
  CHECK_EQ(int(b[body + 1]), 32);
  CHECK_EQ(int(b[body + 2]), 0);
  uint8_t sha[32];
  wmnet::sha256(b.data(), body, sha);
  CHECK(std::memcmp(sha, &b[body + 3], 32) == 0);
  // the header
  const auto nl = std::find(b.begin(), b.end(), '\n');
  CHECK(nl != b.end());
  const std::string head(b.begin() + 9, nl);
  blt2::app::json::Value v;
  CHECK(blt2::app::json::parse(head, v, nullptr));
  CHECK_EQ(v["format"].as_int(), 2);
  CHECK_EQ(v["rev"].as_int(), 1);
  CHECK_EQ(v["key"].as_string(), std::string("watch8"));
  CHECK_EQ(v["sets"].as_int(), 700);
  CHECK_EQ(v["ds_epoch"].as_int(), int64_t(EPOCH));
  CHECK_EQ(v["created_unix"].as_int(), 1765800000);
  CHECK_EQ(v["duration_ms"].as_int(), 11701);   // round(700 * 1000 / 59.8261)
  CHECK_EQ(v["watch"].as_string(), std::string("0102030405060708"));
  CHECK(!v.has("sim"));
  CHECK(!v.has("src"));
  CHECK(!v.has("by"));
  CHECK_EQ(v["engine"].as_string(), std::string("jit-a64"));
  CHECK_EQ(v["end"].as_string(), std::string("close"));
  CHECK_EQ(v["records"].as_int(), int64_t(1 + cap.items.size()));
  CHECK_EQ(v["players"].size(), size_t(2));
  CHECK_EQ(v["players"].items()[0]["name"].as_string(), std::string("Ali"));
  CHECK_EQ(v["players"].items()[1]["aid"].as_int(), 1);
  CHECK_EQ(v["players"].items()[1]["name"].as_string(), std::string("Ve\"li\xc3\xa7"));
  // serde's field order
  const char* order[] = {"format", "rev", "key", "match_id", "created_unix", "ds_epoch", "sets", "duration_ms", "sets_sha256",
                         "players", "watch", "engine", "end", "records"};
  CHECK_EQ(v.members().size(), sizeof order / sizeof order[0]);
  for (size_t i = 0; i < v.members().size() && i < sizeof order / sizeof order[0]; ++i) CHECK_EQ(v.members()[i].first, std::string(order[i]));
  // the records: SPEC_OPEN first, the count, no friend token, no real MAC, no SSID byte
  size_t p = static_cast<size_t>(nl - b.begin()) + 1, recs = 0;
  bool first_open = false, setup_clean = false, assoc_clean = false;
  while (p + 3 <= body) {
    const uint8_t t = b[p];
    const size_t len = b[p + 1] | (b[p + 2] << 8);
    const uint8_t* r = &b[p + 3];
    if (recs == 0) first_open = t == spect::srt::SPEC_OPEN;
    if (t == spect::srt::SPEC_SETUP) {
      setup_clean = len == 12 + spect::SETUP_BYTES;
      for (size_t aid = 0; aid < 8 && setup_clean; ++aid)
        for (size_t i = 0; i < 12; ++i) setup_clean = setup_clean && r[12 + 0x24 * aid + 0x18 + i] == 0;
    }
    if (t == spect::srt::SPEC_ASSOC) {
      const std::string hay(reinterpret_cast<const char*>(r), len);
      assoc_clean = hay.find(std::string("\x00\x09\xbf", 3)) == std::string::npos && hay.find('\x5a') == std::string::npos &&
                    hay.find(std::string("\x02\x00\xb5\x02\x00\x01", 6)) != std::string::npos;
    }
    p += 3 + len;
    ++recs;
  }
  CHECK_EQ(p, body);
  CHECK_EQ(recs, 1 + cap.items.size());
  CHECK(first_open);
  CHECK(setup_clean);
  CHECK(assoc_clean);
  // the match id is the documented hash of the setup's members / rule / seed and the set window
  b5::WalkResult w;
  std::string wd;
  CHECK(b5::walk_sets(cap, std::nullopt, &w, &wd));
  CHECK(w.window.has_value());
  const b5::Id id = b5::match_id(EPOCH, setup_block(), *w.window);
  CHECK_EQ(v["match_id"].as_string(), b5::hex(id.data(), 32));
  CHECK_EQ(v["sets_sha256"].as_string(), b5::hex(w.all.data(), 32));
  // the same capture and time: the same bytes
  auto f2 = b5::build_file(cap, 1765800000);
  CHECK(f2.has_value() && *f2 == b);
  // rev 2 / sim8
  auto fs8 = b5::build_file(make_capture(700, 0, true), 1765800000);
  CHECK(fs8.has_value());
  if (fs8) {
    const std::string h8(fs8->begin() + 9, std::find(fs8->begin(), fs8->end(), '\n'));
    CHECK(h8.find("\"rev\":2,\"key\":\"sim8\"") != std::string::npos);
    CHECK(h8.find("\"watch\":\"0102030405060708\",\"sim\":\"0908070605040302\",\"engine\"") != std::string::npos);
  }
}

TEST(replay_rec, refuses_short_bad_and_setupless) {
  b5::Refuse why = b5::Refuse::None;
  std::string d;
  CHECK(!b5::build_file(make_capture(600), 1, &why, &d).has_value());
  CHECK(why == b5::Refuse::TooShort);
  b5::Capture c = make_capture(700);
  c.items.erase(c.items.begin() + 1);   // the setup
  CHECK(!b5::build_file(c, 1, &why, &d).has_value());
  CHECK(why == b5::Refuse::NoSetup);
  c = make_capture(700);
  c.items.erase(c.items.begin() + 4);   // a gap in the sets
  CHECK(!b5::build_file(c, 1, &why, &d).has_value());
  CHECK(why == b5::Refuse::Bad);
  c = make_capture(700);
  c.items[3].data.back() ^= 0xFF;       // a damaged batch
  CHECK(!b5::build_file(c, 1, &why, &d).has_value());
}

TEST(replay_rec, store_outcomes_caps_and_rescan) {
  TmpDir td("store");
  // a leftover temporary file goes at open
  std::error_code ec;
  fs::create_directories(td.p / "tmp", ec);
  { FILE* f = std::fopen((td.p / "tmp" / "x.part").u8string().c_str(), "wb"); if (f) std::fclose(f); }
  b5::StoreConfig cfg;
  cfg.dir = td.s();
  cfg.max_files = 2;
  std::string err;
  auto st = b5::Store::open(cfg, &err, 1000);
  CHECK(st != nullptr);
  if (!st) return;
  CHECK_EQ(st->counters.tmp_removed, uint64_t(1));
  b5::Id id{};
  CHECK(st->ingest(make_capture(700), 2000, &id) == b5::Outcome::Stored);
  CHECK(fs::exists(td.p / (b5::hex(id.data(), 32) + ".b5r")));
  CHECK(st->ingest(make_capture(700), 2001) == b5::Outcome::Exists);
  CHECK(st->ingest(make_capture(690), 2002) == b5::Outcome::Exists);     // fewer sets: the stored one stays
  b5::Id id2{};
  {
    // the Switch's fsdev: rename never replaces an existing file; the extended recording still takes the file's place
    struct Seam {
      static int no_over(const char* from, const char* to) {
        std::error_code e;
        if (fs::exists(fs::u8path(to), e)) return -1;
        return std::rename(from, to);
      }
    };
    b5::testing::rename_fn = &Seam::no_over;
    CHECK(st->ingest(make_capture(800), 2003, &id2) == b5::Outcome::Extended);
    b5::testing::rename_fn = &std::rename;
  }
  CHECK(id2 == id);
  CHECK_EQ(st->entry(id)->sets, uint32_t(800));
  {
    std::error_code e;
    CHECK_EQ(uint64_t(fs::file_size(td.p / (b5::hex(id.data(), 32) + ".b5r"), e)), st->entry(id)->bytes);
    size_t parts = 0;
    for (const auto& de : fs::directory_iterator(td.p / "tmp", e)) parts += de.path().extension() == ".part";
    CHECK_EQ(parts, size_t(0));
  }
  // another stream after the id window under the same id: a conflict (sets 700.. differ; the window 64..663 is the same)
  b5::Capture other = make_capture(900);
  {
    // re-encode the tail with another variant from set 664 on: rebuild the capture with variant 1 and keep its batches
    // only where they start at or after 720 (a batch boundary) -- prefix up to 800 then differs
    b5::Capture v1 = make_capture(900, 1);
    for (size_t i = 0; i < other.items.size(); ++i)
      if (other.items[i].k == spect::Item::K::Batch && other.items[i].first_n >= 720 && other.items[i].first_n < 780)
        other.items[i] = v1.items[i];
  }
  b5::Refuse why;
  std::string d;
  // the replaced batch decodes in its own chunk position only when it starts the encoder's state the same way; it does not
  // here, so this capture is refused as bad or conflicts: either way it is not stored over the good one
  const b5::Outcome o = st->ingest(other, 2004);
  CHECK(o == b5::Outcome::Conflict || o == b5::Outcome::Refused);
  CHECK_EQ(st->entry(id)->sets, uint32_t(800));
  // the caps: a second and a third match; the oldest goes
  b5::Capture m2 = make_capture(700);
  m2.items[1].data[0x124] = 0x11;   // another seed: another match id
  b5::Capture m3 = make_capture(700);
  m3.items[1].data[0x124] = 0x22;
  b5::Id i2{}, i3{};
  CHECK(st->ingest(m2, 3000, &i2) == b5::Outcome::Stored);
  CHECK(st->ingest(m3, 3001, &i3) == b5::Outcome::Stored);
  CHECK_EQ(st->usage().first, size_t(2));
  CHECK(!st->entry(id).has_value());
  CHECK_EQ(b5r_count(td.p), size_t(2));
  // removed from outside: the rescan forgets it
  fs::remove(td.p / (b5::hex(i2.data(), 32) + ".b5r"), ec);
  st->rescan();
  CHECK_EQ(st->usage().first, size_t(1));
  CHECK_EQ(st->counters.removed_outside, uint64_t(1));
  // age: 90 days after its creation the file goes at the sweep
  st->sweep(3001 + 91ull * 86400);
  CHECK_EQ(st->usage().first, size_t(0));
  CHECK_EQ(b5r_count(td.p), size_t(0));
  // a new store over a folder with files loads them
  CHECK(st->ingest(make_capture(700), b5::unix_now()) == b5::Outcome::Stored);
  auto st2 = b5::Store::open(cfg, &err, b5::unix_now());
  CHECK(st2 != nullptr);
  if (st2) CHECK_EQ(st2->usage().first, size_t(1));
  // a byte cap smaller than a file: refused, nothing written
  TmpDir td2("cap");
  b5::StoreConfig c2;
  c2.dir = td2.s();
  c2.max_bytes = 100;
  auto st3 = b5::Store::open(c2, &err, 1);
  CHECK(st3 != nullptr);
  if (st3) {
    CHECK(st3->ingest(make_capture(700), 5) == b5::Outcome::Refused);
    CHECK_EQ(b5r_count(td2.p), size_t(0));
  }
}

TEST(replay_rec, writer_thread_offer_flush_budget) {
  TmpDir td("writer");
  b5::StoreConfig cfg;
  cfg.dir = td.s();
  std::string err;
  auto st = b5::Store::open(cfg, &err, b5::unix_now());
  CHECK(st != nullptr);
  if (!st) return;
  std::vector<std::string> logs;
  std::mutex lm;
  bool started = false;
  {
    b5::Writer w(std::move(st), [&] { started = true; }, [&](const std::string& l) {
      std::lock_guard<std::mutex> g(lm);
      logs.push_back(l);
    });
    CHECK(w.offer(make_capture(700)));
    w.flush();
    CHECK(started);
    CHECK_EQ(w.store_usage().first, size_t(1));
    CHECK_EQ(w.store_counters().stored, uint64_t(1));
    b5::Capture big = make_capture(700);
    big.bytes = b5::INFLIGHT_BYTES_MAX + 1;   // over the queue's byte budget: dropped, never blocks
    CHECK(!w.offer(std::move(big)));
    CHECK_EQ(w.dropped(), uint64_t(1));
    b5::Capture m2 = make_capture(700);
    m2.items[1].data[0x124] = 0x33;
    CHECK(w.offer(std::move(m2)));   // written by the destructor's drain at the latest
  }
  CHECK_EQ(b5r_count(td.p), size_t(2));
  std::lock_guard<std::mutex> g(lm);
  CHECK_EQ(logs.size(), size_t(2));
  if (!logs.empty()) CHECK(logs[0].rfind("[replays] stored ", 0) == 0);
  for (const auto& l : logs) CHECK(l.find("Ali") == std::string::npos);   // no names in the log
}

// 3.7 Y-CILA (P-YEREL-LANSRV REV-1, KI-3; P-YEREL-PARTI PP-2): a store from open_folder has read nothing yet; the writer reads
// it on its own thread (on_store, its first work), and while the store is busy (here: on_store held open) the relay
// thread's calls (offer, offer_point, queued_bytes) return at once instead of waiting for the store's lock.
TEST(replay_rec, writer_loads_off_thread_and_never_blocks_the_relay) {
  TmpDir td("writer_load");
  b5::StoreConfig cfg;
  cfg.dir = td.s();
  std::string err;
  {   // one stored match from an earlier run
    auto st = b5::Store::open(cfg, &err, b5::unix_now());
    CHECK(st != nullptr);
    if (!st) return;
    CHECK(st->ingest(make_capture(700), b5::unix_now()) == b5::Outcome::Stored);
  }
  { FILE* f = std::fopen((td.p / "tmp" / "left.part").u8string().c_str(), "wb"); if (f) std::fclose(f); }
  auto st = b5::Store::open_folder(cfg, &err);
  CHECK(st != nullptr);
  if (!st) return;
  CHECK_EQ(st->usage().first, size_t(0));   // nothing read on the caller's thread
  CHECK(fs::exists(td.p / "tmp" / "left.part"));
  std::mutex gm;
  std::condition_variable gcv;
  bool in_store = false, release = false;
  {
    b5::Writer w(std::move(st), nullptr, [](const std::string&) {}, [&](b5::Store& s) {
      {
        std::unique_lock<std::mutex> g(gm);
        in_store = true;
        gcv.notify_all();
        gcv.wait(g, [&] { return release; });
      }
      s.load(b5::unix_now());
    });
    {
      std::unique_lock<std::mutex> g(gm);
      CHECK(gcv.wait_for(g, std::chrono::seconds(10), [&] { return in_store; }));
    }
    // the store is busy on the writer's thread: the relay's calls must not wait for it
    auto relay_calls = std::async(std::launch::async, [&] {
      b5::Capture m2 = make_capture(700);
      m2.items[1].data[0x124] = 0x44;
      const bool ok = w.offer(std::move(m2));
      return ok && w.queued_bytes() > 0;
    });
    CHECK(relay_calls.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    {
      std::lock_guard<std::mutex> g(gm);
      release = true;
    }
    gcv.notify_all();
    CHECK(relay_calls.get());
    w.flush();
    CHECK_EQ(w.store_usage().first, size_t(2));     // the earlier match (loaded) and the new one
    CHECK_EQ(w.store_counters().loaded, uint64_t(1));
    CHECK_EQ(w.store_counters().tmp_removed, uint64_t(1));
    CHECK_EQ(w.queued_bytes(), size_t(0));
  }
  CHECK(!fs::exists(td.p / "tmp" / "left.part"));
  CHECK_EQ(b5r_count(td.p), size_t(2));
}

// ---- 3.7 Y-NOKTA: the round points beside the file (replay_points.h; the byte-for-byte equality with the Rust writer is the relay
// vector relay_seed_points.txt)

namespace {

// A B2DZ-shaped round-start container (replay_points.rs tests fake_box: only the header fields the module reads matter)
std::vector<uint8_t> fake_box(uint8_t kind, uint32_t epoch, uint32_t n, const uint8_t* base_sha, uint32_t base_n, uint8_t state,
                              size_t body) {
  std::vector<uint8_t> b(112 + body, 0);
  std::memcpy(b.data(), "B2DZ", 4);
  b[4] = 1;
  b[8] = kind;
  b[9] = 2;   // point R
  auto put = [&](size_t at, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[at + k] = static_cast<uint8_t>(v >> (8 * k));
  };
  put(12, epoch);
  put(16, n);
  std::memset(b.data() + 24, state, 32);
  if (base_sha) {
    put(56, epoch);
    put(60, base_n);
    std::memcpy(b.data() + 64, base_sha, 32);
  }
  put(108, static_cast<uint32_t>(b.size()));
  for (size_t i = 112; i < b.size(); ++i) b[i] = static_cast<uint8_t>((i - 112) * 31 + state);
  return b;
}

rpnt::PointBox pbox(std::vector<uint8_t> v, uint32_t e, uint32_t n) {
  return rpnt::PointBox{e, n, std::make_shared<const std::vector<uint8_t>>(std::move(v))};
}

// a full point, then a chain of deltas each against the point before (the relay's order)
std::vector<rpnt::PointBox> chain(uint32_t e) {
  uint8_t s1[32], s2[32], s3[32];
  std::memset(s1, 1, 32);
  std::memset(s2, 2, 32);
  std::memset(s3, 3, 32);
  return {pbox(fake_box(1, e, 100, nullptr, 0, 1, 3000), e, 100), pbox(fake_box(2, e, 900, s1, 100, 2, 400), e, 900),
          pbox(fake_box(2, e, 1800, s2, 900, 3, 500), e, 1800), pbox(fake_box(2, e, 2700, s3, 1800, 4, 300), e, 2700)};
}

size_t b5p_count(const fs::path& d) {
  size_t n = 0;
  std::error_code e;
  for (const auto& de : fs::directory_iterator(d, e)) n += de.path().extension() == ".b5p";
  return n;
}

}  // namespace

TEST(replay_rec, points_file_round_trip_and_refusals) {
  rpnt::Id id{};
  id.fill(9);
  const auto pts = chain(7);
  size_t dropped = 9;
  const auto f = rpnt::build(id, pts, &dropped);
  CHECK(f.has_value());
  if (!f) return;
  CHECK_EQ(dropped, size_t(0));
  std::string why;
  const auto p = rpnt::parse(*f, &why);
  CHECK(p.has_value());
  if (!p) return;
  CHECK(p->match_id == std::optional<rpnt::Id>(id));
  CHECK_EQ(p->entries.size(), size_t(4));
  CHECK(!p->entries[0].base.has_value());
  CHECK(p->entries[3].base == std::optional<size_t>(2));
  // every byte counts: a flipped byte anywhere is refused
  for (size_t at : {size_t(3), size_t(20), size_t(16 + 64 + 200), f->size() - 40, f->size() - 1}) {
    auto g = *f;
    g[at] ^= 1;
    CHECK(!rpnt::parse(g).has_value());
  }
  // the stream refuses what does not belong (order, base, kind, epoch) and keeps the rest
  auto s = rpnt::Stream::memory(7);
  CHECK(s->append(pts[0]) == rpnt::Skip::None);
  CHECK(s->append(pts[0]) == rpnt::Skip::Order);
  CHECK(s->append(pts[2]) == rpnt::Skip::NoBase);   // its base (900) is not in the stream
  CHECK(s->append(pbox(fake_box(1, 8, 950, nullptr, 0, 5, 50), 8, 950)) == rpnt::Skip::Order);
  CHECK(s->append(pbox(fake_box(1, 7, 950, nullptr, 0, 5, 50), 7, 951)) == rpnt::Skip::Container);   // key mismatch
  CHECK(s->append(pts[1]) == rpnt::Skip::None);
  CHECK_EQ(s->count(), size_t(2));
}

TEST(replay_rec, points_policy_full_every_and_close) {
  // relay_b5.rs PointTrack: first full at once, then each round start waits for its replay point; FULL_EVERY; close
  rpnt::Track t(7);
  std::vector<std::pair<uint32_t, bool>> out;   // (n, full)
  auto emit = [&](const rpnt::PointBox& p) {
    out.emplace_back(p.n, rpnt::check_box(p.ds_epoch, p.n, *p.data)->kind == rpnt::KIND_FULL);
    return true;
  };
  uint64_t sent = 0, dropped = 0;
  t.round_start(100, pbox(fake_box(1, 7, 100, nullptr, 0, 1, 100), 7, 100).data, emit, &sent, &dropped);
  for (uint32_t k = 2; k <= 10; ++k) {
    const uint32_t n = 100 * k;
    t.round_start(n, pbox(fake_box(1, 7, n, nullptr, 0, uint8_t(k), 100), 7, n).data, emit, &sent, &dropped);
    const std::optional<std::pair<uint32_t, uint32_t>> want_key = std::make_pair(7u, n);
    CHECK(t.pending_key() == want_key);
    const auto last = t.last();
    CHECK(last.has_value());
    if (!last) return;
    CHECK(t.replay_point(7, n, pbox(fake_box(2, 7, n, last->second.data(), last->first, uint8_t(k), 40), 7, n).data, emit, &sent,
                         &dropped));
  }
  // a replay point without its round start, or against another base: dropped
  CHECK(!t.replay_point(7, 1100, pbox(fake_box(2, 7, 1100, t.last()->second.data(), t.last()->first, 11, 40), 7, 1100).data, emit,
                        &sent, &dropped));
  t.round_start(1100, pbox(fake_box(1, 7, 1100, nullptr, 0, 11, 100), 7, 1100).data, emit, &sent, &dropped);
  CHECK(t.close(7, emit, &sent, &dropped));
  // 100 F, 200..800 D (7), 900 F (the eighth point after the full one), 1000 D, 1100 F (closed)
  std::vector<std::pair<uint32_t, bool>> want = {{100, true}, {200, false}, {300, false}, {400, false}, {500, false}, {600, false},
                                                 {700, false}, {800, false}, {900, true}, {1000, false}, {1100, true}};
  CHECK(out == want);
  CHECK_EQ(sent, uint64_t(11));
  CHECK_EQ(dropped, uint64_t(1));
}

TEST(replay_rec, store_writes_points_beside_the_file) {
  TmpDir td("points");
  b5::StoreConfig cfg;
  cfg.dir = td.s();
  std::string err;
  const uint64_t t0 = b5::unix_now();
  auto st = b5::Store::open(cfg, &err, t0);
  CHECK(st != nullptr);
  if (!st) return;
  for (const auto& p : chain(EPOCH)) st->point(1, p);
  CHECK_EQ(st->streams_usage().first, size_t(1));
  CHECK_EQ(st->counters.points_streamed, uint64_t(4));
  b5::Capture cap = make_capture(700);
  cap.points_room = 1;
  b5::Id id{};
  CHECK(st->ingest(cap, t0, &id) == b5::Outcome::Stored);
  const fs::path b5p = td.p / (b5::hex(id.data(), 32) + ".b5p");
  CHECK(fs::exists(b5p));
  CHECK_EQ(st->counters.points_written, uint64_t(1));
  CHECK_EQ(st->streams_usage().first, size_t(0));
  const auto e = st->entry(id);
  CHECK(e.has_value() && e->points.has_value());
  const auto pf = st->read_points(id);
  CHECK(pf.has_value());
  if (pf && e && e->points) {
    CHECK_EQ(uint64_t(pf->size()), e->points->first);
    CHECK_EQ(st->usage().second, e->bytes + e->points->first);
    // the same file as the in-memory build with the match id
    CHECK(*pf == *rpnt::build(id, chain(EPOCH)));
  }
  // a fresh store over the folder finds the points (by the trailer)
  {
    auto st2 = b5::Store::open(cfg, &err, b5::unix_now());
    CHECK(st2 != nullptr);
    if (st2) {
      const auto e2 = st2->entry(id);
      CHECK(e2.has_value() && e2->points.has_value());
    }
  }
  // a longer recording of the same match without points keeps the earlier `.b5p`
  CHECK(st->ingest(make_capture(800), t0 + 1) == b5::Outcome::Extended);
  CHECK(fs::exists(b5p));
  CHECK(st->entry(id)->points.has_value());
  // a stream of another epoch is dropped by the capture; a capture of another room's stream does not take it
  st->point(2, chain(EPOCH + 1)[0]);
  b5::Capture c2 = make_capture(700);
  c2.items[1].data[0x124] = 0x44;
  c2.points_room = 2;
  b5::Id id2{};
  CHECK(st->ingest(c2, t0 + 2, &id2) == b5::Outcome::Stored);
  CHECK(!fs::exists(td.p / (b5::hex(id2.data(), 32) + ".b5p")));
  CHECK_EQ(st->counters.streams_aborted, uint64_t(1));
  // the `.b5r` removed from outside: the rescan removes its `.b5p` too
  std::error_code ec;
  fs::remove(td.p / (b5::hex(id.data(), 32) + ".b5r"), ec);
  st->rescan();
  CHECK(!fs::exists(b5p));
  CHECK_EQ(b5p_count(td.p), size_t(0));
  // a stream without its capture is dropped by the idle sweep; an abort drops it at once
  st->point(3, chain(EPOCH)[0]);
  st->streams_sweep(b5::unix_now() + b5::STREAM_IDLE_SECS + 1);
  CHECK_EQ(st->streams_usage().first, size_t(0));
  st->point(4, chain(EPOCH)[0]);
  st->point_abort(4);
  CHECK_EQ(st->streams_usage().first, size_t(0));
  size_t parts = 0;
  for (const auto& de : fs::directory_iterator(td.p / "tmp", ec)) parts += de.path().extension() == ".part";
  CHECK_EQ(parts, size_t(0));
}

TEST(replay_rec, writer_keeps_points_and_captures_in_order) {
  TmpDir td("wpoints");
  b5::StoreConfig cfg;
  cfg.dir = td.s();
  std::string err;
  auto st = b5::Store::open(cfg, &err, b5::unix_now());
  CHECK(st != nullptr);
  if (!st) return;
  {
    b5::Writer w(std::move(st), nullptr, [](const std::string&) {});
    for (const auto& p : chain(EPOCH)) {
      b5::PointMsg m;
      m.room = 1;
      m.point = p;
      CHECK(w.offer_point(std::move(m)));
    }
    b5::Capture cap = make_capture(700);
    cap.points_room = 1;
    CHECK(w.offer(std::move(cap)));
    w.flush();
    CHECK_EQ(w.store_counters().points_written, uint64_t(1));
    // over the byte budget: refused (the relay starts the stream over with a full point)
    b5::PointMsg big;
    big.room = 2;
    big.point = pbox(std::vector<uint8_t>(b5::INFLIGHT_BYTES_MAX + 1, 0), EPOCH, 5);
    CHECK(!w.offer_point(std::move(big)));
  }
  CHECK_EQ(b5p_count(td.p), size_t(1));
}

// The device host's path (lan_host_switch.cpp -> InProcSpec::replay_dir): the server inside the app opens the folder, says so
// in its log, and a folder that cannot be made turns only the recording off (the room still starts). Port base + 20.
#include "inproc.h"
TEST(replay_rec, inproc_server_opens_the_folder) {
  const char* e = std::getenv("LANSRV_TEST_PORT_BASE");
  const int base = e && std::atoi(e) > 0 && std::atoi(e) < 65500 ? std::atoi(e) : 28430;
  TmpDir td("inproc");
  std::vector<std::string> lines;
  std::mutex lm;
  InProcSpec sp;
  sp.port = static_cast<uint16_t>(base + 20);
  sp.bind_ip = "127.0.0.1";
  sp.advertise_ip = "127.0.0.1";
  sp.console_caps = true;
  sp.voice = false;
  sp.replay_dir = (td.p / "lan_replays").u8string();
  sp.seed = true;   // 3.7 Y-CILA: the round points need the seed (the SeedHost answer says "points" with the recording)
  sp.log = [&](const std::string& l) {
    std::lock_guard<std::mutex> g(lm);
    lines.push_back(l);
  };
  auto said = [&](const char* what) {
    std::lock_guard<std::mutex> g(lm);
    for (const auto& l : lines)
      if (l.find(what) != std::string::npos) return true;
    return false;
  };
  {
    InProcServer s;
    std::string err;
    CHECK(s.start(sp, {}, &err));
    CHECK(fs::is_directory(td.p / "lan_replays" / "tmp"));
    CHECK(said("[blt2-lansrv] replays=on (at most 100 files / 256 MiB / 90 days;"));
    CHECK(s.describe().find(", points on,") != std::string::npos);
    s.stop();
    // 3.7 Y-CILA (KI-3): the folder's files were read on the writer's thread (its first work), and said
    CHECK(said("[blt2-lansrv] replays folder: 0 files, 0 KiB"));
  }
  // a plain file where the folder should be: the recording is off, the server runs
  { FILE* f = std::fopen((td.p / "blocked").u8string().c_str(), "wb"); if (f) std::fclose(f); }
  sp.replay_dir = (td.p / "blocked" / "lan_replays").u8string();
  {
    InProcServer s;
    std::string err;
    CHECK(s.start(sp, {}, &err));
    CHECK(s.running());
    CHECK(said("[blt2-lansrv] replays=off"));
    // 3.7 Y-CILA (Y-NOKTA REV-1): no recording, so the SeedHost answer does not offer round points
    CHECK(s.describe().find(", points off,") != std::string::npos);
    s.stop();
  }
  // without the return (rejoin off) nothing is recorded and nothing is said
  {
    std::lock_guard<std::mutex> g(lm);
    lines.clear();
  }
  sp.rejoin = false;
  sp.replay_dir = (td.p / "lan_replays2").u8string();
  {
    InProcServer s;
    std::string err;
    CHECK(s.start(sp, {}, &err));
    CHECK(!fs::exists(td.p / "lan_replays2"));
    CHECK(!said("replays="));
    s.stop();
  }
}
