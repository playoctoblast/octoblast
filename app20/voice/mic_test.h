// app20/voice/mic_test.h -- [3.6 MIK-TEST] (Açık İşler O-015) the microphone test of Ayarlar > Sesli sohbet: a live level bar
// and an optional "hear yourself", so a player sees that the microphone works before joining a room.
//
//   host capture callback --push--> [20 ms frames] --the capture chain (voice/dsp.h, as the engine runs it, without the echo
//       canceller)--> level, peak and the speech gate (atomics: the board's bar) and, while "Kendimi duyayım" is on, a 48 kHz
//       ring --mix_into (the host's own voice output, kListenDelayMs later)--> the speaker / headphones
//
// Purely additive: the voice engine (voice/engine.*) is not touched and never sees the test's work; the test sends nothing (no
// socket, no packet). The host runs it only while mic_test_state() says Running: the player asked for it on the board, voice
// chat is on, no match runs, no room voice link exists, a capture path exists, the window has the focus and can be seen. A room,
// a match start or leaving the board stops it (the app also drops the request when the board is left), so a room's own capture
// never meets it; the device the test opened is the room's (same host path, same chosen microphone), so a room that starts
// right after it finds the device as the test left it.
//
// Threads: start / stop / set_* / view on the main thread; push on the one capture thread (or pump_test_source on the main
// thread when the host has no real capture: an injected test source, the automated runs); mix_into on the one audio thread
// that plays the test (the host's own voice output; never the game's callback: the test never runs in a match).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "voice/dsp.h"
#include "voice/ring.h"

namespace blt2::voice {

// What the test does now. The numbers are UiVoice::mic_test_state's (ui/ui_input.h).
enum class MicTestState : uint8_t {
  Off = 0,       // not asked (or the board is not up)
  Running = 1,   // capture open, the bar moves
  Away = 2,      // waits: the window lost the focus or nobody can see it (ruling 75's open-microphone rule)
  NoMic = 3,     // no capture path (a phone without the permission, a console with nothing listed, an open that failed)
  Room = 4,      // a room's voice link exists: the room's microphone path owns the device
  Match = 5,     // a match runs
  VoiceOff = 6,  // Ayarlar' Sesli sohbet is off (voice off = no microphone)
};
const char* to_string(MicTestState s);

struct MicTestIn {
  bool asked = false;           // the player turned the test on (app; dropped when the board is left)
  bool board_open = false;      // Sesli sohbet is the screen
  bool voice_on = false;        // Ayarlar' Sesli sohbet is on
  bool linked = false;          // a room's voice link exists (or the engine's own test loopback room)
  bool session_active = false;  // a match runs (also under Ayarlar opened from the Tab menu)
  bool focused = true;          // the window / application has the input focus
  bool seen = true;             // anyone can see the window (the desktop's presence; consoles: true)
  bool can_capture = true;      // a capture path exists (the host may still find later that the open failed: NoMic)
};
// Pure. Order: not asked, voice off, a match, a room, no capture, away, running.
MicTestState mic_test_state(const MicTestIn& in);

// The bar's scale, the engine's (EngineStatus::mic_level = (dBFS + 60) / 60, clamped to 0..1).
float mic_level_of_db(double dbfs);
// Where the "Hep açık" speech gate sits on that bar (CaptureDsp::kGateDb, the v3-voice gate's -45 dBFS too).
float mic_gate_mark();

// The bar's ballistics, pure: up at once, down by kFallPerFrame per 20 ms frame (full scale in 0.6 s); the peak holds kPeakHold
// frames (1 s) and then falls the same way.
struct MicMeter {
  static constexpr float kFallPerFrame = 1.0f / 30.0f;
  static constexpr int kPeakHold = 50;
  float level = 0;
  float peak = 0;
  int peak_age = 0;
  void frame(float instant);
  void reset() { *this = MicMeter{}; }
};

// The synthetic microphone of the automated runs, the same specs as BLT2_VOICE_TEST_SOURCE (voice/engine.h EngineOptions):
// bursts[:HZ[:ON_MS[:PERIOD_MS]]], tone[:HZ], noise, silence; anything else (wav:...) plays tone:440. 48 kHz mono.
class TestSignal {
 public:
  explicit TestSignal(const std::string& spec);
  void fill(int16_t* out, size_t n);
  bool known() const { return known_; }

