// E6 shim of runner/src/hle_vector_math.h: only nds_hle::finish, which a
// layer-C handler calls to return from the replaced routine. Under H1 the
// return is published by the trap dispatcher (e6/src/h1_hook.cpp) from
// g_cpu after the handler: R15 = LR (ARM/Thumb by bit 0), plus the cycles.
#pragma once
#include <cstdint>
#include "runtime_arm.h"
void e6_h1_finish(uint32_t cycles);
namespace nds_hle {
inline void finish(uint32_t cycles) { e6_h1_finish(cycles); }
}
