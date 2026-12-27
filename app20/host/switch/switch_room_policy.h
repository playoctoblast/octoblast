// app20/host/switch/switch_room_policy.h -- Switch B2: the host's decisions for rooms (docs/SWITCH_B2.md,
// docs/SWITCH_PHASE_B.md). Portable (no libnx, no SDL, no ImGui) so the host tests run them on the desk.
//
//   * Keyboard: in a room (the lobby polls, a Launch can arrive any frame) a text field opens libnx's INLINE keyboard,
//     which leaves the main loop running; elsewhere, or when the inline keyboard is unavailable (or the NRO name says
//     "kbdfull"), the full-screen swkbdShow, which blocks the main loop until it closes.
//   * Auto-unready (the fallback, SWITCH_PHASE_B.md 2): before a full-screen keyboard in a room, a joiner who is ready
//     sends "not ready" and gets it back when the keyboard closes, if the room is still the same and nothing else
//     changed it meanwhile.
//   * K1 pause watch: HOME and sleep suspend the whole process (libnx default focus mode), like a SIGSTOP. A pause of
//     t_drop (5 s) or more in a room match means the relay dropped this station and the match went on for the others
//     (PLAN 8.1 K1; docs/WP4_K1.md gate D: the dropped station then takes the game's own error path alone); a pause of
//     25 s or more in a room means the lobby dropped the seat (net/blt2-net lobby.rs stale_secs).
#pragma once

#include <cstdint>

namespace blt2::switch_host::room {

enum class KbdPath : uint8_t { FullScreen, Inline };

struct KbdContext {
  bool in_room = false;          // UiRoom::present: a lobby room (the Room board, or Ayarlar/Kontroller opened from it)
  bool session_live = false;     // a session exists (Booting / Match): no keyboard at all there (rule 1)
  bool inline_available = true;  // the inline keyboard started (or was never tried) and has not failed in this run
  bool force_full = false;       // NRO name token "kbdfull" (the fallback test)
};

KbdPath choose_keyboard(const KbdContext& c);

struct ReadyPlan {
  bool unready_before = false;   // send SetReady(0) before the keyboard opens
  bool restore_after = false;    // send SetReady(1) after it closes (subject to restore_ready_now)
};

ReadyPlan plan_ready(bool in_room, bool i_am_host, bool me_ready);
// after the keyboard closed: restore only in the same room, while still not ready (a change made elsewhere wins)
bool restore_ready_now(const ReadyPlan& p, bool same_room, bool me_ready_now);

constexpr double kPauseLogSec = 1.0;      // a frame gap this long is logged
constexpr double kK1DropSec = 5.0;        // wmnet t_drop: the relay drops a silent station (K1 statue for the others)
constexpr double kLobbyStaleSec = 25.0;   // the lobby drops a member that did not poll for this long

struct PauseVerdict {
  bool log = false;
  bool k1_dropped = false;        // a room match was running: the relay has dropped this station
  bool lobby_seat_lost = false;   // in a room: the lobby has dropped the seat as well
};

PauseVerdict judge_pause(double gap_s, bool room_match_live, bool in_room);

// KS-BOOT (v3 Switch polish, docs/V3_SWITCH_POLISH.md §5): a frame gap partly explained by the host itself. A match
// start builds the session on this loop (start_session: 5.2-5.6 s in a room on the console, 4.2 s alone, RC1 and RC2), so
// the next frame gap is busy time, not a suspension, and this station links to the relay only after it. judge_pause
// read every such gap as HOME or sleep and logged "the relay has dropped this station" at each room match start. Here
// K1's t_drop is judged on the part of the gap the construct does not explain; the lobby seat on the whole gap (the lobby
// is polled from this loop either way). Log only: K1 itself (the relay, the session) is unchanged.
// [v3 T1] ruling 69 (F3-2 together with F2 S7): what this station was when the gap began. K1 covers a member that is not
// the parent. A suspended parent (a Switch that hosts an İnternet room, or a LAN room a desktop serves) is not a K1 statue:
// the relay ends the match for everyone (parent_gone) or, with F2's host migration, keeps it going with a host statue.
// A parent that also runs the LAN room's server in this process (F4, not in this build) takes the server down with it.
enum class GapRole : uint8_t {
  Client,         // a room member that is not the match's parent (the B2 K1 case; also every station outside a room)
  Parent,         // the match's parent, the room's server elsewhere (VPS, or a desktop's LAN server)
  ParentServer,   // the parent and the LAN room's server in this process
};
// server_here wins: losing the room's server matters more than the parent role
GapRole gap_role(bool match_parent, bool server_here);
const char* gap_role_name(GapRole r);

struct GapInput {
  double gap_s = 0.0;            // the frame gap
  double construct_s = 0.0;      // of it, the time start_session ran on this loop (0: no session start in that frame)
  bool room_match_live = false;  // a room match session exists (Booting / Match)
  bool in_room = false;          // UiRoom::present
  GapRole role = GapRole::Client;   // [v3 T1] what this station was in the room / match
  bool room_owner = false;       // [v3 T1] UiRoom::i_am_host before the gap (the lobby's owner)
};

struct GapVerdict {
  bool log = false;              // the gap is logged (>= kPauseLogSec)
  bool construct = false;        // a session start is part of the gap: "blocked by the session construct", not "paused"
  double other_s = 0.0;          // the gap minus the construct: HOME, sleep or the system
  bool other_logged = false;     // that remainder alone is long enough to log
  bool k1_dropped = false;       // a room match and other_s >= t_drop (the relay dropped this station, any role)
  bool lobby_seat_lost = false;  // in a room and the whole gap >= the lobby's stale time
  // [v3 T1] role-aware (log only)
  bool client_k1 = false;        // k1_dropped as a member: the K1 statue, the match went on for the others (B2's line)
  bool parent_dropped = false;   // k1_dropped as the parent: parent_gone for everyone, or F2's host statue
  bool server_lost = false;      // ParentServer in a room and other_s >= t_drop: the room's server was suspended too
  bool owner_moved = false;      // the room's owner and the lobby dropped the seat: the lobby hands the room on
};

GapVerdict judge_gap(const GapInput& in);

}  // namespace blt2::switch_host::room
