// app20/host/switch/sdl_thread_prio.h -- [v3.1 SWFREEZE] the Horizon priority of SDL's audio thread
// (docs/v31/w1_SWFREEZE.md).
//
// Owner, 10 Nov 2026 evening (console 1, NRO octoblast_test_31f_swparty_perf, handheld, 8-player Parti Modu without a room):
// "2. kumandayla açip 2. kumanda ile bastim", "tam donma yaşandi". The quit from the Tab menu froze picture and sound;
// only HOME -> X got out.
//
// The cause (the frozen run's app20.log, and devkitPro SDL 2.28.5's libSDL2.a disassembled):
//   1. SDL's audio mixing thread asks for SDL_THREAD_PRIORITY_TIME_CRITICAL. The port's SDL_SYS_SetThreadPriority gives
//      Horizon priority 0x2B to HIGH only and 0x3B to every other value, so the audio thread runs at 0x3B: below the
//      main (emulation) thread and below the 2D workers. The emulation thread asks SDL for HIGH (session/emu_thread_prio.cpp
//      sdl_high()), so it runs at 0x2B; the 2D workers run at 0x2C (wp2 patch 0005; pinned to cores 1, 2).
//      [3.5 SW-FREEZE2 errata: the 3.1 text of this header and of docs/v31/w1_SWFREEZE.md said the emulation thread
//      was at 0x2C. It is at 0x2B; only the workers are at 0x2C. The 3.1 value for the audio thread, 0x2B, therefore
//      TIED with the emulation thread and outranked only the workers (ACIK_ISLER SWFREEZE-R1).]
//   2. Outside rooms a session has 2 workers (SW-1200). A Parti Modu match starts with the boot fast-forward (4.4 s, 24
//      DS frames per present, no sleep): all three application cores are busy and the audio thread gets no CPU.
//   3. The port's PlayDevice queues a buffer, then loops (audrvUpdate + audrenWaitFrame) until that buffer reads Playing.
//      A buffer that played to its end (31 ms) while the thread starved reads Done, never Playing again, so the thread
//      loops for ever. No callback runs after that: no game sound in the match (the frozen run's queue sat at 6564
//      frames from its 73rd frame on; 6.60 of 6.61 million samples were dropped). At the session end SDL_CloseAudioDevice
//      waits for that thread (SDL_WaitThread): the main thread hangs right after the "[blt2] wm_hle" line (core_finish's
//      next call is sdl_audio_close).
//   Rooms have 1 worker (core 2 stays free for the audio thread); single player has no fast-forward and sleeps on the
//   audio clock. Neither starves it, which is why only Parti Modu (and a long replay seek) froze.
//
// The fix, 3.1: SDL_THREAD_PRIORITY_TIME_CRITICAL runs above the workers, with core 2 (the helpers' core, off the emulation
// core 0) as its preferred core and every core of the process allowed. That is SDL's audio thread, also the menu sounds'
// own device (sfx/menu_sfx_sdl.h). Every other SDL priority keeps the port's mapping. The link wraps
// SDL_SYS_SetThreadPriority (host/switch/CMakeLists.txt, -Wl,--wrap; the wrapper is in sdl_thread_prio.cpp, __SWITCH__
// only). The rest is portable: tests/test_sdl_audio_prio.cpp checks the mapping and replays the stall in a model of the
// port's PlayDevice and the Horizon scheduler.
//
// 3.5 SW-FREEZE2 (SWFREEZE-R1): the audio thread is now at 0x2A, STRICTLY above every thread this application runs at
// 0x2B or lower (the emulation thread 0x2B, the 2D workers 0x2C, the helpers). Why not 0x2B: a thread of an equal priority does not
// preempt a running one on Horizon (the kernel rotates equal-priority threads on a timer only at the lowest application
// priority 0x3B; this is the kernel's documented design, not measured here), so if the scheduler ever left the audio thread
// on the emulation's core 0 (its core mask allows all three cores; core 2 is only the preferred one) it would starve again
// behind a busy emulation thread. At 0x2A it preempts whatever runs on any core, and the stall cannot start. The price is
// the same as before: the audio thread's few hundred microseconds per 5 ms audio frame (SWFREEZE-2, measured by the perf
// CSV's aud_* columns, sdl_audio_guard.h). 0x2A is inside the application's priorities (0x1C..0x3B) and above nothing the
// system needs from us (the HID, audio and network services run in other processes).
// A second line of defence for the quit itself is sdl_audio_guard.h: the close never waits without a bound.
// host/switch only: no room identity input.
#pragma once

#include <cstdint>
#include <string>

namespace blt2::switch_host::sdl_prio {

// SDL_ThreadPriority (SDL_thread.h, SDL 2.28)
constexpr int kSdlLow = 0;
constexpr int kSdlNormal = 1;
constexpr int kSdlHigh = 2;
constexpr int kSdlTimeCritical = 3;

// devkitPro SDL 2.28.5 (portlibs/switch libSDL2.a, SDL_systhread.o): SDL_SYS_SetThreadPriority
constexpr uint32_t kPortHighPrio = 0x2B;    // HIGH
constexpr uint32_t kPortOtherPrio = 0x3B;   // LOW, NORMAL and TIME_CRITICAL
constexpr uint32_t port_priority(int sdl) { return sdl == kSdlHigh ? kPortHighPrio : kPortOtherPrio; }

// the threads the audio thread must not starve behind: the main thread (the emulation: SDL HIGH = the port's 0x2B) and the
// 2D workers (wp2 0005: 0x2C). [3.5: kEmulationPrio was 0x2C in 3.1, which is the workers' value, not the emulation's]
constexpr uint32_t kEmulationPrio = 0x2B;
constexpr uint32_t kWorkerPrio = 0x2C;
// the priorities this application may use (svcGetInfo PriorityMask on the console: 0x0FFFFFFFF0000000 = 28..59)
constexpr uint32_t kAppPrioMin = 0x1C;
constexpr uint32_t kAppPrioMax = 0x3B;

// this build: TIME_CRITICAL one step ABOVE the port's HIGH (SWFREEZE-R1), preferred core 2
constexpr uint32_t kAudioPrio = 0x2A;
constexpr int kAudioCore = 2;

// true: the wrapper sets this priority itself; false: the port's own function runs
constexpr bool raised(int sdl) { return sdl == kSdlTimeCritical; }
// the Horizon priority an SDL thread gets in this build
constexpr uint32_t horizon_priority(int sdl) { return raised(sdl) ? kAudioPrio : port_priority(sdl); }

// What the wrapper did for one thread (written on that thread, logged by the main thread)
struct Note {
  uint32_t count = 0;              // threads raised so far in this run (1 = the first)
  uint32_t prio = 0;               // the priority asked
  uint32_t prio_rc = 0;            // svcSetThreadPriority's Result (0 = ok; else the port's own mapping ran)
  bool core_tried = false;         // core 2 is in the process core mask: the preferred core was set
  uint32_t core_rc = 0;            // svcSetThreadCoreMask's Result
  uint64_t core_mask = 0;          // the process core mask (the thread's allowed cores)
  int running_core = -1;           // where the thread ran right after (svcGetCurrentProcessorNumber)
};

// "[blt2][switch][audio] SDL audio thread #n: priority 0x2B ..." (newline-terminated)
std::string note_line(const Note& n);

// __SWITCH__ only: the line for the latest thread the wrapper raised, once; empty when nothing new happened
std::string take_line();

}  // namespace blt2::switch_host::sdl_prio
