// E6 shim of runner/src/state.h (only what layer A/C use).
#pragma once
#include <cstdint>
#include "runtime_arm.h"
uint8_t bus_debug_read8(int cpu, uint32_t addr);
bool bus_debug_copy(int cpu, uint32_t addr, uint8_t* dst, uint32_t size);
