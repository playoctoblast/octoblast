// app20/tests/app_tests/test_party_mob.cpp -- [PARTY-MOB] Parti Modu and Tek Oyunculu on phones and tablets (owner rulings 173, 175, s63):
// the entries are open on Android; a PHONE (window's shorter side < 600 dp) plays ONE local player (no join, no second local
// player in a room, "Odaya katıl" carries just P1); on a TABLET the first pad is P1 too ([3.7 Q-TABLETKOL] ruling 450; ruling 175 had touch there),
// the next ones join on a press, and touch is P1 by choice; P1's pad.match names the touch controller. Offline against mock services (as test_b11_room_local.cpp);
// desktop behaviour is pinned next to it (the first pad is P1's, as before).
#include <algorithm>

#include "app/app_api.h"
#include "app/json.h"
#include "test_main.h"
#include "test_util.h"
#include "ui/ui_input.h"

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
#define DEFPORT "26700"
#else
#define DEFPORT "26790"
#endif

using namespace blt2;
using namespace blt2::app;
namespace fs = std::filesystem;

namespace {

class PmPlatform final : public PlatformServices {
 public:
  double t = 100.0;
  Os os_ = Os::Android;
  Os os() const override { return os_; }
  double now_s() const override { return t; }
  std::string local_ip() const override { return "10.0.0.83"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
};

class PmLobby final : public LobbyService {
 public:
  std::vector<std::string> calls;
  std::vector<std::vector<LocalPlayerSpec>> local_calls;
  std::optional<LobbySnapshot> snap;
  std::vector<LobbyEvent> pending;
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
  bool busy(const std::string&) const override { return false; }
  std::optional<LobbySnapshot> snapshot() const override { return snap; }
  std::vector<LobbyEvent> take_events() override {
    std::vector<LobbyEvent> out;
    out.swap(pending);
    return out;
  }
  void seat(int my_slot, std::vector<std::tuple<int, std::string, bool, int>> players) {
    LobbySnapshot s;
    s.in_session = true;
    s.server_addr = "127.0.0.1:" DEFPORT;
    s.room_id = "ODA-7";
    s.slot = my_slot;
    s.token = "tok";
    s.room.room_id = "ODA-7";
    s.room.room_name = "Oda";
    s.room.max_players = 8;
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
  void push(LobbyEvent::Kind k, const std::string& job = "") {
    LobbyEvent e;
    e.kind = k;
    e.job = job;
    e.server_addr = "127.0.0.1:" DEFPORT;
    pending.push_back(e);
  }
};

class PmLan final : public LanDiscovery {
 public:
  ProbeSnapshot snap;
  void start(const std::string&, int) override {}
  void set_enabled(bool) override {}
  void wake() override {}
  ProbeSnapshot snapshot() const override { return snap; }
  void stop() override {}
};

struct PmRig {
  test::Scratch dir;
  PmPlatform plat;
  PmLobby lobby;
  PmLan lan;
  std::unique_ptr<AppMachine> m;
  // `tablet` is what the host reports (ui::mobile_class: shorter side >= 600 dp); `touch_mode` 0 Otomatik, 1 Hep açık, 2 Kapalı
  explicit PmRig(const std::string& name, Os os = Os::Android, bool tablet = false, int touch_mode = 0) : dir(name) {
    plat.os_ = os;
    std::map<std::string, std::string> env;
    env["BLT2_CONFIG_DIR"] = (dir.dir / "data").u8string();
    AppConfig cfg;
    cfg.v3_setup = false;
    cfg.os = os;
    cfg.rom_path = "/rom/game.nds";
    cfg.env = test::env_of(env);
    AppServices svc;
    svc.platform = &plat;
    svc.lobby = &lobby;
    svc.lan = &lan;
    m = std::make_unique<AppMachine>(cfg, svc);
    m->apply(make_action(UiActionKind::SetPlayerName, "Ayşe"));
    m->set_size_class(tablet);
    m->apply(make_action(UiActionKind::SetTouchMode, {}, touch_mode));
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
  void join_as_guest() {
    m->apply(nav_action(AppState::Lan));
    lobby.seat(1, {{0, "Mert", true, -1}, {1, "Ayşe", false, -1}});
    lobby.push(LobbyEvent::Kind::Joined, "join");
    tick();
  }
  int party_count() { return m->snapshot().party.count; }
  bool refused() {
    bool r = false;
    for (const auto& e : m->take_events())
      if (e.event == "local_play_refused") r = true;
    return r;
  }
  // the launch's input config document after "PartyStart"
  bool start_config(json::Value* doc, int* players) {
    m->apply(make_action(UiActionKind::PartyStart));
    const AppRequests q = m->take_requests();
    if (!q.start_session || q.start_session->kind != session::SessionKind::Party) return false;
    *players = q.start_session->party_players;
    return json::parse(test::read_file(fs::u8path(q.start_session->input_config_path)), *doc);
  }
};

}  // namespace

TEST(party_mob_the_touch_pad_name_is_one_text) {
  CHECK_EQ(std::string(kTouchPadDeviceName), std::string("Octoblast touch controller"));
}

TEST(party_mob_phone_party_is_one_local_player) {
  PmRig r("pm-phone");   // never told its size class: a phone (the safe side)
  const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense");
  r.m->apply(nav_action(AppState::Party));
  CHECK(r.m->state() == AppState::Party);
  CHECK(r.m->snapshot().platform.can_local_play && r.m->snapshot().platform.online_party);
  r.plug(a);
  r.plug(b);
  r.press(a);
  r.press(b);   // no join prompt on a phone: a pad press adds nobody
  CHECK_EQ(r.party_count(), 1);
  r.m->apply(make_action(UiActionKind::PartyAdd));   // nor does the action (a stale tap)
  CHECK(r.refused());
  r.m->post_command("party_add Test pad");   // nor the automation verb
  r.tick();
  CHECK_EQ(r.party_count(), 1);
  CHECK(r.refused());
  // BAŞLAT with one player = a single-player match (the desktop rule), save in the app's own storage by the same call as before
  r.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single);
}

TEST(party_mob_phone_single_player_starts_from_the_home_verbs) {
  PmRig r("pm-single");
  r.m->post_command("single");
  r.tick();
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single);
  CHECK(!r.refused());
}

TEST(party_mob_phone_party_to_room_carries_only_p1) {
  PmRig r("pm-phone-room");
  r.m->apply(nav_action(AppState::Party));
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));   // "Odaya katıl / Oda kur" -> LAN'da Oyna
  CHECK(r.m->state() == AppState::Lan);
  CHECK(!r.m->snapshot().party_room.active);   // nobody to carry: a plain room entry
  r.m->apply(make_action(UiActionKind::Back));
  CHECK(r.m->state() == AppState::Party);      // Geri returns to the board
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 1));   // İnternetten Oyna
  CHECK(r.m->state() == AppState::Internet);
}

