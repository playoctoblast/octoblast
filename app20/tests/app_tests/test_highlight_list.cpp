// app20/tests/app_tests/test_highlight_list.cpp -- [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» in the player (docs/v36/G-ONE-CIKAN-2.md):
// the HLEV chunk (format_rev 6) written live and read back, the list fed during playback (jumps never count twice, a jump is
// never an event), the stored list equal to the fed one, the server's `.b5t` on the client (strict reader, the cache, the list
// field and the request line), and the UI rows. Synthetic data only: every file is generated here, the card values are made up.
#include <array>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/lobby_chan.h"
#include "app/replay/highlight_list.h"
#include "app/replay/highlight_play.h"
#include "app/replay/highlights.h"
#include "app/replay/replay_format.h"
#include "app/replay/replay_io.h"
#include "app/replay/server_replays.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::replay;
using namespace blt2::test;
namespace fs = std::filesystem;

namespace {

ReplayHeader hdr() {
  ReplayHeader h;
  h.app_version = "3.6.0";
  h.static_id = std::string(64, 'a');
  h.class_id = std::string(64, 'c');
  h.engine = "jit";
  h.channel = "test";
  h.created_unix = 1796000000;
  h.room_name = "Oda";
  h.room_kind = "lan";
  h.local_slots = {0};
  h.players = {ReplayPlayer{0, "P1"}, ReplayPlayer{1, "P2"}, ReplayPlayer{2, "P3"}, ReplayPlayer{3, "P4"}};
  h.input_delay_L = 2;
  return h;
}

UiKarne card(int players) {
  UiKarne k;
  k.live = true;
  k.game = 1;
  k.tracker = 7;
  k.n_players = players;
  k.round_open = true;
  k.round_key = 0x0100;
  for (int s = 0; s < players; ++s) k.seat[size_t(s)].present = true;
  return k;
}
void kill(UiKarne& k, int killer, int victim) {
  ++k.seat[size_t(killer)].kills;
  ++k.seat[size_t(killer)].kills_on[size_t(victim)];
  ++k.seat[size_t(victim)].deaths;
  k.death_killer[size_t(victim)] = int8_t(killer);
}

// a scripted match: the card after every set n of epoch 1 (n = 0..len-1); events at fixed sets
struct Script {
  std::vector<UiKarne> at;   // at[n] = the card after set n
};
Script script(uint32_t len) {
  Script s;
  UiKarne k = card(4);
  for (uint32_t n = 0; n < len; ++n) {
    if (n == 600) {   // a multi-kill of seat 0 (and a double death)
      kill(k, 0, 1);
      kill(k, 0, 2);
    }
    if (n == 1800) {   // a kick combo of seat 3
      kill(k, 3, 0);
      ++k.seat[3].kick_kills;
    }
    if (n == 3000) {   // another multi-kill, seat 2
      kill(k, 2, 0);
      kill(k, 2, 3);
    }
    if (n == 4200) kill(k, 1, 2);   // a lone kill: no event
    s.at.push_back(k);
  }
  return s;
}

std::vector<std::string> row_keys(const std::vector<hl::Row>& rows) {
  std::vector<std::string> v;
  for (const hl::Row& r : rows) {
    std::string s = std::to_string(r.start.n) + "-" + std::to_string(r.end.n) + ":" + std::to_string(r.round) + ":" + std::to_string(r.seats);
    for (hl::Kind k : r.kinds) s += std::string(":") + hl::kind_name(k);
    v.push_back(s);
  }
  return v;
}

void p16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(uint8_t(v));
  b.push_back(uint8_t(v >> 8));
}
void p32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
std::vector<uint8_t> unhex(const std::string& h) {
  std::vector<uint8_t> v;
  for (size_t i = 0; i + 1 < h.size(); i += 2) v.push_back(uint8_t(std::stoi(h.substr(i, 2), nullptr, 16)));
  return v;
}
// a `.b5t` as net/blt2-net/src/replay_talk.rs encode() writes it
std::vector<uint8_t> make_b5t(const std::string& id, uint32_t epoch, const std::vector<std::pair<uint32_t, uint8_t>>& e) {
  std::vector<uint8_t> b(reinterpret_cast<const uint8_t*>("BLT2STLK"), reinterpret_cast<const uint8_t*>("BLT2STLK") + 8);
  p16(b, 1);
  p16(b, 0);
  p32(b, epoch);
  const std::vector<uint8_t> idb = unhex(id);
  b.insert(b.end(), idb.begin(), idb.end());
  p32(b, uint32_t(e.size()));
  for (const auto& x : e) {
    p32(b, x.first);
    b.push_back(x.second);
  }
  const app::lchan::Key32 h = app::lchan::sha256(std::string(b.begin(), b.end()));
  b.insert(b.end(), h.begin(), h.end());
  return b;
}
std::string id_x(char c) { return std::string(64, c); }
void put_b5r(app::srep::Cache& c, const std::string& id, size_t bytes) {   // a cached ".b5r" stand-in (the cache never parses it again)
  std::string why;
  for (size_t o = 0; o < bytes; o += app::srep::kPartMax)
    CHECK(c.append(id, o, std::vector<uint8_t>(std::min(app::srep::kPartMax, bytes - o), 7), &why));
  fs::rename(fs::path(c.part_path_of(id)), fs::path(c.path_of(id)));
}

}  // namespace

