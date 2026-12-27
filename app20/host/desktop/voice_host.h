// app20/host/desktop/voice_host.h -- [v3-voice] the desktop host's side of voice chat (docs/V3_VOICE.md): it owns the
// voice engine (voice/engine.h), the SDL capture device (the real microphone), the voice's own output device (used while
// no game audio device runs, e.g. in the room before a match) and the push-to-talk reading; it registers the engine with
// the game's audio callback (session/voice_mix_hook.h) so that during a match voice is mixed into the game's output
// after the game's own samples.
//
// The microphone is opened only when the engine asks for it (voice on, in a room, push-to-talk pressed in the last 10 s
// or "Hep açık"), and never in an automated run: not with an injected test source (BLT2_VOICE_TEST_SOURCE), not with
// BLT2_VOICE_NO_MIC=1, not when the app runs with an automation port or BLT2_AUTO_* / BLT2_KEY_SCRIPT (unless
// BLT2_VOICE_ALLOW_MIC=1). The capture device list is read only while the Sesli sohbet board is open, and never in those
// cases either. Push-to-talk counts only while the window has the focus (a background test window never transmits);
// [v3-voice2] RV-E2: "Hep açık" listens only then too (voice/open_mic.h open_mic_live; the mode itself stays). RV-E3: the
// mode is AppMachine::voice_always_on_now() (Ayarlar' saved choice or this run's toggle, never saved).
// BLT2_VOICE=0: no engine at all (voice unavailable, nothing drawn). BLT2_AUDIO_MUTE=1 in the app's own environment:
// voice is computed (latency probes) but never played. Voice has its own on/off and volume: the game's "Ses" switch
// does not silence it.
//
// [v3 app polish, VI-6] Voice chat is a v3 feature. A build without it (CMake BLT2_VOICE_IN_APP=0: the v3 OFF, 2.x builds of
// this line, BLT2_VOICE=auto) has the small stand-in at the end of this file instead: no engine, no Opus, no microphone,
// nothing drawn, exactly what a v3 build shows with BLT2_VOICE=0.
#pragma once

#ifndef BLT2_VOICE_IN_APP   // set on blt2_host_desktop (PUBLIC) by app20/CMakeLists.txt; never guessed: the two VoiceHost
#error "BLT2_VOICE_IN_APP is not defined (app20/CMakeLists.txt sets it on blt2_host_desktop)"   // layouts must not mix
#endif

#include <SDL.h>

#include <map>
#include <string>
#include <vector>

#include "app/app_api.h"
#include "ui/ui_input.h"

#if BLT2_VOICE_IN_APP
#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "voice/engine.h"
#include "voice/mic_test.h"   // [3.6 MIK-TEST]
#include "voice/open_mic.h"
#endif

namespace blt2::host {

#if BLT2_VOICE_IN_APP
class VoiceHost {
 public:
  VoiceHost();
  ~VoiceHost();
  bool init(bool quiet, bool automated);   // false: voice unavailable in this run (BLT2_VOICE=0)
  void shutdown();
  bool available() const { return eng_ != nullptr; }

  // main thread, once per frame. focused: the window has the input focus (push-to-talk counts only then, and
  // [v3-voice2] RV-E2 "Hep açık" listens only then); window_seen: [v3-voice2] V5R-P1, anyone can see the window
  // (SdlHost::presence: not hidden, minimised, behind the lock screen, off the screen or fully covered); "Hep açık"
  // waits while it is not, as on a focus loss (push-to-talk does not: its mark is the held key, which the focus gates);
  // binding: a key or button is being bound (push-to-talk and the gesture wait; not a focus loss: "Hep açık" goes on);
  // keyboard_ok: also no text field or rebinding takes the keyboard; board_open: the Sesli sohbet board is up (the
  // microphone list is refreshed then).
  void update(const app::AppMachine& app, const std::map<SDL_JoystickID, SDL_GameController*>& pads, bool focused,
              bool window_seen, bool binding, bool keyboard_ok, bool board_open, double now_s);
  void fill(UiFrameInput& in) const;
  // automation verb `voice [ptt on|off|auto]`: the engine's state and counters as JSON (latency marks included)
  std::string command(const std::vector<std::string>& args);
  // [v3-voice2] ruling 75, the "Hep açık" toggle (voice/open_mic.h). After update(): the new "Hep açık" value the host
  // loop applies as UiActionKind::VoiceToggleOpenMic (-1 nothing; RV-E3: this run only, not saved); whether a
  // session-bound trigger event of the pad doing the gesture is swallowed (its game action is cancelled for that press);
  // the pad whose held triggers the session must see released once (the frame the gesture took them).
  int take_toggle();
  bool swallow_trigger(const SDL_Event& e) const;
  bool take_trigger_release(SDL_JoystickID* pad);
  // [MUI-2] the touch controller's talk button (a finger holds it): counts as the push-to-talk key held, while the window has the focus
  void set_touch_ptt(bool down) { touch_ptt_ = down; }
  // [v3-voice2] review V3R-1 (ruling 75; the main session's RV2-P5 reading: a focus loss pauses the open microphone): a
  // system dialog that blocks the main loop (Kurulum's "Dosya seç": NSOpenPanel, GetOpenFileNameW, zenity) takes the
  // focus and may cover the "Mikrofon açık" mark, and update() does not run until it closes, while the capture and the
  // engine's threads go on with the last frame's settings. Right before it the open microphone pauses: the engine's
  // always_on off, push-to-talk up with no tail, the capture device closes. The next update() restores what is wanted.
  // Main thread.
  void before_blocking_dialog();
  // [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h, the main session's invariant after review round 4): main thread,
  // right after every frame's present. mic_mark: the frame showed this device's "Mikrofon açık" mark
  // (ui::last_open_mic_mark().kind != 0, taken right after ui::draw) and the window could be seen (V5R-P1: a frame drawn
  // into a window behind the lock screen or fully covered showed nothing to anyone). The engine sends only while such frames come
  // ("Hep açık"; any frame for push-to-talk), so a loop that stops drawing (a system dialog, a session start, a debugger,
  // a hung frame) stops the sending within ~250 ms; before_blocking_dialog and the focus pause stay (defence in depth).
  void after_frame_drawn(bool mic_mark);

