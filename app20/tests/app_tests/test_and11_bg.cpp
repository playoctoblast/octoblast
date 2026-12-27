// app20/tests/app_tests/test_and11_bg.cpp -- [AND-11] the mobile background policy (ui/bg_policy.h): what a hidden app does in a
// room, a match and a local game, and the card it shows when it comes back. Pure; no window, no ImGui frame.
#include <string>
#include <vector>

#include "test_main.h"
#include "ui/bg_policy.h"

using namespace blt2;
using namespace blt2::ui;

namespace {

struct Run {
  BgPolicy p;
  BgView v;
  std::vector<UiActionKind> acts;
  // one frame at time t: the actions of that frame are collected
  BgOut at(double t) {
    v.now = t;
    BgOut o = p.step(v);
    for (int i = 0; i < o.n; ++i) acts.push_back(o.action[i]);
    return o;
  }
  // frames every 1/60 s from t0 to t1 (exclusive)
  void run(double t0, double t1) {
    for (double t = t0; t < t1; t += 1.0 / 60) at(t);
  }
  int count(UiActionKind k) const {
    int n = 0;
    for (UiActionKind a : acts) n += a == k ? 1 : 0;
    return n;
  }
};

Run room_match(RoomMode mode, bool own_server) {
  Run r;
  r.v.bg = 0;
  r.v.state = AppState::Match;
  r.v.kind = MatchKind::Room;
  r.v.room_present = true;
  r.v.mode = mode;
  r.v.own_lan_server = own_server;
  return r;
}

}  // namespace

TEST(and11_bg_inert_until_the_host_reports) {
  Run r = room_match(RoomMode::Internet, false);
  r.v.bg = -1;   // every desktop host, the Switch, the PS4
  r.run(0, 60);
  CHECK_EQ(int(r.acts.size()), 0);
  CHECK(r.p.card(r.v) == BgCard::None);
  CHECK(!r.p.away());
}

TEST(and11_bg_room_match_member_back_within_the_grace_changes_nothing) {
  Run r = room_match(RoomMode::Lan, false);
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 1 + kBgMatchGraceS - 0.5);
  r.v.bg = 0;
  r.run(1 + kBgMatchGraceS - 0.5, 6);
  CHECK_EQ(int(r.acts.size()), 0);
  CHECK(r.p.card(r.v) == BgCard::None);
  CHECK(!r.p.away());
}

TEST(and11_bg_room_match_member_leaves_the_match_after_the_grace_k1) {
  Run r = room_match(RoomMode::Internet, false);
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 1 + kBgMatchGraceS - 0.1);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 0);
  r.run(1 + kBgMatchGraceS - 0.1, 1 + kBgMatchGraceS + 0.1);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);   // "Odadan çık" in a match: the match ends for this device, the room stays
  r.v.state = AppState::Room;                      // the app is back in the room
  r.run(1 + kBgMatchGraceS + 0.1, 10);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);   // the Room screen's own grace has not passed
  CHECK(r.p.card(r.v) == BgCard::None);            // hidden: no card yet
  r.v.bg = 0;
  r.at(10);
  CHECK(r.p.card(r.v) == BgCard::LeftMatch);
  r.p.dismiss();
  CHECK(r.p.card(r.v) == BgCard::None);
}

TEST(and11_bg_room_screen_member_keeps_the_seat_for_the_grace_then_leaves) {
  Run r = room_match(RoomMode::Lan, false);
  r.v.state = AppState::Room;
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 1 + kBgRoomGraceS - 0.1);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 0);
  r.run(1 + kBgRoomGraceS - 0.1, 1 + kBgRoomGraceS + 0.1);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
  r.v.state = AppState::Lan;
  r.v.room_present = false;
  r.run(1 + kBgRoomGraceS + 0.1, 40);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
  r.v.bg = 0;
  r.at(40);
  CHECK(r.p.card(r.v) == BgCard::LeftRoom);
}

TEST(and11_bg_lan_host_closes_its_room_ruling_148) {
  Run r = room_match(RoomMode::Lan, true);
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 1 + kBgMatchGraceS + 0.05);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);   // the match first
  CHECK_EQ(r.count(UiActionKind::StopLanServer), 0);
  r.v.state = AppState::Room;
  r.run(1 + kBgMatchGraceS + 0.05, 1 + kBgMatchGraceS + 0.6);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 2);   // then the room
  r.v.state = AppState::Lan;
  r.v.room_present = false;
  r.run(1 + kBgMatchGraceS + 0.6, 8);
  CHECK_EQ(r.count(UiActionKind::StopLanServer), 1);   // then the server: the room closes for everybody
  r.v.own_lan_server = false;
  r.run(8, 9);
  CHECK_EQ(r.count(UiActionKind::StopLanServer), 1);
  r.v.bg = 0;
  r.at(9);
  CHECK(r.p.card(r.v) == BgCard::RoomClosed);
  CHECK(!r.p.away());
}

