// app20/tests/app_tests/test_p_klip.cpp -- [3.7 P-KLIP] the replay player's short clip (docs/v37/P-KLIP.md), offline: the window
// (10 s before the moment, 5 s after), the file name the phones' providers accept, the capture gate the export job runs, the 48 kHz
// resampler of the Windows / Android writers, and the app's flow: the button's gating, the request built from a playing replay,
// the card's life (running -> done: share sheet on phones, the folder on desktops; failed; cancelled -> back to the replay), and
// «Tekrara dön» (the playback again, paused at the moment).
#include <algorithm>
#include <cmath>

#include "app/app_api.h"
#include "app/json.h"
#include "app/replay/clip_window.h"
#include "app/replay/replay_io.h"
#include "host/desktop/pcm_resample.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;
namespace clip = blt2::replay::clip;

namespace {

session::ReplayProgress prog(uint32_t e, uint32_t n, bool seeking = false, bool ended = false) {
  session::ReplayProgress p;
  p.started = true;
  p.key_valid = true;
  p.key_e = e;
  p.key_n = n;
  p.seeking = seeking;
  p.ended = ended;
  p.sets = n;
  p.t_ms = uint32_t(double(n) * 1000.0 / clip::kSetsPerSecond);
  return p;
}

}  // namespace

TEST(p_klip_window) {
  const clip::Window w = clip::window_at(clip::Key{7, 1000});
  CHECK_EQ(w.at.n, 1000u);
  CHECK_EQ(w.from.e, 7u);
  CHECK_EQ(w.from.n, 1000u - clip::sets_of(10.0));   // 598 sets = 10 s at 59.8261
  CHECK_EQ(clip::sets_of(10.0), 598u);
  CHECK_EQ(w.to.e, 7u);
  CHECK_EQ(w.to.n, 1000u + clip::sets_of(5.0));
  CHECK_EQ(w.frames(), clip::sets_of(10.0) + clip::sets_of(5.0));
  CHECK_EQ(w.max_frames, clip::sets_of(48.0));   // [3.7 P-CILA3] was 20 s: test_p_cila3.cpp
  // the first seconds of a session: from clamps at the start, the clip is shorter at its front
  const clip::Window s = clip::window_at(clip::Key{3, 120});
  CHECK_EQ(s.from.n, 0u);
  CHECK_EQ(s.to.n, 120u + clip::sets_of(5.0));
  CHECK(s.frames() < w.frames());
  // the key order: epoch first
  CHECK(clip::key_less(clip::Key{1, 900}, clip::Key{2, 1}));
  CHECK(clip::key_less(clip::Key{2, 1}, clip::Key{2, 2}));
  CHECK(!clip::key_less(clip::Key{2, 2}, clip::Key{2, 2}));
}

TEST(p_klip_file_name) {
  CHECK_EQ(clip::file_name("20261025-120000_oda", 83500), std::string("20261025-120000_oda-klip-1m23s.mp4"));
  CHECK_EQ(clip::file_name("20261025-120000_oda", 0), std::string("20261025-120000_oda-klip-0m00s.mp4"));
  // a name with spaces, Turkish letters or a path character: every other byte becomes '-' (the providers' pattern)
  const std::string n = clip::file_name("Ayşe'nin odası/../x", 61000);
  CHECK(clip::file_name_ok(n));
  CHECK(n.find('/') == std::string::npos && n.find('.') == n.size() - 4);
  CHECK_EQ(clip::file_name("", 5000), std::string("tekrar-klip-0m05s.mp4"));
  CHECK(clip::file_name_ok(clip::file_name(std::string(300, 'a'), 3723000)));   // long stems are cut
  CHECK(clip::file_name_ok("a.mp4"));
  CHECK(!clip::file_name_ok(".mp4"));
  CHECK(!clip::file_name_ok("../a.mp4"));
  CHECK(!clip::file_name_ok("a b.mp4"));
  CHECK(!clip::file_name_ok("a.mp4.exe"));
  CHECK(!clip::file_name_ok("a.MP4"));
  CHECK(!clip::file_name_ok(std::string(121, 'a') + ".mp4"));
}