TEST(hl2_hlev_chunk_round_trip_and_refusals) {
  const std::vector<HlPrim> v = {{0, 1, 5, 0, 1}, {1, 1, 5, 1, 0}, {4, 1, 9, 2, -1}, {5, 2, 0, 2, -1}};
  const fmt::Bytes b = fmt::encode_hlev(v);
  CHECK_EQ(b.size(), size_t(3 + 11 * 4));
  std::vector<HlPrim> back;
  CHECK(fmt::decode_hlev(b.data(), b.size(), &back));
  CHECK(back == v);
  std::vector<HlPrim> none;
  fmt::Bytes bad = b;
  bad[0] = 4;   // a future version
  CHECK(!fmt::decode_hlev(bad.data(), bad.size(), &none));
  CHECK(!fmt::decode_hlev(b.data(), b.size() - 1, &none));   // the length must match the count
  bad = b;
  bad[3] = 6;   // what out of range
  CHECK(!fmt::decode_hlev(bad.data(), bad.size(), &none));
  bad = b;
  bad[3 + 9] = 8;   // seat out of range
  CHECK(!fmt::decode_hlev(bad.data(), bad.size(), &none));
  const fmt::Bytes bb = fmt::encode_hlev({{0, 1, 9, 0, 1}, {0, 1, 5, 0, 1}});
  CHECK(!fmt::decode_hlev(bb.data(), bb.size(), &none));   // keys never go back
  CHECK(none.empty());
  // [3.7 P-ANLAR] a chunk with a bomb's history is version 2 (a 3.6 reader leaves it out), any other one stays version 1
  CHECK_EQ(int(b[0]), 1);
  const std::vector<HlPrim> bombs = {{0, 1, 5, 0, 1}, {6, 1, 5, 2, 1}, {7, 1, 5, 3, 1}};
  const fmt::Bytes b2 = fmt::encode_hlev(bombs);
  CHECK_EQ(int(b2[0]), 2);
  back.clear();   // (the decoder adds to the list)
  CHECK(fmt::decode_hlev(b2.data(), b2.size(), &back) && back == bombs);
  bad = b2;
  bad[0] = 1;   // such entries in a version 1 chunk: refused
  CHECK(!fmt::decode_hlev(bad.data(), bad.size(), &none));
  bad = b2;
  bad[3] = 8;   // version 2 does not know who gets the key
  CHECK(!fmt::decode_hlev(bad.data(), bad.size(), &none));
  // [3.7 P-VIDEO2] version 3 does
  const std::vector<HlPrim> keys = {{8, 1, 5, 4, -1}, {4, 1, 5, 4, -1}, {5, 1, 60, 4, -1}, {8, 1, 900, 2, 2}};
  const fmt::Bytes b3 = fmt::encode_hlev(keys);
  CHECK_EQ(int(b3[0]), 3);
  back.clear();
  CHECK(fmt::decode_hlev(b3.data(), b3.size(), &back) && back == keys);
  bad = b3;
  bad[3] = 9;
  CHECK(!fmt::decode_hlev(bad.data(), bad.size(), &none));
  // the largest chunk stays below a rev-5 reader's 64 KiB "unknown chunk" cap
  CHECK(3 + 11 * fmt::kMaxHlPerChunk < (64u << 10));
}

