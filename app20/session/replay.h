// app20/session/replay.h -- [v22-replay] the session side of match replays (docs/V22_REPLAY_WIRE.md). Session-internal:
// emu_session.cpp is the only caller. One instance per process (like the core); every function runs on the emulation
// thread.
//
// What it does
//  * Mirror: it watches what layer C takes from its wmnet client (wmnet::set_ds_tap: every set handed out, every DsOpen
//    event) and every WM_StepDataSharing (the adapter's Step hook: a result of 0 = one set consumed). Layer C consumes the
//    sets it took strictly in (ds_epoch, n) order and drops a stale one, so the set behind each consumption is known
//    without reading layer C's state. Recording and playback both use it (marks, digest, progress).
//  * Record (room / party sessions, SessionConfig::replay_sink): every set handed to layer C goes to the sink (the .blt2rep
//    ticks) once layer C consumed it or a later set; the sets still unconsumed when the session ends are left out
//    ([v22-polish-3] R1-1); seeds at the end of the frame of the first consumption of each DataSharing session (the E4
//    point) and at every round start (the scene 0x0210DE00 turning 0x18), marks from the scene (round start / end, match
//    end) and from the sets (an aid that left the recv_bitmap: station_left).
//  * Play (SessionKind::Replay, SessionConfig::replay_source): layer A is configured against an inert local peer (so layer
//    C runs in seq mode) and stays dormant; after frame 0 the first seed's melonDS state is loaded and layer C is handed
//    the seed's session text and a wmnet::Client over the replay peer, which serves the recorded sets in order (at most
//    4 ahead of what layer C consumed). It ends when every set was consumed, or when the file has ended and layer C has
//    consumed nothing for 60 frames (R1-1). Needs layer C's replay hook (request R1, BLT2_LAYERC_REPLAY); without it the
//    seed still loads (its RAM hash is checked against the recording) and playback stops with an error.
//  * Digest (tests, BLT2_REPLAY_DIGEST / SessionConfig::replay_digest_log): one line per consumed set with the game state
//    at the Step entry (state after the previous tick): RNG word, match tick, scene, WLWork shared records, WLWork, the
//    bombers' objects. A live run and its replay must agree on every key they share.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "session/session_api.h"

namespace melonDS {
class NDS;
}
namespace wmnet {
struct DsSet;
}

