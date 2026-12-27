// app20/tests/app_tests/test_b11_room_local.cpp -- [v3.1 B11] local players added and taken out from the room screen
// (docs/v31/w1_B11.md): an unused pad's button press joins, "back" on its pad or the X on its card leaves, the server's
// refusals (room full, match running) leave the room and roll the list back, the Switch / PS4 gates, the resync after a
// pad went away, the launch that carries the new player, and the party being restored when the room is left. Offline
// against mock services, as test_v22_party_app.cpp.
#include <algorithm>

#include "app/app_api.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define DEFPORT "26700"
#else
#define DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class B11Platform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os_ = Os::MacOs;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class B11Lobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::vector<std::vector<LocalPlayerSpec>> local_calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
  bool party_busy = false;
  void create_room(const std::string& addr, const std::string&, const std::string&) override { calls.push_back("create " + addr); }
  void join_room(const std::string& addr, const std::string& room, const std::string&) override { calls.push_back("join " + addr + " " + room); }
  void leave(bool sync) override {
    calls.push_back(sync ? "leave sync" : "leave");
    snap.reset();
  }
  void set_ready(bool) override {}
  void send_chat(const std::string&) override {}
  void start_game() override { calls.push_back("start"); }
  void poke() override {}
  void set_local_players(const std::vector<LocalPlayerSpec>& players) override { local_calls.push_back(players); }
  bool busy(const std::string& tag) const override { return tag == "party" && party_busy; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void seat(int my_slot, std::vector<std::tuple<int, std::string, bool, int>> players, int max_players = 8) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" DEFPORT;
    s.room_id = "ODA-7";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    s.room.max_players = max_players;
    for (auto& [slot, name, host, owner] : players) {
      LobbyPlayer p;
      p.slot = slot;
      p.name = name;
      p.is_host = host;
      if (owner >= 0) p.owner_slot = owner;
      s.room.players.push_back(p);
    }
    snap = s;
  }
  void push(LobbyEvent::Kind k, const std::string& job = "", const std::string& detail = "") {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.server_addr = "127.0.0.1:" DEFPORT;
    e.detail = detail;
    pending.push_back(e);
  }
};

class B11Lan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct BRig {
  test::Scratch dir;
  B11Platform plat;
  B11Lobby lobby;
  B11Lan lan;
  std::unique_ptr<AppMachine> m;
  explicit BRig(const std::string& name, Os os = Os::MacOs, bool online_party = false) : dir(name) {
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.console_online_party = online_party;
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  void tick() { m->tick(plat.t += 0.1); }
  void tick_s(double s) { m->tick(plat.t += s); }
  static PadInfo pad(int id, const char* name) {
    PadInfo p;
    p.id = id;
    p.name = name;
    p.path = "/dev/p" + std::to_string(id);
    return p;
  }
  void plug(const PadInfo& p) {
    RawInput add;
    add.kind = RawInput::Kind::PadAdded;
    add.pad = p;
    m->on_raw_input(add);
  }
  void press(const PadInfo& p, const char* button = "a") {
    RawInput r;
    r.kind = RawInput::Kind::PadButtonDown;
    r.button_name = button;
    r.pad = p;
    m->on_raw_input(r);
  }
  void unplug(const PadInfo& p) {
    RawInput r;
    r.kind = RawInput::Kind::PadRemoved;
    r.pad = p;
    m->on_raw_input(r);
  }
  // a guest (slot 1) in the room of Mert (slot 0), straight from the LAN list: no party
  void join_as_guest(std::vector<std::tuple<int, std::string, bool, int>> players = {}) {
    if (players.empty()) players = {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}};
    m->apply(nav_action(AppState::Lan));
    lobby.seat(1, players);
    lobby.push(LobbyEvent::Kind::Joined, "join");
    tick();
  }
  void room_changed() {
    lobby.push(LobbyEvent::Kind::RoomChanged);
    tick();
  }
  bool has_call(const std::string& c) const { return std::find(lobby.calls.begin(), lobby.calls.end(), c) != lobby.calls.end(); }
};

}  // namespace

