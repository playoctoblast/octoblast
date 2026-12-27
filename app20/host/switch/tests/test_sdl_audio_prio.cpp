// app20/host/switch/tests/test_sdl_audio_prio.cpp -- [v3.1 SWFREEZE] SDL's audio thread priority on the Switch
// (sdl_thread_prio.h, docs/v31/w1_SWFREEZE.md, docs/v35/SW-FREEZE2.md). The owner's 10 Nov freeze: the Tab-menu quit of an
// 8-player Parti Modu match hung in SDL_CloseAudioDevice, whose audio thread had been stuck since the match's boot
// fast-forward.
//   1. the mapping: TIME_CRITICAL (SDL's audio thread) at 0x2A (3.5 SWFREEZE-R1; 3.1: 0x2B), strictly above the emulation
//      thread (0x2B: SDL HIGH through the port) and the 2D workers (0x2C) and inside the application's priorities; HIGH,
//      NORMAL and LOW exactly as devkitPro's port maps them;
//   2. the wiring: ../CMakeLists.txt links the wrapper (-Wl,--wrap=SDL_SYS_SetThreadPriority, BLT2_SDL_PRIO_WRAP) and
//      wp2 patch 0005's 2D workers still run at 0x2C, and the session asks SDL for HIGH (the emulation thread's 0x2B);
//   3. the stall, replayed: a model of the port's PlayDevice (queue a buffer, then wait until it reads Playing) and of the
//      Horizon scheduler (a thread runs on a core that is idle or busy with a lower priority) over three sessions as the
//      console logs show them. With the port's mapping (0x3B) the Parti Modu match (2 workers + the 4.4 s boot
//      fast-forward) gets stuck and a room (1 worker) or single player (no fast-forward) does not: the console's
//      evidence. With this build's mapping none gets stuck, also in the worst case where the kernel leaves the audio
//      thread on the emulation's core 0 (3.1's 0x2B would be stuck there: SWFREEZE-R1). What the model does NOT do
//      (SWFREEZE-R4): it has no time slicing, no cache or memory effects, no kernel overhead, and it is not the real
//      driver; the console run is the end-to-end check;
//   4. the log line.
#include "sdl_thread_prio.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

#ifndef BLT2_TEST_SWITCH_CMAKELISTS
#error "tests/CMakeLists.txt passes ../CMakeLists.txt"
#endif
#ifndef BLT2_TEST_PATCH_0005
#error "tests/CMakeLists.txt passes wp2/patches/0005-soft2d-threaded.patch"
#endif
#ifndef BLT2_TEST_EMU_PRIO_CPP
#error "tests/CMakeLists.txt passes app20/session/emu_thread_prio.cpp"
#endif

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

namespace sp = blt2::switch_host::sdl_prio;

bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

