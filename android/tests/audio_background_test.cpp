// android/tests/audio_background_test.cpp -- Q-ARKAPLAN (H-508): the app is hidden while its shared sound output plays, and the session
// ends (or the app quits) before it is on screen again. Build and run: android/tools/arkaplan_hosttest.sh [OUTDIR]
//
// The hang (phone, 26 Dec 2026, 3 of 3): 4 s after HOME the app leaves the room match. The main thread joins the emulation thread; the
// emulation thread's SDL_QuitSubSystem closes the shared output's real device; SDL_CloseAudioDevice waits for SDL's audio thread
// (SDL_WaitThread, no limit); that thread is in openslES_WaitDevice (SDL_SemWait, no limit) for a buffer the player never finishes,
// because SDL paused the player (openslES_PauseDevices) when the app was hidden; and SDL resumes it only from the main thread's event
// pump (Android_PumpEvents_NonBlocking), which waits in the join. Nobody can go on.
//
// This file is a FAKE of exactly those parts of SDL 2.32.10 (openslES: a paused player finishes no buffer, a close waits for the audio
// thread without a limit; the event pump pauses and resumes the player unless SDL_HINT_ANDROID_BLOCK_ON_PAUSE_PAUSEAUDIO is "0") under
// the REAL shared-output code (android/src/android_audio_out.cpp + audio_out_mux.cpp). Every scenario runs in its own child process
// with an alarm: a hang is "HUNG". With -DBG_BASE (the sources of 17472cc4) the leave scenarios must hang.
#include <SDL.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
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
using Clock = std::chrono::steady_clock;
void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
int64_t ms_since(Clock::time_point t) { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count(); }

int g_fail = 0;
void check(bool ok, const char* what) {
  if (!ok) ++g_fail;
  std::printf("    %s  %s\n", ok ? "ok  " : "FAIL", what);
}

// ---------------------------------------------- the fake SDL / OpenSL ES ----------------------------------------------
struct Dev {
  uint32_t id = 0;
  SDL_AudioSpec spec{};
  std::atomic<int> enabled{1}, paused{1}, shutdown{0}, closers{0};
  std::thread th;
};
std::mutex g_tab;
std::map<uint32_t, std::shared_ptr<Dev>> g_devs;   // SDL's open_devices
uint32_t g_next = 2;
std::atomic<int> g_refs{0};
std::atomic<bool> g_up{false};
std::atomic<int> g_opens{0}, g_closed{0}, g_double_close{0}, g_after_quit{0};
// the one OpenSL player's play state (bqPlayerPlay): paused = no buffer is finished, the audio thread's semaphore is not posted
std::mutex g_pl;
std::condition_variable g_pl_cv;
bool g_player_paused = false;
std::atomic<uint64_t> g_buffers{0};

std::shared_ptr<Dev> lookup(uint32_t id) {
  std::lock_guard<std::mutex> g(g_tab);
  auto it = g_devs.find(id);
  return it == g_devs.end() ? nullptr : it->second;
}
int open_count() {
  std::lock_guard<std::mutex> g(g_tab);
  return int(g_devs.size());
}
void player_state(bool paused) {
  {
    std::lock_guard<std::mutex> g(g_pl);
    g_player_paused = paused;
  }
  g_pl_cv.notify_all();
}
void close_audio_device(const std::shared_ptr<Dev>& d) {   // SDL_audio.c
  if (d->closers.fetch_add(1) > 0) g_double_close.fetch_add(1);
  d->paused.store(1);
  d->shutdown.store(1);
  d->enabled.store(0);
  if (d->th.joinable()) d->th.join();   // SDL_WaitThread: no limit
  std::lock_guard<std::mutex> g(g_tab);
  g_devs.erase(d->id);
  g_closed.fetch_add(1);
}
void audio_quit() {   // SDL_AudioQuit: closes every open device
  std::vector<std::shared_ptr<Dev>> all;
  {
    std::lock_guard<std::mutex> g(g_tab);
    for (auto& [id, d] : g_devs) all.push_back(d);
  }
  for (auto& d : all) close_audio_device(d);
  g_up.store(false);
}
}  // namespace

