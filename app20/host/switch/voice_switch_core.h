// app20/host/switch/voice_switch_core.h -- [v3-switch-voice] the Switch voice host's decisions, once per frame (PLAN 8.1
// rulings 71, 75, 77; docs/V3_SWITCH_VOICE.md; plan docs/V3_SWITCH_VOICE_PLAN.md 4.3, 4.6, 4.9).
//
//   * push-to-talk: the effective pad button (buttons::voice_ptt_for_switch: the setting when free, else ZL; never ZR)
//     held on any pad (ruling 77: one microphone per device, any local player talks), only while the application has the
//     focus, no software keyboard is up and nothing is being rebound;
//   * the "Hep açık" toggle (ruling 75): ZL + ZR of one pad held 0.5 s (voice/open_mic.h with off_on_focus_loss: a
//     HOME / an applet over us turns an open microphone back to push-to-talk once); the press belongs to the gesture from
//     the moment both are down: push-to-talk stops for it with no tail, the ZR touch (the docked stylus) lets go, the
//     session sees both triggers released once and nothing more from them until both are up;
//   * the devices: capture wanted while the engine wants it (push-to-talk in the last 10 s, "Hep açık") and the focus is
//     here and the console has an input listed; the room output while a voice link exists and no match runs (the match's
//     voice goes through the game's own SDL callback);
//   * the input list (nothing opened): at start, at room entry, every 5 s while Sesli sohbet or the Tab menu is up, at a
//     push-to-talk press while nothing is listed;
//   * resume (HOME / sleep suspend the whole process; no message arrives before): the capture owner stops and drops what
//     it held, push-to-talk is up with no tail, "Hep açık" goes off; after a gap >= 2 s the voice link is dropped for one
//     frame and made again (a new socket and session), and if the new link reaches "no voice server" within 20 s (Wi-Fi
//     not back yet) once more 10 s later.
//
// Portable (no libnx, no SDL): the host tests drive it with fake time (tests/test_voice_switch_core.cpp).
#pragma once

#include <cstdint>
#include <vector>

#include "lansrv/src/voice_talkers.h"   // [3.6 H-095] the one default (7) of every host type
#include "voice/open_mic.h"
#include "voice_capture_owner.h"

// [v3.1 VOICE8] the build default of the talker knob without voice4 / voice7 (3.0: 4): the decode cap and the cap of a LAN
// room this Switch hosts. 7 since PLAN 8.1 ruling 153 (10 Nov 2026); the NRO token voice4 is the
// way back. Here (portable) rather than in voice_host_switch.h so tests/test_voice_switch_core.cpp pins the shipped value.
#ifndef BLT2_SWITCH_VOICE_TALKERS
#define BLT2_SWITCH_VOICE_TALKERS ::lansrv::kDefaultVoiceTalkers   /* [3.6 H-095] was a literal 7 */
#endif

