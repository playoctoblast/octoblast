// app20/host/switch/tests/test_auto_sleep.cpp -- [v3.1 SWSLEEP] the one auto-sleep owner (auto_sleep_owner.h) against a
// fake applet (its AutoSleepDisabled flag, the calls in order, the log): a Wi-Fi LAN room, an LDN network, both in both
// orders, the value before (on, already disabled, unreadable, read again next time), a failed set, every exit path
// (release_all, the destructor, a late release after it), two threads, the room rule over the app's screens, and a frame
// walk as main_switch.cpp drives it (never off after the room is left; single player and Parti Modu never touch it).
// The console steps in docs/v31/w1_SWSLEEP.md check the real libnx calls.
#include "auto_sleep_owner.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2;
using namespace blt2::switch_host::auto_sleep;

struct FakeApplet {
  std::mutex mu;
  bool disabled = false;      // the applet's AutoSleepDisabled
  bool read_fails = false;
  uint32_t set_rc = 0;
  int queries = 0;
  std::vector<int> sets;      // every set's value (1 = disabled), in order
  std::vector<std::string> logs;

  Ops ops() {
    Ops o;
    o.query = [this](bool* d) {
      std::lock_guard<std::mutex> g(mu);
      ++queries;
      if (read_fails) return false;
      *d = disabled;
      return true;
    };
    o.set = [this](bool d) -> uint32_t {
      std::lock_guard<std::mutex> g(mu);
      sets.push_back(d ? 1 : 0);
      if (set_rc == 0) disabled = d;
      return set_rc;
    };
    o.log = [this](const std::string& l) {
      std::lock_guard<std::mutex> g(mu);
      logs.push_back(l);
    };
    return o;
  }
  bool flag() {
    std::lock_guard<std::mutex> g(mu);
    return disabled;
  }
  std::vector<int> calls() {
    std::lock_guard<std::mutex> g(mu);
    return sets;
  }
  size_t log_count() {
    std::lock_guard<std::mutex> g(mu);
    return logs.size();
  }
  bool logged(const std::string& part) {
    std::lock_guard<std::mutex> g(mu);
    return std::any_of(logs.begin(), logs.end(), [&](const std::string& l) { return l.find(part) != std::string::npos; });
  }
  std::string last_log() {
    std::lock_guard<std::mutex> g(mu);
    return logs.empty() ? std::string() : logs.back();
  }
};

// ------------------------------------------------------------------------------------------------ the owner

void lan_room_enter_and_leave() {
  FakeApplet f;
  Owner o(f.ops());
  CHECK(!o.status().off && f.calls().empty() && f.log_count() == 0);
  o.hold(Holder::Room, true, "in a Wi-Fi LAN room as member (screen room)");
  CHECK(f.flag() && f.calls() == std::vector<int>({1}) && f.queries == 1);
  CHECK(o.status().off && o.held(Holder::Room) && !o.held(Holder::Ldn));
  CHECK(o.status().before_known && !o.status().before_disabled);
  CHECK(f.last_log() == "[blt2][switch][sleep] auto-sleep OFF: room holds it (in a Wi-Fi LAN room as member (screen "
                        "room)); the value before: auto-sleep on; appletSetAutoSleepDisabled(1): ok");
  o.hold(Holder::Room, true, "again");   // idempotent: no call, no line
  CHECK(f.calls().size() == 1 && f.queries == 1 && f.log_count() == 1);
  o.hold(Holder::Room, false, "left the room (screen lan)");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}) && !o.status().off);
  CHECK(f.last_log() == "[blt2][switch][sleep] auto-sleep RESTORED to the value before (auto-sleep on): room let go (left "
                        "the room (screen lan)); appletSetAutoSleepDisabled(0): ok");
  o.hold(Holder::Room, false, "again");   // nothing held: no call
  o.release_all("app exit");             // nothing held: no call, silent
  CHECK(f.calls().size() == 2 && f.log_count() == 2);
}

