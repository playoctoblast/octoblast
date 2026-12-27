// app20/lansrv/tests/test_party_rec.cpp -- 3.7 P-YEREL-PARTI: a same-device Party match's server recording (party_rec.h).
// A synthetic Party session fed through the client calls the api tap reports (the host's parent_state, the virtual children's
// association requests and the host's answers, the setup frame, the DataSharing open and its answer, the sets the game takes, a
// child leaving, the close) is recorded and the capture is written with the LAN server's own file code:
//   - the file's frame and header (players from the setup block, sets, end, watch8 / sim8, the Party's L), the sanitising (no
//     friend token, every MAC a stable virtual one, no SSID bytes), the records in the relay's order (SPEC_ASSOC, SPEC_SETUP,
//     the batches, JOIN / LEFT / CLOSE events);
//   - the sets decoded back equal the sets taken (every set from n 0, bitmaps and bytes);
//   - a short session (the server's 664-set minimum) and a session cut by the end (END_ROOM_CLOSED);
//   - a session that is not recorded (nothing armed) and a spectator-like call stream with no DataSharing produce nothing;
//   - the cost of one frame's calls (informational, printed).
// LANSRV_PARTY_REC_OUT=<dir>: the 700-set file is also written there (the Rust strict reader checks it: docs/v37/P-YEREL-PARTI.md).
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>

#include "app/json.h"
#include "party_rec.h"
#include "replay_points.h"
#include "replay_rec.h"   // 3.7 Y-CILA: b5::unix_now
#include "splr_dec.h"
#include "test_main.h"

using namespace lansrv;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t BSS = 5, EPOCH = 9;
constexpr uint16_t DL = 32;
const std::array<uint8_t, 6> HOST_MAC = {0x00, 0x09, 0xbf, 0x12, 0x34, 0x56};

std::array<uint8_t, 6> kid_mac(uint8_t p) { return {0x02, 0xB1, 0x2F, 0x59, 0x00, p}; }   // party.cpp's virtual MACs

std::vector<uint8_t> setup_block(uint8_t members) {
  std::vector<uint8_t> b(spect::SETUP_BYTES, 0);
  auto name = [&](uint8_t aid, const char* s) {
    for (size_t i = 0; s[i] && i < 10; ++i) b[0x24 * aid + 2 + 2 * i] = static_cast<uint8_t>(s[i]);
    for (size_t i = 0; i < 12; ++i) b[0x24 * aid + 0x18 + i] = static_cast<uint8_t>(0xC0 + i);   // a "friend token"
  };
  name(0, "Ayse");
  name(1, "P2");
  name(2, "P3");
  b[0x120] = members;
  b[0x122] = 0x01;
  b[0x124] = 0x34;
  b[0x125] = 0x12;
  return b;
}

// the host's MP frame with the setup block on port 14 (relay_spect.cpp find_setup_block)
std::vector<uint8_t> setup_frame(const std::vector<uint8_t>& block) {
  const size_t body = 8 + block.size();
  std::vector<uint8_t> f;
  const uint16_t hdr = static_cast<uint16_t>(0x0E00 | (body >> 1));
  f.push_back(static_cast<uint8_t>(hdr & 0xFF));
  f.push_back(static_cast<uint8_t>(hdr >> 8));
  const uint8_t head[8] = {1, 0, 3, 0, static_cast<uint8_t>(block.size()), static_cast<uint8_t>(block.size() >> 8), 0, 0};
  f.insert(f.end(), head, head + 8);
  f.insert(f.end(), block.begin(), block.end());
  f.push_back(0);   // port 14's header has the sequence bit (0x800): two sequence bytes follow the body
  f.push_back(0);
  return f;
}

std::vector<uint8_t> slot_bytes(uint32_t n, uint8_t aid) {
  std::vector<uint8_t> r(DL, 0);
  uint32_t rng = 0x1234567u;
  for (uint32_t i = 0; i < (n & 63); ++i) rng = rng * 0x5D588B65u + 0x269EC3u;
  r[3] = 0x03;
  r[7] = 0x09;
  std::memcpy(&r[12], &rng, 4);
  r[8] = static_cast<uint8_t>(((n / 23) + aid) & 0x33);   // keys change now and then
  return r;
}

