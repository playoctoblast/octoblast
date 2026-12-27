// app20/voice/engine.h -- the client voice engine (V3-VOICE, PLAN 8.1 rulings 54 and 60; docs/V3_VOICE.md).
//
// One engine per app (one microphone per device, also in party mode). It owns the voice UDP socket, the Opus
// encoder, one jitter buffer + decoder per speaker and the playout ring. It knows nothing of SDL, the UI or the game:
//
//   host capture callback (or the injected test source) --push_capture--> [ring] --net thread: frame, encode, send-->
//   server --> net thread: jitter buffers, decode, mix --> [ring] --mix_into (audio callback)--> device buffer
//
// mix_into() adds voice AFTER the game's samples are in the buffer (session/voice_mix_hook.h), on the host side of
// the audio queue: the emulated SPU, the game's queue, pacing and stats never see it, so lockstep, the game's state
// and its timing are untouched. Voice off (EngineConfig::enabled false or no room) = no socket, no packet, no mic.
//
// Threads: the main thread calls set_room / set_config / set_ptt / status / ui_frame_drawn; one capture thread calls
// push_capture; one audio thread calls mix_into; the engine's own net thread does everything else.
//
// [v3/voice-fix] (AIR30-V1, PLAN 8.1 ruling 89; docs/V3_VOICEFIX.md) the playout is the net thread's: the jitter buffers
// are popped once per tick of the engine's own 20 ms clock (voice/playout.h), not when the device's buffer runs low.
// mix_into only reads the ring and reports each pull to that clock; the game's audio callback decides nothing about
// voice, and voice changes nothing in the game's callback.
//
// [v3-voice2] The heartbeat gate (voice/ui_heartbeat.h; docs/V3_VOICE2.md 2.2): a voice frame goes out only while the
// host's UI has, within the last ~250 ms, finished drawing a frame that showed this device's microphone mark ("Hep
// açık": the "Mikrofon açık" mark; push-to-talk: any frame). An engine nobody reports frames to sends nothing.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "voice/playout.h"
#include "voice/ring.h"
#include "voice/ui_heartbeat.h"

