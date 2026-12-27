// app20/host/switch/crash_exit.h -- G06 fix F4: every abnormal end of the Switch app ends the PROCESS.
//
// hbloader runs the next NRO in this same process. Returning into it while an EngineSession exists leaves the JIT code
// mapping (svcMapProcessCodeMemory) behind, which is the E10 23:43 Atmosphere-fatal class (docs/E10_PERF.md, review
// 2026-10-21 finding 4). So every crash path writes one short record to <data dir>/crash.log (2.x sdmc:/switch/blt2_20,
// v3 sdmc:/switch/octoblast, the v3 TEST NRO sdmc:/switch/octoblast_test: crash_exit.cpp kCrashPath) through the FS
// service (no newlib stdio, no IPC but the FS service's; review finding 11) and calls svcExitProcess (back to HOME).
// [v3.1 CILA2-SW] N4: the FS calls are not lock-free: libnx's FS service session pool (sf/sessionmgr.h, a Mutex and a
// CondVar) is taken around each call, so a thread that faulted inside an FS call while holding it can stall the record
// (only a second crash then ends the process, after die()'s 1 s wait). The paths:
//   * CPU exceptions          __libnx_exception_handler (main_switch.cpp) -> on_cpu_exception()
//   * abort() on any thread   the link wraps abort (-Wl,--wrap=abort, host/switch/CMakeLists.txt): libstdc++, assert,
//                             the core's JIT "FATAL", session/adapter.cpp, net_identity.cpp
//   * raise(SIGABRT)          a SIGABRT handler (newlib keeps signal handlers per thread: main thread only; abort()
//                             itself no longer reaches raise because of the wrap)
//   * std::terminate          std::set_terminate (global): uncaught exceptions on every thread, std::thread included
//   * _exit()/_Exit()/exit()  the link wraps _exit: from a worker thread, or from the main thread while a session is
//                             live, the process ends; the main thread's normal exit without a session goes on to libnx's
//                             exit (back to hbmenu), as before.
// The clock is not restored on these paths (it would need clkrst IPC); the system's own clock policy takes over
// after the process ends (unverified on the console, README_TEST.txt asks for it).
#pragma once

#include <cstddef>
#include <cstdint>

namespace blt2::switch_host::crash {

struct Record {
    const char* kind = "";          // cpu_exception | abort | sigabrt | terminate | exit
    const char* detail = nullptr;   // e.g. what() of the uncaught exception
    uint64_t thread_id = 0;
    bool main_thread = false;
    bool session_live = false;
    int rc = 0;                     // kind "exit": the exit code
    uint64_t caller = 0;            // return address into the code that called abort/_exit (0 = unknown)
    bool has_regs = false;          // kind "cpu_exception"
    uint32_t error_desc = 0;
    uint64_t pc = 0, lr = 0, sp = 0, far = 0;
    uint64_t base = 0;              // load address (&_start, the NRO's first byte): pc - base = the address in the ELF
    const char* build = nullptr;    // [V3-SWFILTER] the Switch build identity (install): which debug ELF the offsets fit
};

// [V3-SWFILTER] The first words of every record: the program and its channel, so a crash.log line says which NRO wrote
// it ("=== Octoblast 3.7 Switch TEST crash: ", "=== Octoblast 3.7 Switch crash: ", 2.x: "=== BLT2 2.2 Switch crash: ").
const char* banner() noexcept;

// One record as one text line. No stdio, no allocation (unit-tested on the host). Writes at most cap-1 characters
// and always NUL-terminates when cap > 0. Returns the length written.
size_t format_record(char* out, size_t cap, const Record& r) noexcept;

// Once, first thing in main() on the main thread: the SIGABRT handler, std::set_terminate and the main thread's id.
// `build` (a string that lives as long as the program, e.g. BLT2_SWITCH_BUILD_IDENTITY) goes into every record.
void install(const char* build = nullptr) noexcept;

// The host sets this while an EngineSession (and with it the JIT code mapping) exists.
void set_session_live(bool live) noexcept;
bool session_live() noexcept;

// Writes the record (Switch: crash.log through the FS service) and ends the process. A second caller (another thread,
// or a fault inside the first record) waits up to 1 s for the first one, then ends the process itself.
[[noreturn]] void die(Record& r) noexcept;

// From __libnx_exception_handler, after the JIT fastmem check. `dump` is libnx's ThreadExceptionDump.
[[noreturn]] void on_cpu_exception(const void* dump) noexcept;

}  // namespace blt2::switch_host::crash
