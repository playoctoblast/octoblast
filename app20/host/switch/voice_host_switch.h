// app20/host/switch/voice_host_switch.h -- [v3-switch-voice] the Switch host's side of voice chat (PLAN 8.1 rulings 71,
// 72, 75, 76, 77; docs/V3_SWITCH_VOICE.md; plan docs/V3_SWITCH_VOICE_PLAN.md). The same public shape as the desktop's
// host/desktop/voice_host.h (init / update / fill / command / shutdown), not shared with it: a shared class would move code
// inside host/desktop/, a room identity input.
//
// It owns the voice engine (voice/engine.h: the shared engine with echo cancellation, noise suppression, AGC and the
// levels), started through the engine's spawn seam with a 1 MB stack on core 2; the capture owner thread (the only caller
// of every audin:u function, voice_capture_owner.h); the room output owner thread (the only caller of every audout
// function, voice_out_owner.h); and the per-frame decisions (voice_switch_core.h). It registers the engine with the
// game's audio callback (session/switch/sdl_io_switch.cpp, session/voice_mix_hook.h), so in a match voice is mixed into
// the game's own SDL output; outside a match the room output plays it through audout (never a second SDL device). Both
// tap what they play as the echo canceller's reference (source 0 the game's callback, 1 the room output).
//
// The main thread makes no audio service call: it posts wishes to the two owner threads. A Switch without a microphone
// still listens. NRO name tokens: "novoice" (no engine, nothing drawn), "voicetone" (a 440 Hz test tone instead of the
// microphone: a Switch without one can talk), "voiceloop" (bursts, push-to-talk held, the engine's loopback: single
// player plays its own voice through the game's callback). The real microphone is never opened with a token source.
// [v3.1 VOICE8] "voice7" / "voice4" (the lower wins; docs/v31/w1_VOICE8.md): how many talking seats this Switch decodes
// at once (EngineOptions::max_decode; beyond it the loudest keep their places) and, when it hosts a LAN room, how many
// its in-process server lets talk at once; without a token BLT2_SWITCH_VOICE_TALKERS (7 since PLAN 8.1 ruling 153;
// "voice4" is the way back, "voice7" a no-op).
//
// Built only where the Switch has voice chat (CMake BLT2_SWITCH_VOICE, default = BLT2_V3_SETUP: BLT2_SWITCH_VOICE_IN_APP=1);
// otherwise the stand-in at the end of this file answers "no voice", as a v3 desktop build with BLT2_VOICE=0.
#pragma once

#ifndef BLT2_SWITCH_VOICE_IN_APP
#error "BLT2_SWITCH_VOICE_IN_APP is not defined (host/switch/CMakeLists.txt sets it)"
#endif

#include <SDL.h>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "app/app_api.h"
#include "ui/ui_input.h"
#include "voice_switch_core.h"   // [v3.1 VOICE8] talkers_knob (portable; also without voice in the app)

#if BLT2_SWITCH_VOICE_IN_APP
#include <atomic>
#include <memory>

#include "voice/engine.h"
#include "voice/mic_test.h"   // [3.6 MIK-TEST]
#include "voice_capture_owner.h"
#include "voice_out_owner.h"
#include "voice_switch_core.h"
#endif

namespace blt2::switch_host {

// [v3.1 VOICE8] BLT2_SWITCH_VOICE_TALKERS, the build default without voice4 / voice7 (7 since ruling 153; 3.0: 4), is
// defined in voice_switch_core.h (included above)

struct VoiceKnobs {
  bool novoice = false;    // NRO token "novoice"
  bool tone = false;       // "voicetone"
  bool loop = false;       // "voiceloop"
  int talkers = BLT2_SWITCH_VOICE_TALKERS;   // [v3.1 VOICE8] "voice4" (wins) / "voice7": decode cap and hosted-room cap
};

// [v3.1 VOICE8] the knob from the NRO name's tokens (has_token: perf::name_has_token on the NRO path)
template <class HasToken>
int voice_talkers_knob(HasToken has_token) {
  return voice_core::talkers_knob(has_token, BLT2_SWITCH_VOICE_TALKERS);
}

// one connected pad as the host sees it
struct VoicePad {
  SDL_JoystickID id = -1;
  SDL_GameController* gc = nullptr;
};

#if BLT2_SWITCH_VOICE_IN_APP
class SwitchVoiceHost {
 public:
  SwitchVoiceHost();
  ~SwitchVoiceHost();
  SwitchVoiceHost(const SwitchVoiceHost&) = delete;
  SwitchVoiceHost& operator=(const SwitchVoiceHost&) = delete;

  bool init(const VoiceKnobs& k);   // false: no voice in this run (novoice, a thread could not start)
  void shutdown();                  // before the lobby leaves the room and before socketExit / SDL_Quit
  bool available() const { return eng_ != nullptr; }