TEST(hl2_recorder_sink_writes_the_live_detector_rev6) {
  Scratch sc("hl2_rec");
  const std::string path = (sc.dir / "r.blt2rep").u8string();
  auto sink = std::make_shared<RecorderSink>(path, hdr());
  session::ReplaySeedPoint sp;
  sp.ds_epoch = 1, sp.next_n = 0, sp.frame = 1;
  sink->identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
  sink->seed(sp, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(512, 1)}});
  const Script s = script(5000);
  UiKarne none;   // a card of no game (game 0): never compared
  sink->karne(none);
  for (uint32_t n = 0; n < 5000; ++n) {
    session::ReplaySet v;
    v.ds_epoch = 1, v.n = n, v.frame = 1 + n, v.recv_bitmap = 3, v.data_len = 2;
    v.data.assign(4, uint8_t(n));
    sink->set(v);
    sink->karne(s.at[n]);   // after the step, as the host does
  }
  std::string e;
  CHECK(sink->finish(true, &e));
  CHECK_EQ(sink->hl_prims(), uint64_t(4 + 3 + 4 + 2));   // (kill+death) x2, kill+death+kick kill, (kill+death) x2, kill+death
  Reader r;
  CHECK(r.open(path));
  CHECK_EQ(r.header().format_rev, kFormatRev);
  CHECK_EQ(r.highlights_refused(), 0u);
  CHECK_EQ(r.highlights().size(), size_t(13));
  // keyed by the set the card changed after: the multi-kill's four primitives at set 600 (the card read after set 600 put)
  CHECK_EQ(r.highlights()[0].n, 600u);
  CHECK_EQ(r.highlights()[0].ds_epoch, 1u);
  // the file plays as before: every tick, in order
  ReplayTick t;
  uint32_t n = 0;
  while (r.next(&t)) CHECK_EQ(t.n, n++);
  CHECK_EQ(n, 5000u);
  // the player's list is complete at open and names the two multi-kills and the kick combo
  ReaderSource src;
  CHECK(src.open(path, &e));
  CHECK(src.highlights_complete());
  hl::Playback pb;
  pb.open_device(src);
  CHECK(pb.on() && pb.complete());
  bool multi = false, kick = false;
  for (const hl::Row& row : pb.rows()) {
    for (hl::Kind k : row.kinds) {
      multi = multi || k == hl::Kind::MultiKill;
      kick = kick || k == hl::Kind::KickKill;
    }
  }
  CHECK(multi && kick);
  UiReplayPlayer pl;
  pb.fill(pl);
  CHECK_EQ(pl.hl_state, 2);
  CHECK_EQ(pl.highlights.size(), pb.rows().size());
}