TEST(party_mob_phone_room_has_no_second_local_player) {
  PmRig r("pm-phone-roompads");
  const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense");
  r.plug(a);
  r.plug(b);
  r.join_as_guest();
  CHECK(r.m->state() == AppState::Room);
  CHECK(!r.m->snapshot().room.local_add_hint);   // no "press a button" invitation on a phone
  r.press(a);
  r.press(b);
  r.m->post_command("party_add Test pad");
  r.tick();
  CHECK(r.lobby.local_calls.empty());   // nothing went to the server
  CHECK_EQ(r.party_count(), 1);
}

TEST(party_mob_tablet_party_pads_join_per_touch_mode) {
  const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense"), c = PmRig::pad(12, "Switch Pro");
  // Hep açık: touch is P1 whatever pads there are; every pad (the first too) joins on a button press, P2, P3, P4
  // ([3.7 Q-TABLETKOL] ruling 450: Otomatik was here too; it is in tablet_* below)
  for (int mode : {1}) {
    PmRig r("pm-tablet-m" + std::to_string(mode), Os::Android, true, mode);
    r.m->apply(nav_action(AppState::Party));
    r.plug(a);
    r.plug(b);
    r.plug(c);
    UiFrameInput in = r.m->snapshot();
    CHECK_EQ(in.party.count, 1);
    CHECK(in.party.slots[0].device == DeviceKind::None);   // P1 is not a pad (the board says "Dokunmatik")
    r.press(a);
    CHECK_EQ(r.party_count(), 2);   // the first pad is P2's, not P1's
    r.press(a);                     // pressing again changes nothing
    r.press(b);
    r.press(c);
    in = r.m->snapshot();
    CHECK_EQ(in.party.count, 4);
    CHECK_EQ(in.party.slots[1].device_name, std::string("Xbox Wireless Controller"));
    CHECK_EQ(in.party.slots[3].device_name, std::string("Switch Pro"));
    json::Value doc;
    int n = 0;
    CHECK(r.start_config(&doc, &n));
    CHECK_EQ(n, 4);
    if (doc["players"].size() != 4) continue;
    const auto& pl = doc["players"].items();
    // P1: the touch controller by NAME, its buttons by label (bomb = SDL A = DS A), the stick as the D-pad
    CHECK_EQ(pl[0]["pad"]["match"]["name"].as_string(), std::string("Octoblast touch controller"));
    CHECK_EQ(pl[0]["pad"]["match"]["path"].as_string(), std::string(""));
    CHECK_EQ(pl[0]["pad"]["buttons"]["A"].as_string(), std::string("a"));
    CHECK_EQ(pl[0]["pad"]["buttons"]["B"].as_string(), std::string("b"));
    CHECK_EQ(pl[0]["pad"]["movement"].as_string(), std::string("dpad"));
    // the guests: their own pads, in the order they pressed
    CHECK_EQ(pl[1]["pad"]["match"]["path"].as_string(), std::string("/dev/p10"));
    CHECK_EQ(pl[2]["pad"]["match"]["path"].as_string(), std::string("/dev/p11"));
    CHECK_EQ(pl[3]["pad"]["match"]["path"].as_string(), std::string("/dev/p12"));
  }
  // Kapalı: no touch controller; the first pad is P1 (the desktop rule), the others join on a press
  PmRig k("pm-tablet-off", Os::Android, true, 2);
  k.m->apply(nav_action(AppState::Party));
  k.plug(a);
  k.plug(b);
  UiFrameInput in = k.m->snapshot();
  CHECK(in.party.slots[0].device == DeviceKind::KeyboardAndPad && in.party.slots[0].pad_number == 1);
  k.press(a);
  CHECK_EQ(k.party_count(), 1);   // P1's own pad
  k.press(b);
  CHECK_EQ(k.party_count(), 2);
  json::Value doc;
  int n = 0;
  CHECK(k.start_config(&doc, &n));
  if (doc["players"].size() == 2) {
    CHECK_EQ(doc["players"].items()[0]["pad"]["match"]["path"].as_string(), std::string("/dev/p10"));
    CHECK_EQ(doc["players"].items()[1]["pad"]["match"]["path"].as_string(), std::string("/dev/p11"));
  }
}

