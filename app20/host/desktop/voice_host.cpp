// app20/host/desktop/voice_host.cpp -- see voice_host.h. [v3 app polish, VI-6] Compiled only where the app has voice chat
// (BLT2_VOICE_IN_APP=1: the v3 builds); a v3 OFF build gets the inline stand-in of voice_host.h and links no voice engine.
#include "host/desktop/voice_host.h"

#if BLT2_VOICE_IN_APP
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "session/voice_mix_hook.h"
#include "ui/voice_perm.h"
#include "voice/wire.h"

namespace blt2::host {

namespace {
constexpr int kOutRate = 48000;
constexpr uint64_t kGameMixRecentUs = 150000;   // the game's callback mixed voice this recently: the own device stays silent
}  // namespace

VoiceHost::VoiceHost() = default;
VoiceHost::~VoiceHost() { shutdown(); }

bool VoiceHost::init(bool quiet, bool automated) {
  quiet_ = quiet;
  if (const char* v = std::getenv("BLT2_VOICE"); v && (std::strcmp(v, "0") == 0 || std::strcmp(v, "off") == 0)) return false;
  voice::EngineOptions o;
  if (const char* t = std::getenv("BLT2_VOICE_TEST_SOURCE"); t && *t) o.test_source = t;
  if (const char* lb = std::getenv("BLT2_VOICE_LOOPBACK"); lb && *lb == '1') o.loopback = true;   // tests only
  const char* nm = std::getenv("BLT2_VOICE_NO_MIC");
  const char* allow = std::getenv("BLT2_VOICE_ALLOW_MIC");
  for (const char* k : {"BLT2_AUTO_CMD", "BLT2_AUTO_STATUS", "BLT2_KEY_SCRIPT", "BLT2_AUTO"}) {
    if (const char* e = std::getenv(k); e && *e) automated = true;
  }
  // an automated run never opens the real microphone (the macOS permission dialog is the owner's to answer)
  no_mic_ = !o.test_source.empty() || (nm && *nm == '1') || (automated && !(allow && *allow == '1'));
#if defined(__APPLE__) && TARGET_OS_SIMULATOR
  // [3.7 Q-IOS3] the iOS simulator's app holds no capture code (ios/app/src/ios_voice.mm): the "device" that opens here is a synthetic signal
  if (const char* sm = std::getenv("BLT2_VOICE_SIM_MIC"); sm && *sm && o.test_source.empty()) no_mic_ = false;
#endif
  const char* mute = std::getenv("BLT2_AUDIO_MUTE");
  mute_out_ = mute && *mute == '1';
  loopback_ = o.loopback;
  test_spec_ = o.test_source;   // [3.6 MIK-TEST] the board's test hears the same synthetic microphone
  eng_ = std::make_unique<voice::Engine>(o);
  session::set_voice_mix(&VoiceHost::game_mix, this);
  dev_thread_ = std::thread([this] { device_loop(); });
  if (!quiet_) {
    std::fprintf(stderr, "[voice] engine up (%s%s)\n", o.test_source.empty() ? "microphone on push-to-talk" : "test source ",
                 o.test_source.c_str());
  }
  return true;
}

void VoiceHost::shutdown() {
  if (!eng_) return;
  closing_.store(true);
  session::set_voice_mix(nullptr, nullptr);
  // the game's audio thread may be inside mix() right now (it read the hook before it was cleared): wait for it
  for (int i = 0; i < 200 && mixing_.load(); ++i) SDL_Delay(1);
  {
    std::lock_guard<std::mutex> g(dev_mu_);
    dev_stop_ = true;
  }
  dev_cv_.notify_all();
  if (dev_thread_.joinable()) dev_thread_.join();   // it closes both devices on its way out
  eng_.reset();   // BYE to the server, joins the engine's threads
  if (audio_ref_) {
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    audio_ref_ = false;
  }
}

bool VoiceHost::audio_init() {
  if (audio_ref_) return true;
  if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return false;
  audio_ref_ = true;
  return true;
}

// ───────────────────────────────────────────── audio threads ─────────────────────────────────────────────

bool VoiceHost::mix(int16_t* stereo, uint32_t frames, int rate, bool write, int source) {
  if (closing_.load() || !eng_ || mixing_.exchange(true)) return false;   // one consumer of the playout ring at a time
  if (closing_.load()) {
    mixing_.store(false);
    return false;
  }
  const bool r = eng_->mix_into(stereo, frames, rate, write);
  // [v3-voice2] the buffer is now exactly what this device plays (the game's samples and volume, the voices): the echo
  // canceller's reference (voice/dsp.h EchoRef)
  eng_->tap_reference(stereo, frames, rate, source);
  mixing_.store(false);
  return r;
}

bool VoiceHost::game_mix(void* user, int16_t* stereo, uint32_t frames, int rate, bool write) {
  (void)write;   // the game's own mute ("Ses" off): voice has its own switch and volume, and BLT2_AUDIO_MUTE (mute_out_)
  auto* self = static_cast<VoiceHost*>(user);
  return self ? self->mix(stereo, frames, rate, !self->mute_out_, 0) : false;
}

void SDLCALL VoiceHost::out_cb(void* user, Uint8* stream, int len) {
  std::memset(stream, 0, size_t(len));
  auto* self = static_cast<VoiceHost*>(user);
  const uint64_t last = session::g_voice_mix.last_call_us.load(std::memory_order_relaxed);
  if (last != 0 && voice::Engine::now_us() - last < kGameMixRecentUs) return;   // the game's device carries voice now
  self->mix(reinterpret_cast<int16_t*>(stream), uint32_t(len) / 4u, kOutRate, !self->mute_out_, 1);
  // [3.6 MIK-TEST] "Kendimi duyayım": the test's delayed self-listen (only on Sesli sohbet, never in a room or a match)
  self->mic_test_.mix_into(reinterpret_cast<int16_t*>(stream), uint32_t(len) / 4u, kOutRate, !self->mute_out_);
}

void SDLCALL VoiceHost::cap_cb(void* user, Uint8* stream, int len) {
  auto* self = static_cast<VoiceHost*>(user);
  const auto* s = reinterpret_cast<const int16_t*>(stream);
  const size_t n = size_t(len) / 2u;
  bool zero = true;
  for (size_t i = 0; i < n && zero; ++i) zero = s[i] == 0;
  if (zero) self->cap_zero_run_.fetch_add(uint32_t(n), std::memory_order_relaxed);
  else self->cap_zero_run_.store(0, std::memory_order_relaxed);
  if (self->eng_) self->eng_->push_capture(s, n);
  if (self->mic_test_.active()) self->mic_test_.push(s, n);   // [3.6 MIK-TEST] (no room then: the engine drops its copy)
}

// ───────────────────────────────────────────── devices ─────────────────────────────────────────────

void VoiceHost::open_out() {
  if (out_dev_ || !audio_ref_) return;
  SDL_AudioSpec want{}, got{};
  want.freq = kOutRate;
  want.format = AUDIO_S16SYS;
  want.channels = 2;
  want.samples = 480;   // 10 ms
  want.callback = &VoiceHost::out_cb;
  want.userdata = this;
  out_dev_ = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);   // SDL converts to the device's own format
  if (out_dev_) SDL_PauseAudioDevice(out_dev_, 0);
  else if (!quiet_) std::fprintf(stderr, "[voice] output device: %s\n", SDL_GetError());
}

