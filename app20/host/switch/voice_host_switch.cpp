// app20/host/switch/voice_host_switch.cpp -- see voice_host_switch.h. Compiled only where the Switch has voice chat
// (BLT2_SWITCH_VOICE_IN_APP=1). Portable apart from voice_nx.* (libnx): SDL for the pads, the app, the engine.
#include "voice_host_switch.h"

#if BLT2_SWITCH_VOICE_IN_APP
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "session/voice_mix_hook.h"
#include "switch_buttons.h"
#include "voice/wire.h"
#include "voice_nx.h"

namespace blt2::switch_host {

namespace {
constexpr uint64_t kGameMixRecentUs = 150000;   // the game's callback mixed voice this recently: the room output is silent
constexpr int kAxisHalf = 16384;
constexpr double kLogEveryS = 10.0;
}  // namespace

struct SwitchVoiceHost::Threads {
  std::unique_ptr<voice::ThreadHandle> cap, out;
};

SwitchVoiceHost::SwitchVoiceHost() = default;
SwitchVoiceHost::~SwitchVoiceHost() { shutdown(); }

bool SwitchVoiceHost::init(const VoiceKnobs& k) {
  if (k.novoice) {
    std::fprintf(stderr, "[blt2][switch][voice] off: NRO token novoice (no engine, nothing drawn)\n");
    return false;
  }
  voice_nx::log_process_limits();
  voice::EngineOptions o;
  if (k.loop) {
    o.test_source = "bursts";   // 880 Hz, 200 ms every second
    o.loopback = true;          // outside a room: its own frames, as seat 7, through the game's callback
    loop_ = true;
    ptt_force_ = 1;
  } else if (k.tone) {
    o.test_source = "tone:440";
  }
  no_mic_ = !o.test_source.empty();   // a token source: the real microphone is never opened
  test_spec_ = o.test_source;         // [3.6 MIK-TEST] the board's test hears the same token source
  // [v3.1 VOICE8] voice4 / voice7: at most this many talking seats decoded per 20 ms (the loudest keep their places)
  talkers_ = k.talkers < 1 ? 1 : (k.talkers > 7 ? 7 : k.talkers);
  o.max_decode = talkers_;
  // the Switch's threads: 1 MB stack (Opus keeps its scratch on the stack; newlib's pthread default is 128 KB), core 2
  o.spawn = [](const char* name, std::function<void()> body) {
    return voice_nx::spawn(name, std::move(body), voice_nx::kEngineStack, voice_nx::kEnginePrio);
  };
  o.on_thread_start = [](const char* name) { voice_nx::on_thread_start(name); };
  eng_ = std::make_unique<voice::Engine>(o);
  if (!eng_->started()) {
    std::fprintf(stderr, "[blt2][switch][voice] off: the engine's thread could not start\n");
    eng_.reset();
    return false;
  }
  th_ = std::make_unique<Threads>();
  if (!no_mic_) {
    audin_ = voice_nx::make_audin();
    cap_ = std::make_unique<voice_cap::CaptureOwner>(*audin_, [this](const int16_t* s, size_t n) {
      if (eng_) eng_->push_capture(s, n);
      if (mic_test_.active()) mic_test_.push(s, n);   // [3.6 MIK-TEST] (no room then: the engine drops its copy)
    });
    th_->cap = voice_nx::spawn("voice-capture", [this] {
      voice_nx::on_thread_start("voice-capture");
      cap_->run();
    }, voice_nx::kOwnerStack, voice_nx::kOwnerPrio);
    if (!th_->cap) {   // no capture owner: listen only
      cap_.reset();
      audin_.reset();
      no_mic_ = true;
      std::fprintf(stderr, "[blt2][switch][voice] capture owner could not start: listen only\n");
    }
  }
  audout_ = voice_nx::make_audout();
  out_ = std::make_unique<voice_out::OutputOwner>(*audout_, [this](int16_t* st, uint32_t frames, int rate) { room_fill(st, frames, rate); });
  th_->out = voice_nx::spawn("voice-room-out", [this] {
    voice_nx::on_thread_start("voice-room-out");
    out_->run();
  }, voice_nx::kOwnerStack, voice_nx::kOwnerPrio);
  if (!th_->out) {
    out_.reset();
    audout_.reset();
    std::fprintf(stderr, "[blt2][switch][voice] room output owner could not start: voice plays in matches only\n");
  }
  session::set_voice_mix(&SwitchVoiceHost::game_mix, this);
  std::fprintf(stderr, "[blt2][switch][voice] engine up (%s%s), Opus + SpeexDSP (AEC, noise suppression, AGC), decodes at most "
               "%d talkers (voice%d)\n", o.test_source.empty() ? "microphone on push-to-talk" : "test source ", o.test_source.c_str(),
               talkers_, talkers_);
  return true;
}

void SwitchVoiceHost::shutdown() {
  if (!eng_) return;
  closing_.store(true);
  session::set_voice_mix(nullptr, nullptr);
  // the game's audio thread may be inside mix() right now (it read the hook before it was cleared): wait for it
  for (int i = 0; i < 200 && mixing_.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  // the owners stop and close their services themselves; each is awaited up to 500 ms (an audio call that blocks, an
  // unplug: the process then exits without that join and the kernel closes the handles)
  if (cap_) cap_->request_shutdown();
  if (out_) out_->request_shutdown();
  // an owner that did not stop: its thread, its owner object and its backend are left alone (never joined, never freed)
  // so nothing it may still touch goes away under it; the process ends with them and the kernel closes the handles
  auto stopped = [](auto* owner) {
    for (int i = 0; i < 250 && !owner->shut_down(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return owner->shut_down();
  };
  if (th_ && cap_ && th_->cap) {
    if (stopped(cap_.get())) {
      th_->cap->join();
      th_->cap.reset();
    } else {
      std::fprintf(stderr, "[blt2][switch][voice] capture owner did not stop within 500 ms: left to the process exit\n");
      (void)th_->cap.release();
      (void)cap_.release();
      (void)audin_.release();
    }
  }
  if (th_ && out_ && th_->out) {
    if (stopped(out_.get())) {
      th_->out->join();
      th_->out.reset();
    } else {
      std::fprintf(stderr, "[blt2][switch][voice] room output owner did not stop within 500 ms: left to the process exit\n");
      (void)th_->out.release();
      (void)out_.release();
      (void)audout_.release();
    }
  }
  eng_.reset();   // BYE to the server, joins the engine's threads
  std::fprintf(stderr, "[blt2][switch][voice] shut down\n");
}

// ───────────────────────────────────────────── audio threads ─────────────────────────────────────────────

bool SwitchVoiceHost::mix(int16_t* stereo, uint32_t frames, int rate, bool write, int source) {
  if (closing_.load() || !eng_ || mixing_.exchange(true)) return false;   // one consumer of the playout ring at a time
  if (closing_.load()) {
    mixing_.store(false);
    return false;
  }
  const bool r = eng_->mix_into(stereo, frames, rate, write);
  // the buffer is now exactly what the Switch plays (the game's samples and volume, the voices): the echo canceller's
  // reference (voice/dsp.h EchoRef); source 0 the game's callback, 1 the room output
  eng_->tap_reference(stereo, frames, rate, source);
  mixing_.store(false);
  return r;
}

bool SwitchVoiceHost::game_mix(void* user, int16_t* stereo, uint32_t frames, int rate, bool write) {
  (void)write;   // the game's "Ses" off: voice has its own switch and volume
  auto* self = static_cast<SwitchVoiceHost*>(user);
  return self ? self->mix(stereo, frames, rate, true, 0) : false;
}

void SwitchVoiceHost::room_fill(int16_t* stereo, uint32_t frames, int rate) {
  const uint64_t last = session::g_voice_mix.last_call_us.load(std::memory_order_relaxed);
  if (last != 0 && voice::Engine::now_us() - last < kGameMixRecentUs) return;   // the game's device carries voice now
  mix(stereo, frames, rate, true, 1);
  mic_test_.mix_into(stereo, frames, rate, true);   // [3.6 MIK-TEST] "Kendimi duyayım" (only on Sesli sohbet, never in a room or a match)
}

// ───────────────────────────────────────────── per frame ─────────────────────────────────────────────

void SwitchVoiceHost::update(const app::AppMachine& app, const std::vector<VoicePad>& pads, bool focused, bool keyboard,
                             bool binding, bool board_open, bool session_active, double now_s) {
  if (!eng_) return;
  session_active_ = session_active;   // a session start that failed leaves none: the room output may open again
  const app::Settings& s = app.settings();
  const app::PadBindings pb = s.pads.pads.empty() ? app::PadBindings{} : s.pads.pads[0];
  ptt_button_ = buttons::voice_ptt_for_switch(s.voice_ptt_pad, buttons::game_map_of(pb));
  const bool ptt_lt = ptt_button_ == "lefttrigger", ptt_rt = ptt_button_ == "righttrigger";
  const SDL_GameControllerButton ptt_btn = (ptt_button_.empty() || ptt_lt || ptt_rt)
                                               ? SDL_CONTROLLER_BUTTON_INVALID
                                               : SDL_GameControllerGetButtonFromString(ptt_button_.c_str());

  voice_core::In in;
  in.now_s = now_s;
  in.voice_on = s.voice_enabled;
  const bool always_on = app.voice_always_on_now();   // RV-E3: the mode in effect (Ayarlar' choice or this run's toggle)
  in.always_on = always_on;
  in.focused = focused;
  in.keyboard = keyboard;
  in.binding = binding;
  in.ptt_force = ptt_force_;
  for (const VoicePad& p : pads) {
    if (!p.gc) continue;
    voice_core::PadIn pi;
    pi.id = int(p.id);
    pi.zl = SDL_GameControllerGetAxis(p.gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > kAxisHalf;
    pi.zr = SDL_GameControllerGetAxis(p.gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > kAxisHalf;
    if (ptt_lt) pi.ptt = pi.zl;
    else if (ptt_rt) pi.ptt = pi.zr;
    else if (ptt_btn != SDL_CONTROLLER_BUTTON_INVALID) pi.ptt = SDL_GameControllerGetButton(p.gc, ptt_btn) != 0;
    pi.ptt_is_trigger = ptt_lt || ptt_rt;
    in.pads.push_back(pi);
  }
  const std::optional<app::VoiceLink> link = app.voice_link();
  in.linked = link.has_value();
  in.session_active = session_active;
  in.board_open = board_open;
  in.engine_capture_wanted = st_.capture_wanted;
  in.engine_no_voice_server = st_.state == voice::LinkState::NoVoiceServer;
  in.engine_off = st_.state == voice::LinkState::Off;
  in.no_mic = no_mic_;
  cap_st_ = cap_ ? cap_->state() : voice_cap::CapState{};
  in.listed = no_mic_ ? voice_cap::MicKind::Unknown : cap_st_.listed;

  const voice_core::Out o = core_.update(in);

  // the engine: room, settings, push-to-talk
  std::optional<voice::RoomLink> rl;
  if (link && !o.unlink) rl = voice::RoomLink{link->server, link->room_id, link->slot, link->token};
  eng_->set_room(rl);
  loop_now_ = loop_ && !rl && s.voice_enabled;   // [v3-voice2] voiceloop: the engine's own room (fill)
  voice::EngineConfig c;
  c.enabled = s.voice_enabled;
  c.always_on = always_on;
  c.muted = app.voice_muted();
  c.volume = std::clamp(s.voice_volume, 0, 200);   // ruling 76
  c.mic_gain = std::clamp(s.voice_mic_gain, 0, 200);
  c.aec = s.voice_echo_cancel;   // ruling 72
  c.ns = s.voice_noise_suppress;
  c.agc = s.voice_agc;
  eng_->set_config(c);
  ptt_down_ = o.ptt;
  eng_->set_ptt(o.ptt);
  if (o.cancel_tail) eng_->cancel_ptt_tail();   // after set_ptt: the engine reads the cancel once released
  st_ = eng_->status();

  // ruling 75
  if (o.toggle >= 0) toggle_req_ = o.toggle;
  if (o.release_triggers) release_pending_ = true;
  cancel_triggers_ = o.cancel_triggers;
  gesture_pad_ = SDL_JoystickID(o.gesture_pad);
  gesture_ = o.gesture;

  // [3.6 MIK-TEST] the board's microphone test (voice/mic_test.h): only on Sesli sohbet, voice on, no room link, no match, with the
  // focus and an input the console lists; the capture chain as the room's ("Senin sesin", noise, automatic level)
  {
    const app::AppMachine::VoiceMicTest mt = app.voice_mic_test();
    voice::MicTestIn ti;
    ti.asked = mt.asked;
    ti.board_open = mt.board;
    ti.voice_on = s.voice_enabled;
    ti.linked = link.has_value() || loop_now_;
    ti.session_active = mt.in_match || session_active;
    ti.focused = focused && !keyboard;
    ti.seen = true;
    ti.can_capture = no_mic_ ? !test_spec_.empty() : (cap_ != nullptr && cap_st_.listed != voice_cap::MicKind::None);
    mt_state_ = voice::mic_test_state(ti);
    const bool run = mt_state_ == voice::MicTestState::Running;
    voice::DspConfig dc;
    dc.aec = false;
    dc.ns = c.ns;
    dc.agc = c.agc;
    dc.mic_gain = c.mic_gain;
    if (run && !mic_test_.active()) {
      mic_test_.start(dc);
      std::fprintf(stderr, "[blt2][switch][voice] microphone test on\n");
    } else if (!run && mic_test_.active()) {
      mic_test_.stop();
      std::fprintf(stderr, "[blt2][switch][voice] microphone test off (%s)\n", voice::to_string(mt_state_));
    }
    mic_test_.set_config(dc);
    mic_test_.set_listen(run && mt.listen, c.volume);
    if (run && no_mic_) mic_test_.pump_test_source(test_spec_, voice::Engine::now_us());
  }
  const bool mt_run = mic_test_.active();

  // the owners' wishes (the main thread makes no audio service call). [3.6 MIK-TEST] The board's test opens the same input, and
  // the room output while its "Kendimi duyayım" is on.
  if (cap_) {
    if (o.stop_capture) cap_->request_stop_at_resume();
    if (o.probe) cap_->request_probe();
    cap_->set_want_open(o.want_capture || mt_run);
  }
  if (out_) out_->set_want_open((o.want_output || (mt_run && mic_test_.listening())) && !session_active_);

  // [v3-voice2] the microphone's marks for fill() (voice_switch_core.h MicMarks: the empty jack, can_talk; V3R-2 mic_live)
  marks_ = mic_marks_.update(cap_st_, no_mic_, cap_ != nullptr && o.want_capture);
  log_status(now_s, false);
}

void SwitchVoiceHost::on_resume(double gap_s, double now_s) {
  if (!eng_) return;
  core_.on_resume(gap_s, now_s);
  std::fprintf(stderr, "[blt2][switch][voice] resume after %.1f s: capture stopped and dropped, push-to-talk up%s\n", gap_s,
               gap_s >= voice_core::kRelinkGapS ? ", voice link made again" : "");
}

void SwitchVoiceHost::before_system_keyboard() {
  if (!eng_) return;
  ptt_down_ = false;
  eng_->set_ptt(false);
  eng_->cancel_ptt_tail();   // after set_ptt: nothing said before the keyboard follows it
  if (mic_test_.active()) {   // [3.6 MIK-TEST] the board's test waits too (the next update() gives it back if still asked)
    mic_test_.stop();
    mt_state_ = voice::MicTestState::Away;
  }
  if (cap_) cap_->set_want_open(false);
  std::fprintf(stderr, "[blt2][switch][voice] full-screen keyboard: microphone closed until it is wanted again\n");
}

void SwitchVoiceHost::after_frame_drawn(bool mic_mark) {
  if (eng_) eng_->ui_frame_drawn(mic_mark);
}

void SwitchVoiceHost::set_session_active(bool on) {
  session_active_ = on;
  if (!out_) return;
  if (on) {
    out_->set_want_open(false);
    // the hand-over: the room output is closed before the session opens the game's SDL device (bounded)
    for (int i = 0; i < 250 && out_->state().open; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (out_->state().open) std::fprintf(stderr, "[blt2][switch][voice] room output still open after 500 ms at a match start\n");
  }
}

void SwitchVoiceHost::fill(UiFrameInput& in) const {
  UiVoice& v = in.voice;
  if (!eng_) {
    v.available = false;
    return;
  }
  v.link = static_cast<VoiceLinkState>(static_cast<int>(st_.state));
  v.talking = st_.talking;
  v.ptt_down = ptt_down_;
  v.mics.clear();   // no list on the Switch: the input is chosen automatically (USB / UAC first)
  v.mic_open = cap_st_.open || (no_mic_ && st_.capture_wanted);
  v.mic_level = st_.mic_level;
  v.mic_silent = cap_st_.open && cap_st_.silent;
  v.test_source = eng_->uses_test_source();
  v.gesture = gesture_;
  for (int i = 0; i < kMaxPlayers; ++i) {
    v.seats[size_t(i)].speaking = (st_.speaking >> i) & 1u;
    v.seats[size_t(i)].has_voice = (st_.members >> i) & 1u;
  }
  // the Switch's own fields (ui_input.h [v3-switch-voice])
  v.mic_kind = no_mic_ ? uint8_t(0) : uint8_t(cap_st_.listed);
  v.mic_failed = !no_mic_ && cap_st_.failed && !cap_st_.open;
  v.can_talk = marks_.can_talk;
  v.mic_live = marks_.mic_live;   // [v3-voice2] V3R-2: the "Mikrofon açık" mark also while this is on (ui open_mic_shown)
  if (loop_now_) v.in_room = true;   // [v3-voice2] voiceloop outside a room: the engine's own room (the mark, the gate)
  if (v.mic_test) {   // [3.6 MIK-TEST] the host's part (the app filled the request)
    voice::MicTestState ms = mt_state_;
    if (ms == voice::MicTestState::Running && !no_mic_ && cap_st_.failed && !cap_st_.open) ms = voice::MicTestState::NoMic;
    v.mic_test_state = uint8_t(ms);
    const voice::MicTest::View tv = mic_test_.view();
    v.mic_test_level = tv.level;
    v.mic_test_peak = tv.peak;
    v.mic_test_speech = tv.speech;
    v.mic_test_gate = voice::mic_gate_mark();
    if (ms == voice::MicTestState::Running && no_mic_) v.mic_open = true;
  }
  // the push-to-talk label is the button this host really reads (ZL unless the setting names another free one)
  v.ptt_pad_label = ptt_button_.empty() ? std::string("-") : std::string(buttons::switch_label(ptt_button_));
  v.ptt_pad_used_by_game = false;   // voice_ptt_for_switch never returns a used button
}

int SwitchVoiceHost::take_toggle() {
  const int t = toggle_req_;
  toggle_req_ = -1;
  return t;
}

bool SwitchVoiceHost::zr_cancelled(SDL_JoystickID pad) const { return cancel_triggers_ && pad == gesture_pad_; }

bool SwitchVoiceHost::swallow_trigger(const SDL_Event& e) const {
  return cancel_triggers_ && e.type == SDL_CONTROLLERAXISMOTION && e.caxis.which == gesture_pad_ &&
         (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
}

bool SwitchVoiceHost::take_trigger_release(SDL_JoystickID* pad) {
  if (!release_pending_) return false;
  release_pending_ = false;
  *pad = gesture_pad_;
  return gesture_pad_ >= 0;
}

void SwitchVoiceHost::log_status(double now_s, bool force) {
  const voice::LinkState ls = st_.state;
  const voice_cap::CapState& c = cap_st_;
  char key[200];
  std::snprintf(key, sizeof key, "%s|%s|%d|%d|%d|%d|%s", voice::to_string(ls), voice_cap::mic_kind_name(c.listed), c.open ? 1 : 0,
                c.failed ? 1 : 0, c.silent ? 1 : 0, out_ && out_->state().open ? 1 : 0, c.last_op.c_str());
  const bool changed = last_log_key_ != key;
  if (!force && !changed && (ls == voice::LinkState::Off || now_s < next_log_s_)) return;
  last_log_key_ = key;
  next_log_s_ = now_s + kLogEveryS;
  const voice_out::OutState os = out_ ? out_->state() : voice_out::OutState{};
  std::fprintf(stderr,
               "[blt2][switch][voice] link=%s members=0x%02X talking=%d ptt=%d(%s) mic=%s names=%zu open=%d dev='%s' %u Hz %u ch "
               "fmt %u failed=%d silent=%d signal=%d last=%s rc=0x%X bufs=%llu pushed=%llu zero_drop=%llu ovr=%llu stalls=%llu "
               "susp=%llu err=%llu | room out open=%d %u Hz bufs=%llu err=%llu open_us=%llu rc=0x%X %s | relinks=%llu\n",
               voice::to_string(ls), st_.members, st_.talking ? 1 : 0, ptt_down_ ? 1 : 0,
               ptt_button_.empty() ? "-" : buttons::switch_label(ptt_button_), voice_cap::mic_kind_name(c.listed), c.names.size(),
               c.open ? 1 : 0, c.info.name.c_str(), unsigned(c.info.rate), unsigned(c.info.channels), unsigned(c.info.pcm_format),
               c.failed ? 1 : 0, c.silent ? 1 : 0, c.got_signal ? 1 : 0, c.last_op.c_str(), unsigned(c.last_rc),
               (unsigned long long)c.buffers, (unsigned long long)c.samples_pushed, (unsigned long long)c.zero_buffers_dropped,
               (unsigned long long)c.overruns, (unsigned long long)c.stalls, (unsigned long long)c.suspends,
               (unsigned long long)c.errors, os.open ? 1 : 0, unsigned(os.rate), (unsigned long long)os.buffers,
               (unsigned long long)os.errors, (unsigned long long)os.open_us, unsigned(os.last_rc), os.last_op.c_str(),
               (unsigned long long)core_.relinks());
  if (ls != voice::LinkState::Off) std::fprintf(stderr, "[blt2][switch][voice] cost: %s\n", eng_->cost_line().c_str());
}

std::string SwitchVoiceHost::command(const std::vector<std::string>& w) {
  if (!eng_) return "{\"ok\":false,\"error\":\"voice unavailable\"}";
  if (w.size() >= 3 && w[1] == "ptt") ptt_force_ = w[2] == "on" ? 1 : (w[2] == "off" ? 0 : -1);
  const std::string j = eng_->debug_json();
  const voice::MicTest::View tv = mic_test_.view();   // [3.6 MIK-TEST]
  char mt[200];
  std::snprintf(mt, sizeof mt, ",\"mic_test\":{\"state\":\"%s\",\"level\":%.3f,\"speech\":%s,\"frames\":%llu,\"listen\":%s}",
                voice::to_string(mt_state_), tv.level, tv.speech ? "true" : "false", (unsigned long long)tv.frames,
                mic_test_.listening() ? "true" : "false");
  return "{\"ok\":true,\"voice\":" + j + mt + "}";
}

}  // namespace blt2::switch_host
#endif  // BLT2_SWITCH_VOICE_IN_APP
