// app20/tests/app_tests/test_sec8.cpp -- [3.5 SEC-8] private rooms and the host kick, the app side (docs/v35/SEC-8.md): the wire
// (request and response lines as the Rust lobby writes them: net/blt2-net lobby_private.rs, tests/golden/lobby_private.txt), the
// join-code card (a private room asks for its code; a wrong code keeps the card and says so; a right one closes it), the host's toggle
// and kick, the kicked player's card, the room that does not re-home, the PS4's picker rule and the old-server line. Offline against
// mock services (as test_yerel_ad.cpp).
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/json.h"
#include "app/strings.h"
#include "test_main.h"
#include "test_util.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define DEFPORT "26700"
#else
#define DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;

namespace {

class SPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os_ = Os::MacOs;
  std::string copied;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string& s) override { copied = s; }
  std::string display_path(const std::string& p) const override { return p; }
};

class SLobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  bool private_flag = false;
  std::optional<std::string> code;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  void create_room(const std::string& addr, const std::string&, const std::string&) override {
    calls.push_back(std::string("create ") + (private_flag ? "private " : "public ") + addr);
  }
  void join_room(const std::string& addr, const std::string& room, const std::string&) override {
    calls.push_back("join " + addr + " " + room + (code ? " code=" + *code : std::string(" nocode")));
    code.reset();   // the real client consumes it
  }
  void leave(bool sync) override {
    calls.push_back(sync ? "leave sync" : "leave");
    snap.reset();
  }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override {}
  void poke() override {}
  void set_room_private(bool on) override { private_flag = on; }
  void set_join_code(const std::optional<std::string>& c) override { code = c; }
  void kick_seat(int slot) override { calls.push_back("kick " + std::to_string(slot)); }
  bool busy(const std::string& tag) const override { return tag == "join" && join_busy; }
  bool join_busy = false;
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void seat(int my_slot, std::vector<std::pair<int, bool>> players, std::optional<std::string> join_code = std::nullopt) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" DEFPORT;
    s.room_id = "ODA-7";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    s.room.join_code = join_code;
    for (auto& [slot, host] : players) {
      LobbyPlayer p;
      p.slot = slot;
      p.name = "P" + std::to_string(slot);
      p.is_host = host;
      s.room.players.push_back(p);
    }
    snap = s;
  }
  void push(LobbyEvent::Kind k, const std::string& job = "", ProblemCode pc = ProblemCode::Other, const std::string& detail = "") {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.problem = pc;
    e.server_addr = "127.0.0.1:" DEFPORT;
    e.detail = detail;
    pending.push_back(e);
  }
};

class SLan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct SRig {
  test::Scratch dir;
  SPlatform plat;
  SLobby lobby;
  SLan lan;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  explicit SRig(const std::string& name, Os os = Os::MacOs, bool kept_key = false) : dir(name) {
    plat.os_ = os;
    if (kept_key) {   // [SEC-8B] a return key of a match this app left (blt2-rejoin.txt, as rejoin_store writes it)
      std::error_code ec;
      std::filesystem::create_directories(dir.dir / "data", ec);
      std::ofstream f(dir.dir / "data" / "blt2-rejoin.txt", std::ios::trunc | std::ios::binary);
      f << "blt2-rejoin/1\nserver=127.0.0.1:" DEFPORT "\nroom=ODA-7\nslot=1\nkey=00112233445566778899aabbccddeeff\nwritten="
        << static_cast<long long>(std::time(nullptr)) << "\n";
    }
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    cfg.v3_setup = false;
    cfg.device_language = "tr";   // [3.7 S-DIL] the texts read here are the Turkish ones
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    // [3.5 REJOIN-SW] a build that can return (the desktop's): a watch identity and a spectator link; without them the app keeps
    // no return key and offers no card (test_rejoin_sw.cpp)
    cfg.watch_identity = std::string(64, '7');
    cfg.spectator_link = [](const session::SpectatorConfig&, std::string*) -> std::shared_ptr<session::SpectatorLink> { return nullptr; };
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  // a LAN server at 127.0.0.1 with a private room and a public one
  void list_rooms() {
    FoundServer f;
    f.addr = "127.0.0.1:" DEFPORT;
    f.last_seen_s = plat.t;
    RoomSummary priv;
    priv.room_id = "ODA-1";
    priv.room_name = "Ozel oda";
    priv.host_name = "";
    priv.player_count = 1;
    priv.net_proto = kNetProto;
    priv.private_room = true;
    RoomSummary pub;
    pub.room_id = "ODA-2";
    pub.room_name = "Acik";
    pub.host_name = "Ali";
    pub.player_count = 1;
    pub.net_proto = kNetProto;
    f.rooms = {priv, pub};
    lan.snap.servers = {f};
    m->apply(nav_action(AppState::Lan));
    tick();
  }
  bool has_call(const std::string& c) const { return std::find(lobby.calls.begin(), lobby.calls.end(), c) != lobby.calls.end(); }
};

const std::string kAddr = "127.0.0.1:" DEFPORT;

}  // namespace

