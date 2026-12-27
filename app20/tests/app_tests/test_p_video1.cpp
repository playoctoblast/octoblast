// app20/tests/app_tests/test_p_video1.cpp -- [3.7 P-VIDEO1] one video of the «Öne çıkan anlar» moments the player marked (docs/v37/
// P-VIDEO1.md), offline: the marks (file, reload, a new analysis), marked moments -> segments (order, joined windows, round and match
// edges), who did it to whom and the caption texts in both languages, the caption clock, the job's gate (Reel), the sound at the cuts
// (audio_splice.h), and the app's flow over a synthetic recording. Made-up names only.
#include <algorithm>
#include <array>
#include <cmath>

#include "app/app_api.h"
#include "app/json.h"
#include "app/lobby_chan.h"
#include "app/replay/analysis.h"
#include "app/replay/clip_window.h"
#include "app/replay/highlight_list.h"
#include "app/replay/moments.h"
#include "app/replay/replay_io.h"
#include "host/desktop/audio_splice.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace mo = blt2::replay::moments;
namespace hl = blt2::replay::hl;

namespace {

mo::Span span(uint32_t e, uint32_t a, uint32_t b) { return mo::Span{hl::Key{e, a}, hl::Key{e, b}}; }
bool same(const mo::Span& a, const mo::Span& b) {
  return a.start.epoch == b.start.epoch && a.start.n == b.start.n && a.end.epoch == b.end.epoch && a.end.n == b.end.n;
}
session::ReplayProgress at(uint32_t e, uint32_t n, bool seeking = false, bool ended = false) {
  session::ReplayProgress p;
  p.started = p.key_valid = true;
  p.key_e = e;
  p.key_n = n;
  p.sets = n;
  p.seeking = seeking;
  p.ended = ended;
  p.t_ms = uint32_t(double(n) * 1000.0 / hl::kSetsPerSecond);
  return p;
}
const std::string kId(64, 'b');

}  // namespace

// ── the marks ───────────────────────────────────────────────────────────────────────────────────────────────────────

TEST(p_video1_marks_file_round_trip_and_refusals) {
  mo::Marks m;
  m.replay_size = 123456;
  m.spans = {span(7, 100, 400), span(7, 900, 1500)};
  const std::string text = mo::marks_encode(m);
  mo::Marks r;
  CHECK(mo::marks_decode(text, &r));
  CHECK(r.replay_size == 123456 && r.spans.size() == 2 && same(r.spans[0], m.spans[0]) && same(r.spans[1], m.spans[1]));
  for (size_t cut = 0; cut < text.size(); ++cut) CHECK(!mo::marks_decode(text.substr(0, cut), &r));   // a cut file is no file
  CHECK(!mo::marks_decode(text + "mark 7 1 2\n", &r));
  std::string v2 = text;
  v2.replace(v2.find(" 1\n"), 3, " 2\n");
  CHECK(!mo::marks_decode(v2, &r));                                                            // another version
  CHECK(!mo::marks_decode("octoblast-marks 1\nsize 5\nmark 7 400 100\nend 1\n", &r));          // a window backwards
  CHECK(!mo::marks_decode("octoblast-marks 1\nsize 5\nmark 7 1 99999999999\nend 1\n", &r));
}

TEST(p_video1_marks_store_reload_prune_drop) {
  test::Scratch sc("video1-marks");
  const std::string dir = (sc.dir / "replay_marks").u8string();
  std::string why;
  mo::Marks m, r;
  m.replay_size = 10;
  m.spans = {span(1, 100, 400)};
  CHECK(mo::marks_save(dir, kId, m, &why));
  CHECK(!fs::exists(fs::u8path(mo::marks_path(dir, kId) + ".tmp")));
  CHECK(mo::marks_load(dir, kId, 10, &r) && r.spans.size() == 1);
  CHECK(!mo::marks_load(dir, std::string(64, 'c'), 10, &r));
  CHECK(!mo::marks_save(dir, "../evil", m, &why));                 // never a path from outside
  CHECK(!mo::marks_load(dir, kId, 11, &r) && r.spans.empty());     // another size: gone
  CHECK(!fs::exists(fs::u8path(mo::marks_path(dir, kId))));
  CHECK(mo::marks_save(dir, kId, m, &why));
  m.spans.clear();                                                 // the last mark taken off: no file stays
  CHECK(mo::marks_save(dir, kId, m, &why) && !fs::exists(fs::u8path(mo::marks_path(dir, kId))));
  m.spans = {span(1, 100, 400)};
  CHECK(mo::marks_save(dir, kId, m, &why) && mo::marks_save(dir, std::string(64, 'd'), m, &why));
  test::write_file(fs::u8path(dir) / "notes.txt", "mine");
  test::write_file(fs::u8path(dir) / (std::string(64, 'e') + ".txt.tmp"), "half");
  CHECK_EQ(mo::marks_prune(dir, {10}), 1);                         // the stray .tmp alone
  CHECK_EQ(mo::marks_prune(dir, {}), 2);
  CHECK(fs::exists(fs::u8path(dir) / "notes.txt"));                // not ours: never touched
  CHECK(mo::marks_save(dir, kId, m, &why) && mo::marks_drop(dir, kId) && !mo::marks_load(dir, kId, 10, &r));
}