TEST(party_mob_tablet_party_without_pads_is_single_by_touch) {
  PmRig r("pm-tablet-nopad", Os::Android, true, 0);
  r.m->apply(nav_action(AppState::Party));
  CHECK_EQ(r.party_count(), 1);
  r.m->apply(make_action(UiActionKind::PartyStart));
  const AppRequests q = r.m->take_requests();
  CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single);
}

TEST(party_mob_tablet_room_local_players_follow_the_same_rule) {
  const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense");
  {   // Otomatik, a plain room: a pad is P1 (the touch controller is gone), the second pad joins (as on a desktop)
    PmRig r("pm-tablet-room-auto", Os::Android, true, 0);
    r.plug(a);
    r.plug(b);
    r.join_as_guest();
    r.press(a);
    CHECK(r.lobby.local_calls.empty());
    r.press(b);
    CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  }
  {   // Hep açık: touch is P1, so the first pad joins at once (s63: the in-room arrangement opens on a tablet)
    PmRig r("pm-tablet-room-always", Os::Android, true, 1);
    r.plug(a);
    r.join_as_guest();
    CHECK(r.m->snapshot().room.local_add_hint);
    r.press(a);
    CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
  }
}

TEST(party_mob_tablet_party_to_room_carries_the_pad_players) {
  PmRig r("pm-tablet-room", Os::Android, true, 0);
  const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense");
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.plug(b);
  r.press(a);   // [3.7 Q-TABLETKOL] ruling 450: P1's own pad (it was P2's)
  r.press(b);
  CHECK_EQ(r.party_count(), 2);
  r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
  CHECK(r.m->state() == AppState::Lan);
  CHECK(r.m->snapshot().party_room.active);
  CHECK_EQ(r.m->snapshot().party_room.local_players, 1);
  CHECK(!r.m->snapshot().input.touch_p1);   // the room keeps the board's rule: the pad is P1
}

TEST(party_mob_a_window_that_turns_phone_sized_keeps_one_player) {
  PmRig r("pm-resize", Os::Android, true, 0);
  const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense");
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.plug(b);
  r.press(b);   // [3.7 Q-TABLETKOL] the second pad joins (ruling 450; it was the first)
  CHECK_EQ(r.party_count(), 2);
  r.m->set_size_class(false);   // split screen / a folded device
  CHECK_EQ(r.party_count(), 1);
  r.press(b);
  CHECK_EQ(r.party_count(), 1);
  r.m->set_size_class(true);
  r.press(b);
  CHECK_EQ(r.party_count(), 2);
}

