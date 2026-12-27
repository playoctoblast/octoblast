// app20/tests/app_tests/test_party.cpp -- [task G] V22 online party: LobbyService::set_local_players against the real
// blt2-server (docs/V22_PARTY_NET.md).
//
// Opt-in like test_conformance.cpp (`app_tests conformance` or BLT2_CONFORMANCE=1): the cases are named
// conformance_party_*, so plain `ctest` stays offline. A dedicated server on 127.0.0.1:26792 (the port of
// test_conformance's dedicated tests; the cases run one after the other), started with --party on|off.
// Flows: SetLocalPlayers 3, a 2nd client sees the owner_slot rows, the 8 cap, ready mirrored from the owner, the
// room list's "party" feature, launch.party for the owner only, the owner's leave, the refusal of a party-off server.
#include <chrono>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "test_main.h"
#include "test_util.h"

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

constexpr int kPartyPort = 26792;

std::string party_server_bin() {
  if (const char* e = std::getenv("BLT2_SERVER_BIN")) return e;
  return (test::repo_root() / "net" / "blt2-net" / "target" / "release" / "blt2-server").u8string();
}

class PartyPlatform final : public PlatformServices {
 public:
  Os os() const override { return Os::Linux; }
  double now_s() const override { return mono_s(); }
  std::string local_ip() const override { return "127.0.0.2"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

template <class Pred>
bool party_wait(Pred pred, int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return pred();
}

struct PartyEvents {
  LobbyService& svc;
  std::vector<LobbyEvent> all;
  const LobbyEvent* wait(LobbyEvent::Kind k, const std::string& job, int timeout_ms, size_t from = 0) {
    const LobbyEvent* out = nullptr;
    party_wait([&] {
      for (auto& e : svc.take_events()) all.push_back(std::move(e));
      for (size_t i = from; i < all.size(); ++i) {
        if (all[i].kind == k && (job.empty() || all[i].job == job)) {
          out = &all[i];
          return true;
        }
      }
      return false;
    }, timeout_ms);
    return out;
  }
};

[[maybe_unused]] bool party_server_answers() {
  auto c = make_tcp_lobby_client();
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  return c->request("127.0.0.1:" + std::to_string(kPartyPort), kPartyPort, req, 0).ok;
}

#if !defined(_WIN32)
struct PartyServer {
  pid_t pid = 0;
  PartyServer(const std::vector<std::string>& args, const std::string& log) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    std::vector<char*> argv;
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    if (posix_spawn(&pid, args[0].c_str(), &fa, nullptr, argv.data(), environ) != 0) pid = 0;
    posix_spawn_file_actions_destroy(&fa);
  }
  ~PartyServer() {
    if (pid > 0) {
      kill(pid, SIGTERM);
      int st = 0;
      waitpid(pid, &st, 0);
    }
  }
};
#endif

[[maybe_unused]] bool have_party_server() {
  std::error_code ec;
  if (fs::exists(fs::u8path(party_server_bin()), ec)) return true;
  std::fprintf(stderr, "  blt2-server not found at %s (cargo build --release --bin blt2-server, or BLT2_SERVER_BIN)\n",
               party_server_bin().c_str());
  return false;
}

[[maybe_unused]] std::vector<LocalPlayerSpec> locals(int n) {
  const char* names[] = {"Ayşe", "Can", "Deniz", "Ece", "Fatoş", "Gül", "Hale"};
  std::vector<LocalPlayerSpec> v;
  for (int i = 0; i < n; ++i) v.push_back(LocalPlayerSpec{names[i], "", std::nullopt});
  return v;
}

// (slot, owner_slot) of every row
[[maybe_unused]] std::vector<std::pair<int, int>> owner_rows(const RoomDetail& d) {
  std::vector<std::pair<int, int>> v;
  for (const auto& p : d.players) v.emplace_back(p.slot, p.owner_slot.value_or(-1));
  return v;
}

}  // namespace