// A new analysis (another version of the detectors) moves windows a little, adds rows and loses some: a mark follows its moment, one whose
// moment is gone goes, and it never lands on a neighbour.
TEST(p_video1_marks_after_a_new_analysis) {
  const std::vector<mo::Span> marks = {span(1, 100, 700), span(1, 2000, 2600), span(1, 4000, 4600)};
  const std::vector<mo::Span> rows = {span(1, 130, 760), span(1, 1500, 2100), span(1, 3950, 4500), span(1, 5000, 5600)};
  std::vector<mo::Span> kept;
  const std::vector<bool> on = mo::resolve(marks, rows, false, &kept);
  CHECK(on.size() == 4 && on[0] && !on[1] && on[2] && !on[3]);
  CHECK(kept.size() == 2 && same(kept[0], rows[0]) && same(kept[1], rows[2]));
  // another DataSharing session: a device recording may hold two (the same numbers again), a server replay has one under any number
  CHECK(!mo::same_moment(span(1, 100, 700), span(2, 100, 700), false));
  CHECK(mo::same_moment(span(1, 100, 700), span(2, 100, 700), true));
  // two rows now cover an old one: the one it shares more with
  const std::vector<bool> two = mo::resolve({span(1, 1000, 1600)}, {span(1, 900, 1330), span(1, 1250, 1700)}, false, nullptr);
  CHECK(!two[0] && two[1]);
}

// ── marked moments -> segments ──────────────────────────────────────────────────────────────────────────────────────

TEST(p_video1_segments) {
  // any order in, the match's order out; overlapping, touching and nearly touching windows are one piece; no set twice
  const std::vector<mo::Span> in = {span(1, 5000, 5600), span(1, 100, 700), span(1, 600, 1000), span(1, 1000, 1200), span(1, 1200 + mo::kJoinGap - 1, 1500),
                                    span(1, 1500 + mo::kJoinGap, 1900)};
  const std::vector<mo::Segment> s = mo::segments(in);
  CHECK_EQ(s.size(), size_t(3));
  if (s.size() != 3) return;
  CHECK(s[0].from.n == 100 && s[0].to.n == 1500 && s[0].moments == std::vector<size_t>({1, 2, 3, 4}));
  CHECK(s[1].from.n == 1500 + mo::kJoinGap && s[1].to.n == 1900 && s[1].moments == std::vector<size_t>({5}));
  CHECK(s[2].from.n == 5000 && s[2].to.n == 5600 && s[2].moments == std::vector<size_t>({0}));
  CHECK_EQ(mo::total_sets(s), uint64_t(1400 + 1900 - 1500 - mo::kJoinGap + 600));
  CHECK(std::abs(double(mo::total_ms(s)) - double(mo::total_sets(s)) * 1000.0 / hl::kSetsPerSecond) <= 1.0);
  // one window inside another: the longer one's end stays
  const std::vector<mo::Segment> in_in = mo::segments({span(1, 100, 900), span(1, 200, 300)});
  CHECK(in_in.size() == 1 && in_in[0].to.n == 900 && in_in[0].moments.size() == 2);
  // two DataSharing sessions are never one piece, and the first session comes first
  const std::vector<mo::Segment> ep = mo::segments({span(2, 150, 300), span(1, 100, 200)});
  CHECK(ep.size() == 2 && ep[0].from.epoch == 1 && ep[1].from.epoch == 2);
  // the match's edges: a moment in its last second is cut at the last set; one that starts there has no frames; the first set is kept
  const std::vector<mo::Segment> end = mo::segments({span(1, 1, 200), span(1, 4900, 5400), span(1, 5000, 5400)}, hl::Key{1, 5000});
  CHECK(end.size() == 2 && end[0].from.n == 1 && end[1].from.n == 4900 && end[1].to.n == 5000);
  CHECK(mo::segments({}).empty());
  CHECK(mo::segments({span(1, 300, 300), span(1, 400, 300)}).empty());
}

// ── the captions ────────────────────────────────────────────────────────────────────────────────────────────────────

