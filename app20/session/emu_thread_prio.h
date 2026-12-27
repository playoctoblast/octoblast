// app20/session/emu_thread_prio.h -- the scheduling class of the emulation thread (V22-PRIO, PLAN 8.1 ruling 55;
// docs/V22_PRIO.md). Track A, session/. Scheduling only: no game state, no lockstep input, no network identity input
// (the identity hashes this file like every session file, but no value chosen here enters it).
//
// The emulation thread is the thread that creates the session (app mode: the host's main thread, which also draws the
// UI; CLI mode: main()). apply() runs there at session create, revert() at session teardown, frame_check() once per
// frame.
//
//   macOS    QOS_CLASS_USER_INTERACTIVE (performance cores on Apple Silicon). A process without an application role
//            (started from a shell or over SSH: the CLI mode, the test gates) has its QoS clamped to the legacy
//            priority 31; there, and when the thread already carries a fixed priority, the old SDL HIGH (fixed 45)
//            is kept. THREAD_TIME_CONSTRAINT_POLICY stays a test knob only (BLT2_EMU_PRIO=rt): measured, the kernel's
//            fail-safe demotes the thread to priority 0 while a room starts (long runs without blocking) and that
//            start took 4x longer (docs/V22_PRIO.md).
//   Windows  the process at ABOVE_NORMAL_PRIORITY_CLASS, the thread in the MMCSS task "Games" (avrt), on top of the
//            old SDL HIGH (THREAD_PRIORITY_HIGHEST); both undone at teardown.
//   others   (Switch, Linux) SDL HIGH exactly as before; the Switch host keeps its own core and priority.
//
// BLT2_EMU_PRIO (tests, measurements): macOS sdl | qos | rt, Windows sdl | mmcss; unset = the platform default.
#pragma once

#include <cstdint>
#include <string>

namespace blt2::session::emu_prio {

void apply();          // on the emulation thread, at session create (replaces the bare SDL_SetThreadPriority(HIGH))
void revert();         // on the same thread, at session teardown (macOS rt: the old fixed 45; Windows: MMCSS off, class back)
void frame_check();    // once per frame: counts samples below the priority apply() set (macOS; a no-op elsewhere)
std::string json();    // the debug command `pace`: mode, result, priorities, drops

}  // namespace blt2::session::emu_prio
