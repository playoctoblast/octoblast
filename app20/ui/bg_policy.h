// app20/ui/bg_policy.h -- [AND-11] what the app does when a mobile system hides it (HOME, the app switcher, the screen lock, a
// call), and what it says when it comes back (docs/v35/AND-11.md). Header only and pure (no ImGui): app_tests run it.
//
// The policy (consistent with K1, PLAN 8.1, and ruling 148; ruling 173 for the local games):
//   * menus, alone: nothing changes; the pending save goes to the file at once (the host does that, android_lifecycle.cpp).
//   * a single-player or party match: paused at once (the Tab menu opens, as Tab does); back: "Oyun duraklatıldı".
//   * a room match (LAN or internet), a member: the match runs on unseen for kBgMatchGraceS; still away then, this device leaves
//     the match ("Odadan çık" of the Tab menu: the room stays). The relay makes its character a statue and the match goes on for
//     the others (K1); an internet room's host leaving the match is the relay's host migration. Back sooner: nothing happened.
//   * the Room screen (LAN or internet), a member or an internet room's host: the seat is kept for kBgRoomGraceS (the lobby
//     drops a silent seat at 25 s anyway: room::kLobbyStaleSec); still away then, this device leaves the room (an internet
//     host's room moves to another player: the lobby's own rule).
//   * a LAN room this device's own server holds (the phone hosts): after the same grace (the match's in a match, the Room
//     screen's otherwise) this device leaves its room and stops its server, so the room closes for everybody (ruling 148)
//     instead of dying with the phone's frozen process.
//   * a system that stopped the app's process altogether (its frames did not run): the time away counts the same; the steps
//     above happen on the first frame back.
//   * [3.7 Q-IOS1] interrupted but still on screen (iOS, level 2: a call, Siri, the app switcher, Control Center): a single-player or
//     party match pauses at once, with the same card; a room (match) goes on and no grace runs: the app is not hidden.
//   * back on screen after any of these: one short card says what happened (never a stale Room screen with nobody in it).
// Inert (step() returns nothing) while the host never reported a background (ui_app_background() == -1): desktop hosts, the
// Switch, the PS4.
#pragma once

#include <cstdint>

#include "ui/ui_input.h"

namespace blt2::ui {

constexpr double kBgMatchGraceS = 4.0;   // the relay's K1 statue comes at ~4.5 s of silence; leaving at 4 s makes it ~4-5 s
constexpr double kBgRoomGraceS = 20.0;   // the Room screen: below the lobby's 25 s drop of a seat that does not poll

enum class BgCard : uint8_t { None = 0, Paused, LeftMatch, LeftRoom, RoomClosed };   // ordered: a later step's card wins

struct BgView {
  int bg = -1;              // ui_app_background(): -1 never reported, 0 on screen, 1 hidden, 2 interrupted (iOS)
  unsigned seq = 0;         // ui_app_background_seq()
  double now = 0;           // UiTiming::time_s
  AppState state = AppState::Home;
  MatchKind kind = MatchKind::Single;
  bool room_present = false;
  RoomMode mode = RoomMode::Lan;
  bool own_lan_server = false;   // UiAdvanced::lan_server_running: this device's own LAN server runs
  bool net_seat = false;         // [3.7 X-GIRIS H-353] a returned player / a newcomer on a seat of a running network match (a Party session)
};

inline BgView bg_view(const UiFrameInput& in, int bg, unsigned seq) {
  BgView v;
  v.bg = bg;
  v.seq = seq;
  v.now = in.timing.time_s;
  v.state = in.state;
  v.kind = in.match.kind;
  v.room_present = in.room.present;
  v.mode = in.room.mode;
  v.own_lan_server = in.advanced.lan_server_running;
  v.net_seat = in.match.kind == MatchKind::Party && in.match.menu_runs;
  return v;
}

struct BgOut {
  UiActionKind action[2] = {UiActionKind::None, UiActionKind::None};
  int n = 0;
  void add(UiActionKind k) {
    if (n < 2) action[n++] = k;
  }
};

inline const char* bg_card_name(BgCard c) {
  switch (c) {
    case BgCard::None: return "none";
    case BgCard::Paused: return "paused";
    case BgCard::LeftMatch: return "left_match";
    case BgCard::LeftRoom: return "left_room";
    case BgCard::RoomClosed: return "room_closed";
  }
  return "?";
}

class BgPolicy {
 public:
  static bool room_match(const BgView& v) { return is_session_state(v.state) && (v.kind == MatchKind::Room || v.net_seat); }
  static bool local_match(const BgView& v) {
    return is_session_state(v.state) && !v.net_seat && (v.kind == MatchKind::Single || v.kind == MatchKind::Party);
  }

