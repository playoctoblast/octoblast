// app20/host/switch/voice_switch_core.cpp -- see voice_switch_core.h.
#include "voice_switch_core.h"

namespace blt2::switch_host::voice_core {

MicMarks::View MicMarks::update(const voice_cap::CapState& st, bool no_mic, bool want_capture) {
  // the headset jack without a microphone (console session 1: it opens and delivers exact zeros)
  if (st.open && st.got_signal) jack_empty_ = false;
  else if (st.open && st.silent) jack_empty_ = true;
  if (st.listed == voice_cap::MicKind::None) jack_empty_ = false;
  View v;
  const bool silent_now = st.open && st.silent;
  v.can_talk = no_mic || (st.listed != voice_cap::MicKind::None && !jack_empty_ && !silent_now);
  // V3R-2 (ruling 75: a clear mark while the microphone is open): can_talk drops after 2 s of exact zeros and with an
  // empty jack while the capture stays open in "Hep açık"; the first sound after it (the player speaks again, plugs a
  // headset in) reaches the engine before the main thread reads silent = false. The wish comes before the owner opens
  // and the open state lasts until it has closed, so a mark that follows them is up before any buffer is passed on.
  v.mic_live = !no_mic && (st.open || want_capture);
  return v;
}

void Core::on_resume(double gap_s, double now_s) {
  resume_pending_ = true;
  if (gap_s >= kRelinkGapS) {
    unlink_pending_ = true;
    resume_at_s_ = now_s;
    relink_again_at_s_ = -1;
    relinked_again_ = false;
  }
}

Out Core::update(const In& in) {
  Out out;
  const bool resume = resume_pending_;
  resume_pending_ = false;

  // ---- the "Hep açık" gesture (ruling 75): ZL + ZR of one pad. A resume counts as a focus loss for one frame (the
  // default focus mode sends no message before the suspension), so an open microphone goes back to push-to-talk.
  // A rebinding or a software keyboard takes the pads: the gesture is off then (not a focus loss: "Hep açık" stays).
  voice::OpenMicInput gi;
  gi.enabled = in.voice_on && !in.binding && !in.keyboard;
  gi.focused = in.focused && !resume;
  gi.always_on = in.always_on;
  int both_pad = -1;
  for (const PadIn& p : in.pads) {
    if ((p.zl || p.zr) && (gesture_pad_ < 0 || p.id == gesture_pad_)) gi.any_trigger = true;
    if (p.zl && p.zr && both_pad < 0) both_pad = p.id;
  }
  if (!gesture_.taken() && both_pad >= 0) gesture_pad_ = both_pad;
  gi.both_triggers = both_pad >= 0 && (gesture_pad_ < 0 || both_pad == gesture_pad_);
  const voice::OpenMicOutput go = gesture_.update(gi, in.now_s);
  out.toggle = go.toggle;
  // RV2-P2 (ruling 75 "off on HOME"): the resume frame turns this run's open microphone off whatever the gesture saw. A
  // keyboard or a rebinding keeps the gesture off, and its early return would lose the HOME-off for good (the capture
  // owner would open the microphone again after HOME).
  if (resume && in.voice_on && in.always_on) out.toggle = 0;
  out.cancel_triggers = go.cancel_triggers;
  out.release_triggers = go.cancel_started;
  out.gesture = go.progress;
  out.gesture_pad = gesture_pad_;
  if (!go.cancel_triggers) gesture_pad_ = -1;

  // ---- push-to-talk: any pad, only with the focus, no keyboard, no rebinding, not in the resume frame
  bool down = false, from_trigger = false;
  if (in.ptt_force >= 0) {
    down = in.ptt_force == 1;
  } else if (in.voice_on && in.focused && !in.keyboard && !in.binding && !resume) {
    for (const PadIn& p : in.pads) {
      if (!p.ptt) continue;
      if (p.ptt_is_trigger && out.cancel_triggers && p.id == out.gesture_pad) continue;   // the gesture's press
      down = true;
      from_trigger = from_trigger || p.ptt_is_trigger;
    }
  }
  out.ptt = down;
  // the gesture took a talking trigger: no 150 ms tail; a resume: nothing captured before HOME may follow
  out.cancel_tail = (go.cancel_started && ptt_from_trigger_ && !down) || (resume && !down);
  ptt_from_trigger_ = from_trigger;

  // ---- the input list (nothing is opened): at start, at room entry, every 5 s with a board up, a press with nothing
  // listed (plug the headset in, press ZL)
  const bool pressed = down && !ptt_was_;
  ptt_was_ = down;
  if (!in.no_mic && in.voice_on) {
    const bool entry = in.linked && !linked_was_;
    const bool nothing = in.listed == voice_cap::MicKind::None || in.listed == voice_cap::MicKind::Unknown;
    if (!probed_once_ || entry || (pressed && nothing) || (in.board_open && in.now_s >= next_probe_s_)) {
      out.probe = true;
      probed_once_ = true;
      next_probe_s_ = in.now_s + kProbeEveryS;
    }
  }
  linked_was_ = in.linked;

  // ---- resume: stop the capture owner, re-link after a long gap, once more if the Wi-Fi was not back
  if (resume) out.stop_capture = true;
  if (unlink_pending_) {
    out.unlink = true;
    unlink_pending_ = false;
    ++relinks_;
  } else if (in.linked && resume_at_s_ > -1e8) {
    if (!relinked_again_ && relink_again_at_s_ < 0 && in.engine_no_voice_server && in.now_s - resume_at_s_ < kRelinkWatchS) {
      relink_again_at_s_ = in.now_s + kRelinkAgainS;
    }
    if (relink_again_at_s_ >= 0 && in.now_s >= relink_again_at_s_) {
      out.unlink = true;
      relinked_again_ = true;
      relink_again_at_s_ = -1;
      ++relinks_;
    }
  }

  // ---- devices
  const bool mic_listed = in.listed != voice_cap::MicKind::None;
  out.want_capture = in.voice_on && !in.no_mic && in.focused && !resume && in.engine_capture_wanted && mic_listed;
  out.want_output = in.voice_on && !in.engine_off && !in.session_active && !out.unlink;
  return out;
}

}  // namespace blt2::switch_host::voice_core