 private:
  static bool game_mix(void* user, int16_t* stereo, uint32_t frames, int rate, bool write);
  static void SDLCALL out_cb(void* user, Uint8* stream, int len);
  static void SDLCALL cap_cb(void* user, Uint8* stream, int len);
  // source: 0 the game's callback, 1 the own output device ([v3-voice2] the echo canceller's reference)
  bool mix(int16_t* stereo, uint32_t frames, int rate, bool write, int source);
  bool audio_init();
  void device_loop();   // the device worker (opens, closes, lists)
  void open_out();
  void close_out();
  void open_cap(const std::string& name);
  void close_cap();

  std::unique_ptr<voice::Engine> eng_;
  bool quiet_ = true;
  std::atomic<bool> audio_ref_{false};   // this host holds one SDL audio subsystem reference (taken on the main thread)
  // device worker: owns out_dev_ / cap_dev_ / cap_name_ / cap_failed_; the main thread posts wishes under dev_mu_
  std::thread dev_thread_;
  mutable std::mutex dev_mu_;
  std::condition_variable dev_cv_;
  bool dev_stop_ = false;
  bool want_out_ = false, want_cap_ = false, want_list_ = false;
  std::string want_cap_name_;
  bool out_open_ = false, cap_open_ = false;   // published by the worker
  SDL_AudioDeviceID out_dev_ = 0, cap_dev_ = 0;
  std::string cap_name_;
  bool cap_failed_ = false;
  std::atomic<bool> mixing_{false};
  std::atomic<bool> closing_{false};   // shutdown: no new mix() starts
  bool mute_out_ = false;     // BLT2_AUDIO_MUTE (tests): voice is computed, never played
  bool no_mic_ = false;       // a test source or BLT2_VOICE_NO_MIC=1: no capture API is ever called
  int ptt_force_ = -1;        // automation: -1 the real key / button, 0 released, 1 held
  bool ptt_down_ = false;
  bool touch_ptt_ = false;    // [MUI-2]
  std::vector<std::string> mics_;
  double mics_at_ = -1e9;
  std::atomic<uint32_t> cap_zero_run_{0};
  voice::EngineStatus st_;
  voice::EngineConfig cfg_;   // [v3-voice2] V3R-1: what update() last gave the engine
  // [v3-voice2] the "Hep açık" gesture (desktop: the mode stays across focus loss; the open microphone waits for the
  // focus, open_mic_live) and its results for the loop
  voice::OpenMicGesture gesture_{false};
  float gesture_progress_ = 0;
  int toggle_req_ = -1;
  bool cancel_triggers_ = false;
  SDL_JoystickID gesture_pad_ = -1;
  bool release_pending_ = false;
  bool ptt_from_trigger_ = false;   // the last frame's push-to-talk came from a trigger binding
  // [v3-voice2] BLT2_VOICE_LOOPBACK (tests) and no room link this frame: the engine's loopback is a room of its own (it
  // "sends" its frames to itself), so fill() shows the voice as in a room, the "Mikrofon açık" mark included, and the
  // heartbeat gate holds there as in a real room
  bool loopback_ = false;
  bool loopback_now_ = false;
  // [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test (voice/mic_test.h): the same capture device (cap_cb feeds it while it
  // runs), its delayed self-listen through the own output device (out_cb); a test source feeds it from update() instead
  voice::MicTest mic_test_;
  voice::MicTestState mt_state_ = voice::MicTestState::Off;
  std::string test_spec_;
  bool cap_failed_pub_ = false;   // published by the device worker (cap_failed_ is its own)
};
#else
// [VI-6] no voice chat in this build: the answers of a VoiceHost whose init() found BLT2_VOICE=0
class VoiceHost {
 public:
  bool init(bool, bool) { return false; }
  void shutdown() {}
  bool available() const { return false; }
  void update(const app::AppMachine&, const std::map<SDL_JoystickID, SDL_GameController*>&, bool, bool, bool, bool, bool, double) {}
  void fill(UiFrameInput& in) const { in.voice.available = false; }
  std::string command(const std::vector<std::string>&) { return "{\"ok\":false,\"error\":\"voice unavailable\"}"; }
  int take_toggle() { return -1; }
  bool swallow_trigger(const SDL_Event&) const { return false; }
  bool take_trigger_release(SDL_JoystickID*) { return false; }
  void set_touch_ptt(bool) {}   // [MUI-2]
  void before_blocking_dialog() {}
  void after_frame_drawn(bool) {}
};
#endif

}  // namespace blt2::host
