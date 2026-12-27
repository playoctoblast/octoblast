// app20/app/replay/sim_older.h -- [3.7 P-ANALIZ] which RELEASED older builds' room, Party and server recordings play in this one.
//
// A recording is keyed by the simulation identity of the build that made it (session/sim_identity.h); any change of an input file
// of that identity makes a new one, also when the emulated game is untouched. Owner ruling 375 wants the replays the live 3.6
// recorded to be opened and analysed here, so a released build's simulation static may be listed in sim_older.cpp. An entry is a
// claim that was CHECKED: tools/replay36_gate.py plays real recordings of that release on the released program and on this build and
// compares every digest line (rng, scene, recs, objs: ruling 133). Run it again whenever an input of
// app20/cmake/blt2_sim_identity.cmake changes; drop the entry when it fails. Single-player recordings are never covered (3.7
// changed what their input stream means: Y-X64TEKRAR).
// Outside the identity inputs on purpose: a new entry changes neither the room identity nor the simulation identity.
#pragma once

#include <string>
#include <vector>

namespace blt2::replay {

struct SimOlder {
  std::string sim_static, sim_class, sim_watch;   // 64 hex each: what a recording of that build carries
};

// The listed builds' ids for a class: `canonical` = the class identity's text (IdentityProbe::text), `rom_sha1` the ROM's. The
// text rules are session/sim_identity.cpp's; `mine` (this build's ids from session::sim_identity_for) proves that: when the same
// computation with mine.sim_static does not give mine.sim_class and mine.sim_watch, nothing is returned.
std::vector<SimOlder> sim_older(const std::string& canonical, const std::string& rom_sha1, const SimOlder& mine);

// the rule itself (tests)
SimOlder sim_older_ids(const std::string& sim_static, const std::string& canonical, const std::string& rom_sha1);

}  // namespace blt2::replay