namespace blt2::session::replay_rt {

// The console and whether its ROM is the EU image the RAM addresses belong to.
struct Env {
  melonDS::NDS* nds = nullptr;
  bool rom_known = false;
};

// Room / party session, right after the console exists (core_start): registers the tap and the Step hook and hands the
// sink the identity.
void record_begin(std::shared_ptr<ReplaySink> sink, const Env& env, const std::string& static_id, const std::string& class_id,
                  bool jit);
// Replay session, before core_start: registers the inert local peer layer A's configure needs for a seq layer C.
void play_prepare(std::shared_ptr<ReplaySource> src);
// Replay session, after frame 0 of the fresh boot: loads the first seed and starts layer C on the recorded sets.
// False + *err: playback cannot start (the session raises an Error event).
bool play_start(const Env& env, std::string* err);
// [3.6 H-IZ-GUNLUK] tests: NDS_WMNET_DS_TRACE of a clean-layer build (session/ds_trace.h), written from this mirror; a no-op
// in an old-layer build (the derived layer C writes the file itself) and without the variable. False + *err: cannot write.
bool trace_open(const Env& env, std::string* err);
// tests: the digest log (both kinds); false + *err when the file cannot be written
bool digest_open(const std::string& path, const Env& env, std::string* err);

// ── [REPLAY-SP] single-player matches: an input stream instead of DataSharing sets ──────────────────────────────────
// A single-player console has no DataSharing, so the stream of a match is the console's own input: one record per emulated
// DS frame (ReplaySink::set with ds_epoch = the round's number from 1, n = 1.. within the round, frame = the DS frame
// number the frame ran as, recv_bitmap 1, data_len kStreamBytes: keys pressed u16 le (bit 0 A .. bit 11 Y), touch u8 (0/1),
// x u16 le, y u16 le, the game's main-loop iteration counter (0x0210DFA0) at the frame's VBlank point u32 le). A seed is taken at every
// round start (scene 0x0210DE00 turning 0x18) and carries no layer C session. Ticks stop at the final result scene (0x14)
// until the next round start.
// [Y-X64TEKRAR R4] The iteration counter of a tick is the one at the frame's VBlank point (the start of scanline 192, before
// the console handles the VBlank interrupt; emu_session runs a recorded or played single-player frame in two slices around it).
// The game bumps the counter, waits for a VBlank and reads the keys (PAD_Read, KEYINPUT) right after it: the first VBlank at which
// the counter shows an iteration is the one after which the game reads that iteration's keys; the further VBlanks of an
// iteration (the game still busy: lag frames) have no read. Measured on this game with melonDS's KEYINPUT read flag:
// docs/v37/Y-X64TEKRAR.md section R4.
// Playback loads the seed and then feeds the console the recorded keys and touch by the place of the frame in the game's own
// main loop, not by DS frame number: an iteration takes one or more DS frames and how many depends on the engine (GS-ENGINE,
// docs/v35/GAMESPEED.md). Each frame starts with the recorded frame after the one played last (on the engine of the recording
// that is the frame itself, so the whole frame runs with its own recorded input as live); at the VBlank point the counter
// picks the recorded frame at the same place in the same iteration (the first recorded frame of that iteration, then the
// next ones at its further VBlanks, the last one again when the playback's iteration is longer) and the console gets its
// input from there on: the keys the game reads in an iteration are the recording's of that iteration on every engine. A
// round is over when its recorded frames are used up; the next round's seed takes over.
constexpr uint16_t kStreamBytes = 11;
struct InputNow {
  uint16_t keys = 0;     // pressed keys (bit set = pressed), 12 bits
  bool touch = false;
  uint16_t x = 0, y = 0;
};
// Single session, right after the console exists: like record_begin, for an input stream.
void record_begin_single(std::shared_ptr<ReplaySink> sink, const Env& env, const std::string& static_id,
                         const std::string& class_id, bool jit);
// Replay session of an input-stream file (ReplaySource::input_stream()), before core_start.
void play_prepare_single(std::shared_ptr<ReplaySource> src);
// True while an input stream is recorded or played.
bool stream_active();
// Before every emulated frame (core_step, right before the frame runs). Recording: notes `*io` (what the console runs
// this frame with) as the frame's tick. Playing: replaces `*io` with the recorded input; false = nothing to run (the
// recording has ended: "Tekrar bitti").
bool frame_input(InputNow* io);
// [Y-X64TEKRAR R4] At the frame's VBlank point (scanline 192 starts, the interrupt not yet handled; emu_session's
// kVblankCycles), after frame_input. Recording: writes the frame's tick with the iteration counter of now. Playing: true =
// the console runs the rest of the frame with `*io` (the recorded input the game reads after this VBlank; see above), false =
// keep what frame_input gave. frame_end calls it itself for a frame that had no VBlank point.
bool frame_vblank(InputNow* io);

// After every emulated frame (core_step's frame loop).
void frame_end(const Env& env);

// Playback: what core_step runs now. frames = 0 with paused: no frame (the paused path); fast: drop the audio of these
// frames and pace presents at 60 Hz; seeking: run unpaced until play_stop_early() says stop.
struct StepPlan {
  uint32_t frames = 1;
  bool paused = false;
  bool fast = false;
  bool seeking = false;
};
StepPlan play_plan();
bool play_stop_early(double elapsed_ms);   // inside the frame loop: the seek budget is spent or the target is reached
bool take_state_loaded();                   // a seed was loaded since the last call (restart the audio queue)
std::string play_error();                   // why playback stopped ("" = it did not)

bool recording();
bool playing();
std::string debug_json();   // the `replay` debug command

// teardown: the tap, the hook, the peers, the client, the digest file; everything back to a fresh process
void reset();

// ── [DURUM-CEKIRDEK] what the round-start state transfer (session/durum.cpp) reads from here ──────────────────────
// The tap and the Step hook on (idempotent): the last consumed set is known in every live session, recording or not.
void mirror_on(const Env& env);
// The last set layer C consumed (false: none yet).
bool last_key(uint32_t* ds_epoch, uint32_t* n);
// Every set layer C takes (the tap), after the mirror noted it; nullptr = none.
void set_set_observer(void (*fn)(const wmnet::DsSet&));
// A console state of the set key (e, n) was loaded and layer C hands the sets `refed` (their n and recv_bitmap, in
// order) again: the mirror goes back to (e, n) with those first.
void mirror_rewind(uint32_t e, uint32_t n, const std::vector<std::pair<uint32_t, uint16_t>>& refed,
                   const std::vector<wmnet::DsSet>* sets = nullptr);   // [DURUM-TEKRAR] DC-4: the handed-again sets' bytes
// tests: one line into the digest log ("L ..."; the gates' parsers read "D " lines only)
void digest_note(const std::string& line);
// The load checks of the replay path, shared: the main-RAM hash a seed's meta carries, the scheduler check (V1), the
// layer C session text's ranges (SEC-4).
uint64_t ram_hash(const melonDS::NDS* nds);
bool scheduler_ok(const melonDS::NDS* nds, std::string* why);
bool layerc_session_ok(const std::vector<uint8_t>& text, std::string* why);
// The digest fields at this point (state after the last consumed set's tick): "rng=.. tick=.. scene=.. recs=.. objs=.. wl=.."
std::string digest_fields();

}  // namespace blt2::session::replay_rt
