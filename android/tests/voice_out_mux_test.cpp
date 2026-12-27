// android/tests/voice_out_mux_test.cpp -- AND-SES-2: the RECEIVED voice must be AUDIBLE on the phone's shared output.
//
// AND-SES-1 proved the shared output (android/src/audio_out_mux.*) with a stand-in voice host that adds a constant. This test
// puts the REAL voice engine (app20/voice: jitter buffers, playout clock, Opus decode, ring, mix_into) behind it, pulled by a
// device thread in REAL time with the phone's cadence (48 kHz, 512 frames per callback), through SDL's own rate converter
// (SDL_AudioStream, as on the phone). The voice room output is the voice host's out_cb rule (voice_host.cpp) and the game is the
// session's audio callback rule (sdl_io.cpp: the game's samples, then the voice hook) at 32,728 Hz / 1024 frames.
//
// The engine runs in its loopback mode (BLT2_VOICE_LOOPBACK: outside a room it plays its own frames as seat 7, no network) with
// an injected microphone (a tone), so every received frame goes through the same jitter buffer -> clock -> decode -> ring path as a
// frame from the relay. The sequence of the phone (AND-SES-2): the room (voice client only), the game (game client opened, voice
// mixed into it), the game ends (back to the room). Every step must show the voice AUDIBLE on the device's output, not only
// decoded frames: the check that would have caught AND-SES-2.
//
// Build and run: android/tools/andses2_hosttest.sh (this Mac, offline: vendored Opus / SpeexDSP, Homebrew SDL2 for SDL_AudioStream).
#include <SDL.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../src/audio_out_mux.h"
#include "session/voice_mix_hook.h"
#include "voice/engine.h"

namespace {
int g_fail = 0, g_checks = 0;
#define CHECK(c)                                               \
  do {                                                         \
    ++g_checks;                                                \
    if (!(c)) {                                                \
      ++g_fail;                                                \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); \
    }                                                          \
  } while (0)

using namespace octo_audio;
using Clock = std::chrono::steady_clock;

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
uint64_t now_us() { return blt2::voice::Engine::now_us(); }

// ---- the converter of the phone: SDL_AudioStream (android_audio_out.cpp SdlConverter) ----
class SdlConv : public Converter {
 public:
  explicit SdlConv(int src) : s_(SDL_NewAudioStream(AUDIO_S16SYS, 2, src, AUDIO_S16SYS, 2, kOutRate)) {}
  ~SdlConv() override { SDL_FreeAudioStream(s_); }
  bool ok() const { return s_ != nullptr; }
  bool put(const int16_t* s, uint32_t f) override { return SDL_AudioStreamPut(s_, s, int(f * 4u)) == 0; }
  uint32_t available() override {
    const int b = SDL_AudioStreamAvailable(s_);
    return b > 0 ? uint32_t(b) / 4u : 0u;
  }
  uint32_t get(int16_t* o, uint32_t f) override {
    const int b = SDL_AudioStreamGet(s_, o, int(f * 4u));
    return b > 0 ? uint32_t(b) / 4u : 0u;
  }

 private:
  SDL_AudioStream* s_;
};

// ---- the one real device: a thread that renders 512 frames every 512 / 48000 s, like OpenSL ES on the phone ----
struct Speaker {   // what the device played, classified
  std::atomic<uint64_t> frames{0}, voice{0}, game_only{0}, game_voice{0};
};
constexpr int16_t kGame = 4000;   // the game's samples (constant)

class RtPort : public RealPort {
 public:
  Speaker spk;
  std::atomic<bool> game_on{false};
  ~RtPort() override { stop(); }
  uint32_t open(RealCb cb, void* user, std::string*) override {
    cb_ = cb;
    user_ = user;
    run_.store(true);
    th_ = std::thread([this] { loop(); });
    return 7;
  }
  void close(uint32_t) override { stop(); }
  void pause(uint32_t, bool p) override { paused_.store(p); }
  bool alive(uint32_t) override { return true; }
  std::unique_ptr<Converter> converter(int r) override {
    auto c = std::make_unique<SdlConv>(r);
    return c->ok() ? std::move(c) : nullptr;
  }
  void log(const std::string& l) override { std::printf("   [mux] %s\n", l.c_str()); }
  void stop() {
    if (run_.exchange(false) && th_.joinable()) th_.join();
  }

