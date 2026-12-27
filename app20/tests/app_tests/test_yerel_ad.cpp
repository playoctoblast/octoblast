// app20/tests/app_tests/test_yerel_ad.cpp -- [3.5 YEREL-AD] the local guests' names (docs/v35/YEREL-AD.md): a guest of this device (P2..P8) types its
// own name instead of "Oyuncu N": the rules (player 1's: <= 10 characters, empty = "Oyuncu N"), the settings file (written only when set, per
// seat), the sheet (the card's pencil, the guest's own pad: Y opens, A confirms, B cancels), the names that go to the game (runner_name) and to
// the room (SetLocalPlayers, full list), the refusals (a match under way, the server's no), the PS4 gate and the old settings file. Offline against
// mock services, as test_b11_room_local.cpp.
#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>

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

class YPlatform final : public PlatformServices {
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

class YLobby final : public LobbyService {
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

class YLan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct YRig {
  test::Scratch dir;
  YPlatform plat;
  YLobby lobby;
  YLan lan;
  AppConfig cfg;
  std::unique_ptr<AppMachine> m;
  explicit YRig(const std::string& name, Os os = Os::MacOs, bool online_party = false, bool ps4_keyboard = false) : dir(name) {
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    cfg.console_online_party = online_party;
    cfg.ps4_text_entry = ps4_keyboard;
    open();
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
  }
  // (re)start the app over the same data folder: what the settings file kept comes back
  void open() {
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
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

namespace {

std::string settings_text(YRig& r) { return test::read_file(fs::u8path(r.m->data_dirs().settings)); }

// the Parti board with `n` guests (pad-less, as the automation adds them)
void party_with_guests(YRig& r, int n) {
  r.m->apply(nav_action(AppState::Party));
  for (int i = 0; i < n; ++i) r.m->post_command("party_add Test pad");
  r.tick();
}

void rename(YRig& r, int party_index, const std::string& text) {
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, party_index));
  r.m->apply(make_action(UiActionKind::GuestNameCommit, text));
}

}  // namespace

TEST(yerel_ad_a_guest_name_follows_player_ones_rules) {
  YRig r("ya-rules");
  party_with_guests(r, 2);
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.party.slots[1].name, std::string("Oyuncu 2"));
  CHECK_EQ(in.party.slots[2].name, std::string("Oyuncu 3"));
  CHECK(!in.guest_entry.open);
  // the sheet opens on the guest and starts with the name the seat has now (none)
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 1));
  in = r.m->snapshot();
  CHECK(in.guest_entry.open && in.guest_entry.seat == 1 && !in.guest_entry.room && in.guest_entry.current.empty());
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "  \xC3\x87\xC4\x9F""lar  "));   // "  Çğlar  ": trimmed, Turkish letters kept
  in = r.m->snapshot();
  CHECK(!in.guest_entry.open);
  CHECK_EQ(in.party.slots[1].name, std::string("\xC3\x87\xC4\x9F""lar"));
  CHECK_EQ(in.party.slots[2].name, std::string("Oyuncu 3"));   // the other seat is untouched
  // at most 10 characters (not bytes), as SetPlayerName
  rename(r, 2, "\xC3\x87\xC4\x9F""lar\xC5\x9E""ebnemXYZ");   // ÇğlarŞebnemXYZ
  CHECK_EQ(r.m->snapshot().party.slots[2].name, std::string("\xC3\x87\xC4\x9F""lar\xC5\x9E""ebne"));
  // empty / only blanks = "Oyuncu N" again
  rename(r, 2, "   ");
  CHECK_EQ(r.m->snapshot().party.slots[2].name, std::string("Oyuncu 3"));
  rename(r, 1, "");
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Oyuncu 2"));
  // the automation verb does what the sheet does
  r.m->post_command("guest_name 3 Ayse Nur");
  r.tick();
  CHECK_EQ(r.m->snapshot().party.slots[2].name, std::string("Ayse Nur"));
  // a commit with no sheet open does nothing
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Hayalet"));
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Oyuncu 2"));
  // P1 has no guest sheet: index 0 / past the party do nothing
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 0));
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 5));
  CHECK(!r.m->snapshot().guest_entry.open);
}

