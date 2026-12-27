// app20/tests/app_tests/test_p_cila2.cpp -- [3.7 P-CILA2] (docs/v37/P-CILA2.md):
//   PA-R1  a running «Analiz» ends («Analiz iptal edildi.») when the player enters a lobby by any way: a room created or joined (LAN or
//          internet), a lobby that appears without its event (a re-homed room), a watcher's / seat-taking registration; it is refused
//          while such a registration runs; reproduced first (on the base the request never came: docs/v37/P-CILA2.md §3)
//   H-428  the Sunucu tab counts the stored matches of another version that it leaves out, so an all-foreign list is not "nothing on
//          the server"
// Synthetic data only.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/replay/replay_io.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
using namespace blt2::replay;
namespace fs = std::filesystem;

namespace {

const std::string kWatch = "b12ecbfed8451c64" + std::string(48, '0');   // this build's watch identity (its first 16 hex: watch8)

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

class Lobby final : public LobbyService {
 public:
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override { snap.reset(); }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  // this device in a two-player room on `server`, and (with `job`) the lobby's Joined event of that job ("host" / "join")
  void enter(const std::string& server, const char* job) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = server;
    s.room_id = "ODA-001";
    s.slot = 1;
    s.token = "tok";
    s.room.room_id = "ODA-001";
    s.room.room_name = "Oda";
    for (int i = 0; i < 2; ++i) {
      LobbyPlayer p;
      p.slot = i;
      p.name = i ? "Ayşe" : "Mert";
      p.is_host = i == 0;
      s.room.players.push_back(p);
    }
    snap = s;
    if (!job) return;
    LobbyEvent e;
    e.kind = LobbyEvent::Kind::Joined;
    e.job = job;
    e.server_addr = server;
    pending.push_back(e);
  }
};

class Lan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

class Link final : public session::SpectatorLink {
 public:
  session::SpectatorStatus status() const override { return {}; }
  void stop() override {}
};

// the internet server: SpectateRoom answers late (the registration stays "on" meanwhile); ListReplays answers `list` (one page)
class Client final : public LobbyClient {
 public:
  std::mutex mu;
  std::string list;
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    LobbyResult r;
    if (q.kind == ClientRequest::Kind::SpectateRoom) {
      std::this_thread::sleep_for(std::chrono::milliseconds(400));
      r.ok = false;
      r.error.message = "no answer";
      return r;
    }
    if (q.kind == ClientRequest::Kind::ListReplays) {
      std::lock_guard<std::mutex> lock(mu);
      r.ok = true;
      r.response.kind = ServerResponse::Kind::ReplayList;
      r.response.raw = list;
      return r;
    }
    r.ok = false;
    r.error.message = "unexpected";
    return r;
  }
};

