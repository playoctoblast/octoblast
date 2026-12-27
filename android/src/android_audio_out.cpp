// android/src/android_audio_out.cpp -- AND-SES-1: the SDL side of the shared output (audio_out_mux.h; docs/v35/AND-SES-1.md).
//
// The one real device is SDL's own default playback device (__real_SDL_OpenAudioDevice: OpenSL ES or AAudio, whichever SDL
// picked), 48 kHz stereo int16, opened by the first playback open of the app and kept until the process ends. Each client's
// rate is converted by an SDL_AudioStream. A helper thread (started with the first open) reopens a device the system took
// away and writes the counters line every 10 s while clients exist ("[android] audio: shared output: ...").
// Not one line of app20/ changed: the session, the voice host and the menu sounds call SDL as on the desktop.
#include "android_audio_out.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#include "audio_out_mux.h"

extern "C" {
SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char* device, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained,
                                             int allowed_changes);
void __real_SDL_CloseAudioDevice(SDL_AudioDeviceID dev);
void __real_SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int pause_on);
void __real_SDL_LockAudioDevice(SDL_AudioDeviceID dev);
void __real_SDL_UnlockAudioDevice(SDL_AudioDeviceID dev);
void __real_SDL_Quit(void);                      // [3.5 AND-KAPANIS] the app's quit calls reach the wrappers below first
void __real_SDL_QuitSubSystem(Uint32 flags);
}

#ifndef OCTO_AUDIO_LOG_TAG   // [3.7 Q-IOS1] ios/app compiles this file as well
#define OCTO_AUDIO_LOG_TAG "[android]"
#endif

namespace {

using namespace octo_audio;

uint64_t now_ms() {
  using namespace std::chrono;
  return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

void logf(const std::string& s) { std::fprintf(stderr, OCTO_AUDIO_LOG_TAG " audio: %s\n", s.c_str()); }

class SdlConverter : public Converter {
 public:
  explicit SdlConverter(SDL_AudioStream* s) : s_(s) {}
  ~SdlConverter() override { SDL_FreeAudioStream(s_); }
  bool put(const int16_t* stereo, uint32_t frames) override {
    return SDL_AudioStreamPut(s_, stereo, int(frames * 4u)) == 0;
  }
  uint32_t available() override {
    const int b = SDL_AudioStreamAvailable(s_);
    return b > 0 ? uint32_t(b) / 4u : 0u;
  }
  uint32_t get(int16_t* stereo, uint32_t frames) override {
    const int b = SDL_AudioStreamGet(s_, stereo, int(frames * 4u));
    return b > 0 ? uint32_t(b) / 4u : 0u;
  }

 private:
  SDL_AudioStream* s_;
};

class SdlRealPort : public RealPort {
 public:
  uint32_t open(RealCb cb, void* user, std::string* err) override {
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
      if (err) *err = "the SDL audio subsystem is not initialised";
      return 0;
    }
    cb_ = cb;
    user_ = user;
    SDL_AudioSpec want{}, got{};
    want.freq = kOutRate;
    want.format = AUDIO_S16SYS;
    want.channels = kOutChannels;
    want.samples = kOutSamples;
    want.callback = &SdlRealPort::sdl_cb;
    want.userdata = this;
    const SDL_AudioDeviceID id = __real_SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);   // SDL converts to the device's own format
    if (id == 0) {
      if (err) *err = SDL_GetError();
      return 0;
    }
    const char* drv = SDL_GetCurrentAudioDriver();
    char b[200];
    std::snprintf(b, sizeof b, "shared output: device %u open on %s, %d Hz, %d ch, %d frames (the one device for game sound, voice and menu sounds)",
                  unsigned(id), drv ? drv : "?", got.freq, int(got.channels), int(got.samples));
    logf(b);
    return id;
  }
  void close(uint32_t id) override { __real_SDL_CloseAudioDevice(id); }
  void pause(uint32_t id, bool paused) override { __real_SDL_PauseAudioDevice(id, paused ? 1 : 0); }
  bool alive(uint32_t id) override { return SDL_GetAudioDeviceStatus(id) != SDL_AUDIO_STOPPED; }
  std::unique_ptr<Converter> converter(int src_rate) override {
    SDL_AudioStream* s = SDL_NewAudioStream(AUDIO_S16SYS, kOutChannels, src_rate, AUDIO_S16SYS, kOutChannels, kOutRate);
    if (s == nullptr) return nullptr;
    return std::make_unique<SdlConverter>(s);
  }
  void log(const std::string& line) override { logf(line); }

