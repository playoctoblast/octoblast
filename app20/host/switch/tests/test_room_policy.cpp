// app20/host/switch/tests/test_room_policy.cpp -- Switch B2: the host's room decisions (switch_room_policy.h).
#include "switch_room_policy.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                       \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                           \
    }                                                                     \
  } while (0)

using namespace blt2::switch_host::room;

void keyboard_path() {
  KbdContext c;
  CHECK(choose_keyboard(c) == KbdPath::FullScreen);   // outside a room: the full-screen keyboard, as in phase A
  c.in_room = true;
  CHECK(choose_keyboard(c) == KbdPath::Inline);       // room chat / name entry from the room: inline
  c.force_full = true;
  CHECK(choose_keyboard(c) == KbdPath::FullScreen);   // NRO token kbdfull: the fallback on purpose
  c.force_full = false;
  c.inline_available = false;
  CHECK(choose_keyboard(c) == KbdPath::FullScreen);   // the inline keyboard failed once: full-screen + auto-unready
  c.inline_available = true;
  c.session_live = true;
  CHECK(choose_keyboard(c) == KbdPath::FullScreen);   // (the host never opens one while a session runs: rule 1)
}

void auto_unready() {
  ReadyPlan p = plan_ready(true, false, true);
  CHECK(p.unready_before && p.restore_after);
  CHECK(restore_ready_now(p, true, false));           // back in the room, still not ready: restore
  CHECK(!restore_ready_now(p, false, false));         // the room changed (left, closed, another room): no restore
  CHECK(!restore_ready_now(p, true, true));           // already ready again (set elsewhere): nothing to send
  p = plan_ready(true, false, false);
  CHECK(!p.unready_before && !p.restore_after);       // not ready: nothing to take back, nothing to restore
  p = plan_ready(true, true, true);
  CHECK(!p.unready_before && !p.restore_after);       // the host has no ready toggle
  p = plan_ready(false, false, true);
  CHECK(!p.unready_before && !p.restore_after);       // outside a room
}

void pause_watch() {
  PauseVerdict v = judge_pause(0.4, true, true);
  CHECK(!v.log && !v.k1_dropped && !v.lobby_seat_lost);
  v = judge_pause(2.0, true, true);                   // a short HOME: the lockstep waited, the match resumes for all
  CHECK(v.log && !v.k1_dropped && !v.lobby_seat_lost);
  v = judge_pause(5.0, true, true);                   // t_drop reached: the relay dropped this station (K1)
  CHECK(v.log && v.k1_dropped && !v.lobby_seat_lost);
  v = judge_pause(12.0, false, true);                 // in the room board (no match): the seat survives < 25 s
  CHECK(v.log && !v.k1_dropped && !v.lobby_seat_lost);
  v = judge_pause(30.0, false, true);
  CHECK(v.lobby_seat_lost && !v.k1_dropped);
  v = judge_pause(30.0, false, false);                // single player / menus: logged only
  CHECK(v.log && !v.k1_dropped && !v.lobby_seat_lost);
}

GapVerdict gap(double gap_s, double construct_s, bool room_match, bool in_room) {
  GapInput in;
  in.gap_s = gap_s;
  in.construct_s = construct_s;
  in.room_match_live = room_match;
  in.in_room = in_room;
  return judge_gap(in);
}

// KS-BOOT: the session construct at a match start is busy time, not a suspension (console RC2: 5.2-5.6 s in a room)
void construct_gap() {
  GapVerdict v = gap(5.6, 5.55, true, true);          // the RC2 room match start: logged as a construct, no K1 line
  CHECK(v.log && v.construct && !v.k1_dropped && !v.other_logged && !v.lobby_seat_lost);
  CHECK(v.other_s > 0.04 && v.other_s < 0.06);
  v = gap(4.2, 4.18, false, false);                   // a solo party start (4.2 s): logged, nothing else
  CHECK(v.log && v.construct && !v.k1_dropped && !v.other_logged);
  v = gap(13.6, 5.5, true, true);                     // HOME during the start: 8.1 s the construct does not explain
  CHECK(v.construct && v.other_logged && v.k1_dropped && !v.lobby_seat_lost);
  v = gap(7.0, 5.5, true, true);                      // 1.5 s more: logged, below t_drop
  CHECK(v.construct && v.other_logged && !v.k1_dropped);
  v = gap(26.0, 5.5, false, true);                    // the lobby is not polled during the construct either
  CHECK(v.lobby_seat_lost);
  v = gap(0.8, 0.7, true, true);                      // a quick start: nothing logged
  CHECK(!v.log && !v.construct && !v.k1_dropped);
  v = gap(6.0, -1.0, true, true);                     // a negative construct time counts as none
  CHECK(!v.construct && v.k1_dropped);
}