// The gate of a room / Party file: the first controls() answer is the start value (no jump), then the jump to `from`; frames are
// encoded from the first step that ended at or past `from` until `to` (or the cap, or the file's end).
TEST(p_klip_gate_jump) {
  const clip::Window w = clip::window_at(clip::Key{7, 1000});
  clip::Gate g(w, true);
  const session::ReplayControls c0 = g.controls();
  CHECK(!g.jump_delivered());
  const session::ReplayControls c1 = g.controls();
  CHECK(c1.jump != c0.jump);
  CHECK_EQ(c1.jump_e, w.from.e);
  CHECK_EQ(c1.jump_n, w.from.n);
  CHECK(!c1.paused && c1.speed <= 1);
  CHECK(g.jump_delivered());
  CHECK_EQ(g.controls().jump, c1.jump);   // asked once: the counter stays
  // a step still seeking: nothing yet
  g.after_step(prog(7, 300, true), 0);
  CHECK(g.phase() == clip::Gate::Phase::Pre);
  g.after_step(prog(7, w.from.n), 0);
  CHECK(g.capturing());
  g.after_step(prog(7, w.to.n - 1), 400);
  CHECK(g.capturing());
  g.after_step(prog(7, w.to.n), 897);
  CHECK(g.done() && !g.ended_early());
  // the cap: max_frames encoded ends it even before `to`
  clip::Gate cap(w, true);
  cap.controls();
  cap.controls();
  cap.after_step(prog(7, w.from.n), 0);
  cap.after_step(prog(7, w.from.n + 5), w.max_frames);
  CHECK(cap.done());
  // the file ends inside the window: done, flagged
  clip::Gate end(w, true);
  end.controls();
  end.controls();
  end.after_step(prog(7, w.from.n + 1), 0);
  end.after_step(prog(7, w.from.n + 50, false, true), 49);
  CHECK(end.done() && end.ended_early());
  // before the jump was asked for (no controls() call yet), a progress past `from` does not start the capture
  clip::Gate early(w, true);
  early.after_step(prog(7, w.from.n + 10), 0);
  CHECK(early.phase() == clip::Gate::Phase::Pre);
  CHECK_EQ(std::string(clip::to_string(clip::Gate::Phase::Capturing)), std::string("capturing"));
}

// Single-player: no jump; the file plays from its start, frames before `from` are dropped.
TEST(p_klip_gate_single) {
  const clip::Window w = clip::window_at(clip::Key{1, 2000});
  clip::Gate g(w, false);
  const session::ReplayControls c0 = g.controls();
  const session::ReplayControls c1 = g.controls();
  CHECK_EQ(c0.jump, c1.jump);
  g.after_step(prog(1, 10), 0);
  CHECK(g.phase() == clip::Gate::Phase::Pre);
  g.after_step(prog(1, w.from.n + 1), 0);
  CHECK(g.capturing());
  // the file ends before the window starts: done, nothing encoded (the job fails "no frames")
  clip::Gate g2(w, false);
  g2.after_step(prog(1, 50, false, true), 0);
  CHECK(g2.done() && g2.ended_early());
}

// The Windows / Android writers' 32,728 -> 48,000 Hz step: the rate, no seam between chunks, a tone stays a tone.
TEST(p_klip_resample) {
  constexpr int kIn = 32728, kOut = 48000;
  std::vector<int16_t> in(size_t(kIn) * 2);
  for (int i = 0; i < kIn; ++i) {
    const int16_t v = int16_t(8000.0 * std::sin(2.0 * 3.14159265358979 * 440.0 * double(i) / kIn));
    in[size_t(2 * i)] = v;
    in[size_t(2 * i + 1)] = int16_t(-v);
  }
  host::PcmResampler a(kIn, kOut), b(kIn, kOut);
  std::vector<int16_t> one, chunks;
  a.push(in.data(), uint32_t(kIn), &one);
  for (int off = 0; off < kIn; off += 547) b.push(in.data() + size_t(off) * 2, uint32_t(std::min(547, kIn - off)), &chunks);   // a DS frame's 547
  CHECK(one == chunks);
  const double got = double(one.size() / 2);
  CHECK(std::abs(got - double(kOut)) <= 3.0);   // one second in, one second out
  // the 440 Hz tone at the output rate: compare against the ideal sine (linear interpolation of a 440 Hz tone at 32.7 kHz is close)
  double err = 0;
  int mirror_bad = 0;
  const size_t n = one.size() / 2;
  for (size_t k = 0; k < n; ++k) {
    const double ideal = 8000.0 * std::sin(2.0 * 3.14159265358979 * 440.0 * double(k) / kOut);
    err = std::max(err, std::abs(double(one[2 * k]) - ideal));
    if (one[2 * k + 1] != int16_t(-one[2 * k])) ++mirror_bad;   // the right channel mirrors the left exactly (truncation toward zero)
  }
  CHECK(err < 60.0);
  CHECK_EQ(mirror_bad, 0);
}

