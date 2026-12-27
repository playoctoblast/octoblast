// android/tests/audio_out_mux_test.cpp -- AND-SES-1: the Android audio ownership on the Mac, against a FAKE SDL that allows only ONE
// open output device (the rule of SDL's Android back ends, OnlyHasDefaultOutputDevice). Build and run: android/tools/andses1_hosttest.sh
//
// Part 1 (mux): OutputMux alone with a fake device and a fake converter: SDL's device semantics for the clients (opened paused,
//   pause, lock against the callback, close waits for a running callback), one real device, paused while nothing plays, a failed
//   open retried, a lost device reopened, render vs open / close / lock from other threads.
// Part 2 (scenario): the REAL code of the phone's three playback openers on top of the REAL shared-output glue
//   (android/src/android_audio_out.cpp, which calls SDL's __real_ functions = this file's fake device):
//     * the session's game audio: app20/session/sdl_io.cpp sdl_audio_open / _pause / _try_push / _close and its audio_callback
//       (the game's samples, the voice hook session::set_voice_mix, the menu sounds' Sink::Game),
//     * the menu sounds: app20/sfx/menu_sfx_sdl.h MenuSfxDevice over the real MenuSfx mixer,
//     * the voice room output: the voice host's open_out / out_cb / game_mix rules (voice_host.cpp: opened by its device worker
//       while a voice link exists, retried every 100 ms, silent while the game's callback carried voice in the last 150 ms).
//   The sequence of the phone (AND-TUR-2B g1/g2/h1/h2): menus, a room with voice on, the game starts (AND-FIX1 releases the menu
//   device, the voice worker runs, the session opens), a menu sound in the game, voice toggled off and on in the game, the app to
//   the background and back, the system loses the device, the game ends (session closes, menu device back), the room, voice off.
//   With the shared output (default): every open works, the fake device is opened once at a time, and the speaker gets the
//   game's samples AND the voice samples together in the game, the voice and the menu sounds in the room.
//   With BLT2_ANDROID_AUDIO_MUX=0 (the old path) the same sequence must REPRODUCE T2B-1 (the session's open fails with
//   "Audio device already open") -- the proof that the fake models the phone. Run with --old to check that.
#include <SDL.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/android_audio_out.h"
#include "../src/audio_out_mux.h"
#include "session/sdl_io.h"
#include "session/voice_mix_hook.h"
#include "sfx/menu_sfx_sdl.h"