TEST(party_mob_desktop_is_unchanged_first_pad_is_p1_and_nothing_is_limited) {
  for (Os os : {Os::MacOs, Os::Windows, Os::Linux}) {
    PmRig r("pm-desktop", os, false, 1);   // even a "Hep açık" saved on a desktop and a "phone" size class change nothing there
    const PadInfo a = PmRig::pad(10, "Xbox Wireless Controller"), b = PmRig::pad(11, "DualSense");
    r.m->apply(nav_action(AppState::Party));
    r.plug(a);
    r.plug(b);
    r.press(a);
    CHECK_EQ(r.party_count(), 1);   // the first pad is P1's
    r.press(b);
    CHECK_EQ(r.party_count(), 2);
    r.m->post_command("party_add Test pad");
    r.tick();
    CHECK_EQ(r.party_count(), 3);
    const UiFrameInput in = r.m->snapshot();
    CHECK(in.party.slots[0].device == DeviceKind::KeyboardAndPad && in.party.slots[0].pad_number == 1);
    json::Value doc;
    int n = 0;
    CHECK(r.start_config(&doc, &n));
    if (doc["players"].size() == 3) {
      CHECK_EQ(doc["players"].items()[0]["pad"]["match"]["path"].as_string(), std::string("/dev/p10"));
      CHECK_EQ(doc["players"].items()[0]["pad"]["buttons"]["A"].as_string(), std::string("b"));   // the positional default, not the touch map
    }
    CHECK(r.m->snapshot().party.count == 3);
  }
}

// [3.7 Q-KOL] H-474: two pads of one make, the one connected second joins first. The host's press carries the pad's id and name only (host_loop.cpp raw_of)
TEST(party_mob_two_pads_of_one_make_keep_their_players) {
  for (Os os : {Os::IOS, Os::Android, Os::MacOs}) {
    const bool phone = is_mobile_os(os);
    PmRig r("pm-twins-" + std::to_string(int(os)), os, phone, 0);
    r.m->apply(nav_action(AppState::Party));
    std::vector<PadInfo> pads;
    for (int id : {9, 10, 11}) {   // the first pad is P1's ([3.7 Q-TABLETKOL] ruling 450: on a tablet too)
      PadInfo p = PmRig::pad(id, "DualSense");
      p.guid = "g";
      if (phone) p.path.clear();   // SDL has no path there
      r.plug(p);
      pads.push_back(p);
    }
    auto press = [&](int id) {
      PadInfo p;
      p.id = id, p.name = "DualSense";
      r.press(p);
    };
    press(11);
    press(10);
    json::Value doc;
    int n = 0;
    CHECK(r.start_config(&doc, &n));
    CHECK_EQ(doc["players"].size(), static_cast<size_t>(3));
    if (doc["players"].size() != 3) continue;
    const auto& p2 = doc["players"].items()[1]["pad"]["match"];
    const auto& p3 = doc["players"].items()[2]["pad"]["match"];
    if (phone) {
      CHECK_EQ(p2["index"].as_int(99), int64_t(2));
      CHECK_EQ(p3["index"].as_int(99), int64_t(1));
      CHECK_EQ(p2["guid"].as_string() + p2["name"].as_string(), std::string(""));
    } else {
      CHECK_EQ(p2["path"].as_string(), std::string("/dev/p11"));
      CHECK_EQ(p3["path"].as_string(), std::string("/dev/p10"));
      CHECK(!p2.has("index"));
    }
  }
}

// ---- [3.7 Q-TABLETKOL] ruling 450 (24 Dec 2026): on a tablet the first controller is player 1; a second one joins with a button press; touch next to a
// controller by a tap on the add card. docs/v37/Q-TABLETKOL.md

// The owner's case (H-489): an iPad, one Razer Kishi, the Parti board. Its presses move player 1's menu; they add nobody, and BAŞLAT is a match alone.
TEST(tablet_the_only_pad_is_player_1_on_the_board) {
  for (Os os : {Os::IOS, Os::Android}) {
    PmRig r("tk-kishi-" + std::to_string(int(os)), os, true, 0);
    const PadInfo kishi = PmRig::pad(10, "Razer Kishi");
    r.m->apply(nav_action(AppState::Party));
    r.plug(kishi);
    CHECK_EQ(r.party_count(), 1);   // connecting adds nobody
    r.press(kishi, "dpdown");
    r.press(kishi, "a");
    r.press(kishi, "b");
    CHECK_EQ(r.party_count(), 1);   // nor does a press
    CHECK_EQ(r.m->snapshot().party.slots[0].device_name, std::string("Razer Kishi"));
    CHECK_EQ(r.m->snapshot().party.slots[0].pad_number, 1);
    r.m->apply(make_action(UiActionKind::PartyStart));
    const AppRequests q = r.m->take_requests();
    CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single);
  }
}

namespace {
int players(PmRig& r) { return r.party_count(); }
bool touch_p1(PmRig& r) { return r.m->touch_holds_p1(); }
void unplug(PmRig& r, const PadInfo& p) {
  RawInput e;
  e.kind = RawInput::Kind::PadRemoved;
  e.pad.id = p.id;
  r.m->on_raw_input(e);
}
PadInfo gpad(int id, const char* name, const char* guid) {   // as SDL gives a pad on a phone or tablet: no path
  PadInfo p;
  p.id = id;
  p.name = name;
  p.guid = guid;
  return p;
}
}  // namespace