TEST(p_video1_caption_texts) {
  std::array<std::string, kMaxPlayers> names{};
  names[0] = "Ali", names[1] = "Veli", names[2] = "Can";
  using W = mo::Who;
  CHECK_EQ(mo::who_text({W{1, 6}}, names), std::string("Ali → Veli, Can"));
  CHECK_EQ(mo::who_text({W{1, 2}, W{1, 6}}, names), std::string("Ali → Veli, Can"));                 // the same and more: said once
  CHECK_EQ(mo::who_text({W{1, 2}, W{4, 1}}, names), std::string("Ali → Veli · Can → Ali"));
  CHECK_EQ(mo::who_text({W{1, 2}, W{3, 0}}, names), std::string("Ali → Veli"));                      // nobody new
  CHECK_EQ(mo::who_text({W{6, 0}, W{1, 6}}, names), std::string("Ali → Veli, Can"));                 // the double death comes before who did it
  CHECK_EQ(mo::who_text({W{3, 0}}, names), std::string("Ali, Veli"));
  CHECK_EQ(mo::who_text({W{8, 1}}, names), std::string("P4 → Ali"));                                 // a seat without a name
  CHECK_EQ(mo::who_text({}, names), std::string());
  UiHighlight h;
  h.kinds = {uint8_t(hl::Kind::MultiKill)};
  h.counts = {3};
  const std::string tr = moment_label(Lang::Tr, h), en = moment_label(Lang::En, h);
  CHECK(!tr.empty() && !en.empty() && tr != en);
  CHECK_EQ(mo::title_text(Lang::Tr, 3, tr), "Tur 3 · " + tr);
  CHECK_EQ(mo::title_text(Lang::En, 3, en), "Round 3 · " + en);
  CHECK_EQ(mo::title_text(Lang::Tr, 0, tr), tr);
  hl::Event e;
  e.seat = 0, e.seats = 7, e.victims = 6;
  CHECK(mo::who_of(e) == (W{1, 6}));
  e.seat = -1, e.seats = 3, e.victims = 3;                                                           // two who hit each other
  CHECK(mo::who_of(e) == (W{3, 0}));
  e.seat = 1, e.seats = 2, e.victims = 0;                                                            // a steal
  CHECK(mo::who_of(e) == (W{2, 0}));
}

TEST(p_video1_caption_clock) {
  const mo::Segment s{hl::Key{1, 1000}, hl::Key{1, 2000}, {}};
  std::vector<mo::CaptionTime> t = mo::caption_times(s, {1000, 1030, 1600});
  CHECK_EQ(t.size(), size_t(3));
  CHECK(t[0].from == 0 && t[0].to == mo::kCaptionMin);                        // the next one waits until it could be read
  CHECK(t[1].from == mo::kCaptionMin && t[1].to == mo::kCaptionMin + mo::kCaptionSets);
  CHECK(t[2].from == 600 && t[2].to == 600 + mo::kCaptionSets);
  CHECK(mo::caption_alpha(t[0], 0) > 0.0f && mo::caption_alpha(t[0], 0) < 0.2f);
  CHECK(mo::caption_alpha(t[0], mo::kCaptionMin / 2) == 1.0f);
  CHECK(mo::caption_alpha(t[0], mo::kCaptionMin) == 0.0f);
  t = mo::caption_times(mo::Segment{hl::Key{1, 1000}, hl::Key{1, 1100}, {}}, {1000});   // a short piece: not past its end
  CHECK(t[0].to == 100);
}

TEST(p_video1_file_name) {
  const std::string n = mo::file_name("20261025-120000_Ayşe'nin odası");
  CHECK(replay::clip::file_name_ok(n));
  CHECK(n.rfind("20261025-120000_", 0) == 0 && n.size() > 13 && n.compare(n.size() - 13, 13, "-secmeler.mp4") == 0);
  CHECK(replay::clip::file_name_ok(mo::file_name(std::string(300, 'x'))));
}

// ── the job's gate ──────────────────────────────────────────────────────────────────────────────────────────────────