TEST(yerel_ad_names_are_kept_per_seat_and_the_file_is_written_only_when_set) {
  YRig r("ya-persist");
  party_with_guests(r, 3);
  const std::string plain = settings_text(r);
  CHECK(plain.find("guest_names") == std::string::npos);   // no name set: the file has no new key
  CHECK(settings_to_json(Settings{}).find("guest_names") == std::string::npos);
  rename(r, 1, "\xC3\x87" "a\xC4\x9F" "lar");   // Çağlar
  rename(r, 3, "G\xC3\xB6k\xC3\xA7" "e");       // Gökçe
  CHECK(settings_text(r).find("guest_names") != std::string::npos);
  CHECK_EQ(r.m->settings().guest_names.size(), static_cast<size_t>(7));
  // a restart: the names come back on their seats (P2 and P4), P3 is still "Oyuncu 3"
  r.open();
  party_with_guests(r, 3);
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.party.slots[1].name, std::string("\xC3\x87" "a\xC4\x9F" "lar"));
  CHECK_EQ(in.party.slots[2].name, std::string("Oyuncu 3"));
  CHECK_EQ(in.party.slots[3].name, std::string("G\xC3\xB6k\xC3\xA7" "e"));
  // cleared again: the key disappears and the file is the plain one
  rename(r, 1, "");
  rename(r, 3, "");
  CHECK_EQ(settings_text(r), plain);
  // a hostile file: too many / non-string entries / over-long names are cut, nothing else of the file is lost
  Settings s;
  std::string err;
  const std::string good = settings_to_json(Settings{});
  std::string evil = good;
  evil.insert(evil.find("{") + 1, "\"guest_names\":[\"abcdefghijklmnopqrstuvwxyz\",5,\"b\",\"c\",\"d\",\"e\",\"f\",\"g\",\"h\"],");
  CHECK(settings_from_json(evil, s, &err));
  CHECK_EQ(s.guest_names.size(), static_cast<size_t>(7));
  CHECK_EQ(s.guest_names[0], std::string("abcdefghij"));
  CHECK_EQ(s.guest_names[1], std::string(""));
}

TEST(yerel_ad_a_guests_own_pad_opens_confirms_and_cancels) {
  YRig r("ya-pad");
  const PadInfo first = YRig::pad(10, "Xbox Wireless Controller"), second = YRig::pad(11, "DualSense");
  r.plug(first);
  r.plug(second);
  r.m->apply(nav_action(AppState::Party));
  r.press(first, "y");   // P1's Y: nothing
  CHECK(!r.m->snapshot().guest_entry.open);
  r.press(second, "a");   // joins
  r.press(second, "x");   // a guest's other buttons do nothing on the board
  CHECK_EQ(r.m->snapshot().party.count, 2);
  CHECK(!r.m->snapshot().guest_entry.open);
  r.press(second, "y");
  UiFrameInput in = r.m->snapshot();
  CHECK(in.guest_entry.open && in.guest_entry.by_pad && in.guest_entry.seat == 1);
  const uint32_t serial = in.guest_entry.confirm_serial;
  r.press(first, "a");   // another pad does not answer the sheet
  CHECK_EQ(r.m->snapshot().guest_entry.confirm_serial, serial);
  r.press(second, "a");   // the guest's A: the sheet answers with its text
  in = r.m->snapshot();
  CHECK(in.guest_entry.open && in.guest_entry.confirm_serial == serial + 1);
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Ece"));
  CHECK(!r.m->snapshot().guest_entry.open);
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Ece"));
  // B cancels and keeps the name
  r.press(second, "y");
  CHECK(r.m->snapshot().guest_entry.open);
  r.press(second, "b");
  CHECK(!r.m->snapshot().guest_entry.open);
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Ece"));
  // the pad goes away under an open sheet: it closes (the seat is gone)
  r.press(second, "y");
  CHECK(r.m->snapshot().guest_entry.open);
  r.unplug(second);
  r.tick();
  CHECK(!r.m->snapshot().guest_entry.open);
  // the screen leaves under an open sheet: it closes
  r.plug(second);
  r.press(second, "a");
  r.press(second, "y");
  CHECK(r.m->snapshot().guest_entry.open);
  r.m->apply(nav_action(AppState::Home));
  r.tick();
  CHECK(!r.m->snapshot().guest_entry.open);
}