namespace blt2::voice {

struct RoomLink {
  std::string server;     // "host:port" of the room's lobby; voice goes to the same port over UDP
  std::string room_id;
  int slot = -1;          // this device's real seat (a party's virtual players have no voice)
  std::string token;      // the lobby player_token of that seat (never logged)
  bool operator==(const RoomLink& o) const {
    return server == o.server && room_id == o.room_id && slot == o.slot && token == o.token;
  }
  bool operator!=(const RoomLink& o) const { return !(*this == o); }
};

struct EngineConfig {
  bool enabled = true;
  int volume = 100;       // voice volume 0..200 (others' voices; [v3-voice2] above 100 % through a limiter)
  bool always_on = false; // talk when the microphone hears speech (voice activity) instead of push-to-talk
  uint8_t muted = 0;      // seats not played (bit = slot)
  int bitrate = 24000;
  // [v3-voice2] the capture chain (voice/dsp.h): echo cancellation, noise suppression, automatic gain, microphone level
  bool aec = true;
  bool ns = true;
  bool agc = true;
  int mic_gain = 100;     // 0..200
  bool operator==(const EngineConfig& o) const {
    return enabled == o.enabled && volume == o.volume && always_on == o.always_on && muted == o.muted && bitrate == o.bitrate &&
           aec == o.aec && ns == o.ns && agc == o.agc && mic_gain == o.mic_gain;
  }
};

enum class LinkState : uint8_t { Off, Connecting, Live, NoVoiceServer, Rejected, Failed };
const char* to_string(LinkState s);

struct EngineStatus {
  LinkState state = LinkState::Off;
  uint8_t members = 0;        // seats with a live voice session (server's view)
  uint8_t speaking = 0;       // seats whose voice arrived in the last 250 ms (muted ones too)
  bool talking = false;       // this device transmits right now
  bool capture_wanted = false;// the host should have the microphone open
  float mic_level = 0;        // 0..1 (RMS of the last 20 ms captured, as sent: after the capture chain and the gain)
  uint8_t reject_reason = 0;
  int rtt_ms = -1;            // voice server round trip (PING/PONG)
};

// [v3-switch-voice] a thread the engine started through EngineOptions::spawn; join() waits for its body to return
class ThreadHandle {
 public:
  virtual ~ThreadHandle() = default;
  virtual void join() = 0;
};

struct EngineOptions {
  // BLT2_VOICE_TEST_SOURCE: an injected microphone for tests (the real one is never opened then):
  //   bursts[:HZ[:ON_MS[:PERIOD_MS]]]  tone bursts (default 880 Hz, 200 ms every 1000 ms)  -- latency probes
  //   tone[:HZ] | noise | silence | wav:PATH (16-bit PCM WAV, any rate, mono or stereo; looped)
  std::string test_source;
  // BLT2_VOICE_LOOPBACK=1 (tests): outside a room the engine plays its own transmitted frames (as seat 7), no network
  bool loopback = false;
  bool log = false;
  // [v3-switch-voice] seams for the Switch host (docs/V3_SWITCH_VOICE_PLAN.md 4.2). Empty / 5 = the desktop, unchanged.
  // spawn: starts every engine thread (the net thread; the test source's) with body; the Switch gives them a 1 MB stack
  // (Opus keeps its VAR_ARRAYS scratch on the stack; newlib's default is 128 KB). Empty = std::thread.
  std::function<std::unique_ptr<ThreadHandle>(const char* name, std::function<void()> body)> spawn;
  // on_thread_start: called first thing in every engine thread (the Switch pins it to core 2 and logs where it runs)
  std::function<void(const char* name)> on_thread_start;
  int complexity = 5;   // the Opus encoder's complexity (the Switch may lower it if the console says so)
  // [v3.1 VOICE8] at most this many talking seats are decoded and mixed per 20 ms (voice/stream_pick.h: the loudest keep
  // their places; 1..7). 7 = every other seat of a room of 8 (the desktop; the engine of 3.0). The Switch: NRO tokens
  // voice4 / voice7 (host/switch/voice_host_switch.cpp).
  int max_decode = 7;
};

class Engine {
 public:
  explicit Engine(EngineOptions opt);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // main thread
  void set_room(const std::optional<RoomLink>& link);
  void set_config(const EngineConfig& c);
  void set_ptt(bool down);
  // [v3-voice2] the push-to-talk press was taken by the "Hep açık" gesture (voice/open_mic.h): end at once, no tail
  void cancel_ptt_tail() { ptt_cancel_.store(true, std::memory_order_relaxed); }
  // [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h): the host's UI finished drawing a frame at t_us (now_us()'s
  // clock; right after its present); open_mic_mark: that frame showed this device's "Mikrofon açık" mark
  // (ui::last_open_mic_mark().kind != 0). Every frame, from the thread that draws. A time ahead of the clock counts as
  // now. Tests that drive an engine without a UI call it themselves (a pump), as a host does.
  void ui_frame_drawn(bool open_mic_mark, uint64_t t_us);
  void ui_frame_drawn(bool open_mic_mark) { ui_frame_drawn(open_mic_mark, now_us()); }
  EngineStatus status() const;
  std::string debug_json() const;   // automation `voice`: state, counters, latency marks
  // [v3-switch-voice] one log line: the net thread's per-frame costs (capture chain, encode, decodes), n / p50 / p90 / max
  // [v3.1 VOICE8] + the decodes of one playout frame by how many streams it decoded ("dec3 n=... us") and the decode cap
  std::string cost_line() const;
  bool uses_test_source() const { return !opt_.test_source.empty(); }
  bool test_source_ok() const { return test_ok_; }
  // [v3-switch-voice] false when EngineOptions::spawn could not start the net thread (the engine then does nothing)
  bool started() const { return net_ != nullptr; }