// without a construct, judge_gap says what judge_pause says (the K1 pause log of B2 is unchanged)
void gap_equals_pause_without_construct() {
  const double gaps[] = {0.0, 0.4, 0.999, 1.0, 2.0, 4.99, 5.0, 12.0, 24.9, 25.0, 30.0};
  for (double g : gaps) {
    for (int m = 0; m < 2; ++m) {
      for (int r = 0; r < 2; ++r) {
        const PauseVerdict p = judge_pause(g, m != 0, r != 0);
        const GapVerdict q = gap(g, 0.0, m != 0, r != 0);
        CHECK(p.log == q.log && p.k1_dropped == q.k1_dropped && p.lobby_seat_lost == q.lobby_seat_lost);
        CHECK(!q.construct);
      }
    }
  }
}

// [v3 T1] ruling 69 (F3-2 with F2 S7): the same gap read for what this station was. Log only.
GapVerdict role_gap(double gap_s, double construct_s, bool room_match, bool in_room, GapRole role, bool owner) {
  GapInput in;
  in.gap_s = gap_s;
  in.construct_s = construct_s;
  in.room_match_live = room_match;
  in.in_room = in_room;
  in.role = role;
  in.room_owner = owner;
  return judge_gap(in);
}

void role_aware_gap() {
  CHECK(gap_role(false, false) == GapRole::Client);
  CHECK(gap_role(true, false) == GapRole::Parent);
  CHECK(gap_role(true, true) == GapRole::ParentServer);
  CHECK(gap_role(false, true) == GapRole::ParentServer);   // the server here matters more
  // a member: B2's K1 line (client_k1), nothing about a parent
  GapVerdict v = role_gap(6.0, 0.0, true, true, GapRole::Client, false);
  CHECK(v.k1_dropped && v.client_k1 && !v.parent_dropped && !v.server_lost && !v.owner_moved);
  // a Switch that hosts an İnternet room: parent_gone (or F2's host statue), never the K1 statue line
  v = role_gap(6.0, 0.0, true, true, GapRole::Parent, true);
  CHECK(v.k1_dropped && !v.client_k1 && v.parent_dropped && !v.server_lost && !v.owner_moved);
  // under t_drop: the lockstep waited, nothing dropped for any role
  v = role_gap(3.0, 0.0, true, true, GapRole::Parent, true);
  CHECK(v.log && !v.k1_dropped && !v.parent_dropped && !v.client_k1);
  // KS-BOOT: a host's own session construct is not a drop either
  v = role_gap(5.6, 5.55, true, true, GapRole::Parent, true);
  CHECK(v.construct && !v.parent_dropped && !v.k1_dropped);
  // F4's parent+server (not in this build): the server is lost after t_drop, in a match or on the room board
  v = role_gap(6.0, 0.0, true, true, GapRole::ParentServer, true);
  CHECK(v.parent_dropped && v.server_lost && !v.client_k1);
  v = role_gap(6.0, 0.0, false, true, GapRole::ParentServer, true);
  CHECK(!v.k1_dropped && !v.parent_dropped && v.server_lost);
  v = role_gap(6.0, 0.0, false, false, GapRole::ParentServer, false);
  CHECK(!v.server_lost);   // outside a room nothing is served
  // the owner on the room board for 25 s or more: the lobby drops the seat and hands the room on
  v = role_gap(30.0, 0.0, false, true, GapRole::Client, true);
  CHECK(v.lobby_seat_lost && v.owner_moved && !v.k1_dropped);
  v = role_gap(30.0, 0.0, false, true, GapRole::Client, false);
  CHECK(v.lobby_seat_lost && !v.owner_moved);
  CHECK(std::string(gap_role_name(GapRole::Parent)) == "parent");
  // the default role (member, not owner) keeps every B2 verdict and the new fields agree with k1_dropped
  const double gaps[] = {0.4, 1.0, 4.99, 5.0, 12.0, 25.0};
  for (double g : gaps) {
    for (int m = 0; m < 2; ++m) {
      const GapVerdict d = gap(g, 0.0, m != 0, true);
      CHECK(d.client_k1 == d.k1_dropped && !d.parent_dropped && !d.server_lost && !d.owner_moved);
    }
  }
}

}  // namespace

int main() {
  keyboard_path();
  auto_unready();
  pause_watch();
  construct_gap();
  gap_equals_pause_without_construct();
  role_aware_gap();
  if (g_fail) {
    std::fprintf(stderr, "room_policy: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("room_policy: OK\n");
  return 0;
}