// [3.7 M-PARTI REV-YA-4] while a name sheet is open (opened by the pencil or by a guest's Y) no pad joins, leaves or opens a second
// sheet: on the Parti board and in the room
TEST(yerel_ad_no_pad_joins_or_leaves_while_a_name_sheet_is_open) {
  YRig r("ya-sheet-pads");
  const PadInfo first = YRig::pad(10, "A"), second = YRig::pad(11, "B"), third = YRig::pad(12, "C"), fourth = YRig::pad(13, "D");
  r.plug(first);
  r.plug(second);
  r.plug(third);
  r.plug(fourth);
  r.m->apply(nav_action(AppState::Party));
  r.press(second);   // joins: P2
  r.press(third);    // joins: P3
  CHECK_EQ(r.m->snapshot().party.count, 3);
  // the pencil (no pad) on P3's card: an empty pad does not join behind it, another guest's Y opens nothing
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 2));
  CHECK(r.m->snapshot().guest_entry.open && !r.m->snapshot().guest_entry.by_pad && r.m->snapshot().guest_entry.seat == 2);
  r.press(fourth);
  CHECK_EQ(r.m->snapshot().party.count, 3);
  r.press(second, "y");
  CHECK(!r.m->snapshot().guest_entry.by_pad && r.m->snapshot().guest_entry.seat == 2);
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Ece"));
  CHECK(!r.m->snapshot().guest_entry.open);
  CHECK_EQ(r.m->snapshot().party.slots[2].name, std::string("Ece"));
  r.press(fourth);   // the sheet is closed: the empty pad joins as before
  CHECK_EQ(r.m->snapshot().party.count, 4);
  // an earlier guest's pad is unplugged under P3's own sheet: the sheet closes (it would otherwise edit P4, who moved to P3's seat)
  r.press(third, "y");
  CHECK(r.m->snapshot().guest_entry.open && r.m->snapshot().guest_entry.seat == 2);
  r.unplug(second);
  r.tick();
  CHECK_EQ(r.m->snapshot().party.count, 3);
  CHECK(!r.m->snapshot().guest_entry.open);
  r.plug(second);

  // in the room: P3's own Y opens its sheet; P2's "back" does not take P2 out under it (P3's sheet would move to another seat)
  YRig q("ya-sheet-room");
  q.plug(first);
  q.plug(second);
  q.plug(third);
  q.plug(fourth);
  q.join_as_guest();
  q.press(second);
  q.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  q.room_changed();
  q.tick_s(1.5);
  q.press(third);
  q.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}, {3, "Oyuncu 3", false, 1}});
  q.room_changed();
  q.tick_s(1.5);
  const size_t calls = q.lobby.local_calls.size();
  CHECK_EQ(calls, static_cast<size_t>(2));
  q.press(third, "y");
  CHECK(q.m->snapshot().guest_entry.open && q.m->snapshot().guest_entry.seat == 2);
  q.press(second, "back");
  q.press(fourth);
  CHECK_EQ(q.lobby.local_calls.size(), calls);   // nothing went out: no leave, no join
  CHECK(q.m->snapshot().guest_entry.open && q.m->snapshot().guest_entry.seat == 2);
  q.press(third, "b");
  CHECK(!q.m->snapshot().guest_entry.open);
  q.press(second, "back");   // the sheet is closed: "back" takes P2 out as before
  CHECK_EQ(q.lobby.local_calls.size(), calls + 1);
}

