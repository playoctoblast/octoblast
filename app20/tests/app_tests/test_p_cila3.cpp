// app20/tests/app_tests/test_p_cila3.cpp -- [3.7 P-CILA3] polish of the videos (docs/v37/P-CILA3.md): the length a player is told (the analysis'
// clock), the end of a clip and the captions of a slowed game, the free space before a long video, a waiting video and Photos.
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "app/lobby_chan.h"
#include "app/replay/analysis.h"
#include "app/replay/clip_window.h"
#include "app/replay/moments.h"
#include "app/replay/replay_io.h"
#include "app/replay/summary.h"
#include "host/desktop/video_out.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace hl = blt2::replay::hl;
namespace mo = blt2::replay::moments;
namespace su = blt2::replay::summary;
namespace clip = blt2::replay::clip;

namespace {

session::ReplayProgress at7(uint32_t n) {
  session::ReplayProgress p;
  p.started = p.key_valid = true;
  p.key_e = 7, p.key_n = n, p.sets = n;
  p.t_ms = uint32_t(double(n) * 1000.0 / hl::kSetsPerSecond);
  return p;
}
uint32_t ms_of(double pictures) { return uint32_t(pictures * 1000.0 / hl::kSetsPerSecond + 0.5); }

// one picture a set, but sets 1000 .. 2000 two each, and 100 pictures without a set in front of set 1 and at the end
std::vector<hl::ClockMark> slow_clock(uint32_t end, uint32_t epoch = 7) {
  std::vector<hl::ClockMark> v;
  const auto pic = [](uint32_t n) { return 100 + n + (n > 1000 ? std::min(n, 2000u) - 1000 : 0); };
  for (uint32_t n = 1; n < end; n += hl::kClockStep) v.push_back({{epoch, n}, pic(n)});
  v.push_back({{epoch, end}, pic(end) + 100});
  return v;
}

struct FakePhotos final : public VideoShelf {
  Access acc = Access::Granted;
  bool fail = false, android = false;
  int asked = 0, tries = 0;
  std::vector<std::string> library;
  Access access() override { return acc; }
  void ask() override { ++asked; }
  bool direct() const override { return android; }
  void save(const std::string& path) override {
    ++tries;
    if (!fail) library.push_back(fs::u8path(path).filename().u8string()), fs::remove(fs::u8path(path));
  }
  Save saved(std::string* err) override {
    if (fail) *err = "Photos is busy";
    return fail ? Save::Failed : Save::Done;
  }
};

class CPlat final : public PlatformServices {
 public:
  double t = 100.0;
  Os o = Os::MacOs;
  Os os() const override { return o; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  bool share_file(const std::string&, const std::string&) override { return true; }
  std::string display_path(const std::string& p) const override { return p; }
};

struct CRig {
  test::Scratch dir;
  CPlat plat;
  std::unique_ptr<AppMachine> m;
  std::shared_ptr<FakePhotos> photos;
  std::shared_ptr<session::ReplaySource> src;
  int64_t free_bytes = int64_t(500) * 1000000000;
  explicit CRig(const std::string& name, Os os = Os::MacOs) : dir(name) {
    plat.o = os;
    if (is_mobile_os(os)) photos = std::make_shared<FakePhotos>(), photos->android = os == Os::Android;
    boot();
  }
  void boot() {
    m.reset();
    AppConfig cfg;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    std::map<std::string, std::string> env;
    if (plat.o == Os::MacOs) env["BLT2_CONFIG_DIR"] = data().u8string();
    cfg.v3_setup = false;
    cfg.os = plat.o;
    cfg.base_dir = data().u8string();
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = cfg.replay_analysis = cfg.clip_export = cfg.video_export = true;
    cfg.video_shelf = photos;
    cfg.free_space = [this](const std::string&) { return free_bytes; };
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ali"));
  }
  fs::path data() const { return dir.dir / "data"; }
  void run(double seconds) {
    for (double u = 0; u < seconds; u += 0.5) m->tick(plat.t += 0.5);
  }
  std::string make_replay(uint32_t sets = 9000) {
    const fs::path d = data() / "replays";
    fs::create_directories(d);
    const std::string path = test::S(d / "20261025-120000_oda.blt2rep");
    replay::ReplayHeader h;
    h.room_name = "Oda", h.room_kind = "lan", h.created_unix = 1792000000, h.local_slots = {0};
    h.players = {replay::ReplayPlayer{0, "Ali"}, replay::ReplayPlayer{1, "Veli"}, replay::ReplayPlayer{2, "Can"}};
    replay::RecorderSink s(path, h);
    s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplaySeedPoint p;
    p.ds_epoch = 7, p.next_n = 1, p.frame = 100;
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n", meta = "blt2-replay-meta 1\nconsumed 1\n";
    s.seed(p, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(4096, 0x5A)},
               session::ReplayBlob{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())},
               session::ReplayBlob{"meta", std::vector<uint8_t>(meta.begin(), meta.end())}});
    for (uint32_t n = 1; n <= sets; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7, st.n = n, st.frame = 100 + n, st.recv_bitmap = 7, st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7, 8, 9, 10, 11};
      s.set(st);
    }
    return s.finish(true) ? path : std::string();
  }
  // seat 0 hits both others at each of `at_n`; `version` 6: as the build before wrote it (no clock)
  bool analyse(const std::string& path, const std::vector<uint32_t>& at_n, const std::vector<hl::ClockMark>& clock, int version = hl::kAnalysisVersion) {
    hl::AnalysisResult r;
    r.content = replay::replay_content_id(path);
    r.replay_size = uint64_t(fs::file_size(fs::u8path(path)));
    for (uint32_t n : at_n)
      for (int victim : {1, 2})
        for (hl::Prim what : {hl::Prim::Kill, hl::Prim::Death}) {
          hl::PrimEv e;
          e.what = what, e.at = hl::Key{7, n};
          e.seat = int8_t(what == hl::Prim::Kill ? 0 : victim), e.other = int8_t(what == hl::Prim::Kill ? victim : 0);
          r.prims.push_back(hl::to_stored(e));
        }
    r.round_starts = {{7, 1}, {7, 4000}};
    r.end = {7, 9000};
    r.sets = r.updates = 9000;
    r.ended = true;
    r.clock = clock;
    const std::string d = (data() / "replay_analysis").u8string();
    std::string why;
    if (!hl::analysis_save(d, r, &why)) return false;
    if (version == hl::kAnalysisVersion) return true;
    std::vector<uint8_t> b = hl::analysis_encode(r);
    b.resize(b.size() - 44);   // the (empty) clock, [3.7 Z-FILM] scenes and rounds' games, and the checksum
    b[8] = uint8_t(version);
    const app::lchan::Key32 h = app::lchan::sha256(std::string(b.begin(), b.end()));
    b.insert(b.end(), h.begin(), h.end());
    test::write_file(fs::u8path(hl::analysis_path(d, r.content)), std::string(b.begin(), b.end()));
    return true;
  }
  UiReplayEntry entry() {
    m->apply(nav_action(AppState::Replays));
    m->tick(plat.t += 0.1);
    const auto in = m->snapshot();
    return in.replay.list.entries.empty() ? UiReplayEntry{} : in.replay.list.entries.front();
  }
  bool play_at(const std::string& path, uint32_t n) {
    m->apply(nav_action(AppState::Replays));
    m->tick(plat.t += 0.1);
    m->apply(make_action(UiActionKind::ReplayPlay, path));
    auto q = m->take_requests();
    if (!q.start_session || !q.start_session->replay_source) return false;
    src = q.start_session->replay_source;
    m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""}, session::SessionStats{});
    src->report(at7(n));
    m->tick(plat.t += 0.1);
    return true;
  }
  void act(UiActionKind k, const std::string& text = "", int value = 0, int index = 0) {
    UiAction a = make_action(k, text);
    a.value = value, a.index = index;
    m->apply(a);
  }
  std::string toast() const {
    const UiFrameInput in = m->snapshot();
    return in.toasts.empty() ? "" : in.toasts.back().text.tr;
  }
};
constexpr int kChoice = kVideoExportDialog | kVideoExportFramed | kVideoExportCaptions;

}  // namespace