void ldn_alone() {
  FakeApplet f;
  Owner o(f.ops());
  o.hold(Holder::Ldn, true, "a local play (LDN) network is open, ruling 130");
  CHECK(f.flag() && o.held(Holder::Ldn));
  CHECK(f.logged("auto-sleep OFF: ldn holds it (a local play (LDN) network is open, ruling 130)"));
  o.hold(Holder::Ldn, false, "the local play (LDN) network closed");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}));
  CHECK(f.logged("RESTORED to the value before (auto-sleep on): ldn let go (the local play (LDN) network closed)"));
}

void both_room_first() {
  FakeApplet f;
  Owner o(f.ops());
  o.hold(Holder::Room, true, "in a local play (Kablosuz) room as host (screen room)");
  o.hold(Holder::Ldn, true, "network open");
  CHECK(f.flag() && f.calls() == std::vector<int>({1}) && f.queries == 1);   // the second holder: no call, no read
  CHECK(o.status().holders == 3u && holders_text(o.status().holders) == "room+ldn");
  CHECK(f.last_log() == "[blt2][switch][sleep] auto-sleep stays off: ldn holds it too (network open); holders room+ldn");
  o.hold(Holder::Room, false, "left the room (screen lan)");   // the network still holds: stays off
  CHECK(f.flag() && f.calls().size() == 1 && o.status().off);
  CHECK(f.last_log() == "[blt2][switch][sleep] auto-sleep stays off: room let go (left the room (screen lan)); still held "
                        "by ldn");
  o.hold(Holder::Ldn, false, "network closed");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}));
  CHECK(f.logged("RESTORED to the value before (auto-sleep on): ldn let go (network closed)"));
}

void both_ldn_first() {
  FakeApplet f;
  Owner o(f.ops());
  o.hold(Holder::Ldn, true, "network open");
  o.hold(Holder::Room, true, "in a room");
  o.hold(Holder::Ldn, false, "network closed");   // the room still holds: a closed network never wakes it
  CHECK(f.flag() && f.calls() == std::vector<int>({1}));
  CHECK(f.last_log().find("still held by room") != std::string::npos);
  o.hold(Holder::Room, false, "left the room");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}));
}

void value_before_disabled_is_kept() {
  FakeApplet f;
  f.disabled = true;   // something before us had disabled auto-sleep already
  Owner o(f.ops());
  o.hold(Holder::Room, true, "in a room");
  CHECK(f.logged("the value before: auto-sleep already disabled"));
  CHECK(o.status().before_known && o.status().before_disabled);
  o.hold(Holder::Room, false, "left the room");
  CHECK(f.flag() && f.calls() == std::vector<int>({1, 1}));   // put back as it was: never 0
  CHECK(f.logged("RESTORED to the value before (auto-sleep disabled, as it was)") &&
        f.logged("appletSetAutoSleepDisabled(1): ok"));
  // the next first holder reads it again: the flag is on (false) by now
  f.disabled = false;
  o.hold(Holder::Ldn, true, "network open");
  CHECK(f.queries == 2 && !o.status().before_disabled);
  o.hold(Holder::Ldn, false, "network closed");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 1, 1, 0}));
}

void unreadable_value_before_restores_on() {
  FakeApplet f;
  f.read_fails = true;
  f.disabled = true;   // whatever the flag is: an unread value before counts as the system's normal (on)
  Owner o(f.ops());
  o.hold(Holder::Room, true, "in a room");
  CHECK(!o.status().before_known);
  CHECK(f.logged("the value before: unknown (the read failed; restored as auto-sleep on)"));
  o.hold(Holder::Room, false, "left the room");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}));
}

