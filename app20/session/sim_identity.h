// app20/session/sim_identity.h -- [REPLAY-SIMID] the simulation identity of a build (docs/v35/REPLAY-SIMID.md).
//
// A recording plays wherever the code that turns its recorded input into the emulated game's state is the same: the
// simulation identity, not the room identity (owner, 23 Nov 2026). It is made of
//   sim static   BLT2_SIM_STATIC (app20/cmake/blt2_sim_identity.cmake: the IN files, the core commit and patch series,
//                the engine policy; generated header blt2_sim_identity.h)
//   rom          the ROM the build plays (the European image's SHA-1)
//   guest lines  the class identity's canonical text without its first line and its "static=" line: engine / JIT class,
//                renderer, guest pins, BIOS and firmware hashes (session/net_identity.cpp)
// sim_class = SHA-256 of that text (device recordings: the class analogue); sim_watch = SHA-256 of the same text without
// the bios9 / bios7 lines (server recordings: the watch-identity analogue, SEY_PROTOCOL §3; its first 16 hex = "sim8").
// A build without the generated header (a host build of another platform that does not run the script) has no sim static:
// every function then returns empty strings and the replay code keeps the room-identity rule (nothing changes there).
#pragma once

#include <string>

namespace blt2::session {

struct SimIds {
  std::string sim_static;   // 64 hex, or "" (no simulation identity in this build)
  std::string sim_class;    // 64 hex, or ""
  std::string sim_watch;    // 64 hex, or ""
};

// the build's simulation static ("" when the build has none)
const std::string& sim_static_identity();
// The ids of a class identity (64 hex) with its canonical text (blt2id::canonical() at the time) and the ROM's SHA-1 (hex).
// Remembered per class, so sim_ids_for() can answer later without a console (the app's replay list, its server list).
SimIds sim_ids_of(const std::string& class_id, const std::string& canonical_text, const std::string& rom_sha1);
// the canonical simulation text (tests and --print-identity)
std::string sim_text_of(const std::string& canonical_text, const std::string& rom_sha1);

}  // namespace blt2::session
