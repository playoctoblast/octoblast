// android/tests/audio_quit_stress_test.cpp -- AND-KAPANIS (H-113): the app quits while the shared output's helper ticks and clients
// open / close. Build and run: android/tools/andkapanis_hosttest.sh [OUTDIR] [ITERATIONS]
//
// The crash (phone, 1 Dec 2026 23:43, SIGABRT in free <- SDL_WaitThread <- SDL_AudioQuit <- SDL_Quit <- DesktopApp::shutdown):
// SDL_AudioQuit closes every open device; close_audio_device() disables the device and then waits for its thread (SDL_WaitThread),
// and frees it. The shared output's helper polled SDL_GetAudioDeviceStatus(real); "disabled" reads as SDL_AUDIO_STOPPED = "the system
// lost the device", so it called SDL_CloseAudioDevice on the SAME device while SDL_AudioQuit was still waiting for its thread: the
// thread object was waited for and freed twice.
//
// This file is a FAKE of that part of SDL (one output device with its own thread; close = disable, wait for the thread, free; a
// SECOND closer of one device that is still in the table = the double free, counted) under the REAL shared-output code
// (android/src/android_audio_out.cpp + audio_out_mux.cpp). Every iteration runs in its own child process (a crash or hang of the
// code under test counts as a failed iteration): game / voice / menu-like threads open, pause and close clients as fast as they can,
// a ticker calls the helper's service step in a loop (the real helper thread runs too), and the main thread quits the audio
// subsystem the way the app does (SDL_Quit; a dropped reference then SDL_Quit; both references then SDL_Quit). It FAILS when SDL's
// device is closed twice, is touched after the subsystem quit, or a client callback runs after the quit returned.
// With -DSTRESS_BASE (the sources of v35/int, which have no quit wrappers) the quit is SDL's own: the test must FAIL there.
#include <SDL.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/android_audio_out.h"
#include "../src/audio_out_mux.h"

extern "C" {
void __wrap_SDL_Quit(void);
void __wrap_SDL_QuitSubSystem(Uint32 flags);
}

namespace {

// ---------------------------------------------- the fake SDL audio core ----------------------------------------------
struct Thr {
  std::mutex m;
  std::thread th;
};
struct Dev {
  uint32_t id = 0;
  SDL_AudioSpec spec{};
  std::atomic<int> enabled{1}, paused{1}, shutdown{0}, closers{0};
  std::shared_ptr<Thr> thread = std::make_shared<Thr>();
};
std::mutex g_tab;
std::map<uint32_t, std::shared_ptr<Dev>> g_devs;
uint32_t g_next = 2;
std::atomic<int> g_refs{0};
std::atomic<bool> g_up{false};
std::atomic<bool> g_quit_done{false};
std::atomic<int> g_double_close{0}, g_after_quit_calls{0}, g_cb_after_quit{0}, g_cb_inflight{0}, g_opens{0}, g_late_opens_ok{0};

void note_call() {
  if (!g_up.load()) g_after_quit_calls.fetch_add(1);   // SDL's device table is gone: any device call is a use after the quit
}

std::shared_ptr<Dev> lookup(uint32_t id) {
  std::lock_guard<std::mutex> g(g_tab);
  auto it = g_devs.find(id);
  return it == g_devs.end() ? nullptr : it->second;
}

// SDL_audio.c close_audio_device(): disable, wait for the thread, free. A second closer meets a device that is still in the table.
void close_audio_device(const std::shared_ptr<Dev>& d) {
  if (d->closers.fetch_add(1) > 0) {
    g_double_close.fetch_add(1);   // SDL: SDL_WaitThread + SDL_free on the same thread object twice = abort
    return;
  }
  d->enabled.store(0);
  d->shutdown.store(1);
  {
    std::lock_guard<std::mutex> l(d->thread->m);   // SDL_WaitThread
    if (d->thread->th.joinable()) d->thread->th.join();
  }
  std::lock_guard<std::mutex> g(g_tab);
  g_devs.erase(d->id);
}

std::atomic<int> g_quit_slow_ms{0};   // [3.6 H-131] the forced-window iteration: SDL_AudioQuit takes this long after it listed the devices

void audio_quit() {   // SDL_AudioQuit
  std::vector<std::shared_ptr<Dev>> all;
  {
    std::lock_guard<std::mutex> g(g_tab);
    for (auto& [id, d] : g_devs) all.push_back(d);
  }
  if (g_quit_slow_ms.load() > 0) std::this_thread::sleep_for(std::chrono::milliseconds(g_quit_slow_ms.load()));
  for (auto& d : all) close_audio_device(d);
  g_up.store(false);
}

}  // namespace