// [3.7 P-ANLAR] the whole way of events 10 and 14: the live card -> RecorderSink -> file -> Playback, without «Analiz»
TEST(hl2_recorded_bomb_history_gives_duel_and_combo_at_open) {
  Scratch sc("hl2_bombs");
  const std::string path = (sc.dir / "r.blt2rep").u8string();
  auto sink = std::make_shared<RecorderSink>(path, hdr());
  session::ReplaySeedPoint sp;
  sp.ds_epoch = 1, sp.next_n = 0, sp.frame = 1;
  sink->identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
  sink->seed(sp, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(512, 1)}});
  UiKarne k = card(4);
  hl::Detector live;
  sink->karne(UiKarne{});
  live.update(k, {1, 0});
  auto bomb = [&](int victim, std::vector<UiBombLink> links) {
    UiBombKill& b = k.bomb_kills[k.bomb_kills_total % uint32_t(kBombKillRing)];
    b = UiBombKill{};
    b.victim = int8_t(victim);
    for (const UiBombLink& l : links) b.link[b.n++] = l;
    ++k.bomb_kills_total;
  };
  for (uint32_t n = 0; n < 4000; ++n) {
    session::ReplaySet v;
    v.ds_epoch = 1, v.n = n, v.frame = 1 + n, v.recv_bitmap = 3, v.data_len = 2;
    v.data.assign(4, uint8_t(n));
    sink->set(v);
    if (n == 1000) {   // 0 kicks, 1 kicks back, 0 kicks again: the bomb kills 2
      kill(k, 0, 2);
      ++k.seat[0].kick_kills;
      bomb(2, {{0, false}, {1, false}, {0, false}});
    }
    if (n == 2500) {   // 1 throws, 3 kicks: the bomb kills 0
      kill(k, 3, 0);
      ++k.seat[3].kick_kills;
      ++k.seat[1].throw_kills;
      bomb(0, {{1, true}, {3, false}});
    }
    sink->karne(k);
    live.update(k, {1, n});
  }
  std::string e;
  CHECK(sink->finish(true, &e));
  std::vector<HlPrim> want;
  for (const hl::PrimEv& p : live.prims()) want.push_back(hl::to_stored(p));
  CHECK_EQ(want.size(), size_t(3 + 3 + 4 + 2));
  CHECK_EQ(sink->hl_prims(), uint64_t(want.size()));   // nothing dropped on the way to the file
  ReaderSource src;
  CHECK(src.open(path, &e));
  CHECK(src.highlights_complete());
  CHECK(src.highlights() == want);
  hl::Playback pb;
  pb.open_device(src);
  CHECK(pb.on() && pb.complete());
  int duel = 0, combo = 0, plain = 0;
  for (const hl::Row& row : pb.rows()) {
    for (hl::Kind x : row.kinds) {
      duel += x == hl::Kind::KickDuel;
      combo += x == hl::Kind::MixedCombo;
      plain += x == hl::Kind::KickKill || x == hl::Kind::ThrowKill;
    }
    CHECK(row.star);
  }
  CHECK_EQ(duel, 1);
  CHECK_EQ(combo, 1);
  CHECK_EQ(plain, 0);   // told by the duel / the combo
  // the recorder refuses what no detector writes
  Recorder rec;
  CHECK(rec.start((sc.dir / "x.blt2rep").u8string(), hdr(), &e));
  ReplayTick t;
  t.ds_epoch = 1, t.n = 0, t.frame = 1, t.recv_bitmap = 3, t.data_len = 2;
  t.data.assign(4, 1);
  rec.put_tick(t);
  rec.put_hl({{uint8_t(hl::kPrimLast), 1, 0, 0, 1}, {uint8_t(uint8_t(hl::kPrimLast) + 1), 1, 0, 0, 1}});
  CHECK_EQ(rec.hl_prims(), uint64_t(1));
  CHECK(rec.finish(true, &e));
}

TEST(hl2_rev5_file_feeds_the_list_and_matches_the_stored_one) {
  const Script s = script(5000);
  // the stored list (what a rev-6 file gives at open)
  hl::Detector live;
  for (uint32_t n = 0; n < 5000; ++n) live.update(s.at[n], {1, n});
  std::vector<hl::PrimEv> stored;
  for (const hl::PrimEv& e : live.prims()) stored.push_back(hl::from_stored(hl::to_stored(e)));
  hl::List a;
  a.set_round_starts({{1, 100}, {1, 2500}});
  a.set_stored(stored);
  // the fed list: one read every 3 sets (a 1x playback reads the card once per presented frame; the host may fold steps)
  hl::List b;
  b.set_round_starts({{1, 100}, {1, 2500}});
  for (uint32_t n = 0; n < 5000; n += 3) b.feed(s.at[n], {1, n}, 1, n >= 2500 ? 2 : n >= 100 ? 1 : 0);
  b.feed(s.at[4999], {1, 4999}, 1, 2);
  CHECK(a.complete() && !b.complete());
  CHECK_EQ(b.prims(), a.prims());
  const auto ra = row_keys(a.rows(0)), rb = row_keys(b.rows(100));
  CHECK(!ra.empty());
  CHECK(ra.size() == rb.size());
  for (size_t i = 0; i < ra.size() && i < rb.size(); ++i) CHECK_EQ(rb[i].substr(rb[i].find(':')), ra[i].substr(ra[i].find(':')));
  // rounds by the recording's round starts: the first multi-kill (set 600) is in round 1, at 8 s ((600 - 5 s lead - 100) / 59.8)
  bool found = false;
  for (const hl::Row& r : a.rows(0))
    if (r.start.n < 600 && r.end.n >= 600) {
      found = true;
      CHECK_EQ(r.round, 1);
      CHECK_EQ(r.at_s, uint32_t(double(r.start.n - 100) / hl::kSetsPerSecond));
    }
  CHECK(found);
}