TEST(sec8_wire_lines_are_the_rust_lobbys) {
  ClientRequest c;
  c.kind = ClientRequest::Kind::CreateRoom;
  c.room_name = "R";
  c.player_name = "A";
  CHECK_EQ(to_json_line(c), std::string("{\"CreateRoom\":{\"room_name\":\"R\",\"player_name\":\"A\",\"client_ip_override\":null}}"));
  c.private_room = true;
  CHECK_EQ(to_json_line(c), std::string("{\"CreateRoom\":{\"room_name\":\"R\",\"player_name\":\"A\",\"client_ip_override\":null,\"private\":true}}"));
  ClientRequest j;
  j.kind = ClientRequest::Kind::JoinRoom;
  j.room_id = "ODA-001";
  j.player_name = "B";
  j.join_code = "ABC234";
  CHECK_EQ(to_json_line(j), std::string("{\"JoinRoom\":{\"room_id\":\"ODA-001\",\"player_name\":\"B\",\"client_ip_override\":null,\"code\":\"ABC234\"}}"));
  ClientRequest k;
  k.kind = ClientRequest::Kind::KickPlayer;
  k.room_id = "ODA-001";
  k.slot = 0;
  k.player_token = "tok";
  k.kick_target = 3;
  CHECK_EQ(to_json_line(k), std::string("{\"KickPlayer\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"tok\",\"target\":3}}"));
  ClientRequest back;
  std::string err;
  CHECK(parse_request(to_json_line(k), back, &err));
  CHECK(back.kind == ClientRequest::Kind::KickPlayer && back.kick_target == 3 && back.slot == 0);
  CHECK(parse_request(to_json_line(j), back, &err));
  CHECK(back.join_code == std::optional<std::string>("ABC234"));
  CHECK(parse_request(to_json_line(c), back, &err) && back.private_room);
  // a malformed private / code reads as absent, never an error; a code longer than 32 characters too
  CHECK(parse_request("{\"CreateRoom\":{\"room_name\":\"a\",\"player_name\":\"b\",\"client_ip_override\":null,\"private\":\"yes\"}}", back, &err));
  CHECK(!back.private_room);
  CHECK(parse_request("{\"JoinRoom\":{\"room_id\":\"a\",\"player_name\":\"b\",\"client_ip_override\":null,\"code\":7}}", back, &err));
  CHECK(!back.join_code);
}