// [3.7 X-KONSOL H-031] on a console the guest's own confirm button asks for the system keyboard (it used to close the sheet at once: the
// guest could never type its own name); start confirms the name as it stands, cancel closes, another pad does neither
TEST(yerel_ad_a_consoles_guest_types_with_its_own_pad) {
  for (const Os os : {Os::Switch, Os::Ps4}) {
    YRig r(os == Os::Switch ? "ya-type-sw" : "ya-type-ps4", os, true, true);
    std::vector<PadInfo> pads;
    for (int i = 0; i < 8; ++i) pads.push_back(YRig::pad(10 + i, "Pad"));
    for (const PadInfo& p : pads) r.plug(p);
    r.m->apply(nav_action(AppState::Party));
    for (int i = 1; i < 8; ++i) r.press(pads[size_t(i)], "a");   // seven guests join
    CHECK_EQ(r.m->snapshot().party.count, 8);
    CHECK(r.m->snapshot().platform.text_entry);
    for (int i = 1; i < 8; ++i) {   // pads 2..8, each its own sheet
      const PadInfo& own = pads[size_t(i)];
      r.press(own, "y");
      UiFrameInput in = r.m->snapshot();
      CHECK(in.guest_entry.open && in.guest_entry.by_pad && in.guest_entry.seat == i);
      const uint32_t type0 = in.guest_entry.type_serial, ok0 = in.guest_entry.confirm_serial;
      r.press(pads[0], "a");   // player 1's pad is the menus' (it drives the sheet's buttons), not the guest's
      CHECK_EQ(r.m->snapshot().guest_entry.type_serial, type0);
      r.press(own, "a");
      in = r.m->snapshot();
      CHECK(in.guest_entry.open && in.guest_entry.type_serial == type0 + 1 && in.guest_entry.confirm_serial == ok0);
      const std::string name = "Konuk" + std::to_string(i);
      r.m->apply(make_action(UiActionKind::GuestNameCommit, name));   // the keyboard's OK
      CHECK(!r.m->snapshot().guest_entry.open);
      CHECK_EQ(r.m->snapshot().party.slots[size_t(i)].name, name);
    }
    r.press(pads[3], "y");
    const uint32_t ok0 = r.m->snapshot().guest_entry.confirm_serial;
    r.press(pads[3], "start");
    CHECK_EQ(r.m->snapshot().guest_entry.confirm_serial, ok0 + 1);
    r.press(pads[3], "b");
    CHECK(!r.m->snapshot().guest_entry.open);
  }
}

TEST(yerel_ad_the_ps4_has_no_text_entry_and_offers_no_rename) {
  YRig r("ya-ps4", Os::Ps4);
  party_with_guests(r, 1);
  UiFrameInput in = r.m->snapshot();
  CHECK(!in.platform.text_entry);
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 1));
  CHECK(!r.m->snapshot().guest_entry.open);
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Oyuncu 2"));
  YRig d("ya-mac");
  CHECK(d.m->snapshot().platform.text_entry);
}

TEST(yerel_ad_the_game_gets_the_ascii_name_and_the_default_is_unchanged) {
  YRig r("ya-input");
  const PadInfo first = YRig::pad(10, "Xbox Wireless Controller");
  r.plug(first);
  party_with_guests(r, 2);
  rename(r, 1, "\xC3\x87" "a\xC4\x9F" "lar \xC5\x9E" "ahin");   // "Çağlar Şahin" -> 10 chars "Çağlar Şah"
  r.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Party);
  if (!q.start_session) return;
  json::Value doc;
  CHECK(json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), doc));
  CHECK_EQ(doc["players"].size(), static_cast<size_t>(3));
  CHECK_EQ(doc["players"].items()[0]["name"].as_string(), std::string("Ayse"));   // player 1: as before
  CHECK_EQ(doc["players"].items()[1]["name"].as_string(), std::string("Caglar Sah"));   // the game's ASCII form, 10 bytes, no Turkish letters
  CHECK_EQ(doc["players"].items()[2]["name"].as_string(), std::string("Oyuncu 3"));   // not renamed: byte for byte as before
  CHECK_EQ(runner_name("\xC3\x87" "a\xC4\x9F" "lar \xC5\x9E" "ahin", 1), std::string("Caglar Sah"));
}

