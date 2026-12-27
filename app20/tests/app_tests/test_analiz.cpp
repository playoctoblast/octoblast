// app20/tests/app_tests/test_analiz.cpp -- [3.7 P-ANALIZ] «Analiz» (docs/v37/P-ANALIZ.md, owner ruling 375): the talk window and the star
// rule, the rows without talk-only moments, the result file (strict, versioned, pruned, dropped with its replay), which older
// builds' recordings are accepted, and the app's flow (request, progress, done, cancel, refusals, delete). Synthetic data only.
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "app/lobby_chan.h"   // sha256
#include "app/replay/analysis.h"
#include "app/replay/highlight_list.h"
#include "app/replay/highlight_play.h"
#include "app/replay/replay_index.h"
#include "app/replay/replay_io.h"
#include "app/replay/replay_store.h"
#include "app/replay/server_replays.h"
#include "app/replay/sim_older.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
using namespace blt2::replay;
namespace fs = std::filesystem;

namespace {

hl::Event ev(hl::Kind kind, uint32_t first, uint32_t last, int score, int round = 1, uint8_t seats = 1) {
  hl::Event e;
  e.kind = kind;
  e.first = {1, first};
  e.last = {1, last};
  e.score = score;
  e.round = round;
  e.seats = seats;
  return e;
}
void reseal(std::vector<uint8_t>* b) {   // the hash at the end, made right again after an edit
  const lchan::Key32 h = lchan::sha256(std::string(b->begin(), b->end() - 32));
  std::copy(h.begin(), h.end(), b->end() - 32);
}
std::vector<TalkMark> talk(std::initializer_list<std::pair<uint32_t, uint8_t>> l, uint32_t epoch = 1) {
  std::vector<TalkMark> v;
  for (const auto& x : l) v.push_back(TalkMark{epoch, x.first, x.second});
  return v;
}
hl::AnalysisResult result(const std::string& content, uint64_t size) {
  hl::AnalysisResult r;
  r.kind = hl::SourceKind::Device;
  r.content = content;
  r.replay_size = size;
  for (uint32_t i = 0; i < 4; ++i) {
    HlPrim p;
    p.ds_epoch = 1;
    p.n = 600 + i / 2;
    p.what = uint8_t(i % 2);
    p.seat = uint8_t(i % 2 ? 2 + i / 2 : 0);
    p.other = uint8_t(i % 2 ? 0 : 1 + i / 2);
    r.prims.push_back(p);
  }
  r.round_starts = {{1, 100}, {1, 2500}};
  r.end = {1, 5000};
  r.sets = 4900;
  r.updates = 4900;
  r.wall_ms = 1234;
  r.ended = true;
  return r;
}

class Plat final : public PlatformServices {
 public:
  double t = 100.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct Rig {
  test::Scratch dir;
  Plat plat;
  std::unique_ptr<AppMachine> m;
  explicit Rig(const std::string& name, bool analysis = true) : dir(name) {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    cfg.video_export = true;
    cfg.replay_analysis = analysis;
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path replays() const { return dir.dir / "data" / "replays"; }
  std::string make_replay(const std::string& file, const std::string& kind = "lan", uint8_t salt = 0) {
    fs::create_directories(replays());
    const std::string path = test::S(replays() / file);
    ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = kind;
    h.created_unix = 1792000000;
    h.local_slots = {1};
    h.players = {ReplayPlayer{0, "Ayşe"}, ReplayPlayer{1, "Mert"}};
    RecorderSink s(path, h);
    s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplaySeedPoint at;
    at.ds_epoch = 1;
    at.next_n = 1;
    at.frame = 100;
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
    s.seed(at, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(4096, uint8_t(0x5A + salt))},
                session::ReplayBlob{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())},
                session::ReplayBlob{"meta", std::vector<uint8_t>(meta.begin(), meta.end())}});
    for (uint32_t n = 1; n <= 40; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 1;
      st.n = n;
      st.frame = 100 + n;
      st.recv_bitmap = 3;
      st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7};
      s.set(st);
    }
    CHECK(s.finish(true));
    return path;
  }
  std::string toast_tr() {
    const UiFrameInput in = m->snapshot();
    return in.toasts.empty() ? std::string() : in.toasts.back().text.tr;
  }
  const UiReplayEntry* row(const UiFrameInput& in, const std::string& path) const {
    for (const UiReplayEntry& e : in.replay.list.entries)
      if (e.path == path) return &e;
    return nullptr;
  }
};

}  // namespace