namespace {

class KlipPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os o = Os::MacOs;
  std::vector<std::string> folders, shared;
  bool share_ok = true;
  Os os() const override { return o; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string& p) override { folders.push_back(p); }
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
  bool share_file(const std::string& path, const std::string& mime) override {
    shared.push_back(mime + " " + path);
    return share_ok;
  }
};

struct KlipRig {
  test::Scratch dir;
  KlipPlatform plat;
  std::unique_ptr<AppMachine> m;
  std::shared_ptr<session::ReplaySource> src;   // the playing replay's source (what the session would report to)
  KlipRig(const std::string& name, bool clip_export, Os os = Os::MacOs, bool use_dir = true) : dir(name) {
    plat.o = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = true;
    cfg.clip_export = clip_export;
    if (use_dir) cfg.clip_dir = (dir.dir / "Movies").u8string();
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path replays() const { return dir.dir / "data" / "replays"; }
  std::string make_replay(const std::string& file, const std::string& kind = "lan") {
    fs::create_directories(replays());
    const std::string path = test::S(replays() / file);
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = kind;
    h.created_unix = 1792000000;
    h.local_slots = {1};
    h.players = {replay::ReplayPlayer{0, "Ayşe"}, replay::ReplayPlayer{1, "Mert"}};
    replay::RecorderSink s(path, h);
    s.identity(std::string(64, 'a'), std::string(64, 'c'), "jit");
    session::ReplayBlob b1{"melonds_state", std::vector<uint8_t>(4096, 0x5A)};
    const std::string lc = "blt2-layerc-session 1\nnext_n 1\n";
    session::ReplayBlob b2{"layerc_session", std::vector<uint8_t>(lc.begin(), lc.end())};
    const std::string meta = "blt2-replay-meta 1\nconsumed 1\n";
    session::ReplayBlob b3{"meta", std::vector<uint8_t>(meta.begin(), meta.end())};
    session::ReplaySeedPoint at;
    at.ds_epoch = 7;
    at.next_n = 1;
    at.frame = 100;
    s.seed(at, {b1, b2, b3});
    for (uint32_t n = 1; n <= 1500; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7;
      st.n = n;
      st.frame = 100 + n;
      st.recv_bitmap = 3;
      st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7};
      s.set(st);
    }
    if (!s.finish(true)) return "";
    return path;
  }
  // plays `path` and has the session report the moment (7, n)
  bool play_at(const std::string& path, uint32_t n) {
    m->apply(nav_action(AppState::Replays));
    tick();
    m->apply(make_action(UiActionKind::ReplayPlay, path));
    auto q = m->take_requests();
    if (!q.start_session || !q.start_session->replay_source) return false;
    src = q.start_session->replay_source;
    m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                        session::SessionStats{});
    src->report(prog(7, n));
    tick();
    return true;
  }
  std::vector<std::string> events(const char* name) {
    std::vector<std::string> v;
    for (const auto& e : m->take_events())
      if (e.event == name) v.push_back(e.detail_json);
    return v;
  }
};

}  // namespace

// The button is drawn only where the host can encode a clip and while a replay plays on this device.
TEST(p_klip_button_gating) {
  {
    KlipRig r("klip-gate-off", false);
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    CHECK(r.play_at(path, 900));
    CHECK(!r.m->snapshot().replay.player.can_clip);
    r.m->apply(make_action(UiActionKind::ReplayClip));   // a forced action: refused, nothing starts
    CHECK(!r.m->take_requests().start_video_export.has_value());
    const UiFrameInput in = r.m->snapshot();
    CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Bu cihaz klip yapamıyor.");
  }
  {
    KlipRig r("klip-gate-on", true);
    const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
    CHECK(r.play_at(path, 900));
    CHECK(r.m->snapshot().replay.player.can_clip);
  }
}