 private:
  static void SDLCALL sdl_cb(void* user, Uint8* stream, int len) {
    auto* self = static_cast<SdlRealPort*>(user);
    if (self->cb_ == nullptr || len <= 0) {
      std::memset(stream, 0, size_t(len > 0 ? len : 0));
      return;
    }
    self->cb_(self->user_, reinterpret_cast<int16_t*>(stream), uint32_t(len) / 4u);
  }
  RealCb cb_ = nullptr;
  void* user_ = nullptr;
};

std::atomic<bool> g_made{false};   // lock / unlock / close / pause before the first playback open: SDL's own ids, no mux needed

// [3.5 AND-KAPANIS] the helper is joinable: the app's SDL_Quit wrapper stops and joins it before SDL closes the device (the old
// detached loop polled SDL_GetAudioDeviceStatus while SDL_AudioQuit was closing the same device: both closed it, SDL_WaitThread ran
// twice on one thread object and the second free aborted, H-113)
struct Helper {
  std::mutex m;
  std::condition_variable cv;
  bool stop = false;
  bool kick = false;   // [3.7 Q-ARKAPLAN] the app was hidden or is back: step now, not at the next tick
  std::thread th;
};
Helper& helper() {
  static Helper* h = new Helper;   // never destroyed
  return *h;
}
std::atomic<bool> g_final{false};   // SDL_Quit is running or has run: no playback open works any more, no call reaches SDL's devices
std::atomic<int> g_quit_busy{0};    // an SDL_Quit / SDL_QuitSubSystem(AUDIO) is in progress: no open reopens the real device
OutputMux* g_mux = nullptr;
// [3.6 H-131] ONE gate between "may a playback open start?" and "the app's quit begins". The flags above were checked and the real
// device was reopened (resume) / opened (mux open) in separate steps, so an opener on another thread could pass the check just before
// a quit started and then reopen SDL's device while SDL_Quit / SDL_QuitSubSystem(AUDIO) closed it (the same double close as H-113).
// An open now holds the gate from its flag check to the end of the mux open; the quit takes the gate to raise its flags, so every
// open either finished before the quit began (the quiesce then closes its device under the mux's own lock) or sees the flags.
// Never held while quiescing or while SDL quits (no lock cycle: the quit takes the gate only briefly, the open takes dev_mu_ inside it).
std::mutex g_open_gate;
void (*g_test_gap)() = nullptr;   // host test only (octo_audio_out_set_test_gap)
std::atomic<bool> g_hidden{false};   // [3.7 Q-ARKAPLAN] octo_audio_out_set_hidden, also before the first playback open

OutputMux* mux() {
  // never destroyed (heap, no static destructor)
  static std::mutex* m = new std::mutex;
  std::lock_guard<std::mutex> lk(*m);
  if (g_mux == nullptr) {
    g_mux = new OutputMux(*new SdlRealPort);
    g_mux->set_hidden(g_hidden.load());
    Helper& h = helper();
    h.th = std::thread([&h] {
      for (;;) {
        {
          std::unique_lock<std::mutex> lk2(h.m);
          h.cv.wait_for(lk2, std::chrono::milliseconds(250), [&h] { return h.stop || h.kick; });
          if (h.stop) return;
          h.kick = false;
        }
        g_mux->set_hidden(g_hidden.load());   // the last word, also when it came while the output was being made
        g_mux->service(now_ms());   // g_mux is set before this thread started
      }
    });
  }
  return g_mux;
}