namespace {
int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                       \
  do {                                                                 \
    ++g_checks;                                                        \
    if (!(c)) {                                                        \
      ++g_fail;                                                        \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c);         \
    }                                                                  \
  } while (0)

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
uint64_t now_us() {
  using namespace std::chrono;
  return uint64_t(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

// ============================================ Part 1: the mux alone ============================================
using namespace octo_audio;

struct NearConv : Converter {   // nearest-sample rate change, exact for constant signals
  int src;
  std::deque<int16_t> in;   // stereo frames at src
  double pos = 0;
  explicit NearConv(int s) : src(s) {}
  bool put(const int16_t* s, uint32_t f) override {
    in.insert(in.end(), s, s + size_t(f) * 2);
    return true;
  }
  uint32_t available() override {
    const double step = double(src) / kOutRate;
    const double have = double(in.size() / 2) - pos;
    return have <= 0 ? 0u : uint32_t(have / step);
  }
  uint32_t get(int16_t* o, uint32_t f) override {
    const double step = double(src) / kOutRate;
    uint32_t n = 0;
    for (; n < f; ++n) {
      const size_t i = size_t(pos);
      if (i >= in.size() / 2) break;
      o[n * 2] = in[i * 2];
      o[n * 2 + 1] = in[i * 2 + 1];
      pos += step;
    }
    const size_t drop = std::min(size_t(pos), in.size() / 2);
    in.erase(in.begin(), in.begin() + long(drop * 2));
    pos -= double(drop);
    return n;
  }
};

struct FakePort : RealPort {
  std::mutex mu;
  int opens = 0, closes = 0, open_now = 0, max_open = 0, fails_left = 0, pauses = 0;
  bool paused = true, is_alive = true;
  RealCb cb = nullptr;
  void* user = nullptr;
  std::vector<std::string> logs;
  uint32_t open(RealCb c, void* u, std::string* err) override {
    std::lock_guard<std::mutex> g(mu);
    if (fails_left > 0) {
      --fails_left;
      *err = "fake: device busy";
      return 0;
    }
    if (open_now > 0) {
      *err = "Audio device already open";
      return 0;
    }
    ++opens;
    ++open_now;
    max_open = std::max(max_open, open_now);
    cb = c;
    user = u;
    paused = true;
    is_alive = true;
    return uint32_t(opens + 1);
  }
  void close(uint32_t) override {
    std::lock_guard<std::mutex> g(mu);
    ++closes;
    --open_now;
  }
  void pause(uint32_t, bool p) override {
    std::lock_guard<std::mutex> g(mu);
    paused = p;
    ++pauses;
  }
  bool alive(uint32_t) override { return is_alive; }
  std::unique_ptr<Converter> converter(int r) override { return std::make_unique<NearConv>(r); }
  void log(const std::string& l) override {
    std::lock_guard<std::mutex> g(mu);
    logs.push_back(l);
  }
  // the device's thread: one callback if it runs
  bool tick(std::vector<int16_t>& out) {
    RealCb c;
    void* u;
    {
      std::lock_guard<std::mutex> g(mu);
      if (open_now == 0 || paused || !is_alive) return false;
      c = cb;
      u = user;
    }
    out.assign(size_t(kOutSamples) * 2, 0);
    c(u, out.data(), kOutSamples);
    return true;
  }
};

struct ConstSrc {
  int16_t v;
  std::atomic<int> calls{0};
  std::atomic<int> inside{0};
  static void cb(void* u, uint8_t* s, int len) {
    auto* self = static_cast<ConstSrc*>(u);
    self->inside.store(1);
    auto* p = reinterpret_cast<int16_t*>(s);
    for (int i = 0; i < len / 2; ++i) p[i] = self->v;
    self->calls.fetch_add(1);
    self->inside.store(0);
  }
};

void part1() {
  std::printf("-- part 1: the mux alone\n");
  FakePort port;
  OutputMux m(port);
  ConstSrc game{3000}, voice{200};
  ClientSpec gs{kAudioFrequency, 2, 1024, &ConstSrc::cb, &game};
  ClientSpec vs{48000, 2, 480, &ConstSrc::cb, &voice};
  std::string err;
  // a mono or callback-less device is refused (no app device is like that)
  ClientSpec bad = vs;
  bad.channels = 1;
  CHECK(m.open(bad, &err) == 0);
  const uint32_t g = m.open(gs, &err);
  const uint32_t v = m.open(vs, &err);
  CHECK(g != 0 && v != 0 && g != v);
  CHECK(port.opens == 1 && port.max_open == 1);   // two clients, one device
  CHECK(m.owns(g) && m.owns(v) && !m.owns(2) && !m.owns(0x7A10));
  std::vector<int16_t> out;
  CHECK(!port.tick(out));   // both clients opened paused: the device is paused
  CHECK(m.pause(v, false));
  CHECK(!port.paused);
  for (int i = 0; i < 10; ++i) port.tick(out);
  CHECK(out[0] == 200 && out[1] == 200);   // voice only
  CHECK(game.calls.load() == 0);           // a paused client's callback is never called
  CHECK(m.pause(g, false));
  for (int i = 0; i < 10; ++i) port.tick(out);
  CHECK(out[0] == 3200 && out[kOutSamples * 2 - 1] == 3200);   // game + voice in the same buffer
  CHECK(game.calls.load() > 0);
  CHECK(m.stats().together > 0);
  // lock: the callback of that client waits
  CHECK(m.lock(g));
  std::atomic<bool> done{false};
  const int calls_before = game.calls.load();
  std::thread t([&] {
    std::vector<int16_t> o;
    for (int i = 0; i < 8; ++i) port.tick(o);   // needs the game's callback within 8 renders (1024 frames > 3 renders)
    done.store(true);
  });
  sleep_ms(100);
  CHECK(!done.load());
  CHECK(game.calls.load() == calls_before);
  CHECK(m.unlock(g));
  t.join();
  CHECK(done.load());
  // pause both: device paused; close keeps the device open
  m.pause(g, true);
  m.pause(v, true);
  CHECK(port.paused);
  CHECK(m.close(g) && !m.owns(g) && !m.close(g));
  CHECK(port.open_now == 1);
  // a reopen of the game while the voice client still exists: no second device
  const uint32_t g2 = m.open(gs, &err);
  CHECK(g2 != 0 && g2 != g && port.opens == 1);
  m.pause(g2, false);
  // the system loses the device: service() reopens it, the clients play again on the new one
  port.is_alive = false;
  m.service(1);
  CHECK(port.opens == 2 && port.open_now == 1 && port.max_open == 1);
  CHECK(!port.paused);   // the game client plays: the new device runs
  for (int i = 0; i < 6; ++i) port.tick(out);
  CHECK(out[0] == 3000);
  CHECK(m.stats().real_lost == 1);
  // ... and lost again (the audio subsystem was quit: SDL closed every device) just before an open: the open reopens it itself
  port.is_alive = false;
  const uint32_t v2 = m.open(vs, &err);
  CHECK(v2 != 0 && port.opens == 3 && port.open_now == 1 && m.stats().real_lost == 2);
  CHECK(m.close(v2));
  // a failed device open: the client open fails, it is logged; the next try (after the short back-off) works
  {
    FakePort p2;
    p2.fails_left = 1;
    OutputMux m2(p2);
    CHECK(m2.open(vs, &err) == 0);
    CHECK(!err.empty());
    CHECK(m2.open(vs, &err) == 0);   // within 250 ms: no new try (the voice worker asks every 100 ms)
    sleep_ms(300);
    CHECK(m2.open(vs, &err) != 0);
    CHECK(m2.stats().real_open_fails == 1 && m2.stats().client_open_fails == 2);
    bool logged = false;
    for (const auto& l : p2.logs) logged = logged || l.find("open failed") != std::string::npos;
    CHECK(logged);
  }
  // threads: a device thread renders while two threads open / pause / lock / close clients (no deadlock, no lost client)
  {
    FakePort p3;
    OutputMux m3(p3);
    ConstSrc a{10}, b{20};
    const uint32_t keep = m3.open(ClientSpec{48000, 2, 512, &ConstSrc::cb, &a}, &err);
    m3.pause(keep, false);
    std::atomic<bool> stop{false};
    std::thread dev([&] {
      std::vector<int16_t> o;
      while (!stop.load()) {
        p3.tick(o);
        std::this_thread::yield();
      }
    });
    auto churn = [&](int rate) {
      for (int i = 0; i < 300; ++i) {
        const uint32_t id = m3.open(ClientSpec{rate, 2, 1024, &ConstSrc::cb, &b}, &err);
        if (id == 0) continue;
        m3.pause(id, false);
        m3.lock(id);
        m3.unlock(id);
        m3.lock(keep);
        m3.unlock(keep);
        m3.pause(id, true);
        m3.close(id);
      }
    };
    std::thread c1(churn, kAudioFrequency), c2(churn, 48000);
    c1.join();
    c2.join();
    stop.store(true);
    dev.join();
    const MuxStats s = m3.stats();
    CHECK(s.client_open_fails == 0 && s.clients.size() == 1 && p3.max_open == 1 && s.renders > 0);
  }
}

// ============================================ Part 2: the fake SDL and the scenario ============================================
// SDL's device layer as on the phone (SDL_audio.c with OnlyHasDefaultOutputDevice): ONE output device at a time.
struct FakeDev {
  uint32_t id = 0;
  SDL_AudioSpec spec{};
  bool paused = true;
  bool alive = true;
  std::recursive_mutex mu;
};
std::mutex& g_fs = *new std::mutex;   // never destroyed: the shared output's helper thread may call the fake while the test exits
std::map<uint32_t, std::shared_ptr<FakeDev>>& g_devs = *new std::map<uint32_t, std::shared_ptr<FakeDev>>;
uint32_t g_next_dev = 2;
int g_dev_opens = 0, g_dev_open_fails = 0, g_dev_max_open = 0;
bool g_system_paused = false;   // the app in the background: SDL pauses the device (no callbacks)

std::shared_ptr<FakeDev> dev_of(uint32_t id) {
  std::lock_guard<std::mutex> g(g_fs);
  auto it = g_devs.find(id);
  return it == g_devs.end() ? nullptr : it->second;
}

}  // namespace

extern "C" {
// ---- SDL's own functions (what __real_ reaches on the phone) ----
SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char*, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int) {
  std::lock_guard<std::mutex> g(g_fs);
  if (iscapture) {
    SDL_SetError("fake: no capture here");
    return 0;
  }
  if (!g_devs.empty()) {   // SDL_audio.c: "!iscapture && OnlyHasDefaultOutputDevice": one open output
    ++g_dev_open_fails;
    SDL_SetError("Audio device already open");
    return 0;
  }
  auto d = std::make_shared<FakeDev>();
  d->id = g_next_dev++;
  d->spec = *desired;
  d->spec.size = Uint32(desired->samples) * desired->channels * 2u;
  if (obtained) *obtained = d->spec;
  g_devs[d->id] = d;
  ++g_dev_opens;
  g_dev_max_open = std::max(g_dev_max_open, int(g_devs.size()));
  return d->id;
}
void __real_SDL_CloseAudioDevice(SDL_AudioDeviceID id) {
  auto d = dev_of(id);
  if (!d) return;
  std::lock_guard<std::recursive_mutex> l(d->mu);   // waits for a running callback, as SDL does
  std::lock_guard<std::mutex> g(g_fs);
  g_devs.erase(id);
}
void __real_SDL_PauseAudioDevice(SDL_AudioDeviceID id, int p) {
  if (auto d = dev_of(id)) {
    std::lock_guard<std::recursive_mutex> l(d->mu);
    d->paused = p != 0;
  }
}
void __real_SDL_LockAudioDevice(SDL_AudioDeviceID id) {
  if (auto d = dev_of(id)) d->mu.lock();
}
void __real_SDL_UnlockAudioDevice(SDL_AudioDeviceID id) {
  if (auto d = dev_of(id)) d->mu.unlock();
}
void __real_SDL_Quit(void) {}   // [AND-KAPANIS] the quit wrappers of android_audio_out.cpp call these (android/tests/audio_quit_stress_test.cpp models them)
void __real_SDL_QuitSubSystem(Uint32) {}
void __wrap_SDL_Quit(void);
SDL_AudioStatus fake_SDL_GetAudioDeviceStatus(SDL_AudioDeviceID id) {
  auto d = dev_of(id);
  if (!d || !d->alive) return SDL_AUDIO_STOPPED;
  return d->paused ? SDL_AUDIO_PAUSED : SDL_AUDIO_PLAYING;
}
Uint32 fake_SDL_WasInit(Uint32 flags) { return flags; }
const char* fake_SDL_GetCurrentAudioDriver(void) { return "fakeone"; }

// ---- what the app's SDL calls resolve to on the phone (the --wrap of android/CMakeLists.txt; android_voice.cpp's playback lines) ----
void __wrap_SDL_LockAudioDevice(SDL_AudioDeviceID dev);
void __wrap_SDL_UnlockAudioDevice(SDL_AudioDeviceID dev);
SDL_AudioDeviceID fake_SDL_OpenAudioDevice(const char* device, int iscapture, const SDL_AudioSpec* desired, SDL_AudioSpec* obtained, int ac) {
  if (!iscapture && octo_audio_out_enabled()) return octo_audio_out_open(device, desired, obtained, ac);
  return __real_SDL_OpenAudioDevice(device, iscapture, desired, obtained, ac);
}
void fake_SDL_CloseAudioDevice(SDL_AudioDeviceID dev) {
  if (!octo_audio_out_close(dev)) __real_SDL_CloseAudioDevice(dev);
}
void fake_SDL_PauseAudioDevice(SDL_AudioDeviceID dev, int p) {
  if (!octo_audio_out_pause(dev, p)) __real_SDL_PauseAudioDevice(dev, p);
}
void fake_SDL_LockAudioDevice(SDL_AudioDeviceID dev) { __wrap_SDL_LockAudioDevice(dev); }
void fake_SDL_UnlockAudioDevice(SDL_AudioDeviceID dev) { __wrap_SDL_UnlockAudioDevice(dev); }
}  // extern "C"