// The request: a replay session on the same file, the window around the moment, the .mp4 in the clip folder; the playback stops
// (the emulator is the job's); the card shows on Tekrarlar; done opens the folder (desktop); «Tekrara dön» plays it again and
// jumps to the moment, paused.
TEST(p_klip_desktop_flow) {
  KlipRig r("klip-desk", true);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.play_at(path, 900));
  r.m->take_events();
  r.m->apply(make_action(UiActionKind::ReplayClip));
  auto q = r.m->take_requests();
  CHECK(q.stop_session);
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const VideoExportRequest& v = *q.start_video_export;
  CHECK(v.cfg.kind == session::SessionKind::Replay && v.cfg.replay_source != nullptr && v.cfg.replay_source != r.src);
  CHECK(v.clip.on && v.clip.jump);
  const clip::Window w = clip::window_at(clip::Key{7, 900});
  CHECK_EQ(v.clip.at_n, 900u);
  CHECK_EQ(v.clip.from_n, w.from.n);
  CHECK_EQ(v.clip.to_n, w.to.n);
  CHECK_EQ(v.clip.max_frames, w.max_frames);
  CHECK_EQ(v.scale, clip::kScale);
  const std::string want = test::S(r.dir.dir / "Movies" / clip::file_name("20261025-120000_oda", prog(7, 900).t_ms));
  CHECK_EQ(v.out_path, want);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Replays);
  CHECK(in.replay.list.export_job.state == UiExportState::Running && in.replay.list.export_job.clip);
  CHECK(in.replay.list.export_job.clip_share == 0 && !in.replay.list.export_job.clip_resume);   // while it runs: İptal only
  CHECK_EQ(r.events("replay_clip").size(), size_t(1));
  // a second clip or a video while it runs is refused
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  CHECK(!r.m->take_requests().start_video_export.has_value());
  // done: the folder opens once by itself, a toast says it was saved
  test::write_file(fs::u8path(v.out_path), "x");
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Done;
  rep.frames = 897;
  rep.path = v.out_path;
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::Done && in.replay.list.export_job.clip);
  CHECK(in.replay.list.export_job.clip_share == 1 && in.replay.list.export_job.clip_resume);   // «Klasörü aç», «Tekrara dön»
  CHECK_EQ(r.plat.folders.size(), size_t(1));
  if (!r.plat.folders.empty()) CHECK_EQ(r.plat.folders[0], test::S(r.dir.dir / "Movies"));
  CHECK(r.plat.shared.empty());
  CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Klip kaydedildi.");
  // «Klasörü aç» again by hand
  r.m->apply(make_action(UiActionKind::ReplayClipShare));
  CHECK_EQ(r.plat.folders.size(), size_t(2));
  // «Tekrara dön»: the playback starts again; after its first consumed set it jumps to the moment and pauses
  r.m->take_events();
  r.m->apply(make_action(UiActionKind::ReplayClipResume));
  q = r.m->take_requests();
  CHECK(q.start_session.has_value() && q.start_session->replay_source != nullptr);
  if (!q.start_session || !q.start_session->replay_source) return;
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::None);
  auto s2 = q.start_session->replay_source;
  const session::ReplayControls before = s2->controls();
  r.tick();   // nothing consumed yet: no jump
  CHECK_EQ(s2->controls().jump, before.jump);
  s2->report(prog(7, 1));
  r.tick();
  const session::ReplayControls after = s2->controls();
  CHECK(after.jump != before.jump && after.jump_e == 7u && after.jump_n == 900u && after.paused);
  CHECK_EQ(r.events("replay_clip_resumed").size(), size_t(1));
}