TEST(hl2_jumps_never_count_twice_and_a_jump_is_no_event) {
  const Script s = script(5000);
  hl::List l;
  l.set_round_starts({{1, 100}, {1, 2500}});
  // play 0..2000 (the first multi-kill and the kick combo), jump back to round 1 (a state load: loads 1 -> 2) and play it again,
  // jump forward past 3000 (the second multi-kill is skipped: loads 3), play to the end
  uint32_t loads = 1;
  for (uint32_t n = 0; n <= 2000; n += 2) l.feed(s.at[n], {1, n}, loads, 1);
  const size_t after_first = l.prims();
  CHECK_EQ(after_first, size_t(4 + 3));
  ++loads;
  for (uint32_t n = 100; n <= 2000; n += 2) l.feed(s.at[n], {1, n}, loads, 1);
  CHECK_EQ(l.prims(), after_first);   // the same stretch again: nothing new
  CHECK_EQ(l.skipped(), uint64_t(4 + 3));   // seen again by the second stretch's detector, left out
  ++loads;
  for (uint32_t n = 3300; n < 5000; n += 2) l.feed(s.at[n], {1, n}, loads, 2);
  // the jump over 3000 brought the card's counts from 2000 to 3300 at once: not an event; the lone kill at 4200 is
  CHECK_EQ(l.prims(), after_first + 2);
  CHECK_EQ(l.segments(), uint64_t(3));
  // a later playback of the skipped stretch adds it
  ++loads;
  for (uint32_t n = 2500; n <= 3300; n += 2) l.feed(s.at[n], {1, n}, loads, 2);
  CHECK_EQ(l.prims(), after_first + 2 + 4);
  // the same multi-kill is in the rows once
  int multi = 0;
  for (const hl::Row& r : l.rows(1000))
    for (hl::Kind k : r.kinds) multi += k == hl::Kind::MultiKill;
  CHECK_EQ(multi, 2);
}

TEST(hl2_a_restored_card_starts_a_new_stretch) {
  hl::List l;
  UiKarne k = card(4);
  for (uint32_t n = 0; n < 100; ++n) l.feed(k, {1, n}, 1, 1);
  // a new tracker serial (a state restored mid-match: the card comes back with other counts) without a load counter change
  kill(k, 0, 1);
  kill(k, 0, 2);
  k.tracker = 8;
  for (uint32_t n = 100; n < 200; ++n) l.feed(k, {1, n}, 1, 1);
  CHECK_EQ(l.prims(), size_t(0));
  CHECK_EQ(l.segments(), uint64_t(2));
  // a new game: from zero counts, its kills count
  UiKarne g2 = card(4);
  g2.game = 2;
  g2.tracker = 8;
  for (uint32_t n = 200; n < 210; ++n) l.feed(g2, {1, n}, 1, 2);
  kill(g2, 3, 1);
  l.feed(g2, {1, 210}, 1, 2);
  CHECK_EQ(l.prims(), size_t(2));
}