// ── the window and the star ─────────────────────────────────────────────────────────────────────────────────────────

TEST(analiz_talk_window_is_2s_before_to_6s_after) {
  const uint32_t at = 10000, lead = hl::kStarLead, tail = hl::kStarTail, need = hl::kStarOverlap;
  CHECK(lead >= 118 && lead <= 121 && tail >= 357 && tail <= 361 && need >= 88 && need <= 91);   // sets of 2 s, 6 s, 1.5 s
  auto star = [&](uint32_t from, uint32_t to, uint8_t mask) { return hl::talk_around(talk({{from, mask}, {to, 0}}), {1, at}, {1, at}); };
  // exactly the needed overlap inside the window: a star; one set less: none
  CHECK(star(at, at + need, 0x07).big);
  CHECK(!star(at, at + need - 1, 0x07).big);
  // the window's two ends: talk that ends where it starts, or starts where it ends, does not count; partly inside counts its part
  CHECK_EQ(star(at - lead - 500, at - lead, 0x03).overlap, 0u);
  CHECK_EQ(star(at + tail, at + tail + 500, 0x03).overlap, 0u);
  CHECK_EQ(star(at - lead - 500, at - lead + 30, 0x03).overlap, 30u);
  CHECK_EQ(star(at + tail - 40, at + tail + 500, 0x03).overlap, 40u);
  // an event that lasts (a multi-kill over 3 s): the tail counts from its last kill
  CHECK(hl::talk_around(talk({{at + tail + 20, 0x15}, {at + tail + 20 + need, 0}}), {1, at}, {1, at + 180}).big);
  CHECK(!hl::talk_around(talk({{at + tail + 20, 0x15}, {at + tail + 20 + need, 0}}), {1, at}, {1, at}).big);
  // marks of another epoch are not this moment's
  CHECK_EQ(hl::talk_around(talk({{at, 0x03}, {at + 400, 0}}, 2), {1, at}, {1, at}).overlap, 0u);
  // an event at the very start of an epoch (no underflow)
  CHECK(hl::talk_around(talk({{0, 0x07}, {400, 0}}), {1, 5}, {1, 5}).big);
}

TEST(anlar_a_lot_of_talk_needs_three_seats_and_overlap) {   // ruling 387
  const uint32_t at = 10000;
  // one person talking through the whole window: named, nothing else
  hl::TalkAround t = hl::talk_around(talk({{at - 100, 0x04}, {at + 350, 0}}), {1, at}, {1, at});
  CHECK(!t.big && t.talkers == 0x04 && t.overlap == 0);
  // three people one after the other (never at once): all named, not enough
  t = hl::talk_around(talk({{at - 100, 0x01}, {at + 100, 0x02}, {at + 200, 0x04}, {at + 300, 0}}), {1, at}, {1, at});
  CHECK(!t.big && t.talkers == 0x07 && t.overlap == 0);
  // two people at once through the whole window: not enough
  t = hl::talk_around(talk({{at - 100, 0x03}, {at + 350, 0}}), {1, at}, {1, at});
  CHECK(!t.big && t.talkers == 0x03 && t.overlap > hl::kStarOverlap);
  // three people, never three at once; the overlap comes in pieces, from different pairs
  t = hl::talk_around(talk({{at, 0x03}, {at + 50, 0x01}, {at + 100, 0x05}, {at + 150, 0}}), {1, at}, {1, at});
  CHECK(t.big && t.overlap == 100u && t.talkers == 0x07);
  // a blip of a third seat is not a talker of the moment
  t = hl::talk_around(talk({{at, 0x03}, {at + 100, 0x0B}, {at + 100 + hl::kTalkerMin - 1, 0x03}, {at + 200, 0}}), {1, at}, {1, at});
  CHECK(!t.big && t.talkers == 0x03);
  // the epoch's last mask fades (nobody said they stopped: the recording ended): at most kTalkSmooth sets of it count
  t = hl::talk_around(talk({{at, 0x03}}), {1, at}, {1, at});
  CHECK(t.overlap <= hl::kTalkSmooth);
  // no talk at all
  t = hl::talk_around({}, {1, at}, {1, at});
  CHECK(!t.big && t.talkers == 0);
}

