// app20/session/durum.h -- [DURUM-CEKIRDEK] round-start state transfer, the session core (O-033; docs/v36/DURUM-CEKIRDEK.md,
// design docs/v36/E-DURUM-TASARIM.md §6 row 1). Session-internal: emu_session.cpp is the only caller. One instance per
// process (like the core); every function except offer() and latest() runs on the emulation thread.
//
// OFF by default (CLAUDE.md: a new network path behind a flag): nothing here runs unless BLT2_DURUM=1 (or set_enabled),
// and with it off the session behaves exactly as without this file.
//
// Host side: at the end of the frame whose scene turned R (battle, 0x18: a round start) or J (Results, 0x13), keyed by the
// last consumed set (epoch, n) and only when layer C is exactly there, the console state + layer C's session text + a
// meta text are taken (~3 ms on the emulation thread); a worker thread builds the containers (durum_box.h): R = a full
// state (the base), J = a delta against the round's R (zstd patch-from). latest() hands them to DURUM-ROLE.
//
// Joiner side: offer() takes containers (a base, then a J delta); a worker opens and checks them (identity, caps, sha256).
// At the end of a frame whose last consumed set is at or past the J's key, the state is loaded into the LIVE session:
// state_guard, the scheduler check, the main-RAM hash, then layer C goes on from the state's session text on the live
// client (clean layer: share_live_attach) with the sets this station had consumed since J handed again. A refused or
// failed load leaves the session as it was (the console's own state is restored when the load had already changed it).
// After a load the save is detached (read-only) and the profile-name rule is off (design §3.6 item 5).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "session/replay.h"