bool virtual_id(SDL_AudioDeviceID dev) { return dev >= kFirstClientId && dev <= 0x7FFFu; }

// before the SDL audio subsystem can quit: stop the helper (final only: joined), then close the real device once from the mux
void before_audio_quit(bool final_stop) {
  {
    std::lock_guard<std::mutex> gate(g_open_gate);   // [3.6 H-131] an open in flight finishes first; later ones see the flags
    g_quit_busy.fetch_add(1);
    if (final_stop) g_final.store(true);
  }
  if (!g_made.load()) return;   // the shared output was never used: nothing of ours is open
  OutputMux* m = mux();
  if (final_stop) {
    Helper& h = helper();
    {
      std::lock_guard<std::mutex> lk(h.m);
      h.stop = true;
    }
    h.cv.notify_all();
    if (h.th.joinable() && h.th.get_id() != std::this_thread::get_id()) h.th.join();
  }
  m->quiesce(final_stop);
}

// [3.7 Q-ARKAPLAN] a device whose close did not come back: SDL_AudioQuit would close and wait for the same device again
bool close_stuck() {
  if (!g_made.load() || !mux()->close_stuck()) return false;
  logf("shared output: SDL's audio stays up: a device has not been given back");
  return true;
}

void after_audio_quit(bool still_up) {
  std::lock_guard<std::mutex> gate(g_open_gate);   // [3.6 H-131] the resume and the end of "quit busy" are one step for the openers
  if (g_made.load() && !g_final.load() && still_up) mux()->resume();   // only a reference went: the clients get their device back
  g_quit_busy.fetch_sub(1);
}

}  // namespace

void octo_audio_out_start() { SDL_SetHint(SDL_HINT_ANDROID_BLOCK_ON_PAUSE_PAUSEAUDIO, "0"); }

void octo_audio_out_set_hidden(bool hidden) {
  g_hidden.store(hidden);
  if (!g_made.load()) return;   // the first playback open reads it
  mux()->set_hidden(hidden);
  Helper& h = helper();
  {
    std::lock_guard<std::mutex> lk(h.m);
    h.kick = true;
  }
  h.cv.notify_all();
}

bool octo_audio_out_enabled() {
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  return true;
#else
  static const bool on = [] {
    const char* v = std::getenv("BLT2_ANDROID_AUDIO_MUX");   // TEST channel: octoblast_test_env.txt
    const bool off = v != nullptr && std::strcmp(v, "0") == 0;
    if (off) logf("shared output OFF (TEST knob BLT2_ANDROID_AUDIO_MUX=0): every playback device goes to SDL as before AND-SES-1");
    return !off;
  }();
  return on;
#endif
}