TEST(tablet_a_second_pad_joins_and_the_first_stays_player_1) {
  PmRig r("tk-two", Os::IOS, true, 0);
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb"), c = gpad(12, "Switch Pro", "gc");
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.plug(b);
  CHECK(r.m->snapshot().party.join == PartyJoin::Press);
  r.press(b);
  CHECK_EQ(r.party_count(), 2);
  CHECK_EQ(r.m->p1_pad_id(), 10);
  CHECK(!touch_p1(r));
  r.plug(c);
  r.m->apply(make_action(UiActionKind::PartyAdd));   // a tap where a pad waits: that pad joins
  CHECK_EQ(r.party_count(), 3);
  CHECK_EQ(r.m->snapshot().party.slots[2].device_name, std::string("Switch Pro"));
  CHECK_EQ(r.m->p1_pad_id(), 10);
  json::Value doc;
  int n = 0;
  CHECK(r.start_config(&doc, &n));
  CHECK_EQ(n, 3);
  const auto& pl = doc["players"].items();
  CHECK_EQ(pl[0]["pad"]["match"]["guid"].as_string(), std::string("ga"));
  CHECK_EQ(pl[0]["pad"]["match"]["name"].as_string(), std::string(kTouchPadDeviceName));   // its second choice, when the pad leaves
  CHECK_EQ(pl[0]["pad"]["buttons"]["A"].as_string(), std::string("b"));                   // a pad's map, not the touch controller's
  CHECK_EQ(pl[1]["pad"]["match"]["guid"].as_string(), std::string("gb"));
  CHECK_EQ(pl[2]["pad"]["match"]["guid"].as_string(), std::string("gc"));
}

TEST(tablet_a_tap_on_the_card_gives_touch_player_1) {
  PmRig r("tk-tap", Os::IOS, true, 0);
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
  r.m->apply(nav_action(AppState::Party));
  CHECK(r.m->snapshot().party.join == PartyJoin::None);   // no pad: nobody to add
  r.m->apply(make_action(UiActionKind::PartyAdd));
  CHECK_EQ(r.party_count(), 1);
  r.plug(a);
  CHECK(r.m->snapshot().party.join == PartyJoin::Touch);
  r.m->apply(make_action(UiActionKind::PartyAdd));
  UiFrameInput in = r.m->snapshot();
  CHECK_EQ(in.party.count, 2);
  CHECK(in.party.slots[0].device == DeviceKind::None && in.input.touch_p1);
  CHECK_EQ(in.party.slots[1].device_name, std::string("Kishi"));
  CHECK(in.party.join == PartyJoin::None);   // no pad is left for another player
  CHECK_EQ(r.m->p1_pad_id(), -1);
  r.press(a);
  CHECK_EQ(r.party_count(), 2);
  r.plug(b);   // another pad does not take P1 from the player who chose touch; it joins
  CHECK(touch_p1(r) && r.m->snapshot().party.join == PartyJoin::Press);
  r.press(b);
  CHECK_EQ(r.party_count(), 3);
  // the X on the card of the pad that stepped aside undoes it; the other guest stays
  r.m->apply(make_action(UiActionKind::PartyRemove, {}, 0, 1));
  CHECK_EQ(r.party_count(), 2);
  CHECK_EQ(r.m->p1_pad_id(), 10);
  CHECK_EQ(r.m->snapshot().party.slots[1].device_name, std::string("DualSense"));
  // touch again: the guest keeps its seat, the pad takes the next one, and the match has them so
  r.m->apply(make_action(UiActionKind::PartyAdd));
  json::Value doc;
  int n = 0;
  CHECK(r.start_config(&doc, &n));
  CHECK_EQ(n, 3);
  const auto& pl = doc["players"].items();
  CHECK_EQ(pl[0]["pad"]["match"]["name"].as_string() + pl[0]["pad"]["match"]["guid"].as_string(), std::string(kTouchPadDeviceName));
  CHECK_EQ(pl[0]["pad"]["buttons"]["A"].as_string(), std::string("a"));
  CHECK_EQ(pl[1]["pad"]["match"]["guid"].as_string(), std::string("gb"));
  CHECK_EQ(pl[2]["pad"]["match"]["guid"].as_string(), std::string("ga"));
  CHECK_EQ(pl[2]["pad"]["buttons"]["A"].as_string(), std::string("b"));
  CHECK(r.m->touch_p1_map() == nullptr);
  unplug(r, a);   // in that match touch stays P1 whatever comes and goes
  r.plug(gpad(20, "Kishi", "ga"));
  CHECK(touch_p1(r));
}