void VoiceHost::close_out() {
  if (!out_dev_) return;
  SDL_CloseAudioDevice(out_dev_);
  out_dev_ = 0;
}

void VoiceHost::open_cap(const std::string& name) {
  if (no_mic_ || cap_dev_ || !audio_ref_) return;   // never in an automated run (test source, automation, NO_MIC)
  SDL_AudioSpec want{}, got{};
  want.freq = voice::kRate;
  want.format = AUDIO_S16SYS;
  want.channels = 1;
  want.samples = 480;
  want.callback = &VoiceHost::cap_cb;
  want.userdata = this;
  cap_dev_ = SDL_OpenAudioDevice(name.empty() ? nullptr : name.c_str(), 1, &want, &got, 0);
  if (!cap_dev_ && !name.empty()) cap_dev_ = SDL_OpenAudioDevice(nullptr, 1, &want, &got, 0);   // the chosen mic is gone
  cap_name_ = name;
  cap_failed_ = cap_dev_ == 0;
  cap_zero_run_.store(0);
  if (cap_dev_) SDL_PauseAudioDevice(cap_dev_, 0);
  if (!quiet_) std::fprintf(stderr, "[voice] microphone %s%s\n", cap_dev_ ? "open" : "failed: ", cap_dev_ ? "" : SDL_GetError());
}