void failed_set_is_logged_and_restore_still_runs() {
  FakeApplet f;
  f.set_rc = 0x3D680u;   // a Horizon Result: module 128, description 491 -> "2128-0491"
  Owner o(f.ops());
  o.hold(Holder::Room, true, "in a room");
  CHECK(rc_text(0x3D680u) == "2128-0491");
  CHECK(f.logged("appletSetAutoSleepDisabled(1): 2128-0491") && o.status().last_rc == 0x3D680u);
  CHECK(o.status().off);   // the hold stays (the next change tries again)
  f.set_rc = 0;
  o.hold(Holder::Room, false, "left the room");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}) && o.status().last_rc == 0);
}

void exit_paths() {
  {   // shutdown: the room lets go, the link's teardown lets go, release_all is the net
    FakeApplet f;
    Owner o(f.ops());
    o.hold(Holder::Room, true, "in an internet room as host (screen match)");
    o.hold(Holder::Ldn, true, "network open");
    o.release_all("app exit");
    CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}) && !o.status().off && o.status().holders == 0u);
    CHECK(f.last_log() == "[blt2][switch][sleep] auto-sleep RESTORED to the value before (auto-sleep on): room+ldn let go "
                          "(app exit); appletSetAutoSleepDisabled(0): ok");
    o.hold(Holder::Ldn, false, "late release");   // a release after release_all: nothing
    o.release_all("app exit");                    // a second shutdown (the destructor's): nothing
    CHECK(f.calls().size() == 2);
  }
  {   // the destructor (console(): a static, run by exit()) puts the value back when something still holds
    FakeApplet f;
    {
      Owner o(f.ops());
      o.hold(Holder::Room, true, "in a room");
      CHECK(f.flag());
    }
    CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0}));
    CHECK(f.logged("room let go (process exit)"));
  }
  {   // ... and is silent when nothing holds
    FakeApplet f;
    { Owner o(f.ops()); }
    CHECK(f.calls().empty() && f.log_count() == 0 && f.queries == 0);
  }
}

void two_threads() {
  // the LDN link's worker and the main loop at the same time: every off is followed by its restore, nothing is left
  FakeApplet f;
  {
    Owner o(f.ops());
    std::atomic<bool> go{false};
    std::thread ldn([&] {
      while (!go.load()) std::this_thread::yield();
      for (int i = 0; i < 2000; ++i) o.hold(Holder::Ldn, (i % 2) == 0, "ldn");
    });
    go.store(true);
    for (int i = 0; i < 2000; ++i) o.hold(Holder::Room, (i % 3) != 2, "room");
    ldn.join();
    o.hold(Holder::Room, false, "left");
    CHECK(!o.status().off && !f.flag());
    const std::vector<int> c = f.calls();
    CHECK(!c.empty() && c.size() % 2 == 0);
    bool alternate = true;
    for (size_t i = 0; i < c.size(); ++i) alternate = alternate && c[i] == ((i % 2) == 0 ? 1 : 0);
    CHECK(alternate);   // off, restore, off, restore, ...: never two offs or two restores in a row
    CHECK(f.queries == int(c.size() / 2));   // one read per first holder
  }
  CHECK(!f.flag());
}

// ------------------------------------------------------------------------------------------------ the room rule

UiFrameInput screen(AppState s, bool room, MatchKind kind = MatchKind::Single) {
  UiFrameInput in;
  in.state = s;
  in.room.present = room;
  in.match.kind = kind;
  return in;
}

// [3.5 SEY-10] a spectator waiting for the next game (the app's blue notice card with "Vazgeç", recheck_emit 4) keeps the console
// awake on the room list; any other card, a red one, the question card (emit 3) and a plain list do not
void watch_card_keeps_awake() {
  UiFrameInput in = screen(AppState::Internet, false);
  CHECK(!room_wants_awake(in));
  UiProblem p;
  p.notice = true;
  p.recheck_emit = 4;
  in.problem = p;
  CHECK(room_wants_awake(in));
  CHECK(room_reason(in, false).find("spectator") != std::string::npos);
  in.problem->recheck_emit = 3;   // the question card: the player is at the pad
  CHECK(!room_wants_awake(in));
  in.problem->recheck_emit = 4;
  in.problem->notice = false;     // a red card
  CHECK(!room_wants_awake(in));
}