extern "C" {
SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char*, int, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int) {
  if (!g_up.load()) return 0;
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
  player_state(false);   // openslES_CreatePCMPlayer: a new player is set to PLAYING
  g_opens.fetch_add(1);
  if (obtained) *obtained = d->spec;
  d->th = std::thread([d] {   // SDL_RunAudio
    std::vector<uint8_t> buf(d->spec.size, 0);
    while (!d->shutdown.load()) {
      if (!d->paused.load()) d->spec.callback(d->spec.userdata, buf.data(), int(buf.size()));
      std::unique_lock<std::mutex> l(g_pl);   // PlayDevice + openslES_WaitDevice: until the player finished a buffer, no limit
      g_pl_cv.wait(l, [] { return !g_player_paused; });
      l.unlock();
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
      g_buffers.fetch_add(1);
    }
  });
  return d->id;
}
void __real_SDL_CloseAudioDevice(SDL_AudioDeviceID id) {
  if (!g_up.load()) g_after_quit.fetch_add(1);
  if (auto d = lookup(id)) close_audio_device(d);
}
void __real_SDL_PauseAudioDevice(SDL_AudioDeviceID id, int p) {
  if (!g_up.load()) g_after_quit.fetch_add(1);
  if (auto d = lookup(id)) d->paused.store(p != 0);
}
void __real_SDL_LockAudioDevice(SDL_AudioDeviceID) {}
void __real_SDL_UnlockAudioDevice(SDL_AudioDeviceID) {}
SDL_AudioStatus fake_SDL_GetAudioDeviceStatus(SDL_AudioDeviceID id) {
  auto d = lookup(id);
  if (!d || !d->enabled.load()) return SDL_AUDIO_STOPPED;
  return d->paused.load() ? SDL_AUDIO_PAUSED : SDL_AUDIO_PLAYING;
}
Uint32 fake_SDL_WasInit(Uint32 flags) { return (flags & SDL_INIT_AUDIO) && g_up.load() ? SDL_INIT_AUDIO : 0; }
const char* fake_SDL_GetCurrentAudioDriver(void) { return "fakeSLES"; }
void __real_SDL_QuitSubSystem(Uint32 flags) {
  if ((flags & SDL_INIT_AUDIO) && g_refs.load() > 0 && g_refs.fetch_sub(1) == 1) audio_quit();
}
void __real_SDL_Quit(void) {
  if (g_refs.exchange(0) > 0) audio_quit();
}
}  // extern "C"

