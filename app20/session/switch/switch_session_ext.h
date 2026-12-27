#pragma once

#include <cstddef>

namespace blt2::session::switch_ext {

// Invokes melonDS ARMJIT_Memory::HandleSwitchFault on Switch.
// Returns true if the fault was handled by JIT fastmem fallback.
bool handle_switch_jit_fault(void* libnx_exception_ctx) noexcept;

// Latches and returns true if ARMJIT_Memory::Blt2SwitchFastMemActive was ever
// non-zero during this process run.
bool poll_fastmem_ever_active() noexcept;

// v3.1 SW-1200 (docs/V31_SW1200.md): the threaded soft 2D renderer (core patch wp2/patches/0005). set_soft2d_threads
// sets the worker count of the NEXT console this process builds (melonDS::SetDefaultSoft2DThreads: 0 = the stock
// renderer, 1, 2, -1 = the record/replay path inline); active_soft2d_workers is how many worker threads the live
// console's renderer runs (0 when none could be created: it then draws inline, melonDS::ActiveSoft2DWorkers).
void set_soft2d_threads(int threads) noexcept;
int active_soft2d_workers() noexcept;
// [CORE-35 SWBOOT-1] while true the threaded 2D renderer draws no pictures (melonDS::SetSoft2DSkipPictures; the
// emulation state is unchanged): the app sets it for the boot frames, which are never shown
void set_soft2d_skip_pictures(bool skip) noexcept;

// [v3.1 SWBOOT] sizeof(melonDS::NDS): the construct timeline's label for the NDS object (host/switch/swboot.h)
std::size_t nds_object_size() noexcept;

} // namespace blt2::session::switch_ext