TEST(anlar_rows_in_the_matchs_order_with_stars) {
  const std::vector<hl::Event> e = {ev(hl::Kind::DoubleDeath, 1000, 1010, 2, 1), ev(hl::Kind::KickKill, 5000, 5000, 2, 1), ev(hl::Kind::DoubleDeath, 9000, 9000, 9, 2),
                                    ev(hl::Kind::StealExit, 15000, 15000, 2, 3)};
  // three talk at the third event and once where nothing happened (20000..20600), two at the last one
  const std::vector<TalkMark> t = talk({{8950, 0x07}, {9200, 0}, {14950, 0x03}, {15200, 0}, {20000, 0x0F}, {20600, 0}});
  std::vector<hl::Clip> c = hl::rank_events(e, t, 100);
  CHECK_EQ(c.size(), size_t(4));   // no row for the talk at 20000
  for (size_t i = 0; i < c.size(); ++i) CHECK(!c[i].events.empty() && c[i].rank == int(i + 1) && c[i].kinds.size() == 1 && c[i].counts.size() == 1);
  CHECK(!c[0].star && !c[0].talk && c[0].kinds[0] == hl::Kind::DoubleDeath);                        // starless by itself
  CHECK(c[1].star && !c[1].talk && c[1].kinds[0] == hl::Kind::KickKill);                            // a big event needs no talk
  CHECK(c[2].star && c[2].talk && c[2].talkers == 0x07 && c[2].kinds[0] == hl::Kind::DoubleDeath);  // lifted by the talk
  CHECK(!c[3].star && !c[3].talk && c[3].talkers == 0x03);                                          // two are named, no star
  c = hl::rank_events(e, {}, 100);
  CHECK(!c[0].star && c[1].star && !c[2].star && !c[3].star);
  // too many rows: the starred ones stay, then the better score; still in the match's order
  c = hl::rank_events(e, {}, 2);
  CHECK(c.size() == 2 && c[0].kinds[0] == hl::Kind::KickKill && c[1].round == 2);
  // talk alone gives nothing
  CHECK(hl::rank_events({}, t, 100).empty());
  // the last event of a round and the first of the next one are two rows, however close
  const std::vector<hl::Event> two = {ev(hl::Kind::DoubleDeath, 1000, 1000, 2, 1), ev(hl::Kind::DoubleDeath, 1060, 1060, 2, 2), ev(hl::Kind::StealExit, 1100, 1100, 2, 2)};
  c = hl::rank_events(two, {}, 100);
  CHECK(c.size() == 2 && c[0].round == 1 && c[1].round == 2 && c[1].kinds.size() == 2);
}

TEST(analiz_live_list_has_no_talk_only_rows) {
  hl::List l;
  l.set_talk(talk({{1000, 0x03}, {1400, 0}, {8000, 0x07}, {8600, 0}}));
  CHECK(l.rows(0).empty());   // 3.6 made two rows of this
  hl::Playback pb;
  srep::Talk st;
  st.ds_epoch = 4;
  st.entries = {{4000, 0x05}, {4400, 0x00}};
  pb.open_server(nullptr, &st);
  UiReplayPlayer pl;
  pb.fill(pl);
  CHECK(pl.highlights.empty());
}

// ── the result file ─────────────────────────────────────────────────────────────────────────────────────────────────

TEST(analiz_result_file_round_trip_and_refusals) {
  const std::string id(64, 'b');
  const hl::AnalysisResult r = result(id, 777);
  const std::vector<uint8_t> b = hl::analysis_encode(r);
  hl::AnalysisResult q;
  std::string why;
  CHECK(hl::analysis_decode(b, &q, &why));
  CHECK(q.content == id && q.replay_size == 777 && q.kind == hl::SourceKind::Device && q.ended && !q.overflow);
  CHECK(q.prims.size() == r.prims.size() && q.prims[3].n == r.prims[3].n && q.prims[3].seat == r.prims[3].seat);
  CHECK(q.round_starts.size() == 2 && q.round_starts[1].n == 2500 && q.end.n == 5000 && q.sets == 4900 && q.wall_ms == 1234);
  for (size_t cut : {size_t(0), size_t(7), size_t(40), b.size() - 1}) CHECK(!hl::analysis_decode(std::vector<uint8_t>(b.begin(), b.begin() + long(cut)), &q, &why));
  for (size_t at = 0; at < b.size(); at += 11) {   // one changed bit anywhere is refused
    std::vector<uint8_t> x = b;
    x[at] ^= 0x10;
    CHECK(!hl::analysis_decode(x, &q, &why));
  }
  std::vector<uint8_t> more = b;
  more.push_back(0);
  CHECK(!hl::analysis_decode(more, &q, &why));
}

