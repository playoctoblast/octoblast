// app20/host/switch/switch_stub_seams.cpp -- BLT2_SWITCH_SESSION_STUB=ON only (a cloud link check, never for the
// console; docs/SW2D_S2_SWITCH.md).
//
// The stub NRO links session/session_stub.cpp (test patterns, no emulator) instead of the real session, so the Switch
// host, imgui_impl_opengl3 and the GL presenter link with devkitPro without the Nintendo-derived layer A/C files the
// real session needs (wm_hle.*, wm_ds_hle.cpp; kept off the repo). This file supplies the few process-level entry
// points main_switch.cpp calls that the desktop stub build never needed: no emulator, so no identity, no JIT fault
// handler and no fastmem.
#include "session/session_api.h"
#include "session/switch/switch_session_ext.h"

namespace blt2::session {

void sdl_hints_before_init() {}

bool probe_identity(IdentityProbe* out, std::string* error) {
  if (out != nullptr) *out = IdentityProbe{};
  if (error != nullptr) *error = "stub session (BLT2_SWITCH_SESSION_STUB): no emulator, no network identity";
  return false;
}

namespace switch_ext {
bool handle_switch_jit_fault(void*) noexcept { return false; }
bool poll_fastmem_ever_active() noexcept { return false; }
void set_soft2d_threads(int) noexcept {}
int active_soft2d_workers() noexcept { return 0; }
void set_soft2d_skip_pictures(bool) noexcept {}   // [CORE-35 SWBOOT-1]
std::size_t nds_object_size() noexcept { return 0; }   // [v3.1 SWBOOT]
}  // namespace switch_ext

}  // namespace blt2::session