TEST(b11_unused_pad_press_in_the_room_adds_a_local_player) {
  BRig r("b11-add");
  const PadInfo first = BRig::pad(10, "Xbox Wireless Controller"), second = BRig::pad(11, "DualSense");
  r.plug(first);
  r.plug(second);
  r.join_as_guest();
  CHECK(r.m->state() == AppState::Room);
  CHECK(r.lobby.local_calls.empty());   // a normal join sends nothing
  UiFrameInput in = r.m->snapshot();
  CHECK(in.room.local_add_hint && !in.room.local_edit_busy);   // an unused pad is connected, the room has seats
  r.press(first);   // P1's pad: nothing
  CHECK(r.lobby.local_calls.empty());
  r.press(second);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  if (!r.lobby.local_calls.empty()) {
    CHECK_EQ(r.lobby.local_calls[0].size(), static_cast<size_t>(1));
    // [3.7 M-PARTI2 S2-2, ruling 306] an unnamed guest goes as "": the server names it after its room seat
    if (!r.lobby.local_calls[0].empty()) CHECK_EQ(r.lobby.local_calls[0][0].name, std::string());
  }
  in = r.m->snapshot();
  CHECK(in.party_room.seating && in.room.local_edit_busy && !in.room.local_add_hint);
  r.press(second);   // the same pad again, and the pad is a member now: nothing more goes out
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  // the room shows the new player (slot 2, owner = this seat 1): seated; it is in the room list
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  in = r.m->snapshot();
  CHECK(!in.party_room.seating && !in.room.local_edit_busy);
  CHECK_EQ(in.room.members[2].owner_slot, 1);
  CHECK(!in.room.local_add_hint);   // no unused pad left
  CHECK(r.m->state() == AppState::Room);
}

TEST(b11_several_pads_join_one_after_the_other) {
  BRig r("b11-several");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B"), p3 = BRig::pad(12, "C");
  r.plug(p1);
  r.plug(p2);
  r.plug(p3);
  r.join_as_guest();
  r.press(p2);
  r.press(p3);   // the first change is still on its way: not sent yet, the press is not lost for good
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.press(p3);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(2));
  if (r.lobby.local_calls.size() == 2) {
    CHECK_EQ(r.lobby.local_calls[1].size(), static_cast<size_t>(2));   // the full list every time
    // [3.7 M-PARTI2 S2-2, ruling 306] an unnamed guest goes as "": the server names it after its room seat
    if (r.lobby.local_calls[1].size() == 2) CHECK_EQ(r.lobby.local_calls[1][1].name, std::string());
  }
}