namespace {

// ---- the speaker: every running fake device's callback, classified ----
constexpr int16_t kGame = 8000;   // the game's samples (constant: survives any rate change)
constexpr int16_t kVoice = 1000;  // what the voice host adds
// The menu sounds are real waveforms: a few of their frames pass through the constant classes below by chance (tens of frames per
// sound, step 1 shows how many), so "none" in a class with menu sounds playing means "below kNoise".
constexpr uint64_t kNoise = 200;
// The voice heard twice (the room output AND the game's callback) happens only until the game's callback runs again after a gap
// (voice switched on in a game, the return from the background): at most one game buffer (1024 frames at 32,728 Hz = 1501 frames
// at 48 kHz), the shared host's own rule (voice_host.cpp kGameMixRecentUs), the same on the desktop.
constexpr uint64_t kOneGameBuffer = 1501;
struct Ear {
  uint64_t both = 0, game = 0, voice = 0, other = 0, silent = 0, doubled = 0;
  void add(const int16_t* s, size_t frames) {
    for (size_t i = 0; i < frames; ++i) {
      const int x = s[i * 2];
      if (x == 0) ++silent;
      else if (std::abs(x - (kGame + kVoice)) <= 40) ++both;
      else if (std::abs(x - kGame) <= 40) ++game;
      else if (std::abs(x - kVoice) <= 20) ++voice;
      else if (std::abs(x - (kGame + 2 * kVoice)) <= 40) ++doubled;   // the voice twice (own output AND the game's callback)
      else ++other;
    }
  }
  void print(const char* what) const {
    std::printf("   %-34s game+voice %7llu  game %7llu  voice %7llu  other %6llu  silent %7llu  voice-twice %llu\n", what,
                (unsigned long long)both, (unsigned long long)game, (unsigned long long)voice, (unsigned long long)other,
                (unsigned long long)silent, (unsigned long long)doubled);
  }
};

Ear pump(int ms) {
  Ear e;
  if (g_system_paused) {
    sleep_ms(ms);
    return e;
  }
  std::vector<std::shared_ptr<FakeDev>> run;
  {
    std::lock_guard<std::mutex> g(g_fs);
    for (auto& [id, d] : g_devs) run.push_back(d);
  }
  // real time passes too (the yield windows of the voice host and the menu sounds are wall-clock rules)
  const int steps = std::max(1, ms / 10);
  for (int k = 0; k < steps; ++k) {
    for (auto& d : run) {
      std::lock_guard<std::recursive_mutex> l(d->mu);
      if (d->paused || !d->alive) continue;
      const int frames = d->spec.freq / 100;   // 10 ms of this device
      for (int done = 0; done < frames; done += d->spec.samples) {
        std::vector<int16_t> buf(size_t(d->spec.samples) * 2);
        d->spec.callback(d->spec.userdata, reinterpret_cast<Uint8*>(buf.data()), int(buf.size() * 2));
        e.add(buf.data(), size_t(d->spec.samples));
      }
    }
    sleep_ms(10);
  }
  return e;
}

// ---- the game: the session's real sdl_io.cpp ----
AudioQueue g_q;
AudioOut g_out;
void feed_game() {
  std::vector<int16_t> s(2048 * 2, kGame);
  while (g_out && sdl_audio_count(g_out, g_q) < 20000) sdl_audio_try_push(g_out, g_q, s.data(), 2048);
}

// ---- the voice host's room output and hook (voice_host.cpp rules) ----
struct Voice {
  bool on = false;          // voice link up (Sesli sohbet on, in a room)
  SDL_AudioDeviceID out = 0;
  int open_fails = 0;
  std::string last_err;
  static bool game_mix(void*, int16_t* stereo, uint32_t frames, int, bool) {   // VoiceHost::game_mix -> Engine::mix_into
    for (uint32_t i = 0; i < frames * 2; ++i) stereo[i] = int16_t(stereo[i] + kVoice);
    return true;
  }
  static void SDLCALL out_cb(void*, Uint8* stream, int len) {   // VoiceHost::out_cb
    std::memset(stream, 0, size_t(len));
    const uint64_t last = blt2::session::g_voice_mix.last_call_us.load();
    if (last != 0 && now_us() - last < 150000) return;   // kGameMixRecentUs: the game's device carries voice now
    auto* p = reinterpret_cast<int16_t*>(stream);
    for (int i = 0; i < len / 2; ++i) p[i] = kVoice;
  }
  void set(bool v) {   // VoiceHost::init / shutdown
    on = v;
    blt2::session::set_voice_mix(v ? &Voice::game_mix : nullptr, nullptr);
  }
  void worker_tick() {   // VoiceHost::device_loop: open_out / close_out (every 100 ms)
    if (on && out == 0) {
      SDL_AudioSpec want{}, got{};
      want.freq = 48000;
      want.format = AUDIO_S16SYS;
      want.channels = 2;
      want.samples = 480;
      want.callback = &Voice::out_cb;
      out = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
      if (out) SDL_PauseAudioDevice(out, 0);
      else {
        ++open_fails;
        last_err = SDL_GetError();
      }
    } else if (!on && out != 0) {
      SDL_CloseAudioDevice(out);
      out = 0;
    }
  }
};

// ---- the menu sounds: the host's real MenuSfxDevice over the real mixer ----
blt2::sfx::MenuSfxDevice g_sfx;
void menu_sound() {
  auto& m = blt2::sfx::g_menu_sfx();
  static int k = 0;
  m.trigger((k++ % 2) ? blt2::sfx::MenuSfxKind::Confirm : blt2::sfx::MenuSfxKind::Back, blt2::sfx::MenuSfx::now_ms());
  g_sfx.tick(blt2::sfx::MenuSfx::now_ms());
}

bool session_open() {   // the session's open (its helper retries after 1, 2, 4 ... s: here 3 quick tries)
  for (int i = 0; i < 3; ++i) {
    if (sdl_audio_open(g_out, g_q)) return true;
    sleep_ms(20);
  }
  return false;
}

int part2(bool old_path) {
  std::printf("-- part 2: the phone's sequence, %s\n", old_path ? "OLD path (BLT2_ANDROID_AUDIO_MUX=0)" : "shared output");
  CHECK(octo_audio_out_enabled() == !old_path);
  auto& mix = blt2::sfx::g_menu_sfx();
  mix.set_enabled(true);
  mix.set_gain_q15(32768);
  sdl_audio_queue_reset(g_q);
  Voice voice;
  bool session_ok = true, menu_back = true;

  // 1. menus: the host opens the menu sounds' device at start
  CHECK(g_sfx.open(&mix));
  menu_sound();
  Ear e1 = pump(200);
  e1.print("1 menus, a menu sound");
  CHECK(e1.other > 0);

  // 2. a room with voice on: the voice worker opens the room output (and keeps trying every 100 ms)
  voice.set(true);
  for (int i = 0; i < 3; ++i) {
    voice.worker_tick();
    sleep_ms(100);
  }
  menu_sound();
  Ear e2 = pump(300);
  e2.print("2 room, voice on, a menu sound");
  if (!old_path) {
    CHECK(voice.out != 0 && voice.open_fails == 0);
    CHECK(e2.voice > 5000 && e2.other > 0);   // the voice and the menu sound on the one device
  } else {
    std::printf("   old path: voice room output open fails %d (%s)\n", voice.open_fails, voice.last_err.c_str());
  }

  // 3. the game starts: AND-FIX1 releases the menu device, the voice worker runs in the gap, the session opens
  g_sfx.close();
  voice.worker_tick();
  session_ok = session_open();
  std::printf("   session open: %s%s\n", session_ok ? "ok" : "FAILED: ", session_ok ? "" : SDL_GetError());
  if (old_path) {
    std::printf("   old path: T2B-1 %s (the voice room output holds the device, the game has no sound)\n",
                session_ok ? "NOT reproduced" : "reproduced");
    return session_ok ? 1 : 0;   // the old path must fail here, as on the phone
  }
  CHECK(session_ok);
  feed_game();
  g_q.started.store(true);
  sdl_audio_pause(g_out, false);
  feed_game();
  Ear e3 = pump(400);
  for (int i = 0; i < 4; ++i) {
    feed_game();
    Ear x = pump(100);
    e3.both += x.both, e3.game += x.game, e3.voice += x.voice, e3.other += x.other, e3.silent += x.silent, e3.doubled += x.doubled;
  }
  e3.print("3 game, voice on");
  CHECK(e3.both > 30000);   // the game's samples AND the voice samples in the same frames
  CHECK(e3.doubled <= kNoise);
  const uint64_t started0 = mix.started();
  menu_sound();
  feed_game();
  Ear e3b = pump(200);
  e3b.print("3b game, a menu sound");
  CHECK(mix.started() > started0);   // the menu sound went through the game's callback (Sink::Game)
  CHECK(e3b.other > 0 && e3b.both > 0);

  // 4. voice off during the game, then on again
  voice.set(false);
  voice.worker_tick();
  feed_game();
  pump(200);
  feed_game();
  Ear e4 = pump(200);
  e4.print("4 game, voice toggled off");
  CHECK(e4.game > 5000 && e4.both == 0 && e4.voice == 0);
  voice.set(true);
  voice.worker_tick();
  CHECK(voice.out != 0 && voice.open_fails == 0);
  feed_game();
  Ear e4b = pump(300);
  e4b.print("4b game, voice on again");
  CHECK(e4b.both > 5000 && e4b.doubled <= kOneGameBuffer);

  // 5. the app to the background and back (SDL pauses the device; nothing is reopened)
  const int opens_before = g_dev_opens;
  g_system_paused = true;
  pump(500);
  g_system_paused = false;
  feed_game();
  Ear e5 = pump(300);
  e5.print("5 back from the background");
  CHECK(e5.both > 5000 && e5.doubled <= kOneGameBuffer);
  CHECK(g_dev_opens == opens_before);

  // 6. the system loses the device (SDL marks it stopped): the helper reopens it, every client plays on the new one
  {
    std::lock_guard<std::mutex> g(g_fs);
    for (auto& [id, d] : g_devs) d->alive = false;
  }
  octo_audio_out_service_now();
  feed_game();
  Ear e6 = pump(300);
  e6.print("6 after the device was lost");
  CHECK(g_dev_opens == opens_before + 1);
  CHECK(e6.both > 5000);

  // 7. the game ends: the session closes, AND-FIX1's retry opens the menu device again on the next frame, the voice worker runs
  sdl_audio_close(g_out);
  voice.worker_tick();
  menu_back = g_sfx.open(&mix);
  CHECK(menu_back);
  sleep_ms(200);   // past the voice host's and the menu sounds' "the game mixed recently" windows
  menu_sound();
  Ear e7 = pump(400);
  e7.print("7 back in the room, a menu sound");
  CHECK(e7.voice > 5000 && e7.other > 0 && e7.game <= kNoise && e7.both <= kNoise);

  // 8. voice off in the room, a menu sound
  voice.set(false);
  voice.worker_tick();
  menu_sound();
  Ear e8 = pump(300);
  e8.print("8 room, voice off, a menu sound");
  CHECK(e8.voice <= kNoise && e8.other > 0);
  g_sfx.close();

  std::printf("   fake SDL: device opens %d, refused opens %d, at most %d open at once; voice open fails %d\n", g_dev_opens,
              g_dev_open_fails, g_dev_max_open, voice.open_fails);
  std::printf("   %s\n", octo_audio_out_stats_line().c_str());
  CHECK(g_dev_open_fails == 0);
  CHECK(g_dev_max_open == 1);
  CHECK(voice.open_fails == 0);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool old_path = argc > 1 && std::strcmp(argv[1], "--old") == 0;
  if (old_path) {
    setenv("BLT2_ANDROID_AUDIO_MUX", "0", 1);
    const int r = part2(true);
    std::printf("%s: the old path %s T2B-1\n", r == 0 ? "PASS" : "FAIL", r == 0 ? "reproduces" : "does NOT reproduce");
    return r;
  }
  part1();
  part2(false);
  {   // [AND-KAPANIS] the app's SDL_Quit: the shared output closes its one device itself and refuses further opens
    __wrap_SDL_Quit();
    CHECK(g_devs.empty());
    SDL_AudioSpec w{};
    w.freq = 48000;
    w.format = AUDIO_S16SYS;
    w.channels = 2;
    w.samples = 480;
    w.callback = [](void*, Uint8* s, int n) { std::memset(s, 0, size_t(n)); };
    CHECK(octo_audio_out_open(nullptr, &w, nullptr, 0) == 0);
  }
  std::printf("%s: %d checks, %d failed\n", g_fail == 0 ? "PASS" : "FAIL", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