void VoiceHost::close_cap() {
  if (!cap_dev_) return;
  SDL_CloseAudioDevice(cap_dev_);
  cap_dev_ = 0;
  if (!quiet_) std::fprintf(stderr, "[voice] microphone closed\n");
}

// The device worker: every SDL device open / close and the capture list happen here, never on the main thread (which
// steps the emulation in a match): a CoreAudio open can take 50-200 ms, and the first microphone open may wait for the
// macOS permission dialog.
void VoiceHost::device_loop() {
  std::unique_lock<std::mutex> lk(dev_mu_);
  unsigned perm = ui::ui_voice_perm_changes().load();
  while (!dev_stop_) {
    if (const unsigned p = ui::ui_voice_perm_changes().load(); p != perm) {   // [3.7 Q-IOS3] a phone's player just allowed the microphone
      perm = p;
      cap_failed_ = false;
    }
    const bool want_out = want_out_, want_cap = want_cap_, want_list = want_list_;
    const std::string cap_name = want_cap_name_;
    want_list_ = false;
    lk.unlock();
    if (want_out && !out_dev_) open_out();
    if (!want_out && out_dev_) close_out();
    if (want_cap) {
      if (cap_dev_ && cap_name_ != cap_name) close_cap();
      if (!cap_dev_ && !cap_failed_) open_cap(cap_name);
    } else {
      close_cap();
      cap_failed_ = false;
    }
    std::vector<std::string> list;
    if (want_list) {
      const int n = SDL_GetNumAudioDevices(1);
      for (int i = 0; i < n; ++i) {
        if (const char* nm = SDL_GetAudioDeviceName(i, 1)) list.emplace_back(nm);
      }
    }
    lk.lock();
    if (want_list) mics_ = std::move(list);
    out_open_ = out_dev_ != 0;
    cap_open_ = cap_dev_ != 0;
    cap_failed_pub_ = cap_failed_;   // [3.6 MIK-TEST]
    dev_cv_.wait_for(lk, std::chrono::milliseconds(100));
  }
  lk.unlock();
  close_cap();
  close_out();
}

// ───────────────────────────────────────────── per frame ─────────────────────────────────────────────