// ── the clock ───────────────────────────────────────────────────────────────────────────────────────────────────────

TEST(p_cila3_clock) {
  const std::vector<hl::ClockMark> c = slow_clock(9000);
  const auto between = [&](uint32_t a, uint32_t b) { return hl::pictures_between(c, {7, a}, {7, b}, false); };
  CHECK(std::abs(between(100, 700) - 600) < 0.01);
  CHECK(std::abs(between(1200, 1500) - 600) < 0.01);          // two pictures a set
  CHECK(std::abs(between(900, 2100) - 2200) < 3);             // (a change between two marks is spread over them)
  CHECK(between(500, 500) == 0 && between(600, 500) == 0);
  CHECK(hl::pictures_between({}, {7, 100}, {7, 700}, false) == 600);
  CHECK(hl::pictures_between(c, {8, 1200}, {8, 1500}, false) == 300);   // another session: its sets
  CHECK(std::abs(hl::pictures_between(c, {8, 1200}, {8, 1500}, true) - 600) < 0.01);   // a server replay's
  std::vector<hl::ClockMark> two = slow_clock(9000, 3);       // two sessions in one file
  for (hl::ClockMark m : c) m.pictures += 20000, two.push_back(m);
  CHECK(std::abs(hl::pictures_between(two, {7, 1200}, {7, 1500}, false) - 600) < 0.01);
  CHECK(std::abs(hl::pictures_between(two, {3, 100}, {3, 700}, false) - 600) < 0.01);

  hl::AnalysisResult r, q;
  r.content = std::string(64, 'c'), r.replay_size = 5, r.end = {7, 9000}, r.sets = 9000, r.ended = true, r.clock = c;
  std::string why;
  const std::vector<uint8_t> b = hl::analysis_encode(r);
  CHECK(b.size() <= hl::kAnalysisMaxBytes && hl::analysis_decode(b, &q, &why) && q.version == hl::kAnalysisVersion && q.clock == c);
  for (size_t cut = 1; cut < 60; ++cut) CHECK(!hl::analysis_decode(std::vector<uint8_t>(b.begin(), b.end() - std::ptrdiff_t(cut)), &q, &why));
  std::swap(r.clock[3], r.clock[4]);   // a clock that runs back is refused
  CHECK(!hl::analysis_decode(hl::analysis_encode(r), &q, &why) && why.rfind("clock", 0) == 0);
  r.clock.assign(hl::kAnalysisMaxClock + 1, hl::ClockMark{});   // too long: none, the result stays good
  CHECK(hl::analysis_decode(hl::analysis_encode(r), &q, &why) && q.clock.empty());
}

