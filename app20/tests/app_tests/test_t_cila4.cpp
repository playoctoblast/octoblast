// [3.7 T-CILA4] ruling 312 (docs/v37/T-CILA4.md): the room-list row of a 3.1 server names no version number. The Turkish UI reads
// "Eski sürüm sunucu"; the English UI reads "Old version server" (host "Server"); a real room that happens to carry that name on a
// current server keeps its own name. Offline: a fake lobby client answers the internet list; no socket is opened.
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/lobby_chan_client.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

class OldPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os() const override { return Os::MacOs; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "192.0.2.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class OldLobby final : public LobbyService {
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

// the list a 3.5+ client builds for a 3.1 server (lobby_client.cpp, ChanFail::OldServer), or a real room of a current server that
// carries the same name (`real`)
class OldClient final : public LobbyClient {
 public:
  bool real = false;
  LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
    LobbyResult r;
    r.ok = q.kind == ClientRequest::Kind::ListRooms;
    if (!r.ok) {
      r.error.message = "unexpected";
      return r;
    }
    r.response.kind = ServerResponse::Kind::RoomList;
    RoomSummary s;
    s.room_id = real ? "ODA-012" : kChanOldServerRoomId;
    s.room_name = kChanOldServerRoom;
    s.host_name = "Sunucu";
    s.net_proto = real ? 2 : 1;
    r.response.rooms.push_back(s);
    return r;
  }
};

struct OldRig {
  test::Scratch dir;
  OldPlatform plat;
  OldLobby lobby;
  OldClient client;
  std::unique_ptr<AppMachine> m;
  explicit OldRig(const std::string& name, bool real = false) : dir(name) {
    client.real = real;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = Os::MacOs;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lobby_client = &client;
    m = std::make_unique<AppMachine>(cfg, svc);
  }
  std::optional<UiRoomRow> row(Lang lang) {
    m->apply(make_action(UiActionKind::SetLanguage, "", static_cast<int>(lang)));
    m->apply(make_action(UiActionKind::SaveServerAddress, "oyun.example.net"));
    m->apply(nav_action(AppState::Internet));
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    for (;;) {
      m->tick(plat.t += 0.1);
      const UiFrameInput in = m->snapshot();
      if (!in.internet.rooms.empty()) return in.internet.rooms[0];
      if (std::chrono::steady_clock::now() >= end) return std::nullopt;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }
};

}  // namespace

TEST(t_cila4_the_old_server_row_has_no_number_in_turkish) {
  OldRig r("tc4-old-tr");
  const auto row = r.row(Lang::Tr);
  CHECK(row.has_value());
  if (!row) return;
  CHECK_EQ(row->name, std::string("Eski sürüm sunucu"));
  CHECK_EQ(row->host_name, std::string("Sunucu"));
  CHECK(!row->compatible);
}

TEST(t_cila4_the_old_server_row_reads_english_in_english) {
  OldRig r("tc4-old-en");
  const auto row = r.row(Lang::En);
  CHECK(row.has_value());
  if (!row) return;
  CHECK_EQ(row->name, std::string("Old version server"));
  CHECK_EQ(row->host_name, std::string("Server"));
}

// a current server's room that a player named so keeps its name (only the client-made 3.1 row is translated)
TEST(t_cila4_a_real_room_of_that_name_is_left_alone) {
  OldRig r("tc4-old-real", true);
  const auto row = r.row(Lang::En);
  CHECK(row.has_value());
  if (!row) return;
  CHECK_EQ(row->name, std::string("Eski sürüm sunucu"));
  CHECK_EQ(row->host_name, std::string("Sunucu"));
}