struct Rig {
  test::Scratch dir;
  Plat plat;
  Lobby lobby;
  Lan lan;
  Client client;
  std::unique_ptr<AppMachine> m;
  explicit Rig(const std::string& name) : dir(name) {
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    env["BLT2_TAKEOVER"] = "1";
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.static_identity = std::string(64, 'a');
    cfg.long_identity = std::string(64, 'c') + " (static aaaaaaaa, JIT)";
    cfg.short_identity = "73ee1ba6";
    cfg.replay_playback = true;
    cfg.replay_analysis = true;
    cfg.watch_identity = kWatch;
    cfg.spectator_link = [](const session::SpectatorConfig&, std::string*) -> std::shared_ptr<session::SpectatorLink> {
      return std::make_shared<Link>();
    };
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    svc.lobby_client = &client;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
    m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  bool wait_for(const std::function<bool()>& f) {   // a worker thread answers; a real-time bound (as test_sey9_ui.cpp)
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
      tick();
      if (f()) return true;
      if (std::chrono::steady_clock::now() >= end) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
  std::string toast_tr() {
    const UiFrameInput in = m->snapshot();
    return in.toasts.empty() ? std::string() : in.toasts.back().text.tr;
  }
  // the details of every `name` event so far
  std::vector<std::string> events(const std::string& name) {
    std::vector<std::string> out;
    for (const AutoEvent& e : m->take_events())
      if (e.event == name) out.push_back(e.detail_json);
    return out;
  }
  // a room recording in replays/ (as test_analiz.cpp's)
  std::string make_replay(const std::string& file) {
    const fs::path d = dir.dir / "data" / "replays";
    fs::create_directories(d);
    const std::string path = test::S(d / file);
    ReplayHeader h;
    h.room_name = "Oda";
    h.room_kind = "lan";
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
    s.seed(at, {session::ReplayBlob{"melonds_state", std::vector<uint8_t>(4096, uint8_t(0x5A))},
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
  // «Analiz» of a device replay started (the host's request taken) and running
  bool start_analysis(const std::string& path) {
    m->apply(nav_action(AppState::Replays));
    tick();
    m->apply(make_action(UiActionKind::ReplayAnalyse, path));
    const bool asked = m->take_requests().start_analysis.has_value();
    AnalysisReport rep;
    rep.state = AnalysisReport::State::Running;
    rep.fraction = 0.3;
    m->on_analysis(rep);
    return asked && m->snapshot().replay.list.analysis.state == UiAnalysisState::Running;
  }
  // after one frame: was the job cancelled, with the toast and the event naming `why`
  void expect_cancelled(const char* why) {
    tick();
    const AppRequests q = m->take_requests();
    CHECK(q.cancel_analysis);
    CHECK(!q.start_session.has_value());
    CHECK(m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
    bool seen = false;
    for (const UiToast& t : m->snapshot().toasts) seen = seen || t.text.tr == "Analiz iptal edildi.";
    CHECK(seen);
    bool named = false;
    for (const std::string& d : events("replay_analysis_end")) named = named || d.find(std::string("\"why\":\"") + why + "\"") != std::string::npos;
    CHECK(named);
    // a late report of the stopped job changes nothing
    AnalysisReport late;
    late.state = AnalysisReport::State::Cancelled;
    m->on_analysis(late);
    CHECK(m->snapshot().replay.list.analysis.state == UiAnalysisState::None);
  }
};

}  // namespace

// PA-R1: every way into a room's lobby ends a running analysis
TEST(p_cila2_lobby_cancels_analysis) {
  struct Way {
    const char* name;
    const char* server;
    const char* job;   // nullptr: the lobby appears without its Joined event (a re-homed room, a lobby that was already busy)
  };
  for (const Way& w : {Way{"create, internet", "oyun.example.net:26700", "host"}, Way{"join, internet", "oyun.example.net:26700", "join"},
                       Way{"create, LAN (the in-app server)", "10.0.0.83:26700", "host"}, Way{"join, LAN", "10.0.0.9:26700", "join"},
                       Way{"a lobby without its event", "oyun.example.net:26700", nullptr}}) {
    Rig r(std::string("cila2-lobby-") + (w.job ? w.job : "none") + "-" + std::to_string(std::string(w.server).size()));
    const std::string path = r.make_replay("20261216-120000_oda.blt2rep");
    CHECK(r.start_analysis(path));
    r.events("replay_analysis_end");   // forget the earlier ones
    r.lobby.enter(w.server, w.job);
    std::printf("  way: %s\n", w.name);
    r.expect_cancelled("lobby");
    // and no analysis starts in the room
    r.m->apply(make_action(UiActionKind::ReplayAnalyse, path));
    CHECK(!r.m->take_requests().start_analysis.has_value());
  }
}

// PA-R1: watching a room, taking a seat (the registration before the match): the analysis ends; and it cannot start meanwhile
TEST(p_cila2_watch_and_take_cancel_analysis) {
  for (const char* verb : {"spectate ODA-007 next", "take ODA-007"}) {
    Rig r(std::string("cila2-") + (verb[0] == 's' ? "watch" : "take"));
    const std::string path = r.make_replay("20261216-120000_oda.blt2rep");
    CHECK(r.start_analysis(path));
    r.events("replay_analysis_end");
    r.m->post_command(verb);   // the registration is on before the server answers (400 ms late here)
    std::printf("  way: %s\n", verb);
    r.expect_cancelled("watch");
  }
  // refused while a registration runs (the same text as in a room)
  Rig r("cila2-watch-refuse");
  const std::string path = r.make_replay("20261216-120000_oda.blt2rep");
  r.m->apply(nav_action(AppState::Replays));
  r.tick();
  r.m->post_command("spectate ODA-007 next");
  r.tick();
  r.m->apply(make_action(UiActionKind::ReplayAnalyse, path));
  CHECK(!r.m->take_requests().start_analysis.has_value());
  CHECK_EQ(r.toast_tr(), std::string("Önce odadan çık, sonra analiz et."));
}

// PA-R1: a session start still cancels it in the same request (the old path, through the same function)
TEST(p_cila2_session_still_cancels_analysis) {
  Rig r("cila2-session");
  const std::string path = r.make_replay("20261216-120000_oda.blt2rep");
  CHECK(r.start_analysis(path));
  r.events("replay_analysis_end");
  r.m->apply(make_action(UiActionKind::ReplayPlay, path));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session.has_value() && q.cancel_analysis);
  bool named = false;
  for (const std::string& d : r.events("replay_analysis_end")) named = named || d.find("\"why\":\"session\"") != std::string::npos;
  CHECK(named);
}

// H-428: the matches of another version are counted (and not listed); an all-foreign server is not an empty one
TEST(p_cila2_server_list_counts_other_versions) {
  auto item = [](char c, const std::string& watch8) {
    return "{\"id\":\"" + std::string(64, c) + "\",\"created_unix\":1795000000,\"duration_ms\":412345,\"sets\":24669," +
           "\"players\":[{\"aid\":0,\"name\":\"Ali\"}],\"bytes\":54321,\"watch\":\"" + watch8 + "\",\"engine\":\"jit-a64\"}";
  };
  auto page = [](const std::string& items, int total) {
    return "{\"ReplayList\":{\"items\":[" + items + "],\"page\":0,\"more\":false,\"total\":" + std::to_string(total) + "}}";
  };
  const std::string mine = kWatch.substr(0, 16), other = "0000000000000000", other2 = "1111111111111111";
  struct Case {
    std::string list;
    size_t entries;
    int hidden;
  };
  for (const Case& k : {Case{page(item('a', mine) + "," + item('b', other) + "," + item('c', other2), 3), 1, 2},
                        Case{page(item('d', other) + "," + item('e', other2) + "," + item('f', other), 3), 0, 3},
                        Case{page(item('a', mine), 1), 1, 0}, Case{page("", 0), 0, 0}}) {
    Rig r("cila2-srv-" + std::to_string(k.hidden) + "-" + std::to_string(k.entries));
    {
      std::lock_guard<std::mutex> lock(r.client.mu);
      r.client.list = k.list;
    }
    r.m->apply(nav_action(AppState::Replays));
    r.tick();
    r.m->apply(make_action(UiActionKind::ServerReplayTab, std::string(), 1));
    CHECK(r.wait_for([&] { return r.m->snapshot().replay.list.server.state == UiSrvState::Ready; }));
    const UiSrvReplays s = r.m->snapshot().replay.list.server;
    CHECK_EQ(s.entries.size(), k.entries);
    CHECK_EQ(s.hidden, k.hidden);
    bool counted = false;
    for (const std::string& d : r.events("srep_list")) counted = counted || d.find("\"hidden\":" + std::to_string(k.hidden)) != std::string::npos;
    CHECK(counted);
  }
}
