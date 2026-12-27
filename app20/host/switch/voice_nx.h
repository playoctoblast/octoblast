// app20/host/switch/voice_nx.h -- [v3-switch-voice] the Switch's platform side of voice chat (docs/V3_SWITCH_VOICE.md):
// the audin:u and audout backends of the two owner threads, the static audio pool, and the threads (libnx threadCreate:
// the stack size the caller asks for, core 2, the priority asked for with a fallback to 0x2C). voice_nx.cpp is the
// console's (libnx); a test build may link a fake of these functions instead (the rest of the host is portable).
#pragma once

#include <cstddef>
#include <functional>
#include <memory>

#include "voice/engine.h"
#include "voice_capture_owner.h"
#include "voice_out_owner.h"

namespace blt2::switch_host::voice_nx {

constexpr size_t kEngineStack = 0x100000;   // 1 MB: Opus's VAR_ARRAYS scratch on the stack (plan 4.2, V-S2; the spike's size)
constexpr size_t kOwnerStack = 0x20000;     // 128 KB: the capture and output owners (conversion, the reference tap)
constexpr int kVoiceCore = 2;               // core 0 emulation, core 1 the SW-1200 2D worker, core 2 voice
constexpr int kEnginePrio = 0x3B;           // the pthread default
constexpr int kOwnerPrio = 0x3A;            // a little above the engine: audio buffers come first
constexpr int kFallbackPrio = 0x2C;         // the main thread's, always allowed

std::unique_ptr<voice_cap::AudinApi> make_audin();
std::unique_ptr<voice_out::AudoutApi> make_audout();
// a thread running body; nullptr when it could not be created (logged)
std::unique_ptr<voice::ThreadHandle> spawn(const char* name, std::function<void()> body, size_t stack, int prio);
// first thing in every voice thread: logs the core and priority it runs at
void on_thread_start(const char* name);
// the boot log's process limits (svcGetInfo CoreMask / PriorityMask, plan S9)
void log_process_limits();

}  // namespace blt2::switch_host::voice_nx