TEST(analiz_store_versioning_prune_and_drop) {
  test::Scratch sc("analiz-store");
  const std::string dir = (sc.dir / "replay_analysis").u8string();
  const std::string a(64, 'a'), b(64, 'b');
  std::string why;
  CHECK(hl::analysis_path(dir, "../x").empty() && hl::analysis_path(dir, std::string(64, 'Z')).empty());   // the name is a hash, never a path
  CHECK(hl::analysis_save(dir, result(a, 100), &why));
  CHECK(hl::analysis_save(dir, result(b, 200), &why));
  hl::AnalysisResult q;
  CHECK(hl::analysis_load(dir, a, 100, &q, &why));
  std::vector<uint64_t> sz = hl::analysis_sizes(dir);
  std::sort(sz.begin(), sz.end());
  CHECK(sz == (std::vector<uint64_t>{100, 200}));
  // another version of the format: not analysed (and the file goes: the replay can be analysed again)
  {
    const std::string p = hl::analysis_path(dir, a);
    std::string f = test::read_file(p);
    f[8] = char(hl::kAnalysisVersion + 1);
    test::write_file(fs::u8path(p), f);
    CHECK(!hl::analysis_load(dir, a, 100, &q, &why));
    CHECK(!fs::exists(fs::u8path(p)));
  }
  // [3.7 P-ANLAR] a whole file of the version before (the 3.7 TEST builds' results): "not analysed" too, never a half-right list
  {
    std::vector<uint8_t> o = hl::analysis_encode(result(a, 100));
    CHECK(hl::kAnalysisVersion == 8 && o[8] == 8);
    // [3.7 P-OZET] the versions before 4 have no cards, [3.7 P-CILA3] those before 7 no clock, [3.7 Z-FILM] those before 8 no scenes and no games of
    // the rounds: the (empty) sections go too, so the bytes are the older version's
    CHECK(o.size() >= 48 && std::all_of(o.end() - 48, o.end() - 32, [](uint8_t x) { return x == 0; }));
    o.erase(o.end() - 48, o.end() - 32);
    o[8] = 1;
    reseal(&o);
    CHECK(!hl::analysis_decode(o, &q, &why));
    CHECK(why.find("version") != std::string::npos);
    // [3.7 P-VIDEO2] version 2 (before «Beleşçi») still gives its list, and says which version it is; it is no "analysed" replay
    o[8] = 2;
    reseal(&o);
    CHECK(hl::analysis_decode(o, &q, &why) && q.version == 2 && q.prims == result(a, 100).prims);
    test::write_file(fs::u8path(hl::analysis_path(dir, a)), std::string(o.begin(), o.end()));
    CHECK(hl::analysis_load(dir, a, 100, &q, &why) && q.version == 2);
    sz = hl::analysis_sizes(dir);
    CHECK(sz == (std::vector<uint64_t>{200}));
    hl::AnalysisResult key = result(a, 100);   // an entry that version cannot hold
    key.prims.push_back(HlPrim{uint8_t(hl::Prim::KeyTake), key.prims.back().ds_epoch, key.prims.back().n, 4, -1});
    o = hl::analysis_encode(key);
    CHECK(hl::analysis_decode(o, &q, &why) && q.version == 8);
    o.erase(o.end() - 40, o.end() - 32);   // [3.7 Z-FILM] no scenes and no rounds' games before 8: it gives its list and is no "analysed" replay (H-498)
    o[8] = 7;
    reseal(&o);
    CHECK(hl::analysis_decode(o, &q, &why) && q.version == 7 && q.version < hl::kAnalysisVersionFull && q.scenes.empty() && q.round_games.empty());
    o.erase(o.end() - 36, o.end() - 32);   // [3.7 P-CILA3] no clock before 7
    o[8] = 4;
    reseal(&o);
    CHECK(hl::analysis_decode(o, &q, &why) && q.version == 4);
    o.erase(o.end() - 36, o.end() - 32);   // [3.7 P-OZET] as version 3 wrote it ...
    o[8] = 3;
    reseal(&o);
    CHECK(hl::analysis_decode(o, &q, &why) && q.version == 3 && q.prims == key.prims && q.cards.empty());
    o[8] = 2;   // ... and as version 2 cannot
    reseal(&o);
    CHECK(!hl::analysis_decode(o, &q, &why));
  }
  // a result of another size (a replay changed on disk keeps neither content nor size) is not used
  CHECK(!hl::analysis_load(dir, b, 201, &q, &why));
  CHECK(hl::analysis_save(dir, result(b, 200), &why));
  CHECK(hl::analysis_save(dir, result(a, 100), &why));
  test::write_file(fs::u8path(dir) / (a + ".hla.tmp"), "x");
  CHECK(hl::analysis_prune(dir, {200, 300}) >= 1);   // no replay of 100 bytes any more
  CHECK(!hl::analysis_load(dir, a, 100, &q, &why));
  CHECK(hl::analysis_load(dir, b, 200, &q, &why));
  CHECK(!fs::exists(fs::u8path(dir) / (a + ".hla.tmp")));
  CHECK(hl::analysis_drop(dir, b));
  CHECK(!hl::analysis_drop(dir, b));
}

