// app20/app/durum_rules.h -- [3.7 R-DURUM] two pure rules of the round-start state transfer (docs/v37/R-DURUM.md), std
// only so that app_tests check them without a relay:
//   * ok_hold: the host's held OK on a Results screen (app/app_state.cpp durum_tick; H-373 DURUM-OK-TEKRAR-TUTMA);
//   * ready_bad_ends: whether a READY_BAD ends a newcomer's transfer (session/durum_link.cpp; H-377 DURUM-READYBAD-YARIS).
// Neither changes a byte on the wire: both read the lobby's SeedState and the relay's STATUS records as 3.6 sends them.
#pragma once

#include <algorithm>
#include <cstdint>
#include <map>

namespace blt2::durum_rules {

// The held OK (ruling 287 items 1 and 4). While Results is up (the uploader's newest container is a J) and a granted / sent
// newcomer or returning player is not READY yet, the host's A on Results does not reach the game, at most kHoldCapS after
// that screen's J. The cap runs from the J for every newcomer, never from its grant: the relay's own cap is one minute from
// the J it stored (net/blt2-net relay_seed.rs seed_grant / seed_new_j, the lansrv twin the same), so a grant later on the same
// Results screen gets only the rest of that minute, and a grant after it waits for the next round's J, which comes only once
// the host's OK has started that round. Counting from the grant (3.6) held the OK up to 65 s again for every return on the
// same screen (P20-HELD) and 65 s for a return the relay had already put off to the next round. Now one Results screen holds
// the OK at most kHoldCapS in all, however often anybody leaves and comes back. The 5 s over the relay's minute cover the
// J's upload and the 0.4 s SeedPoll.
constexpr double kHoldCapS = 65.0;
constexpr double kHoldShownS = 60.0;   // the card's countdown: the relay's minute

struct Hold {
  bool on = false;
  double left_s = 0;   // the card's seconds left
};

// t: now; j_t: when this app saw the screen's J (the uploader's J count grew); on_results: the newest container is a J;
// waiting: a granted / sent newcomer is not READY yet (the lobby's SeedState).
inline Hold ok_hold(double t, double j_t, bool on_results, bool waiting) {
  Hold h;
  if (!on_results || !waiting || t - j_t >= kHoldCapS) return h;
  h.on = true;
  h.left_s = std::max(0.0, kHoldShownS - (t - j_t));
  return h;
}

// [3.7 N-CILA] whom the held OK waits for (spect index -> when this app first saw it granted): the one that waits longest, so the card's
// name stays with it when a second one comes (R-DURUM REV-1: it was the lowest index). One first seen after the relay's minute is put
// off to the next round by the relay already: the OK is not held for it (R-DURUM-1: up to 5 s for nothing, the card at 0). -1 = nobody.
inline int held_for(const std::map<int, double>& granted_since, double j_t) {
  int who = -1;
  double first = 0;
  for (const auto& [spect, t] : granted_since)
    if (t - j_t < kHoldShownS && (who < 0 || t < first)) {
      who = spect;
      first = t;
    }
  return who;
}

// [3.7 N-CILA] N-HOSTDONUS KI-2, the newcomer's side: a server older than 3.7 never says that the room's host stopped sending its states.
// The room list does: a running match whose uploader is registered carries the feature "seed" (3.6 and 3.7). Asked only after
// kLookAfterS of waiting, every kLookEveryS; when the running match has been without the feature for kNoSeedS (a host that lost its
// registration registers again within about 5 s), no state will come: the transfer is given up and the match is played from the start.
constexpr double kLookAfterS = 10.0, kLookEveryS = 5.0, kNoSeedS = 15.0;
struct NoSender {
  double wait_t = -1, look_t = -1, missing_t = -1;
  // one tick: `waiting` = the transfer waits for a state. true = ask the room list now
  bool look(double t, bool waiting) {
    if (!waiting) {
      *this = NoSender{};
      return false;
    }
    if (wait_t < 0) wait_t = t;
    if (t - wait_t < kLookAfterS || (look_t >= 0 && t - look_t < kLookEveryS)) return false;
    look_t = t;
    return true;
  }
  // the list's word on the room; true = give up. `running` false (the room is not listed, or no match runs): no verdict
  bool seen(double t, bool running, bool seed) {
    if (wait_t < 0) return false;
    if (!running || seed) {
      missing_t = -1;
      return false;
    }
    if (missing_t < 0) missing_t = t;
    return t - missing_t >= kNoSeedS;
  }
};

// READY_BAD. The relay answers a READY that is not for the joiner's current J with READY_BAD (once per state; SEED-KUYRUK
// H-304). A READY the newcomer sent just before the relay's MISSED (the one-minute cap or a round start came first) arrives
// after that MISSED and is answered READY_BAD behind it. The MISSED has already sent the newcomer back to wait for the next
// round's base and J (nothing offered, no READY out), so that READY_BAD is stale: the newcomer keeps waiting and tries the
// next round like after a plain MISSED, instead of giving the state transfer up (3.6 fell back to the rebuild from set 0
// there). Only a READY_BAD for the READY it has out now, for the J it offered (same key), ends the transfer. It sends one READY
// per offered J and none after a MISSED, so ignoring the stale answer never makes it send the stray second READY the relay
// treats as a protocol error.
//   ready_out: a READY is out for the J offered now (out_e / out_n); bad_e / bad_n: the key the READY_BAD carries.
inline bool ready_bad_ends(bool ready_out, uint32_t out_e, uint32_t out_n, uint32_t bad_e, uint32_t bad_n) {
  return ready_out && out_e == bad_e && out_n == bad_n;
}

}  // namespace blt2::durum_rules