TEST(yerel_ad_in_a_room_the_new_name_goes_out_as_the_full_list_and_a_refusal_gives_it_back) {
  YRig r("ya-room");
  const PadInfo first = YRig::pad(10, "A"), second = YRig::pad(11, "B"), third = YRig::pad(12, "C");
  r.plug(first);
  r.plug(second);
  r.plug(third);
  r.join_as_guest();
  r.press(second);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.press(third);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}, {3, "Oyuncu 3", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(2));
  const size_t before = r.lobby.local_calls.size();
  // the pencil on the card of lobby slot 3 (the device's second guest = party index 2)
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 1, 3));
  UiFrameInput in = r.m->snapshot();
  CHECK(in.guest_entry.open && in.guest_entry.room && in.guest_entry.seat == 2);
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "G\xC3\xB6k\xC3\xA7" "e"));
  CHECK_EQ(r.lobby.local_calls.size(), before + 1);
  if (r.lobby.local_calls.size() == before + 1) {
    const auto& list = r.lobby.local_calls.back();
    CHECK_EQ(list.size(), static_cast<size_t>(2));   // the full list every time
    if (list.size() == 2) {
      CHECK_EQ(list[0].name, std::string());   // [3.7 M-PARTI2 S2-2] unnamed: "" (the server numbers it by its seat)
      CHECK_EQ(list[1].name, std::string("G\xC3\xB6k\xC3\xA7" "e"));
    }
  }
  CHECK(r.m->snapshot().room.local_edit_busy);
  // the server says no: the old name comes back and the file is as before
  r.lobby.push(LobbyEvent::Kind::Failed, "party", "Odada yeterli yer yok.");
  r.tick();
  CHECK(r.m->settings().guest_names.empty() || r.m->settings().guest_names[1].empty());
  CHECK(settings_text(r).find("guest_names") == std::string::npos);
  // a rename that the server takes: the room shows it, the busy mark ends
  r.tick_s(1.5);
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 1, 3));
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Ece"));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}, {3, "Ece", false, 1}});
  r.room_changed();
  CHECK_EQ(r.m->snapshot().room.members[3].name, std::string("Ece"));
  CHECK(!r.m->snapshot().room.local_edit_busy);
  CHECK_EQ(r.m->settings().guest_names[1], std::string("Ece"));
  // the guest's own pad opens the sheet in the room too (Y), and "back" still takes the guest out
  r.press(third, "y");
  CHECK(r.m->snapshot().guest_entry.open && r.m->snapshot().guest_entry.by_pad && r.m->snapshot().guest_entry.seat == 2);
  r.press(third, "b");
  CHECK(!r.m->snapshot().guest_entry.open);
  CHECK_EQ(r.lobby.local_calls.size(), before + 2);   // B cancelled: nothing went out
}

TEST(yerel_ad_no_rename_while_a_match_runs_and_the_start_waits_for_the_name) {
  YRig r("ya-match");
  const PadInfo first = YRig::pad(10, "A"), second = YRig::pad(11, "B");
  r.plug(first);
  r.plug(second);
  r.join_as_guest();
  r.press(second);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 2", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  const size_t calls = r.lobby.local_calls.size();
  // the match runs: no sheet, no change, nothing sent (the emulated state is never touched; a name applies from the next match)
  r.lobby.snap->room.in_game = true;
  r.m->post_command("guest_name 2 Ece");
  r.tick();
  CHECK_EQ(r.lobby.local_calls.size(), calls);
  CHECK(r.m->settings().guest_names.empty() || r.m->settings().guest_names[1].empty());
  r.press(second, "y");
  CHECK(!r.m->snapshot().guest_entry.open);   // not even the sheet while the room's match runs
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Ece"));
  CHECK_EQ(r.lobby.local_calls.size(), calls);
  r.lobby.snap->room.in_game = false;
  // while the rename job is under way the host cannot start (a start would carry the old name)
  YRig h("ya-start");
  const PadInfo p1 = YRig::pad(10, "A"), p2 = YRig::pad(11, "B");
  h.plug(p1);
  h.plug(p2);
  h.m->apply(nav_action(AppState::Lan));
  h.lobby.seat(0, {{0, "Ayşe", true, -1}, {1, "Mert", false, -1}});
  h.lobby.push(LobbyEvent::Kind::Joined, "host");
  h.tick();
  h.press(p2);
  h.lobby.seat(0, {{0, "Ayşe", true, -1}, {1, "Mert", false, -1}, {2, "Oyuncu 2", false, 0}});
  h.room_changed();
  h.tick_s(1.5);
  h.lobby.party_busy = true;
  CHECK(!h.m->snapshot().room.start_enabled);
  h.m->apply(make_action(UiActionKind::StartMatch));
  CHECK(!h.has_call("start"));
  h.lobby.party_busy = false;
  CHECK(h.m->snapshot().room.start_enabled);
}