TEST(analiz_live_log_compare) {
  const hl::AnalysisResult r = result(std::string(64, 'b'), 1);
  std::vector<HlPrim> live = r.prims;
  for (HlPrim& p : live) p.n += 2;   // the station read its card a little later
  hl::LiveLogCheck c = hl::compare_live_log(live, r.prims);
  CHECK(c.compared && c.same && c.max_off == 2 && c.live == 4 && c.ours == 4);
  live[1].seat ^= 1;
  CHECK(!hl::compare_live_log(live, r.prims).same);
  live = r.prims;
  live.pop_back();
  CHECK(!hl::compare_live_log(live, r.prims).same);
  // [3.7 P-ANLAR] a 3.6 recording's log has no bomb histories: ours are left out and counted; a file of 3.7 (rev 7) is compared whole
  std::vector<HlPrim> ours = r.prims;
  ours.push_back(HlPrim{uint8_t(hl::Prim::BombKick), r.prims.back().ds_epoch, r.prims.back().n, 1, 0});
  const hl::LiveLogCheck old = hl::compare_live_log(r.prims, ours, 6);
  CHECK(old.same && old.extra == 1 && old.ours == 4);
  CHECK(!hl::compare_live_log(r.prims, ours).same);   // a file of this version that lost them is a difference, not `extra`
  CHECK_EQ(hl::compare_live_log(r.prims, ours).extra, size_t(0));
  CHECK(hl::compare_live_log(ours, ours).same && !hl::compare_live_log(ours, r.prims).same);
  // [3.7 P-VIDEO2] who got the key: a file before rev 8 never says it
  std::vector<HlPrim> keys = ours;
  keys.push_back(HlPrim{uint8_t(hl::Prim::KeyTake), r.prims.back().ds_epoch, r.prims.back().n, 1, -1});
  const hl::LiveLogCheck rev7 = hl::compare_live_log(ours, keys, 7);
  CHECK(rev7.same && rev7.extra == 1 && rev7.ours == 5);
  CHECK(!hl::compare_live_log(r.prims, keys, 7).same);   // its bomb entry is still missed
  const hl::LiveLogCheck rev6 = hl::compare_live_log(r.prims, keys, 6);
  CHECK(rev6.same && rev6.extra == 2);
  CHECK(!hl::compare_live_log(ours, keys).same && hl::compare_live_log(keys, keys).same);
  CHECK(hl::analysis_facts_json(r).find("live_log") == std::string::npos);
  CHECK(hl::analysis_facts_json(r, c).find("\"live_log\":{\"same\":true,\"live\":4,\"ours\":4,\"max_off\":2,\"extra\":0}") != std::string::npos);
}

// the stored result gives the player the whole list at once, the same one a full playback feeds
TEST(analiz_result_fills_the_player_at_open) {
  hl::AnalysisResult ar = result(std::string(64, 'b'), 1);
  ar.kind = hl::SourceKind::Server;
  srep::Talk st;
  st.ds_epoch = 1;
  st.entries = {{560, 0x0D}, {760, 0x00}};
  hl::Playback pb;
  pb.open_server(nullptr, &st, &ar);
  CHECK(pb.on() && pb.analysed() && pb.complete());
  UiReplayPlayer pl;
  pb.fill(pl);
  CHECK_EQ(pl.highlights.size(), size_t(1));
  CHECK(pl.highlights[0].star && pl.highlights[0].talk && pl.highlights[0].talkers == 0x0D && pl.highlights[0].round == 1);
  CHECK(pb.rows_json().find("\"star\":true") != std::string::npos);
}

