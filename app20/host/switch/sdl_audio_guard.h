// app20/host/switch/sdl_audio_guard.h -- [3.5 SW-FREEZE2] the Switch's SDL audio device never makes the quit wait without a bound,
// and the audio thread's CPU time shows in the perf CSV.
//
// Why (docs/v31/w1_SWFREEZE.md, docs/v35/SW-FREEZE2.md): in 3.1 the Parti Modu quit froze because SDL_CloseAudioDevice
// waits (SDL_WaitThread) for SDL's audio thread, and devkitPro's SDL_switchaudio PlayDevice can loop for ever (a buffer that
// finished while the thread starved reads Done, never Playing). 3.1 removed that cause (the thread outranks the emulation);
// this is the second line of defence, so that no other cause can freeze the quit either (SWFREEZE-1).
//
// The link wraps four SDL calls (host/switch/CMakeLists.txt; sdl_audio_guard.cpp has the wrappers, __SWITCH__ only; the
// session's own sources and with them the room identity are untouched):
//   SDL_OpenAudioDevice   puts a heartbeat in front of the device's callback (a counter the audio thread bumps on every
//                         callback), and refuses to open a device once a close was abandoned (game audio is off for the
//                         rest of the run: the session falls back to its frame timer, as with "audio unavailable").
//   SDL_CloseAudioDevice  1. POLL: silences the callback, resumes the device and watches the heartbeat for at most
//                            kProbeBudgetMs. A thread that runs callbacks is alive and will see the shutdown flag.
//                            A thread that does not (it is inside PlayDevice's wait) is WEDGED: the real close is
//                            never called (it would wait for ever); the device is left open.
//                         2. BOUNDED CLOSE: the real close runs on a helper thread; the main thread waits at most
//                            kJoinBudgetMs. If it does not return, it is abandoned too.
//                         So the main thread waits at most kProbeBudgetMs + kJoinBudgetMs, and the quit goes on.
//   SDL_QuitSubSystem /
//   SDL_Quit              after an abandoned close the audio subsystem is not quit (SDL_AudioQuit would close the dead
//                         device again and wait for ever); every other subsystem is.
// A line in app20.log says what happened: "[blt2][switch][audio] close: ..." (close_line).
//
// SWFREEZE-2: the audio thread preempts what runs on its core (in a 2-worker session the second 2D worker on core 2) for the
// few hundred microseconds each 5 ms audio frame needs. The perf CSV (NRO name token "perf") gets, per host frame, the
// audio callbacks and the audio thread's CPU microseconds on each core (columns aud_cb, aud_us, aud_c0_us, aud_c1_us,
// aud_c2_us); the summary line of app20.log gives their statistics. aud_c2_us is the upper bound of what the second 2D
// worker lost to the audio thread on core 2 (it is also on core 2 only when the kernel put the audio thread there).
//
// Everything except the wrappers is portable and host-tested (tests/test_sdl_audio_guard.cpp). host/switch only: no room
// identity input.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace blt2::switch_host::audio_guard {

// the budgets (milliseconds)
constexpr uint32_t kProbeBudgetMs = 1000;   // the poll: callbacks arrive every 21-31 ms when the thread is alive
constexpr uint32_t kProbeStepMs = 5;
constexpr uint64_t kBeatsNeeded = 2;        // callbacks seen after the resume (the first may have been in flight)
constexpr uint32_t kJoinBudgetMs = 1500;    // the real close on its helper thread
constexpr uint32_t kMaxWaitMs = kProbeBudgetMs + kJoinBudgetMs + 100;   // the most the quit waits for audio, in all

// SDL_INIT_AUDIO (SDL.h, 0x10; checked against SDL.h in sdl_audio_guard.cpp on the Switch build)
constexpr uint32_t kSdlInitAudio = 0x00000010u;
constexpr uint32_t kSdlInitEverything = 0x0000FFFFu;

enum class Outcome {
  Closed,         // the thread was alive and the real close returned in time
  ThreadWedged,   // no callbacks: the real close was not called, the device is left open
  CloseTimedOut,  // the thread was alive but the real close did not return in time: abandoned
  HelperFailed,   // the helper thread could not be started: abandoned (never an unbounded wait)
};

// what a close needs from the platform (the Switch's wrappers implement it; tests use a model)
struct Ops {
  virtual ~Ops() = default;
  virtual void resume() = 0;                          // silence the callback, SDL_PauseAudioDevice(id, 0)
  virtual uint64_t beats() = 0;                       // the heartbeat: callbacks run so far
  virtual bool close_bounded(uint32_t budget_ms, bool* helper_started) = 0;   // the real close; true = it returned in time
  virtual void sleep_ms(uint32_t ms) = 0;
  virtual uint64_t now_ms() = 0;
};

struct Result {
  Outcome outcome = Outcome::Closed;
  uint64_t beats_seen = 0;   // callbacks during the poll
  uint32_t probe_ms = 0;     // how long the poll took
  uint32_t close_ms = 0;     // how long the bounded close took (0 when it was not started)
  uint32_t total_ms = 0;
};

// the whole procedure: poll, then (only for a live thread) the bounded close
Result bounded_close(Ops& ops);

// "[blt2][switch][audio] close: ..." (newline-terminated); the device label is "game" / "menu sounds" / "device #n"
std::string close_line(const Result& r, const char* what);
inline bool abandoned(Outcome o) { return o != Outcome::Closed; }

// the run's state: after an abandoned close no audio device opens again and the audio subsystem is not quit
bool dead();
void mark_dead();
void reset_for_test();
// the flags SDL_QuitSubSystem may be given: the audio bit is stripped once dead
uint32_t quit_flags(uint32_t flags);

// ---------------------------------------------------------------------------------------- the perf CSV's audio columns
// The Horizon system tick (19.2 MHz) in microseconds
constexpr uint64_t kSystemTickHz = 19200000;
constexpr int32_t ticks_to_us(uint64_t ticks) { return static_cast<int32_t>(ticks * 1000000ull / kSystemTickHz); }

constexpr int kCpuSlots = 4;    // audio threads tracked at once (the game's device, the menu sounds' device, spare)
constexpr int kCpuCores = 3;    // the application's cores 0..2

struct CpuReading {
  bool present = false;       // a device with a known audio thread sits in this slot
  bool fresh = false;         // a new thread since the last sample: its tick counts start from 0
  bool ok = false;            // the tick counts could be read (svcGetInfo succeeded)
  uint64_t ticks[kCpuCores] = {0, 0, 0};
};

// One host frame's audio numbers (-1 = not measured)
struct AudioFrame {
  int32_t cb = -1;       // audio callbacks since the previous sample
  int32_t us = -1;       // the audio threads' CPU time since the previous sample, all cores
  int32_t core_us[kCpuCores] = {-1, -1, -1};
};

class CpuMeter {
 public:
  // the deltas since the last call; callbacks = the heartbeat's total (all devices)
  AudioFrame update(const CpuReading (&r)[kCpuSlots], uint64_t callbacks_total);
  void reset() { *this = CpuMeter(); }

 private:
  uint64_t last_[kCpuSlots][kCpuCores] = {};
  bool have_[kCpuSlots] = {};
  uint64_t last_cb_ = 0;
  bool have_cb_ = false;
};

// __SWITCH__ only (the wrappers' state): the audio columns of this frame, from the main thread. {-1,..} elsewhere.
AudioFrame sample_audio_frame();
// a session ended: the next sample is a new baseline
void audio_frame_reset();

}  // namespace blt2::switch_host::audio_guard