TEST(yerel_ad_a_party_into_a_room_carries_the_chosen_names) {
  YRig r("ya-party-room");
  party_with_guests(r, 2);
  rename(r, 1, "\xC3\x87" "a\xC4\x9F" "lar");   // Çağlar
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  r.lobby.seat(0, {{0, "Ayşe", true, -1}});
  r.lobby.push(LobbyEvent::Kind::Joined, "host");
  r.tick();
  CHECK(r.m->state() == AppState::Room);
  CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  if (r.lobby.local_calls.empty()) return;
  const auto& list = r.lobby.local_calls[0];
  CHECK_EQ(list.size(), static_cast<size_t>(2));
  if (list.size() == 2) {
    CHECK_EQ(list[0].name, std::string("\xC3\x87" "a\xC4\x9F" "lar"));   // the room shows the typed name ...
    CHECK(list[0].game_name.empty());   // ... and the lobby client fills the game's ASCII form (runner_name) before it is sent
    // [3.7 M-PARTI2 S2-2, ruling 306] the guest nobody named goes without a name: every server names it after its room seat
    CHECK_EQ(list[1].name, std::string());
    CHECK(list[1].game_name.empty());
  }
  // the device's own Parti board keeps the local number ("Oyuncu 3"): the state's party_names (the gates' readout) and the board
  const std::string sj = r.m->state_json();
  const size_t pn = sj.find("\"party_names\":[");
  CHECK(pn != std::string::npos && sj.find("\"Oyuncu 3\"]", pn) == sj.find(']', pn) - 10);
  CHECK_EQ(r.m->snapshot().party.slots[2].name, std::string("Oyuncu 3"));
}