// ── older builds' recordings ────────────────────────────────────────────────────────────────────────────────────────

TEST(analiz_older_sims_rule) {
  const std::string canon = "blt2-2.0 network identity v3\nstatic=" + std::string(64, '9') + "\npolicy=lockstep\nbios9=aa\nbios7=bb\nfirmware=cc\n";
  const std::string rom(40, '0');
  const SimOlder me = sim_older_ids(std::string(64, '1'), canon, rom);
  CHECK(me.sim_class.size() == 64 && me.sim_watch.size() == 64 && me.sim_class != me.sim_watch);
  const std::vector<SimOlder> o = sim_older(canon, rom, me);
  CHECK_EQ(o.size(), size_t(1));   // 3.6.0
  CHECK(o[0].sim_static != me.sim_static && o[0].sim_class != me.sim_class && o[0].sim_watch != me.sim_watch);
  // the static line (a UI change) is no part of it; a guest line is; the BIOS lines only of the class
  std::string c2 = canon;
  c2.replace(c2.find(std::string(64, '9')), 64, std::string(64, '8'));
  CHECK(sim_older_ids(me.sim_static, c2, rom).sim_class == me.sim_class);
  std::string c3 = canon;
  c3.replace(c3.find("bios9=aa"), 8, "bios9=ab");
  CHECK(sim_older_ids(me.sim_static, c3, rom).sim_class != me.sim_class && sim_older_ids(me.sim_static, c3, rom).sim_watch == me.sim_watch);
  // the session computes its ids by another rule than this module: nothing is claimed
  SimOlder other = me;
  other.sim_watch = std::string(64, '7');
  CHECK(sim_older(canon, rom, other).empty());
  CHECK(sim_older(canon, rom, SimOlder{}).empty());
}

TEST(analiz_store_accepts_older_room_files_never_single) {
  test::Scratch sc("analiz-older");
  ReplayStore st(sc.dir.u8string(), std::string(64, 'a'), std::string(64, 'c'));
  st.set_sim_identity(std::string(64, '1'), std::string(64, '3'));
  auto hdr = [](const std::string& kind, char ss, char cl) {
    ReplayHeader h;
    h.static_id = std::string(64, 'e');
    h.class_id = std::string(64, 'f');
    h.engine = "jit";
    h.room_kind = kind;
    h.local_slots = {0};
    h.players = {ReplayPlayer{0, "A"}, ReplayPlayer{1, "B"}};
    h.sim_static = std::string(64, ss);
    h.sim_class = std::string(64, cl);
    return h;
  };
  CHECK(st.compat_for(hdr("internet", '5', '6')) == ReplayCompat::OtherVersion);
  st.set_sim_older({{std::string(64, '5'), std::string(64, '6')}});
  for (const char* k : {"internet", "lan", "party"}) CHECK(st.compat_for(hdr(k, '5', '6')) == ReplayCompat::Ok);
  CHECK(st.compat_for(hdr("single", '5', '6')) == ReplayCompat::OtherVersion);
  CHECK(st.compat_for(hdr("internet", '5', '7')) == ReplayCompat::OtherVersion);   // another class of that build
  CHECK(st.compat_for(hdr("single", '1', '3')) == ReplayCompat::Ok);               // our own
}

// ── the app's flow ──────────────────────────────────────────────────────────────────────────────────────────────────

TEST(analiz_button_gating_and_refusals) {
  {
    Rig r("analiz-off", false);
    const std::string p = r.make_replay("a.blt2rep");
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    CHECK(!r.m->snapshot().replay.list.can_analyse);
    r.m->apply(make_action(UiActionKind::ReplayAnalyse, p));
    CHECK(!r.m->take_requests().start_analysis.has_value());
    CHECK_EQ(r.toast_tr(), std::string("Bu tekrar analiz edilemiyor."));
  }
  Rig r("analiz-single");
  const std::string p = r.make_replay("s.blt2rep", "single");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK(r.m->snapshot().replay.list.can_analyse);
  r.m->apply(make_action(UiActionKind::ReplayAnalyse, p));   // no card, no list: refused
  CHECK(!r.m->take_requests().start_analysis.has_value());
  CHECK_EQ(r.toast_tr(), std::string("Bu tekrar analiz edilemiyor."));
  r.m->apply(make_action(UiActionKind::ReplayAnalyse, std::string("0123"), 1));   // a server replay that is not downloaded
  CHECK(!r.m->take_requests().start_analysis.has_value());
}

