// app20/tests/app_tests/test_h265_export.cpp -- [h265] "Videoya çevir" in app/ (docs/v31/w1_H265.md), offline: the button's
// gating (AppConfig::video_export / replay_playback), the request the app builds (the file name, the folder), the card's life
// (running -> done / failed / cancelled), the refusals (in a room, an incompatible or a running export) and the debug state.
#include <algorithm>

#include "app/app_api.h"
#include "app/json.h"
#include "app/replay/replay_io.h"
#include "app/replay/replay_store.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class HxPlatform final : public PlatformServices {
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

struct HxRig {
  test::Scratch dir;
  HxPlatform plat;
  std::unique_ptr<AppMachine> m;
  HxRig(const std::string& name, bool video_export, const std::string& video_dir = "", bool playback = true) : dir(name) {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.replay_playback = playback;
    cfg.video_export = video_export;
    cfg.video_dir = video_dir;
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path replays() const { return dir.dir / "data" / "replays"; }
  // a finished replay in the folder (a few sets after one seed)
  std::string make_replay(const std::string& file) {
    fs::create_directories(replays());
    const std::string path = test::S(replays() / file);
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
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
    for (uint32_t n = 1; n <= 40; ++n) {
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
  std::string state_export_field(const char* key) {
    json::Value v;
    std::string e;
    if (!json::parse(m->state_json(), v, &e)) return "?";
    const json::Value* rp = v.find("replay");
    const json::Value* ex = rp ? rp->find("export") : nullptr;
    const json::Value* f = ex ? ex->find(key) : nullptr;
    return f && f->is_string() ? f->as_string() : "?";
  }
};

}  // namespace

// The button is drawn only where the host can encode (AppConfig::video_export) and the build plays replays.
TEST(h265_button_gating) {
  {
    HxRig r("h265-gate-off", false);
    r.make_replay("20261025-120000_oda.blt2rep");
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    CHECK(!r.m->snapshot().replay.list.can_export);
    // a forced action (a debug command, a stale click) is refused with a toast and starts nothing
    r.m->apply(make_action(UiActionKind::ReplayExport, test::S(r.replays() / "20261025-120000_oda.blt2rep")));
    CHECK(!r.m->take_requests().start_video_export.has_value());
    const UiFrameInput in = r.m->snapshot();
    CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Bu bilgisayar videoya çeviremiyor.");
    CHECK(in.replay.list.export_job.state == UiExportState::None);
  }
  {
    HxRig r("h265-gate-noplay", true, "", false);   // a build without playback never exports either
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    CHECK(!r.m->snapshot().replay.list.can_export);
  }
  {
    HxRig r("h265-gate-on", true);
    r.make_replay("20261025-120000_oda.blt2rep");
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    CHECK(r.m->snapshot().replay.list.can_export);
  }
}

// The request: a replay session on the file, the .mp4 next to the replay (or in the video folder), a free name each time.
TEST(h265_request_and_card_life) {
  HxRig r("h265-life", true);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!path.empty());
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value());
  if (!q.start_video_export) return;
  const VideoExportRequest& v = *q.start_video_export;
  CHECK(v.cfg.kind == session::SessionKind::Replay && v.cfg.replay_source != nullptr);
  CHECK_EQ(v.out_path, test::S(r.replays() / "20261025-120000_oda.mp4"));
  CHECK(!q.stop_session && !q.start_session);
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.export_job.state == UiExportState::Running);
  CHECK_EQ(in.replay.list.export_job.file_name, std::string("20261025-120000_oda.mp4"));
  CHECK_EQ(r.state_export_field("state"), std::string("running"));
  // a second start while it runs is refused
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  CHECK(!r.m->take_requests().start_video_export.has_value());
  // progress: half of the replay
  VideoExportReport rep;
  rep.state = VideoExportReport::State::Running;
  rep.frames = 300;
  rep.video_s = 5.0;
  rep.elapsed_s = 1.0;
  rep.path = v.out_path;
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::Running);
  CHECK(in.replay.list.export_job.fraction >= 0.0f && in.replay.list.export_job.fraction <= 1.0f);
  CHECK(in.replay.list.export_job.speed_x == 0.0f || in.replay.list.export_job.speed_x > 0.0f);
  // done: the card stays until Tamam; the next export gets the next free name
  rep.state = VideoExportReport::State::Done;
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::Done && in.replay.list.export_job.fraction == 1.0f);
  CHECK_EQ(r.state_export_field("state"), std::string("done"));
  test::write_file(fs::u8path(v.out_path), "x");   // the host wrote the file
  r.m->apply(make_action(UiActionKind::ReplayExportClose));
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::None);
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.start_video_export->out_path == test::S(r.replays() / "20261025-120000_oda-2.mp4"));
  // cancel: asked of the host; its Cancelled report removes the card and toasts
  r.m->apply(make_action(UiActionKind::ReplayExportCancel));
  CHECK(r.m->take_requests().cancel_video_export);
  rep.state = VideoExportReport::State::Cancelled;
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::None);
  CHECK(!in.toasts.empty() && in.toasts.back().text.tr == "Video iptal edildi.");
  // a late report after the card is gone is ignored
  rep.state = VideoExportReport::State::Running;
  r.m->on_video_export(rep);
  CHECK(r.m->snapshot().replay.list.export_job.state == UiExportState::None);
  // failed: the card (a fixed text since ruling 148: ui_host check_cila2_ui.sh) stays until Tamam; the encoder's own message
  // reaches the card's data, the app's log and the event
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  CHECK(r.m->take_requests().start_video_export.has_value());
  rep.state = VideoExportReport::State::Failed;
  rep.error = "the encoder failed";
  r.m->on_video_export(rep);
  in = r.m->snapshot();
  CHECK(in.replay.list.export_job.state == UiExportState::Failed && in.replay.list.export_job.error == "the encoder failed");
  bool logged = false, in_event = false;
  for (const std::string& l : in.advanced.log_lines) logged = logged || l.find("video export failed: the encoder failed") != std::string::npos;
  for (const auto& e : r.m->take_events()) in_event = in_event || (e.event == "replay_export_end" && e.detail_json.find("the encoder failed") != std::string::npos);
  CHECK(logged);
  CHECK(in_event);
  r.m->apply(make_action(UiActionKind::Back));   // Geri on the card = Tamam, not "leave the board"
  in = r.m->snapshot();
  CHECK(in.state == AppState::Replays && in.replay.list.export_job.state == UiExportState::None);
}

// The videos go to the host's video folder when it names one.
TEST(h265_video_folder) {
  test::Scratch out("h265-out");
  HxRig r("h265-dir", true, out.dir.u8string());
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  auto q = r.m->take_requests();
  CHECK(q.start_video_export.has_value() && q.start_video_export->out_path == test::S(out.dir / "20261025-120000_oda.mp4"));
}

// Starting a match or a replay while the export runs cancels the export first (the emulator is single).
TEST(h265_replay_play_cancels_export) {
  HxRig r("h265-play", true);
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayExport, path));
  CHECK(r.m->take_requests().start_video_export.has_value());
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  auto q = r.m->take_requests();
  CHECK(q.cancel_video_export && q.start_session.has_value());
}