namespace {

// ---------------------------------------------- the app ----------------------------------------------
std::atomic<int> g_app_hidden{0};
bool g_sdl_paused = false;   // main thread only

void start_app() {
#ifndef BG_BASE
  octo_audio_out_start();   // android_main.cpp, before the SDL video init
#endif
  g_refs.store(2);   // the host's own init and the session's (core_setup)
  g_up.store(true);
}
// OctoblastActivity.onStop / onStart -> nativeAppBackground, on the activity's thread
void activity(bool hidden) {
  std::thread([hidden] {
#ifndef BG_BASE
    octo_audio_out_set_hidden(hidden);
#endif
    g_app_hidden.store(hidden ? 1 : 0);
  }).join();
}
// Android_PumpEvents_NonBlocking: main thread only
void pump() {
  const bool h = g_app_hidden.load() != 0;
  if (h == g_sdl_paused) return;
  g_sdl_paused = h;
  if (SDL_GetHintBoolean(SDL_HINT_ANDROID_BLOCK_ON_PAUSE_PAUSEAUDIO, SDL_TRUE)) player_state(h);
}
void main_loop(int ms) {   // the app's frames
  const auto t = Clock::now();
  while (ms_since(t) < ms) {
    pump();
    sleep_ms(4);
  }
}

struct Client {
  std::atomic<uint64_t> calls{0};
  SDL_AudioDeviceID id = 0;
  static void SDLCALL cb(void* u, Uint8* s, int len) {
    std::memset(s, 0, size_t(len));
    static_cast<Client*>(u)->calls.fetch_add(1);
  }
  bool open(int freq, int samples) {
    SDL_AudioSpec want{}, got{};
    want.freq = freq;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = Uint16(samples);
    want.callback = &Client::cb;
    want.userdata = this;
    id = octo_audio_out_open(nullptr, &want, &got, 0);
    if (id != 0) octo_audio_out_pause(id, 0);
    return id != 0;
  }
  void close() {
    if (id != 0) octo_audio_out_close(id);
    id = 0;
  }
};

// a session on its own thread, as EmuThreadSession: end() = core_finish + core_teardown there, the main thread joins without a limit
struct Session {
  Client game;
  std::atomic<bool> stop{false};
  std::thread th;
  void start() {
    th = std::thread([this] {
      game.open(32728, 1024);
      while (!stop.load()) sleep_ms(2);
      if (game.id != 0) octo_audio_out_pause(game.id, 1);
      game.close();
      __wrap_SDL_QuitSubSystem(SDL_INIT_AUDIO);
    });
    for (int i = 0; i < 1000 && game.calls.load() == 0; ++i) sleep_ms(1);
  }
  int64_t end() {
    const auto t = Clock::now();
    stop.store(true);
    th.join();   // no pump meanwhile: DesktopApp::stop_session
    return ms_since(t);
  }
};

constexpr int64_t kEndMaxMs = 800;   // the normal time of a session's end (sound included) is far below

bool sound_is_back(Client& c, int within_ms) {
  const uint64_t n = c.calls.load();
  const auto t = Clock::now();
  while (ms_since(t) < within_ms) {
    pump();
    if (c.calls.load() > n + 3) return true;
    sleep_ms(4);
  }
  return false;
}

// the report's case: a room match, voice on, HOME, the leave while hidden, back on screen, a new sound
void leave_hidden(int away_ms, bool voice, bool back_while_leaving) {
  start_app();
  Client menu, vo;
  if (voice) vo.open(48000, 480);
  Session s;
  s.start();
  check(s.game.calls.load() > 0, "the game's sound runs");
  activity(true);
  main_loop(away_ms);
  std::thread back;
  if (back_while_leaving) back = std::thread([] { activity(false); });
  const int64_t ms = s.end();
  if (back.joinable()) back.join();
  std::printf("    the session's end took %lld ms\n", (long long)ms);
  check(ms < kEndMaxMs, "the session ends in the background in its normal time");
#ifndef BG_BASE
  if (!back_while_leaving) {
    sleep_ms(400);   // the helper has ticked again
    check(open_count() == 0, "the sound device stays given back while the app is hidden");
  }
#endif
  activity(false);
  menu.open(48000, 512);
  check(sound_is_back(menu, 1500), "back on screen: the menu sounds play");
  if (voice) check(sound_is_back(vo, 1500), "back on screen: the voice output plays");
  check(open_count() == 1, "one device is open");
  menu.close();
  vo.close();
  __wrap_SDL_Quit();
  check(g_double_close.load() == 0, "no device was closed twice");
  check(g_after_quit.load() == 0, "no device call after SDL's quit");
}

// closed from the recents list while hidden (or the system ends it): the session, then SDL_Quit, all while hidden
void quit_hidden() {
  start_app();
  Client vo;
  vo.open(48000, 480);
  Session s;
  s.start();
  activity(true);
  main_loop(150);
  const auto t = Clock::now();
  s.end();
  vo.close();
  __wrap_SDL_Quit();
  std::printf("    session + SDL_Quit took %lld ms\n", (long long)ms_since(t));
  check(ms_since(t) < 2 * kEndMaxMs, "the app closes while hidden in its normal time");
  check(g_double_close.load() == 0 && g_after_quit.load() == 0, "the device was closed once, nothing after the quit");
}

// only the last reference: SDL's own audio quit inside the hidden session's end
void last_reference_hidden() {
  start_app();
  g_refs.store(1);
  Session s;
  s.start();
  activity(true);
  main_loop(150);
  check(s.end() < kEndMaxMs, "SDL's audio subsystem goes down while hidden");
}

// away for a moment (less than the grace): the same game's sound goes on
void short_away() {
  start_app();
  Session s;
  s.start();
  activity(true);
  main_loop(300);
  activity(false);
  check(sound_is_back(s.game, 1000), "back within the grace: the game's sound goes on by itself");
  check(s.end() < kEndMaxMs, "the session ends on screen in its normal time");
  __wrap_SDL_Quit();
}

// hidden before any sound was opened, a device opened while hidden
void open_while_hidden() {
  start_app();
  activity(true);
  main_loop(50);
  Client c;
  check(c.open(48000, 480), "an open while hidden is accepted");
#ifndef BG_BASE
  main_loop(400);
  check(open_count() == 0, "no sound device is opened while hidden");
#endif
  activity(false);
  check(sound_is_back(c, 1500), "back on screen: it plays");
  c.close();
  __wrap_SDL_Quit();
}

// hide / show again and again, sessions ending at any moment (the owner's "ten leavings in a row")
void many() {
  start_app();
  g_refs.store(1000);
  unsigned r = 26;
  auto rnd = [&r] { r = r * 1664525u + 1013904223u; return int(r >> 16); };
  int64_t worst = 0;
  bool heard = true;
  for (int i = 0; i < 25; ++i) {
    Session s;
    s.start();
    heard = heard && s.game.calls.load() > 0;
    activity(true);
    main_loop(rnd() % 60);
    if (i % 3 == 0) {
      activity(false);
      main_loop(rnd() % 20);
      activity(true);
    }
    worst = std::max(worst, s.end());
    activity(false);
    main_loop(rnd() % 40);
  }
  std::printf("    25 leavings, the slowest %lld ms\n", (long long)worst);
  check(worst < kEndMaxMs, "every leaving ended in its normal time");
  check(heard, "every new session had its sound");
  check(g_double_close.load() == 0, "no device was closed twice");
  __wrap_SDL_Quit();
}

// the audio system itself stops answering while the app is ON SCREEN (no hint, no hiding involved): the close is bounded, the session
// ends, the app quits without closing the dead device again, and sound comes back if the system answers later
void dead_audio(bool recovers) {
  start_app();
  Client menu;
  Session s;
  s.start();
  player_state(true);
  sleep_ms(50);
  const int64_t ms = s.end();
  std::printf("    the session's end took %lld ms\n", (long long)ms);
  check(ms < 3000, "a sound device that does not answer cannot hold the session's end");
  if (recovers) {
    menu.open(48000, 512);
    player_state(false);
    const auto t = Clock::now();
    bool ok = false;
    while (!ok && ms_since(t) < 9000) {   // the app's own retry: an open that failed is tried again
      if (menu.id == 0) menu.open(48000, 512);
      ok = menu.id != 0 && sound_is_back(menu, 100);
      sleep_ms(50);
    }
    check(ok, "the audio system answers again: sound is back");
    menu.close();
  }
  const auto t = Clock::now();
  __wrap_SDL_Quit();
  check(ms_since(t) < 3000, "the app still quits");
  check(g_double_close.load() == 0, "the dead device is not closed a second time");
}

struct Scenario {
  const char* name;
  std::function<void()> fn;
};

}  // namespace