TEST(analiz_request_progress_done_and_delete) {
  Rig r("analiz-life");
  const std::string path = r.make_replay("20261216-120000_oda.blt2rep");
  const std::string before = test::read_file(path);
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(r.row(in, path) && !r.row(in, path)->analysed);
  r.m->apply(make_action(UiActionKind::ReplayAnalyse, path));
  auto q = r.m->take_requests();
  CHECK(q.start_analysis.has_value() && !q.start_session);
  if (!q.start_analysis) return;
  AnalysisRequest a = *q.start_analysis;
  CHECK(!a.server && a.cfg.kind == session::SessionKind::Replay && a.cfg.replay_source != nullptr);
  CHECK_EQ(a.content, replay_content_id(path));
  CHECK_EQ(a.replay_size, uint64_t(before.size()));
  in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.analysis.state == UiAnalysisState::Running);
  // one at a time; the other jobs that need the emulator are refused too
  r.m->apply(make_action(UiActionKind::ReplayAnalyse, path));
  CHECK(!r.m->take_requests().start_analysis.has_value());
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  CHECK(!r.m->take_requests().start_video_export.has_value());
  CHECK_EQ(r.toast_tr(), std::string("Analiz sürüyor. Bitmesini bekle ya da iptal et."));
  AnalysisReport rep;
  rep.state = AnalysisReport::State::Running;
  rep.fraction = 0.42;
  rep.round = 3;
  r.m->on_analysis(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.analysis.round == 3 && in.replay.list.analysis.fraction > 0.41f && in.replay.list.analysis.fraction < 0.43f);
  // done: the host stored the result; the card counts its moments, the row gets its mark, the replay file is as it was
  std::string why;
  CHECK(hl::analysis_save(a.out_dir, result(a.content, a.replay_size), &why));
  rep.state = AnalysisReport::State::Done;
  rep.fraction = 1.0;
  r.m->on_analysis(rep);
  r.tick();
  in = r.m->snapshot();
  CHECK(in.replay.list.analysis.state == UiAnalysisState::Done && in.replay.list.analysis.moments == 1 && in.replay.list.analysis.stars == 1);
  CHECK(r.row(in, path) && r.row(in, path)->analysed);
  CHECK(test::read_file(path) == before);
  r.m->apply(make_action(UiActionKind::ReplayAnalyseClose));
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  // deleting the replay deletes the result
  CHECK(fs::exists(fs::u8path(hl::analysis_path(a.out_dir, a.content))));
  a.cfg.replay_source.reset();   // [3.7 Y-WINDOWS] the host's job is gone by now, its open file with it: Windows deletes no file that is open
  q = {};
  r.m->apply(make_action(UiActionKind::ReplayDelete, path));
  CHECK(!fs::exists(fs::u8path(path)));
  CHECK(!fs::exists(fs::u8path(hl::analysis_path(a.out_dir, a.content))));
}