TEST(p_video1_reel) {
  mo::Reel r(mo::segments({span(7, 100, 200), span(7, 900, 1000)}), false);
  const uint32_t first = r.controls().jump;                       // a session's first look is its start value
  session::ReplayControls c = r.controls();
  CHECK(c.jump != first && c.jump_e == 7 && c.jump_n == 100);
  CHECK_EQ(r.controls().jump, c.jump);                            // asked once
  r.after_step(at(7, 50, true), 0);
  CHECK(!r.capturing());
  r.after_step(at(7, 100, true), 0);                              // there, but still winding: no frame yet
  CHECK(!r.capturing());
  r.after_step(at(7, 100), 0);
  CHECK(r.capturing() && r.index() == 0);
  r.after_step(at(7, 199), 99);
  CHECK(r.capturing() && !r.just_finished());
  r.after_step(at(7, 200), 100);
  CHECK(!r.capturing() && r.just_finished() && r.index() == 1 && !r.done());
  c = r.controls();
  CHECK(c.jump_n == 900);
  r.after_step(at(7, 200), 0);
  CHECK(!r.capturing() && !r.just_finished());
  r.restarted();                                                  // a new view for it: its counter starts again
  CHECK_EQ(r.controls().jump, 0u);
  CHECK_EQ(r.controls().jump, 1u);
  r.after_step(at(7, 900), 0);
  CHECK(r.capturing());
  r.after_step(at(7, 1000), 100);
  CHECK(r.done() && !r.ended_early());
  // the file ends inside the last piece, and before it
  mo::Reel e(mo::segments({span(7, 100, 200)}), false);
  e.controls(), e.controls();
  e.after_step(at(7, 100), 0);
  e.after_step(at(7, 150, false, true), 50);
  CHECK(e.done() && e.ended_early());
  // a piece that gets frames and no sets is cut off
  mo::Reel f(mo::segments({span(7, 100, 200)}), false);
  f.controls(), f.controls();
  f.after_step(at(7, 100), 0);
  f.after_step(at(7, 100), 3 * 100 + mo::kFrameMargin);
  CHECK(f.done());
  // the game's own slowdown: two frames per set over a long segment is no odd file, its end (the moment) must stay in the video
  mo::Reel slow(mo::segments({span(7, 1000, 2200)}), false);
  slow.controls(), slow.controls();
  slow.after_step(at(7, 1000), 0);
  bool cut = false;
  for (uint32_t k = 1; k < 1200; ++k) {
    slow.after_step(at(7, 1000 + k), 2 * k);
    cut = cut || !slow.capturing();
  }
  CHECK(!cut);
  slow.after_step(at(7, 2200), 2400);
  CHECK(slow.done());
  // a server replay's session under another number
  mo::Reel g(mo::segments({span(7, 100, 200)}), true);
  g.controls(), g.controls();
  g.after_step(at(3, 100), 0);
  CHECK(g.capturing());
}

// ── the sound at the cuts ───────────────────────────────────────────────────────────────────────────────────────────

TEST(p_video1_sound_at_the_cuts) {
  std::vector<int16_t> out;
  host::AudioSplice sp(double(session::kExportAudioHz), session::kDsFrameHz, [&](const int16_t* a, uint32_t n) {
    out.insert(out.end(), a, a + size_t(n) * 2);
    return true;
  });
  const double per = double(session::kExportAudioHz) / session::kDsFrameHz;
  const std::vector<int16_t> loud(600 * 2, 12000);
  uint64_t frames = 0;
  std::vector<size_t> cuts;
  const uint32_t len[3] = {200, 90, 300};
  for (int s = 0; s < 3; ++s) {
    for (uint32_t k = 0; k < len[s]; ++k) CHECK(sp.push(loud.data(), s == 1 ? 560 : (s == 2 ? 540 : 547)));   // a little long, a little short
    frames += len[s];
    CHECK(sp.cut(frames));
    cuts.push_back(out.size() / 2);
    CHECK(std::abs(double(out.size() / 2) - double(frames) * per) <= 1.0);   // never off the picture
  }
  int worst = std::abs(int(out[0]));
  for (size_t i = 1; i < out.size() / 2; ++i) worst = std::max(worst, std::abs(int(out[2 * i]) - int(out[2 * (i - 1)])));
  for (size_t at_cut : cuts) CHECK(std::abs(int(out[2 * (at_cut - 1)])) <= 60);
  CHECK(worst <= 200);                                          // no step: 12000 in one pair would be the click
  const size_t mid = cuts[0] / 2;
  CHECK(out[2 * mid] == 12000 && out[2 * mid + 1] == 12000);    // the inside is untouched
}

// ── the app ─────────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {

class VPlat final : public PlatformServices {
 public:
  double t = 100.0;
  std::vector<std::string> folders;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string& p) override { folders.push_back(p); }
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

