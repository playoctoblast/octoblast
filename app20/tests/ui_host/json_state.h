// app20/tests/ui_host/json_state.h -- UiFrameInput states from JSON files (tests/ui_host/states/*.json; owner: track B).
//
// A state file names a C++ fixture as its base and overrides fields by their UiFrameInput path:
//
//   { "base": "room", "state": "room",
//     "settings": { "language": "en", "fps_counter_on": true },
//     "room": { "i_am_host": false, "members": [ {"present": true, "name": "Şule"} ] },
//     "problem": { "code": "local_network", "title": ["Yerel ağa erişim izni yok", "No permission ..."] } }
//
// Objects merge into the base; arrays of objects edit the element at that index (growing the vector); "toasts": [] or
// any array given as [] clears it. Enums are written by name (snake_case, as below), UiText as "same" or [tr, en].
// Unknown keys fail the load (a typo must not silently produce a different screenshot).
#pragma once

#include <string>

#include "ui/ui_input.h"

namespace blt2::tools {

// [3.6 D-SONAN] a state file may ask for the ROM-free Son An stand-in battle (ui_host --sonan-sim) itself, so the PNG gate (ekran_gate.sh,
// which passes only --shot) renders the board too: "sonan_sim": { "frames": 600, "survivors": 2, "players": 8, "winners": 4, "decided": true }
// (winners: the round's winners mask, -1 keeps the scorecard of the state file, -2 a round with no result; decided false: an undecided round).
struct SonanSimSpec {
  bool set = false;
  int frames = 600, survivors = 0, players = 8, winners = -1, killers = 0;   // killers: [3.6 D-SAHIP-CEVAP K9] sonan_sim.h
  bool decided = true;
};
const SonanSimSpec& state_sonan_sim();   // of the last state file loaded

// Loads `path` into `out` (base fixture + overrides). Returns false and fills `error` on a parse error / unknown key.
bool load_state_file(const std::string& path, UiFrameInput& out, std::string* error);

}  // namespace blt2::tools