void room_rule_over_the_screens() {
  // outside any room: never
  for (AppState s : {AppState::Home, AppState::Party, AppState::Lan, AppState::Internet, AppState::Settings,
                     AppState::Advanced, AppState::Controls, AppState::Replays, AppState::Setup, AppState::Voice}) {
    CHECK(!room_wants_awake(screen(s, false)));
    CHECK(!room_wants_awake(screen(s, false, MatchKind::Room)));   // a stale kind after a room match: still no
  }
  // single player, Parti Modu without a room and the replays: never, also in their session
  for (AppState s : {AppState::Booting, AppState::Match, AppState::MatchMenu}) {
    CHECK(!room_wants_awake(screen(s, false, MatchKind::Single)));
    CHECK(!room_wants_awake(screen(s, false, MatchKind::Party)));
    CHECK(!room_wants_awake(screen(s, false, MatchKind::Replay)));
  }
  // in a room: the lobby, its match (every session screen), the Tab menu's boards over it
  for (AppState s : {AppState::Room, AppState::Booting, AppState::Match, AppState::MatchMenu, AppState::Settings,
                     AppState::Controls, AppState::Voice}) {
    CHECK(room_wants_awake(screen(s, true, MatchKind::Room)));
  }
  // a room match while the lobby snapshot is missing for a moment
  for (AppState s : {AppState::Booting, AppState::Match, AppState::MatchMenu}) {
    CHECK(room_wants_awake(screen(s, false, MatchKind::Room)));
  }
  // the reasons in the log
  UiFrameInput lan = screen(AppState::Room, true);
  lan.room.mode = RoomMode::Lan;
  lan.room.i_am_host = true;
  CHECK(room_reason(lan, false) == "in a Wi-Fi LAN room as host (screen room)");
  CHECK(room_reason(lan, true) == "in a local play (Kablosuz) room as host (screen room)");
  UiFrameInput inet = screen(AppState::Match, true, MatchKind::Room);
  inet.room.mode = RoomMode::Internet;
  CHECK(room_reason(inet, true) == "in an internet room as member (screen match)");   // the selector does not matter there
  CHECK(room_reason(screen(AppState::Match, false, MatchKind::Room), false) == "in a room match (screen match)");
  UiFrameInput moving = screen(AppState::Room, true);
  moving.room.rehome.active = true;
  CHECK(room_reason(moving, false) == "in a Wi-Fi LAN room as member, moving to another server (screen room)");
  CHECK(room_reason(screen(AppState::Home, false, MatchKind::Room), false) == "left the room (screen home)");
}

// main_switch.cpp's sleep_room_watch / sleep_room_release and shutdown() over an owner, frame by frame
struct HostModel {
  Owner& o;
  bool held = false;
  bool wireless = false;
  void frame(const UiFrameInput& in) {
    const bool want = room_wants_awake(in);
    if (want == held) return;
    held = want;
    o.hold(Holder::Room, want, room_reason(in, wireless));
  }
  void shutdown() {
    if (held) {
      held = false;
      o.hold(Holder::Room, false, "app exit");
    }
    o.hold(Holder::Ldn, false, "the local play (LDN) network closed");   // ldn_.reset(): the link's teardown
    o.release_all("app exit");
  }
};