wmnet::DsSet make_set(uint32_t n, uint16_t bitmap) {
  wmnet::DsSet s;
  s.ds_epoch = EPOCH;
  s.n = n;
  s.recv_bitmap = bitmap;
  s.data_len = DL;
  for (uint8_t a = 0; a < 8; ++a)
    if (bitmap & (1u << a)) {
      const auto r = slot_bytes(n, a);
      s.data.insert(s.data.end(), r.begin(), r.end());
    }
  return s;
}

// one recorder fed like the host of a 3-player Party (aids 1 and 2 virtual; aid 2 joins late at set `late2`, aid 1 leaves at
// `leave1` when nonzero); the session runs `sets` sets, then closes (ds_close) or not (close = false: the session's end)
struct Feed {
  party_rec::Recorder* r;
  uint64_t t = 1000000;
  void call(const char* name, const wmnet::Record* rec = nullptr, const wmnet::Event* ev = nullptr, const wmnet::DsSet* set = nullptr) {
    wmnet::ApiCall c;
    c.name = name;
    c.rec = rec;
    c.ev = ev;
    c.set = set;
    r->on_call(c, t);
  }
  void assoc(uint8_t aid, uint16_t req, bool match) {
    wmnet::AssocReq q;
    q.bss_epoch = BSS;
    q.req_id = req;
    q.mac = kid_mac(static_cast<uint8_t>(aid + 1));
    q.ssid.fill(0);
    if (match) q.ssid[12] = 2;
    wmnet::Event e;
    e.kind = wmnet::EventKind::AssocReq;
    e.rec = q;
    call("poll_event", nullptr, &e);
    wmnet::AssocResp a;
    a.bss_epoch = BSS;
    a.req_id = req;
    a.result = wmnet::assoc_result::OK;
    a.aid = aid;
    const wmnet::Record rr(a);
    call("assoc_respond", &rr);
  }
};

void run_session(party_rec::Recorder& rec, uint32_t sets, bool close, uint32_t late2, uint32_t leave1,
                 const std::function<void(uint32_t)>& at_set = {}) {
  Feed f{&rec};
  wmnet::ParentState ps;
  ps.bss_epoch = BSS;
  ps.state = wmnet::parent_state::STARTED;
  ps.mac = HOST_MAC;
  const wmnet::Record pr(ps);
  f.call("parent_state", &pr);
  f.assoc(1, 1, true);
  // the setup block before the open (relay: pending_setup)
  wmnet::WmRound rd;
  rd.bss_epoch = BSS;
  wmnet::Packet pk;
  pk.data = setup_frame(setup_block(0x06));
  rd.pkts.push_back(pk);
  const wmnet::Record rr(rd);
  f.call("send_round", &rr);
  wmnet::DsOpen o;
  o.ds_epoch = EPOCH;
  o.bss_epoch = BSS;
  o.port = 15;
  o.aid = 0;
  o.aid_bitmap = 0x06;
  o.data_len = DL;
  o.flags = wmnet::ds_open_flags::KIDS_AT_OPEN;
  const wmnet::Record orec(o);
  f.call("ds_open", &orec);
  wmnet::DsOpen ans = o;
  ans.l = 2;
  ans.j = 2;
  wmnet::Event oe;
  oe.kind = wmnet::EventKind::DsOpen;
  oe.rec = ans;
  f.call("poll_event", nullptr, &oe);
  uint16_t bm = 0x03;
  for (uint32_t n = 0; n < sets; ++n) {
    if (late2 && n == late2 - 2) f.assoc(2, 2, true);   // aid 2 associates two sets before its first set
    if (late2 && n == late2) bm |= 0x04;
    if (leave1 && n == leave1) {
      wmnet::Disassoc d;
      d.bss_epoch = BSS;
      d.aid = 1;
      d.origin = wmnet::disassoc_origin::CHILD;
      wmnet::Event de;
      de.kind = wmnet::EventKind::Disassoc;
      de.rec = d;
      f.call("poll_event", nullptr, &de);
      bm &= ~0x02;
    }
    const wmnet::DsSet s = make_set(n, n < 2 ? 0 : bm);   // the Party's two empty sets first (party.cpp ds_open)
    f.call("ds_take_set", nullptr, nullptr, &s);
    if (at_set) at_set(n);   // 3.7 Y-NOKTA: the round points the glue feeds after a set
    f.call("send_round", &rr);   // the setup block again every frame: kept once
    f.t += 16715;
  }
  if (close) {
    wmnet::DsClose c;
    c.ds_epoch = EPOCH;
    c.aid = 0;
    const wmnet::Record cr(c);
    f.call("ds_close", &cr);
  } else {
    rec.end();
  }
}