// [3.7 M-PARTI2 S2-2] the real lobby service (lobby_client.cpp) keeps an unnamed guest's game name empty (before 3.7 it filled
// runner_name of the name), so the server's own fallback names both the room row and the game's name after the seat
TEST(parti2_the_lobby_service_sends_an_unnamed_guest_without_any_name) {
  struct Cap final : public LobbyClient {
    std::mutex mu;
    std::vector<ClientRequest> reqs;
    LobbyResult request(const std::string&, int, const ClientRequest& q, int) override {
      std::lock_guard<std::mutex> lock(mu);
      reqs.push_back(q);
      LobbyResult r;
      r.ok = true;
      r.response.kind = q.kind == ClientRequest::Kind::CreateRoom ? ServerResponse::Kind::JoinedRoom : ServerResponse::Kind::RoomState;
      r.response.room.room_id = "ODA-1";
      r.response.room.room_name = "Oda";
      LobbyPlayer p;
      p.slot = 0;
      p.name = "Ali";
      p.is_host = true;
      r.response.room.players.push_back(p);
      r.response.player_token = std::string("tok");
      return r;
    }
    std::optional<ClientRequest> last(ClientRequest::Kind k) {
      std::lock_guard<std::mutex> lock(mu);
      for (size_t i = reqs.size(); i-- > 0;)
        if (reqs[i].kind == k) return reqs[i];
      return std::nullopt;
    }
  } client;
  YPlatform plat;
  auto svc = make_lobby_service(client, plat);
  svc->create_room("127.0.0.1:" DEFPORT, "Oda", "Ali");
  for (int i = 0; i < 300 && !svc->snapshot(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(svc->snapshot().has_value());
  svc->set_local_players({LocalPlayerSpec{"", "", std::nullopt}, LocalPlayerSpec{"\xC3\x87" "a\xC4\x9F" "lar", "", std::nullopt}});
  std::optional<ClientRequest> q;
  for (int i = 0; i < 300 && !(q = client.last(ClientRequest::Kind::SetLocalPlayers)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  CHECK(q.has_value());
  if (!q || q->players.size() != 2) return;
  CHECK(q->players[0].name.empty() && q->players[0].game_name.empty());   // the server's "Oyuncu <seat>" for both
  CHECK_EQ(q->players[1].game_name, std::string("Caglar"));                // a typed name: the game's ASCII form, as before
  svc->leave(false);
}

// [3.7 M-PARTI2 YA-2] a guest leaving the Parti board: the guests after it move up a seat and their names go with them; the leaver's
// name waits on the first free seat (its pad joining again gets it back). Before 3.7 the names stayed on the seats.
TEST(parti2_names_follow_the_guests_who_move_up) {
  YRig r("p2-ya2");
  const PadInfo first = YRig::pad(10, "A"), second = YRig::pad(11, "B"), third = YRig::pad(12, "C"), fourth = YRig::pad(13, "D");
  r.plug(first);
  r.plug(second);
  r.plug(third);
  r.plug(fourth);
  r.m->apply(nav_action(AppState::Party));
  r.press(second);
  r.press(third);
  r.press(fourth);
  CHECK_EQ(r.m->snapshot().party.count, 4);
  rename(r, 1, "Ali");
  rename(r, 2, "Bea");
  rename(r, 3, "Can");
  r.unplug(second);   // P2 (Ali) goes: Bea and Can move up, with their names
  r.tick();
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.party.count, 3);
  CHECK_EQ(in.party.slots[1].name, std::string("Bea"));
  CHECK_EQ(in.party.slots[2].name, std::string("Can"));
  r.plug(second);
  r.press(second);   // Ali's pad joins again at the end: its own name
  CHECK_EQ(r.m->snapshot().party.slots[3].name, std::string("Ali"));
  CHECK(settings_text(r).find("Ali") != std::string::npos);   // saved
  // the card's X (PartyRemove) and the automation's party_remove do the same
  r.m->apply(make_action(UiActionKind::PartyRemove, {}, 0, 1));   // Bea
  in = r.m->snapshot();
  CHECK_EQ(in.party.slots[1].name, std::string("Can"));
  CHECK_EQ(in.party.slots[2].name, std::string("Ali"));
  r.m->post_command("party_remove 2");   // Can
  r.tick();
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Ali"));
  // the last guest leaving moves nothing
  YRig q("p2-ya2-last");
  party_with_guests(q, 2);
  rename(q, 1, "Ali");
  rename(q, 2, "Bea");
  q.m->post_command("party_remove 3");
  q.tick();
  CHECK_EQ(q.m->snapshot().party.slots[1].name, std::string("Ali"));
  CHECK(q.m->settings().guest_names.size() >= 2 && q.m->settings().guest_names[1] == "Bea");
}

// [3.7 M-PARTI2 YA-2] in a room: "back" on P2's pad takes it out, the names move up in the new list; the server's no gives the old
// names back together with the old party
TEST(parti2_in_a_room_the_names_move_up_and_a_refusal_gives_them_back) {
  YRig r("p2-ya2-room");
  const PadInfo first = YRig::pad(10, "A"), second = YRig::pad(11, "B"), third = YRig::pad(12, "C");
  r.plug(first);
  r.plug(second);
  r.plug(third);
  r.join_as_guest();
  r.press(second);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 3", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.press(third);
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Oyuncu 3", false, 1}, {3, "Oyuncu 4", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 1, 2));
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Ali"));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Ali", false, 1}, {3, "Oyuncu 4", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 1, 3));
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "Bea"));
  r.lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}, {2, "Ali", false, 1}, {3, "Bea", false, 1}});
  r.room_changed();
  r.tick_s(1.5);
  const size_t before = r.lobby.local_calls.size();
  r.press(second, "back");   // Ali leaves: the list that goes out is [Bea]
  CHECK_EQ(r.lobby.local_calls.size(), before + 1);
  if (r.lobby.local_calls.size() == before + 1) {
    const auto& list = r.lobby.local_calls.back();
    CHECK(list.size() == 1 && list[0].name == "Bea");
  }
  r.lobby.push(LobbyEvent::Kind::Failed, "party", "Odada yeterli yer yok.");   // the server says no: party and names as before
  r.tick();
  CHECK_EQ(r.m->snapshot().party.count, 3);
  CHECK(r.m->settings().guest_names.size() >= 2 && r.m->settings().guest_names[0] == "Ali" && r.m->settings().guest_names[1] == "Bea");
}