SDL_AudioDeviceID octo_audio_out_open(const char* device, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int allowed_changes) {
  if (desired == nullptr || desired->format != AUDIO_S16SYS || desired->channels != kOutChannels || desired->callback == nullptr) {
    logf("a playback device that is not stereo int16 with a callback goes to SDL itself");
    return __real_SDL_OpenAudioDevice(device, 0, desired, obtained, allowed_changes);
  }
  ClientSpec s;
  s.freq = desired->freq > 0 ? desired->freq : kOutRate;
  s.channels = desired->channels;
  s.samples = desired->samples > 0 ? desired->samples : 1024;
  s.cb = reinterpret_cast<ClientCb>(desired->callback);
  s.user = desired->userdata;
  // [3.5 AND-SES-2] what the client is, for the log lines, from the shape its opener asks for (the app's three openers ask for
  // fixed shapes: session/sdl_io.cpp 32,728 Hz / 1024, host/desktop/voice_host.cpp open_out 48 kHz / 480, sfx/menu_sfx_sdl.h
  // 48 kHz / 512). A label only: nothing is decided by it.
  s.role = (s.freq == 32728 && s.samples == 1024) ? "game"
           : (s.freq == 48000 && s.samples == 480) ? "voice"
           : (s.freq == 48000 && s.samples == 512) ? "menu"
                                                   : "other";
  std::lock_guard<std::mutex> gate(g_open_gate);   // [3.6 H-131] held to the end of the open (see g_open_gate)
  if (g_final.load() || g_quit_busy.load() > 0) {   // [3.5 AND-KAPANIS] SDL's audio subsystem is going away
    SDL_SetError("octoblast: the shared audio output is stopped (the app is quitting)");
    return 0;
  }
  if (g_test_gap != nullptr) g_test_gap();
  OutputMux* m = mux();
  g_made.store(true);
  m->resume();   // after a non-final quiesce (an SDL audio quit that only dropped a reference)
  std::string err;
  const uint32_t id = m->open(s, &err);
  if (id == 0) {
    logf("a playback open failed: " + err);
    SDL_SetError("%s", err.c_str());
    return 0;
  }
  if (obtained != nullptr) {
    *obtained = *desired;
    obtained->freq = s.freq;
    obtained->samples = Uint16(s.samples);
    obtained->silence = 0;
    obtained->size = Uint32(s.samples) * Uint32(s.channels) * 2u;
  }
  return id;
}

// after the final stop a client id of ours is answered here (no-op), never passed on to SDL, whose device table is gone or going
bool octo_audio_out_close(SDL_AudioDeviceID dev) {
  if (!g_made.load()) return false;
  return mux()->close(dev) || (g_final.load() && virtual_id(dev));
}
bool octo_audio_out_pause(SDL_AudioDeviceID dev, int pause_on) {
  if (!g_made.load()) return false;
  return mux()->pause(dev, pause_on != 0) || (g_final.load() && virtual_id(dev));
}
bool octo_audio_out_lock(SDL_AudioDeviceID dev) {
  if (!g_made.load()) return false;
  return mux()->lock(dev) || (g_final.load() && virtual_id(dev));
}
bool octo_audio_out_unlock(SDL_AudioDeviceID dev) {
  if (!g_made.load()) return false;
  return mux()->unlock(dev) || (g_final.load() && virtual_id(dev));
}

void octo_audio_out_set_test_gap(void (*gap)()) { g_test_gap = gap; }

void octo_audio_out_service_now() {
  if (g_made.load() && !g_final.load()) mux()->service(now_ms());
}

std::string octo_audio_out_stats_line() { return g_made.load() ? mux()->stats_line() : std::string("shared output: not used yet"); }

extern "C" {

void __wrap_SDL_LockAudioDevice(SDL_AudioDeviceID dev) {
  if (!octo_audio_out_lock(dev)) __real_SDL_LockAudioDevice(dev);
}

void __wrap_SDL_UnlockAudioDevice(SDL_AudioDeviceID dev) {
  if (!octo_audio_out_unlock(dev)) __real_SDL_UnlockAudioDevice(dev);
}

// [3.5 AND-KAPANIS, H-113] the app's quit calls (DesktopApp::shutdown, voice_host.cpp): the shared output stops in order first
void __wrap_SDL_Quit(void) {
  before_audio_quit(true);
  if (close_stuck()) __real_SDL_QuitSubSystem(SDL_INIT_EVERYTHING & ~Uint32(SDL_INIT_AUDIO));   // [3.7 Q-ARKAPLAN]
  else __real_SDL_Quit();
  after_audio_quit(false);
}

void __wrap_SDL_QuitSubSystem(Uint32 flags) {
  const bool audio = (flags & SDL_INIT_AUDIO) != 0;
  if (audio) before_audio_quit(false);
  if (audio && close_stuck()) flags &= ~Uint32(SDL_INIT_AUDIO);   // [3.7 Q-ARKAPLAN]
  __real_SDL_QuitSubSystem(flags);
  if (audio) after_audio_quit(SDL_WasInit(SDL_INIT_AUDIO) != 0);
}

}  // extern "C"