TEST(tablet_unplugged_pads_leave_nobody_without_control) {
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
  PmRig r("tk-unplug", Os::IOS, true, 0);
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  unplug(r, a);
  CHECK(touch_p1(r) && players(r) == 1);
  r.plug(a);
  r.plug(b);
  r.press(b);
  unplug(r, a);   // P1's pad of two: touch is P1, the guest stays a guest
  CHECK(touch_p1(r) && players(r) == 2);
  CHECK_EQ(r.m->snapshot().party.slots[1].device_name, std::string("DualSense"));
  r.press(b);
  CHECK_EQ(players(r), 2);
  r.plug(gpad(20, "Kishi", "ga"));   // back: P1 again, nobody added
  CHECK(r.m->p1_pad_id() == 20 && players(r) == 2);
  CHECK_EQ(r.m->snapshot().party.slots[0].pad_number, 2);   // the second one of the list now
  unplug(r, b);
  CHECK(r.m->p1_pad_id() == 20 && players(r) == 1);
  // touch by choice, then the pad goes: one player by touch; the pad back is P1
  r.m->apply(make_action(UiActionKind::PartyAdd));
  CHECK(touch_p1(r) && players(r) == 2);
  unplug(r, gpad(20, "", ""));
  CHECK(touch_p1(r) && players(r) == 1);
  r.plug(a);
  CHECK(r.m->p1_pad_id() == 10 && players(r) == 1);
}

TEST(tablet_a_match_hands_player_1_to_touch_and_back) {
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
  PmRig r("tk-match", Os::IOS, true, 0);
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.plug(b);
  r.press(b);
  json::Value doc;
  int n = 0;
  CHECK(r.start_config(&doc, &n));
  CHECK(!touch_p1(r) && r.m->p1_match_pad_id() == 10 && r.m->touch_p1_map() != nullptr);
  unplug(r, b);   // the guest's pad: P1 plays on with its own
  CHECK(!touch_p1(r) && r.m->p1_pad_id() == 10);
  r.plug(gpad(21, "DualSense", "gb"));
  CHECK_EQ(r.m->p1_pad_id(), 10);
  unplug(r, a);
  CHECK(touch_p1(r) && r.m->p1_pad_id() == -1);
  r.plug(gpad(22, "Switch Pro", "gc"));   // a stranger does not take the seat in the match
  CHECK(touch_p1(r));
  unplug(r, gpad(22, "", ""));
  // both away: whoever comes first is taken for the guest's (the session seats the guests first), P1 keeps touch until its own pad is free
  unplug(r, gpad(21, "", ""));
  r.plug(gpad(23, "Kishi", "ga"));
  CHECK(touch_p1(r));
  r.plug(gpad(24, "DualSense", "gb"));
  CHECK_EQ(r.m->p1_pad_id(), 23);
  // Hep açık in the match: touch, though the pad is there
  r.m->apply(make_action(UiActionKind::SetTouchMode, {}, 1));
  CHECK(r.m->p1_pad_id() == -1 && r.m->p1_match_pad_id() == 23);
  r.m->apply(make_action(UiActionKind::SetTouchMode, {}, 0));
  CHECK_EQ(r.m->p1_pad_id(), 23);
}

TEST(tablet_twin_pads_keep_their_places) {
  PmRig r("tk-twins", Os::IOS, true, 0);
  const PadInfo a = gpad(10, "DualSense", "g"), b = gpad(11, "DualSense", "g");
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.plug(b);
  r.press(b);
  json::Value doc;
  int n = 0;
  CHECK(r.start_config(&doc, &n));
  const auto& pl = doc["players"].items();
  CHECK_EQ(pl[0]["pad"]["match"]["index"].as_int(99), int64_t(0));
  CHECK_EQ(pl[0]["pad"]["match"]["name"].as_string(), std::string(kTouchPadDeviceName));
  CHECK_EQ(pl[1]["pad"]["match"]["index"].as_int(99), int64_t(1));
  CHECK_EQ(pl[1]["pad"]["match"]["name"].as_string(), std::string(""));
  unplug(r, a);
  CHECK(touch_p1(r));   // the guest's twin is not P1's
  r.plug(gpad(20, "DualSense", "g"));
  CHECK_EQ(r.m->p1_pad_id(), 20);
}