struct VRig {
  test::Scratch dir;
  VPlat plat;
  std::unique_ptr<AppMachine> m;
  std::shared_ptr<session::ReplaySource> src;
  bool clip;
  int high_bits = kVideoHighAll;   // [3.7 P-VIDEO2]
  explicit VRig(const std::string& name, bool clip_export = true) : dir(name), clip(clip_export) { boot(); }
  void boot() {   // also: the app starts again over the same data folder
    m.reset();
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    cfg.replay_analysis = true;
    cfg.clip_export = clip;
    cfg.clip_dir = (dir.dir / "Movies").u8string();
    cfg.video_export = clip;
    cfg.video_high = [this] { return high_bits; };   // [3.7 P-VIDEO2]
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  std::string make_replay(const std::string& file) {
    const fs::path d = dir.dir / "data" / "replays";
    fs::create_directories(d);
    const std::string path = test::S(d / file);
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ali"}, replay::ReplayPlayer{1, "Veli"}, replay::ReplayPlayer{2, "Can"}};
    replay::RecorderSink s(path, h);
    s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplaySeedPoint p;
    p.ds_epoch = 7;
    p.next_n = 1;
    p.frame = 100;
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
    s.seed(p, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(4096, 0x5A)},
               session::ReplayBlob{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())},
               session::ReplayBlob{"meta", std::vector<uint8_t>(meta.begin(), meta.end())}});
    for (uint32_t n = 1; n <= 9000; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7;
      st.n = n;
      st.frame = 100 + n;
      st.recv_bitmap = 7;
      st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7, 8, 9, 10, 11};
      s.set(st);
    }
    return s.finish(true) ? path : std::string();
  }
  // an «Analiz» result of the file: seat 0 hits both others at each of `at`
  bool analyse(const std::string& path, const std::vector<uint32_t>& at_n) {
    hl::AnalysisResult r;
    r.kind = hl::SourceKind::Device;
    r.content = replay::replay_content_id(path);
    r.replay_size = uint64_t(fs::file_size(fs::u8path(path)));
    for (uint32_t n : at_n)
      for (int victim : {1, 2})
        for (hl::Prim what : {hl::Prim::Kill, hl::Prim::Death}) {
          hl::PrimEv e;
          e.what = what;
          e.at = hl::Key{7, n};
          e.seat = int8_t(what == hl::Prim::Kill ? 0 : victim);
          e.other = int8_t(what == hl::Prim::Kill ? victim : 0);
          r.prims.push_back(hl::to_stored(e));
        }
    r.round_starts = {{7, 1}, {7, 4000}};
    r.end = {7, 9000};
    r.sets = r.updates = 9000;
    r.ended = true;
    std::string why;
    return hl::analysis_save((dir.dir / "data" / "replay_analysis").u8string(), r, &why);
  }
  bool play_at(const std::string& path, uint32_t n) {
    m->apply(nav_action(AppState::Replays));
    tick();
    m->apply(make_action(UiActionKind::ReplayPlay, path));
    auto q = m->take_requests();
    if (!q.start_session || !q.start_session->replay_source) return false;
    src = q.start_session->replay_source;
    m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""}, session::SessionStats{});
    src->report(at(7, n));
    tick();
    return true;
  }
  UiReplayPlayer pl() { return m->snapshot().replay.player; }
  void act(UiActionKind k, int v = 0) {
    UiAction a = make_action(k);
    a.value = v;
    m->apply(a);
  }
};

}  // namespace

// The marks live outside the replay file, come back when the app starts again, follow a new analysis, and go with the replay.
TEST(p_video1_app_marks_stay) {
  VRig r("video1-marks-app");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!path.empty() && r.analyse(path, {1500, 3000, 6000}));
  const std::string before = test::read_file(fs::u8path(path));
  CHECK(r.play_at(path, 500));
  UiReplayPlayer p = r.pl();
  CHECK(p.can_mark && p.highlights.size() == 3 && p.marked == 0 && p.video_captions);
  if (p.highlights.size() != 3) return;
  r.act(UiActionKind::ReplayMark, 2);
  p = r.pl();
  CHECK(p.marked == 1 && p.highlights[2].marked && p.marked_ms > 5000 && p.marked_ms < 20000);
  r.act(UiActionKind::ReplayMarkStars);
  int stars = 0;
  for (const UiHighlight& h : p.highlights) stars += h.star && !h.marked;
  CHECK_EQ(r.pl().marked, 1 + stars);
  r.act(UiActionKind::ReplayMarkClear);
  CHECK(r.pl().marked == 0 && r.pl().marked_ms == 0);
  r.act(UiActionKind::ReplayMark, 0);
  r.act(UiActionKind::ReplayMark, 2);
  r.act(UiActionKind::ReplayMark, 99);   // no such row
  CHECK_EQ(r.pl().marked, 2);
  r.boot();
  CHECK(r.play_at(path, 500));
  p = r.pl();
  CHECK(p.marked == 2 && p.highlights[0].marked && !p.highlights[1].marked && p.highlights[2].marked);
  r.boot();
  CHECK(r.analyse(path, {1520, 3000}));   // a new analysis: the first a little later, the last no longer there
  CHECK(r.play_at(path, 500));
  p = r.pl();
  CHECK(p.highlights.size() == 2 && p.marked == 1 && p.highlights[0].marked);
  CHECK(test::read_file(fs::u8path(path)) == before);   // the replay file was never written
  const std::string marks = mo::marks_path((r.dir.dir / "data" / "replay_marks").u8string(), replay::replay_content_id(path));
  CHECK(fs::exists(fs::u8path(marks)));
  r.boot();
  r.src.reset();   // [3.7 Y-WINDOWS] this test's own open file: Windows deletes no file that is open
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayDelete, path));
  CHECK(!fs::exists(fs::u8path(path)) && !fs::exists(fs::u8path(marks)));
}