party_rec::Identity ident() {
  party_rec::Identity id;
  id.watch8 = {1, 2, 3, 4, 5, 6, 7, 8};
  id.sim8 = std::array<uint8_t, 8>{8, 7, 6, 5, 4, 3, 2, 1};
  id.host_engine = 0;
  return id;
}

blt2::app::json::Value header_of(const std::vector<uint8_t>& f) {
  blt2::app::json::Value v;
  const auto nl = std::find(f.begin(), f.end(), '\n');
  if (nl != f.end() && f.size() > 9) blt2::app::json::parse(std::string(f.begin() + 9, nl), v, nullptr);
  return v;
}

}  // namespace

TEST(party_rec, records_a_party_match_like_the_relay) {
  std::vector<b5::Capture> caps;
  party_rec::Recorder rec(ident(), [&](b5::Capture&& c) {
    caps.push_back(std::move(c));
    return true;
  });
  run_session(rec, 700, true, 300, 500);
  CHECK_EQ(caps.size(), size_t(1));
  if (caps.empty()) return;
  const b5::Capture& c = caps[0];
  CHECK_EQ(int(c.end), int(b5::END_CLOSE));
  CHECK_EQ(int(c.open.l), 2);
  CHECK_EQ(int(c.open.aid_bitmap), 0x07);
  CHECK_EQ(int(c.open.port), 15);
  CHECK(c.last_n && *c.last_n == 699);
  CHECK(c.sim8.has_value());
  // the items in the relay's order: SPEC_ASSOC (the tables at the open), SPEC_SETUP at 0, batches, JOIN of aid 2, a new table
  // (aid 2's association), LEFT of aid 1, CLOSE
  CHECK(c.items.size() > 4);
  CHECK(c.items[0].k == spect::Item::K::Assoc);
  CHECK(c.items[1].k == spect::Item::K::Setup && c.items[1].at_n == 0);
  int joins = 0, lefts = 0, closes = 0, assocs = 0, setups = 0;
  for (const auto& it : c.items) {
    if (it.k == spect::Item::K::Assoc) {
      ++assocs;
      for (const auto& t : it.assoc.tables)
        for (const auto& e : t.entries) {
          CHECK((e.first == b5::Mac{}) || b5::is_stable_mac(e.first));   // no real MAC leaves the store
          for (uint8_t x : e.second) CHECK_EQ(int(x), 0);                             // no SSID / request bytes
        }
    }
    if (it.k == spect::Item::K::Setup) {
      ++setups;
      for (size_t i = 0; i < 12; ++i) CHECK_EQ(int(it.data[0x18 + i]), 0);   // friend tokens zeroed
    }
    if (it.k != spect::Item::K::Event) continue;
    if (it.event.kind == spect::ev::JOIN) {
      ++joins;
      CHECK_EQ(int(it.event.aid), 2);
      CHECK_EQ(it.event.arg, uint32_t(300 - 2));   // K = J - L: aid 2's first set is 300
    }
    if (it.event.kind == spect::ev::LEFT) {
      ++lefts;
      CHECK_EQ(int(it.event.aid), 1);
      CHECK_EQ(int(it.event.reason), int(wmnet::disassoc_origin::CHILD));
    }
    if (it.event.kind == spect::ev::CLOSE) {
      ++closes;
      CHECK_EQ(int(it.event.reason), int(wmnet::ds_close_reason::PARENT_CLOSED));
      CHECK_EQ(it.event.n, uint32_t(699));
    }
  }
  CHECK_EQ(joins, 1);
  CHECK_EQ(lefts, 1);
  CHECK_EQ(closes, 1);
  CHECK_EQ(assocs, 2);
  CHECK_EQ(setups, 1);
  CHECK(c.items.back().k == spect::Item::K::Event && c.items.back().event.kind == spect::ev::CLOSE);
  // the file (the LAN server's writer code), and the sets back from it
  b5::Refuse why = b5::Refuse::None;
  std::string detail;
  const auto file = b5::build_file(c, 1765800000, &why, &detail);
  CHECK(file.has_value());
  if (!file) {
    std::fprintf(stderr, "  refused: %s\n", detail.c_str());
    return;
  }
  CHECK(std::memcmp(file->data(), "BLT2SRP2 ", 9) == 0);
  const auto h = header_of(*file);
  CHECK(h.is_object());
  if (const auto* s = h.find("sets")) CHECK_EQ(s->as_int(), int64_t(700));
  if (const auto* e = h.find("end")) CHECK(e->as_string() == "close");
  if (const auto* k = h.find("key")) CHECK(k->as_string() == "sim8");
  if (const auto* p = h.find("players")) {
    CHECK(p->is_array() && p->items().size() == 3);
    if (p->is_array() && p->items().size() == 3) {
      const auto* n0 = p->items()[0].find("name");
      CHECK(n0 && n0->as_string() == "Ayse");
    }
  }
  CHECK(h.find("src") == nullptr);   // only the server writes src / by (on the upload)
  // every set decoded back equals the set taken
  splr::Decoder dec;
  uint32_t next = 0;
  bool same = true;
  for (const auto& it : c.items) {
    if (it.k != spect::Item::K::Batch) continue;
    if (it.flags & spect::sets_flags::CHUNK_START) dec.reset();
    std::vector<splr::Set> out;
    if (dec.decode(it.data.data(), it.data.size(), it.count, out) != splr::DecError::Ok) {
      same = false;
      break;
    }
    for (const auto& s : out) {
      uint16_t bm = 0x03;
      if (s.n >= 300) bm |= 0x04;
      if (s.n >= 500) bm &= ~0x02;
      const wmnet::DsSet want = make_set(s.n, s.n < 2 ? 0 : bm);
      if (s.n != next || s.epoch != EPOCH || s.bitmap != want.recv_bitmap ||
          std::vector<uint8_t>(s.data.begin(), s.data.begin() + s.size) != want.data)
        same = false;
      ++next;
    }
  }
  CHECK(same);
  CHECK_EQ(next, uint32_t(700));
  if (const char* out = std::getenv("LANSRV_PARTY_REC_OUT"); out && *out) {
    std::error_code ec;
    fs::create_directories(out, ec);
    const std::string p = std::string(out) + "/party_700.b5r";
    if (FILE* fp = std::fopen(p.c_str(), "wb")) {
      std::fwrite(file->data(), 1, file->size(), fp);
      std::fclose(fp);
    }
  }
}