TEST(b11_full_room_is_refused_with_the_servers_words_and_stays) {
  BRig r("b11-full");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  // the client knows the room is full: nothing is sent, the toast carries the server's sentence
  r.join_as_guest({{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  r.lobby.snap->room.max_players = 2;
  CHECK(!r.m->snapshot().room.local_add_hint);
  r.press(p2);
  CHECK(r.lobby.local_calls.empty());
  CHECK(r.has_call("leave") == false && r.m->state() == AppState::Room);
  // the server refuses after all (a seat was taken in between): the list is rolled back, the room is not left
  BRig r2("b11-full2");
  r2.plug(p1);
  r2.plug(p2);
  r2.join_as_guest();
  r2.press(p2);
  CHECK_EQ(r2.lobby.local_calls.size(), static_cast<size_t>(1));
  r2.lobby.push(LobbyEvent::Kind::Failed, "party", "Odada yeterli yer yok.");
  r2.tick();
  CHECK(!r2.has_call("leave"));
  CHECK(r2.m->state() == AppState::Room);
  UiFrameInput in = r2.m->snapshot();
  CHECK(!in.party_room.seating && !in.room.local_edit_busy);
  CHECK(!in.problem);   // a toast, not the card that leaves the room
  CHECK_EQ(in.party.count, 1);   // rolled back
  CHECK(in.room.local_add_hint);   // the pad can try again
  // after the refusal's pause the same pad tries again and the server takes it
  r2.tick_s(1.5);
  r2.press(p2);
  CHECK_EQ(r2.lobby.local_calls.size(), static_cast<size_t>(2));
  // the wire texts read in both languages
  CHECK_EQ(server_reply_text("Odada yeterli yer yok.").get(Lang::En), std::string("There is not enough space in the room."));
  CHECK_EQ(server_reply_text("Mac suruyor; yerel oyuncular mactan sonra eklenir.").get(Lang::Tr),
           std::string("Oyun sürüyor; yerel oyuncular oyundan sonra eklenir."));
}

TEST(b11_no_changes_while_a_match_runs_or_starts) {
  BRig r("b11-ingame");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  r.join_as_guest();
  r.lobby.snap->room.in_game = true;
  CHECK(!r.m->snapshot().room.local_add_hint);
  r.press(p2);
  CHECK(r.lobby.local_calls.empty());
  // the owner pressed OYUNA BAŞLA: the start is on its way
  BRig h("b11-starting");
  h.plug(p1);
  h.plug(p2);
  h.m->apply(nav_action(AppState::Lan));
  h.lobby.seat(0, {{0, "Ayşe", true, -1}, {1, "Mert", false, -1}});
  h.lobby.push(LobbyEvent::Kind::Joined, "host");
  h.tick();
  h.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(h.has_call("start"));
  h.press(p2);
  CHECK(h.lobby.local_calls.empty());
}

TEST(b11_back_on_the_pad_or_the_x_takes_a_local_player_out) {
  BRig r("b11-remove");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B"), p3 = BRig::pad(12, "C");
  r.plug(p1);
  r.plug(p2);
  r.plug(p3);
  r.join_as_guest();
  r.press(p2);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.press(p3);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}, {3, "Oyuncu 3", false, 1}});
  r.room_changed();
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(2));
  // any other button of a local player's pad does nothing
  r.press(p2, "b");
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(2));
  // "back" (minus) on pad 2: its player leaves; the list that goes out is the remaining one
  r.press(p2, "back");
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(3));
  if (r.lobby.local_calls.size() == 3) CHECK_EQ(r.lobby.local_calls[2].size(), static_cast<size_t>(1));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  // the X on the card of slot 2 (pad 3's player now) empties the list
  r.m->apply(make_action(UiActionKind::PartyRemove, {}, 0, 2));
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(4));
  if (r.lobby.local_calls.size() == 4) CHECK(r.lobby.local_calls[3].empty());
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  r.room_changed();
  const UiFrameInput in = r.m->snapshot();
  CHECK(!in.party_room.seating && !in.room.local_edit_busy);
  CHECK_EQ(in.party.count, 1);
  // an X on a card that is not this device's is ignored
  r.m->apply(make_action(UiActionKind::PartyRemove, {}, 0, 0));
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(4));
}

TEST(b11_start_waits_for_the_new_player_and_the_launch_carries_it) {
  BRig r("b11-launch");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  r.m->apply(nav_action(AppState::Lan));
  r.lobby.seat(0, {{0, "Ayşe", true, -1}, {1, "Mert", false, -1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "host");
  r.tick();
  CHECK(r.m->snapshot().room.start_enabled);
  r.press(p2);
  CHECK(!r.m->snapshot().room.start_enabled);   // OYUNA BAŞLA waits until the room shows the new player
  r.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(!r.has_call("start"));
  r.lobby.seat(0, {{0, "Ayşe", true, -1}, {1, "Mert", false, -1}, {2, "Oyuncu 2", false, 0}});
  r.room_changed();
  CHECK(r.m->snapshot().room.start_enabled);
  r.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(r.has_call("start"));
  LobbyEvent l;
  l.kind = LobbyEvent::Kind::Launch;
  l.server_addr = "127.0.0.1:" DEFPORT;
  LaunchInstruction li;
  li.assigned_slot = 0;
  li.player_name = "Ayse";
  li.net_mode = "wm";
  li.ticket = "b2t1.aa.bb";
  li.role = "parent";
  li.host_slot = 0;
  li.relay_addr = "127.0.0.1:" DEFPORT;
  li.party = std::vector<LaunchInstruction::PartySlot>{{2, "Oyuncu 2"}};
  l.launch = li;
  r.lobby.pending.push_back(l);
  r.lobby.snap->room.in_game = true;
  r.tick();
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::RoomHost);
  if (q.start_session) {
    CHECK_EQ(q.start_session->room_party_players, 1);
    json::Value doc;
    CHECK(json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), doc));
    CHECK_EQ(doc["players"].size(), static_cast<size_t>(2));
    if (doc["players"].size() == 2) CHECK_EQ(doc["players"].items()[1]["pad"]["match"]["path"].as_string(), std::string("/dev/p11"));
  }
}

