// app20/host/switch/entropy_switch.cpp -- the Switch's real entropy for app/ and voice/ (SW-MAC).
//
// std::random_device on devkitA64/libnx is a deterministic mt19937 (the same sequence on every console), which gave every
// install the same guest MAC. libnx randomGet() reads the kernel's random entropy (svcGetInfo RandomEntropy). The layer rules keep
// libnx out of app/ and voice/, so they call this C function (declared there under __SWITCH__).
#include <stddef.h>
#include <switch.h>

extern "C" void blt2_switch_random_bytes(void* out, size_t n) { randomGet(out, n); }