extern "C" {
SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char*, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int) {
  note_call();
  if (iscapture || !g_up.load()) {
    SDL_SetError("fake: no capture / audio is not initialised");
    return 0;
  }
  std::shared_ptr<Dev> d;
  {
    std::lock_guard<std::mutex> g(g_tab);
    if (!g_devs.empty()) {
      SDL_SetError("Audio device already open");
      return 0;
    }
    d = std::make_shared<Dev>();
    d->id = g_next++;
    d->spec = *desired;
    d->spec.size = Uint32(desired->samples) * desired->channels * 2u;
    g_devs[d->id] = d;
  }
  g_opens.fetch_add(1);
  if (obtained) *obtained = d->spec;
  d->thread->th = std::thread([d] {   // SDL's audio thread
    std::vector<uint8_t> buf(d->spec.size, 0);
    while (!d->shutdown.load()) {
      if (!d->paused.load() && d->enabled.load()) {
        g_cb_inflight.fetch_add(1);
        if (g_quit_done.load()) g_cb_after_quit.fetch_add(1);
        d->spec.callback(d->spec.userdata, buf.data(), int(buf.size()));
        g_cb_inflight.fetch_sub(1);
      }
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  });
  return d->id;
}
void __real_SDL_CloseAudioDevice(SDL_AudioDeviceID id) {
  note_call();
  if (auto d = lookup(id)) close_audio_device(d);
}
void __real_SDL_PauseAudioDevice(SDL_AudioDeviceID id, int p) {
  note_call();
  if (auto d = lookup(id)) d->paused.store(p != 0);
}
void __real_SDL_LockAudioDevice(SDL_AudioDeviceID) { note_call(); }
void __real_SDL_UnlockAudioDevice(SDL_AudioDeviceID) { note_call(); }
SDL_AudioStatus fake_SDL_GetAudioDeviceStatus(SDL_AudioDeviceID id) {
  note_call();
  auto d = lookup(id);
  if (!d || !d->enabled.load()) return SDL_AUDIO_STOPPED;   // disabled while it is being closed: reads as "stopped"
  return d->paused.load() ? SDL_AUDIO_PAUSED : SDL_AUDIO_PLAYING;
}
// as SDL: the audio driver (current_audio) is there until SDL_AudioQuit has finished, also while the last reference is already gone
Uint32 fake_SDL_WasInit(Uint32 flags) { return (flags & SDL_INIT_AUDIO) && g_up.load() ? SDL_INIT_AUDIO : 0; }
const char* fake_SDL_GetCurrentAudioDriver(void) { return "fakeone"; }
void __real_SDL_QuitSubSystem(Uint32 flags) {
  if ((flags & SDL_INIT_AUDIO) && g_refs.load() > 0 && g_refs.fetch_sub(1) == 1) audio_quit();
}
void __real_SDL_Quit(void) {
  if (g_refs.load() > 0) {
    g_refs.store(0);
    audio_quit();
  }
}
}  // extern "C"

