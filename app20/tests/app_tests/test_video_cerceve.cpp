// app20/tests/app_tests/test_video_cerceve.cpp -- [3.5 VIDEO-CERCEVE] the "Videoya çevir" dialog's choice in app/ (rulings 204,
// 207; docs/v35/VIDEO-CERCEVE.md): the action's value -> the request (filter, frame, the frame's texts and seat names, the fonts),
// the remembered choice (settings keys video_filter / video_framed, written only when not the default), the dialog's start values
// on the board, and the 3.1 action (value 0) unchanged: Filtresiz, no frame.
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

class VcPlatform final : public PlatformServices {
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

struct VcRig {
  test::Scratch dir;
  VcPlatform plat;
  std::unique_ptr<AppMachine> m;
  explicit VcRig(const std::string& name, const std::string& lang = "tr") : dir(name) { start(lang); }
  void start(const std::string& lang = "tr") {
    m.reset();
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
    m->apply(make_action(UiActionKind::SetLanguage, "", lang == "en" ? int(Lang::En) : int(Lang::Tr)));
  }
  void tick() { m->tick(plat.t += 0.1); }
  fs::path replays() const { return dir.dir / "data" / "replays"; }
  std::string settings_text() const {
    std::ifstream in(dir.dir / "data" / "launcher_settings.json");
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
  }
  // a finished room replay: two players in the header, a seat map (Mert at aid 0, Ayşe at aid 3), two round starts
  std::string make_replay(const std::string& file, bool seat_map = true) {
    fs::create_directories(replays());
    const std::string path = test::S(replays() / file);
    replay::ReplayHeader h;
    h.room_name = "Cuma akşamı";
    h.room_kind = "lan";
    h.created_unix = 1792000000;
    h.local_slots = {1};
    h.players = {replay::ReplayPlayer{0, "Mert"}, replay::ReplayPlayer{1, "Ayşe"}};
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
    if (seat_map) s.seats({replay::SeatEntry{0, 0, "Mert"}, replay::SeatEntry{3, 1, ""}});
    for (uint32_t n = 1; n <= 40; ++n) {
      session::ReplaySet st;
      st.ds_epoch = 7;
      st.n = n;
      st.frame = 100 + n;
      st.recv_bitmap = 3;
      st.data_len = 4;
      st.data = {uint8_t(n), 1, 2, 3, 0, 5, 6, 7};
      s.set(st);
      if (n == 1 || n == 20) {
        session::ReplayMark mk;
        mk.ds_epoch = 7;
        mk.n = n;
        mk.kind = session::ReplayMarkKind::RoundStart;
        s.mark(mk);
      }
    }
    if (!s.finish(true)) return "";
    return path;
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

// The value packs the dialog's choice; 0 (no dialog flag) is the 3.1 action.
TEST(video_cerceve_value_encoding) {
  CHECK_EQ(video_export_value(DisplayFilter::Standard, false), kVideoExportDialog);
  CHECK_EQ(video_export_value(DisplayFilter::Xbrz, true), kVideoExportDialog | 1 | kVideoExportFramed);
  CHECK_EQ(video_export_value(DisplayFilter::Crt, true), 0x112);
  CHECK_EQ(video_export_value(DisplayFilter::Hqx, false), 0x103);
}

// The dialog's choice reaches the request: the filter, the frame, the texts in the player's language and the seat names of the
// recording's seat map (an entry without a name takes its slot's header name), the round count, the fonts folder.
TEST(video_cerceve_request_framed) {
  VcRig r("vc-framed");
  const std::string path = r.make_replay("20261025-120000_oda.blt2rep");
  CHECK(!path.empty());
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  const auto q = r.export_now(path, video_export_value(DisplayFilter::Hqx, true));
  CHECK(q.has_value());
  if (!q) return;
  CHECK(q->filter == DisplayFilter::Hqx);
  CHECK(q->framed);
  CHECK_EQ(q->fonts_dir, std::string("/app/assets/fonts"));
  CHECK_EQ(q->text.players, std::string("Oyuncular"));
  CHECK_EQ(q->text.clock_label, std::string("Süre"));
  CHECK_EQ(q->text.mode_teams, std::string("Takım savaşı"));
  CHECK_EQ(q->text.room, std::string("Cuma akşamı"));
  CHECK(q->text.replay_line.rfind("Tekrar \xC2\xB7 ", 0) == 0);
  CHECK(q->text.seat_map);
  CHECK_EQ(q->text.names[0], std::string("Mert"));
  CHECK_EQ(q->text.names[3], std::string("Ayşe"));   // the seat map's entry had no name: its slot's (1) header name
  CHECK(q->text.names[1].empty() && q->text.names[2].empty());
  CHECK_EQ(q->text.rounds, 2);
  CHECK_EQ(q->out_path, test::S(r.replays() / "20261025-120000_oda.mp4"));   // the file's place and name: as before
  // the board reopens the dialog with this choice
  r.end_job();
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.replay.list.video_filter == DisplayFilter::Hqx);
  CHECK(in.replay.list.video_framed);
}

// An older file (no seat map): the header's players by slot. English texts with the English language.
TEST(video_cerceve_request_no_seat_map_en) {
  VcRig r("vc-noseat", "en");
  const std::string path = r.make_replay("20261025-130000_oda.blt2rep", false);
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  const auto q = r.export_now(path, video_export_value(DisplayFilter::Xbrz, true));
  CHECK(q.has_value());
  if (!q) return;
  CHECK(!q->text.seat_map);
  CHECK_EQ(q->text.names[0], std::string("Mert"));
  CHECK_EQ(q->text.names[1], std::string("Ayşe"));
  CHECK_EQ(q->text.players, std::string("Players"));
  CHECK_EQ(q->text.players_fmt, std::string("{n} players"));
  CHECK(q->text.replay_line.rfind("Replay \xC2\xB7 ", 0) == 0);
}

// The choice is remembered (settings file), only when not the default; a default settings file has neither key.
TEST(video_cerceve_remembered) {
  VcRig r("vc-remember");
  const std::string path = r.make_replay("20261025-140000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK(r.m->snapshot().replay.list.video_filter == DisplayFilter::Xbrz);   // the defaults: xBRZ, framed
  CHECK(r.m->snapshot().replay.list.video_framed);
  // the default choice changes nothing in the file
  CHECK(r.export_now(path, video_export_value(DisplayFilter::Xbrz, true)).has_value());
  r.end_job();
  CHECK(r.settings_text().find("video_filter") == std::string::npos);
  CHECK(r.settings_text().find("video_framed") == std::string::npos);
  // CRT, no frame: both written, and read back by a new start
  const auto q = r.export_now(path, video_export_value(DisplayFilter::Crt, false));
  CHECK(q.has_value() && q->filter == DisplayFilter::Crt && !q->framed);
  if (q) CHECK(q->text.players.empty());   // no frame: no texts
  r.end_job();
  CHECK(r.settings_text().find("\"video_filter\"") != std::string::npos);
  CHECK(r.settings_text().find("\"video_framed\"") != std::string::npos);
  CHECK_EQ(r.m->settings().video_filter, std::string("crt"));
  r.start();
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  CHECK(r.m->snapshot().replay.list.video_filter == DisplayFilter::Crt);
  CHECK(!r.m->snapshot().replay.list.video_framed);
}

// value 0 (no dialog: the 3.1 action, automation, an old caller) = Filtresiz, no frame; a bad filter number reads as Filtresiz.
TEST(video_cerceve_plain_action) {
  VcRig r("vc-plain");
  const std::string path = r.make_replay("20261025-150000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  auto q = r.export_now(path, 0);
  CHECK(q.has_value() && q->filter == DisplayFilter::Standard && !q->framed && q->fonts_dir.empty());
  r.end_job();
  CHECK_EQ(r.m->settings().video_filter, std::string("xbrz"));   // the plain action does not touch the remembered choice
  q = r.export_now(path, kVideoExportDialog | 0x0F);
  CHECK(q.has_value() && q->filter == DisplayFilter::Standard && !q->framed);
  r.end_job();
}