  // capture thread (single producer): 48 kHz mono samples
  void push_capture(const int16_t* s, size_t n);
  // audio thread (single consumer): adds the voice mix to `stereo` (interleaved L/R, `frames` at `rate` Hz). write =
  // false computes without writing (muted output in tests); the latency probe sees the voice either way. Returns
  // true when it had voice samples to add.
  bool mix_into(int16_t* stereo, uint32_t frames, int rate, bool write);
  // [v3-voice2] audio thread(s), right after mix_into on the same buffer: what the device will play (game + voices), the
  // echo canceller's reference. source: 0 the game's callback (a match), 1 the voice's own output device (the room).
  // Cheap no-op while no microphone frame needs a reference.
  void tap_reference(const int16_t* stereo, uint32_t frames, int rate, int source);

  static uint64_t now_us();   // steady clock, the same in every process of the machine (latency probes)

  // [3.5 AND-SES-2] the receive line: every 10 s while a voice link exists (or the test loopback runs) the net thread writes one
  // line that says where received voice stops: datagrams in and dropped by reason (not ours / old session / replay / failed
  // decryption), voice frames forwarded to us (own slot, muted, END), played / concealed / late / overflow / decode failures,
  // the device's pulls and the frames it got AUDIBLE voice in, the volume and the muted seats. Process-wide sink (the Android
  // app sets it, android/src/android_voice.cpp); BLT2_VOICE_RX_LOG=1 prints it to stderr where no sink is set. No sink and no
  // knob: nothing is written (the desktop, the Switch and the PS4 as before).
  using LogSink = void (*)(const char* line);
  static void set_log_sink(LogSink s);
  std::string rx_line() const;

 private:
  struct Impl;
  void net_loop();
  void source_loop();

  EngineOptions opt_;
  bool test_ok_ = true;
  std::unique_ptr<Impl> impl_;
  SpscRing<int16_t> cap_{1u << 16};
  SpscRing<float> out_{1u << 14};
  std::atomic<bool> stop_{false};
  std::atomic<bool> ptt_{false};
  std::atomic<bool> ptt_cancel_{false};   // [v3-voice2]
  std::atomic<bool> ref_wanted_{false};   // [v3-voice2] the net thread pairs microphone frames with the reference now
  UiHeartbeat ui_hb_;                     // [v3-voice2] the heartbeat gate: the main thread writes, the net thread reads
  uint64_t cap_total_ = 0;                // [v3-voice2] capture thread: samples pushed (the echo reference's drift fit)
  std::atomic<bool> flush_out_{false};
  // [v3/voice-fix] the playout runs on the net thread's own clock (voice/playout.h, ruling 89); the audio thread only
  // reports its pulls (what each takes, what was queued, when): mix_into decides nothing
  DeviceMeter meter_;
  // audio-thread state
  double phase_ = 1.0;
  float prev_ = 0, cur_ = 0;
  float tail_ = 0;   // [3.6 J-SESLI] the last ring sample, decaying while the ring is dry (no step to 0 at a gap)
  uint32_t quiet_ = 1u << 30;   // output samples below the probe threshold (at the device rate)
  bool out_live_ = false;
  uint64_t out_read_ = 0;   // [v3/voice-fix] ring samples ever read or drained (the playout clock's positions)
  // [3.5 AND-SES-2] audio thread writes, rx_line reads: device pulls, output frames that got a non-zero voice sample written,
  // pulls that found voice but were told not to write (a muted output)
  std::atomic<uint64_t> mix_pulls_{0}, mix_audible_{0}, mix_nowrite_{0};
  std::unique_ptr<ThreadHandle> net_, src_;   // [v3-switch-voice] through EngineOptions::spawn (std::thread when empty)
};

}  // namespace blt2::voice