TEST(b11_leaving_the_room_restores_the_party_of_the_join) {
  BRig r("b11-leave");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  r.join_as_guest();
  r.press(p2);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  CHECK_EQ(r.m->snapshot().party.count, 2);
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK(r.m->state() == AppState::Lan);
  const UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.party.count, 1);
  CHECK(!in.party_room.active);
  // the next room starts without the local player
  r.lobby.local_calls.clear();
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "join");
  r.tick();
  CHECK(r.lobby.local_calls.empty());
  // a party that came from the Parti board stays: the room's own edits are undone, the board's players are not
  BRig q("b11-leave-party");
  q.plug(p1);
  q.plug(p2);
  q.m->apply(nav_action(AppState::Party));
  q.m->apply(make_action(UiActionKind::PartyAdd));
  q.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  q.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
  q.lobby.push(LobbyEvent::Kind::Joined, "join");
  q.tick();
  CHECK_EQ(q.lobby.local_calls.size(), static_cast<size_t>(1));
  q.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  q.room_changed();
  q.tick_s(1.5);
  q.press(p2);   // pad 2 joins from the room as P3
  CHECK_EQ(q.lobby.local_calls.size(), static_cast<size_t>(2));
  if (q.lobby.local_calls.size() == 2) CHECK_EQ(q.lobby.local_calls[1].size(), static_cast<size_t>(2));
  q.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(q.m->snapshot().party.count, 2);
  CHECK(q.m->snapshot().party_room.active);
}

// [CILA B11-R1] a Parti-board party left behind (not carried into a room) is not part of a plain room, and comes back after it
TEST(b11_a_party_left_on_the_board_is_not_in_a_plain_room) {
  BRig r("b11-leftover");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  r.m->apply(nav_action(AppState::Party));
  r.m->apply(make_action(UiActionKind::PartyAdd));
  CHECK_EQ(r.m->snapshot().party.count, 2);
  r.m->apply(nav_action(AppState::Home));
  r.join_as_guest();   // a plain LAN room: no PartyToRoom
  CHECK(r.lobby.local_calls.empty());
  CHECK_EQ(r.m->snapshot().party.count, 1);
  CHECK(!r.m->snapshot().party_room.active);
  r.press(p2);   // the pad the board used: it joins the room now
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  if (r.lobby.local_calls.size() == 1) CHECK_EQ(r.lobby.local_calls[0].size(), static_cast<size_t>(1));   // one guest, not two
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  CHECK_EQ(r.m->snapshot().party.count, 2);   // the board's party is back
  CHECK(!r.m->snapshot().party_room.active);
}

TEST(b11_a_local_players_pad_unplugged_tells_the_server) {
  BRig r("b11-unplug");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  r.join_as_guest();
  r.press(p2);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.unplug(p2);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(2));
  if (r.lobby.local_calls.size() == 2) CHECK(r.lobby.local_calls[1].empty());
  CHECK_EQ(r.m->snapshot().party.count, 1);
}