std::string read_file(const char* path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// ------------------------------------------------------------------------------------------------ 1. the mapping
void test_mapping() {
  // the port (SDL_systhread.o, disassembled): HIGH -> 0x2B, everything else -> 0x3B
  CHECK(sp::port_priority(sp::kSdlHigh) == 0x2B);
  CHECK(sp::port_priority(sp::kSdlTimeCritical) == 0x3B);
  CHECK(sp::port_priority(sp::kSdlNormal) == 0x3B);
  CHECK(sp::port_priority(sp::kSdlLow) == 0x3B);
  // the emulation thread asks SDL for HIGH, so it runs at the port's HIGH: 0x2B (3.1's docs said 0x2C: that is the workers')
  CHECK(sp::kEmulationPrio == sp::port_priority(sp::kSdlHigh));
  CHECK(sp::kEmulationPrio == 0x2B && sp::kWorkerPrio == 0x2C);
  // the port alone puts the audio thread BELOW the emulation (a larger number is a lower priority on Horizon)
  CHECK(sp::port_priority(sp::kSdlTimeCritical) > sp::kEmulationPrio);
  // this build: TIME_CRITICAL raised above the emulation thread and the workers, the rest untouched
  CHECK(sp::raised(sp::kSdlTimeCritical));
  CHECK(!sp::raised(sp::kSdlHigh) && !sp::raised(sp::kSdlNormal) && !sp::raised(sp::kSdlLow));
  // SWFREEZE-R1: STRICTLY above the emulation thread and the workers (an equal priority does not preempt)
  CHECK(sp::horizon_priority(sp::kSdlTimeCritical) < sp::kEmulationPrio);
  CHECK(sp::horizon_priority(sp::kSdlTimeCritical) < sp::kWorkerPrio);
  CHECK(sp::horizon_priority(sp::kSdlTimeCritical) == sp::kAudioPrio);
  CHECK(sp::kAudioPrio == 0x2A);
  CHECK(sp::kAudioPrio + 1 == sp::kEmulationPrio);   // one step above: nothing else of ours sits between
  CHECK(sp::horizon_priority(sp::kSdlHigh) == sp::port_priority(sp::kSdlHigh));
  CHECK(sp::horizon_priority(sp::kSdlNormal) == sp::port_priority(sp::kSdlNormal));
  CHECK(sp::horizon_priority(sp::kSdlLow) == sp::port_priority(sp::kSdlLow));
  // TIME_CRITICAL is above HIGH again (SDL's order), and inside what the application may ask
  CHECK(sp::horizon_priority(sp::kSdlTimeCritical) < sp::horizon_priority(sp::kSdlHigh));
  CHECK(sp::kAudioPrio >= sp::kAppPrioMin && sp::kAudioPrio <= sp::kAppPrioMax);
  // the preferred core: the helpers' core 2, never the emulation's core 0 nor the system's core 3
  CHECK(sp::kAudioCore == 2);
}

// ------------------------------------------------------------------------------------------------ 2. the wiring
void test_wiring() {
  const std::string cm = read_file(BLT2_TEST_SWITCH_CMAKELISTS);
  CHECK(!cm.empty());
  CHECK(has(cm, "\"-Wl,--wrap=SDL_SYS_SetThreadPriority\""));
  CHECK(has(cm, "BLT2_SDL_PRIO_WRAP=1"));
  CHECK(has(cm, "/sdl_thread_prio.cpp\""));
  // the wrap flag and the define sit in the same block (a wrapper compiled without the flag does not link, and the flag
  // without the wrapper leaves __wrap_ undefined)
  const size_t w = cm.find("\"-Wl,--wrap=SDL_SYS_SetThreadPriority\"");
  const size_t d = cm.find("BLT2_SDL_PRIO_WRAP=1");
  CHECK(w != std::string::npos && d != std::string::npos && d > w && d - w < 200);
  // wp2 0005's workers: the priority this fix has to outrank (if they ever move, this check makes the next job look again)
  const std::string p = read_file(BLT2_TEST_PATCH_0005);
  CHECK(!p.empty());
  const char* key = "svcSetThreadPriority(CUR_THREAD_HANDLE, 0x";
  const size_t at = p.find(key);
  CHECK(at != std::string::npos);
  if (at != std::string::npos) {
    const unsigned long prio = std::stoul(p.substr(at + std::char_traits<char>::length(key), 2), nullptr, 16);
    CHECK(prio == sp::kWorkerPrio);
    CHECK(sp::horizon_priority(sp::kSdlTimeCritical) < prio);
  }
  // the emulation thread: the session asks SDL for HIGH (Switch: the port's 0x2B). If that ever changes, look again.
  const std::string e = read_file(BLT2_TEST_EMU_PRIO_CPP);
  CHECK(!e.empty());
  CHECK(has(e, "SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH)"));
  // the extra wraps of the quit guard (sdl_audio_guard.h) sit in the same Switch block as the priority wrap
  CHECK(has(cm, "\"-Wl,--wrap=SDL_OpenAudioDevice\"") && has(cm, "\"-Wl,--wrap=SDL_CloseAudioDevice\""));
  CHECK(has(cm, "\"-Wl,--wrap=SDL_QuitSubSystem\"") && has(cm, "\"-Wl,--wrap=SDL_Quit\""));
  CHECK(has(cm, "BLT2_SDL_AUDIO_GUARD=1") && has(cm, "/sdl_audio_guard.cpp\""));
  CHECK(has(p, "const int core = 1 + w;"));   // worker w on core 1 + w: two workers take cores 1 and 2
}

// ------------------------------------------------------------------------------------------------ 3. the stall, replayed
// Times in microseconds from the moment the session's SDL device opens (inside the session construct).
constexpr int64_t kTick = 5000;                    // one audren frame: audrenWaitFrame returns every 5 ms
constexpr int64_t kStep = 250;                     // the model's resolution
constexpr int64_t kBuf = 1024LL * 1000000 / 32728; // one SDL buffer: 1024 frames at the device rate (31 ms)
constexpr int64_t kFrame = 16715;                  // one DS frame at 59.83 Hz
constexpr int kCores = 3;                          // the application's cores 0..2 (core 3 is the system's)

struct Session {
  const char* name;
  int workers;          // 2D workers (SW-1200: 2 outside rooms, 1 in rooms)
  bool fast_forward;    // the boot fast-forward to the WM session (Parti Modu and rooms; never single player)
  bool audio_paced;     // single player: the main thread sleeps on the audio queue (SDL_Delay(1)) every frame
  int64_t construct_us = 380000;    // 31f party8: "construct 0.38 s"
  int64_t ff_us = 4400000;          // 31f party8: "boot 4.45 s ... 1422 fast-forward"
  int64_t end_us = 9000000;
};

int64_t ff_end(const Session& s) { return s.construct_us + (s.fast_forward ? s.ff_us : 0); }

// the priority busy on `core` at time t, 0 = idle
uint32_t occupant(const Session& s, int core, int64_t t) {
  const bool worker_core = (core == 1 && s.workers >= 1) || (core == 2 && s.workers >= 2);
  if (t < s.construct_us) return core == 0 ? sp::kEmulationPrio : 0u;   // the construct: the main thread alone (0x2B)
  const uint32_t wprio = sp::kWorkerPrio;   // the 2D workers are at 0x2C, the main thread (core 0) at 0x2B
  if (t < ff_end(s)) {
    // 24 DS frames per present, back to back (3.08 ms each); the workers render each frame's 2D (2.9 ms) and spin
    // (< 300 us) for the next instead of sleeping: their cores never go idle
    if (core == 0) return sp::kEmulationPrio;
    return worker_core ? wprio : 0u;
  }
  const int64_t ph = (t - ff_end(s)) % kFrame;   // play: one frame
  if (core == 0) return ph < (s.audio_paced ? 10000 : 15700) ? sp::kEmulationPrio : 0u;   // net pacing sleeps ~1 ms
  if (worker_core) return ph < 3500 ? wprio : 0u;                                        // then the workers sleep
  return 0u;
}

struct Outcome {
  bool stuck = false;            // the PlayDevice wait can never end: no callback again, SDL_CloseAudioDevice hangs
  int64_t stuck_at = -1;
  int64_t longest_starve = 0;    // the longest time the thread was runnable and got no core
  int callbacks_after_ff = 0;    // SDL_RunAudio iterations (the game's sound) once the match plays
};

enum class Wb { Free, Queued, Playing, Done };

// devkitPro SDL 2.28.5, SDL_switchaudio.o (disassembled): WaitDevice is empty; PlayDevice fills the first buffer that is
// Free or Done, queues it on voice 0 and loops { audrvUpdate; audrenWaitFrame } until THAT buffer reads Playing. With both
// buffers busy it loops while the playing one reads Playing. A buffer's state moves only in audrvUpdate (the thread's
// own call), so a buffer queued and played to its end while the thread had no core reads Done at the next check.
Outcome replay(const Session& s, uint32_t prio, unsigned core_mask = 0x7u) {
  // a pinned thread is pinned once the match's load starts (the construct): its device opened and queued buffers before
  Outcome o;
  bool queued[2] = {false, false};
  int64_t start[2] = {0, 0}, end[2] = {0, 0};
  int64_t voice_end = 0;                         // where the voice's queue runs dry
  enum class Phase { Iterate, WaitPlaying, WaitWhilePlaying } phase = Phase::Iterate;
  int idx = 0;
  int64_t wake = 0;                              // runnable from
  const auto state = [&](int i, int64_t t) {
    if (!queued[i]) return Wb::Free;
    if (t < start[i]) return Wb::Queued;
    return t < end[i] ? Wb::Playing : Wb::Done;
  };
  const auto next_tick = [](int64_t t) { return (t / kTick + 1) * kTick; };
  const auto core_for = [&](int64_t t) {
    for (int c = 0; c < kCores; ++c) {
      if (t >= s.construct_us && ((core_mask >> c) & 1u) == 0) continue;   // the audio thread may not run on this core
      const uint32_t busy = occupant(s, c, t);
      if (busy == 0 || prio < busy) return true;   // idle, or a lower priority that this thread preempts
    }
    return false;
  };
  for (int64_t t = 0; t < s.end_us; t += kStep) {
    if (t < wake) continue;
    if (!core_for(t)) {
      o.longest_starve = std::max(o.longest_starve, t + kStep - wake);
      continue;
    }
    for (int guard = 0; guard < 16; ++guard) {   // runs until it blocks in audrenWaitFrame
      if (phase == Phase::Iterate) {
        if (t >= ff_end(s)) ++o.callbacks_after_ff;   // SDL_RunAudio: the callback (or silence while paused)
        int fill = -1;
        for (int i = 0; i < 2 && fill < 0; ++i) {
          const Wb w = state(i, t);
          if (w == Wb::Free || w == Wb::Done) fill = i;
        }
        if (fill >= 0) {
          queued[fill] = true;
          start[fill] = std::max(next_tick(t), voice_end);   // an idle voice starts it on the next audio frame
          end[fill] = start[fill] + kBuf;
          voice_end = end[fill];
          phase = Phase::WaitPlaying;
          idx = fill;
          continue;
        }
        int playing = -1;
        for (int i = 0; i < 2; ++i)
          if (state(i, t) == Wb::Playing) playing = i;
        if (playing < 0) {
          wake = next_tick(t);
          break;
        }
        phase = Phase::WaitWhilePlaying;
        idx = playing;
        continue;
      }
      if (phase == Phase::WaitPlaying) {
        const Wb w = state(idx, t);
        if (w == Wb::Playing) {
          phase = Phase::Iterate;
          continue;
        }
        if (w == Wb::Done) {   // the port waits for Playing for ever
          o.stuck = true;
          o.stuck_at = t;
          return o;
        }
        wake = next_tick(t);
        break;
      }
      if (state(idx, t) == Wb::Playing) {   // WaitWhilePlaying
        wake = next_tick(t);
        break;
      }
      phase = Phase::Iterate;
    }
  }
  return o;
}

void test_stall() {
  const Session party{"Parti Modu (2 workers, boot fast-forward)", 2, true, false};
  const Session room{"room (1 worker, boot fast-forward)", 1, true, false};
  const Session single{"single player (2 workers, no fast-forward, audio clock)", 2, false, true};
  Session party_short = party;   // a fast-forward shorter than one buffer cannot strand a buffer
  party_short.ff_us = 20000;
  const uint32_t port = sp::port_priority(sp::kSdlTimeCritical);
  const uint32_t ours = sp::horizon_priority(sp::kSdlTimeCritical);

  // the model against the console (31f, 10 Nov): the party logs' audio queue never drained, the rooms' and single
  // player's did. With the port's 0x3B only the party is stuck, inside its fast-forward, and stays without sound
  const Outcome pp = replay(party, port);
  CHECK(pp.stuck);
  CHECK(pp.stuck_at >= ff_end(party) - 1000);        // seen when the fast-forward lets go of the cores
  CHECK(pp.longest_starve >= party.ff_us - kTick);   // the whole fast-forward without a core
  CHECK(pp.callbacks_after_ff == 0);                 // no game sound in the match
  const Outcome rp = replay(room, port);
  CHECK(!rp.stuck && rp.callbacks_after_ff > 100);   // core 2 stays free with one worker
  const Outcome sgl = replay(single, port);
  CHECK(!sgl.stuck && sgl.callbacks_after_ff > 100);
  CHECK(!replay(party_short, port).stuck);

  // this build: never stuck, never starved past one audio frame, the game's sound plays in every session
  const Session* const sessions[] = {&party, &room, &single, &party_short};
  for (const Session* s : sessions) {
    const Outcome o = replay(*s, ours);
    if (o.stuck || o.longest_starve > kTick || o.callbacks_after_ff <= 100) {
      std::fprintf(stderr, "  %s at 0x%X: stuck %d at %lld us, longest starve %lld us, callbacks %d\n", s->name,
                   unsigned(ours), o.stuck ? 1 : 0, static_cast<long long>(o.stuck_at),
                   static_cast<long long>(o.longest_starve), o.callbacks_after_ff);
    }
    CHECK(!o.stuck);
    CHECK(o.longest_starve <= kTick);
    CHECK(o.callbacks_after_ff > 100);
  }
  // SWFREEZE-R1: the worst case, the kernel keeps the audio thread on the emulation's core 0 (the core mask allows all
  // three; core 2 is only the preferred one). 3.1's 0x2B ties with the emulation thread there and never preempts it:
  // stuck, as the port's 0x3B. 0x2A preempts it: not stuck.
  const uint32_t prio_31 = 0x2B;
  const Outcome w31 = replay(party, prio_31, 0x1u);
  CHECK(w31.stuck);
  CHECK(w31.longest_starve >= party.ff_us - kTick);
  CHECK(replay(party, port, 0x1u).stuck);
  for (const Session* s : sessions) {
    const Outcome o = replay(*s, ours, 0x1u);
    CHECK(!o.stuck);
    CHECK(o.longest_starve <= kTick);
    CHECK(o.callbacks_after_ff > 100);
  }
  // 3.1's 0x2B with every core allowed (what the console ran): the workers' cores at 0x2C are preempted, not stuck
  CHECK(!replay(party, prio_31).stuck);
  CHECK(sp::kAudioPrio < prio_31);
  std::printf("  model: party at 0x%X stuck at %.3f s (starved %.2f s); party at 0x%X, room and single at 0x%X: not "
              "stuck\n", unsigned(port), double(pp.stuck_at) / 1e6, double(pp.longest_starve) / 1e6, unsigned(ours),
              unsigned(port));
}

// ------------------------------------------------------------------------------------------------ 4. the log line
void test_line() {
  sp::Note n;
  n.count = 1;
  n.prio = sp::kAudioPrio;
  n.core_tried = true;
  n.core_mask = 0x7;
  n.running_core = 2;
  const std::string l = sp::note_line(n);
  CHECK(has(l, "[blt2][switch][audio] SDL audio thread #1: priority 0x2A set (TIME_CRITICAL; the devkitPro port "
               "alone gives 0x3B; emulation thread 0x2B, 2D workers 0x2C: SWFREEZE-R1)"));
  CHECK(has(l, "; preferred core 2 (rc 0x0, cores 0x7), running on core 2 (the core is information only)"));
  CHECK(!has(l, "priority 0x2B set"));
  CHECK(!l.empty() && l.back() == '\n' && l.find('\n') == l.size() - 1);
  n.count = 3;
  n.prio_rc = 0xE01;
  n.core_tried = false;
  n.core_mask = 0x3;
  n.running_core = 0;
  const std::string f = sp::note_line(n);
  CHECK(has(f, "thread #3: priority 0x2A NOT set (rc 0xe01: the port's own mapping ran)"));
  CHECK(has(f, "core 2 not in the process mask 0x3: cores unchanged, running on core 0"));
  CHECK(sp::take_line().empty());   // the desk build has no wrapper: nothing to log
}

}  // namespace

int main() {
  test_mapping();
  test_wiring();
  test_stall();
  test_line();
  if (g_fail != 0) {
    std::fprintf(stderr, "sdl_audio_prio_test: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("sdl_audio_prio_test: OK (SDL audio thread 0x%X, emulation 0x%X)\n", unsigned(sp::kAudioPrio),
              unsigned(sp::kEmulationPrio));
  return 0;
}
