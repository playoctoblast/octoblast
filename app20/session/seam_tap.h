// seam_tap.h -- optional debug tap at the seams of the WM layers (3.7 V-SABIT, ruling 353).
//
// The session calls these hooks where control and data cross into and out of the WM layers: IPC FIFO words handed to
// layer A and injected by it, layer A's scheduler events and the deadline it asks for, the three layer C call sites,
// the guest memory accesses the layers make through the shim bus, and once per emulated frame after it completed.
//
// A developer tracer may implement this interface; it is not part of the published source. Every build without it
// links session/seam_tap_null.cpp: g_on stays false, so each hook is one predictable branch that is never taken and
// nothing is read, recorded or written. The hooks never change emulated state. Emulation thread only.
#pragma once
#include <cstdint>

namespace melonDS { class NDS; }

namespace seam_tap {

extern bool g_on;   // fast test for the hooks

// once, after the console exists; party_players = the Y1 party size (2..8) or 0
void open_from_env(melonDS::NDS* nds, int party_players = 0);
void close();

// activations (the seam that gave the layers control); each ends at the next one or at act_end()
void act_fifo9(uint32_t word);
void act_event();
void act_h1(int site, const uint32_t* r16, uint32_t cpsr);
void act_h1_end(int result, bool finished, uint32_t r0, uint32_t ret_pc, uint32_t cycles);
void act_end();

// guest memory through the shim bus (size 1, 2, 4; value little-endian); debug = bus_debug_* (no side effects)
void mem(bool write, uint32_t addr, uint32_t size, uint32_t value, bool debug = false);
void mem_block(uint32_t addr, const uint8_t* data, uint32_t size);   // bus_debug_copy

void inject7(uint32_t word, bool ok);
void deadline(uint64_t next);

// one call per emulated frame (after the frame completed)
void frame_digest(uint64_t screens_hash);

}  // namespace seam_tap