TEST(sec8_responses_the_list_the_host_code_and_the_codes) {
  ServerResponse r;
  CHECK(parse_response(
      "{\"RoomList\":{\"rooms\":[{\"room_id\":\"ODA-001\",\"room_name\":\"Ozel oda\",\"host_name\":\"\",\"player_count\":1,\"max_players\":8,"
      "\"in_game\":false,\"net_proto\":2,\"mode\":\"lan\",\"private\":true},{\"room_id\":\"ODA-002\",\"room_name\":\"Acik\",\"host_name\":\"A\","
      "\"player_count\":1,\"max_players\":8,\"in_game\":false}]}}",
      r, nullptr));
  CHECK(r.rooms.size() == 2 && r.rooms[0].is_private() && !r.rooms[1].is_private());
  CHECK_EQ(to_json_line(r).find("\"private\":true") != std::string::npos, true);
  CHECK(parse_response(
      "{\"JoinedRoom\":{\"assigned_slot\":0,\"room\":{\"room_id\":\"ODA-001\",\"room_name\":\"R\",\"max_players\":8,\"in_game\":false,\"players\":[],"
      "\"chat\":[],\"voice_key\":\"00112233445566778899aabbccddeeff\",\"join_code\":\"ABC234\"},\"player_token\":\"t\"}}",
      r, nullptr));
  CHECK(r.room.join_code == std::optional<std::string>("ABC234"));
  // a bad code (lower case, too short, an odd symbol) reads as absent
  for (const char* bad : {"abc234", "AB", "AB-C234"}) {
    CHECK(parse_response(std::string("{\"JoinedRoom\":{\"assigned_slot\":0,\"room\":{\"room_id\":\"a\",\"room_name\":\"R\",\"max_players\":8,\"in_game\":false,"
                                     "\"players\":[],\"chat\":[],\"join_code\":\"") + bad + "\"},\"player_token\":\"t\"}}",
                         r, nullptr));
    CHECK(!r.room.join_code);
  }
  // the three codes
  CHECK(parse_response("{\"Error\":{\"message\":\"x\",\"code\":\"ROOM_CODE\"}}", r, nullptr));
  CHECK(problem_from_lobby_error(r.message, r.code) == ProblemCode::RoomCodeWrong);
  CHECK(problem_from_lobby_error("x", std::optional<std::string>("ROOM_CODE_RATE")) == ProblemCode::RoomCodeThrottled);
  CHECK(problem_from_lobby_error("x", std::optional<std::string>("KICKED")) == ProblemCode::Kicked);
  // [3.5 ODA-AT] ruling 254: the third kick (and a later join of that address) is KICK_BANNED; an app without the code reads the message as Other
  CHECK(problem_from_lobby_error("Bu odadan cikarildin ve geri donemezsin.", std::optional<std::string>("KICK_BANNED")) == ProblemCode::KickBanned);
  CHECK(problem_from_lobby_error("Bu odadan cikarildin ve geri donemezsin.", std::nullopt) == ProblemCode::Other);
  CHECK(problem_from_lobby_error("Oda bulunamadi.", std::nullopt) == ProblemCode::RoomClosed);   // unchanged for every other refusal
  // the departed list may say "kicked" (the app's toast names it)
  CHECK(parse_response("{\"RoomState\":{\"room\":{\"room_id\":\"a\",\"room_name\":\"R\",\"max_players\":8,\"in_game\":false,\"players\":[],\"chat\":[],"
                       "\"departed\":[{\"n\":1,\"name\":\"X\",\"why\":\"kicked\"}]},\"launch\":null}}", r, nullptr));
  CHECK(r.room.departed && r.room.departed->at(0).why == "kicked");
}

TEST(sec8_a_private_room_asks_for_its_code_and_a_public_one_does_not) {
  SRig r("s8-join");
  r.list_rooms();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.lan.rooms.size() == 2);
  CHECK(in.lan.rooms[0].is_private && in.lan.rooms[0].name == "Özel oda" && in.lan.rooms[0].host_name.empty());
  CHECK(!in.lan.rooms[1].is_private);
  // a public room joins at once, without a code
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-2", 0, -1, kAddr));
  CHECK(r.has_call("join " + kAddr + " ODA-2 nocode"));
  CHECK(!r.m->snapshot().join_code.open);
  r.lobby.calls.clear();
  // the private one opens the card and sends nothing
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-1", 0, -1, kAddr));
  in = r.m->snapshot();
  CHECK(in.join_code.open && in.join_code.room_id == "ODA-1" && in.join_code.server_addr == kAddr && in.join_code.error == 0 && !in.join_code.busy);
  CHECK(r.lobby.calls.empty());
  // Vazgeç closes it; a second opening starts a new card (the serial rises)
  const uint32_t s0 = in.join_code.open_serial;
  r.m->apply(make_action(UiActionKind::JoinCodeCancel));
  CHECK(!r.m->snapshot().join_code.open);
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-1", 0, -1, kAddr));
  CHECK(r.m->snapshot().join_code.open_serial > s0);
  // an empty code goes nowhere; a code as typed ("abc-d e 23") goes out normalised
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, " - "));
  CHECK(r.lobby.calls.empty());
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, "abc-d e 23"));
  CHECK(r.has_call("join " + kAddr + " ODA-1 code=ABCDE23"));
  CHECK(r.m->snapshot().join_code.open);
}