// [3.7 P-ANALIZ] (ONE-CIKAN-KONUSMA, H-426): talk decorates events, it never makes a row; the rounds a playback reports are learned
TEST(hl2_no_talk_only_rows_and_server_rounds_learned) {
  hl::List l;
  std::vector<TalkMark> t;
  for (uint32_t c = 0; c < 3; ++c) {   // three bursts of two seats talking, a minute apart
    t.push_back({1, 1000 + c * 3600, 0x03});
    t.push_back({1, 1000 + c * 3600 + 400, 0x00});
  }
  l.set_talk(t);
  CHECK(l.rows(0).empty());
  // a server replay without points: the rounds the playback reports become the round starts; two kills inside the first burst
  UiKarne k = card(4);
  for (uint32_t n = 0; n < 1300; ++n) {
    if (n == 1050) {
      kill(k, 0, 1);
      kill(k, 0, 2);
    }
    l.feed(k, {1, n}, 0, n >= 800 ? 1 : 0);
  }
  CHECK_EQ(l.round_starts(), size_t(1));
  CHECK_EQ(l.round_of({1, 900}), 1);
  const auto& rows = l.rows(10);
  CHECK_EQ(rows.size(), size_t(1));
  CHECK(!rows[0].kinds.empty() && rows[0].round == 1 && rows[0].star && !rows[0].talk && rows[0].talkers == 0x03);
}

TEST(hl2_server_talk_reader_is_strict) {
  const std::string id = id_x('b');
  const std::vector<std::pair<uint32_t, uint8_t>> e = {{10, 1}, {10, 3}, {250, 2}, {900, 0}};
  const std::vector<uint8_t> f = make_b5t(id, 3, e);
  CHECK_EQ(f.size(), size_t(52 + 5 * 4 + 32));
  app::srep::Talk t;
  std::string why;
  CHECK(app::srep::parse_talk(f, id, &t, &why));
  CHECK_EQ(t.ds_epoch, 3u);
  CHECK(t.entries == e);
  CHECK(!app::srep::parse_talk(f, id_x('c'), &t, &why));   // another match
  std::vector<uint8_t> bad = f;
  bad[52 + 4] ^= 1;   // a mask changed: the hash fails
  CHECK(!app::srep::parse_talk(bad, id, &t, &why));
  CHECK(!app::srep::parse_talk(std::vector<uint8_t>(f.begin(), f.end() - 1), id, &t, &why));
  CHECK(!app::srep::parse_talk(make_b5t(id, 3, {{5, 1}, {4, 0}}), id, &t, &why));   // keys never go back
  bad = f;
  bad[8] = 2;   // a future version
  CHECK(!app::srep::parse_talk(bad, id, &t, &why));
  CHECK(!app::srep::parse_talk(make_b5t(id, 3, {}), id, &t, &why));   // no entries
}

TEST(hl2_server_talk_cache_keeps_it_with_its_replay) {
  Scratch sc("hl2-cache");
  const std::string dir = (sc.dir / "server_replays").u8string();
  app::srep::Cache c(dir, 100000, 10);
  const std::string id = id_x('a');
  const std::vector<uint8_t> f = make_b5t(id, 3, {{10, 1}, {20, 0}});
  const std::string sha = app::lchan::hex(f.data() + f.size() - 32, 32);
  std::string why;
  CHECK(!c.store_talk(id, sha, f, nullptr, &why));   // no replay file: no markers
  put_b5r(c, id, 1000);
  CHECK(!c.store_talk(id, std::string(64, '0'), f, nullptr, &why));   // not the announced hash
  CHECK(!c.has_talk(id));
  app::srep::Talk t;
  CHECK(c.store_talk(id, sha, f, &t, &why));
  CHECK(c.has_talk(id));
  CHECK_EQ(t.entries.size(), size_t(2));
  app::srep::Talk back;
  CHECK(c.read_talk(id, &back));
  CHECK(back.entries == t.entries);
  CHECK_EQ(c.stats().files, 1);   // bytes only, never a file
  CHECK_EQ(c.stats().bytes, uint64_t(1000 + f.size()));
  c.remove(id);   // leaves with its replay
  CHECK(!c.has_talk(id));
  // an orphan goes at the next eviction; a damaged one is removed when read
  put_b5r(c, id_x('2'), 500);
  write_file(fs::path(c.talk_path_of(id_x('9'))), std::string(84, 'o'));
  c.evict(id_x('2'));
  CHECK(!fs::exists(fs::path(c.talk_path_of(id_x('9')))));
  write_file(fs::path(c.talk_path_of(id_x('2'))), std::string(84, 'x'));
  CHECK(!c.read_talk(id_x('2'), nullptr));
  CHECK(!c.has_talk(id_x('2')));
  // the open-time read in the player: the markers become talk rows of a server replay
  CHECK(c.store_talk(id, sha, f, nullptr, &why) == false);   // its replay is gone
}