// Phones: the clip goes to the share sheet (the host's hook) when done, the folder is the app's own (data/clips); a refused share
// toasts and keeps the file; the card's «Paylaş» asks again.
TEST(p_klip_phone_share) {
  KlipRig r("klip-phone", true, Os::Android, false);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.play_at(path, 900));
  r.m->apply(make_action(UiActionKind::ReplayClip));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const std::string out = q.start_video_export->out_path;
  CHECK_EQ(fs::u8path(out).parent_path().filename().u8string(), std::string("clips"));
  CHECK(clip::file_name_ok(fs::u8path(out).filename().u8string()));
  CHECK(r.m->snapshot().replay.list.export_job.clip_share == 0);
  test::write_file(fs::u8path(out), "x");
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Done;
  rep.path = out;
  r.plat.share_ok = false;
  r.m->on_video_export(rep);
  CHECK_EQ(r.plat.shared.size(), size_t(1));
  if (!r.plat.shared.empty()) CHECK_EQ(r.plat.shared[0], "video/mp4 " + out);
  CHECK(r.m->snapshot().replay.list.export_job.clip_share == 2);   // the card's «Paylaş»
  CHECK(r.plat.folders.empty());
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Paylaşım açılamadı. Klip kaydedildi.");
  r.plat.share_ok = true;
  r.m->apply(make_action(UiActionKind::ReplayClipShare));
  CHECK_EQ(r.plat.shared.size(), size_t(2));
  // Tamam closes the card; the file stays
  r.m->apply(make_action(UiActionKind::ReplayExportClose));
  CHECK(r.m->snapshot().replay.list.export_job.state == UiExportState::None);
  CHECK(fs::exists(fs::u8path(out)));
}

// Cancel by the player: the card goes, a toast, and the replay plays again at the moment; failed: the card stays with «Tekrara dön».
TEST(p_klip_cancel_and_fail) {
  KlipRig r("klip-cancel", true);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.play_at(path, 900));
  r.m->apply(make_action(UiActionKind::ReplayClip));
  CHECK(r.m->take_requests().start_video_export.has_value());
  r.m->apply(make_action(UiActionKind::ReplayExportCancel));
  CHECK(r.m->take_requests().cancel_video_export);
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Cancelled;
  r.m->on_video_export(rep);
  auto q = r.m->take_requests();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::None);
  CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Klip iptal edildi.");
  CHECK(q.start_session.has_value());   // back to the replay
  if (q.start_session && q.start_session->replay_source) {
    r.m->on_session_event(session::SessionEvent{session::SessionEventKind::PhaseChanged, session::SessionPhase::InGame, -1, ""},
                          session::SessionStats{});
    q.start_session->replay_source->report(prog(7, 900));
    r.tick();
  }
  // failed: the card stays; «Tekrara dön» is there
  r.m->apply(make_action(UiActionKind::ReplayClip));
  q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  rep.state = VideoExportReport::State::Failed;
  rep.error = "the clip window had no frames";
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::Failed && in.replay.list.export_job.clip && in.replay.list.export_job.clip_resume);
  bool logged = false;
  for (const std::string& l : in.advanced.log_lines) logged = logged || l.find("clip failed: the clip window had no frames") != std::string::npos;
  CHECK(logged);
  r.m->apply(make_action(UiActionKind::ReplayClipResume));
  CHECK(r.m->take_requests().start_session.has_value());
}

// A single-player file: no jump (the job plays it from its start and drops the frames before the window).
TEST(p_klip_single_no_jump) {
  KlipRig r("klip-single", true);
  const std::string path = r.make_replay("20261025-120000_tek.blt2rep", "single");
  CHECK(r.play_at(path, 900));
  r.m->apply(make_action(UiActionKind::ReplayClip));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.start_video_export->clip.on && !q.start_video_export->clip.jump);
}

// The debug state names the clip (gates read it)
TEST(p_klip_state_json) {
  KlipRig r("klip-json", true);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(r.play_at(path, 900));
  json::Value v;
  CHECK(json::parse(r.m->state_json(), v));
  const json::Value* rp = v.find("replay");
  const json::Value* c = rp ? rp->find("clip") : nullptr;
  CHECK(c != nullptr && c->find("offered") && c->find("offered")->as_bool());
  r.m->apply(make_action(UiActionKind::ReplayClip));
  r.m->take_requests();
  CHECK(json::parse(r.m->state_json(), v));
  rp = v.find("replay");
  const json::Value* ex = rp ? rp->find("export") : nullptr;
  CHECK(ex != nullptr && ex->find("clip") && ex->find("clip")->as_bool());
}