TEST(p_video1_app_not_offered) {
  VRig r("video1-off", false);   // no encoder here (Switch, PS4): no marks, no video
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.analyse(path, {1500}));
  CHECK(r.play_at(path, 500));
  CHECK(!r.pl().can_mark);
  r.act(UiActionKind::ReplayMark, 0);
  CHECK_EQ(r.pl().marked, 0);
  r.act(UiActionKind::ReplayMarkVideo, 0);
  CHECK(!r.m->take_requests().start_video_export.has_value());
}

// «Video oluştur»: the request, the card in the video's words, done / «Tekrara dön».
TEST(p_video1_app_video) {
  VRig r("video1-video");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.analyse(path, {1500, 1700, 6000}));
  CHECK(r.play_at(path, 500));
  r.act(UiActionKind::ReplayMarkVideo, kVideoExportCaptions);   // nothing marked: nothing starts, the replay goes on
  auto q = r.m->take_requests();
  CHECK(!q.start_video_export.has_value() && !q.stop_session);
  const size_t rows = r.pl().highlights.size();
  for (size_t i = 0; i < rows; ++i) r.act(UiActionKind::ReplayMark, int(i));
  const UiReplayPlayer p = r.pl();
  r.act(UiActionKind::ReplayMarkVideo, video_export_value(DisplayFilter::Crt, true, 50, 80) | kVideoExportCaptions);
  q = r.m->take_requests();
  CHECK(q.stop_session && q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const VideoExportRequest v = *q.start_video_export;
  CHECK(v.clip.on && v.clip.jump && !v.server && v.framed && v.filter == DisplayFilter::Crt && v.music == 50 && v.effects == 80);
  CHECK(!v.clip.parts.empty() && v.clip.parts.size() <= rows);
  size_t captions = 0;
  uint32_t last = 0;
  for (const auto& part : v.clip.parts) {
    CHECK(part.e == 7 && part.from_n >= last && part.from_n < part.to_n && part.to_n <= 9000);
    last = part.to_n;
    captions += part.captions.size();
    for (const auto& c : part.captions) {
      CHECK(c.title.rfind("Tur ", 0) == 0);
      CHECK_EQ(c.names, std::string("Ali → Veli, Can"));
    }
  }
  CHECK_EQ(captions, rows);
  CHECK(v.clip.parts.back().captions.back().title.rfind("Tur 2 · ", 0) == 0);
  CHECK_EQ(v.total_ms, p.marked_ms);
  CHECK_EQ(v.out_path, test::S(r.dir.dir / "Movies" / "20261025-120000_oda-secmeler.mp4"));
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.export_job.state == UiExportState::Running && in.replay.list.export_job.moments);
  test::write_file(fs::u8path(v.out_path), "x");
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Done;
  rep.path = v.out_path;
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::Done && in.replay.list.export_job.clip_resume && in.replay.list.export_job.clip_share == 1);
  CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Video kaydedildi.");
  CHECK_EQ(r.plat.folders.size(), size_t(1));
  r.m->apply(make_action(UiActionKind::ReplayClipResume));
  q = r.m->take_requests();
  CHECK(q.start_session.has_value() && q.start_session->replay_source);
  if (!q.start_session || !q.start_session->replay_source) return;
  r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""}, session::SessionStats{});
  q.start_session->replay_source->report(at(7, 500));
  r.tick();
  // the switch is remembered; without captions no text goes along; a second video gets a name of its own
  CHECK_EQ(r.pl().marked, int(rows));
  r.act(UiActionKind::ReplayMarkVideo, 0);
  q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  for (const auto& part : q.start_video_export->clip.parts) CHECK(part.captions.empty());
  CHECK(q.start_video_export->out_path != v.out_path);
  rep.state = VideoExportReport::State::Cancelled;
  r.m->on_video_export(rep);
  r.boot();
  CHECK(r.play_at(path, 500));
  CHECK(!r.pl().video_captions);
}

