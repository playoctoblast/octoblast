// app20/tests/app_tests/test_video_ses.cpp -- [3.5 VIDEO-SES] the "Videoya çevir" dialog's own Müzik / Efektler sliders in app/
// (ruling 246; docs/v35/VIDEO-SES.md): the action's value carries them (100 / 100 = the VIDEO-CERCEVE value, bit for bit), they
// reach the request, they are never remembered (no settings key, no change to the device's Müzik / Efektler) and the replay file
// is not touched.
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "app/replay/replay_io.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class VsPlatform final : public PlatformServices {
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

struct VsRig {
  test::Scratch dir;
  VsPlatform plat;
  std::unique_ptr<AppMachine> m;
  explicit VsRig(const std::string& name) : dir(name) {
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
    cfg.assets_dir = "/app/assets";
    AppServices svc;
    svc.platform = &plat;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path replays() const { return dir.dir / "data" / "replays"; }
  std::string settings_text() const {
    std::ifstream in(dir.dir / "data" / "launcher_settings.json");
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  }
  std::string make_replay(const std::string& file) {
    fs::create_directories(replays());
    const std::string path = test::S(replays() / file);
    replay::ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    h.local_slots = {1};
    h.players = {replay::ReplayPlayer{0, "A"}, replay::ReplayPlayer{1, "B"}};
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
    for (uint32_t n = 1; n <= 20; ++n) {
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
  std::string file_bytes(const std::string& path) const {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  }
  std::optional<VideoExportRequest> export_now(const std::string& path, int value) {
    m->apply(make_action(UiActionKind::ReplayExport, path, value));
    return m->take_requests().start_video_export;
  }
  void end_job() {
    VideoExportReport rep;
    rep.state = VideoExportReport::State::Cancelled;
    m->on_video_export(rep);
  }
};

}  // namespace

// 100 / 100 leaves the value exactly as VIDEO-CERCEVE built it; the sliders ride in bits 12..25 as "100 - value".
TEST(video_ses_value_encoding) {
  CHECK_EQ(video_export_value(DisplayFilter::Standard, false, 100, 100), kVideoExportDialog);
  CHECK_EQ(video_export_value(DisplayFilter::Crt, false, 100, 100), 258);   // the ui_host walks' expected value
  CHECK_EQ(video_export_value(DisplayFilter::Crt, true), 0x112);
  for (int m : {0, 5, 35, 50, 95, 100}) {
    for (int e : {0, 5, 40, 65, 100}) {
      const int v = video_export_value(DisplayFilter::Hqx, true, m, e);
      CHECK_EQ(video_export_music(v), m);
      CHECK_EQ(video_export_effects(v), e);
      CHECK_EQ(v & 0xFFF, 0x113);   // the filter and the frame bits are untouched
    }
  }
  CHECK_EQ(video_export_music(0), 100);   // the 3.1 action (value 0): full sound
  CHECK_EQ(video_export_effects(0), 100);
  CHECK_EQ(video_export_music(video_export_value(DisplayFilter::Xbrz, true, 400, -3)), 100);   // clamped
  CHECK_EQ(video_export_effects(video_export_value(DisplayFilter::Xbrz, true, 400, -3)), 0);
}

// The request carries the dialog's sliders; the default value and value 0 give 100 / 100.
TEST(video_ses_request) {
  VsRig r("vs-request");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!path.empty());
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  auto q = r.export_now(path, video_export_value(DisplayFilter::Xbrz, true));
  CHECK(q.has_value() && q->music == 100 && q->effects == 100);
  r.end_job();
  q = r.export_now(path, 0);
  CHECK(q.has_value() && q->music == 100 && q->effects == 100);
  r.end_job();
  q = r.export_now(path, video_export_value(DisplayFilter::Standard, false, 0, 100));
  CHECK(q.has_value() && q->music == 0 && q->effects == 100);
  r.end_job();
  q = r.export_now(path, video_export_value(DisplayFilter::Standard, false, 100, 0));
  CHECK(q.has_value() && q->music == 100 && q->effects == 0);
  r.end_job();
  q = r.export_now(path, video_export_value(DisplayFilter::Xbrz, true, 35, 70));
  CHECK(q.has_value() && q->music == 35 && q->effects == 70);
  r.end_job();
}

// Independent of the device: the request holds the dialog's values whatever Ayarlar says; the export never changes the device's
// sliders, writes no settings key for its own, and leaves the replay file byte for byte as it was.
TEST(video_ses_independent_of_device) {
  VsRig r("vs-indep");
  const std::string path = r.make_replay("20261025-130000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->apply(make_action(UiActionKind::SetMusicVolume, "", 20));
  r.m->apply(make_action(UiActionKind::SetEffectsVolume, "", 0));
  r.m->apply(make_action(UiActionKind::SetVolume, "", 30));
  (void)r.m->take_requests();
  const std::string before = r.file_bytes(path);
  const std::string settings_before = r.settings_text();
  CHECK(!before.empty());
  auto q = r.export_now(path, video_export_value(DisplayFilter::Xbrz, true));   // the dialog untouched: 100 / 100
  CHECK(q.has_value() && q->music == 100 && q->effects == 100);
  r.end_job();
  q = r.export_now(path, video_export_value(DisplayFilter::Xbrz, true, 10, 90));
  CHECK(q.has_value() && q->music == 10 && q->effects == 90);
  r.end_job();
  CHECK_EQ(r.m->settings().music_volume, 20);
  CHECK_EQ(r.m->settings().effects_volume, 0);
  CHECK_EQ(r.m->settings().volume, 30);
  CHECK_EQ(r.settings_text(), settings_before);   // not even the default dialog's choice touches the file (xBRZ + framed)
  CHECK(r.file_bytes(path) == before);
}

// The test verb of the debug port: `replay_export_mix MUSIC EFFECTS PATH` (the bare video with the dialog's sliders).
TEST(video_ses_verb) {
  VsRig r("vs-verb");
  const std::string path = r.make_replay("20261025-140000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->post_command("replay_export_mix 0 100 " + path);
  r.tick();
  const auto q = r.m->take_requests().start_video_export;
  CHECK(q.has_value());
  if (q) CHECK(q->music == 0 && q->effects == 100 && !q->framed && q->filter == DisplayFilter::Standard);
}