 private:
  void loop() {
    std::vector<int16_t> buf(size_t(kOutSamples) * 2);
    const auto period = std::chrono::nanoseconds(int64_t(1e9 * kOutSamples / kOutRate));
    auto next = Clock::now();
    while (run_.load()) {
      next += period;
      std::this_thread::sleep_until(next);
      if (paused_.load()) continue;
      cb_(user_, buf.data(), kOutSamples);
      for (int i = 0; i < kOutSamples; ++i) {
        const int x = buf[size_t(i) * 2];
        spk.frames.fetch_add(1, std::memory_order_relaxed);
        if (game_on.load(std::memory_order_relaxed)) {
          if (std::abs(x - kGame) <= 2) spk.game_only.fetch_add(1, std::memory_order_relaxed);
          else if (x != 0) spk.game_voice.fetch_add(1, std::memory_order_relaxed);
        } else if (x != 0) {
          spk.voice.fetch_add(1, std::memory_order_relaxed);
        }
      }
    }
  }
  RealCb cb_ = nullptr;
  void* user_ = nullptr;
  std::atomic<bool> run_{false}, paused_{true};
  std::thread th_;
};

// ---- the voice host (app20/host/desktop/voice_host.cpp): out_cb and game_mix, one consumer of the ring at a time ----
blt2::voice::Engine* g_eng = nullptr;
std::atomic<bool> g_mixing{false};
bool host_mix(int16_t* stereo, uint32_t frames, int rate) {
  if (!g_eng || g_mixing.exchange(true)) return false;
  const bool r = g_eng->mix_into(stereo, frames, rate, true);
  g_mixing.store(false);
  return r;
}
bool game_mix(void*, int16_t* stereo, uint32_t frames, int rate, bool) { return host_mix(stereo, frames, rate); }
void voice_out_cb(void*, uint8_t* stream, int len) {   // VoiceHost::out_cb
  std::memset(stream, 0, size_t(len));
  const uint64_t last = blt2::session::g_voice_mix.last_call_us.load(std::memory_order_relaxed);
  if (last != 0 && now_us() - last < 150000) return;   // kGameMixRecentUs
  host_mix(reinterpret_cast<int16_t*>(stream), uint32_t(len) / 4u, 48000);
}

// ---- the game: session/sdl_io.cpp audio_callback's order (the game's samples, then the voice hook) ----
void game_cb(void*, uint8_t* stream, int len) {
  auto* out = reinterpret_cast<int16_t*>(stream);
  const uint32_t frames = uint32_t(len) / 4u;
  for (uint32_t i = 0; i < frames * 2; ++i) out[i] = kGame;
  auto& vh = blt2::session::g_voice_mix;
  if (const blt2::session::VoiceMixFn fn = vh.fn.load(std::memory_order_acquire)) {
    fn(vh.user.load(std::memory_order_acquire), out, frames, 32728, true);
    vh.calls.fetch_add(1, std::memory_order_relaxed);
    vh.last_call_us.store(now_us(), std::memory_order_relaxed);
  }
}

uint64_t audible_of(const OutputMux& m, uint32_t id) {
  for (const auto& c : m.stats().clients)
    if (c.id == id) return c.audible;
  return 0;
}

// the UI's heartbeat (the engine sends only while the UI draws, voice/ui_heartbeat.h), as a host does every frame
void pump_ui(int ms) {
  const auto end = Clock::now() + std::chrono::milliseconds(ms);
  while (Clock::now() < end) {
    g_eng->ui_frame_drawn(true);
    sleep_ms(16);
  }
}

// the engine's receive line (voice/engine.h Engine::rx_line), as the phone's log gets it every 10 s
std::mutex g_lines_mu;
std::vector<std::string> g_lines;
void sink(const char* l) {
  std::lock_guard<std::mutex> g(g_lines_mu);
  g_lines.emplace_back(l);
}
// "... key N ..." -> N (the first number after the key text)
long long after(const std::string& line, const char* key) {
  const size_t p = line.find(key);
  if (p == std::string::npos) return -1;
  return std::atoll(line.c_str() + p + std::strlen(key));
}

std::string field(const std::string& j, const char* key) {
  const std::string k = std::string("\"") + key + "\":";
  const size_t p = j.find(k);
  if (p == std::string::npos) return "?";
  const size_t e = j.find_first_of(",}", p + k.size());
  return j.substr(p + k.size(), e - p - k.size());
}