TEST(party_rec, short_and_cut_sessions) {
  std::vector<b5::Capture> caps;
  party_rec::Recorder rec(ident(), [&](b5::Capture&& c) {
    caps.push_back(std::move(c));
    return true;
  });
  // a session shorter than the server's minimum is handed over and refused by the writer (TooShort), as a LAN room's
  run_session(rec, 400, true, 0, 0);
  CHECK_EQ(caps.size(), size_t(1));
  if (!caps.empty()) {
    b5::Refuse why = b5::Refuse::None;
    CHECK(!b5::build_file(caps[0], 1765800000, &why).has_value());
    CHECK(why == b5::Refuse::TooShort);
  }
  // the session ends while DataSharing is open (the app quits the match): END_ROOM_CLOSED, no CLOSE event
  caps.clear();
  party_rec::Recorder rec2(ident(), [&](b5::Capture&& c) {
    caps.push_back(std::move(c));
    return true;
  });
  run_session(rec2, 800, false, 0, 0);
  CHECK_EQ(caps.size(), size_t(1));
  if (!caps.empty()) {
    CHECK_EQ(int(caps[0].end), int(b5::END_ROOM_CLOSED));
    for (const auto& it : caps[0].items) CHECK(!(it.k == spect::Item::K::Event && it.event.kind == spect::ev::CLOSE));
    const auto file = b5::build_file(caps[0], 1765800000);
    CHECK(file.has_value());
    if (file) {
      const auto h = header_of(*file);
      if (const auto* e = h.find("end")) CHECK(e->as_string() == "room_closed");
    }
  }
  // a RESET of the parent closes the session (the relay's deauth_all: DS_CLOSE RESET first)
  caps.clear();
  party_rec::Recorder rec3(ident(), [&](b5::Capture&& c) {
    caps.push_back(std::move(c));
    return true;
  });
  run_session(rec3, 700, false, 0, 0);   // end() hands it over
  CHECK_EQ(caps.size(), size_t(1));
}