TEST(analiz_cancel_failure_and_a_session_wins) {
  Rig r("analiz-cancel");
  const std::string path = r.make_replay("20261216-120000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  AnalysisReport rep;
  auto start = [&] {
    r.m->apply(make_action(UiActionKind::ReplayAnalyse, path));
    return r.m->take_requests().start_analysis.has_value();
  };
  CHECK(start());
  r.m->apply(make_action(UiActionKind::ReplayAnalyseCancel));
  CHECK(r.m->take_requests().cancel_analysis);
  rep.state = AnalysisReport::State::Cancelled;
  r.m->on_analysis(rep);
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  CHECK_EQ(r.toast_tr(), std::string("Analiz iptal edildi."));
  rep.state = AnalysisReport::State::Running;   // a late report after the card is gone
  r.m->on_analysis(rep);
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  // a failure keeps its card until it is closed
  CHECK(start());
  rep.state = AnalysisReport::State::Failed;
  rep.error = "the replay stalled";
  r.m->on_analysis(rep);
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::Failed);
  r.m->apply(make_action(UiActionKind::ReplayAnalyseClose));
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  // Oynat during an analysis: the session starts, the job is cancelled in the same request
  CHECK(start());
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  auto q = r.m->take_requests();
  CHECK(q.start_session.has_value() && q.cancel_analysis);
  CHECK(r.m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  // and no analysis starts while the session runs
  CHECK(!start());
  CHECK_EQ(r.toast_tr(), std::string("Önce odadan çık, sonra analiz et."));
}

TEST(analiz_unlucky) {
  // `wall`: a tile map with a brick on that column of the exit's row (the next row is stone), -1: no map
  auto run = [](int gate, int rival, bool team, bool carry, bool gap, int wall = -1) {
    hl::DoorWatch watch;
    UiKarne k;
    k.game = 1;
    k.round_open = k.key_mode = true;
    UiRamSnapshot ram;
    ram.valid = true;
    ram.n_players = 2;
    ram.teams.on = team;
    ram.teams.team[0] = ram.teams.team[1] = 0;
    for (auto& p : ram.slot) {
      p.alive = p.visible = p.valid = true;
      p.x = 16;
      p.y = 32;
    }
    for (int i = 1; i <= 70; ++i) {
      if (gap && i == 30) continue;
      k.round_tick = i;
      k.key_holders = carry && i < 70;
      ram.slot[1].x = 16 + 16*(i == 11 ? gate+rival : 14);
      ram.slot[0].dying = i == 70;
      session::ram_view::ExitField field;
      field.column = gate, field.row = 0;
      field.map = wall >= 0;
      for (int x = 0; x < 15; ++x) field.solid[x] = x == wall, field.solid[15 + x] = true;
      if (watch.update(k, ram, field)) return i;
    }
    return 0;
  };
  CHECK(run(4,5,false,true,false) == 70);
  CHECK(!run(5,5,false,true,false));
  CHECK(run(4,4,false,true,false) == 70);   // «closer than 4 tiles»: 4 is not closer (ruling 410)
  CHECK(!run(4,3,false,true,false));
  CHECK(!run(4,3,true,true,false));          // a team mate is somebody too
  CHECK(!run(4,5,false,false,false));
  CHECK(run(4,5,false,true,false,13) == 70);     // along the way: 4 tiles
  CHECK(!run(4,5,false,true,false,2));           // a brick in between: no way
  CHECK(!run(4,5,false,true,false,4));           // the exit is still under its brick
  CHECK(run(4,3,false,true,false,6) == 70);      // the other one is behind a brick
  CHECK(!run(4,5,false,true,true));
  using P = hl::Prim;
  for (int killer : {0,1}) {
    std::vector<hl::PrimEv> v{{P::Steal,{1,21},1,1,0,-1},{P::Death,{1,93},1,1,0,int8_t(killer)},
                              {P::DoorDeath,{1,93},1,1,0,-1}};
    if (killer) v.push_back({P::Kill,{1,93},1,1,1,0});
    auto ev = hl::detect(v);
    CHECK(ev.size()==1 && ev.front().kind==hl::Kind::Unlucky && hl::kind_starred(ev.front().kind));
    CHECK(moment_kind_text(Lang::Tr,16,1)=="Bahtsız");
    CHECK(moment_kind_text(Lang::En,16,1)=="Unlucky");
  }
}

// [3.7 P-OZET3] a «Bahtsız» goes into the log at its seat's death, also when the card counts that death some ticks before or after it starts
TEST(analiz_unlucky_and_its_death) {
  using P = hl::Prim;
  const auto door = [](uint32_t n, int seat) { return hl::PrimEv{P::DoorDeath, {1, n}, 0, 0, int8_t(seat), -1}; };
  const std::vector<hl::PrimEv> log{{P::Death, {1, 100}, 1, 2, 0, -1}, {P::Death, {1, 108}, 1, 2, 3, 4}, {P::Death, {1, 400}, 1, 2, 3, 3}};
  for (uint32_t n : {97u, 108u, 120u}) {
    const auto v = hl::with_doors(log, {door(n, 3)});
    CHECK_EQ(v.size(), size_t(4));
    CHECK(v[2].what == P::DoorDeath && v[2].at.n == 108 && v[2].seat == 3 && v[2].round == 2);
  }
  CHECK_EQ(hl::with_doors(log, {door(108, 3), door(109, 3)}).size(), size_t(4));   // seen in two ticks: one
  CHECK_EQ(hl::with_doors(log, {door(130, 3)}).size(), size_t(3));                 // no death of the seat there
  CHECK_EQ(hl::with_doors(log, {door(100, 5)}).size(), size_t(3));
  CHECK_EQ(hl::with_doors({}, {door(100, 5)}).size(), size_t(0));
}