TEST(sec8_a_wrong_code_keeps_the_card_a_right_one_closes_it_and_the_room_is_private) {
  SRig r("s8-wrong");
  r.list_rooms();
  r.m->apply(make_action(UiActionKind::JoinRoom, "ODA-1", 0, -1, kAddr));
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, "ZZZZZZ"));
  r.tick();
  CHECK(r.m->snapshot().join_code.busy);
  // the server says ROOM_CODE: the card stays, with the line, and no problem card
  r.lobby.push(LobbyEvent::Kind::Failed, "join", ProblemCode::RoomCodeWrong, "Oda kodu gerekli ya da yanlis.");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.join_code.open && in.join_code.error == 1 && !in.join_code.busy);
  CHECK(!in.problem);
  // throttled: the same card, the other line
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, "YYYYYY"));
  r.lobby.push(LobbyEvent::Kind::Failed, "join", ProblemCode::RoomCodeThrottled, "x");
  r.tick();
  in = r.m->snapshot();
  CHECK(in.join_code.open && in.join_code.error == 2);
  // the right one: the room is joined, the card goes, the room screen says it is private (no code shown to a guest)
  r.m->apply(make_action(UiActionKind::JoinCodeSubmit, "ABC234"));
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  in = r.m->snapshot();
  CHECK(!in.join_code.open);
  CHECK(in.state == AppState::Room && in.room.is_private && in.room.join_code.empty() && !in.room.can_kick);
  // any other refusal while the card is open: the card closes and the usual card shows
  SRig r2("s8-other");
  r2.list_rooms();
  r2.m->apply(make_action(UiActionKind::JoinRoom, "ODA-1", 0, -1, kAddr));
  r2.m->apply(make_action(UiActionKind::JoinCodeSubmit, "ABC234"));
  r2.lobby.push(LobbyEvent::Kind::Failed, "join", ProblemCode::RoomFull, "Bu oda dolu (8/8)!");
  r2.tick();
  CHECK(!r2.m->snapshot().join_code.open && r2.m->snapshot().problem && r2.m->snapshot().problem->code == ProblemCode::RoomFull);
}

TEST(sec8_the_host_makes_a_private_room_sees_its_code_and_may_kick) {
  SRig r("s8-host");
  r.m->apply(nav_action(AppState::Lan));
  CHECK(!r.m->snapshot().lan.create_private);
  r.m->apply(make_action(UiActionKind::SetRoomPrivate, {}, 1));
  CHECK(r.m->snapshot().lan.create_private && r.m->snapshot().internet.create_private);
  r.m->post_command("inet_host");   // no address: nothing is created
  r.m->apply(make_action(UiActionKind::SetRoomPrivate, {}, 0));
  CHECK(!r.m->snapshot().lan.create_private);
  // the host's room with its code
  r.lobby.seat(0, {{0, true}, {1, false}, {2, false}}, std::string("ABC234"));
  r.m->apply(make_action(UiActionKind::SetRoomPrivate, {}, 1));   // (the toggle belongs to the NEXT room; this one exists already)
  r.lobby.push(LobbyEvent::Kind::Joined, "host", ProblemCode::Other, "ODA-7");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state == AppState::Room);
  CHECK(in.room.is_private && in.room.join_code == "ABC234" && in.room.can_kick && in.room.i_am_host);
  // the host copies the code: the clipboard gets the 6 symbols, the toast names the code
  r.m->apply(make_action(UiActionKind::CopyText, "ABC234"));
  CHECK(r.m->take_requests().copy_text == std::optional<std::string>("ABC234"));
  bool code_toast = false;
  for (const auto& t : r.m->snapshot().toasts) code_toast = code_toast || t.text.tr == "Oda kodu kopyalandı.";
  CHECK(code_toast);
  CHECK(r.m->snapshot().platform.clipboard);
  // At: slot 2 is asked of the server; the host's own seat, an empty seat and a seat outside 0..7 never are
  r.m->apply(make_action(UiActionKind::KickSeat, {}, 0, 2));
  CHECK(r.has_call("kick 2"));
  r.lobby.calls.clear();
  r.m->apply(make_action(UiActionKind::KickSeat, {}, 0, 0));
  r.m->apply(make_action(UiActionKind::KickSeat, {}, 0, 9));
  r.m->apply(make_action(UiActionKind::KickSeat, {}, 0, -1));
  CHECK(r.lobby.calls.empty());
}

