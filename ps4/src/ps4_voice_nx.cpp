// ps4/src/ps4_voice_nx.cpp -- [3.5 PS4-11] the PS4's answer to app20/host/switch/voice_nx.h: the functions the Switch's voice host
// (voice_host_switch.cpp, compiled unchanged into the PS4 program) calls for its devices and threads. On the Switch voice_nx.cpp
// is libnx; here the devices are ps4_voice_dev.h's sceAudioIn / sceAudioOut adapters and the thread is a pthread with a stack.
#include "host/switch/voice_nx.h"

#include <cstdio>

#include "ps4_voice_dev.h"

namespace blt2::switch_host::voice_nx {

std::unique_ptr<voice_cap::AudinApi> make_audin() { return std::make_unique<ps4voice::Ps4Audin>(ps4voice::fns()); }

std::unique_ptr<voice_out::AudoutApi> make_audout() { return std::make_unique<ps4voice::Ps4Audout>(ps4voice::fns()); }

std::unique_ptr<voice::ThreadHandle> spawn(const char* name, std::function<void()> body, size_t stack, int /*prio*/) {
  return ps4voice::spawn_thread(name, std::move(body), stack);   // no core pinning, no priority: the PS4 build leaves both to the system
}

void on_thread_start(const char* name) { std::fprintf(stderr, "[blt2][ps4][voice] thread %s running\n", name ? name : "?"); }

void log_process_limits() {
  const ps4voice::SceFns f = ps4voice::fns();
  std::fprintf(stderr, "[blt2][ps4][voice] devices: sceAudioIn %s, sceAudioOut %s (taken by name from the loaded modules)\n",
               f.in_ok() ? "found" : "MISSING (listen only)", f.out_ok() ? "found" : "MISSING (voice plays in games only)");
}

}  // namespace blt2::switch_host::voice_nx