TEST(tablet_room_keeps_the_pad_as_player_1) {
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
  {   // PM-2: a second pad joins a plain room; P1 stays on its pad (it used to jump to touch)
    PmRig r("tk-room", Os::IOS, true, 0);
    r.plug(a);
    r.join_as_guest();
    r.press(a);
    CHECK(r.lobby.local_calls.empty());
    r.plug(b);
    CHECK(r.m->snapshot().room.local_add_hint);
    r.press(b);
    CHECK_EQ(r.lobby.local_calls.size(), static_cast<size_t>(1));
    CHECK_EQ(r.m->p1_pad_id(), 10);
    unplug(r, a);
    CHECK(touch_p1(r) && r.party_count() == 2);
    r.plug(a);
    CHECK(r.m->p1_pad_id() == 10 && r.party_count() == 2);
  }
  {   // the board's choice goes into the room and comes back with the player
    PmRig r("tk-room-touch", Os::IOS, true, 0);
    r.m->apply(nav_action(AppState::Party));
    r.plug(a);
    r.m->apply(make_action(UiActionKind::PartyAdd));
    r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
    CHECK(touch_p1(r) && r.m->snapshot().party_room.local_players == 1);
    r.m->apply(make_action(UiActionKind::Back));
    CHECK(r.m->state() == AppState::Party && touch_p1(r) && r.party_count() == 2);
  }
}

// REV-TK-1 (the reviewer's test, with the board's menu and the match asked too): touch by choice goes into a room, the pad drops out there and comes
// back. Back on the board that pad is P1, nobody plays by the old choice and its press adds nobody.
TEST(rev_ghost_after_room_touch_choice) {
  for (Os os : {Os::IOS, Os::Android}) {
    PmRig r("rv-ghost-" + std::to_string(int(os)), os, true, 0);
    const PadInfo a = gpad(10, "Kishi", "ga"), again = gpad(20, "Kishi", "ga");
    r.m->apply(nav_action(AppState::Party));
    r.plug(a);
    r.m->apply(make_action(UiActionKind::PartyAdd));
    r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
    r.join_as_guest();
    CHECK(r.m->state() == AppState::Room && touch_p1(r) && r.party_count() == 2);
    unplug(r, a);
    r.tick();
    r.plug(again);
    r.tick();
    CHECK(r.m->p1_pad_id() == 20 && r.party_count() == 1);   // in the room it is P1 already
    r.m->apply(make_action(UiActionKind::LeaveRoom));
    r.tick();
    if (r.m->state() != AppState::Party) r.m->apply(make_action(UiActionKind::Back));
    if (r.m->state() != AppState::Party) r.m->apply(nav_action(AppState::Party));
    r.tick();
    CHECK(r.m->state() == AppState::Party);
    CHECK_EQ(r.party_count(), 1);
    CHECK_EQ(r.m->p1_pad_id(), 20);
    CHECK(!touch_p1(r));   // the pad moves the menu again
    CHECK(r.m->snapshot().party.join == PartyJoin::Touch);
    r.press(again);
    CHECK_EQ(r.party_count(), 1);
    r.m->apply(make_action(UiActionKind::PartyStart));
    const AppRequests q = r.m->take_requests();
    CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single);
  }
}

TEST(tablet_a_room_gives_back_only_the_guests_whose_pads_stayed) {
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb"), c = gpad(12, "Switch Pro", "gc");
  for (bool with_party : {true, false}) {   // the board's players in the room, or left behind on the board (a room joined past «Odaya katıl»)
    PmRig r(with_party ? "rv-back-p" : "rv-back", Os::IOS, true, 0);
    r.m->apply(nav_action(AppState::Party));
    r.plug(a);
    r.plug(b);
    r.plug(c);
    r.press(b);
    r.press(c);
    r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 1));
    r.m->apply(make_action(UiActionKind::GuestNameCommit, "Bora"));
    r.m->apply(make_action(UiActionKind::GuestNameOpen, {}, 0, 2));
    r.m->apply(make_action(UiActionKind::GuestNameCommit, "Can"));
    CHECK_EQ(r.party_count(), 3);
    CHECK_EQ(r.m->snapshot().party.slots[2].name, std::string("Can"));
    if (with_party) r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
    else r.m->apply(nav_action(AppState::Home));
    r.join_as_guest();
    CHECK_EQ(r.party_count(), with_party ? 3 : 1);
    unplug(r, b);
    r.tick();
    r.m->apply(make_action(UiActionKind::LeaveRoom));
    r.tick();
    CHECK_EQ(r.party_count(), 2);
    CHECK_EQ(r.m->snapshot().party.slots[1].device_name, std::string("Switch Pro"));
    CHECK_EQ(r.m->snapshot().party.slots[1].name, std::string("Can"));   // the name went up with its player
    CHECK_EQ(r.m->p1_pad_id(), 10);
  }
}

