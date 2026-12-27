// [3.7 X-LIDERLIK] the Liderlik Tablosu's column titles from the app's side (docs/v37/X-LIDERLIK.md): a title pressed while a list is still on
// its way is not lost: when that list has come the app asks again, once, in the order that is wanted now. Offline: a fake lobby client.
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class TableClient final : public LobbyClient {
 public:
  std::mutex mu;
  std::vector<std::string> lists;     // every StatsList line, in order
  std::atomic<bool> hold{false};      // the answer waits while this is on
  std::atomic<int> fail{0};           // [T-CILASON 7] 1: no connection, 2: the server is busy, 3: an answer nobody can read
  LobbyResult request(const std::string&, int, const ClientRequest& req, int) override {
    LobbyResult r;
    r.ok = true;
    if (req.kind != ClientRequest::Kind::Stats || req.log_line.rfind("{\"StatsList\"", 0) != 0) return r;
    std::string sort;
    const size_t a = req.log_line.find("\"sort\":\"");
    if (a != std::string::npos) sort = req.log_line.substr(a + 8, req.log_line.find('"', a + 8) - a - 8);
    {
      std::lock_guard<std::mutex> lock(mu);
      lists.push_back(sort);
    }
    for (int i = 0; hold.load() && i < 2000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    std::string err;
    if (fail.load() == 1) {
      r.ok = false;
      return r;
    }
    if (fail.load() == 2) {
      r.ok = parse_response("{\"Error\":{\"message\":\"Sunucu mesgul.\",\"code\":\"STATS_BUSY\"}}", r.response, &err);
      return r;
    }
    if (fail.load() == 3) {
      r.ok = parse_response("{\"StatsTable\":{\"cols\":[],\"sort\":\"\",\"total\":1,\"rows\":7,\"mine\":[]}}", r.response, &err);
      return r;
    }
    // the player's name says which order the table came in
    const std::string line = "{\"StatsTable\":{\"cols\":[\"games\",\"wins\",\"rounds\",\"kills\",\"deaths\",\"self\",\"kick\",\"throw\",\"combo\",\"streak\",\"grave\",\"items\","
                             "\"bombs\",\"goals\",\"steals\",\"kahin\"],\"sort\":\"" + sort + "\",\"total\":1,\"rows\":[{\"r\":1,\"n\":\"by" + sort +
                             "\",\"d\":\"macOS\",\"s\":[1,1,3,4,5,6,7,8,9,10,11,12,13,14,15,16]}],\"mine\":[]}}";
    r.ok = parse_response(line, r.response, &err);
    return r;
  }
  std::vector<std::string> asked() {
    std::lock_guard<std::mutex> lock(mu);
    return lists;
  }
};

class QuietPlatform final : public PlatformServices {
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
class NoLobby final : public LobbyService {
 public:
  void create_room(const std::string&, const std::string&, const std::string&) override {}
  void join_room(const std::string&, const std::string&, const std::string&) override {}
  void leave(bool) override {}
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return std::nullopt; }
  std::vector<LobbyEvent> take_events() override { return {}; }
};
class NoLan final : public LanDiscovery {
 public:
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return {}; }
  void stop() override {}
};

}  // namespace

TEST(x_liderlik_a_title_pressed_while_a_list_is_on_its_way_is_asked_after_it) {
  blt2::test::Scratch dir("xliderlik");
  QuietPlatform plat;
  NoLobby lobby;
  NoLan lan;
  TableClient client;
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::MacOs;
  cfg.rom_path = "/rom/game.nds";
  cfg.short_identity = "73ee1ba6";
  cfg.env = blt2::test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
  AppServices svc;
  svc.platform = &plat;
  svc.lobby = &lobby;
  svc.lan = &lan;
  svc.lobby_client = &client;
  AppMachine m(cfg, svc);
  m.apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  const auto wait_for = [&](const std::function<bool()>& f) {
    for (int i = 0; i < 400; ++i) {
      m.tick(plat.t += 0.1);
      if (f()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  };
  client.hold = true;
  m.apply(make_action(UiActionKind::StatsRefresh));
  CHECK(wait_for([&] { return client.asked().size() == 1; }));
  m.apply(make_action(UiActionKind::StatsSort, "kills"));   // two titles while the first list is still away
  m.apply(make_action(UiActionKind::StatsSort, "deaths"));
  m.tick(plat.t += 0.1);
  CHECK_EQ(client.asked().size(), size_t(1));
  client.hold = false;
  CHECK(wait_for([&] {
    const UiStats s = m.snapshot().stats;
    return s.rows.size() == 1 && s.rows[0].name == "bydeaths";
  }));
  CHECK_EQ(m.snapshot().stats.sort, std::string("deaths"));
  for (int i = 0; i < 20; ++i) {   // and nothing is asked a third time
    m.tick(plat.t += 0.1);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  const std::vector<std::string> a = client.asked();
  CHECK_EQ(a.size(), size_t(2));
  if (a.size() == 2) CHECK_EQ(a[1], std::string("deaths"));
}

// [3.7 T-CILASON 7] REV-3: the list in the new order does not come: the yellow title is the order of the rows on the screen again, and pressing
// the same title asks once more
TEST(t_cilason_a_sort_that_fails_leaves_the_title_with_the_rows) {
  blt2::test::Scratch dir("tcson-lider");
  QuietPlatform plat;
  NoLobby lobby;
  NoLan lan;
  TableClient client;
  AppConfig cfg;
  cfg.v3_setup = false;
  cfg.os = Os::MacOs;
  cfg.rom_path = "/rom/game.nds";
  cfg.short_identity = "73ee1ba6";
  cfg.env = blt2::test::env_of({{"BLT2_CONFIG_DIR", (dir.dir / "data").u8string()}});
  AppServices svc;
  svc.platform = &plat;
  svc.lobby = &lobby;
  svc.lan = &lan;
  svc.lobby_client = &client;
  AppMachine m(cfg, svc);
  m.apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
  const auto wait_for = [&](const std::function<bool()>& f) {
    for (int i = 0; i < 400; ++i) {
      m.tick(plat.t += 0.1);
      if (f()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  };
  m.apply(make_action(UiActionKind::StatsSort, "kills"));
  CHECK(wait_for([&] { return m.snapshot().stats.rows.size() == 1; }));
  for (const int how : {1, 2, 3}) {
    client.fail = how;
    const size_t n = client.asked().size();
    m.apply(make_action(UiActionKind::StatsSort, "deaths"));
    CHECK_EQ(m.snapshot().stats.sort, std::string("deaths"));   // while it is asked: the press is seen
    CHECK(wait_for([&] { return !m.snapshot().stats.note.empty(); }));
    CHECK_EQ(client.asked().size(), n + 1);
    CHECK_EQ(m.snapshot().stats.rows[0].name, std::string("bykills"));
    CHECK_EQ(m.snapshot().stats.sort, std::string("kills"));
  }
  client.fail = 0;
  m.apply(make_action(UiActionKind::StatsSort, "deaths"));
  CHECK(wait_for([&] { return m.snapshot().stats.rows[0].name == "bydeaths"; }));
  CHECK_EQ(m.snapshot().stats.sort, std::string("deaths"));
}