void VoiceHost::update(const app::AppMachine& app, const std::map<SDL_JoystickID, SDL_GameController*>& pads, bool focused,
                       bool window_seen, bool binding, bool keyboard_ok, bool board_open, double now_s) {
  if (!eng_) return;
  const app::Settings& s = app.settings();
  const std::optional<app::VoiceLink> link = app.voice_link();
  std::optional<voice::RoomLink> rl;
  if (link) rl = voice::RoomLink{link->server, link->room_id, link->slot, link->token};
  eng_->set_room(rl);
  loopback_now_ = loopback_ && !rl && s.voice_enabled;   // tests: the engine's own room (fill)
  voice::EngineConfig c;
  c.enabled = s.voice_enabled;
  c.volume = s.voice_volume;
  // [v3-voice2] RV-E2, ruling 75 (the open microphone stops on focus loss): "Hep açık" listens and sends only while the
  // window has the focus, where its "Mikrofon açık" mark can be seen; the mode stays and it listens again with the
  // focus. A rebinding is not a focus loss (`focused` is the window's own). RV-E3: the mode in effect (Ayarlar' saved
  // choice or this run's toggle), never the saved setting alone.
  // V5R-P1: a window that keeps the focus but nobody can see (the lock screen, Show Desktop, covered) waits the same way
  const bool always_on = app.voice_always_on_now();
  c.always_on = voice::open_mic_live(always_on, focused, eng_->uses_test_source(), window_seen);
  c.muted = app.voice_muted();
  c.volume = std::clamp(s.voice_volume, 0, 200);   // [v3-voice2] ruling 76
  c.mic_gain = std::clamp(s.voice_mic_gain, 0, 200);
  c.aec = s.voice_echo_cancel;   // ruling 72
  c.ns = s.voice_noise_suppress;
  c.agc = s.voice_agc;
  eng_->set_config(c);
  cfg_ = c;

  // [v3-voice2] ruling 75: the "Hep açık" toggle (both triggers of one pad ~0.5 s, or the toggle key). One microphone per
  // device: any local player's pad counts (ruling 77).
  int keys_n = 0;
  const Uint8* keys = SDL_GetKeyboardState(&keys_n);
  auto key_held = [&](const std::string& name) {
    const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
    return sc != SDL_SCANCODE_UNKNOWN && int(sc) < keys_n && keys[sc];
  };
  voice::OpenMicInput gi;
  gi.enabled = s.voice_enabled;
  gi.focused = focused && !binding;   // nothing arms while a key or button is being bound
  gi.always_on = always_on;   // RV-E3: the toggle flips the mode in effect (this run only)
  gi.key_down = keyboard_ok && key_held(s.voice_toggle_key);
  SDL_JoystickID both_pad = -1;
  for (const auto& [id, gc] : pads) {
    const bool l = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16384;
    const bool r = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16384;
    if ((l || r) && (gesture_pad_ < 0 || id == gesture_pad_)) gi.any_trigger = true;
    if (l && r && both_pad < 0) both_pad = id;
  }
  if (!gesture_.taken() && both_pad >= 0) gesture_pad_ = both_pad;
  gi.both_triggers = both_pad >= 0 && (gesture_pad_ < 0 || both_pad == gesture_pad_);
  const voice::OpenMicOutput go = gesture_.update(gi, now_s);
  if (go.toggle >= 0) toggle_req_ = go.toggle;
  if (go.cancel_started) release_pending_ = true;
  cancel_triggers_ = go.cancel_triggers;
  gesture_progress_ = go.progress;
  if (!cancel_triggers_) gesture_pad_ = -1;

  // push-to-talk: the bound key (only while the window has the keyboard and nothing types) or the bound pad button on any pad
  bool down = false;
  bool from_trigger = false;
  if (ptt_force_ >= 0) {
    down = ptt_force_ == 1;
  } else {
    if (keyboard_ok && key_held(s.voice_ptt_key)) down = true;   // keyboard_ok includes the focus: a background window never transmits
    if (touch_ptt_ && focused && !binding) down = true;   // [MUI-2] the touch controller's talk button
    const bool lt = s.voice_ptt_pad == "lefttrigger", rt = s.voice_ptt_pad == "righttrigger";
    const SDL_GameControllerButton btn = (lt || rt) ? SDL_CONTROLLER_BUTTON_INVALID : SDL_GameControllerGetButtonFromString(s.voice_ptt_pad.c_str());
    for (const auto& [id, gc] : pads) {
      if (!focused || binding) break;
      if (lt || rt) {
        // [v3-voice2] a trigger taken by the "Hep açık" gesture does not talk (its press was the gesture's)
        if (cancel_triggers_ && id == gesture_pad_) continue;
        if (SDL_GameControllerGetAxis(gc, lt ? SDL_CONTROLLER_AXIS_TRIGGERLEFT : SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16384) {
          down = true;
          from_trigger = true;
        }
      } else if (btn != SDL_CONTROLLER_BUTTON_INVALID && SDL_GameControllerGetButton(gc, btn)) {
        down = true;
      }
    }
  }
  ptt_down_ = down;
  eng_->set_ptt(down);
  // the gesture took a talking trigger: no 150 ms tail (after set_ptt: the engine reads the cancel only once released)
  if (go.cancel_started && ptt_from_trigger_ && !down) eng_->cancel_ptt_tail();
  ptt_from_trigger_ = from_trigger;
  st_ = eng_->status();

  // [3.6 MIK-TEST] the board's microphone test (voice/mic_test.h): only on Sesli sohbet, voice on, no room link, no match, with the
  // focus and a window anyone can see; the capture chain as the room's ("Senin sesin", noise, automatic level)
  {
    const app::AppMachine::VoiceMicTest mt = app.voice_mic_test();
    voice::MicTestIn ti;
    ti.asked = mt.asked;
    ti.board_open = mt.board;
    ti.voice_on = s.voice_enabled;
    ti.linked = rl.has_value() || loopback_now_;
    ti.session_active = mt.in_match;
    ti.focused = focused;
    ti.seen = window_seen;
    ti.can_capture = !no_mic_ || eng_->uses_test_source();
    mt_state_ = voice::mic_test_state(ti);
    const bool run = mt_state_ == voice::MicTestState::Running;
    voice::DspConfig dc;
    dc.aec = false;
    dc.ns = c.ns;
    dc.agc = c.agc;
    dc.mic_gain = c.mic_gain;
    if (run && !mic_test_.active()) {
      mic_test_.start(dc);
      if (!quiet_) std::fprintf(stderr, "[voice] microphone test on\n");
    } else if (!run && mic_test_.active()) {
      mic_test_.stop();
      if (!quiet_) std::fprintf(stderr, "[voice] microphone test off (%s)\n", voice::to_string(mt_state_));
    }
    mic_test_.set_config(dc);
    mic_test_.set_listen(run && mt.listen, c.volume);
    if (run && eng_->uses_test_source()) mic_test_.pump_test_source(test_spec_, voice::Engine::now_us());
  }
  const bool mt_run = mic_test_.active();

  // devices (opened / closed by the device worker): the own output while a voice link exists; the microphone while the
  // engine wants it and may have it; the capture list every 3 s while a board that shows it is open. [3.6 MIK-TEST] The
  // board's test opens the same microphone, and the own output while its "Kendimi duyayım" is on.
  const bool want_out = st_.state != voice::LinkState::Off || (mt_run && mic_test_.listening());
  const bool want_cap = !no_mic_ && (st_.capture_wanted || mt_run);
  const bool want_list = board_open && !no_mic_ && now_s - mics_at_ > 3.0;
  if ((want_out || want_cap || want_list) && !audio_init()) return;   // the subsystem reference: main thread, once
  if (want_list) mics_at_ = now_s;
  bool changed;
  {
    std::lock_guard<std::mutex> g(dev_mu_);
    changed = want_out != want_out_ || want_cap != want_cap_ || want_list || s.voice_mic != want_cap_name_;
    want_out_ = want_out;
    want_cap_ = want_cap;
    want_cap_name_ = s.voice_mic;
    want_list_ = want_list_ || want_list;
  }
  if (changed) dev_cv_.notify_all();
}

void VoiceHost::fill(UiFrameInput& in) const {
  UiVoice& v = in.voice;
  if (!eng_) {
    v.available = false;
    return;
  }
  v.link = static_cast<VoiceLinkState>(static_cast<int>(st_.state));
  v.talking = st_.talking;
  v.ptt_down = ptt_down_;
  bool cap_open = false;
  {
    std::lock_guard<std::mutex> g(dev_mu_);
    cap_open = cap_open_;
    v.mics = mics_;
  }
  v.mic_open = cap_open || (eng_->uses_test_source() && st_.capture_wanted);
  v.mic_level = st_.mic_level;
  v.mic_silent = cap_open && cap_zero_run_.load() > uint32_t(2 * voice::kRate);
  v.test_source = eng_->uses_test_source();
  v.gesture = gesture_progress_;   // [v3-voice2]
  if (v.mic_test) {   // [3.6 MIK-TEST] the host's part (the app filled the request)
    voice::MicTestState ms = mt_state_;
    bool failed = false;
    {
      std::lock_guard<std::mutex> g(dev_mu_);
      failed = cap_failed_pub_ && !cap_open_;
    }
    if (ms == voice::MicTestState::Running && failed && !eng_->uses_test_source()) ms = voice::MicTestState::NoMic;
    v.mic_test_state = uint8_t(ms);
    const voice::MicTest::View tv = mic_test_.view();
    v.mic_test_level = tv.level;
    v.mic_test_peak = tv.peak;
    v.mic_test_speech = tv.speech;
    v.mic_test_gate = voice::mic_gate_mark();
    if (ms == voice::MicTestState::Running && eng_->uses_test_source()) v.mic_open = true;
  }
  if (loopback_now_) v.in_room = true;   // [v3-voice2] BLT2_VOICE_LOOPBACK outside a room: the engine's own room (tests)
  for (int i = 0; i < kMaxPlayers; ++i) {
    v.seats[size_t(i)].speaking = (st_.speaking >> i) & 1u;
    v.seats[size_t(i)].has_voice = (st_.members >> i) & 1u;
  }
}

void VoiceHost::before_blocking_dialog() {
  if (!eng_) return;
  cfg_.always_on = false;   // "Hep açık" waits (the mode stays: the next update() gives it back)
  eng_->set_config(cfg_);
  ptt_down_ = false;
  eng_->set_ptt(false);
  eng_->cancel_ptt_tail();   // after set_ptt: nothing said before the dialog follows it
  if (mic_test_.active()) {   // [3.6 MIK-TEST] the board's test waits too (the next update() gives it back if still asked)
    mic_test_.stop();
    mt_state_ = voice::MicTestState::Away;
  }
  {
    std::lock_guard<std::mutex> g(dev_mu_);
    want_cap_ = false;   // the device worker closes the microphone
  }
  dev_cv_.notify_all();
  if (!quiet_) std::fprintf(stderr, "[voice] system dialog: microphone paused until it closes\n");
}

void VoiceHost::after_frame_drawn(bool mic_mark) {
  if (eng_) eng_->ui_frame_drawn(mic_mark);
}

int VoiceHost::take_toggle() {
  const int t = toggle_req_;
  toggle_req_ = -1;
  return t;
}

bool VoiceHost::swallow_trigger(const SDL_Event& e) const {
  return cancel_triggers_ && e.type == SDL_CONTROLLERAXISMOTION && e.caxis.which == gesture_pad_ &&
         (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
}

bool VoiceHost::take_trigger_release(SDL_JoystickID* pad) {
  if (!release_pending_) return false;
  release_pending_ = false;
  *pad = gesture_pad_;
  return gesture_pad_ >= 0;
}

std::string VoiceHost::command(const std::vector<std::string>& w) {
  if (!eng_) return "{\"ok\":false,\"error\":\"voice unavailable\"}";
  if (w.size() >= 3 && w[1] == "ptt") ptt_force_ = w[2] == "on" ? 1 : (w[2] == "off" ? 0 : -1);
  const std::string j = eng_->debug_json();
  char extra[512];
  bool cap_open = false, out_open = false;
  {
    std::lock_guard<std::mutex> g(dev_mu_);
    cap_open = cap_open_;
    out_open = out_open_;
  }
  const voice::MicTest::View tv = mic_test_.view();   // [3.6 MIK-TEST]
  std::snprintf(extra, sizeof extra,
                ",\"mic_open\":%s,\"out_open\":%s,\"ptt\":%s,\"ptt_forced\":%d,\"game_mix_calls\":%llu,\"mic_test\":{\"state\":\"%s\","
                "\"level\":%.3f,\"peak\":%.3f,\"speech\":%s,\"frames\":%llu,\"listen\":%s,\"listened\":%llu}}",
                cap_open ? "true" : "false", out_open ? "true" : "false", ptt_down_ ? "true" : "false", ptt_force_,
                (unsigned long long)session::g_voice_mix.calls.load(), voice::to_string(mt_state_), tv.level, tv.peak,
                tv.speech ? "true" : "false", (unsigned long long)tv.frames, mic_test_.listening() ? "true" : "false",
                (unsigned long long)mic_test_.listen_samples());
  return "{\"ok\":true,\"voice\":" + j.substr(0, j.size() - 1) + extra + "}";
}

}  // namespace blt2::host
#endif  // BLT2_VOICE_IN_APP