// H-442 5, K-3, SURE-TAHMIN: every window says the length the video will have; the job's progress and the size count with the same number
TEST(p_cila3_the_length_shown_is_the_videos) {
  CRig r("cila3-length");
  const std::string path = r.make_replay();
  CHECK(!path.empty() && r.analyse(path, {1500}, slow_clock(9000)));
  r.boot();
  const UiReplayEntry e = r.entry();
  CHECK(e.analysed && e.ozet == 1);
  CHECK_EQ(e.video_ms, ms_of(100 + 9000 + 1000 + 100));   // the whole match: every picture
  // «Maç özeti»: the take's real pictures, the slow part, the card
  r.act(UiActionKind::ReplaySummary, path, kChoice);
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const su::Story& st = q.start_video_export->clip.stories.at(0);
  CHECK(st.takes.size() == 1 && st.takes[0].from >= 1000 && st.takes[0].to <= 2000);
  CHECK(std::abs(double(e.ozet_ms) - ms_of(2.0 * (st.takes[0].to - st.takes[0].from) + su::kSlowCost + su::kCardFrames)) <= 20);
  CHECK_EQ(q.start_video_export->total_ms, e.ozet_ms);
  r.m->on_video_export([] { VideoExportReport d; d.state = VideoExportReport::State::Cancelled; return d; }());
  // «Videoya çevir»
  r.act(UiActionKind::ReplayExport, path, video_export_value(DisplayFilter::Xbrz, true));
  q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.start_video_export->total_ms == e.video_ms);
  r.m->on_video_export([] { VideoExportReport d; d.state = VideoExportReport::State::Cancelled; return d; }());
  // «Video oluştur»
  CHECK(r.play_at(path, 500));
  r.act(UiActionKind::ReplayMark, "", 0);
  const UiReplayPlayer pl = r.m->snapshot().replay.player;
  CHECK(pl.marked == 1 && pl.ozet_ms == e.ozet_ms);
  r.act(UiActionKind::ReplayMarkVideo, "", kChoice);
  q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const auto& part = q.start_video_export->clip.parts.at(0);
  CHECK(std::abs(double(pl.marked_ms) - ms_of(2.0 * (part.to_n - part.from_n))) <= 60);
  CHECK_EQ(q.start_video_export->total_ms, pl.marked_ms);
}