void frame_walk() {
  FakeApplet f;
  Owner o(f.ops());
  HostModel h{o};
  auto walk = [&](const UiFrameInput& in, bool off) {
    for (int i = 0; i < 3; ++i) h.frame(in);   // a few frames on each screen
    CHECK(f.flag() == off);
  };
  // the menus, a single-player match and Parti Modu: never touched
  walk(screen(AppState::Home, false), false);
  walk(screen(AppState::Booting, false, MatchKind::Single), false);
  walk(screen(AppState::Match, false, MatchKind::Single), false);
  walk(screen(AppState::MatchMenu, false, MatchKind::Single), false);
  walk(screen(AppState::Party, false), false);
  walk(screen(AppState::Match, false, MatchKind::Party), false);
  walk(screen(AppState::Home, false, MatchKind::Party), false);
  CHECK(f.calls().empty() && f.log_count() == 0);
  // a Wi-Fi LAN room: the lobby, a long idle wait, the match, the Tab menu, Ayarlar from it, back, the result, the lobby
  walk(screen(AppState::Lan, false), false);
  walk(screen(AppState::Room, true), true);
  walk(screen(AppState::Booting, true, MatchKind::Room), true);
  walk(screen(AppState::Match, true, MatchKind::Room), true);
  walk(screen(AppState::MatchMenu, true, MatchKind::Room), true);
  walk(screen(AppState::Settings, true, MatchKind::Room), true);
  walk(screen(AppState::MatchMenu, true, MatchKind::Room), true);
  walk(screen(AppState::Match, false, MatchKind::Room), true);   // the snapshot missing for a frame
  walk(screen(AppState::Room, true, MatchKind::Room), true);
  CHECK(f.calls() == std::vector<int>({1}));   // one off for the whole stay
  // the room is left: back to the LAN list, then the menus -- never off again outside it
  walk(screen(AppState::Lan, false, MatchKind::Room), false);
  walk(screen(AppState::Home, false, MatchKind::Room), false);
  CHECK(f.calls() == std::vector<int>({1, 0}));
  CHECK(f.logged("auto-sleep OFF: room holds it (in a Wi-Fi LAN room as member (screen room))"));
  CHECK(f.logged("RESTORED to the value before (auto-sleep on): room let go (left the room (screen lan))"));
  // a local play room: the network first (the link's worker), the room, leaving the room while the network still idles
  h.wireless = true;
  o.hold(Holder::Ldn, true, "a local play (LDN) network is open, ruling 130");
  walk(screen(AppState::Lan, false), true);
  walk(screen(AppState::Room, true), true);
  walk(screen(AppState::Match, true, MatchKind::Room), true);
  walk(screen(AppState::Lan, false, MatchKind::Room), true);   // the room is left, the network idles (its 15 s)
  o.hold(Holder::Ldn, false, "the local play (LDN) network closed");
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0, 1, 0}));
  CHECK(f.logged("auto-sleep OFF: ldn holds it") && f.logged("room holds it too (in a local play (Kablosuz) room"));
  // an internet room, then the app quits from the Tab menu (or HOME -> X: the same shutdown)
  h.wireless = false;
  UiFrameInput inet = screen(AppState::Room, true);
  inet.room.mode = RoomMode::Internet;
  walk(inet, true);
  inet.state = AppState::MatchMenu;
  inet.match.kind = MatchKind::Room;
  walk(inet, true);
  h.shutdown();
  CHECK(!f.flag() && f.calls() == std::vector<int>({1, 0, 1, 0, 1, 0}));
  CHECK(f.logged("room let go (app exit)"));
  h.shutdown();   // the destructor's second shutdown(): nothing
  CHECK(f.calls().size() == 6);
}

}  // namespace

int main() {
  lan_room_enter_and_leave();
  ldn_alone();
  both_room_first();
  both_ldn_first();
  value_before_disabled_is_kept();
  unreadable_value_before_restores_on();
  failed_set_is_logged_and_restore_still_runs();
  exit_paths();
  two_threads();
  room_rule_over_the_screens();
  watch_card_keeps_awake();
  frame_walk();
  if (g_fail == 0) {
    std::printf("test_auto_sleep: all checks passed\n");
    return 0;
  }
  std::printf("test_auto_sleep: %d check(s) FAILED\n", g_fail);
  return 1;
}
