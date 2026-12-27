// app20/tests/ui_host/sonan_sim.h -- [B12] the Son An prototype's ROM-free stand-in battle for ui_host --sonan-sim
// (docs/v31/w1_SONAN.md): procedural DS frames (a checkerboard field, eight coloured stand-in bombers on fixed paths,
// three of them die), the RAM snapshot that goes with them, then the round-end waiting screen. Never a game frame.
#pragma once

#include <cstdint>
#include <vector>

#include "ui/ui_input.h"

namespace blt2::tools {

// Frame `frame` of the simulation: battle while frame < battle_frames, the round-end screen after it. Writes the two
// 256x192 screens (0xAARRGGBB) and sets in.match.ram / in.match.ok_wait / in.timing.time_s (frame / 60). `base_ok` is
// the state file's ok_wait (used for the round-end screen when it is active, else a single-player-like default).
void sonan_sim_frame(int frame, int battle_frames, const UiOkWait& base_ok, UiFrameInput& in, std::vector<uint32_t>& top,
                     std::vector<uint32_t>& bottom, int survivors = 0, int players = 8, int win_mask = -1, bool win_valid = true, int killers = 0);
// [SONAN-35] `survivors` 1..7: slots 0..survivors-1 live to the end, the others die one by one; 0: the old table (slots 2, 5, 7).
// [3.6 D-SAHIP-CEVAP K9] `killers` (needs the tracker's part, win_mask != -1; main.cpp turns a plain 0.. into a draw): who killed the dead seats, in the
// order they die: 0 = nobody (death_killer stays -1); 1 = a mix (the 1st dead seat is killed by seat 0, the 2nd by its own bomb, the 3rd by no player,
// then again); 2 = every dead seat killed by the last seat (players - 1); 3 = every dead seat killed by its own bomb.
// The round counts as decided in.match.ram.decided from 72 frames before `battle_frames` (the survivors' last second).

}  // namespace blt2::tools
// [SONAN-DAR] `players` 1..8: only slots 0..players-1 exist (n_players = players); a board with 1, 2, 4, 7 or 8 clips. `survivors` K: slots 0..K-1 live
// (K >= players: all alive).
// [3.6 D-SONAN, O-036] `win_mask` -1: the scorecard's fields stay as the state file has them. >= 0: the stand-in battle also plays the tracker's
// part: round key 0x0100 (game 1, round 0) open while the battle runs, closed with the winners mask `win_mask` (bit s = seat s won; 0 = a draw)
// when the round-end screen begins (`win_valid` false: a round the game did not decide). -2: the round opens and closes but no result is
// recorded (a station that came in after the round).