// a result without a clock (a very long replay): it is still "analysed", the lengths are the sets' as before. [3.7 Z-FILM] one of a TEST build before
// version 8 does not know who was a computer when: «Analiz» is offered again and there is no summary until then
TEST(p_cila3_an_analysis_without_a_clock) {
  CRig r("cila3-v6");
  const std::string path = r.make_replay();
  CHECK(r.analyse(path, {1500}, {}, 6));
  r.boot();
  CHECK(!r.entry().analysed && r.entry().ozet <= 0);
  CHECK(r.analyse(path, {1500}, {}));
  r.boot();
  const UiReplayEntry e = r.entry();
  CHECK(e.analysed && e.ozet == 1 && e.ozet_ms > 0 && e.video_ms == 0);
  r.act(UiActionKind::ReplayExport, path, video_export_value(DisplayFilter::Xbrz, true));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.start_video_export->total_ms == e.duration_ms);
}

// ── a slowed game ───────────────────────────────────────────────────────────────────────────────────────────────────

// H-442 7: «Paylaş» in a fight where every set lasts two pictures: the clip goes on to 5 s after the moment
TEST(p_cila3_clip_keeps_its_end_when_the_game_slows) {
  const clip::Window w = clip::window_at(clip::Key{7, 5000});
  clip::Gate g(w, true);
  g.controls(), g.controls();
  g.after_step(at7(w.from.n), 0);
  uint32_t last = 0;
  for (uint32_t k = 1; !g.done() && k < 5000; ++k) g.after_step(at7(last = w.from.n + k / 2), k);
  CHECK_EQ(last, w.to.n);
  clip::Gate odd(w, true);   // pictures and no sets: still ended
  odd.controls(), odd.controls();
  odd.after_step(at7(w.from.n), 0);
  odd.after_step(at7(w.from.n + 1), w.max_frames);
  CHECK(odd.done() && w.max_frames <= clip::sets_of(60));
}