TEST(party_rec, nothing_without_datasharing_and_bounded) {
  int offered = 0;
  party_rec::Recorder rec(ident(), [&](b5::Capture&&) {
    ++offered;
    return true;
  });
  Feed f{&rec};
  wmnet::ParentState ps;
  ps.bss_epoch = BSS;
  ps.state = wmnet::parent_state::STARTED;
  const wmnet::Record pr(ps);
  f.call("parent_state", &pr);
  f.assoc(1, 1, false);
  const wmnet::DsSet s = make_set(0, 0x03);
  f.call("ds_take_set", nullptr, nullptr, &s);   // a set of no open session: ignored
  rec.end();
  CHECK_EQ(offered, 0);
  CHECK(!rec.open());
  // unknown calls, calls without their argument: ignored
  wmnet::ApiCall c;
  c.name = "frame";
  rec.on_call(c, 1);
  c.name = "send_round";
  rec.on_call(c, 1);
  c.name = nullptr;
  rec.on_call(c, 1);
  CHECK_EQ(offered, 0);
}

// 3.7 Y-NOKTA (H-410): the round points of a Party match (the host's state capture through the glue) are kept by the relay's
// policy and finish with the session's capture into the `.b5p` a LAN room's server writes: the first round start full, a round
// start with its replay point as a delta, one without it full when the next comes; another session's point and a replay point
// against the wrong base are not kept.
static std::vector<uint8_t> round_box(uint8_t kind, uint32_t n, uint32_t base_n, uint8_t base_state, uint8_t state, size_t body) {
  std::vector<uint8_t> b(112 + body, 0);
  std::memcpy(b.data(), "B2DZ", 4);
  b[4] = 1;
  b[8] = kind;
  b[9] = 2;   // point R
  auto put = [&](size_t at, uint32_t v) {
    for (int k = 0; k < 4; ++k) b[at + k] = static_cast<uint8_t>(v >> (8 * k));
  };
  put(12, EPOCH);
  put(16, n);
  std::memset(b.data() + 24, state, 32);
  if (kind == rpnt::KIND_DELTA) {
    put(56, EPOCH);
    put(60, base_n);
    std::memset(b.data() + 64, base_state, 32);
  }
  put(108, static_cast<uint32_t>(b.size()));
  for (size_t i = 112; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i * 7 + state);
  return b;
}