 private:
  int kind_ = 0;   // 0 silence, 1 tone, 2 bursts, 3 noise
  double hz_ = 440.0;
  uint64_t on_ = 0, period_ = 1;
  uint64_t sample_ = 0;
  uint32_t rng_ = 12345;
  bool known_ = true;
};

class MicTest {
 public:
  static constexpr int kListenDelayMs = 300;   // "Kendimi duyayım": heard this much later (an echo, not a howl)
  struct View {
    float level = 0;        // 0..1 (the bar; the engine's scale, after the chain: what a room would hear)
    float peak = 0;         // 0..1, held 1 s
    bool speech = false;    // the "Hep açık" gate hears speech (held 300 ms, as the engine's hang-over)
    uint64_t frames = 0;    // 20 ms frames measured since start
    bool heard = false;     // a frame above the floor (-60 dBFS) came since start
  };

  MicTest();
  ~MicTest();
  MicTest(const MicTest&) = delete;
  MicTest& operator=(const MicTest&) = delete;

  // main thread
  void start(const DspConfig& c);   // the meter, the chain and the delay line start fresh
  void stop();
  void set_config(const DspConfig& c);   // aec is ignored (no reference: the test plays only itself)
  void set_listen(bool on, int volume_percent);   // the delayed self-listen at the voices' volume (0..200 %)
  bool active() const { return on_.load(std::memory_order_acquire); }
  bool listening() const { return listen_.load(std::memory_order_relaxed); }
  View view() const;
  // main thread, only where no real capture exists (the single producer then): what elapsed since the last call (at most 200 ms)
  void pump_test_source(const std::string& spec, uint64_t now_us);

  // capture thread (single producer): 48 kHz mono samples
  void push(const int16_t* s, size_t n);
  // audio thread (single consumer): adds the delayed self-listen to `stereo` (interleaved, `frames` at `rate` Hz). write = false
  // computes without writing (a muted output in tests). True when it added samples.
  bool mix_into(int16_t* stereo, uint32_t frames, int rate, bool write);

  // counters (any thread)
  uint64_t listen_samples() const { return listened_.load(std::memory_order_relaxed); }
  uint64_t listen_underruns() const { return underruns_.load(std::memory_order_relaxed); }

 private:
  void frame_done(int16_t* f);

  std::atomic<bool> on_{false};
  std::atomic<bool> listen_{false};
  std::atomic<uint32_t> gen_{0};       // start / stop: each side starts fresh when it sees a new value
  std::atomic<uint32_t> lgen_{0};      // start and every "Kendimi duyayım" turned on: the audio side drops what was queued before
  std::atomic<int> ns_{1}, agc_{1}, gain_{100};
  std::atomic<float> listen_gain_{1.0f};
  // capture side
  uint32_t cap_gen_ = 0;
  std::unique_ptr<CaptureDsp> dsp_;
  int16_t acc_[960] = {};
  size_t acc_n_ = 0;
  MicMeter meter_;
  int speech_hold_ = 0;
  // published
  std::atomic<float> level_{0}, peak_{0};
  std::atomic<bool> speech_{false}, heard_{false};
  std::atomic<uint64_t> frames_{0};
  // the delay line (capture -> audio)
  SpscRing<int16_t> ring_{1u << 15};   // 680 ms at 48 kHz
  // audio side
  uint32_t out_gen_ = 0;
  bool primed_ = false;
  double phase_ = 1.0;
  float prev_ = 0, cur_ = 0;
  std::atomic<uint64_t> listened_{0}, underruns_{0};
  // test source (main thread)
  std::unique_ptr<TestSignal> sig_;
  std::string sig_spec_;
  uint64_t sig_last_us_ = 0;
  uint32_t sig_gen_ = 0;
};

}  // namespace blt2::voice