TEST(sec8_a_guest_cannot_kick_and_sees_no_at) {
  SRig r("s8-guest");
  r.list_rooms();
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  CHECK(!r.m->snapshot().room.can_kick);
  r.m->apply(make_action(UiActionKind::KickSeat, {}, 0, 0));
  r.m->apply(make_action(UiActionKind::KickSeat, {}, 0, 2));
  CHECK(r.lobby.calls.empty());
}

TEST(sec8_the_kicked_player_gets_a_card_and_leaves_the_room) {
  SRig r("s8-kicked");
  r.list_rooms();
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  CHECK(r.m->snapshot().state == AppState::Room);
  r.lobby.snap.reset();   // the client ended its session (KICKED answer to a poll)
  r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::Kicked, "Oda kapandi / room closed: Oda sahibi seni odadan cikardi.");
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(in.state != AppState::Room);
  CHECK(in.problem && in.problem->code == ProblemCode::Kicked);
  CHECK(in.problem->title.tr == "Oda sahibi seni odadan attı" && !in.problem->title.en.empty());
  CHECK(!in.room.is_private);
}

// [3.5 ODA-AT] ruling 254: after kick 1 and 2 the card says the player may join again; the third kick's card says it cannot come back, and
// that kicked app forgets its return key too (the "kicked" event carries "ban")
TEST(odaat_the_kick_cards_say_whether_the_player_may_come_back) {
  const UiProblem k = make_problem(ProblemCode::Kicked, Os::MacOs, "", "", "");
  CHECK(k.action.tr.find("yeniden katılabilirsin") != std::string::npos && k.action.en.find("join the room again") != std::string::npos);
  const UiProblem b = make_problem(ProblemCode::KickBanned, Os::MacOs, "", "", "");
  CHECK(b.title.tr == "Bu odaya geri dönemezsin" && b.title.en == "You cannot return to this room");
  CHECK(b.action.tr.rfind("Bu odadan çıkarıldın ve geri dönemezsin.", 0) == 0 && !b.action.en.empty());
  CHECK(std::string(problem_code(ProblemCode::KickBanned)) == "kick_banned");
  SRig r("odaat-banned", Os::MacOs, true);
  const std::filesystem::path keyfile = r.dir.dir / "data" / "blt2-rejoin.txt";
  r.list_rooms();
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  r.lobby.snap.reset();
  r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::KickBanned, "Oda kapandi / room closed: Bu odadan cikarildin ve geri donemezsin.");
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.state != AppState::Room);
  CHECK(in.problem && in.problem->code == ProblemCode::KickBanned);
  CHECK(!std::filesystem::exists(keyfile));   // like a kick: no return to the running game
}