TEST(b11_gates_for_the_switch_ps4_and_the_automation_verbs) {
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  BRig ps4("b11-ps4", Os::Ps4);
  ps4.plug(p1);
  ps4.plug(p2);
  ps4.join_as_guest();
  ps4.press(p2);
  CHECK(ps4.lobby.local_calls.empty() && !ps4.m->snapshot().room.local_add_hint);
  BRig ps4k("b11-ps4-knob", Os::Ps4, true);   // [3.5 PS4-12] with the knob (main_ps4.cpp) the PS4 adds local players like the Switch
  ps4k.plug(p1);
  ps4k.plug(p2);
  ps4k.join_as_guest();
  ps4k.press(p2);
  CHECK_EQ(ps4k.lobby.local_calls.size(), static_cast<size_t>(1));
  BRig sw("b11-switch", Os::Switch, false);
  sw.plug(p1);
  sw.plug(p2);
  sw.join_as_guest();
  sw.press(p2);
  CHECK(sw.lobby.local_calls.empty());
  BRig sw2("b11-switch-knob", Os::Switch, true);
  sw2.plug(p1);
  sw2.plug(p2);
  sw2.join_as_guest();
  sw2.press(p2);
  CHECK_EQ(sw2.lobby.local_calls.size(), static_cast<size_t>(1));
  // the automation verbs do the same without a pad
  BRig a("b11-verbs");
  a.join_as_guest();
  a.m->post_command("party_add Test pad");
  a.tick();
  CHECK_EQ(a.lobby.local_calls.size(), static_cast<size_t>(1));
  a.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  a.room_changed();
  a.m->post_command("party_remove P2");
  a.tick();
  CHECK_EQ(a.lobby.local_calls.size(), static_cast<size_t>(2));
  if (a.lobby.local_calls.size() == 2) CHECK(a.lobby.local_calls[1].empty());
}

TEST(b11_the_room_holds_at_most_eight_players_in_all) {
  BRig r("b11-eight");
  r.join_as_guest({{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "A", false, -1}, {3, "B", false, -1}, {4, "C", false, -1},
                   {5, "D", false, -1}, {6, "E", false, -1}});
  CHECK(r.m->snapshot().room.local_add_hint == false);   // no pad connected
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B"), p3 = BRig::pad(12, "C");
  r.plug(p1);
  r.plug(p2);
  r.plug(p3);
  CHECK(r.m->snapshot().room.local_add_hint);   // 7 of 8: one seat left
  r.press(p2);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "A", false, -1}, {3, "B", false, -1}, {4, "C", false, -1},
                   {5, "D", false, -1}, {6, "E", false, -1}, {7, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.press(p3);   // full now: refused before it goes out
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  CHECK(!r.m->snapshot().room.local_add_hint);
}

// [CILA-UI, B11-R4 + ruling 161] taking a local player out with "back" (minus) asks nothing; while a match runs the refusal says so ONCE (a held
// or repeated press does not stack the same card again) and sends nothing
TEST(b11_minus_while_a_match_runs_says_it_once) {
  BRig r("b11-minus-once");
  const PadInfo p1 = BRig::pad(10, "A"), p2 = BRig::pad(11, "B");
  r.plug(p1);
  r.plug(p2);
  r.join_as_guest();
  r.press(p2);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  // no card for the removal itself: "back" on its pad sends the shorter list at once
  const size_t before = r.lobby.local_calls.size();
  r.lobby.snap->room.in_game = true;   // the match is running now
  for (int i = 0; i < 4; ++i) {
    r.press(p2, "back");
    r.tick();
  }
  CHECK_EQ(r.lobby.local_calls.size(), before);   // nothing went out
  int cards = 0;
  for (const UiToast& t : r.m->snapshot().toasts)
    if (t.text.get(Lang::Tr) == "Oyun sürüyor; yerel oyuncular oyundan sonra eklenir.") ++cards;
  CHECK_EQ(cards, 1);
  // the match is over: the same press takes the player out, with no confirmation step in between
  r.lobby.snap->room.in_game = false;
  r.tick_s(1.5);
  r.press(p2, "back");
  r.tick();
  CHECK_EQ(r.lobby.local_calls.size(), before + 1);
  if (r.lobby.local_calls.size() == before + 1) CHECK(r.lobby.local_calls.back().empty());
}
