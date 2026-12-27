// app20/host/switch/hosting_knobs.h -- [v3 stage 4] ruling 69 (docs/V3_HOST_ROUNDOK_PLAN.md §4, §6): one hosting knob of the
// Switch from its build default (CMake BLT2_SWITCH_INET_HOST / BLT2_SWITCH_LAN_HOST) and the NRO file name's tokens.
// The "on" token turns it on, the "no" token turns it off and wins over both (the way back, e.g. octoblast_noinethost.nro).
// Tokens are whole '_'/'-'/'.'-separated words of the file name (sw2d_perf.h name_has_token). Host tests:
// tests/test_hosting_knobs.cpp. host/switch only: no room identity input.
#pragma once

#include "sw2d_perf.h"

namespace blt2::switch_host {

inline bool hosting_knob(bool build_default, const char* nro_path, const char* on_token, const char* off_token) {
  return (build_default || perf::name_has_token(nro_path, on_token)) && !perf::name_has_token(nro_path, off_token);
}

}  // namespace blt2::switch_host