TEST(and11_bg_lan_host_on_the_room_screen_uses_the_room_grace) {
  Run r = room_match(RoomMode::Lan, true);
  r.v.state = AppState::Room;
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 1 + kBgRoomGraceS - 0.1);
  CHECK_EQ(int(r.acts.size()), 0);
  r.run(1 + kBgRoomGraceS - 0.1, 1 + kBgRoomGraceS + 0.1);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
}

TEST(and11_bg_a_frozen_process_acts_on_its_first_frame_back) {
  Run r = room_match(RoomMode::Internet, false);
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.at(1.0);   // the last frame before the system froze the process
  r.v.bg = 0;  // thawed 30 s later; onStart already ran
  r.at(31.0);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
  r.v.state = AppState::Room;
  r.at(31.6);   // away longer than the Room screen's grace as well: the room is left too, as it would have been if the app had run
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 2);
  r.v.state = AppState::Internet;
  r.v.room_present = false;
  r.run(31.7, 34);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 2);
  CHECK(r.p.card(r.v) == BgCard::LeftRoom);
  CHECK(!r.p.away());
}

// r14: frozen on the Room screen; the lobby dropped the seat at 25 s; the first frame back is already the LAN list
TEST(and11_bg_frozen_on_the_room_screen_dropped_by_the_lobby_says_left_room) {
  Run r = room_match(RoomMode::Lan, false);
  r.v.state = AppState::Room;
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.at(1.0);
  r.v.bg = 0;
  r.v.state = AppState::Lan;
  r.v.room_present = false;
  r.at(30.4);
  r.run(30.5, 33);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 0);   // nothing to leave any more
  CHECK(r.p.card(r.v) == BgCard::LeftRoom);
  CHECK(!r.p.away());
}

// r14: "Oyundan çıktın" was still up when the app was hidden again: the new episode's card replaces it
TEST(and11_bg_a_new_episode_replaces_the_card_still_up) {
  Run r = room_match(RoomMode::Lan, false);
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 6);
  r.v.state = AppState::Room;
  r.v.bg = 0;
  r.run(6, 8);
  CHECK(r.p.card(r.v) == BgCard::LeftMatch);
  r.v.bg = 1;   // hidden again before the card is closed; back after 2 s (inside the Room screen's grace)
  r.v.seq = 2;
  r.run(8, 10);
  r.v.bg = 0;
  r.run(10, 12);
  CHECK(r.p.card(r.v) == BgCard::None);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
}

TEST(and11_bg_a_background_between_two_frames_counts) {
  Run r = room_match(RoomMode::Internet, false);
  r.run(0, 1);
  r.v.seq = 1;   // went away and came back, both between the frame at ~1.0 and this one
  r.at(7.0);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
}

TEST(and11_bg_local_game_pauses_at_once_and_says_so) {
  Run r;
  r.v.bg = 0;
  r.v.state = AppState::Match;
  r.v.kind = MatchKind::Single;
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.at(1.0);
  CHECK_EQ(r.count(UiActionKind::MenuOpen), 1);   // the Tab menu pauses a single / party game
  r.v.state = AppState::MatchMenu;
  r.run(1.02, 60);
  CHECK_EQ(r.count(UiActionKind::MenuOpen), 1);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 0);
  r.v.bg = 0;
  r.at(60);
  CHECK(r.p.card(r.v) == BgCard::Paused);
}

TEST(and11_bg_party_with_the_menu_open_says_paused_too) {
  Run r;
  r.v.bg = 0;
  r.v.state = AppState::MatchMenu;
  r.v.kind = MatchKind::Party;
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 3);
  CHECK_EQ(int(r.acts.size()), 0);
  r.v.bg = 0;
  r.at(3);
  CHECK(r.p.card(r.v) == BgCard::Paused);
}

TEST(and11_bg_menus_alone_nothing_happens) {
  Run r;
  r.v.bg = 0;
  r.v.state = AppState::Home;
  r.run(0, 1);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1, 100);
  r.v.bg = 0;
  r.at(100);
  CHECK_EQ(int(r.acts.size()), 0);
  CHECK(r.p.card(r.v) == BgCard::None);
}

TEST(and11_bg_card_names) {
  CHECK_EQ(std::string(bg_card_name(BgCard::RoomClosed)), std::string("room_closed"));
  CHECK_EQ(std::string(bg_card_name(BgCard::Paused)), std::string("paused"));
}