int main() {
  setenv("BLT2_ANDROID_AUDIO_MUX", "1", 1);
  const std::vector<Scenario> all = {
      {"room match left while hidden", [] { leave_hidden(300, false, false); }},
      {"room match left while hidden, voice on", [] { leave_hidden(300, true, false); }},
      {"back on screen exactly while the leaving runs", [] { leave_hidden(300, true, true); }},
      {"left at once (the first moments hidden)", [] { leave_hidden(0, true, false); }},
      {"closed from the recents list while hidden", [] { quit_hidden(); }},
      {"the last audio reference goes while hidden", [] { last_reference_hidden(); }},
      {"away for a moment", [] { short_away(); }},
      {"a sound device opened while hidden", [] { open_while_hidden(); }},
      {"25 leavings in a row", [] { many(); }},
      {"the audio system stops answering on screen", [] { dead_audio(false); }},
      {"... and answers again later", [] { dead_audio(true); }},
  };
  int bad = 0, hung = 0;
  for (const Scenario& s : all) {
    std::printf("  [%s]\n", s.name);
    std::fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
      alarm(15);   // a hang ends here
      s.fn();
      std::fflush(stdout);
      _exit(g_fail == 0 ? 0 : 1);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) {
      ++hung;
      std::printf("    %s (signal %d)\n", WTERMSIG(st) == SIGALRM ? "HUNG: no end within 15 s" : "CRASHED", WTERMSIG(st));
    } else if (WEXITSTATUS(st) != 0) {
      ++bad;
    }
  }
  std::printf("%s: %d scenarios, %d failed, %d hung or crashed\n", bad + hung == 0 ? "PASS" : "FAIL", int(all.size()), bad, hung);
  return bad + hung == 0 ? 0 : 1;
}