  // main thread, once per frame, before the docked stylus reads ZR. focused: appletGetFocusState() == InFocus;
  // keyboard: a software keyboard is up; binding: the app listens for a key / button; board_open: Sesli sohbet or the Tab
  // menu is up; session_active: a session holds the game's audio device.
  void update(const app::AppMachine& app, const std::vector<VoicePad>& pads, bool focused, bool keyboard, bool binding,
              bool board_open, bool session_active, double now_s);
  void fill(UiFrameInput& in) const;
  // a suspended gap ended (HOME / sleep; k1_pause_check): the capture stops and drops, push-to-talk is up, re-link
  void on_resume(double gap_s, double now_s);
  // [v3-voice2] RV2-P1 (RV-E7; ruling 75: a clear mark while the microphone is open): the full-screen keyboard is about to
  // block the main loop and cover the screen, where no "Mikrofon açık" can show: the microphone closes (the next update
  // opens it again if it is still wanted) and push-to-talk is up with no tail. Main thread, right before swkbdShow.
  void before_system_keyboard();
  // [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h, the main session's invariant after review round 4): main
  // thread, right after every frame's swap. mic_mark: the frame showed this device's "Mikrofon açık" mark
  // (ui::last_open_mic_mark().kind != 0, taken right after ui::draw). The engine sends only while such frames come
  // ("Hep açık"; any frame for push-to-talk), so whatever keeps the loop from drawing (the keyboard applet, HOME, a
  // session construct) stops the sending within ~250 ms; before_system_keyboard and on_resume stay (defence in depth).
  void after_frame_drawn(bool mic_mark);
  // the match starts (true: before the session opens the game's SDL device) / ended: the room output hands over. Returns
  // after the room output has closed (bounded wait), so audout and the game's device never overlap.
  void set_session_active(bool on);

  // ruling 75: after update(). The new "Hep açık" (-1 nothing) the loop applies as UiActionKind::VoiceToggleOpenMic;
  // whether ZR's touch is cancelled now; whether a session-bound trigger event is swallowed; the pad whose triggers the
  // session sees released once (the frame the gesture took them)
  int take_toggle();
  bool zr_cancelled(SDL_JoystickID pad) const;
  bool swallow_trigger(const SDL_Event& e) const;
  bool take_trigger_release(SDL_JoystickID* pad);
  // the effective push-to-talk button (ZL unless the setting names another free button; "" none)
  const std::string& ptt_button() const { return ptt_button_; }

  std::string command(const std::vector<std::string>& args);   // the `voice` verb shape of the desktop (logs here)

 private:
  static bool game_mix(void* user, int16_t* stereo, uint32_t frames, int rate, bool write);
  bool mix(int16_t* stereo, uint32_t frames, int rate, bool write, int source);
  void room_fill(int16_t* stereo, uint32_t frames, int rate);
  void log_status(double now_s, bool force);

  std::unique_ptr<voice::Engine> eng_;
  std::unique_ptr<voice_cap::AudinApi> audin_;
  std::unique_ptr<voice_out::AudoutApi> audout_;
  std::unique_ptr<voice_cap::CaptureOwner> cap_;
  std::unique_ptr<voice_out::OutputOwner> out_;
  struct Threads;
  std::unique_ptr<Threads> th_;
  voice_core::Core core_;
  bool no_mic_ = false;
  int talkers_ = 4;            // [v3.1 VOICE8] the decode cap this engine runs with (voice4 / voice7)
  bool loop_ = false;          // [v3-voice2] the "voiceloop" token: the engine's loopback (no room: its own room)
  bool loop_now_ = false;      // ... and no room link this frame: fill() shows the voice as in a room (the mark too)
  int ptt_force_ = -1;
  std::atomic<bool> mixing_{false};
  std::atomic<bool> closing_{false};
  std::string ptt_button_ = "lefttrigger";
  voice::EngineStatus st_;
  voice_cap::CapState cap_st_;
  voice_core::MicMarks mic_marks_;          // [v3-voice2] the empty jack, can_talk and (V3R-2) mic_live, once per update
  voice_core::MicMarks::View marks_;
  bool ptt_down_ = false;
  bool session_active_ = false;
  int toggle_req_ = -1;
  bool cancel_triggers_ = false;
  SDL_JoystickID gesture_pad_ = -1;
  bool release_pending_ = false;
  float gesture_ = 0;
  double next_log_s_ = 0;
  std::string last_log_key_;
  // [3.6 MIK-TEST] Ayarlar > Sesli sohbet's microphone test (voice/mic_test.h): the capture owner's samples feed it while it runs,
  // its delayed self-listen plays through the room output (room_fill); a token source (voicetone / voiceloop) feeds it from update()
  voice::MicTest mic_test_;
  voice::MicTestState mt_state_ = voice::MicTestState::Off;
  std::string test_spec_;
};
#else
// no voice chat in this build: what a v3 build answers with "novoice"
class SwitchVoiceHost {
 public:
  bool init(const VoiceKnobs&) { return false; }
  void shutdown() {}
  bool available() const { return false; }
  void update(const app::AppMachine&, const std::vector<VoicePad>&, bool, bool, bool, bool, bool, double) {}
  void fill(UiFrameInput& in) const { in.voice.available = false; }
  void on_resume(double, double) {}
  void before_system_keyboard() {}
  void after_frame_drawn(bool) {}
  void set_session_active(bool) {}
  int take_toggle() { return -1; }
  bool zr_cancelled(SDL_JoystickID) const { return false; }
  bool swallow_trigger(const SDL_Event&) const { return false; }
  bool take_trigger_release(SDL_JoystickID*) { return false; }
  const std::string& ptt_button() const { return none_; }
  std::string command(const std::vector<std::string>&) { return "{\"ok\":false,\"error\":\"voice unavailable\"}"; }

 private:
  std::string none_;
};
#endif

}  // namespace blt2::switch_host