// [3.5 PS4-KLAVYE] the PS4 with its system keyboard (AppConfig::ps4_text_entry, set by ps4/src/main_ps4.cpp when libSceImeDialog
// loaded): text entry, the pencil and the guest's own Y like every other platform, and the same rules give the same names
TEST(ps4_klavye_with_the_system_keyboard_the_ps4_renames_like_the_others) {
  YRig r("pk-ps4", Os::Ps4);
  r.cfg.ps4_text_entry = true;
  r.open();
  const PadInfo first = YRig::pad(0, "PS4 DualShock 4 (Octoblast provisional)"), second = YRig::pad(1, "PS4 DualShock 4 (Octoblast provisional)");
  r.plug(first);
  r.plug(second);
  r.m->apply(nav_action(AppState::Party));
  UiFrameInput in = r.m->snapshot();
  CHECK(in.platform.text_entry);
  CHECK(!in.platform.clipboard);   // only the keyboard changes: no clipboard on the PS4
  // the guest joins with its own pad, opens its sheet with its Y and the typed name commits (the keyboard's Enter)
  r.press(second, "a");
  r.press(second, "y");
  in = r.m->snapshot();
  CHECK(in.guest_entry.open && in.guest_entry.by_pad && in.guest_entry.seat == 1);
  r.m->apply(make_action(UiActionKind::GuestNameCommit, "\xC3\x87" "a\xC4\x9F" "lar \xC5\x9E" "ahin"));   // "Çağlar Şahin"
  CHECK(!r.m->snapshot().guest_entry.open);
  CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("\xC3\x87" "a\xC4\x9F" "lar \xC5\x9E" "ah"));   // 10 characters
  // the guest's B cancels, as everywhere
  r.press(second, "y");
  CHECK(r.m->snapshot().guest_entry.open);
  r.press(second, "b");
  CHECK(!r.m->snapshot().guest_entry.open);
  // the same name on a Mac gives the same display name and the same game name (ruling 133: one name on every station)
  YRig d("pk-mac");
  party_with_guests(d, 1);
  rename(d, 1, "\xC3\x87" "a\xC4\x9F" "lar \xC5\x9E" "ahin");
  CHECK_EQ(d.m->snapshot().party.slots[1].name, r.m->snapshot().party.slots[1].name);
  r.m->apply(make_action(UiActionKind::PartyStart));
  d.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests qp = r.m->take_requests(), qm = d.m->take_requests();
  CHECK(qp.start_session && qm.start_session);
  if (!qp.start_session || !qm.start_session) return;
  json::Value jp, jm;
  CHECK(json::parse(test::read_file(fs::u8path(qp.start_session->input_config_path)), jp));
  CHECK(json::parse(test::read_file(fs::u8path(qm.start_session->input_config_path)), jm));
  CHECK_EQ(jp["players"].items()[1]["name"].as_string(), std::string("Caglar Sah"));
  CHECK_EQ(jp["players"].items()[1]["name"].as_string(), jm["players"].items()[1]["name"].as_string());
  CHECK_EQ(jp["players"].items()[0]["name"].as_string(), jm["players"].items()[0]["name"].as_string());   // player 1 "Ayşe" -> "Ayse"
}

TEST(ps4_klavye_without_the_system_keyboard_the_ps4_stays_as_before) {
  YRig r("pk-ps4-off", Os::Ps4);   // ps4_text_entry false: the module did not load
  party_with_guests(r, 1);
  CHECK(!r.m->snapshot().platform.text_entry);
  r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 1));
  CHECK(!r.m->snapshot().guest_entry.open);
  YRig s("pk-switch", Os::Switch);   // other platforms ignore the knob
  s.cfg.ps4_text_entry = false;
  s.open();
  CHECK(s.m->snapshot().platform.text_entry);
}
