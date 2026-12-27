#include "switch_session_ext.h"

#include <atomic>

#ifdef __SWITCH__
#include <switch.h>
#include "ARMJIT_Memory.h"
#endif
#include "GPU_Soft.h"   // v3.1 SW-1200: SetDefaultSoft2DThreads / ActiveSoft2DWorkers (wp2/patches/0005)
#include "NDS.h"        // v3.1 SWBOOT: sizeof(NDS)

namespace blt2::session::switch_ext {
namespace {
std::atomic<bool> g_fastmem_ever_active{false};
} // namespace

bool handle_switch_jit_fault(void* libnx_exception_ctx) noexcept {
#ifdef __SWITCH__
    if (!libnx_exception_ctx) {
        return false;
    }
    return melonDS::ARMJIT_Memory::HandleSwitchFault(
        static_cast<ThreadExceptionDump*>(libnx_exception_ctx));
#else
    (void)libnx_exception_ctx;
    return false;
#endif
}

bool poll_fastmem_ever_active() noexcept {
#ifdef __SWITCH__
    if (melonDS::ARMJIT_Memory::Blt2SwitchFastMemActive != 0) {
        g_fastmem_ever_active.store(true, std::memory_order_release);
    }
#endif
    return g_fastmem_ever_active.load(std::memory_order_acquire);
}

void set_soft2d_threads(int threads) noexcept {
    melonDS::SetDefaultSoft2DThreads(threads);
}

int active_soft2d_workers() noexcept {
    return melonDS::ActiveSoft2DWorkers();
}

void set_soft2d_skip_pictures(bool skip) noexcept {
    melonDS::SetSoft2DSkipPictures(skip);
}

std::size_t nds_object_size() noexcept {
    return sizeof(melonDS::NDS);
}

} // namespace blt2::session::switch_ext