// H-442 9: two joined moments, the first one slowed: the second caption comes with its moment, not before it
TEST(p_cila3_caption_comes_with_its_moment) {
  mo::Segment s;
  s.from = {7, 1000}, s.to = {7, 2200};
  const std::vector<mo::CaptionTime> t = mo::caption_times(s, {1000, 1600});
  CHECK_EQ(t.size(), size_t(2));
  uint32_t k0 = 0;
  while (mo::caption_alpha(t[1], k0) <= 0) ++k0;
  CHECK_EQ(1001 + k0 / 2, 1301u);   // what counting pictures did: 5 s of the game too early
  uint32_t first_set = 0, last_set = 0;
  for (uint32_t k = 0; k < 2400; ++k) {   // two pictures a set
    const uint32_t n = 1001 + k / 2;
    if (mo::caption_alpha(t[1], mo::caption_place(s, n)) <= 0) continue;
    if (first_set == 0) first_set = n;
    last_set = n;
  }
  CHECK_EQ(first_set, 1601u);
  CHECK_EQ(last_set, 1600u + mo::kCaptionSets);
  CHECK(mo::caption_place(s, 900) == 0 && mo::caption_place(s, 1001) == 0 && mo::caption_place(s, 2200) == s.sets() - 1);
}

// ── the free space ──────────────────────────────────────────────────────────────────────────────────────────────────

// H-443 4, REV-TEL-2: the marked moments and the «Maç özeti» are checked as the whole replay is, on the computer too: nothing starts, the
// playback goes on, the message says how much is missing, and no earlier video goes
TEST(p_cila3_no_space_costs_nothing) {
  for (Os os : {Os::MacOs, Os::IOS, Os::Android}) {
    CRig r("cila3-space", os);
    const std::string path = r.make_replay();
    CHECK(r.analyse(path, {1500, 3000, 6000}, slow_clock(9000)));
    r.boot();
    const fs::path earlier = r.data() / "clips" / "20261025-110000_oda-tum-mac.mp4";
    fs::create_directories(earlier.parent_path());
    test::write_file(earlier, "earlier");
    r.free_bytes = 101000000;
    CHECK(r.entry().ozet == 3);
    for (int k = 0; k < 2; ++k) {   // from the list: the summary, the whole match
      r.act(k == 0 ? UiActionKind::ReplaySummary : UiActionKind::ReplayExport, path, k == 0 ? kChoice : video_export_value(DisplayFilter::Xbrz, true));
      const auto q = r.m->take_requests();
      CHECK(!q.start_video_export && !q.stop_session && r.toast().rfind("Yer yetmiyor: bu video için yaklaşık ", 0) == 0);
      CHECK(r.m->snapshot().replay.list.export_job.state == UiExportState::None);
    }
    CHECK(r.play_at(path, 500));
    r.act(UiActionKind::ReplayMarkStars);
    CHECK(r.m->snapshot().replay.player.marked == 3);
    for (int k = 0; k < 2; ++k) {   // from the player: the marked moments, the summary
      r.m->take_events();
      r.act(k == 0 ? UiActionKind::ReplayMarkVideo : UiActionKind::ReplaySummary, "", kChoice, 2);
      const auto q = r.m->take_requests();
      CHECK(!q.start_video_export && !q.stop_session);
      bool said = false;
      for (const AutoEvent& e : r.m->take_events())
        said = said || (e.event == (k == 0 ? "replay_moments_failed" : "replay_summary_failed") && e.detail_json.find("no space") != std::string::npos);
      CHECK(said);
    }
    CHECK(fs::exists(earlier));
    r.free_bytes = int64_t(5) * 1000000000;
    r.act(UiActionKind::ReplayMarkVideo, "", kChoice);
    CHECK(r.m->take_requests().start_video_export.has_value() && fs::exists(earlier));
  }
}

// ── Photos ──────────────────────────────────────────────────────────────────────────────────────────────────────────

namespace {
// a finished video under the share sheet of an app that ended; `ask`: Photos was not asked yet
std::string left_over(CRig& r) {
  const std::string path = r.make_replay(40);
  r.m->apply(nav_action(AppState::Replays));
  r.run(1);
  r.act(UiActionKind::ReplayExport, path, video_export_value(DisplayFilter::Xbrz, true));
  auto q = r.m->take_requests();
  if (!q.start_video_export) return {};
  const std::string out = q.start_video_export->out_path;
  test::write_file(fs::u8path(out), "video");
  VideoExportReport d;
  d.state = VideoExportReport::State::Done, d.path = out, d.video_s = 60, d.elapsed_s = 60;
  r.m->on_video_export(d);
  return out;
}
}  // namespace