namespace blt2::switch_host::voice_core {

constexpr double kProbeEveryS = 5.0;
constexpr double kRelinkGapS = 2.0;        // a suspension this long: the voice link is made again
constexpr double kRelinkWatchS = 20.0;     // after a resume: "no voice server" within this long ...
constexpr double kRelinkAgainS = 10.0;     // ... re-links once more this much later

struct PadIn {
  int id = -1;
  bool zl = false;    // the left trigger past half way
  bool zr = false;    // the right trigger past half way
  bool ptt = false;   // the effective push-to-talk button is held on this pad
  bool ptt_is_trigger = false;   // ... and it is a trigger (ZL)
};

struct In {
  double now_s = 0;
  bool voice_on = false;          // the engine exists and Ayarlar' "Sesli sohbet" is on
  bool always_on = false;         // the "Hep açık" in effect (RV-E3: Ayarlar' saved choice or this run's toggle / HOME-off)
  bool focused = true;            // appletGetFocusState() == InFocus
  bool keyboard = false;          // a software keyboard is up (push-to-talk does not count)
  bool binding = false;           // the app listens for a key / button (Kontroller, the push-to-talk button)
  int ptt_force = -1;             // automation: -1 the pads, 0 released, 1 held
  std::vector<PadIn> pads;
  bool linked = false;            // the app gives a voice link (a LAN / İnternet room)
  bool session_active = false;    // a session holds the game's SDL audio device
  bool board_open = false;        // Sesli sohbet or the Tab menu is up
  bool engine_capture_wanted = false;
  bool engine_no_voice_server = false;   // the engine's link state is NoVoiceServer
  bool engine_off = true;                // the engine's link state is Off
  bool no_mic = false;            // voicetone / voiceloop: the real microphone is never opened
  voice_cap::MicKind listed = voice_cap::MicKind::Unknown;   // the capture owner's last list
};

struct Out {
  bool ptt = false;               // Engine::set_ptt
  bool cancel_tail = false;       // Engine::cancel_ptt_tail, after set_ptt (the gesture took a talking trigger; a resume)
  int toggle = -1;                // the new "Hep açık" (-1 nothing): UiActionKind::VoiceToggleOpenMic (this run only)
  bool cancel_triggers = false;   // the gesture holds the triggers: no ZR touch, the session gets nothing from them
  bool release_triggers = false;  // this frame: the session sees both triggers of gesture_pad released once
  int gesture_pad = -1;
  float gesture = 0;              // 0..1 of the hold (the "Mikrofon açık" pill fills)
  bool want_capture = false;      // the capture owner's wish
  bool want_output = false;       // the room output's wish
  bool probe = false;             // ask the capture owner for the list now
  bool stop_capture = false;      // resume: the capture owner stops and drops what it held
  bool unlink = false;            // this frame: no voice link (the re-link after a resume)
};

// [v3-voice2] what the UI is told about this device's microphone (SwitchVoiceHost::fill: UiVoice::can_talk / mic_live),
// from the capture owner's state read at the start of the frame and the frame's capture wish (Out::want_capture), once
// per frame:
//   can_talk  a microphone that can be heard: an input is listed, the jack is not empty (its last open delivered only
//             exact zeros and no sound since) and the open microphone is not silent now (2 s of exact zeros); the board's
//             "yalnız dinliyorsun" and the seats' grey struck microphone follow it. A token source (no_mic) talks.
//   mic_live  the capture is open or asked to open: the first sound it hears goes to the engine at once.
class MicMarks {
 public:
  struct View {
    bool can_talk = true;
    bool mic_live = false;
  };
  View update(const voice_cap::CapState& st, bool no_mic, bool want_capture);

 private:
  bool jack_empty_ = false;   // the last open of the jack ended with only exact zeros (no headset microphone)
};

class Core {
 public:
  Out update(const In& in);
  // the main loop found a suspended gap (k1_pause_check: HOME / sleep; not a keyboard, not a session start)
  void on_resume(double gap_s, double now_s);
  uint64_t relinks() const { return relinks_; }

 private:
  voice::OpenMicGesture gesture_{true};   // the Switch: HOME / focus loss turns "Hep açık" off once
  int gesture_pad_ = -1;
  bool ptt_from_trigger_ = false;
  bool ptt_was_ = false;
  bool linked_was_ = false;
  double next_probe_s_ = 0;
  bool probed_once_ = false;
  bool resume_pending_ = false;
  bool unlink_pending_ = false;
  double resume_at_s_ = -1e9;
  double relink_again_at_s_ = -1;
  bool relinked_again_ = false;
  uint64_t relinks_ = 0;
};

// [v3.1 VOICE8] the talker knob of the NRO name (docs/v31/w1_VOICE8.md): "voice4" (wins: the way back) / "voice7", else
// the build default (clamped to 1..7; BLT2_SWITCH_VOICE_TALKERS, 7 since ruling 153, so "voice7" is a no-op). has_token(t):
// the NRO name carries the token t (perf::name_has_token).
template <class HasToken>
int talkers_knob(HasToken has_token, int build_default) {
  if (has_token("voice4")) return 4;
  if (has_token("voice7")) return 7;
  return build_default < 1 ? 1 : (build_default > 7 ? 7 : build_default);
}

}  // namespace blt2::switch_host::voice_core
