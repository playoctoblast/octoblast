// app20/host/switch/switch_room_policy.cpp -- see switch_room_policy.h (Switch B2).
#include "switch_room_policy.h"

namespace blt2::switch_host::room {

KbdPath choose_keyboard(const KbdContext& c) {
  if (c.in_room && !c.session_live && c.inline_available && !c.force_full) return KbdPath::Inline;
  return KbdPath::FullScreen;
}

ReadyPlan plan_ready(bool in_room, bool i_am_host, bool me_ready) {
  ReadyPlan p;
  if (in_room && !i_am_host && me_ready) {
    p.unready_before = true;
    p.restore_after = true;
  }
  return p;
}

bool restore_ready_now(const ReadyPlan& p, bool same_room, bool me_ready_now) {
  return p.restore_after && same_room && !me_ready_now;
}

PauseVerdict judge_pause(double gap_s, bool room_match_live, bool in_room) {
  PauseVerdict v;
  v.log = gap_s >= kPauseLogSec;
  v.k1_dropped = room_match_live && gap_s >= kK1DropSec;
  v.lobby_seat_lost = in_room && gap_s >= kLobbyStaleSec;
  return v;
}

GapVerdict judge_gap(const GapInput& in) {
  GapVerdict v;
  const double construct = in.construct_s > 0.0 ? in.construct_s : 0.0;
  v.log = in.gap_s >= kPauseLogSec;
  v.construct = v.log && construct > 0.0;
  v.other_s = in.gap_s > construct ? in.gap_s - construct : 0.0;
  v.other_logged = v.other_s >= kPauseLogSec;
  v.k1_dropped = in.room_match_live && v.other_s >= kK1DropSec;
  v.lobby_seat_lost = in.in_room && in.gap_s >= kLobbyStaleSec;
  // [v3 T1] role-aware: the same thresholds, read for what this station was
  v.client_k1 = v.k1_dropped && in.role == GapRole::Client;
  v.parent_dropped = v.k1_dropped && in.role != GapRole::Client;
  v.server_lost = in.role == GapRole::ParentServer && in.in_room && v.other_s >= kK1DropSec;
  v.owner_moved = v.lobby_seat_lost && in.room_owner;
  return v;
}

GapRole gap_role(bool match_parent, bool server_here) {
  if (server_here) return GapRole::ParentServer;
  return match_parent ? GapRole::Parent : GapRole::Client;
}

const char* gap_role_name(GapRole r) {
  switch (r) {
    case GapRole::Client: return "member";
    case GapRole::Parent: return "parent";
    case GapRole::ParentServer: return "parent+server";
  }
  return "?";
}

}  // namespace blt2::switch_host::room
