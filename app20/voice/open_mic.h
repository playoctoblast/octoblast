// app20/voice/open_mic.h -- [v3-voice2] PLAN 8.1 ruling 75: the "Hep açık" (open microphone) toggle of voice chat
// (docs/V3_VOICE2.md). Pure, header only, std only: the desktop host feeds it once per frame and the Switch host can do
// the same. Two ways to toggle between push-to-talk and "Hep açık" (the speech-gated mode):
//
//   * both triggers of one pad held together for kHoldS (0.5 s): one toggle per press (both released before the next);
//     the press belongs to the gesture from the moment both are down, so the triggers' other actions (a push-to-talk
//     bound to a trigger, a game key a player bound to one; the Switch's ZR touch) are cancelled until both are up;
//   * the toggle key (default M; the host reads it only while the keyboard is free): each press toggles.
//
// Focus: the host passes whether the window / application has the input focus. Without it nothing arms, and with
// off_on_focus_loss (the Switch: HOME) an open microphone is switched back to push-to-talk once. The desktop keeps the
// "Hep açık" mode across focus loss, but its open microphone stops while the window lacks the focus and listens
// again when it comes back (open_mic_live below; RV-E2, ruling 75 "open mic stops on focus loss"); push-to-talk needs
// the focus too.
//
// RV-E3 (ruling 75 "off again in a new session unless the player chose it in Ayarlar"): `always_on` is the mode in effect
// and a toggle (the gesture, the key, the Switch's HOME-off) changes it for this run only (the app's
// AppMachine::voice_always_on_now); Ayarlar' saved Bas-konuş | Hep açık is never written by it.
#pragma once

namespace blt2::voice {

struct OpenMicInput {
  bool enabled = true;          // voice chat on and available (else the gesture does nothing and cancels nothing)
  bool focused = true;          // the window / application has the input focus
  bool both_triggers = false;   // one pad holds both triggers past half way
  bool any_trigger = false;     // any pad holds either trigger (the press ends when none is held)
  bool key_down = false;        // the toggle key is held (only while the keyboard is free)
  bool always_on = false;       // the "Hep açık" in effect now (RV-E3: the saved choice or this run's toggle)
};

struct OpenMicOutput {
  int toggle = -1;                // -1 nothing; else the new "Hep açık" value (1 open, 0 push-to-talk)
  bool cancel_triggers = false;   // the triggers belong to the gesture now: their other actions do not count
  bool cancel_started = false;    // this frame the gesture took the triggers (release what they were holding, once)
  float progress = 0.0f;          // 0..1 of the hold (the UI fills a ring)
};

class OpenMicGesture {
 public:
  static constexpr double kHoldS = 0.5;
  explicit OpenMicGesture(bool off_on_focus_loss = false) : off_on_focus_loss_(off_on_focus_loss) {}

  OpenMicOutput update(const OpenMicInput& in, double now_s) {
    OpenMicOutput out;
    if (!in.enabled) {
      armed_ = fired_ = taken_ = false;
      key_was_ = in.key_down;
      focused_was_ = in.focused;
      return out;
    }
    if (!in.focused) {
      if (focused_was_ && off_on_focus_loss_ && in.always_on) out.toggle = 0;
      armed_ = fired_ = taken_ = false;
      key_was_ = in.key_down;   // a key held while the focus comes back is not a press
      focused_was_ = false;
      return out;
    }
    focused_was_ = true;
    if (in.key_down && !key_was_) out.toggle = in.always_on ? 0 : 1;
    key_was_ = in.key_down;
    if (in.both_triggers) {
      if (!taken_) {   // a new press of both: the gesture takes the triggers until both are up
        taken_ = true;
        armed_ = true;
        fired_ = false;
        t0_ = now_s;
        out.cancel_started = true;
      }
      if (armed_) {
        const double p = (now_s - t0_) / kHoldS;
        out.progress = float(p < 0 ? 0.0 : (p > 1 ? 1.0 : p));
        if (p >= 1.0 && !fired_) {
          fired_ = true;
          armed_ = false;
          out.toggle = in.always_on ? 0 : 1;
        }
      }
    } else {
      armed_ = false;   // let go before the time: nothing toggles
      if (!in.any_trigger) taken_ = fired_ = false;
    }
    out.cancel_triggers = taken_;
    return out;
  }

  bool taken() const { return taken_; }

 private:
  bool off_on_focus_loss_;
  bool armed_ = false;    // both held, counting
  bool fired_ = false;    // this press toggled already
  bool taken_ = false;    // the triggers belong to the gesture until both are released
  bool key_was_ = false;
  bool focused_was_ = true;
  double t0_ = 0;
};

// RV-E2 (ruling 75: the open microphone stops on focus loss): whether the desktop's "Hep açık" listens and sends this
// frame (the engine's always_on). The mode stays as it is (the board, the toggle and the pill keep it), but
// while the window lacks the input focus its "Mikrofon açık" mark cannot be seen, so the open microphone waits for the
// focus. window_focused is the window's own focus: a rebinding or a text field is not a focus loss. test_source: an
// injected test source, no microphone (automated runs live in background windows): it is not held.
// window_seen (review V5R-P1; the desktop host's window_presence.h): a window that keeps the focus and draws can still be
// unseen (the OS lock screen, Show Desktop, another Space, fully covered); the open microphone waits then too, a test
// source included (no automated run needs "Hep açık" in a window nobody sees; --headless counts as seen). The Switch
// passes nothing (its HOME and sleep suspend the process).
inline bool open_mic_live(bool always_on, bool window_focused, bool test_source, bool window_seen = true) {
  return always_on && window_seen && (window_focused || test_source);
}

}  // namespace blt2::voice