  BgOut step(const BgView& v) {
    BgOut o;
    if (v.bg < 0) return o;   // the host never reports a background: off
    const bool started = (v.bg == 1 && !on_) || (seq_seen_ && v.seq != seq_ && !on_);
    seq_ = v.seq;
    seq_seen_ = true;
    const bool in_room = room_match(v) || (v.state == AppState::Room && v.room_present);
    if (started) {
      on_ = true;
      card_ = BgCard::None;   // a card of the last episode still up (hidden again at once) gives way to this episode's
      room_at_start_ = in_room;
      since_ = last_now_ > 0 ? last_now_ : v.now;   // the last frame on screen (a background between two frames counts too)
      lan_host_ = v.own_lan_server && v.room_present && v.mode == RoomMode::Lan;
      closing_ = false;
      server_stop_sent_ = false;
      left_match_ = false;
      leave_at_ = -1;
      ++episodes_;
    }
    last_now_ = v.now;
    if (!on_ && v.bg == 2 && local_match(v) && v.state == AppState::Match) {   // [Q-IOS1] interrupted: paused as with Tab
      o.add(UiActionKind::MenuOpen);
      raise(BgCard::Paused);
    }
    if (!on_) return o;
    const double away = v.now - since_;
    away_s_ = away;
    // a local game pauses at once (the Tab menu; also when it reaches its match screen only now, e.g. from Booting); an open Tab
    // menu has paused it already
    if (local_match(v) && v.bg == 1 && v.state != AppState::Booting) {
      if (v.state == AppState::Match) o.add(UiActionKind::MenuOpen);
      raise(BgCard::Paused);
    }
    if (in_room && !closing_) {
      const double grace = room_match(v) ? kBgMatchGraceS : kBgRoomGraceS;
      if (away >= grace) {
        if (lan_host_) {
          closing_ = true;
        } else if (room_match(v)) {
          if (!left_match_) {
            left_match_ = true;
            leave(o, v);
            raise(BgCard::LeftMatch);
          }
        } else {
          leave(o, v);
          raise(BgCard::LeftRoom);
        }
      }
    }
    // the room went while the process was frozen (the lobby drops a seat that does not poll for 25 s): the same card as a leave
    if (!in_room && room_at_start_ && !lan_host_ && away >= kBgRoomGraceS) raise(BgCard::LeftRoom);
    if (closing_) {
      raise(BgCard::RoomClosed);
      if (in_room) {
        leave(o, v);   // a match ends first (the room stays), then the room is left: one step a frame
      } else if (v.own_lan_server && !server_stop_sent_) {
        server_stop_sent_ = true;
        o.add(UiActionKind::StopLanServer);
      }
      if (!in_room && (server_stop_sent_ || !v.own_lan_server)) closing_ = false;
    }
    // back on screen and nothing left to do (a step taken in the last second may need a follow-up: a match left after a frozen
    // stretch longer than the Room screen's grace leaves the room on the next frames too)
    if (v.bg == 0 && !closing_ && (leave_at_ < 0 || v.now - leave_at_ > 1.0)) on_ = false;
    return o;
  }

  // the card to show now: only on screen, never while a step is still being taken
  BgCard card(const BgView& v) const { return (v.bg == 0 && !closing_) ? card_ : BgCard::None; }
  void dismiss() { card_ = BgCard::None; }
  bool away() const { return on_; }
  double away_s() const { return away_s_; }
  unsigned episodes() const { return episodes_; }

 private:
  void raise(BgCard c) {
    if (uint8_t(c) > uint8_t(card_)) card_ = c;
  }
  // "Odadan çık": at most one every 0.5 s (the app needs a frame to leave a match, then the room)
  void leave(BgOut& o, const BgView& v) {
    if (leave_at_ >= 0 && v.now - leave_at_ < 0.5) return;
    leave_at_ = v.now;
    o.add(UiActionKind::LeaveRoom);
  }

  bool on_ = false, seq_seen_ = false, lan_host_ = false, closing_ = false, server_stop_sent_ = false, left_match_ = false;
  bool room_at_start_ = false;
  unsigned seq_ = 0, episodes_ = 0;
  double since_ = 0, last_now_ = 0, leave_at_ = -1, away_s_ = 0;
  BgCard card_ = BgCard::None;
};

}  // namespace blt2::ui