// ── [3.7 P-VIDEO2] «Beleşçi» and a result made before it ─────────────────────────────────────────────────────────────

// An «Analiz» result of the build before: its list and its marks work as they did, the row offers «Analiz» again, and only the new result knows
// the moment. The marks come through.
TEST(p_video2_app_an_older_analysis_still_works) {
  VRig r("video2-old-analysis");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!path.empty() && r.analyse(path, {1500, 3000, 6000}));
  const std::string content = replay::replay_content_id(path), dir = (r.dir.dir / "data" / "replay_analysis").u8string();
  const fs::path file = fs::u8path(hl::analysis_path(dir, content));
  std::string b = test::read_file(file);
  CHECK(b.size() > 80 && b[8] == char(hl::kAnalysisVersion));
  {   // the same list as version 2 wrote it ([3.7 P-OZET] version 4's cards section is not in it)
    hl::AnalysisResult was;
    std::string why0;
    CHECK(hl::analysis_decode(std::vector<uint8_t>(b.begin(), b.end()), &was, &why0));
    was.cards.clear();
    const std::vector<uint8_t> v = hl::analysis_encode(was);
    b.assign(v.begin(), v.end() - 48);   // [3.7 P-CILA3] nor version 7's clock, [3.7 Z-FILM] nor version 8's two sections
    b.append(32, '\0');
  }
  b[8] = 2;
  const app::lchan::Key32 h = app::lchan::sha256(b.substr(0, b.size() - 32));
  for (size_t i = 0; i < 32; ++i) b[b.size() - 32 + i] = char(h[i]);
  test::write_file(file, b);
  const auto analysed = [&] {
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    for (const UiReplayEntry& e : r.m->snapshot().replay.list.entries)
      if (e.path == path) return e.analysed;
    CHECK(false);
    return false;
  };
  r.boot();
  CHECK(!analysed());
  CHECK(r.play_at(path, 500));
  UiReplayPlayer p = r.pl();
  CHECK(p.can_mark && p.hl_state == 2 && p.highlights.size() == 3);
  r.act(UiActionKind::ReplayMark, 1);
  CHECK_EQ(r.pl().marked, 1);
  CHECK(fs::exists(file));
  // analysed again: seat 0's first key of round 2 goes straight to the exit
  CHECK(r.analyse(path, {1500, 3000, 6000}));
  hl::AnalysisResult a;
  std::string why;
  CHECK(hl::analysis_load(dir, content, uint64_t(fs::file_size(fs::u8path(path))), &a, &why) && a.version == hl::kAnalysisVersion);
  a.prims.push_back(replay::HlPrim{uint8_t(hl::Prim::KeyTake), 7, 8000, 0, -1});
  a.prims.push_back(replay::HlPrim{uint8_t(hl::Prim::Steal), 7, 8000, 0, -1});
  a.prims.push_back(replay::HlPrim{uint8_t(hl::Prim::Goal), 7, 8080, 0, -1});
  CHECK(hl::analysis_save(dir, a, &why));
  r.boot();
  CHECK(analysed());
  CHECK(r.play_at(path, 500));
  p = r.pl();
  CHECK_EQ(p.highlights.size(), size_t(4));
  if (p.highlights.size() != 4) return;
  CHECK(p.marked == 1 && p.highlights[1].marked);
  CHECK(p.highlights[3].star && p.highlights[3].kinds == std::vector<uint8_t>{uint8_t(hl::Kind::Freeloader)});
  CHECK_EQ(moment_label(Lang::Tr, p.highlights[3]), std::string("Beleşçi"));
  CHECK_EQ(moment_label(Lang::En, p.highlights[3]), std::string("Freeloader"));
  // ... and it is written on its picture like every other moment
  r.act(UiActionKind::ReplayMark, 3);
  r.act(UiActionKind::ReplayMarkVideo, kVideoExportCaptions);
  const auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.start_video_export->clip.parts.back().captions.size() == 1);
  if (!q.start_video_export) return;
  CHECK_EQ(q.start_video_export->clip.parts.back().captions[0].title, std::string("Tur 2 · Beleşçi"));
  CHECK_EQ(q.start_video_export->clip.parts.back().captions[0].names, std::string("Ali"));
}

// ── [3.7 P-VIDEO2] «Kalite: Normal / Yüksek» ─────────────────────────────────────────────────────────────────────────