// [3.7 Y-ANDKUR] the phone as an internet room's host (console_inet_host on Android). The room lives on the dedicated server, so the
// phone's background takes the member path, not the LAN host's close (ruling 148): in a game it leaves the game after kBgMatchGraceS
// (the relay's host migration carries the match on, K1), on the room screen it leaves the room after kBgRoomGraceS (the lobby elects
// the next owner). The Switch's HOME gives the same result through the relay's own drop. A LAN server of this phone still in its idle
// minute (own_lan_server) is never stopped and never closes the internet room.
TEST(and11_bg_internet_host_takes_the_member_path_even_with_an_idle_lan_server) {
  for (bool idle_lan_server : {false, true}) {
    Run r = room_match(RoomMode::Internet, idle_lan_server);
    r.run(0, 1);
    r.v.bg = 1;
    r.v.seq = 1;
    r.run(1, 1 + kBgMatchGraceS - 0.1);
    CHECK_EQ(r.count(UiActionKind::LeaveRoom), 0);
    r.run(1 + kBgMatchGraceS - 0.1, 1 + kBgMatchGraceS + 0.1);
    CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);   // the game only: the seat and the room stay (host migration)
    r.v.state = AppState::Room;
    r.run(1 + kBgMatchGraceS + 0.1, 1 + kBgRoomGraceS + 0.5);
    CHECK_EQ(r.count(UiActionKind::LeaveRoom), 2);   // the room screen's grace counts from the start of the episode
    r.v.state = AppState::Internet;
    r.v.room_present = false;
    r.run(1 + kBgRoomGraceS + 0.5, 40);
    CHECK_EQ(r.count(UiActionKind::LeaveRoom), 2);
    CHECK_EQ(r.count(UiActionKind::StopLanServer), 0);
    r.v.bg = 0;
    r.at(40);
    CHECK(r.p.card(r.v) == BgCard::LeftRoom);   // never "Odan kapandı": the room went on without this phone
  }
}

// [3.7 Q-IOS1] iOS says "interrupted" (level 2: a call, Siri, the app switcher, Control Center) while the app is still on screen
TEST(qios1_bg_interrupted_local_game_pauses_and_says_so) {
  for (MatchKind k : {MatchKind::Single, MatchKind::Party}) {
    Run r;
    r.v.bg = 0;
    r.v.state = AppState::Match;
    r.v.kind = k;
    r.run(0, 1);
    r.v.bg = 2;
    r.at(1);
    CHECK_EQ(r.count(UiActionKind::MenuOpen), 1);
    r.v.state = AppState::MatchMenu;
    r.run(1.1, 30);
    CHECK_EQ(int(r.acts.size()), 1);
    CHECK(r.p.card(r.v) == BgCard::None);   // not while it is interrupted
    CHECK(!r.p.away());
    r.v.bg = 0;
    r.at(30);
    CHECK(r.p.card(r.v) == BgCard::Paused);
  }
}

TEST(qios1_bg_interrupted_then_hidden_is_one_pause) {
  Run r;
  r.v.bg = 0;
  r.v.state = AppState::Match;
  r.v.kind = MatchKind::Single;
  r.run(0, 1);
  r.v.bg = 2;
  r.at(1);
  r.v.state = AppState::MatchMenu;
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(1.1, 40);
  r.v.bg = 2;   // the first moment back
  r.at(40);
  r.v.bg = 0;
  r.run(40.1, 42);
  CHECK_EQ(int(r.acts.size()), 1);
  CHECK(r.p.card(r.v) == BgCard::Paused);
  CHECK(!r.p.away());
}

TEST(qios1_bg_interrupted_room_match_goes_on) {
  Run r = room_match(RoomMode::Internet, false);
  r.run(0, 1);
  r.v.bg = 2;
  r.run(1, 40);   // however long: the app runs, nothing is left
  CHECK_EQ(int(r.acts.size()), 0);
  r.v.bg = 1;
  r.v.seq = 1;
  r.run(40, 40 + kBgMatchGraceS - 0.2);   // the grace counts from the moment it is hidden, not from the interruption
  CHECK_EQ(int(r.acts.size()), 0);
  r.run(40 + kBgMatchGraceS - 0.2, 40 + kBgMatchGraceS + 0.2);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
}

// [3.7 X-KONSOL H-118] the Switch: HOME and sleep stop the whole process, so its host is "on screen" all the time and counts a pause that
// cost it a room's game (k1_pause_check) on the first frame back: this console leaves the game that went on, the card says why
TEST(x_konsol_a_console_paused_out_of_a_rooms_game_learns_why) {
  Run r = room_match(RoomMode::Internet, false);
  r.run(0, 30);
  CHECK_EQ(int(r.acts.size()), 0);   // reporting "on screen" changes nothing in play
  r.v.seq = 1;
  r.at(36);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
  r.v.state = AppState::Room;   // the app: back in the room, "Oyuna don" there
  r.run(36.02, 45);
  CHECK_EQ(r.count(UiActionKind::LeaveRoom), 1);
  CHECK(r.p.card(r.v) == BgCard::LeftMatch);
  CHECK(!r.p.away());
}