int run() {
  if (SDL_Init(0) != 0) {
    std::printf("SDL_Init: %s\n", SDL_GetError());
    return 2;
  }
  blt2::voice::EngineOptions o;
  o.test_source = "tone:440";
  o.loopback = true;
  blt2::voice::Engine eng(o);
  g_eng = &eng;
  blt2::voice::EngineConfig c;
  c.enabled = true;
  c.always_on = true;   // the tone talks without a key (the voice activity gate)
  c.aec = c.ns = c.agc = false;
  c.volume = 100;
  eng.set_config(c);
  eng.set_room(std::nullopt);
  blt2::session::set_voice_mix(&game_mix, nullptr);
  blt2::voice::Engine::set_log_sink(&sink);

  RtPort port;
  OutputMux mux(port);
  std::string err;

  // 1. the room: only the voice room output (VoiceHost::open_out: 48 kHz, 480 frames) plays
  ClientSpec vs{48000, 2, 480, &voice_out_cb, nullptr, "voice"};
  const uint32_t vid = mux.open(vs, &err);
  CHECK(vid != 0);
  mux.pause(vid, false);
  pump_ui(3000);
  const uint64_t room_audible = audible_of(mux, vid);
  const std::string j1 = eng.debug_json();
  std::printf("-- 1 room: voice client audible %llu frames; engine frames_played %s, produced %s, ring_empty %s; device voice %llu\n",
              (unsigned long long)room_audible, field(j1, "frames_played").c_str(), field(j1, "produced").c_str(),
              field(j1, "ring_empty").c_str(), (unsigned long long)port.spk.voice.load());
  CHECK(std::atoll(field(j1, "frames_played").c_str()) > 50);
  CHECK(room_audible > 48000);   // at least a second of voice heard in three
  CHECK(port.spk.voice.load() > 48000);

  // 2. the game starts: the session's device (32,728 Hz, 1024 frames) carries the voice; the room output yields
  port.game_on.store(true);
  ClientSpec gs{32728, 2, 1024, &game_cb, nullptr, "game"};
  const uint32_t gid = mux.open(gs, &err);
  CHECK(gid != 0);
  mux.pause(gid, false);
  const uint64_t room_before_game = audible_of(mux, vid);
  pump_ui(3000);
  const uint64_t gv = port.spk.game_voice.load(), go = port.spk.game_only.load();
  std::printf("-- 2 game: device game+voice %llu, game only %llu; voice client audible +%llu (must stay ~0: the game carries it)\n",
              (unsigned long long)gv, (unsigned long long)go, (unsigned long long)(audible_of(mux, vid) - room_before_game));
  CHECK(gv > 48000);    // the voice is heard ON TOP of the game sound
  CHECK(go > 0);        // and the game sound is there too (AND-SES-1)
  CHECK(audible_of(mux, vid) - room_before_game <= 4096);   // the room output stayed silent (no voice heard twice)

  // 3. the game ends: the session closes its device; back in the room the voice room output plays again
  mux.close(gid);
  port.game_on.store(false);
  sleep_ms(200);   // past kGameMixRecentUs
  const uint64_t a3 = audible_of(mux, vid), dv3 = port.spk.voice.load();
  pump_ui(3000);
  std::printf("-- 3 back in the room: voice client audible +%llu, device voice +%llu\n",
              (unsigned long long)(audible_of(mux, vid) - a3), (unsigned long long)(port.spk.voice.load() - dv3));
  CHECK(audible_of(mux, vid) - a3 > 48000);
  CHECK(port.spk.voice.load() - dv3 > 48000);

  // 4. the receive line (every 10 s while linked; 9 s ran): it names the stage, here every stage passed
  for (int i = 0; i < 40; ++i) {   // the first line comes 10 s after the engine started
    {
      std::lock_guard<std::mutex> g(g_lines_mu);
      if (!g_lines.empty()) break;
    }
    pump_ui(100);
  }
  std::string rx;
  {
    std::lock_guard<std::mutex> g(g_lines_mu);
    if (!g_lines.empty()) rx = g_lines.back();
  }
  std::printf("-- 4 receive line: %s\n", rx.c_str());
  CHECK(!rx.empty());
  CHECK(rx.find("[voice] receive: link") == 0);
  CHECK(after(rx, "played ") > 50 && after(rx, "audible frames ") > 48000 && after(rx, "decode-failed ") == 0);
  CHECK(after(rx, "volume ") == 100 && rx.find("muted 0x00") != std::string::npos);

  // 5. the same voice at volume 0 (Ayarlar > Sesli sohbet "Ses"): decoded and played, NOTHING audible; the line tells it apart
  const uint64_t a5 = audible_of(mux, vid);
  c.volume = 0;
  eng.set_config(c);
  pump_ui(1500);
  const std::string rx0 = eng.rx_line();
  const long long au0 = after(rx0, "audible frames ");
  pump_ui(1500);
  const std::string rx1 = eng.rx_line();
  std::printf("-- 5 volume 0: voice client audible +%llu; %s\n", (unsigned long long)(audible_of(mux, vid) - a5), rx1.c_str());
  CHECK(after(rx1, "volume ") == 0);
  CHECK(after(rx1, "played ") > after(rx0, "played "));      // still received and decoded
  CHECK(after(rx1, "audible frames ") == au0);               // but nothing audible on the device
  c.volume = 100;
  eng.set_config(c);

  std::printf("   %s\n", mux.stats_line().c_str());
  CHECK(mux.stats_line().find(" voice 48000 Hz") != std::string::npos);
  mux.close(vid);
  blt2::session::set_voice_mix(nullptr, nullptr);
  blt2::voice::Engine::set_log_sink(nullptr);
  g_eng = nullptr;
  port.stop();
  return 0;
}

}  // namespace

int main() {
  const int r = run();
  if (r != 0) return r;
  std::printf("%s: %d checks, %d failed\n", g_fail == 0 ? "PASS" : "FAIL", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