// One bit of the window's value; every other value stays what it was. The picture and the bit rate of every choice, and the file's size.
TEST(p_video2_quality_values_and_sizes) {
  CHECK_EQ(kVideoExportHigh, 0x40);
  for (int m : {0, 37, 100})
    for (int e : {0, 100})
      for (bool framed : {false, true}) {
        const int v = video_export_value(DisplayFilter::Hqx, framed, m, e) | kVideoExportCaptions;
        CHECK_EQ(v & kVideoExportHigh, 0);
        CHECK(video_export_music(v | kVideoExportHigh) == m && video_export_effects(v | kVideoExportHigh) == e);
      }
  const auto is = [](VideoPicture p, int w, int h) { return p.w == w && p.h == h; };
  for (bool whole : {false, true})
    for (DisplayFilter f : {DisplayFilter::Standard, DisplayFilter::Xbrz}) {
      CHECK(is(video_picture(whole, f, true, true, false), 1920, 1080) && is(video_picture(whole, f, true, false, true), 3840, 2160));
      CHECK(is(video_picture(whole, f, false, false, true), 1536, 2304));
      const bool small = !whole && f == DisplayFilter::Standard;
      CHECK(is(video_picture(whole, f, false, false, false), small ? 512 : 1024, small ? 768 : 1536));
      CHECK(is(video_picture(whole, f, false, true, false), 1024, 1536));
      CHECK(video_picture(whole, f, true, false, true).bitrate > 2 * video_picture(whole, f, true, false, false).bitrate);
    }
  const double n = video_file_mb(VideoPicture{0, 0, 10000000}, false, 15);
  CHECK(n > 18.9 && n < 19.0);
}

// The choice reaches the job, is remembered for all three windows, and is written only when it is not the default.
TEST(p_video2_quality_is_remembered) {
  VRig r("video2-quality");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.analyse(path, {1500, 6000}));
  CHECK(r.play_at(path, 500));
  CHECK(!r.pl().video_high && r.pl().video_high_ok == 3);
  r.act(UiActionKind::ReplayClip, video_export_value(DisplayFilter::Xbrz, true));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export && !q.start_video_export->high);
  const fs::path file = r.dir.dir / "data" / "launcher_settings.json";
  CHECK(test::read_file(file).find("video_high") == std::string::npos);
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Cancelled;
  r.m->on_video_export(rep);
  r.boot();
  CHECK(r.play_at(path, 500));
  r.act(UiActionKind::ReplayClip, video_export_value(DisplayFilter::Xbrz, true) | kVideoExportHigh);
  q = r.m->take_requests();
  CHECK(q.start_video_export && q.start_video_export->high && q.start_video_export->framed);
  r.m->on_video_export(rep);
  CHECK(test::read_file(file).find("\"video_high\"") != std::string::npos);
  r.boot();
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK(r.m->snapshot().replay.list.video_high);   // «Videoya çevir» opens with it too
  CHECK(r.play_at(path, 500));
  CHECK(r.pl().video_high);
  r.act(UiActionKind::ReplayMark, 0);
  r.act(UiActionKind::ReplayMarkVideo, video_export_value(DisplayFilter::Xbrz, false));
  q = r.m->take_requests();
  CHECK(q.start_video_export && !q.start_video_export->high);
  CHECK(test::read_file(file).find("video_high") == std::string::npos);
}

// An encoder that does not take a picture: it is never asked for, and the windows get told which.
TEST(p_video2_quality_the_device_cannot) {
  VRig r("video2-cannot");
  r.high_bits = kVideoHighClipBare | kVideoHighExportFramed;
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.play_at(path, 500));
  CHECK_EQ(r.pl().video_high_ok, 2);
  r.act(UiActionKind::ReplayClip, video_export_value(DisplayFilter::Xbrz, true) | kVideoExportHigh);
  auto q = r.m->take_requests();
  CHECK(q.start_video_export && !q.start_video_export->high);
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Cancelled;
  r.m->on_video_export(rep);
  r.boot();
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK_EQ(r.m->snapshot().replay.list.video_high_ok, 1);
  CHECK(r.play_at(path, 500));
  r.act(UiActionKind::ReplayClip, video_export_value(DisplayFilter::Xbrz, false) | kVideoExportHigh);
  q = r.m->take_requests();
  CHECK(q.start_video_export && q.start_video_export->high);
  // the encoder failed there all the same: the video was made at Normal, and the player is told
  rep.state = VideoExportReport::State::Done;
  rep.path = q.start_video_export->out_path;
  rep.lowered = true;
  test::write_file(fs::u8path(rep.path), "x");
  r.m->on_video_export(rep);
  bool told = false;
  for (const auto& t : r.m->snapshot().toasts) told = told || t.text.tr.rfind("Yüksek kalite bu cihazda olmadı", 0) == 0;
  CHECK(told);
}