namespace blt2::session::durum_rt {

// What the session tells the core at create.
struct Begin {
  bool live = false;   // a live room member / Party session (never a replay, a spectator's rebuild or single player)
  bool host = false;   // the room's host (it gives the state: captures at J and R)
  std::string static_id, class_id, game_sha1;   // the identity a container must name
  std::function<void(bool jit)> set_engine;     // the engine fallback after a load (BLT2_DURUM_ENGINE round / session / flip)
  std::function<void()> before_load;            // read-only save, profile-name rule off (§3.6 item 5)
  // [3.6 DURUM-UYGULAMA, H-146] the app blob (session/durum_app.h): the Maç Karnesi tally's bytes taken with every J the host
  // builds, and put back on a station that loaded the host's J (false = refused: the card goes on as it was); the card's
  // digest (both sides log it at every round boundary: the gates compare it between stations). Empty = no app blob.
  std::function<std::vector<uint8_t>()> karne_save;
  std::function<bool(const uint8_t*, size_t)> karne_restore;
  std::function<uint64_t()> karne_fnv;
  std::function<uint32_t()> karne_serial;   // the tracker serial UiKarne::tracker shows (the bets' board waits for it)
};

bool enabled();                 // BLT2_DURUM=1 / set_enabled(true); read at begin()
void set_enabled(bool on);      // for the platform hosts (DURUM-UYGULAMA); default off
void begin(const replay_rt::Env& env, const Begin& b);
void frame_end(const replay_rt::Env& env);   // after every emulated frame of a live session (after replay_rt::frame_end)
uint32_t extra_frames();        // catch-up frames to run in this present (the sets handed again after a load)
std::string debug_json();       // the `durum` debug command
void reset();                   // teardown: the worker joined, everything back to a fresh process

// ── the transfer seams (DURUM-ROLE / DURUM-YOLLAR; the test entry uses them too) ──
// offer() and latest() may be called from any thread, also while the emulation thread runs begin() or reset(): they take
// the worker under a lock and hold a reference for the call (a session that ends meanwhile cannot free it under them).
// Outside a durum session (flag off, before begin(), after reset()) they return false.
// Joiner: a container received (a full base or a J delta); the worker opens it. false = refused at once (too large, too
// many waiting, no durum session).
bool offer(std::vector<uint8_t> container);
// Host: the newest containers the worker built (`full` = the base: the last R; `delta` = the last J against it).
struct Latest {
  std::vector<uint8_t> base, delta;
  uint32_t base_epoch = 0, base_n = 0, delta_epoch = 0, delta_n = 0;
  // [G-SUNUCU-NOKTA] the replay point of the newest round start (set_points_wanted): the same state as `base`, as a delta
  // against the previous round start of the session (empty: not wanted, the session's first round start, or it failed)
  std::vector<uint8_t> point;
  uint32_t point_epoch = 0, point_n = 0;
};
// [G-SUNUCU-NOKTA] the host's uploader talks to a server that keeps round points: from the next round start on, the worker
// also builds the replay point (a second container of the same R, a delta against the previous R; ~50 ms on the worker,
// nothing on the emulation thread). Any thread; default off; reset() turns it off.
void set_points_wanted(bool on);
bool latest(Latest* out);
// [3.6 DURUM-UYGULAMA] a number that changes whenever latest() would give a new container (0 = none yet); any thread
uint64_t latest_serial();

// [3.6 DURUM-UYGULAMA] the joiner's side as the seed agent (session/durum_link.cpp) and the app see it; any thread.
struct Progress {
  bool on = false;                   // a durum session runs
  uint64_t offered = 0, bases = 0, opened = 0, loads = 0, load_fail = 0, refused = 0;
  uint32_t load_e = 0, load_n = 0;   // the key of the newest load (loads > 0)
  std::string last_refusal;
};
bool progress(Progress* out);
// The app's part of the host's app blob (the bets' board text; session_api.h durum_set_app_part): taken into every J.
void set_app_part(const std::string& text);
// After a load: the app part that came with the J (once); session_api.h durum_take_loaded.
bool take_loaded_app_part(std::string* out, uint32_t* tracker = nullptr);
// The host's OK hold (session_api.h durum_set_ok_hold): emu_session masks its A and touch on the waiting screen while on.
void set_ok_hold(bool on);
bool ok_hold();

// The engine rule after a load (design §2.5, H-264): which engine the round a newcomer loads into runs.
//   "keep"    the session's engine (the default everywhere: JIT↔interpreter cross-loads measured on Apple Silicon,
//             E-DURUM-TASARIM X1–X3, and between arm64 and x86-64 both ways, DURUM-CIHAZ §3)
//   "round"   the interpreter until the next round start, then the session's engine again
//   "session" the interpreter for the rest of the session (the x86-64 default before DURUM-CIHAZ)
// One setting: BLT2_DURUM_ENGINE, or set_engine_rule().
void set_engine_rule(const std::string& rule);
// ── [DURUM-YOLLAR] the rebuild newcomer (docs/v36/DURUM-YOLLAR.md; DURUM-CEKIRDEK §4.1, H-281) ──
// A returning player or a newcomer for a seat rebuilds the match as a HOST-SEAT copy (spect_session.cpp) and holds the
// relay's DataSharing open back while its seed agent brings the host's base and J. Its core is begun with Begin::live (the
// spectator rebuild's session kind); its frames do not run durum frame_end. rebuild_load (emulation thread, between
// frames, while the rebuild holds): the newest opened J goes in with nothing to hand again (the rebuild consumed no set of
// the room), and layer C takes the state's binding ("opened by state", share_core live_attach). true + *e / *n: that J is
// LOADED (the rebuild serves the room's sets from n + 1 on); false: nothing opened yet, or the load was refused / failed
// (Progress::load_fail grows; the console is as it was: the rebuild then plays from set 0).
bool rebuild_load(uint32_t* e, uint32_t* n);
// ── [G-SUNUCU-NOKTA] the server replay's round points (docs/v36/G-SUNUCU-NOKTA.md) ──
// The server-replay rebuild jumps to a round start: `chain` = the point's containers from the server's .b5p, the full one
// first, then each delta against the one before (replay_points.rs Points::chain). The worker opens them one after the other
// (identity, caps, sha256; each delta against the state before it); the last becomes the opened state that rebuild_load
// loads (a "J" of that key). false = refused at once (no durum session, an empty chain); a chain that fails to open leaves
// nothing to load (Progress::refused grows).
bool offer_chain(std::vector<std::vector<uint8_t>> chain);
bool rebuild_pending();   // an opened J waits for rebuild_load (emulation thread)
// The rebuild's word that the loaded J's READY may go (its seat is live, or given): the seed agent sends READY for exactly
// this key and only once (A-079). Any thread; 0 = not yet. Cleared by reset().
void allow_ready(uint32_t e, uint32_t n);
uint64_t ready_allowed();   // (e << 32) | n

}  // namespace blt2::session::durum_rt
