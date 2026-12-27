// app20/host/switch/sdl_thread_prio.cpp -- [v3.1 SWFREEZE] SDL's audio thread above the emulation (sdl_thread_prio.h).
#include "sdl_thread_prio.h"

#include <cstdio>

#if defined(__SWITCH__) && defined(BLT2_SDL_PRIO_WRAP) && BLT2_SDL_PRIO_WRAP
#include <SDL.h>
#include <switch.h>

#include <atomic>
#endif

namespace blt2::switch_host::sdl_prio {

std::string note_line(const Note& n) {
  char set[64];
  if (n.prio_rc == 0) std::snprintf(set, sizeof set, "set");
  else std::snprintf(set, sizeof set, "NOT set (rc 0x%x: the port's own mapping ran)", unsigned(n.prio_rc));
  char core[128];
  if (n.core_tried) {
    std::snprintf(core, sizeof core, "preferred core %d (rc 0x%x, cores 0x%llx), running on core %d", kAudioCore,
                  unsigned(n.core_rc), static_cast<unsigned long long>(n.core_mask), n.running_core);
  } else {
    std::snprintf(core, sizeof core, "core %d not in the process mask 0x%llx: cores unchanged, running on core %d",
                  kAudioCore, static_cast<unsigned long long>(n.core_mask), n.running_core);
  }
  // [3.5 SWFREEZE-R1] the criterion is the priority: "priority 0x2A set" (the audio thread strictly above the emulation
  // thread 0x2B and the 2D workers 0x2C). The core is information only: any core is fine (SWFREEZE-R3).
  char buf[512];
  std::snprintf(buf, sizeof buf,
                "[blt2][switch][audio] SDL audio thread #%u: priority 0x%X %s (TIME_CRITICAL; the devkitPro port alone "
                "gives 0x%X; emulation thread 0x%X, 2D workers 0x%X: SWFREEZE-R1); %s (the core is information only)\n",
                unsigned(n.count), unsigned(n.prio), set, unsigned(kPortOtherPrio), unsigned(kEmulationPrio),
                unsigned(kWorkerPrio), core);
  return buf;
}

#if defined(__SWITCH__) && defined(BLT2_SDL_PRIO_WRAP) && BLT2_SDL_PRIO_WRAP
namespace {
std::atomic<uint32_t> g_count{0};
std::atomic<uint32_t> g_prio_rc{0};
std::atomic<uint32_t> g_core_rc{0};
std::atomic<bool> g_core_tried{false};
std::atomic<uint64_t> g_core_mask{0};
std::atomic<int> g_running_core{-1};
uint32_t g_logged = 0;   // the main thread's (take_line)
}  // namespace

std::string take_line() {
  const uint32_t n = g_count.load(std::memory_order_acquire);
  if (n == g_logged) return {};
  g_logged = n;
  Note note;
  note.count = n;
  note.prio = kAudioPrio;
  note.prio_rc = g_prio_rc.load(std::memory_order_relaxed);
  note.core_tried = g_core_tried.load(std::memory_order_relaxed);
  note.core_rc = g_core_rc.load(std::memory_order_relaxed);
  note.core_mask = g_core_mask.load(std::memory_order_relaxed);
  note.running_core = g_running_core.load(std::memory_order_relaxed);
  return note_line(note);
}
#else
std::string take_line() { return {}; }
#endif

}  // namespace blt2::switch_host::sdl_prio

#if defined(__SWITCH__) && defined(BLT2_SDL_PRIO_WRAP) && BLT2_SDL_PRIO_WRAP
// -Wl,--wrap=SDL_SYS_SetThreadPriority (host/switch/CMakeLists.txt): SDL_thread.o's SDL_SetThreadPriority calls this; the
// port's own function is __real_SDL_SYS_SetThreadPriority (SDL_systhread.o). Runs on the thread that asks (SDL_RunAudio's
// first statement for the audio thread), so CUR_THREAD_HANDLE is that thread. No stdio here: the main thread logs the note.
extern "C" int __real_SDL_SYS_SetThreadPriority(SDL_ThreadPriority priority);
extern "C" int __wrap_SDL_SYS_SetThreadPriority(SDL_ThreadPriority priority) {
  namespace sp = blt2::switch_host::sdl_prio;
  if (!sp::raised(int(priority))) return __real_SDL_SYS_SetThreadPriority(priority);
  const Result rc = svcSetThreadPriority(CUR_THREAD_HANDLE, sp::kAudioPrio);
  u64 mask = 0;
  const bool mask_ok = R_SUCCEEDED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0));
  const bool core_ok = mask_ok && ((mask >> sp::kAudioCore) & 1u) != 0;
  Result rc_core = 0;
  if (core_ok) rc_core = svcSetThreadCoreMask(CUR_THREAD_HANDLE, sp::kAudioCore, static_cast<u32>(mask));
  svcSleepThread(0);   // let the scheduler move the thread before it reads where it runs
  sp::g_prio_rc.store(rc, std::memory_order_relaxed);
  sp::g_core_tried.store(core_ok, std::memory_order_relaxed);
  sp::g_core_rc.store(rc_core, std::memory_order_relaxed);
  sp::g_core_mask.store(mask, std::memory_order_relaxed);
  sp::g_running_core.store(int(svcGetCurrentProcessorNumber()), std::memory_order_relaxed);
  sp::g_count.fetch_add(1u, std::memory_order_release);
  if (R_FAILED(rc)) return __real_SDL_SYS_SetThreadPriority(priority);   // the port's own behaviour (0x3B)
  return 0;
}
#endif