namespace {

// ---------------------------------------------- the app's threads ----------------------------------------------
std::atomic<bool> g_stop{false};
std::atomic<uint64_t> g_client_cb{0};

void SDLCALL client_cb(void*, Uint8* stream, int len) { std::memset(stream, 0, size_t(len)); g_client_cb.fetch_add(1); }

SDL_AudioDeviceID app_open(int freq, int samples) {
  SDL_AudioSpec want{}, got{};
  want.freq = freq;
  want.format = AUDIO_S16SYS;
  want.channels = 2;
  want.samples = Uint16(samples);
  want.callback = &client_cb;
  return octo_audio_out_open(nullptr, &want, &got, 0);
}

// open, play, pause, resume, close as fast as it goes (the game, the voice room output, the menu sounds)
void churn(int freq, int samples, unsigned seed) {
  unsigned r = seed;
  auto rnd = [&r] { r = r * 1664525u + 1013904223u; return r >> 16; };
  while (!g_stop.load()) {
    const SDL_AudioDeviceID id = app_open(freq, samples);
    if (id == 0) {
      if (g_quit_done.load()) g_late_opens_ok.fetch_add(0);
      std::this_thread::sleep_for(std::chrono::microseconds(100 + rnd() % 300));
      continue;
    }
    if (g_quit_done.load()) g_late_opens_ok.fetch_add(1);   // an open that WORKED after the quit returned
    if (!octo_audio_out_pause(id, 0)) __real_SDL_PauseAudioDevice(id, 0);
    octo_audio_out_lock(id);
    octo_audio_out_unlock(id);
    std::this_thread::sleep_for(std::chrono::microseconds(rnd() % 1500));
    if (!octo_audio_out_pause(id, 1)) __real_SDL_PauseAudioDevice(id, 1);
    std::this_thread::sleep_for(std::chrono::microseconds(rnd() % 300));
    if (!octo_audio_out_close(id)) __real_SDL_CloseAudioDevice(id);
  }
}

void app_quit() {
#ifdef STRESS_BASE
  __real_SDL_Quit();   // v35/int has no wrappers: SDL's own quit runs beside the helper
#else
  __wrap_SDL_Quit();
#endif
}
void app_quit_sub() {
#ifdef STRESS_BASE
  __real_SDL_QuitSubSystem(SDL_INIT_AUDIO);
#else
  __wrap_SDL_QuitSubSystem(SDL_INIT_AUDIO);
#endif
}

#ifndef STRESS_BASE
// [3.6 H-131] the narrow window of the review of AND-KAPANIS, forced: an opener on another thread has passed the quit flags and is held
// (test gap) inside the open while the app drops its last audio references and quits. Without the open gate the quit proceeds past
// the stuck opener, wakes while SDL_AudioQuit runs (slowed here), and opens SDL's device again: nobody closes it in order and it is
// touched after the quit (in SDL the double close of 1 Dec). With the gate the quit waits for the opener, whose device is then closed in order by the quiesce.
void gap_hold() { std::this_thread::sleep_for(std::chrono::milliseconds(40)); }
int gap_iteration(int it) {
  alarm(20);
  g_refs.store(2);
  g_up.store(true);
  const SDL_AudioDeviceID first = app_open(32728, 1024);   // the shared output exists (g_made), as in a running app
  int fail = 0;
  if (first == 0) {
    std::printf("  iteration %d (gap): the first open failed\n", it);
    return 1;
  }
  octo_audio_out_set_test_gap(&gap_hold);
  g_quit_slow_ms.store(100);
  std::atomic<bool> in_open{false};
  std::thread opener([&] {
    in_open.store(true);
    const SDL_AudioDeviceID id = app_open(48000, 480);   // the voice room's output
    octo_audio_out_set_test_gap(nullptr);
    if (id != 0) octo_audio_out_close(id);
  });
  while (!in_open.load()) std::this_thread::sleep_for(std::chrono::microseconds(50));
  std::this_thread::sleep_for(std::chrono::milliseconds(5));   // the opener is now inside the test gap
  app_quit_sub();
  app_quit_sub();   // the last reference: SDL_AudioQuit runs inside
  g_quit_done.store(true);
  app_quit();
  opener.join();
  if (g_double_close.load() != 0) {
    std::printf("  iteration %d (gap): SDL's device was closed twice (%d)\n", it, g_double_close.load());
    ++fail;
  }
  if (g_after_quit_calls.load() != 0) {
    std::printf("  iteration %d (gap): %d SDL device calls after the audio subsystem quit (an open went past the quit)\n", it,
                g_after_quit_calls.load());
    ++fail;
  }
  return fail == 0 ? 0 : 1;
}
#endif

// one iteration in a child process; returns 0 = ok
int iteration(int it) {
  alarm(20);   // a hang is a failure
  g_refs.store(2);   // main's own init and the voice host's reference
  g_up.store(true);
  const int mode = it % 3;   // 0: SDL_Quit; 1: a dropped reference (audio stays up), then SDL_Quit; 2: both references gone, then SDL_Quit
  std::vector<std::thread> th;
  th.emplace_back(churn, 32728, 1024, 1u + unsigned(it));
  th.emplace_back(churn, 48000, 480, 7u + unsigned(it));
  th.emplace_back(churn, 48000, 512, 13u + unsigned(it));
  std::thread ticker([] {
    while (!g_stop.load()) {
      octo_audio_out_service_now();
      std::this_thread::sleep_for(std::chrono::microseconds(40));
    }
  });
  unsigned r = unsigned(it) * 2654435761u + 12345u;
  const int pre_us = 2000 + int((r >> 8) % 6000);   // the helper and the clients are busy when the quit comes
  std::this_thread::sleep_for(std::chrono::microseconds(pre_us));
  for (int i = 0; i < 2000 && g_client_cb.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));   // slow sanitizer builds
  int fail = 0;
  if (mode == 1) {
    const int before = g_opens.load();
    app_quit_sub();   // only a reference: the audio subsystem stays up and the clients get their device back
    bool back = false;
    for (int i = 0; i < 400 && !back; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      back = g_opens.load() > before;
    }
    if (!back) {
      std::printf("  iteration %d: the device did not come back after a dropped reference\n", it);
      ++fail;
    }
  } else if (mode == 2) {
    app_quit_sub();
    app_quit_sub();   // the last reference: SDL_AudioQuit runs inside
    g_quit_done.store(true);
  }
  app_quit();
  g_quit_done.store(true);
  const int inflight_at_quit = g_cb_inflight.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(3));   // the helper and the churn threads keep calling for a moment
  g_stop.store(true);
  for (auto& t : th) t.join();
  ticker.join();
  if (g_double_close.load() != 0) {
    std::printf("  iteration %d (mode %d): SDL's device was closed twice (%d): SDL_WaitThread / SDL_free on one thread object twice\n", it, mode,
                g_double_close.load());
    ++fail;
  }
  if (g_after_quit_calls.load() != 0) {
    std::printf("  iteration %d (mode %d): %d SDL device calls after the audio subsystem quit\n", it, mode, g_after_quit_calls.load());
    ++fail;
  }
  if (inflight_at_quit != 0 || g_cb_after_quit.load() != 0) {
    std::printf("  iteration %d (mode %d): a callback ran after the quit (in flight %d, started after %d)\n", it, mode, inflight_at_quit,
                g_cb_after_quit.load());
    ++fail;
  }
  if (g_late_opens_ok.load() != 0) {
    std::printf("  iteration %d (mode %d): %d playback opens worked after the quit\n", it, mode, g_late_opens_ok.load());
    ++fail;
  }
  if (g_client_cb.load() == 0) {
    std::printf("  iteration %d (mode %d): no client callback ever ran (the test did not exercise the output)\n", it, mode);
    ++fail;
  }
  return fail == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  const int n = argc > 1 ? std::atoi(argv[1]) : 1000;
  setenv("BLT2_ANDROID_AUDIO_MUX", "1", 1);
  int failed = 0, crashed = 0;
  for (int it = 0; it < n; ++it) {
    std::fflush(stdout);
    const pid_t pid = fork();   // this process has no threads: the child starts clean every time
    if (pid == 0) {
#ifndef STRESS_BASE
      const int r = (it % 4 == 3) ? gap_iteration(it) : iteration(it);   // [3.6 H-131] every fourth: the forced window
#else
      const int r = iteration(it);
#endif
      std::fflush(stdout);
      _exit(r);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) {
      ++crashed;
      std::printf("  iteration %d: the child died with signal %d\n", it, WTERMSIG(st));
    } else if (WEXITSTATUS(st) != 0) {
      ++failed;
    }
  }
  std::printf("%s: %d quit iterations (%s), %d failed checks, %d crashed or hung\n", (failed + crashed) == 0 ? "PASS" : "FAIL", n,
#ifdef STRESS_BASE
              "BASE sources, SDL's own quit",
#else
              "orderly stop before SDL_Quit",
#endif
              failed, crashed);
  return (failed + crashed) == 0 ? 0 : 1;
}