// [3.5 KATIL-35] (owner, 2 Dec 2026; relaxes SEC-8B's ruling 191) kick 1 or 2 out of a running game: the kicked app KEEPS its return key
// (and the file) and is offered the way back like anyone out of a game: the red "Oyuna dön" (rejoin.button), no kicked card, a toast
TEST(katil35_a_kick_that_does_not_ban_keeps_the_return_and_offers_the_button) {
  SRig r("k35-keep", Os::MacOs, true);
  const std::filesystem::path keyfile = r.dir.dir / "data" / "blt2-rejoin.txt";
  CHECK(std::filesystem::exists(keyfile));
  r.list_rooms();
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  r.lobby.snap.reset();   // the KICKED answer to a poll ends the lobby session
  r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::Kicked, "Oda kapandi / room closed: Oda sahibi seni odadan cikardi.");
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.state != AppState::Room);
  CHECK(!in.problem);                                  // no kicked card: the list shows the way back instead
  CHECK(in.rejoin.offer);                              // the red button "Oyuna dön"
  const std::string j = r.m->state_json();
  CHECK(j.find("\"button\":true") != std::string::npos);
  CHECK(j.find("\"have\":true") != std::string::npos);
  CHECK(std::filesystem::exists(keyfile));
  bool toast = false;
  for (const auto& t : in.toasts) toast = toast || t.text.tr == "Oda sahibi seni odadan attı.";   // [3.6 TX-REV-2] the toast ends with a full stop (the card title does not)
  CHECK(toast);
}

// ... and the ban kick (the third) forgets it: the card, no button (odaat_the_kick_cards_say_whether_the_player_may_come_back)
TEST(katil35_the_ban_kick_forgets_the_return_key_and_shows_the_card) {
  SRig r("k35-ban", Os::MacOs, true);
  const std::filesystem::path keyfile = r.dir.dir / "data" / "blt2-rejoin.txt";
  r.list_rooms();
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  r.lobby.snap.reset();
  r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::KickBanned, "Oda kapandi / room closed: Bu odadan cikarildin ve geri donemezsin.");
  r.tick();
  const UiFrameInput in = r.m->snapshot();
  CHECK(in.problem && in.problem->code == ProblemCode::KickBanned);
  CHECK(!in.rejoin.offer);
  CHECK(r.m->state_json().find("\"rejoin\"") == std::string::npos);
  CHECK(!std::filesystem::exists(keyfile));
}

// [3.5 KATIL-35] takeover is ON by default in 3.5 (kTakeoverDefault); the state JSON `take` shows the switch and the ability
TEST(katil35_takeover_is_on_by_default) {
  SRig r("k35-default");
  const std::string j = r.m->state_json();
  CHECK(j.find("\"take\":{\"flag\":true,\"cap\":true") != std::string::npos);
}

TEST(sec8b_a_dropped_player_that_was_not_kicked_keeps_its_return_key) {
  SRig r("s8b-keep", Os::MacOs, true);
  const std::filesystem::path keyfile = r.dir.dir / "data" / "blt2-rejoin.txt";
  r.list_rooms();
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.tick();
  r.lobby.snap.reset();   // the room closed under it (not a kick)
  r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::Other, "Oda kapandi / room closed");
  r.tick();
  CHECK(r.m->state_json().find("\"have\":true") != std::string::npos);
  CHECK(std::filesystem::exists(keyfile));
}

// [3.5 REJOIN-SW] a long absence (HOME for 25 s or more: the lobby takes the seat out, the poll ends the session as "connection
// lost"): the card offers the return ("Oyuna geri dön", the kept key is good) instead of the plain "Bağlantı koptu"; a closed room
// ("Oda kapandı") does not
TEST(rejoin_sw_a_long_absence_offers_the_return_a_closed_room_does_not) {
  {
    SRig r("rjsw-long", Os::MacOs, true);
    r.list_rooms();
    r.lobby.seat(1, {{0, true}, {1, false}});
    r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
    r.tick();
    r.lobby.snap.reset();
    r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::ConnectionLost, "Baglanti koptu / connection lost");
    r.tick();
    const UiFrameInput in = r.m->snapshot();
    CHECK(!in.problem);   // [3.5 DONUS-DUGME] no card at all (neither the plain one nor a return card) ...
    CHECK(in.rejoin.offer);   // ... ONE red button "Oyuna dön" instead
    CHECK(std::filesystem::exists(r.dir.dir / "data" / "blt2-rejoin.txt"));
  }
  {
    SRig r("rjsw-closed", Os::MacOs, true);
    r.list_rooms();
    r.lobby.seat(1, {{0, true}, {1, false}});
    r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
    r.tick();
    r.lobby.snap.reset();
    r.lobby.push(LobbyEvent::Kind::Ended, "session", ProblemCode::RoomClosed, "Oda kapandi / room closed");
    r.tick();
    const UiFrameInput in = r.m->snapshot();
    CHECK(in.problem && in.problem->code == ProblemCode::RoomClosed);
  }
}