TEST(hl2_server_list_field_and_request_line) {
  const std::string id = id_x('b');
  CHECK_EQ(app::srep::get_request(id, 5), "{\"GetReplay\":{\"id\":\"" + id + "\",\"offset\":5}}");   // the 3.5 line
  CHECK_EQ(app::srep::get_request(id, 5, false, true), "{\"GetReplay\":{\"id\":\"" + id + "\",\"offset\":5,\"talk\":true}}");
  app::ClientRequest r;
  r.kind = app::ClientRequest::Kind::GetReplay;
  r.replay_id = id;
  r.replay_offset = 5;
  r.replay_talk = true;
  CHECK_EQ(app::to_json_line(r), app::srep::get_request(id, 5, false, true));
  auto item = [&](const std::string& extra) {
    return "{\"ReplayList\":{\"items\":[{\"id\":\"" + id +
           "\",\"created_unix\":1795000000,\"duration_ms\":412345,\"sets\":24669,\"players\":[{\"aid\":0,\"name\":\"Ali\"}],\"bytes\":54321,"
           "\"watch\":\"b12ecbfed8451c64\",\"engine\":\"jit-a64\"" +
           extra + "}],\"page\":0,\"more\":false,\"total\":1}}";
  };
  app::srep::List l;
  std::string why;
  CHECK(app::srep::parse_list(item(""), 0, &l, &why) == app::srep::Err::None);
  CHECK(l.items.size() == 1 && l.items[0].talk == 0);
  CHECK(app::srep::parse_list(item(",\"points\":1234,\"talk\":89"), 0, &l, &why) == app::srep::Err::None);
  CHECK(l.items.size() == 1 && l.items[0].talk == 89 && l.items[0].points == 1234);
  CHECK(app::srep::parse_list(item(",\"talk\":88"), 0, &l, &why) == app::srep::Err::Bad);   // below one entry
  CHECK(app::srep::parse_list(item(",\"talk\":82005"), 0, &l, &why) == app::srep::Err::Bad);
  CHECK(app::srep::parse_list(item(",\"talk\":\"x\""), 0, &l, &why) == app::srep::Err::Bad);
}

TEST(hl2_server_playback_list_and_rows_ui) {
  app::srep::Points pts;
  pts.ds_epoch = 4;
  pts.entries.push_back(app::srep::PointEntry{100, 1, -1, 0, 0});
  pts.entries.push_back(app::srep::PointEntry{3000, 2, 0, 0, 0});
  app::srep::Talk talk;
  talk.ds_epoch = 4;
  talk.entries = {{4000, 0x05}, {4400, 0x00}};
  hl::Playback pb;
  pb.open_server(&pts, &talk);
  CHECK(pb.on() && !pb.complete());
  UiReplayPlayer pl;
  pb.fill(pl);
  CHECK_EQ(pl.hl_state, 1);
  CHECK_EQ(pl.highlights.size(), size_t(0));   // [3.7 P-ANALIZ] the talk at 4000 alone makes no row
  // the playback grows it: a multi-kill in round 1 (keys of the server file's session)
  UiKarne k = card(4);
  session::ReplayProgress p;
  p.started = true;
  p.key_valid = true;
  p.key_e = 4;
  for (uint32_t n = 0; n < 900; n += 2) {
    if (n == 700) {
      kill(k, 1, 2);
      kill(k, 1, 3);
    }
    p.key_n = n;
    p.round = n >= 100 ? 1 : 0;
    pb.feed(k, p, 0, double(n));
  }
  pb.fill(pl);
  CHECK_EQ(pl.highlights.size(), size_t(1));
  hl::Key at;
  int round = 0;
  bool multi_row = false;
  for (int i = 0; i < 1; ++i) {
    CHECK(pb.row_start(i, &at, &round));
    if (round == 1) {
      multi_row = true;
      CHECK(at.n < 700 && at.n >= 700 - hl::kEventLead);
    }
  }
  CHECK(multi_row);
  CHECK(!pb.row_start(1, &at));
  CHECK(pb.rows_json().find("\"multi_kill\"") != std::string::npos);
}