TEST(conformance_party_local_players_rows_cap_ready_launch_leave) {
#if defined(_WIN32)
  std::fprintf(stderr, "  (skipped on Windows: this test starts the dedicated server with posix_spawn)\n");
  return;
#else
  if (!have_party_server()) {
    CHECK(false);
    return;
  }
  test::Scratch s("party-ded");
  CHECK(!party_server_answers());
  PartyServer server({party_server_bin(), "--mode", "dedicated", "--port", std::to_string(kPartyPort), "--party", "on"},
                     (s.dir / "party.log").u8string());
  CHECK(server.pid > 0);
  CHECK(party_wait([] { return party_server_answers(); }, 4000));
  PartyPlatform plat;
  auto client = make_tcp_lobby_client();
  auto host = make_lobby_service(*client, plat);
  auto guest = make_lobby_service(*client, plat);
  PartyEvents he{*host, {}}, ge{*guest, {}};
  const std::string addr = "127.0.0.1:" + std::to_string(kPartyPort);
  host->create_room(addr, "Parti Odası", "Ali");
  CHECK(he.wait(LobbyEvent::Kind::Joined, "host", 5000) != nullptr);
  auto hs = host->snapshot();
  if (!hs) return;
  guest->join_room(addr, hs->room_id, "Veli");
  CHECK(ge.wait(LobbyEvent::Kind::Joined, "join", 5000) != nullptr);
  CHECK(guest->snapshot() && guest->snapshot()->slot == 1);

  // the room list names the feature
  {
    ClientRequest req;
    req.kind = ClientRequest::Kind::ListRooms;
    const LobbyResult r = client->request(addr, kPartyPort, req, 1);
    CHECK(r.ok && r.response.rooms.size() == 1 && r.response.rooms[0].supports_party());
  }

  // SetLocalPlayers 3: the guest's own room state has the owner_slot rows at once
  guest->set_local_players(locals(3));
  CHECK(!guest->busy("party") || party_wait([&] { return !guest->busy("party"); }, 4000));
  CHECK(party_wait([&] { auto g = guest->snapshot(); return g && g->room.players.size() == 5; }, 4000));
  const std::vector<std::pair<int, int>> want = {{0, -1}, {1, -1}, {2, 1}, {3, 1}, {4, 1}};
  CHECK(owner_rows(guest->snapshot()->room) == want);
  // a second client sees them
  host->poke();
  CHECK(party_wait([&] { host->poke(); auto h = host->snapshot(); return h && owner_rows(h->room) == want; }, 4000));
  {
    auto h = host->snapshot();
    CHECK_EQ(h->room.players[2].name, std::string("Ayşe"));
    CHECK(h->room.players[2].ip.empty() && !h->room.players[2].is_host);
  }

  // the 8 cap: 2 real + 7 local is refused with the server's text, the room keeps its rows
  const size_t from = ge.all.size();
  guest->set_local_players(locals(7));
  const LobbyEvent* f = ge.wait(LobbyEvent::Kind::Failed, "party", 4000, from);
  CHECK(f != nullptr);
  if (f) CHECK_EQ(f->detail, std::string("Odada yeterli yer yok."));
  CHECK(owner_rows(guest->snapshot()->room) == want);

  // ready is mirrored from the owner
  guest->set_ready(true);
  CHECK(party_wait([&] {
    host->poke();
    auto h = host->snapshot();
    if (!h || h->room.players.size() != 5) return false;
    for (size_t i = 1; i < 5; ++i) {
      if (!h->room.players[i].ready) return false;
    }
    return true;
  }, 4000));

  // start: launch.party for the owner only, in key order
  const size_t hfrom = he.all.size(), gfrom = ge.all.size();
  host->start_game();
  const LobbyEvent* hl = he.wait(LobbyEvent::Kind::Launch, "", 5000, hfrom);
  guest->poke();
  const LobbyEvent* gl = ge.wait(LobbyEvent::Kind::Launch, "", 5000, gfrom);
  CHECK(hl != nullptr && gl != nullptr);
  if (hl && gl) {
    CHECK(hl->launch && !hl->launch->party);
    CHECK(gl->launch && gl->launch->party && gl->launch->party->size() == 3);
    if (gl->launch && gl->launch->party && gl->launch->party->size() == 3) {
      const auto& p = *gl->launch->party;
      CHECK(p[0].slot == 2 && p[1].slot == 3 && p[2].slot == 4);
      CHECK_EQ(p[1].name, std::string("Can"));
    }
    CHECK(gl->launch && gl->launch->ticket.has_value());
  }
  // nothing changes during the match
  const size_t gfrom2 = ge.all.size();
  guest->set_local_players({});
  const LobbyEvent* f2 = ge.wait(LobbyEvent::Kind::Failed, "party", 4000, gfrom2);
  CHECK(f2 != nullptr);
  if (f2) CHECK_EQ(f2->detail, std::string("Mac suruyor; yerel oyuncular mactan sonra eklenir."));

  // the owner leaves: its local players go with it
  guest->leave(true);
  CHECK(party_wait([&] { host->poke(); auto h = host->snapshot(); return h && h->room.players.size() == 1; }, 4000));
  CHECK(owner_rows(host->snapshot()->room) == (std::vector<std::pair<int, int>>{{0, -1}}));
  host->leave(true);
#endif
}

TEST(conformance_party_refused_by_a_party_off_server) {
#if defined(_WIN32)
  return;
#else
  if (!have_party_server()) {
    CHECK(false);
    return;
  }
  test::Scratch s("party-off");
  CHECK(!party_server_answers());
  PartyServer server({party_server_bin(), "--mode", "dedicated", "--port", std::to_string(kPartyPort), "--party", "off"},
                     (s.dir / "party-off.log").u8string());
  CHECK(party_wait([] { return party_server_answers(); }, 4000));
  PartyPlatform plat;
  auto client = make_tcp_lobby_client();
  auto host = make_lobby_service(*client, plat);
  PartyEvents he{*host, {}};
  const std::string addr = "127.0.0.1:" + std::to_string(kPartyPort);
  {
    ClientRequest req;
    req.kind = ClientRequest::Kind::ListRooms;
    host->create_room(addr, "Oda", "Ali");
    CHECK(he.wait(LobbyEvent::Kind::Joined, "host", 5000) != nullptr);
    const LobbyResult r = client->request(addr, kPartyPort, req, 1);
    CHECK(r.ok && r.response.rooms.size() == 1 && !r.response.rooms[0].features && !r.response.rooms[0].supports_party());
  }
  host->set_local_players(locals(1));
  const LobbyEvent* f = he.wait(LobbyEvent::Kind::Failed, "party", 4000);
  CHECK(f != nullptr);
  if (f) CHECK_EQ(f->detail, std::string("Bu sunucu ayni cihazdan birden fazla oyuncuyu desteklemiyor."));
  CHECK(host->snapshot() && host->snapshot()->room.players.size() == 1);
  host->leave(true);
#endif
}