TEST(sec8_a_kicked_chat_line_and_the_others_toast_say_who_was_removed) {
  const UiText t = chat_system_text("Veli oda sahibi tarafindan cikarildi.");
  CHECK_EQ(t.tr, std::string("Veli odadan atıldı."));
  CHECK_EQ(t.en, std::string("Veli was kicked from the room."));
  SRig r("s8-toast");
  r.list_rooms();
  r.lobby.seat(0, {{0, true}, {1, false}});
  r.lobby.push(LobbyEvent::Kind::Joined, "host", ProblemCode::Other, "ODA-7");
  r.tick();
  // the room state carries one departure "kicked": the first state only sets the mark, the next one is announced
  r.lobby.snap->room.departed = std::vector<Departed>{};
  r.lobby.push(LobbyEvent::Kind::RoomChanged);
  r.tick();
  r.lobby.snap->room.departed = std::vector<Departed>{Departed{1, "Veli", "kicked"}};
  r.lobby.push(LobbyEvent::Kind::RoomChanged);
  r.tick();
  bool said = false;
  for (const auto& tt : r.m->snapshot().toasts) said = said || tt.text.tr == "Veli odadan atıldı.";
  CHECK(said);
}

TEST(sec8_a_private_lan_room_does_not_move_with_its_server) {
  SRig r("s8-rehome");
  r.lobby.seat(1, {{0, true}, {1, false}});
  r.m->apply(nav_action(AppState::Lan));
  r.lobby.push(LobbyEvent::Kind::Joined, "join", ProblemCode::Other, "ODA-7");
  r.lobby.snap->room.join_code = std::string("ABC234");   // (a host's snapshot would carry it; marks the room private for the app)
  r.tick();
  CHECK(r.m->snapshot().room.is_private);
  LobbyEvent e;
  e.kind = LobbyEvent::Kind::ServerLost;
  e.problem = ProblemCode::ConnectionLost;
  e.server_addr = kAddr;
  e.room = r.lobby.snap->room;
  e.slot = 1;
  e.detail = "lost";
  r.lobby.snap.reset();
  r.lobby.pending.push_back(e);
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.room.rehome.active);   // no new room without the code
  CHECK(in.problem && in.problem->code == ProblemCode::ConnectionLost);
  CHECK(in.state != AppState::Room);
}

TEST(sec8_the_ps4_has_no_clipboard_and_no_text_entry_so_the_card_is_a_picker) {
  SRig r("s8-ps4", Os::Ps4);
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.platform.clipboard && !in.platform.text_entry);
  SRig m("s8-mac");
  CHECK(m.m->snapshot().platform.clipboard && m.m->snapshot().platform.text_entry);
}

TEST(sec8_the_new_texts_have_both_languages) {
  for (ProblemCode p : {ProblemCode::RoomCodeWrong, ProblemCode::RoomCodeThrottled, ProblemCode::Kicked, ProblemCode::KickBanned}) {
    const UiProblem pr = make_problem(p, Os::MacOs, "", "", "");
    CHECK(!pr.title.tr.empty() && !pr.title.en.empty() && !pr.action.tr.empty() && !pr.action.en.empty());
    CHECK(problem_code(p) != nullptr && std::string(problem_code(p)) != "other");
  }
  CHECK(!str::member_kicked_lobby("A").tr.empty() && !str::member_kicked_lobby("A").en.empty());
  CHECK(!str::code_copied().tr.empty() && !str::code_copied().en.empty());
}