TEST(tablet_kapali_gives_player_1_a_pad) {
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
  PmRig r("tk-off", Os::IOS, true, 0);
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.m->apply(make_action(UiActionKind::PartyAdd));
  CHECK(touch_p1(r));
  r.m->apply(make_action(UiActionKind::SetTouchMode, {}, 2));   // no touch controller any more: the pad is P1 again
  r.tick();
  CHECK(r.m->p1_pad_id() == 10 && r.party_count() == 1);
  CHECK(r.m->snapshot().party.join == PartyJoin::None);
  r.plug(b);
  r.press(b);
  CHECK_EQ(r.party_count(), 2);
  unplug(r, a);   // the only pad left is P1's: there is no touch controller to take over
  r.tick();
  CHECK(r.m->p1_pad_id() == 11 && r.party_count() == 1);
}

TEST(tablet_a_match_that_ends_on_a_phone_sized_window_keeps_one_player) {
  const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
  PmRig r("tk-split", Os::Android, true, 0);
  r.m->apply(nav_action(AppState::Party));
  r.plug(a);
  r.plug(b);
  r.press(b);
  json::Value doc;
  int n = 0;
  CHECK(r.start_config(&doc, &n));
  r.m->set_size_class(false);   // split screen in the match: nothing changes for the players
  CHECK(r.party_count() == 2 && r.m->p1_pad_id() == 10);
  r.m->apply(make_action(UiActionKind::LeaveRoom));
  r.m->set_size_class(false);   // the host says it every frame
  CHECK(r.m->state() == AppState::Party);
  CHECK(r.party_count() == 1 && r.m->p1_pad_id() == 10);
}

// "telefonlarda da ilk kumanda 1. oyuncu": the phone as it was, on the board, in a room and in a match, on both systems
TEST(phone_the_first_pad_is_player_1_everywhere) {
  for (Os os : {Os::IOS, Os::Android}) {
    PmRig r("tk-phone-" + std::to_string(int(os)), os, false, 0);
    const PadInfo a = gpad(10, "Kishi", "ga"), b = gpad(11, "DualSense", "gb");
    r.m->apply(nav_action(AppState::Party));
    CHECK(ui_pad_plays_p1_for(TouchMode::Auto, 1, r.m->touch_holds_p1(), MatchKind::Party) == false);   // no pad: touch
    r.plug(a);
    r.plug(b);
    r.press(a);
    r.press(b);
    r.m->apply(make_action(UiActionKind::PartyAdd));
    CHECK(r.party_count() == 1 && r.m->p1_pad_id() == 10 && !r.m->touch_holds_p1());
    r.m->apply(make_action(UiActionKind::PartyStart));
    const AppRequests q = r.m->take_requests();
    CHECK(q.start_session && q.start_session->kind == session::SessionKind::Single && q.start_session->input_config_path.empty());
    CHECK(r.m->p1_pad_id() == 10 && !r.m->touch_holds_p1());
    unplug(r, a);
    CHECK_EQ(r.m->p1_pad_id(), 11);
    unplug(r, b);
    CHECK(r.m->touch_holds_p1());
    CHECK(r.m->touch_p1_map() == nullptr);
    r.m->apply(make_action(UiActionKind::LeaveRoom));
    r.plug(a);
    r.plug(b);
    r.join_as_guest();
    r.press(b);
    CHECK(r.lobby.local_calls.empty() && r.party_count() == 1);
    CHECK(r.m->p1_pad_id() == 10 && !r.m->snapshot().room.local_add_hint);
  }
}

// [3.7 T-CILASON 6] T2-3: the same on a computer and a console: a guest whose controller drops out in a room is not on the board afterwards, and
// the controller that comes back (with a new id) joins once
TEST(t_cilason_a_dropped_guest_is_no_ghost_after_the_room) {
  for (Os os : {Os::MacOs, Os::Windows, Os::Switch, Os::Ps4}) {
    PmRig r("tcson-ghost-" + std::to_string(int(os)), os);
    const PadInfo a = gpad(10, "DualSense", "ga"), b = gpad(11, "Xbox", "gb"), again = gpad(21, "Xbox", "gb");
    r.m->apply(nav_action(AppState::Party));
    r.plug(a);
    r.plug(b);
    r.press(b);
    CHECK_EQ(r.party_count(), 2);
    r.m->apply(make_action(UiActionKind::PartyToRoom, {}, 0));
    r.join_as_guest();
    unplug(r, b);
    r.tick();
    CHECK_EQ(r.party_count(), 1);
    r.m->apply(make_action(UiActionKind::LeaveRoom));
    r.tick();
    CHECK_EQ(r.party_count(), 1);
    r.m->apply(nav_action(AppState::Party));
    r.plug(again);
    r.tick();
    CHECK_EQ(r.party_count(), 1);
    r.press(again);
    CHECK_EQ(r.party_count(), 2);
    CHECK_EQ(r.m->snapshot().party.slots[1].device_name, std::string("Xbox"));
  }
}