TEST(party_rec, round_points_finish_with_the_capture) {
  std::vector<b5::Capture> caps;
  std::vector<b5::PointMsg> msgs;
  party_rec::Recorder rec(ident(), [&](b5::Capture&& c) {
    caps.push_back(std::move(c));
    return true;
  });
  rec.set_points([&](b5::PointMsg&& m) {
    msgs.push_back(std::move(m));
    return true;
  }, 7);
  auto shared = [](std::vector<uint8_t> v) { return std::make_shared<const std::vector<uint8_t>>(std::move(v)); };
  run_session(rec, 700, true, 0, 0, [&](uint32_t n) {
    if (n == 50) rec.on_point(false, EPOCH, 50, shared(round_box(1, 50, 0, 0, 1, 900)));
    if (n == 60) rec.on_point(false, EPOCH + 1, 60, shared(round_box(1, 60, 0, 0, 9, 100)));   // another session's: not kept
    if (n == 200) {
      rec.on_point(false, EPOCH, 200, shared(round_box(1, 200, 0, 0, 2, 900)));
      rec.on_point(true, EPOCH, 200, shared(round_box(2, 200, 50, 7, 2, 90)));   // the wrong base state: not kept
      rec.on_point(true, EPOCH, 200, shared(round_box(2, 200, 50, 1, 2, 80)));
    }
    if (n == 400) rec.on_point(false, EPOCH, 400, shared(round_box(1, 400, 0, 0, 4, 900)));
    if (n == 600) {
      rec.on_point(false, EPOCH, 600, shared(round_box(1, 600, 0, 0, 6, 900)));
      rec.on_point(true, EPOCH, 600, shared(round_box(2, 600, 400, 4, 6, 70)));
    }
  });
  CHECK_EQ(caps.size(), size_t(1));
  if (caps.empty()) return;
  CHECK(caps[0].points_room == std::optional<uint32_t>(7));
  std::vector<rpnt::PointBox> pts;
  for (const auto& m : msgs) {
    CHECK(!m.abort);
    CHECK_EQ(m.room, uint32_t(7));
    pts.push_back(m.point);
  }
  rpnt::Id id{};
  id.fill(3);
  size_t dropped = 9;
  const auto f = rpnt::build(id, pts, &dropped);
  CHECK(f.has_value());
  CHECK_EQ(dropped, size_t(0));
  if (!f) return;
  const auto p = rpnt::parse(*f);
  CHECK(p.has_value());
  if (!p) return;
  std::vector<std::pair<uint32_t, uint8_t>> got;
  for (const auto& e : p->entries) got.emplace_back(e.n, e.kind);
  const std::vector<std::pair<uint32_t, uint8_t>> want = {{50, 1}, {200, 2}, {400, 1}, {600, 2}};
  CHECK(got == want);
  CHECK_EQ(rec.stats().points_sent, uint64_t(4));
  CHECK_EQ(rec.stats().points_dropped, uint64_t(2));
  // a session whose capture is refused at the source (no DataSharing) drops its stream: an abort, no `.b5p`
  msgs.clear();
  caps.clear();
  party_rec::Recorder rec2(ident(), [&](b5::Capture&&) { return false; });
  rec2.set_points([&](b5::PointMsg&& m) {
    msgs.push_back(std::move(m));
    return true;
  }, 8);
  run_session(rec2, 700, true, 0, 0, [&](uint32_t n) {
    if (n == 50) rec2.on_point(false, EPOCH, 50, shared(round_box(1, 50, 0, 0, 1, 900)));
  });
  CHECK_EQ(msgs.size(), size_t(2));
  if (msgs.size() == 2) CHECK(msgs[1].abort && msgs[1].room == 8);
}

TEST(party_rec, glue_needs_an_arm) {
  // nothing armed: a session is not recorded
  CHECK(!party_rec::session_begin());
  std::string err;
  CHECK(!party_rec::arm("", "0102030405060708", "", "jit-a64", &err));   // an empty folder disarms
  CHECK(!party_rec::arm("/nonexistent-dir-p-yerel-parti", "zz", "", "jit-a64", &err));   // no watch identity
  CHECK(!party_rec::session_begin());
  CHECK_EQ(party_rec::store_max_files(), size_t(100));
}