// net/blt2-net/tests/golden/lobby_private.txt (tests/private_wire.rs; serde's lines) parsed and re-emitted byte for byte. Read from the source tree
// when it is next to the build (the same rule as test_leave_wire.cpp); the SpectateRoom line belongs to the LAN server's own reader (lansrv vectors).
TEST(sec8_golden_lines_round_trip_byte_identical) {
  std::string here = __FILE__;
  const auto cut = here.rfind("app20/tests/app_tests/");
  if (cut == std::string::npos) return;
  std::ifstream f(here.substr(0, cut) + "net/blt2-net/tests/golden/lobby_private.txt", std::ios::binary);
  if (!f) return;
  std::string line;
  int reqs = 0, resps = 0;
  while (std::getline(f, line)) {
    if (line.empty()) continue;
    std::string err;
    if (line.rfind("REQ ", 0) == 0) {
      if (line.find("\"SpectateRoom\"") != std::string::npos) continue;
      ClientRequest q;
      CHECK(parse_request(line.substr(4), q, &err));
      CHECK_EQ(to_json_line(q), line.substr(4));
      ++reqs;
    } else {
      CHECK(line.rfind("RESP ", 0) == 0);
      ServerResponse r;
      const bool ok = parse_response(line.substr(5), r, &err);
      if (!ok) std::fprintf(stderr, "  parse_response failed (%s): %s\n", err.c_str(), line.c_str());
      CHECK(ok);
      CHECK_EQ(to_json_line(r), line.substr(5));
      ++resps;
    }
  }
  CHECK_EQ(reqs, 5);
  CHECK_EQ(resps, 7);
}

// [3.5 ODA-YETKI] the owner's two requests and the room's owner_ops field, as net/blt2-net/tests/oda_yetki.rs writes and reads them
TEST(oda_yetki_requests_and_owner_ops_on_the_wire) {
  ClientRequest c;
  c.kind = ClientRequest::Kind::CloseRoom;
  c.room_id = "ODA-001";
  c.slot = 2;
  c.player_token = "ab";
  CHECK_EQ(to_json_line(c), std::string("{\"CloseRoom\":{\"room_id\":\"ODA-001\",\"slot\":2,\"player_token\":\"ab\"}}"));
  ClientRequest t;
  t.kind = ClientRequest::Kind::TransferHost;
  t.room_id = "ODA-001";
  t.slot = 0;
  t.player_token = "cd";
  t.kick_target = 3;
  CHECK_EQ(to_json_line(t), std::string("{\"TransferHost\":{\"room_id\":\"ODA-001\",\"slot\":0,\"player_token\":\"cd\",\"target\":3}}"));
  ClientRequest back;
  std::string err;
  CHECK(parse_request(to_json_line(c), back, &err) && back.kind == ClientRequest::Kind::CloseRoom && back.slot == 2);
  CHECK(parse_request(to_json_line(t), back, &err) && back.kind == ClientRequest::Kind::TransferHost && back.kick_target == 3);
  ServerResponse r;
  CHECK(parse_response("{\"RoomState\":{\"room\":{\"room_id\":\"ODA-001\",\"room_name\":\"Oda\",\"max_players\":8,\"in_game\":false,"
                       "\"players\":[],\"chat\":[],\"owner_ops\":true},\"launch\":null}}",
                       r, &err));
  CHECK(r.room.owner_ops);
  CHECK(parse_response("{\"RoomState\":{\"room\":{\"room_id\":\"ODA-001\",\"room_name\":\"Oda\",\"max_players\":8,\"in_game\":false,"
                       "\"players\":[],\"chat\":[],\"owner_ops\":\"yes\"},\"launch\":null}}",
                       r, &err));
  CHECK(!r.room.owner_ops);   // lenient: only a boolean true counts
  // a room without the field writes none (the C++ LAN server's lines stay byte for byte)
  ServerResponse s;
  s.kind = ServerResponse::Kind::RoomState;
  s.room.room_id = "ODA-001";
  CHECK(to_json_line(s).find("owner_ops") == std::string::npos);
  s.room.owner_ops = true;
  CHECK(to_json_line(s).find("\"owner_ops\":true") != std::string::npos);
}