// REV-GAL2-1: the permission given while the app runs moves the waiting video at once, without a question and without a new start
TEST(p_cila3_photos_allowed_while_the_app_runs) {
  CRig r("cila3-allowed", Os::IOS);
  r.photos->acc = VideoShelf::Access::Ask;
  const std::string out = left_over(r);   // the app ends before its question is answered
  CHECK(!out.empty());
  r.photos->asked = 0;
  r.boot();
  r.run(5);
  CHECK(fs::exists(fs::u8path(out)) && r.photos->asked == 0 && r.photos->tries == 0);
  const fs::path mine = fs::u8path(out).parent_path() / "benim.mp4";
  test::write_file(mine, "mine");
  r.photos->acc = VideoShelf::Access::Granted;
  r.run(3);
  CHECK(!fs::exists(fs::u8path(out)) && r.photos->library.size() == 1 && r.photos->asked == 0 && fs::exists(mine));
  CHECK_EQ(r.toast(), std::string("Fotoğraflar'a kaydedildi."));
  r.boot();
  r.run(5);
  CHECK(r.photos->tries == 1);
}

// GAL-7: Photos fails: the video is in Files and says so once; tried again by itself, now and at the next start, until Photos takes it
TEST(p_cila3_photos_works_again) {
  for (bool restart : {false, true}) {
    CRig r("cila3-again", Os::IOS);
    r.photos->fail = true;
    const std::string out = left_over(r);
    r.run(5);
    CHECK(r.photos->tries == 1 && fs::exists(fs::u8path(out)));
    const std::string files = std::string("Dosyalar uygulamasında: ") + kAppTitle + " › clips";
    CHECK_EQ(r.m->snapshot().replay.list.export_job.place, files);
    r.act(UiActionKind::ReplayExportClose);
    r.run(70);
    CHECK(r.photos->tries == 2);
    int said = 0;
    for (const auto& t : r.m->snapshot().toasts) said += t.text.tr == files;
    CHECK_EQ(said, 0);
    r.run(3600);
    CHECK(r.photos->tries >= 4 && r.photos->tries <= 10 && fs::exists(fs::u8path(out)));   // rarer and rarer
    r.photos->fail = false;
    if (restart) r.boot();
    r.run(restart ? 5 : 1000);
    CHECK(!fs::exists(fs::u8path(out)) && r.photos->library.size() == 1);
    const int n = r.photos->tries;
    r.run(2000);
    CHECK_EQ(r.photos->tries, n);
  }
}

// ... and never a file the app does not know to be whole and its own
TEST(p_cila3_photos_again_only_whole_videos) {
  CRig r("cila3-whole", Os::IOS);
  r.photos->acc = VideoShelf::Access::Ask;
  const std::string out = left_over(r);
  r.boot();
  r.run(2);
  test::write_file(fs::u8path(out), "another file of the player");   // under the same name
  const std::string path = test::S(r.data() / "replays" / "20261025-120000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.act(UiActionKind::ReplayExport, path, video_export_value(DisplayFilter::Xbrz, true));   // and one that is being made
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  test::write_file(fs::u8path(host::video_part_path(q.start_video_export->out_path)), "half");
  test::write_file(fs::u8path(q.start_video_export->out_path), "whole, but the app has not heard of its end");
  r.photos->acc = VideoShelf::Access::Granted;
  r.run(10);
  CHECK(r.photos->tries == 0 && fs::exists(fs::u8path(out)) && fs::exists(fs::u8path(q.start_video_export->out_path)));
}