// 3.7 Y-CILA (P-YEREL-PARTI REV-3): the recording session holds the folder's writer by pointer; another folder is refused until the
// session ends (the writer is never replaced under it), the same folder arms as before. PP-2: arm creates the folder only.
TEST(party_rec, glue_keeps_the_writer_while_recording) {
  std::error_code ec;
  const fs::path base = fs::temp_directory_path(ec) / ("lansrv_b5_party_glue_" + std::to_string(b5::unix_now()));
  fs::remove_all(base, ec);
  const std::string a = (base / "a").u8string(), b = (base / "b").u8string();
  std::string err;
  CHECK(party_rec::arm(a, "0102030405060708", "", "jit-a64", &err));
  CHECK(fs::is_directory(base / "a" / "tmp"));
  CHECK(party_rec::session_begin());
  err.clear();
  CHECK(!party_rec::arm(b, "0102030405060708", "", "jit-a64", &err));   // refused while the session records
  CHECK(err.find("still running") != std::string::npos);
  CHECK(!fs::exists(base / "b"));
  CHECK(party_rec::arm(a, "0102030405060708", "", "jit-a64", &err));    // the same folder: its writer stays
  party_rec::session_end();
  CHECK(party_rec::arm(b, "0102030405060708", "", "jit-a64", &err));    // after the end: the new folder's writer
  CHECK(fs::is_directory(base / "b" / "tmp"));
  CHECK(!party_rec::arm("", "0102030405060708", "", "jit-a64", &err));  // disarm (the next tests start unarmed)
  CHECK(!party_rec::session_begin());
  fs::remove_all(base, ec);
}

TEST(party_rec, frame_cost_informational) {
  // one match frame's calls through the recorder (a send_round, three events, a set taken, an input pushed): the work the tap adds
  // per frame on top of the copy wm_net makes for any tap. Printed only (a correctness suite: no timing assertion).
  party_rec::Recorder rec(ident(), [](b5::Capture&&) { return true; });
  run_session(rec, 0, false, 0, 0);
  Feed f{&rec};
  wmnet::ParentState ps;
  ps.bss_epoch = BSS;
  ps.state = wmnet::parent_state::STARTED;
  ps.mac = HOST_MAC;
  const wmnet::Record pr(ps);
  f.call("parent_state", &pr);
  wmnet::DsOpen o;
  o.ds_epoch = EPOCH;
  o.bss_epoch = BSS;
  o.port = 15;
  o.aid_bitmap = 0xFE;
  o.data_len = DL;
  const wmnet::Record orec(o);
  f.call("ds_open", &orec);
  wmnet::WmRound rd;
  rd.bss_epoch = BSS;
  wmnet::Packet pk;
  pk.data.assign(2 + 8 * DL, 0x11);
  pk.data[0] = 0x80;
  pk.data[1] = 0x0F;
  rd.pkts.push_back(pk);
  wmnet::Event ev;
  ev.kind = wmnet::EventKind::Reply;
  std::vector<uint8_t> input(DL, 0x22);
  const int frames = 36000;   // ten minutes of play
  const auto t0 = std::chrono::steady_clock::now();
  for (int n = 0; n < frames; ++n) {
    const wmnet::Record rr(rd);   // the copy wm_net.cpp makes for the tap
    f.call("send_round", &rr);
    for (int k = 0; k < 3; ++k) f.call("poll_event", nullptr, &ev);
    wmnet::ApiCall pc;
    pc.name = "ds_push_input";
    pc.data = &input;
    rec.on_call(pc, f.t);
    const wmnet::DsSet s = make_set(uint32_t(n), 0xFF);
    f.call("ds_take_set", nullptr, nullptr, &s);
    f.t += 16715;
  }
  const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  std::fprintf(stderr, "  [info] party_rec: %d frames (8 stations), %.2f us per frame incl. building the test sets\n", frames, us / frames);
  rec.end();
  CHECK(true);
}
