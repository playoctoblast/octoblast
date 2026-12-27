// app20/host/desktop/host_loop.cpp -- see host_loop.h (track A).
#include "host/desktop/host_loop.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#include "host/common/menu_sfx_feed.h"   // [3.6 UC-ANA-PROGRAM] the menu sounds into the mixer
#include "host/common/session_control.h"   // [3.6 UC-ANA-PROGRAM] the session requests, settings and events
#include "host/common/turbo_input.h"      // [3.6 TURBO-BOMBA]
#include "host/common/input_kind.h"       // [3.7 Y-MOBIL] the pad's glyph kind, a hardware keyboard on a phone
#include "app/internal.h"   // auto_event_line / append_line: host events share the BLT2_AUTO_STATUS format
#include "host/desktop/app_log.h"   // [3.6 A-019] the app's own log file
#include "host/desktop/file_dialog.h"   // [v3-pub] the Kurulum's "Dosya seç"
#include "host/desktop/present_log.h"   // [MAC-60SLOW] BLT2_PRESENT_LOG (test knob)
#include "app/json.h"
#include "app/matris_keys.h"   // [3.5 KUCUK-2]
#include "app/sonan_keys.h"    // [3.6 D-SAHIP-CEVAP DAR-2]
#include "session/net_late.h"   // [3.5 KUCUK-2] cushion_max_setting
#include "imgui.h"
#include "backends/imgui_impl_sdl2.h"
#include "present/filter_chain.h"   // [v3-upscale] offered_filters (no GL call here)
#include "session/audio_gain.h"   // [B1] volume_to_q15 for the menu sounds
#include "ui/ui.h"
#include "ui/app_lifecycle.h"   // [3.7 Q-IOS4] the background count (a video job stops on iOS)
#include "ui/voice_perm.h"   // [3.7 Q-IOS5] ui_mic_gave_up
#if defined(__APPLE__)
#include <TargetConditionals.h>   // [3.7 Q-IOS4] TARGET_OS_IOS
#endif
#include "ui/widgets.h"   // [AND-FIX1] the `items` debug verb (record_items / frame_items)

namespace blt2::session::stub {
#if BLT2_SESSION_STUB
std::string command(EngineSession* s, const std::string& verb, const std::string& arg);
#endif
}  // namespace blt2::session::stub

namespace blt2::host {

namespace fs = std::filesystem;
using app::json::quote;

namespace {

// [v22-polish-2] F-1: the `input` verb's keyboard / controller events carry this in a padding byte, so a key-scripted
// run can tell them from the events of the owner's own devices (SDL_PushEvent copies the whole event)
constexpr Uint8 kSyntheticTag = 0xB2;

std::vector<std::string> split_ws(const std::string& s) {
  std::istringstream in(s);
  std::vector<std::string> v;
  std::string w;
  while (in >> w) v.push_back(w);
  return v;
}

std::string rest_after(const std::string& line, size_t words) {
  size_t i = 0;
  for (size_t w = 0; w < words; ++w) {
    while (i < line.size() && line[i] == ' ') ++i;
    while (i < line.size() && line[i] != ' ') ++i;
  }
  while (i < line.size() && line[i] == ' ') ++i;
  return line.substr(i);
}

// every enumerator up to the last one (task E: the scan stopped at Quit, so bios_recheck and set_volume were unknown);
// the kinds are contiguous and to_string answers "?" past the last
std::optional<UiActionKind> action_by_name(const std::string& n) {
  for (int k = 0; k <= 0xFFFF; ++k) {
    const char* name = to_string(UiActionKind(k));
    if (name[0] == '?') break;
    if (n == name) return UiActionKind(k);
  }
  return std::nullopt;
}

const char* ok_mark_name(OkMark m) {
  return m == OkMark::Pressed ? "pressed" : (m == OkMark::Waiting ? "waiting" : "none");
}

const char* phase_name(session::SessionPhase p) {
  switch (p) {
    case session::SessionPhase::Booting: return "booting";
    case session::SessionPhase::InGame: return "in_game";
    case session::SessionPhase::Ended: return "ended";
    case session::SessionPhase::Crashed: return "crashed";
  }
  return "?";
}

const char* fs_name(FullscreenMode m) {
  return m == FullscreenMode::Borderless ? "borderless" : (m == FullscreenMode::Exclusive ? "exclusive" : "off");
}

}  // namespace

DesktopApp::DesktopApp() = default;
DesktopApp::~DesktopApp() { shutdown(); }

void DesktopApp::host_event(const std::string& name, const std::string& detail_json) {
  HostEvent e{++event_seq_, app::wall_unix_s(), name, detail_json};
  if (status_path_) app::append_line(*status_path_, app::auto_event_line(app::AutoEvent{e.t, e.event, e.detail_json}));
  if (!opt_.quiet) std::fprintf(stderr, "[host] event %s %s\n", name.c_str(), detail_json.c_str());
  events_.push_back(std::move(e));
  if (events_.size() > 4000) events_.pop_front();
}

void DesktopApp::collect_app_events() {
  if (!app_) return;
  for (auto& e : app_->take_events()) {   // already written to BLT2_AUTO_STATUS by the app
    events_.push_back(HostEvent{++event_seq_, e.t, e.event, e.detail_json});
    if (events_.size() > 4000) events_.pop_front();
  }
}

bool DesktopApp::init(const HostOptions& o, std::string* error) {
  opt_ = o;
  // [3.7 T-DPAD] tests: BLT2_TOUCH=1 makes this desktop host a touch one (HostOptions::touch_for_tests: the virtual pad, the finger router,
  // the haptic counter) for desk runs driven by the automation verb `input finger` (tools/t_dpad_desk_gate.py). Nothing else reads it.
  if (const char* t = std::getenv("BLT2_TOUCH"); t != nullptr && std::strcmp(t, "1") == 0) opt_.touch_for_tests = true;
  if (!sdl_.open(o.window, error)) return false;

  platform_ = std::make_unique<DesktopPlatform>([this](const std::string& kind, const std::string& target) {
    host_event("external", "{\"kind\":" + quote(kind) + ",\"target\":" + quote(target) + "}");
  });
  lobby_client_ = app::make_tcp_lobby_client();
  lobby_ = app::make_lobby_service(*lobby_client_, *platform_);
  lan_ = app::make_lan_discovery(*lobby_client_, *platform_);
  relay_ = app::make_relay_child();
  app::AppServices svc;
  svc.platform = platform_.get();
  svc.lobby_client = lobby_client_.get();
  svc.lobby = lobby_.get();
  svc.lan = lan_.get();
  svc.relay = relay_.get();
  app::AppConfig cfg = o.app;
  cfg.os = platform_->os();
  if (!cfg.env) {
    cfg.env = [](const std::string& k) -> std::optional<std::string> {
      const char* v = std::getenv(k.c_str());
      if (v == nullptr) return std::nullopt;
      return std::string(v);
    };
  }
  status_path_ = app::AutoConfig::from_env(cfg.env).status_path;
  cfg.voice_available = voice_.init(o.quiet, o.debug_port > 0);   // [v3-voice] desktop: the engine exists unless BLT2_VOICE=0
  app_ = std::make_unique<app::AppMachine>(cfg, svc);
  // [3.6 A-019 MAC-OPEN-GUNLUK] a copy of stderr in <data folder>/logs/app20.log however the app was started (Finder, `open`, the Dock);
  // the original stderr still gets every byte (app_log.h). The machine's own folder: "Octoblast TEST" for the TEST channel.
  if (cfg.os == app::Os::MacOs || cfg.os == app::Os::Windows) {
    const std::string log_dir = AppLog::dir_for(app_->data_dirs().logs, app_->data_dirs().root);
    if (AppLog::start(log_dir)) {
      std::fprintf(stderr, "[blt2] log file: %s (previous run: app20.prev.log)\n", AppLog::path().c_str());
    }
  }
  filter_init();   // [v3-upscale] a saved (or test-forced) display filter opens the GL present mode now, before the backends

  ui::InitInfo info;
  info.assets_dir = o.assets_dir;
  info.dpi_scale = sdl_.dpi();
  info.platform = app_->snapshot().platform;
  // [PAD-NIN] the SDL2 backend feeds the pad here: the default layout is Nintendo by position (east confirms, south goes back)
  info.pad_face_swap = info.platform.kind != PlatformKind::Switch && info.platform.kind != PlatformKind::Ps4;
  std::string uerr;
  if (!ui::init(info, &uerr)) std::fprintf(stderr, "[host] ui::init: %s (continuing with defaults)\n", uerr.c_str());
  ui_ready_ = true;
  if (!sdl_.init_imgui_backends()) {
    *error = "ImGui SDL backends failed";
    return false;
  }
  // settings applied at start: fullscreen as saved
  const UiFrameInput first = app_->snapshot();
  if (first.settings.fullscreen != FullscreenMode::Off && !o.window.headless) sdl_.set_fullscreen(first.settings.fullscreen);
  sdl_.update_metrics();
  if (o.prewarm_boards) {
    UiFrameInput base = first;
    base.window = sdl_.ui_window();
    const double t0 = platform_->now_s();
    ui::prewarm(&base, true);
    host_event("ui_prewarm", "{\"ms\":" + std::to_string((platform_->now_s() - t0) * 1000.0) + ",\"boards\":true}");
  }
  if (o.debug_port > 0) {
    std::string perr;
    if (!port_.start(o.debug_port, &perr)) {
      *error = perr;
      return false;
    }
  }
  // [v22-polish-2] F-1: a key-scripted test run (BLT2_KEY_SCRIPT, the session's frame-keyed P1 input) takes no input from
  // this machine's keyboard or pads, so a background test window never follows the owner's pad through its menus
  if (const char* ks = std::getenv("BLT2_KEY_SCRIPT"); ks != nullptr && *ks != '\0') {
    test_input_only_ = true;
    const std::vector<SDL_GameController*> none;
    sdl_.set_gamepad_nav(1, &none);   // Manual before the first backend frame: ImGui never opens a physical pad
    std::fprintf(stderr, "[host] BLT2_KEY_SCRIPT set: this machine's keyboard and controllers are ignored (test run)\n");
    host_event("owner_input_off", "{}");
  }
  // pads already plugged in (later ones arrive as SDL_CONTROLLERDEVICEADDED)
  for (int i = 0; i < SDL_NumJoysticks(); ++i) {
    if (SDL_IsGameController(i)) open_pad(i);
  }
  host_event("host_start", "{\"fb\":[" + std::to_string(sdl_.fb_w()) + "," + std::to_string(sdl_.fb_h()) +
                               "],\"dpi\":" + std::to_string(sdl_.dpi()) + ",\"port\":" + std::to_string(port_.port()) + "}");
  sfx_init(o);   // [B1]
  running_ = true;
  last_t_ = platform_->now_s();
  return true;
}

// ───────────────────────────────────────────── [B1] menu sounds ─────────────────────────────────────────────
// ui::draw raises Focus / Confirm / Back (ui.h take_menu_sfx); they are played after the frame's actions are applied, so a
// click on "Menü sesleri" or on a candidate set already sees the new choice. The mixer (sfx/menu_sfx.h) sits in the game's
// audio callback while a session runs and in this host's own small device otherwise; the gain is the game volume ("Ses" off
// = silence). No device is opened in a headless or automated run (debug port, BLT2_AUTO_*, BLT2_KEY_SCRIPT) unless
// BLT2_MENU_SFX=1, and BLT2_AUDIO_MUTE=1 mutes the sounds as it mutes the game; the events are counted either way (`state`).
void DesktopApp::sfx_init(const HostOptions& o) {
  const char* mute = std::getenv("BLT2_AUDIO_MUTE");
  sfx_muted_ = mute != nullptr && *mute == '1';
  const auto set = [](const char* k) { const char* v = std::getenv(k); return v != nullptr && *v != '\0'; };
  const bool automated = o.debug_port > 0 || set("BLT2_AUTO_CMD") || set("BLT2_AUTO_STATUS") || set("BLT2_KEY_SCRIPT");
  const char* force = std::getenv("BLT2_MENU_SFX");
  const bool forced = force != nullptr && *force == '1';
  if (sfx_muted_ || o.window.headless || (automated && !forced)) return;
  sfx_want_ = true;
  if (!sfx_dev_.open(&sfx::g_menu_sfx()))
    std::fprintf(stderr, "[host] menu sounds: no output device (%s); trying again every few seconds\n", SDL_GetError());
}

// [AND-FIX1] AND-SES: SDL's two Android audio backends (AAudio, OpenSL ES) both set OnlyHasDefaultOutputDevice, so the SDL core
// (SDL_audio.c, SDL_OpenAudioDevice) refuses a second output device with "Audio device already open". The menu sounds' own
// device (opened at start) held the only slot, so the session's game audio never opened (frame-timer pacing, audio none) while
// the menu sounds kept playing. Fix, on Android only (desktop and the Switch keep what they do: desktop has several devices,
// the Switch closes its own in main_switch.cpp): the host thread closes the menu sounds' device before it creates a session
// and lets the retry open it again once the session is gone. Both steps are on the host (main) thread, in order, around the
// session's create and destroy, so they cannot race. During a match the game's callback carries the menu sounds (Sink::Game).
void DesktopApp::sfx_release_for_session() {
#if defined(__ANDROID__)
  if (sfx_dev_.is_open()) {
    sfx_dev_.close();
    std::fprintf(stderr, "[host] menu sounds: the output device is released for the session (one device at a time on Android)\n");
  }
#endif
}

void DesktopApp::sfx_after_session() {
#if defined(__ANDROID__)
  if (sfx_want_) {   // the retry in sfx_play opens it on the next frame (no session any more)
    sfx_retry_at_ = 0;
    sfx_retry_s_ = 2;
  }
#endif
}

// [mac-ses] a missing or changed output device: see host_loop.h. Never while a session runs (its callback carries the sounds).
void DesktopApp::sfx_retry(double now_s) {
  if (!sfx_want_ || sfx_dev_.is_open() || session_ || now_s < sfx_retry_at_) return;
  if (!SDL_WasInit(SDL_INIT_AUDIO) && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
    sfx_retry_s_ = std::min(sfx_retry_s_ * 2, 30);
    sfx_retry_at_ = now_s + sfx_retry_s_;
    return;
  }
  if (sfx_dev_.open(&sfx::g_menu_sfx())) {
    sfx_retry_s_ = 2;
    std::fprintf(stderr, "[host] menu sounds: an output device is there now\n");
    return;
  }
  sfx_retry_s_ = std::min(sfx_retry_s_ * 2, 30);
  sfx_retry_at_ = now_s + sfx_retry_s_;
}

// [mac-ses] AIR1-1 (V35 MAC-SES): with the display asleep (or locked, the window covered or on another Space) the layer's
// drawable never comes back and the main thread stood in nextDrawable: no events, no quit, a lockstep room waiting for this
// station. Nobody sees the picture then, so it is not presented (the window presence probe, window_presence.h, covers the display
// asleep through the window's occlusion state); the UI, the session and the voice gate run as before. A present that was slow
// anyway (a reason the probe does not know) puts a hold of 1 s on the next ones: one probe a second until one is quick again.
// [at1-8] AT1-8: a skipped present must not leave the frame's draws queued. SDL_Renderer batches every draw (the clear, the
// DS copies, ImGui's geometry) into one command list and one vertex array until SDL_RenderPresent flushes them; with the
// present skipped they grew for as long as the window was unseen, and the first flush after that (the next present, or an
// SDL_UpdateTexture of a texture in the queue) asked Metal for ONE vertex buffer of that size: past the device's
// maxBufferLength newBufferWithLength gives nil and SDL copies the vertices into [nil contents] (memmove to NULL, SIGSEGV).
// So frame() asks this once, before it draws, and draws nothing in a frame whose present is skipped.
bool DesktopApp::present_skip_now(double t) const {
  const bool unseen = !window_presence_.seen && (std::strcmp(window_presence_.why, "test") != 0 || opt_.test_unseen_skips_present);
  return unseen || t < present_hold_until_;
}

// [3.7 X-60HZ, X-60HZ2] after every present of a session: the display clock of session/xd_lock.h. Nothing in a room, a replay or while watching.
// No present waits for it. Returns how long after the present the picture is there (pace_presented's ready_s).
double DesktopApp::display_lock_frame(bool shown) {
  if (!session::xd::g_hub.wants_display()) return 0;
  // tests only: a made-up display of this rate, so that the digest gates have the lock in force without a window (tools/x_60hz/xd_dig.py)
  static const double test_hz = [] { const char* v = std::getenv("BLT2_XD_TEST_HZ"); return v != nullptr ? std::atof(v) : 0.0; }();
  if (test_hz > 0) {
    static long long told = 0;
    const long long now = static_cast<long long>(session::xd::now_s() * test_hz);
    for (told = std::max(told, now - 8); told < now;) session::xd::g_hub.refresh(double(++told) / test_hz);
    return 0;
  }
  DisplayClock::Frame f;
  f.window = sdl_.window();
  f.renderer = sdl_.gl_mode() || sdl_.vsync_effective() ? nullptr : sdl_.renderer();   // BLT2_SESSION_VSYNC=1: the present waits, no aim
  f.full = sdl_.fullscreen() != FullscreenMode::Off;
  f.shown = shown;
  if (sdl_.gl_mode()) f.gpu_s = std::max(0.0, double(sdl_.present_timing().gpu_ms)) / 1e3;
  return display_clock_.frame(f);
}

void DesktopApp::present_bounded(bool skip) {
  constexpr double kSlowPresentS = 0.6, kProbeEveryS = 1.0;   // CAMetalLayer waits 1 s for a drawable; a resize or a fullscreen change takes < 0.5 s
  const double t = platform_->now_s();
  if (skip) {   // [at1-8] present_skip_now(), asked by frame() before it drew
    ++presents_skipped_;
    if (!session_ && sdl_.vsync_effective()) std::this_thread::sleep_for(std::chrono::milliseconds(16));   // the loop is not paced by the swap now
    return;
  }
  if (opt_.test_present_delay_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(opt_.test_present_delay_ms));
  sdl_.present();
  const double took = platform_->now_s() - t;
  if (took > kSlowPresentS) {
    ++presents_slow_;
    present_hold_until_ = platform_->now_s() + kProbeEveryS;
    if (!opt_.quiet) std::fprintf(stderr, "[host] a present took %.0f ms (display asleep?): one probe a second until it is quick\n", took * 1000.0);
  }
}

void DesktopApp::sfx_play(const UiSfxEvent* ev, int n) {
  const uint32_t now = sfx::MenuSfx::now_ms();
  common::menu_sfx_feed(sfx::g_menu_sfx(), app_->settings(), sfx_muted_, ev, n, now);   // [3.6 UC-ANA-PROGRAM]
  sfx_dev_.tick(now);
  sfx_retry(platform_->now_s());   // [mac-ses]
}

std::string DesktopApp::sfx_json() const {
  const sfx::MenuSfx& m = sfx::g_menu_sfx();
  return "{\"enabled\":" + std::string(m.enabled() ? "true" : "false") + ",\"set\":" + std::to_string(m.set_index()) +
         ",\"gain_q15\":" + std::to_string(m.gain_q15()) + ",\"device\":" + (sfx_dev_.is_open() ? "true" : "false") +
         ",\"triggered\":" + std::to_string(m.triggered()) + ",\"refused\":" + std::to_string(m.refused()) +
         ",\"started\":" + std::to_string(m.started()) + "}";
}

// ───────────────────────────────────────────── input ─────────────────────────────────────────────

static PadWords pad_words_of(SDL_GameController* c) {   // [3.7 Q-KOL]
  const char* n = SDL_GameControllerName(c);
  return pad_words(int(SDL_GameControllerGetType(c)), SDL_GameControllerGetVendor(c), n != nullptr ? n : "");
}

void DesktopApp::open_pad(int device_index) {
  if (touch_pad_id_ >= 0 && SDL_JoystickGetDeviceInstanceID(device_index) == touch_pad_id_) return;   // [MUI-2] the touch controller's own pad: never a pad of the owner's (no Kontroller row, no nav, no pad count)
  if (test_input_only_ && !synthetic_pad(SDL_JoystickGetDeviceInstanceID(device_index))) return;   // F-1: an owner's pad
  SDL_GameController* c = SDL_GameControllerOpen(device_index);
  if (c == nullptr) return;
  const SDL_JoystickID id = SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(c));
  if (pads_.count(id)) {
    SDL_GameControllerClose(c);
    return;
  }
  pads_[id] = c;
  {   // [3.7 Q-KOL] H-474: a Nintendo pad on iOS by position too (input_kind.h); what the pad is and how it is mapped, for the log (no serial number)
    const SDL_JoystickGUID g = SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(c));
    const int vendor = SDL_GameControllerGetVendor(c), product = SDL_GameControllerGetProduct(c), type = int(SDL_GameControllerGetType(c));
    char* m = SDL_GameControllerMapping(c);
    if (const auto fixed = mfi_nintendo_by_position(m != nullptr ? m : "", vendor, product, g.data[14]); fixed && SDL_GameControllerAddMapping(fixed->c_str()) >= 0) {
      SDL_free(m);
      m = SDL_GameControllerMapping(c);
    }
    const PadWords w = pad_words_of(c);
    if (pads_.size() == 1) last_pad_ = w;   // the only pad: its words from the start (in a match no press picks them)
    std::fprintf(stderr, "[pad] connected: %s, type %d, %04x:%04x, driver %c, words ps %d family %d, mapping %s\n",
                 SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "?", type, unsigned(vendor), unsigned(product),
                 g.data[14] >= 0x20 && g.data[14] < 0x7f ? char(g.data[14]) : '-', int(w.ps), int(w.family), m != nullptr ? m : "none");
    SDL_free(m);
  }
  app::RawInput r;
  r.kind = app::RawInput::Kind::PadAdded;
  r.pad.id = id;
  r.pad.index = device_index;
  r.pad.name = SDL_GameControllerName(c) ? SDL_GameControllerName(c) : "Controller";
#if SDL_VERSION_ATLEAST(2, 24, 0)
  if (const char* p = SDL_GameControllerPath(c)) r.pad.path = p;
#endif
  char guid[64];
  SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(c)), guid, sizeof guid);
  r.pad.guid = guid;
  app_->on_raw_input(r);
  host_event("pad_added", "{\"id\":" + std::to_string(id) + ",\"name\":" + quote(r.pad.name) + "}");
}

void DesktopApp::close_pad(SDL_JoystickID id) {
  auto it = pads_.find(id);
  if (it == pads_.end()) return;
  SDL_GameControllerClose(it->second);
  pads_.erase(it);
  app::RawInput r;
  r.kind = app::RawInput::Kind::PadRemoved;
  r.pad.id = id;
  app_->on_raw_input(r);
  host_event("pad_removed", "{\"id\":" + std::to_string(id) + "}");
}

bool DesktopApp::synthetic_pad(SDL_JoystickID id) const {
  return std::find(vpads_.begin(), vpads_.end(), id) != vpads_.end() &&
         std::find(vpads_physical_.begin(), vpads_physical_.end(), id) == vpads_physical_.end();
}

std::vector<SDL_GameController*> DesktopApp::synthetic_pads() const {
  std::vector<SDL_GameController*> v;
  for (const auto& [id, c] : pads_) {
    if (synthetic_pad(id)) v.push_back(c);
  }
  return v;
}

// ───────────────────────────────────── [MUI-2] the touch controller ─────────────────────────────────────

bool DesktopApp::touch_pad_event(const SDL_Event& e) const {
  if (touch_pad_id_ < 0) return false;
  switch (e.type) {
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: return e.cbutton.which == touch_pad_id_;
    case SDL_CONTROLLERAXISMOTION: return e.caxis.which == touch_pad_id_;
    case SDL_CONTROLLERDEVICEADDED: return SDL_JoystickGetDeviceInstanceID(e.cdevice.which) == touch_pad_id_;
    case SDL_CONTROLLERDEVICEREMOVED:
    case SDL_CONTROLLERDEVICEREMAPPED: return e.cdevice.which == touch_pad_id_;
    default: return false;
  }
}

// Whether the touch controller is wanted now: a mobile platform, a session running (or about to), and the mode / pad rule of the UI
// (ui_pad_plays_p1_for: the one rule the drawing and the geometry use too).
bool DesktopApp::touch_wanted(bool session_will_run) const {
  if (!mobile_touch()) return false;
  if (!session_will_run && !(session_ && is_session_state(app_->state()))) return false;
  // [3.7 Q-TABLETKOL] the app says whether a connected pad is P1's (ruling 450)
  return !ui_pad_plays_p1_for(TouchMode(std::clamp(app_->settings().touch_mode, 0, 2)), int(pads_.size()), app_->touch_holds_p1(), last_in_.match.kind);
}

// [PARTY-MOB] SP-6 on the mobile path (the desktop is untouched: mobile_touch() is false there). While touch is player 1 in a
// local-players context (the Parti board, a room, a match and its Tab menu) a real pad is P2 or nobody: it never navigates the menus,
// never opens the Tab menu (the Select hold) and never closes it. Under "Otomatik" a connected pad IS P1 (the touch controller is gone;
// ruling 450: on a tablet too, unless every pad is a guest's or the player chose touch) and drives everything as before; other screens (Ana ekran, Ayarlar ...) keep their pad navigation.
bool DesktopApp::mobile_p1_is_touch() const {
  if (!mobile_touch() || pads_.empty()) return false;
  const AppState st = app_->state();
  MatchKind kind = last_in_.match.kind;
  if (st == AppState::Party) kind = MatchKind::Party;
  else if (!is_session_state(st) && st != AppState::Room) return false;
  return !ui_pad_plays_p1_for(TouchMode(std::clamp(app_->settings().touch_mode, 0, 2)), int(pads_.size()), app_->touch_holds_p1(), kind);
}

void DesktopApp::touch_pad_detach() {
  if (touch_pad_id_ < 0) return;
  TouchEffects fx;
  touch_.release_all(&fx);
  touch_apply(fx);
  const SDL_JoystickID id = touch_pad_id_;
  touch_pad_id_ = -1;
#if SDL_VERSION_ATLEAST(2, 24, 0)
  if (touch_gc_ != nullptr) {
    SDL_GameControllerClose(touch_gc_);
    touch_gc_ = nullptr;
    touch_joy_ = nullptr;
  }
  for (int i = 0; i < SDL_NumJoysticks(); ++i) {
    if (SDL_JoystickGetDeviceInstanceID(i) == id) {
      SDL_JoystickDetachVirtual(i);
      break;
    }
  }
#endif
  // the session's single controller slot just lost the touch pad: a real pad that was connected meanwhile (and was ignored while the
  // touch pad held the slot) is offered to it again, queued after the removal
  if (session_ && is_session_state(app_->state())) {
    for (const auto& [pid, gc] : pads_) {
      (void)gc;
      for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        if (SDL_JoystickGetDeviceInstanceID(i) != pid) continue;
        SDL_Event add{};
        add.type = SDL_CONTROLLERDEVICEADDED;
        add.cdevice.which = i;
        SDL_PushEvent(&add);
        break;
      }
    }
  }
  host_event("touch_pad", "{\"attached\":false}");
}

void DesktopApp::touch_pad_sync(bool session_will_run) {
  const bool want = touch_wanted(session_will_run);
  if (!want) {
    touch_pad_detach();
    return;
  }
  if (touch_pad_id_ >= 0) return;
#if SDL_VERSION_ATLEAST(2, 24, 0)
  SDL_VirtualJoystickDesc d;
  SDL_zero(d);
  d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
  d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
  d.naxes = SDL_CONTROLLER_AXIS_MAX;
  d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
  d.axis_mask = (1u << SDL_CONTROLLER_AXIS_MAX) - 1u;
  d.button_mask = (1u << SDL_CONTROLLER_BUTTON_MAX) - 1u;
  d.name = kTouchPadDeviceName;   // [PARTY-MOB] one text with the app's P1 pad.match (session/sdl_io.h kTouchPadName is the same)
  const int idx = SDL_JoystickAttachVirtualEx(&d);
  if (idx < 0) {
    std::fprintf(stderr, "[host] touch controller: no virtual joystick: %s\n", SDL_GetError());
    return;
  }
  touch_pad_id_ = SDL_JoystickGetDeviceInstanceID(idx);
  touch_gc_ = SDL_GameControllerOpen(idx);   // SDL raises controller events only for a controller somebody has open
  touch_joy_ = touch_gc_ != nullptr ? SDL_GameControllerGetJoystick(touch_gc_) : nullptr;
  host_event("touch_pad", "{\"attached\":true,\"id\":" + std::to_string(touch_pad_id_) + "}");
  if (session_ && app_->touch_p1_map() != nullptr) {   // [3.7 Q-TABLETKOL] Hep açık chosen in a match with guests while P1's pad is there: the
    for (const auto& [id, gc] : pads_) {               // session lets go of it, so that P1 takes the touch pad (touch_pad_detach offers it again)
      (void)gc;
      if (id != app_->p1_match_pad_id()) continue;
      SDL_Event gone{};
      gone.type = SDL_CONTROLLERDEVICEREMOVED;
      gone.cdevice.which = id;
      session_->handle_sdl_event(gone);
    }
  }
#endif
}

void DesktopApp::touch_apply(const TouchEffects& fx) {
#if SDL_VERSION_ATLEAST(2, 24, 0)
  if (touch_joy_ != nullptr && !fx.buttons.empty()) {
    const app::PadBindings* const map = app_ ? app_->touch_p1_map() : nullptr;   // [3.7 Q-TABLETKOL] touch took P1 over from a pad: through that pad's map
    for (const TouchEffects::VButton& b : fx.buttons) {
      const int button = map != nullptr ? touch_through_map(*map, b.sdl_button) : b.sdl_button;
      if (button >= 0) SDL_JoystickSetVirtualButton(touch_joy_, button, b.down ? 1 : 0);
    }
    if (map != nullptr && map->movement == "lstick") {   // the D-pad does not walk in that map: the stick does
      const int d = touch_.stick_dirs();
      SDL_JoystickSetVirtualAxis(touch_joy_, SDL_CONTROLLER_AXIS_LEFTX, Sint16(((d & kStickRight) ? 32767 : 0) - ((d & kStickLeft) ? 32767 : 0)));
      SDL_JoystickSetVirtualAxis(touch_joy_, SDL_CONTROLLER_AXIS_LEFTY, Sint16(((d & kStickDown) ? 32767 : 0) - ((d & kStickUp) ? 32767 : 0)));
    }
    SDL_JoystickUpdate();   // the button events are queued now: the poll loop that is running hands them to the router in this same frame
  }
#endif
  if (session_)
    for (const SDL_Event& ev : fx.session) session_->handle_sdl_event(ev);
  if (fx.talk >= 0) voice_.set_touch_ptt(fx.talk == 1);
  if (fx.haptic && app_ && app_->settings().touch_haptic) touch_haptic_tick();
}

// [MUI-2] ruling 161: a tick on a touch button. SDL's Android haptic driver offers the device vibrator (VIBRATE is a normal
// permission, in the manifest since AND-OS: no prompt). Nothing happens where there is none.
void DesktopApp::touch_haptic_tick() {
#if !defined(__ANDROID__)
  if (opt_.touch_for_tests) ++haptic_ticks_;   // tests: a tick was asked for
#endif
#if defined(__ANDROID__)
  if (!haptic_tried_) {
    haptic_tried_ = true;
    if (SDL_InitSubSystem(SDL_INIT_HAPTIC) == 0) {
      const int n = SDL_NumHaptics();
      int pick = n > 0 ? 0 : -1;
      for (int i = 0; i < n; ++i) {
        const char* nm = SDL_HapticName(i);
        if (nm != nullptr && std::strstr(nm, "VIBRATOR") != nullptr) pick = i;
      }
      if (pick >= 0) haptic_ = SDL_HapticOpen(pick);
      if (haptic_ != nullptr && SDL_HapticRumbleInit(haptic_) != 0) {
        SDL_HapticClose(haptic_);
        haptic_ = nullptr;
      }
      std::fprintf(stderr, "[host] touch haptics: %d device(s), %s\n", n, haptic_ != nullptr ? "vibrator opened" : "none usable");
    }
  }
  if (haptic_ != nullptr) {
    ++haptic_ticks_;
    SDL_HapticRumblePlay(haptic_, 0.5f, 22);
  }
#else
  if (auto tick = g_touch_tick.load(std::memory_order_relaxed)) {   // [3.7 Q-IOS3] iOS
    ++haptic_ticks_;
    tick();
  }
#endif
}

std::string DesktopApp::touch_json() const {
  static const char* kNames[] = {"bomb", "stop", "talk", "Y", "R", "L"};
  const TouchLayout& L = touch_.layout();
  const UiRect& ds = touch_.ds();
  const TouchPadInput::LastFinger& lf = touch_.last_finger();
  char b[256];
  std::string o = "{\"ok\":true,\"mobile\":" + std::string(mobile_touch() ? "true" : "false") + ",\"attached\":" + (touch_pad_id_ >= 0 ? "true" : "false") +
                  ",\"controller\":" + (touch_.controller_on() ? "true" : "false");
  std::snprintf(b, sizeof b, ",\"fb\":[%d,%d],\"ds\":[%d,%d,%d,%d],\"px_per_pt\":%.4f,\"k\":%.4f", sdl_.fb_w(), sdl_.fb_h(), ds.x, ds.y, ds.w, ds.h,
                double(L.px), double(L.k));
  o += b;
  std::snprintf(b, sizeof b, ",\"stick\":[%.1f,%.1f,%.1f,%.1f]", double(L.stick.cx), double(L.stick.cy), double(L.stick.r), double(L.reach));
  o += b;
  for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
    std::snprintf(b, sizeof b, ",\"%s\":[%.1f,%.1f,%.1f,%d]", kNames[i], double(L.btn[i].cx), double(L.btn[i].cy), double(L.btn[i].r), L.btn[i].shown ? 1 : 0);
    o += b;
  }
  std::snprintf(b, sizeof b, ",\"mask\":%u,\"dirs\":%u,\"fingers\":%d,\"stick_held\":%s,\"events\":%llu,\"haptic_ticks\":%llu,\"pads\":%zu,\"kb_inset\":%d",
                unsigned(touch_.buttons_down_mask()), unsigned(touch_.stick_dirs()), touch_.fingers(), touch_.stick_held() ? "true" : "false",
                (unsigned long long)touch_events_, (unsigned long long)haptic_ticks_, pads_.size(), g_keyboard_inset_px.load());
  o += b;
  std::snprintf(b, sizeof b, ",\"floating\":%s,\"pivot\":[%.1f,%.1f]", touch_.floating() ? "true" : "false", double(touch_.pivot_x()),
                double(touch_.pivot_y()));   // [3.7 T-DPAD]
  o += b;
  {   // [3.7 Q-CUBUK] the floating ring: its radius in pixels, points and millimetres, where it is (ring), the knob's place on the glass, the centre the
      // directions are measured from (other than the ring's only where that is stopped at an edge or a button), the start place, the movement area
    const TouchFloatStick& f = touch_.float_stick();
    const bool held = touch_.floating() && touch_.stick_held();
    const float rx = touch_.pivot_x(), ry = touch_.pivot_y();
    std::snprintf(b, sizeof b, ",\"float\":{\"r_px\":%.2f,\"r_pt\":%.2f,\"r_mm\":%.2f,\"px_per_mm\":%.3f,\"placed\":%s,\"ring\":[%.2f,%.2f],\"knob\":[%.2f,%.2f]", double(L.fr),
                  double(L.fr / L.px), double(L.fr / L.mm), double(L.mm), touch_.float_placed() ? "true" : "false", double(rx), double(ry),
                  double(held ? rx + touch_.knob_x() * L.fr : rx), double(held ? ry + touch_.knob_y() * L.fr : ry));
    o += b;
    std::snprintf(b, sizeof b, ",\"centre\":[%.2f,%.2f],\"home\":[%.1f,%.1f],\"area\":[%d,%d,%d,%d],\"tune\":", double(held ? f.wx : rx), double(held ? f.wy : ry), double(L.fhx),
                  double(L.fhy), L.fzone.x, L.fzone.y, L.fzone.w, L.fzone.h);
    o += b + touch_tune_json() + "}";
  }
  std::snprintf(b, sizeof b, ",\"last\":[%d,%.1f,%.1f,%llu]}", lf.type, double(lf.x), double(lf.y), (unsigned long long)lf.count);
  return o + b;
}

// the geometry of this frame for the touch router (from the last drawn frame: the same numbers the UI drew with)
void DesktopApp::touch_frame() {
  const bool mobile = mobile_touch();
  TouchEffects fx;
  if (!mobile) {
    touch_.set_frame(TouchLayout{}, UiRect{}, 0, 0, false, false, &fx);
    touch_apply(fx);
    return;
  }
  const int fbw = sdl_.fb_w(), fbh = sdl_.fb_h();
  const UiMobileGeom g = mobile_match_geom(fbw, fbh, ui_dpi(sdl_.ui_window()), ui_pad_plays_p1(last_in_));
  const TouchLayout lay = touch_layout(g, last_in_.voice.available);
  const bool active = session_ && current_route_mode() == RouteMode::Match;
  touch_.set_floating(app_ && app_->settings().touch_dpad == 1, &fx);   // [3.7 T-DPAD] "Yön tuşu: Serbest"
  touch_.set_frame(lay, sdl_.ds_rect(), fbw, fbh, touch_pad_id_ >= 0, active, &fx);
  touch_apply(fx);
}

bool DesktopApp::from_owner_device(const SDL_Event& e) const {
  switch (e.type) {
    case SDL_KEYDOWN:
    case SDL_KEYUP: return e.key.padding2 != kSyntheticTag;
    case SDL_TEXTINPUT:
    case SDL_TEXTEDITING: return true;   // only a real keyboard types text (the `input` verb sends key events)
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: return e.cbutton.padding1 != kSyntheticTag && !synthetic_pad(e.cbutton.which);
    case SDL_CONTROLLERAXISMOTION: return !synthetic_pad(e.caxis.which);
    case SDL_CONTROLLERDEVICEADDED: return !synthetic_pad(SDL_JoystickGetDeviceInstanceID(e.cdevice.which));
    case SDL_CONTROLLERDEVICEREMOVED: return pads_.count(e.cdevice.which) == 0;   // one the host never opened
    case SDL_CONTROLLERDEVICEREMAPPED: return !synthetic_pad(e.cdevice.which);
    case SDL_CONTROLLERTOUCHPADDOWN:
    case SDL_CONTROLLERTOUCHPADMOTION:
    case SDL_CONTROLLERTOUCHPADUP: return !synthetic_pad(e.ctouchpad.which);
    case SDL_CONTROLLERSENSORUPDATE: return !synthetic_pad(e.csensor.which);
    case SDL_JOYAXISMOTION: return !synthetic_pad(e.jaxis.which);
    case SDL_JOYBALLMOTION: return !synthetic_pad(e.jball.which);
    case SDL_JOYHATMOTION: return !synthetic_pad(e.jhat.which);
    case SDL_JOYBUTTONDOWN:
    case SDL_JOYBUTTONUP: return !synthetic_pad(e.jbutton.which);
    case SDL_JOYDEVICEADDED: return !synthetic_pad(SDL_JoystickGetDeviceInstanceID(e.jdevice.which));
    default: return false;   // window, mouse (the session ignores the mouse touch in such a run), quit, ...
  }
}

app::RawInput DesktopApp::raw_of(const SDL_Event& e) const {
  app::RawInput r;
  if (e.type == SDL_KEYDOWN) {
    r.kind = app::RawInput::Kind::KeyDown;
    r.key_name = SDL_GetScancodeName(e.key.keysym.scancode);
  } else if (e.type == SDL_CONTROLLERBUTTONDOWN) {
    r.kind = app::RawInput::Kind::PadButtonDown;
    const char* n = SDL_GameControllerGetStringForButton(SDL_GameControllerButton(e.cbutton.button));
    r.button_name = n ? n : "";
    // [3.7 Q-KOL] a guest's name sheet reads "a" = confirm, "b" = cancel (app_state.cpp guest_entry_pad); the right button confirms and the bottom one goes
    // back here too, so while the sheet is open the two names trade places, as in the PS4's host (ruling 268)
    if (last_in_.guest_entry.open && (r.button_name == "a" || r.button_name == "b")) r.button_name = r.button_name == "a" ? "b" : "a";
    r.pad.id = e.cbutton.which;
    auto it = pads_.find(e.cbutton.which);
    if (it != pads_.end() && SDL_GameControllerName(it->second)) r.pad.name = SDL_GameControllerName(it->second);
    else r.pad.name = "Controller";
  }
  return r;
}

void DesktopApp::handle_action(HostAction a) {
  switch (a) {
    case HostAction::None: break;
    case HostAction::OpenMenu: app_->apply(make_action(UiActionKind::MenuOpen)); break;
    case HostAction::ToggleFullscreen: app_->apply(make_action(UiActionKind::ToggleFullscreen)); break;
    case HostAction::Quit: app_->apply(make_action(UiActionKind::Quit)); break;
    case HostAction::OpenMatrix: matris_pulse_ = true; break;   // [KUCUK-2] build_input hands it to the UI for one frame
    case HostAction::SonanHide: sonan_hide_pulse_ = true; break;   // [3.6 DAR-2] the same, for the Son An board's hide / show key
  }
}

void DesktopApp::poll_input(double now) {
  {   // [KUCUK-2, ruling 239] "Patlatma skorları": L3 and the key, unless the player bound them (app/matris_keys.h)
    const app::MatrisShortcut ms = app::matris_shortcut(app_->settings());
    router_.set_matris(ms.pad, ms.key.empty() ? SDL_SCANCODE_UNKNOWN : SDL_SCANCODE_K);
    // [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show key and button (app/sonan_keys.h)
    const app::SonanHideShortcut sh = app::sonan_hide_shortcut(app_->settings());
    const SDL_Scancode sk = sh.key.empty() ? SDL_SCANCODE_UNKNOWN : SDL_GetScancodeFromName(sh.key.c_str());
    const SDL_GameControllerButton sb = sh.pad.empty() ? SDL_CONTROLLER_BUTTON_INVALID : SDL_GameControllerGetButtonFromString(sh.pad.c_str());
    router_.set_sonan_hide(sb, sk);
  }
  // synthetic events of the `input` verb whose time has come
  for (auto it = delayed_.begin(); it != delayed_.end();) {
    if (it->at_frame <= frame_) {
      SDL_PushEvent(&it->e);
      it = delayed_.erase(it);
    } else {
      ++it;
    }
  }
  touch_frame();   // [MUI-2] this frame's geometry (releases what a change cancels)
  {   // [3.5 SONAN-DAR REV-DAR-A] the narrow Son An board (last draw) is the UI's: no click or finger on it becomes a stylus tap
    const ui::SonanInputShield ss = ui::sonan_input_shield();
    InputShield sh;
    sh.n = ss.n;
    for (int i = 0; i < 2; ++i)
      for (int k = 0; k < 4; ++k) sh.r[i][k] = ss.r[i][k];
    router_.set_shield(sh);
    touch_.set_shield(sh);
  }
  SDL_Event e;
  // [MUI-2] SDL quirk (2.32): the first SDL_PollEvent after an explicit SDL_JoystickUpdate answers "no event" although the virtual
  // pad's button events are queued; the next call returns them. A touch press that changed the virtual pad therefore grants the
  // drain two more empty polls, so the press reaches the game in THIS frame, like a keyboard press (docs/v35/MUI-2.md).
  int touch_grace = touch_pad_id_ >= 0 ? 2 : 0;   // (touch_frame above may have let go of buttons: those events too)
  for (;;) {
    if (!SDL_PollEvent(&e)) {
      if (touch_grace-- > 0) continue;
      break;
    }
    if (e.type == SDL_DROPFILE) {   // [v3-pub] a file dropped on the window: the Kurulum sorts it by content
      if (e.drop.file != nullptr) {
        const std::string path = e.drop.file;
        SDL_free(e.drop.file);
        host_event("drop", "{\"path\":" + quote(path) + "}");
        app_->on_files({path}, -1);
      }
      continue;
    }
    if (test_input_only_ && from_owner_device(e) && !touch_pad_event(e)) {   // [v22-polish-2] F-1: nobody sees the owner's keyboard / pads
      ++owner_input_dropped_;
      continue;
    }
#if defined(__ANDROID__) || defined(_WIN32) || BLT2_GL_SAME_WINDOW
    // [AND-3] the GL context was lost in the background: textures again. [at1-8] Windows too: SDL's Direct3D renderers send
    // this when the device was lost (a driver reset, a lock screen / display change while the window was unseen) and every
    // texture is gone. SDL_RENDER_TARGETS_RESET needs nothing here: the host keeps no target textures. (Metal sends neither.)
    if (e.type == SDL_RENDER_DEVICE_RESET) {
      std::string rerr;
      const bool ok = sdl_.reset_renderer(&rerr);
      host_event("render_reset", std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"error\":" + quote(rerr) + "}");
      if (!ok) std::fprintf(stderr, "[host] renderer reset failed: %s\n", rerr.c_str());
      continue;
    }
#endif
#if defined(__ANDROID__)
    // [3.7 Y-MOBIL] ANDROID-FIZIKSEL-KLAVYE (H-408): a hardware keyboard's key (never the on-screen keyboard's, the back or the volume keys):
    // from now on this run shows the keyboard page and the keyboard words (UiPlatform::has_keyboard, build_input)
    if (e.type == SDL_KEYDOWN && !hw_keyboard_ && hardware_keyboard_key(int(e.key.keysym.scancode), g_keyboard_inset_px.load(std::memory_order_relaxed) > 0)) {
      hw_keyboard_ = true;
      host_event("hw_keyboard", "{}");
    }
    if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && e.key.keysym.scancode == SDL_SCANCODE_AC_BACK) {
      // [AND-3] ruling s51: Android's back never closes the app. In a match it is Tab (the menu), elsewhere Esc (back; on
      // Ana ekran the quit card asks first)
      const bool tab = current_route_mode() == RouteMode::Match;
      e.key.keysym.scancode = tab ? SDL_SCANCODE_TAB : SDL_SCANCODE_ESCAPE;
      e.key.keysym.sym = tab ? SDLK_TAB : SDLK_ESCAPE;
    }
#endif
    sdl_.scale_mouse_event(e);
    {   // [MUI-2] fingers: the controller, the DS touch screen, or the UI (the synthetic mouse of the first finger is swallowed where the
        // controller or the picture owns it); a lost focus lets go of everything
      TouchEffects tfx;
      if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST || e.window.event == SDL_WINDOWEVENT_MINIMIZED)) touch_.release_all(&tfx);
      const bool consumed = touch_.handle(e, &tfx);
      touch_apply(tfx);
      if (!tfx.buttons.empty()) touch_grace = 2;
      if (e.type == SDL_FINGERDOWN || e.type == SDL_FINGERUP || e.type == SDL_FINGERMOTION) ++touch_events_;
      if (consumed) continue;
    }
    const RouteMode mode = current_route_mode();   // [v22-s1] re-read per event: a B may just have raised the guard card
    if (e.type == SDL_CONTROLLERDEVICEADDED) open_pad(e.cdevice.which);
    // [mac-ses] the default output changed: a device that came is tried at once, the menu sounds' own one that left is closed
    if (e.type == SDL_AUDIODEVICEADDED && e.adevice.iscapture == 0) sfx_retry_at_ = 0;
    if (e.type == SDL_AUDIODEVICEREMOVED && e.adevice.iscapture == 0 && sfx_dev_.is_open() && e.adevice.which == uint32_t(sfx_dev_.id())) {
      sfx_dev_.close();
      sfx_retry_at_ = 0;
      sfx_retry_s_ = 2;
    }
    const Route r = router_.route(e, mode, sdl_.ds_rect(), now);
    if (r.to_imgui) ImGui_ImplSDL2_ProcessEvent(&e);
    // [v3-voice2] ruling 75: a trigger taken by the "Hep açık" gesture (both triggers held) does not reach the game
    if (r.to_session && session_ && !voice_.swallow_trigger(e)) pad_to_session(r.session_event);
    else if (!r.to_session && session_ && p1_map_.trigger_up(e)) pad_to_session(e);   // [3.7 T-CILASON 1] let go while the menu is open
    if (r.to_app_raw && (e.type == SDL_KEYDOWN || e.type == SDL_CONTROLLERBUTTONDOWN)) app_->on_raw_input(raw_of(e));
    // [v3-voice] the push-to-talk binding also takes a trigger (an axis, not a button, in SDL)
    if (e.type == SDL_CONTROLLERAXISMOTION && last_in_.voice.binding_pad && e.caxis.value > 16384 &&
        (e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT || e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) {
      app::RawInput ri;
      ri.kind = app::RawInput::Kind::PadButtonDown;
      ri.button_name = e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? "lefttrigger" : "righttrigger";
      ri.pad.id = e.caxis.which;
      app_->on_raw_input(ri);
    }
    if (e.type == SDL_CONTROLLERDEVICEREMOVED) close_pad(e.cdevice.which);
    switch (e.type) {
      case SDL_KEYDOWN: last_device_ = InputDevice::Keyboard; break;
      case SDL_MOUSEBUTTONDOWN:
      case SDL_MOUSEMOTION: last_device_ = InputDevice::Mouse; break;
      case SDL_CONTROLLERBUTTONDOWN:
        last_device_ = touch_pad_event(e) ? InputDevice::Touch : InputDevice::Pad;   // [MUI-2]
        // [3.7 Y-MOBIL] PS-SIMGE-MASAUSTU (H-407): a DualShock / DualSense gets its own glyphs; [3.7 Y-CILA] Y-MOB-1: the pad driving the
        // UI, so in a match a player's game buttons do not pick them (input_kind.h pad_press_drives_ui)
        if (last_device_ == InputDevice::Pad &&
            pad_press_drives_ui(mode == RouteMode::Match, r.to_session, e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK)) {
          SDL_GameController* gc = SDL_GameControllerFromInstanceID(e.cbutton.which);
          last_pad_ = gc != nullptr ? pad_words_of(gc) : PadWords{};
        }
        break;
      default: break;
    }
    if (r.action != HostAction::None) {
      host_event("host_key", std::string("{\"action\":") +
                                 (r.action == HostAction::OpenMenu ? "\"menu\"" : r.action == HostAction::Quit ? "\"quit\"" : r.action == HostAction::OpenMatrix ? "\"matris\"" : r.action == HostAction::SonanHide ? "\"sonan_hide\"" : "\"fullscreen\"") + "}");
      handle_action(r.action);
    }
  }
  bool fire = false;
  chord_progress_ = router_.update_chord(current_route_mode(), now, &fire);
  if (mobile_p1_is_touch()) {   // [PARTY-MOB] SP-6: a pad that is not P1 does not open the Tab menu
    fire = false;
    chord_progress_ = 0.0f;
  }
  if (fire) {
    host_event("menu_chord", "{}");
    handle_action(HostAction::OpenMenu);
  }
  // ImGui's own pad navigation per mode: first pad on the boards (the others join on Parti), none while the game or
  // a rebinding owns the pads, every pad in the Tab menu
  const RouteMode m = current_route_mode();
  int nav = m == RouteMode::Match || m == RouteMode::Listening ? 0 : (m == RouteMode::MatchMenu ? 2 : 1);
  if (mobile_p1_is_touch()) nav = 0;   // [PARTY-MOB] SP-6: touch drives the menus; the pads are P2.. (the Parti board's join press is not navigation)
  const auto p1 = nav == 1 && mobile_touch() ? pads_.find(app_->p1_pad_id()) : pads_.end();
  if (p1 != pads_.end() && p1 != pads_.begin()) {   // [3.7 Q-TABLETKOL] the first pad is a guest's: P1's drives the boards
    const std::vector<SDL_GameController*> only{p1->second};
    sdl_.set_gamepad_nav(nav, &only);
  } else if (test_input_only_) {
    const std::vector<SDL_GameController*> only = synthetic_pads();   // F-1: the test's virtual pads only (refreshed
    sdl_.set_gamepad_nav(nav, &only);                                  // here, after any close_pad of this poll)
  } else {
    sdl_.set_gamepad_nav(nav);
  }
}

bool DesktopApp::guard_asking() const {
  UiLeaveGuard g;
  return session_ && app_->state() == AppState::Match && session_->read_leave_guard(g);
}

RouteMode DesktopApp::current_route_mode() const {
  // [v22-replay] a replay routes like the Tab menu (keys and pads -> the bar; the game gets only releases)
  const bool replay = app_->state() == AppState::Match && last_in_.match.kind == MatchKind::Replay;
  return route_mode(app_->state(), last_in_.controls.listening.active, guard_asking() || replay);
}

// ───────────────────────────────────────────── session ─────────────────────────────────────────────

// [3.7 T-CILASON 1] one event for the running session: a real pad's buttons as player 1 chose them on Kontroller (host/common/p1_pad_map.h;
// sessions with an input config map their pads themselves), everything else as it is. The touch controller is never mapped.
void DesktopApp::pad_to_session(const SDL_Event& e) {
  if (!p1_map_.on() || touch_pad_event(e)) {
    session_->handle_sdl_event(e);
    return;
  }
  const auto& pads = app_->settings().pads.pads;
  p1_map_.pass(e, pads.empty() ? app::PadBindings{} : pads.front(), [this](const SDL_Event& o) { session_->handle_sdl_event(o); });
}

void DesktopApp::step_session() {
  if (!session_) return;
  if (!emu_thread_) common::start_gate().before_step(*session_);   // [3.7 X-GIRIS] (else on that thread: emu_thread.cpp)
  session_->step();
  if (hl_scan_) hl_scan_->step(*session_);   // [3.6 G-ONE-CIKAN] tools only
  common::drain_session_events(*session_, *app_, [this](const session::SessionEvent& ev) {
    std::string d = "{\"kind\":" + std::to_string(int(ev.kind)) + ",\"phase\":" + quote(phase_name(ev.phase)) +
                    ",\"reason\":" + std::to_string(ev.reason) + ",\"text\":" + quote(ev.text) + "}";
    host_event("session_event", d);
  });
}

void DesktopApp::start_session(const session::SessionConfig& cfg_in, const UiFrameInput& in) {
  if (session_) stop_session("restart");
  if (analysis_job_) stop_analysis("session");   // [3.7 P-ANALIZ] one emulator per process: the session wins (the app cancels first)
  sfx_release_for_session();   // [AND-FIX1] Android: one output device at a time, the session needs it
  session::SessionConfig cfg = cfg_in;
  if (opt_.window.headless) cfg.headless = true;
  if (measure_.on() && !measure_session(&cfg)) std::fprintf(stderr, "[filter-measure] the test's input scripts cannot be written\n");
  // pre-warm the session layer (overlay, Tab menu, Kontroller, in-match card) before the first match frame
  UiFrameInput base = in;
  base.window = sdl_.ui_window();
  const double t0 = platform_->now_s();
  ui::prewarm(&base, false);
  const double warm_ms = (platform_->now_s() - t0) * 1000.0;
  std::string err;
  if (mobile_touch() && !cfg.replay_source) {   // [MUI-2] before the session opens its controller: the touch pad is there to be taken
    last_in_.match.kind = in.match.kind;
    touch_pad_sync(true);
  }
  if (opt_.session_construct_for_tests) opt_.session_construct_for_tests();   // tests: a slow construct (RV2-P7)
  const EmuThreadChoice et = emu_thread_choice(cfg);   // [T2-17] BLT2_EMU_THREAD / the platform default
  filter_prepare_session(cfg, et.on);   // [3.7 Y-OYUNFILTRE] before the match: nothing of a display filter is built while it plays
  if (et.on) {
#if BLT2_SESSION_STUB
    const bool trust_session_rom = false;   // the stub has no ROM and always "knows" (as build_input below)
#else
    const bool trust_session_rom = true;
#endif
    std::unique_ptr<EmuThreadSession> t = EmuThreadSession::create(cfg, opt_.rom_known, trust_session_rom, &err);
    emu_thread_ = t.get();
    session_ = std::move(t);
  } else {
    session_ = session::EngineSession::create(cfg, &err);
  }
  if (!session_) {
    filter_no_rebuild_ = false;
    sfx_after_session();   // [AND-FIX1]
    host_event("session_failed", "{\"error\":" + quote(err) + "}");
    common::session_create_failed(*app_, err);
    return;
  }
  // the session paces itself; [MAC-60SLOW] BLT2_SESSION_VSYNC=1|0 (unset = kSessionVsyncDefault): with the emulation
  // thread (the pacer is that thread's) the swap may wait for the display
  constexpr bool kSessionVsyncDefault = false;
  const char* sv = std::getenv("BLT2_SESSION_VSYNC");
  const bool session_vsync = et.on && (sv == nullptr || *sv == '\0' ? kSessionVsyncDefault : std::strcmp(sv, "1") == 0);
  sdl_.set_vsync(session_vsync);
  if (session_vsync) std::fprintf(stderr, "[host] vsync on in the session (emulation thread)\n");
  p1_map_.begin(P1PadMap::wanted(cfg));   // [3.7 T-CILASON 1]
  common::apply_session_settings(*session_, *app_);   // sound, volumes, the late-data cushion in force
  common::pace_session_start(pace_, cfg.kind);   // [3.7 X-AKIS]
  hl_scan_ = HighlightScan::from_env(cfg);   // [3.6 G-ONE-CIKAN] nullptr unless BLT2_HIGHLIGHTS_DUMP (tools)
  host_event("session_created", "{\"kind\":" + std::to_string(int(cfg.kind)) + ",\"slot\":" + std::to_string(cfg.slot) +
                                    ",\"prewarm_ms\":" + std::to_string(warm_ms) + ",\"emu_thread\":" + (et.on ? "true" : "false") +
                                    ",\"emu_thread_why\":" + quote(et.why) + "}");
  std::fprintf(stderr, "[host] emulation thread %s (%s)\n", et.on ? "on" : "off", et.why.c_str());   // [T2-17] every session
}

// [h265] "Videoya çevir" (docs/v31/w1_H265.md). The job runs the replay on its own thread; a session of the host (a match, a
// played replay) cannot exist at the same time: the app cancels the job before it starts one (begin_session).
void DesktopApp::start_export(const app::VideoExportRequest& r) {
  if (export_job_) stop_export("restart");
  if (analysis_job_) stop_analysis("export");   // [3.7 P-CILA2] a stopping analysis (not waited for) is gone first: one emulator per process
  if (session_) {   // cannot happen (the app refuses): the emulator is taken
    host_event("video_export_refused", "{\"error\":\"a session is running\"}");
    app::VideoExportReport rep;
    rep.state = app::VideoExportReport::State::Failed;
    rep.path = r.out_path;
    rep.error = "a session is running";
    app_->on_video_export(rep);
    return;
  }
  export_bg_seq_ = ui::ui_app_background_seq().load();   // [3.7 Q-IOS4]
  export_hidden_ = false;
  export_phone_ = r.phone;
  export_job_ = std::make_unique<VideoExportJob>(r, nullptr, opt_.export_hooks);
  host_event("video_export_start", "{\"out\":" + quote(r.out_path) + ",\"total_ms\":" + std::to_string(r.total_ms) + ",\"scale\":" +
                                       std::to_string(r.scale) + ",\"filter\":" + std::to_string(int(r.filter)) + ",\"framed\":" +
                                       (r.framed ? "true" : "false") + ",\"phone\":" + (r.phone ? "true" : "false") +
                                       ",\"screen_stays_on\":" + (SDL_IsScreenSaverEnabled() == SDL_FALSE ? "true" : "false") + "}");   // [3.5 VIDEO-CERCEVE] [3.7 P-TELEFON]
}

void DesktopApp::stop_export(const char* why) {
  if (!export_job_) return;
  export_job_->cancel();   // joins: the session is destroyed before this returns
  poll_export();           // the final report (Cancelled, or Done/Failed if it had finished first)
  host_event("video_export_stop", std::string("{\"why\":") + quote(why) + "}");
}

void DesktopApp::poll_export() {
  if (!export_job_) return;
  app::VideoExportReport rep = export_job_->report();
  if (export_hidden_ && rep.state != app::VideoExportReport::State::Running && rep.state != app::VideoExportReport::State::Done) {
    rep.state = app::VideoExportReport::State::Cancelled;   // [3.7 Q-IOS4] stopped by the background, not by a fault: the app says so
    rep.hidden = true;
  }
  if (app_) app_->on_video_export(rep);
  if (rep.state == app::VideoExportReport::State::Running) return;
  host_event("video_export_end", std::string("{\"state\":") + quote(app::to_string(rep.state)) + ",\"frames\":" +
                                     std::to_string(rep.frames) + ",\"error\":" + quote(rep.error) + "}");
  export_job_.reset();
}

// [3.5 HIZ-KAPI] the device speed test (docs/v35/HIZ-KAPI.md): the job runs on its own thread like the video export; a session of the host
// cannot exist at the same time (the app refuses to start the test then, and cancels it before it starts a match).
void DesktopApp::start_speedtest(const app::SpeedRequest& r) {
  if (speed_job_) stop_speedtest("restart");
  if (analysis_job_) stop_analysis("speedtest");   // [3.7 P-CILA2] likewise
  if (session_ || export_job_) {   // cannot happen (the app refuses): the emulator is taken
    host_event("speedtest_refused", "{\"error\":\"the emulator is in use\"}");
    app::SpeedReport rep;
    rep.state = app::SpeedReport::State::Failed;
    rep.error = "the emulator is in use";
    app_->on_speedtest(rep);
    return;
  }
  speed_job_ = std::make_unique<SpeedTestJob>(r);
  host_event("speedtest_start", "{\"attempts\":" + std::to_string(r.attempts) + "}");
}

void DesktopApp::stop_speedtest(const char* why) {
  if (!speed_job_) return;
  speed_job_->cancel();   // joins: the session is destroyed before this returns
  poll_speedtest();       // the final report (Cancelled, or Done/Failed if it had finished first)
  host_event("speedtest_stop", std::string("{\"why\":") + quote(why) + "}");
}

void DesktopApp::poll_speedtest() {
  if (!speed_job_) return;
  const app::SpeedReport rep = speed_job_->report();
  if (app_) app_->on_speedtest(rep);
  if (rep.state == app::SpeedReport::State::Running) return;
  host_event("speedtest_end", std::string("{\"state\":") + quote(app::to_string(rep.state)) + ",\"verdict\":" +
                                  quote(app::speedtest::to_string(rep.result.verdict)) + ",\"error\":" + quote(rep.error) + "}");
  speed_job_.reset();
}

// [3.7 P-ANALIZ] «Analiz» (docs/v37/P-ANALIZ.md): the job plays the replay headless on its own thread like the video export; a session
// of the host cannot exist at the same time (the app refuses «Analiz» then, and cancels the job before it starts a session).
void DesktopApp::start_analysis(const app::AnalysisRequest& r) {
  if (analysis_job_ && analysis_stop_at_ >= 0) {
    // [3.7 P-CILA2] a job still ending after a stop that was not waited for: the app has let it go, so its last report must not reach
    // the new run (it would read as the new run's cancel)
    analysis_job_->cancel();
    analysis_job_.reset();
    analysis_stop_at_ = -1;
    host_event("analysis_end", "{\"state\":\"cancelled\",\"why\":\"restart\"}");
  }
  if (analysis_job_) stop_analysis("restart");
  if (session_ || export_job_ || speed_job_) {   // cannot happen (the app refuses): the emulator is taken
    host_event("analysis_refused", "{\"error\":\"the emulator is in use\"}");
    app::AnalysisReport rep;
    rep.state = app::AnalysisReport::State::Failed;
    rep.error = "the emulator is in use";
    app_->on_analysis(rep);
    return;
  }
  analysis_job_ = std::make_unique<AnalysisJob>(r, opt_.analysis_hooks);
  host_event("analysis_start", "{\"server\":" + std::string(r.server ? "true" : "false") + ",\"total_ms\":" + std::to_string(r.total_ms) + "}");
}

void DesktopApp::stop_analysis(const char* why, bool wait) {
  if (!analysis_job_) return;
  const double t0 = platform_->now_s();
  if (!wait) {   // [3.7 P-CILA2 PA-R1] the menus do not wait for the job's last step and its session's teardown: poll_analysis lets it go
    analysis_job_->request_cancel();
    if (analysis_stop_at_ < 0) analysis_stop_at_ = t0;
    host_event("analysis_stop", std::string("{\"why\":") + quote(why) + ",\"wait_ms\":0,\"waited\":false}");
    return;
  }
  analysis_job_->cancel();   // joins: the session is destroyed before this returns
  poll_analysis();           // the final report (Cancelled, or Done/Failed if it had finished first)
  // [3.7 P-CILA2] how long the loop stood still for it (the gate's measurement, docs/v37/P-CILA2.md)
  char ms[32];
  std::snprintf(ms, sizeof ms, "%.1f", (platform_->now_s() - t0) * 1000.0);
  host_event("analysis_stop", std::string("{\"why\":") + quote(why) + ",\"wait_ms\":" + ms + ",\"waited\":true}");
}

void DesktopApp::poll_analysis() {
  if (!analysis_job_) return;
  const app::AnalysisReport rep = analysis_job_->report();
  if (app_) app_->on_analysis(rep);
  if (rep.state == app::AnalysisReport::State::Running) return;
  // [3.7 P-CILA2] after a stop that was not waited for: how long the job took to end from the ask (its last step and its teardown)
  char stop_ms[48] = "";
  if (analysis_stop_at_ >= 0) std::snprintf(stop_ms, sizeof stop_ms, ",\"stop_ms\":%.1f", (platform_->now_s() - analysis_stop_at_) * 1000.0);
  analysis_stop_at_ = -1;
  host_event("analysis_end", std::string("{\"state\":") + quote(app::to_string(rep.state)) + ",\"elapsed_s\":" +
                                 std::to_string(rep.elapsed_s) + ",\"error\":" + quote(rep.error) + stop_ms + "}");
  analysis_job_.reset();
}

void DesktopApp::stop_session(const char* why) {
  touch_pad_detach();   // [MUI-2]
  if (!session_) return;
  const uint64_t frames = session_->stats().frames;
  if (emu_thread_) std::fprintf(stderr, "[host] emulation thread at the end: %s\n", emu_thread_->json().c_str());
  emu_thread_ = nullptr;
  present_log::flush();   // [MAC-60SLOW]
  common::pace_session_end(pace_);   // [3.7 X-AKIS]
  display_clock_.stop();   // [3.7 X-60HZ]
  filter_perf_.session_end();   // [AND-15]
  hl_scan_.reset();   // [3.6 G-ONE-CIKAN] writes its files (tools only)
  session_.reset();   // flushes the save, joins the network thread (real session); BYE to the relay
  sfx_after_session();   // [AND-FIX1]
  filter_no_rebuild_ = false;
  sdl_.release_retired();   // [3.7 Y-OYUNFILTRE] the window a filter chosen in the match replaced
  sdl_.set_vsync(true);
  host_event("session_destroyed", "{\"why\":" + quote(why) + ",\"frames\":" + std::to_string(frames) + "}");
}

// ───────────────────────────────────────────── the frame ─────────────────────────────────────────────

UiFrameInput DesktopApp::build_input(double now, float dt) {
  UiFrameInput in = app_->snapshot();
  voice_.fill(in);   // [v3-voice] link state, who speaks, own talking, microphone
  app_->voice_activity(in.voice);   // [3.6 G-ONE-CIKAN] who talks now, for the match recording's markers
  in.timing.time_s = now;
  in.timing.dt_s = dt;
  in.timing.frame = frame_;
  in.window = sdl_.ui_window();
  in.input.last_device = last_device_;
  in.input.pad_ps = last_pad_.ps;   // [3.7 Y-MOBIL]
  in.input.pad_family = last_pad_.family;   // [3.7 Q-KOL]
#if defined(__ANDROID__)
  // [3.7 Y-MOBIL] H-408; [3.7 Y-CILA] Y-MOB-2 / Y-MOB-3: the attached keyboard as the Java side reports it (the first-key latch only
  // until its first report)
  if (hardware_keyboard_present(g_hw_keyboard_state.load(std::memory_order_relaxed), hw_keyboard_)) in.platform.has_keyboard = true;
#else
  if (hardware_keyboard_present(g_hw_keyboard_state.load(std::memory_order_relaxed), false)) in.platform.has_keyboard = true;   // [Q-IOS3] iOS reports it
#endif
  if (g_no_vibrator.load(std::memory_order_relaxed)) in.platform.can_vibrate = false;   // [Q-IOS3]
  g_match_on_screen.store(in.state == AppState::Match || in.state == AppState::MatchMenu, std::memory_order_relaxed);   // [Q-IOS3]
  in.input.pads_connected = int(pads_.size());
  in.input.touch = touch_.ui_state();   // [MUI-2]
  in.window.kb_inset_px = float(g_keyboard_inset_px.load(std::memory_order_relaxed));   // [MUI-2] Android: the soft keyboard (0 elsewhere)
  in.input.menu_chord_progress = chord_progress_;
  in.input.matris_shortcut = matris_pulse_;   // [KUCUK-2] one frame
  matris_pulse_ = false;
  in.input.sonan_hide_shortcut = sonan_hide_pulse_;   // [3.6 D-SAHIP-CEVAP DAR-2] one frame
  sonan_hide_pulse_ = false;
  in.match.ds_rect = sdl_.ds_rect();
  // [v3-upscale] the host's part of the "Görüntü filtresi" row
  {   // [AND-15] present/filter_offer.h: the same rule as before plus the choices greyed on this device
    const present::FilterOffer fo = filter_offer_now();
    in.display.offered = fo.offered;
    in.display.available = fo.available;
    in.display.unfit = fo.unfit;
  }
  in.display.checking = filter_guard_.checking();
  in.display.checking_filter = filter_checking_;
  in.display.check_left_s = float(filter_guard_.check_left_s(now));
  in.display.active = sdl_.gl_mode() ? sdl_.display_filter() : DisplayFilter::Standard;
  if (session_) {
    const session::SessionStats& st = session_->stats();
    in.match.fps = pace_.shown.fps();   // [3.7 X-ODA H-121] pictures shown
    in.match.emu_ms = st.emu_ms_avg;
    in.match.input_delay_L = st.input_delay_L;
    in.match.own_rtt_ms = st.own_rtt_ms;
    in.match.net_late = st.net_late;   // [B15] the own network icon
    in.room.input_delay_L = st.input_delay_L;
    in.match.paused = in.state == AppState::MatchMenu && in.match.kind != MatchKind::Room && !in.match.menu_runs;   // [3.7 M-DONUS]
    if (in.state == AppState::Match || in.state == AppState::MatchMenu) {
      // the real session knows its ROM (SHA-1 of the EU YB2P image, checked at create); the stub has no ROM and always "knows"
#if BLT2_SESSION_STUB
      const bool rom_known = opt_.rom_known;
#else
      const bool rom_known = opt_.rom_known && session_->rom_known();
#endif
      if (emu_thread_) session_->read_ram(in.match.ram);   // [T2-17] the same read, done by the emulation thread
      else session::ram_view::read(session_->main_ram(), session_->main_ram_size(), rom_known, in.match.ram);
      session_->read_ok_wait(in.match.ok_wait);   // task E (V21-OK): the round-end screen's A marks
      session_->read_leave_guard(in.match.leave_guard);   // [v22-s1] V22-BGUARD: the card is drawn while asking
      session_->read_karne(in.match.karne);   // [v3.1 KARNE] the Maç Karnesi (shown on The Result)
      app_->match_karne(in.match.karne);      // [3.6 G-ONE-CIKAN-2] the recording's highlight log / the replay's «Öne çıkan anlar»
      session_->read_local_keys(in.match.local_keys);   // [v3.1 BAHIS2] the DS keys of this machine's players (the dead player's direct pick)
    }
  }
  return in;
}

bool DesktopApp::frame() {
  if (!running_) return false;
  const double now = platform_->now_s();
  const uint64_t pl_t0 = present_log::on() ? present_log::now_us() : 0;   // [MAC-60SLOW] test knob BLT2_PRESENT_LOG
  uint64_t pl_ui = 0;
  const float dt = float(std::clamp(now - last_t_, 1e-4, 0.25));
  last_t_ = now;
  sdl_.update_metrics();
  if (mobile_touch()) {   // [PARTY-MOB] phone or tablet (ui::mobile_class, MUI-1: the shorter side in dp, < 600 = phone): the app limits the local players by it
    const ui::Mob mob = ui::mobile_class(sdl_.fb_w(), sdl_.fb_h(), ui_dpi(sdl_.ui_window()));
    app_->set_size_class(mob == ui::Mob::TabletP || mob == ui::Mob::TabletL);
  }
  serve_port();
  // [T2-17] with the emulation thread the step takes its newest frame: first, so this frame's events are routed by the
  // state that frame shows (the leave guard's card and the pad navigation that goes with it), as the main-thread loop
  // routes them by the live session
  const bool pull_first = emu_thread_ != nullptr && is_session_state(app_->state());
  if (pull_first) step_session();
  if (first_frame_.armed) first_frame_.start = now;
  poll_input(now);
  if (first_frame_.armed) first_frame_.polled = platform_->now_s();
  common::bomb_turbo_frame(*app_);   // [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo in force (setting and room), every frame
  touch_pad_sync(false);   // [MUI-2] the virtual pad follows the mode and the pads (a pad that came / left changes it within a frame)

  // session step (one DS frame) and its events -> the app; then the app's own work (lobby, pollers, verbs)
  if (session_ && is_session_state(app_->state()) && !pull_first) step_session();
  // [v3-upscale] test knob BLT2_SHOT_AT_FRAMES=N[,M...]: a screenshot of the host frame that shows DS frame N (frame-exact
  // A/B shots of a key-scripted session: the Standart presenter must stay byte-identical)
  if (!shot_frames_.empty() && session_ && session_->stats().frames >= shot_frames_.front() && pending_shot_.empty()) {
    pending_shot_ = shot_path("nds_" + std::to_string(shot_frames_.front()));
    shot_frames_.erase(shot_frames_.begin());
  }
  {   // [3.7 Q-IOS4] mobile: a toast does not run out while nobody sees it (-1 = a desktop host: never)
    const unsigned seq = ui::ui_app_background_seq().load();
    if (ui::ui_app_background().load() == 1 || seq != toast_bg_seq_) app_->hold_toasts();
    toast_bg_seq_ = seq;
  }
  app_->tick(now);
#if defined(__APPLE__) && TARGET_OS_IOS
  constexpr bool every_video = true;
#else
  constexpr bool every_video = false;   // Android: a clip goes on in the background (P-KLIP); [3.7 P-TELEFON] a whole match does not
#endif
  // [3.7 Q-IOS4] iOS stops a hidden app's encoder and may end the app: a video being made stops when the app goes to the background (the
  // writer has made no encoder call since the notice, video_writer_macos.mm); the partial file is removed and the app says it stopped
  if (export_job_ && (every_video || export_phone_) && ui::ui_app_background_seq().load() != export_bg_seq_) {   // (a desktop's count never moves)
    export_hidden_ = true;
    stop_export("background");
  }
  poll_export();   // [h265]
  poll_speedtest();   // [3.5 HIZ-KAPI]
  poll_analysis();    // [3.7 P-ANALIZ]
  collect_app_events();
  {   // [v3-voice2] review V5R-P1: whether anyone can see the window (the lock screen, Show Desktop, covered, minimised)
    WindowPresence wp = sdl_.presence(now);
    if (wp.seen && opt_.window_seen_for_tests && !opt_.window_seen_for_tests()) wp = WindowPresence{false, "test"};
    if (test_force_seen_ == 1 && wp.seen) wp = WindowPresence{false, "forced"};   // [at1-8] like "occluded": the present is skipped
    if (test_force_seen_ == 2) wp = WindowPresence{true, ""};                    // [at1-8] presented even if covered
    if (wp.seen != window_presence_.seen || (!wp.seen && std::strcmp(wp.why, window_presence_.why) != 0)) {
      host_event("window_seen", std::string("{\"seen\":") + (wp.seen ? "true" : "false") + ",\"why\":" + quote(wp.why) + "}");
      if (!opt_.quiet && voice_.available()) {
        if (wp.seen) std::fprintf(stderr, "[host] window seen again\n");
        else std::fprintf(stderr, "[host] window not seen (%s): \"Hep açık\" waits\n", wp.why);
      }
    }
    window_presence_ = wp;
  }
  {   // [v3-voice] room link, settings, push-to-talk; the keyboard counts only while nothing types or rebinds
    const bool focused = !test_input_only_ && sdl_.ui_window().focused;
    const bool keyboard_ok = focused && !ImGui::GetIO().WantTextInput && !last_in_.controls.listening.active;
    std::map<SDL_JoystickID, SDL_GameController*> ptt_pads;
    for (const auto& [id, c] : pads_) {
      if (!test_input_only_ || synthetic_pad(id)) ptt_pads[id] = c;
    }
    const bool mic_list = app_->state() == AppState::Voice || app_->state() == AppState::MatchMenu;   // the board, the Tab menu
    // [v3-voice2] RV-E2: the window's own focus ("Hep açık" waits for it) and the rebinding apart (not a focus loss);
    // V5R-P1: a window nobody can see is a focus loss of "Hep açık" too
    if (ui::ui_mic_gave_up().exchange(false)) app_->apply(make_action(UiActionKind::HostNotice, {}, 1));   // [3.7 Q-IOS5] iOS
    voice_.update(*app_, ptt_pads, focused, window_presence_.seen, last_in_.controls.listening.active, keyboard_ok, mic_list,
                  now);
    // [v3-voice2] ruling 75: the toggle goes to the app (RV-E3: this run only, not saved; a toast); the frame the gesture
    // takes the triggers, what they held for the game (a DS key bound to a trigger) is released once
    if (const int t = voice_.take_toggle(); t >= 0) app_->apply(make_action(UiActionKind::VoiceToggleOpenMic, {}, t));
    SDL_JoystickID rel_pad = -1;
    if (voice_.take_trigger_release(&rel_pad) && session_ && is_session_state(app_->state())) {
      for (const SDL_GameControllerAxis ax : {SDL_CONTROLLER_AXIS_TRIGGERLEFT, SDL_CONTROLLER_AXIS_TRIGGERRIGHT}) {
        SDL_Event rel{};
        rel.type = SDL_CONTROLLERAXISMOTION;
        rel.caxis.timestamp = SDL_GetTicks();
        rel.caxis.which = rel_pad;
        rel.caxis.axis = Uint8(ax);
        rel.caxis.value = 0;
        pad_to_session(rel);
      }
    }
  }

  UiFrameInput in = build_input(now, dt);
  if (in.match.leave_guard.asking != last_in_.match.leave_guard.asking) {   // [v22-s1] automation: the card opened / closed
    host_event("leave_guard", std::string("{\"asking\":") + (in.match.leave_guard.asking ? "true" : "false") +
                                  ",\"host\":" + (in.match.leave_guard.host ? "true" : "false") + "}");
  }
  // [at1-8] AT1-8: no present this frame (nobody sees the window, or the slow-present hold) = no draw either, or SDL's
  // batch grows until the next present (present_skip_now). The UI still runs (ui::draw: actions, sounds, the voice gate);
  // only the GPU work (clear, DS upload and copy, ImGui's geometry) is left out. A screenshot asked for this frame draws.
  const bool left_out = DisplayClock::kQueues && session_ && session::xd::g_hub.crowded(session::xd::now_s());   // [3.7 X-60HZ2]
  const bool skip_present = present_skip_now(platform_->now_s()) || left_out;
  if (first_frame_.armed) first_frame_.stepped = platform_->now_s();
  const bool draw = !skip_present || !pending_shot_.empty();
  if (!draw) ++draws_skipped_;
  if (draw) sdl_.clear();
  const bool ds_visible = session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu);
  if (ds_visible) {
    const session::FrameView f = session_->frame();
    if (draw) {   // [at1-8] the first frame drawn again uploads the newest DS picture (nothing is lost by the skip)
#if BLT2_RENDERER_GL
      // SW-2D S2: the GL renderer's output texture is drawn as it is (no CPU pixels); the stub session's CPU frames
      // still go through an upload
      if (f.kind == session::FrameView::Kind::GlTextureArray) sdl_.use_ds_texture(f.gl_texture);
      else sdl_.upload_ds(f.top, f.bottom);
#else
      sdl_.upload_ds(f.top, f.bottom);
#endif
      sdl_.draw_ds();   // the DS picture first, the UI around it (ui::draw leaves the DS rect alone)
    }
    // [B12] Son An prototype (TEST, BLT2_SONAN=1; returns at once otherwise): the frame's CPU pixels for the round-end board
    const bool cpu_px = f.kind == session::FrameView::Kind::CpuPixels;
    ui::sonan_feed(cpu_px ? f.top : nullptr, cpu_px ? f.bottom : nullptr, session_->stats().frames);
  } else if (draw && filter_guard_.checking() && sdl_.gl_mode()) {
    sdl_.draw_ds_for_check();   // [v3-upscale] the check draws the filter behind the board (its painting covers the rect)
  }
  actions_.clear();
  if (first_frame_.armed) first_frame_.drawn = platform_->now_s();
  sdl_.begin_ui_frame(dt, frame_ > synthetic_mouse_until_);
  const uint64_t pl_u0 = pl_t0 ? present_log::now_us() : 0;
  ui::draw(in, actions_);   // (the Son An recorder encodes in here: sonan::frame)
  if (pl_t0) pl_ui = present_log::now_us() - pl_u0;
  UiSfxEvent sfx_ev[4];   // [B1] played after the actions below
  const int sfx_n = ui::take_menu_sfx(sfx_ev, 4);
  // [v3-voice2] the heartbeat gate: whether this frame showed this device's "Mikrofon açık" mark (the one mark, every
  // screen; read now, before anything else could draw); reported to the engine after the present below. V5R-P1: a mark
  // drawn into a window nobody can see (the lock screen, Show Desktop, covered) showed nothing.
  const bool mic_mark = ui::last_open_mic_mark().kind != 0 && window_presence_.seen;
  sdl_.end_ui_frame(draw);   // [at1-8] not drawn: ImGui's texture requests are still served, no geometry is queued

  if (!pending_shot_.empty()) {
    std::string err;
    const bool ok = sdl_.screenshot(pending_shot_, &err);
    const std::string d = "{\"path\":" + quote(pending_shot_) + ",\"size\":[" + std::to_string(sdl_.fb_w()) + "," +
                          std::to_string(sdl_.fb_h()) + "],\"state\":" + quote(to_string(in.state)) +
                          (ok ? "" : ",\"error\":" + quote(err)) + "}";
    host_event(ok ? "shot_saved" : "shot_failed", d);
    for (auto& w : shot_waiters_) w->answer(std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"detail\":" + d + "}");
    shot_waiters_.clear();
    pending_shot_.clear();
  }
  const double t_present0 = platform_->now_s();
  const uint64_t pl_sw0 = pl_t0 ? present_log::now_us() : 0;
  present_bounded(skip_present);   // [mac-ses] AIR1-1 (was sdl_.present()); [at1-8] decided before the draw
  present_t0_ = platform_->now_s();
  if (std::exchange(first_frame_.armed, false)) {   // [Y-OYUNFILTRE] what the choice cost the game where the emulation runs on this thread
    const FirstFrame& t = first_frame_;
    std::fprintf(stderr, "[filter] chosen in the match: first picture after %.1f ms (window %.1f, between %.1f, events %.1f, step %.1f, DS picture %.1f, "
                         "UI %.1f, present %.1f)\n", (present_t0_ - t.change0) * 1e3, (t.change1 - t.change0) * 1e3, (t.start - t.change1) * 1e3,
                 (t.polled - t.start) * 1e3, (t.stepped - t.polled) * 1e3, (t.drawn - t.stepped) * 1e3, (t_present0 - t.drawn) * 1e3,
                 (present_t0_ - t_present0) * 1e3);
  }
  if (pl_t0 && ds_visible && !skip_present) {   // [mac-60slow] REV-M60-2: no line for a frame whose present was skipped
    present_log::line(frame_, session_->stats().frames, pl_t0, pl_sw0, present_log::now_us(), pl_ui, sdl_.vsync_effective());
  }
  const double display_ready_s = session_ ? display_lock_frame(!skip_present) : 0.0;   // [3.7 X-60HZ]
  if (session_) common::pace_presented(pace_, present_t0_, *session_, ds_visible && !skip_present && common::pace_plays(in, *session_),
                                       ds_visible && !skip_present, display_ready_s);   // [3.7 X-AKIS], [X-ODA H-121]
  // [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h): the frame is on screen. The engine sends only while these
  // come ("Hep açık": with the mark), so whatever keeps this loop from drawing stops the sending within ~250 ms.
  voice_.after_frame_drawn(mic_mark);
  if (filter_load_ms_ > 0 && sdl_.gl_mode() && sdl_.display_filter() != DisplayFilter::Standard) {
    // [v3-upscale] test knob: a filter that costs this much CPU per frame (the check / watchdog gates)
    while ((platform_->now_s() - present_t0_) * 1000.0 < filter_load_ms_) {
    }
  }
  // [V3U-2] this device's own cost of the frame: from the frame's start (input, the session step, the app, UI, draw) to
  // the end of the present (the swap waits for the GPU when it falls behind; vsync is off in a session), the test load
  // included; the pacer's waits come after it (session_->after_present), so a room slowed by another station does not
  // show up here
  frame_local_ms_ = (platform_->now_s() - now) * 1000.0;
  if (filter_wait_ms_ > 0 && session_) {
    // [V3U-2] test knob `filter wait MS`: a wait after the frame's cost was taken, as the pacer waits when the room holds
    // this station back (the stall gate's stand-in for a room slowed elsewhere: the rate drops, the local cost does not)
    std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(filter_wait_ms_));
  }
  {
    FilterFrame ff;
    ff.loop_ms = frame_t0_ > 0 ? (present_t0_ - frame_t0_) * 1000.0 : 0;
    ff.draw_ms = sdl_.present_timing().draw_cpu_ms;
    ff.gpu_ms = sdl_.present_timing().gpu_ms;
    ff.present_ms = (present_t0_ - t_present0) * 1000.0;
    ff.local_ms = frame_local_ms_;
    frame_t0_ = present_t0_;
    filter_frames_.push_back(ff);
    if (filter_frames_.size() > 600) filter_frames_.pop_front();
  }
  last_in_ = in;
  ++frame_;

  app_->apply(actions_);
  sfx_play(sfx_ev, sfx_n);   // [B1]
  app::AppRequests req = app_->take_requests();
  if (session_) {
    session_->after_present();   // audio + pacing (the session's own clock)
  } else if (!sdl_.vsync_effective()) {
    // UI only: vsync paces an accelerated renderer; a software one (headless, cloud) is capped at 60 Hz here
    const double next = last_present_ + 1.0 / 60.0;
    const double t = platform_->now_s();
    if (next > t) std::this_thread::sleep_for(std::chrono::duration<double>(next - t));
  }
  last_present_ = platform_->now_s();
  execute(req, in);
  if (measure_.on()) measure_frame(in);   // [3.7 Q-IOS5]
  filter_after_present(in);   // [v3-upscale] after the requests: a new choice starts its check on the next frame
  {   // [AND-15] the filter's cost of this frame (log summaries; BLT2_FILTER_PERF CSV)
    FilterPerfRow pr;
    pr.t_s = present_t0_;
    pr.frame = frame_;
    pr.ds_frames = guard_frames_;
    pr.gl = sdl_.gl_mode();
    pr.in_session = session_ != nullptr;
    pr.filter = sdl_.gl_mode() ? sdl_.display_filter() : DisplayFilter::Standard;
    pr.k = pr.filter == DisplayFilter::Standard || pr.filter == DisplayFilter::Crt ? 0 : sdl_.present_timing().xbrz_scale;
    if (!filter_frames_.empty()) {
      const FilterFrame& ff = filter_frames_.back();
      pr.draw_cpu_ms = ff.draw_ms;
      pr.gpu_ms = pr.filter != DisplayFilter::Standard ? ff.gpu_ms : -1;
      pr.local_ms = ff.local_ms;
      pr.loop_ms = ff.loop_ms;
      pr.present_ms = ff.present_ms;
    }
    pr.guard = filter_guard_.checking() ? "checking" : filter_guard_.watching() ? "watching" : "off";
    pr.guard_fps = filter_guard_.measured_fps();
    pr.guard_cost_ms = filter_guard_.local_cost_ms();
    pr.budget_ms = filter_guard_.frame_budget_ms();
    pr.bad_run_s = filter_guard_.bad_run_s(present_t0_);
    filter_perf_.frame(pr);
  }
  collect_app_events();

  if (opt_.frames > 0 && frame_ >= uint64_t(opt_.frames)) {
    if (!opt_.shot_at_end.empty()) {
      // one more frame renders the shot (pending shots are taken before present)
      pending_shot_ = opt_.shot_at_end;
      opt_.shot_at_end.clear();
      opt_.frames += 1;
    } else {
      running_ = false;
    }
  }
  return running_;
}

void DesktopApp::execute(app::AppRequests& r, const UiFrameInput& in) {
  if (r.cancel_video_export) stop_export("app");   // [h265] first: the emulator may be needed by what follows
  if (r.cancel_speedtest) stop_speedtest("app");   // [3.5 HIZ-KAPI] likewise
  if (r.cancel_analysis) stop_analysis("app", r.start_session.has_value());   // [3.7 P-ANALIZ] likewise ([3.7 P-CILA2] alone: not waited for)
  if (r.stop_session) stop_session("app");
  if (r.start_session) start_session(*r.start_session, in);
  if (r.start_video_export) start_export(*r.start_video_export);   // [h265]
  if (r.start_speedtest) start_speedtest(*r.start_speedtest);      // [3.5 HIZ-KAPI]
  if (r.start_analysis) start_analysis(*r.start_analysis);         // [3.7 P-ANALIZ]
  if (r.fullscreen) {
    const bool ok = opt_.window.headless ? true : sdl_.set_fullscreen(*r.fullscreen);
    host_event("fullscreen", "{\"mode\":" + quote(fs_name(*r.fullscreen)) + ",\"applied\":" +
                                 ((ok && !opt_.window.headless) ? "true" : "false") + "}");
  }
  // [3.6 UC-ANA-PROGRAM] sound, volumes, cushion, input block, pause, copy, leave guard, host gone (host/common/session_control.h)
  common::apply_common_requests(r, session_.get(), platform_.get(), [this](const std::string& n, const std::string& d) { host_event(n, d); });
  if (r.window_size) {
    sdl_.set_window_size(r.window_size->first, r.window_size->second);
    host_event("window_size", "{\"points\":[" + std::to_string(r.window_size->first) + "," + std::to_string(r.window_size->second) +
                                  "],\"fb\":[" + std::to_string(sdl_.fb_w()) + "," + std::to_string(sdl_.fb_h()) + "]}");
  }
  if (r.screenshot_name) pending_shot_ = shot_path(*r.screenshot_name);
  if (r.display_filter) {   // [v3-upscale] the player's choice (Ayarlar > Ekran)
    filter_forced_ = false;
    apply_filter(r.display_filter->filter, r.display_filter->check, "player");
  }
  if (r.pick_file) {   // [v3-pub] Kurulum "Dosya seç": the system dialog (never in headless runs or with BLT2_NO_EXTERNAL_OPEN)
    const int row = *r.pick_file;
    const bool en = app_->settings().language == "en";
    // [E-FREEBIOS] the game file is the only row
    static const char* kTitles[2][1] = {{"Oyun dosyas\xC4\xB1n\xC4\xB1 se\xC3\xA7 (.nds)"}, {"Choose the game file (.nds)"}};
    const bool test_pick = static_cast<bool>(opt_.pick_file_for_tests);   // tests: a stand-in for the system dialog
    const bool allowed =
        test_pick || (!opt_.window.headless && std::getenv("BLT2_NO_EXTERNAL_OPEN") == nullptr && file_dialog_available());
    std::optional<std::string> chosen;
    if (allowed && row == 0) {
      const char* title = kTitles[en ? 1 : 0][row];
      // [v3-voice2] review V3R-1 (ruling 75): the dialog blocks this loop and takes the focus; "Hep açık" pauses first
      // (VoiceHost::update, which restores it, does not run until the dialog closes)
      if (opt_.voice_dialog_pause) voice_.before_blocking_dialog();
      chosen = test_pick ? opt_.pick_file_for_tests(title) : pick_open_file(title, sdl_.window());
    }
    host_event("pick_file", "{\"row\":" + std::to_string(row) + ",\"shown\":" + (allowed ? "true" : "false") + ",\"chosen\":" +
                                (chosen ? quote(*chosen) : std::string("null")) + "}");
    if (chosen) app_->on_files({*chosen}, row);
  }
  if (r.quit) running_ = false;
}

std::string DesktopApp::shot_path(const std::string& name) const {
  std::string dir = opt_.shot_dir;
  if (dir.empty()) {
    if (const char* d = std::getenv("BLT2_UI_SHOT_DIR")) dir = d;
  }
  if (dir.empty()) dir = (fs::u8path(app_->data_dirs().root.empty() ? "." : app_->data_dirs().root) / "shots").u8string();
  std::error_code ec;
  fs::create_directories(fs::u8path(dir), ec);
  return (fs::u8path(dir) / (name + ".png")).u8string();
}

// ───────────────────────────────────────────── automation port ─────────────────────────────────────────────

namespace {
// [v3.1 B13] the room's picks for the automation state: {"supported":true,"list":[[slot,pick,pts,rnd,at],...]} ([3.6 D-KAHIN] at: 0 = none)
std::string bets_json_text(const UiBets& b) {
  std::string o = std::string("{\"supported\":") + (b.supported ? "true" : "false") + ",\"list\":[";
  for (size_t i = 0; i < b.list.size(); ++i) {
    const UiBet& e = b.list[i];
    o += (i ? "," : "") + std::string("[") + std::to_string(e.slot) + "," + std::to_string(e.pick) + "," + std::to_string(e.pts) + "," +
         std::to_string(e.rnd) + "," + std::to_string(e.at) + "]";
  }
  return o + "]}";
}
// [v3.1 B13] the newest closed round's result [key, winners mask, valid], null before the first
std::string last_result_json_text(const UiKarne& k) {
  if (k.results_total == 0) return "null";
  const UiBahisResult& r = k.results[size_t((k.results_total - 1) % uint32_t(kBahisResultRing))];
  return "[" + std::to_string(r.key) + "," + std::to_string(r.winner_mask) + "," + (r.valid ? "true" : "false") + "]";
}
// [v3.1 BAHIS2] the DS key masks of this machine's players: [P1, P2, ...] (empty before a room match)
std::string local_keys_json_text(const UiLocalKeys& k) {
  std::string o = "[";
  for (int i = 0; i < k.n && i < kMaxPlayers; ++i) o += (i ? "," : "") + std::to_string(unsigned(k.keys[size_t(i)]));
  return o + "]";
}
std::string pick_cursor_json_text(const UiLocalKeys& k) {
  std::string o = "[";
  for (int i = 0; i < k.n && i < kMaxPlayers; ++i) o += (i ? "," : "") + std::to_string(ui::bahis_pad_cursor(i));
  return o + "]";
}
// [v3.1 B13] the RAM view's alive mask (bit s = seat s valid and alive) and whether the round is decided
std::string alive_json_text(const UiRamSnapshot& r) {
  unsigned mask = 0;
  for (int s = 0; s < kMaxPlayers; ++s)
    if (r.valid && r.slot[size_t(s)].valid && r.slot[size_t(s)].alive && s < r.n_players) mask |= 1u << s;
  return std::string("{\"valid\":") + (r.valid ? "true" : "false") + ",\"n\":" + std::to_string(r.n_players) + ",\"mask\":" + std::to_string(mask) +
         ",\"decided\":" + (r.decided ? "true" : "false") + "}";
}
}  // namespace

std::string DesktopApp::session_json() const {
  if (!session_) return "null";
  const session::SessionStats& s = session_->stats();
  char b[512];
  std::snprintf(b, sizeof b,
                "{\"phase\":\"%s\",\"frames\":%llu,\"fps\":%.2f,\"emu_ms\":%.3f,\"underruns\":%u,\"L\":%d,\"rtt_ms\":%d,"
                "\"reject\":%d,\"relay\":%s,\"timer_ratio\":%.3f",
                phase_name(session_->phase()), (unsigned long long)s.frames, s.present_fps, s.emu_ms_avg, s.audio_underruns,
                s.input_delay_L, s.own_rtt_ms, s.relay_reject_reason, quote(s.relay_state).c_str(), s.match_timer_ratio);
  // [T2-17] the emulation thread's counters (frames >= 48 ms on either side, skipped pictures), or false
  return std::string(b) + ",\"emu_thread\":" + (emu_thread_ ? emu_thread_->json() : std::string("false")) + "}";
}

std::string DesktopApp::state_json() const {
  const UiFrameInput& in = last_in_;
  std::string tags = "[";
  if (in.match.ram.valid) {
    for (int s = 0; s < in.match.ram.n_players; ++s) {
      const UiRamSlot& r = in.match.ram.slot[size_t(s)];
      if (s) tags += ",";
      tags += "{\"slot\":" + std::to_string(s) + ",\"x\":" + std::to_string(r.x) + ",\"y\":" + std::to_string(r.y) +
              ",\"cpu\":" + (r.kind == RamKind::Cpu ? "true" : "false") + ",\"dying\":" + (r.dying ? "true" : "false") +
              ",\"visible\":" + (r.visible ? "true" : "false") + "}";
    }
  }
  tags += "]";
  std::string roster = "[";
  bool first = true;
  for (size_t seat = 0; seat < in.match.roster.size(); ++seat) {
    const UiMember& m = in.match.roster[seat];
    if (!m.present) continue;
    roster += std::string(first ? "" : ",") + "{\"slot\":" + std::to_string(m.slot) + ",\"name\":" + quote(m.name) +
              ",\"conn\":" + std::to_string(int(m.conn)) + ",\"rtt\":" + std::to_string(m.rtt_ms) +
              ",\"owner\":" + std::to_string(m.owner_slot) +   // [v22-party] -1 = a real player
              // [v3.1 NAME-SEAT] the bomber (seat = DS aid) this entry is drawn on, the server's aid, is_me
              ",\"seat\":" + std::to_string(seat) + ",\"aid\":" + std::to_string(m.aid) + ",\"me\":" + (m.is_me ? "true" : "false") +
              ",\"slow\":" + std::to_string(m.slow) +   // [v3.1 B9] the relay's slows-the-room mark (0..2)
              ",\"left\":" + (m.left ? "true" : "false") + "}";   // [3.5 VI-1] gone on purpose ("çıktı"), not dropped ("koptu")
    first = false;
  }
  roster += "]";
  std::string toasts = "[";
  for (size_t i = 0; i < in.toasts.size(); ++i) toasts += (i ? "," : "") + quote(in.toasts[i].text.tr);
  toasts += "]";
  std::string ok = std::string("{\"active\":") + (in.match.ok_wait.active ? "true" : "false") +
                   ",\"seconds\":" + std::to_string(in.match.ok_wait.seconds) + ",\"marks\":[";
  for (size_t i = 0; i < in.match.ok_wait.mark.size(); ++i) ok += std::string(i ? "," : "") + "\"" + ok_mark_name(in.match.ok_wait.mark[i]) + "\"";
  ok += "]}";
  // [v22-s1] V22-BGUARD and V22-TEAMS
  const UiLeaveGuard& lg = in.match.leave_guard;
  std::string guard = std::string("{\"screen\":") + (lg.screen ? "true" : "false") + ",\"asking\":" + (lg.asking ? "true" : "false") +
                      ",\"host\":" + (lg.host ? "true" : "false") + "}";
  std::string teams = std::string("{\"on\":") + (in.match.ram.teams.on ? "true" : "false") + ",\"team\":[";
  for (size_t i = 0; i < in.match.ram.teams.team.size(); ++i) teams += (i ? "," : "") + std::to_string(int(in.match.ram.teams.team[i]));
  teams += "]}";
  // [v3-voice] what the UI gets of voice chat (UiVoice): bitmaps by slot
  const UiVoice& vo = in.voice;
  int v_speak = 0, v_muted = 0, v_has = 0;
  for (int i = 0; i < kMaxPlayers; ++i) {
    v_speak |= vo.seats[size_t(i)].speaking ? (1 << i) : 0;
    v_muted |= vo.seats[size_t(i)].muted ? (1 << i) : 0;
    v_has |= vo.seats[size_t(i)].has_voice ? (1 << i) : 0;
  }
  const std::string voice = std::string("{\"available\":") + (vo.available ? "true" : "false") + ",\"enabled\":" +
                            (vo.enabled ? "true" : "false") + ",\"link\":" + std::to_string(int(vo.link)) + ",\"in_room\":" +
                            (vo.in_room ? "true" : "false") + ",\"talking\":" + (vo.talking ? "true" : "false") + ",\"mic_open\":" +
                            (vo.mic_open ? "true" : "false") + ",\"speaking\":" + std::to_string(v_speak) + ",\"muted\":" +
                            std::to_string(v_muted) + ",\"has_voice\":" + std::to_string(v_has) + ",\"always_on\":" +
                            (vo.always_on ? "true" : "false") + ",\"always_on_override\":" +
                            (vo.always_on_override ? "true" : "false") + ",\"volume\":" + std::to_string(vo.volume) +
                            // [v3-voice2]
                            ",\"mic_gain\":" + std::to_string(vo.mic_gain) + ",\"echo_cancel\":" + (vo.echo_cancel ? "true" : "false") +
                            ",\"noise_suppress\":" + (vo.noise_suppress ? "true" : "false") + ",\"agc\":" + (vo.agc ? "true" : "false") +
                            ",\"toggle_key\":" + quote(vo.toggle_key) + ",\"gesture\":" + std::to_string(vo.gesture) + "}";
  return std::string("{\"ok\":true,\"state\":") + quote(to_string(app_->state())) +
         ",\"paused\":" + (in.match.paused ? "true" : "false") +   // [3.7 M-DONUS] this host's own `paused` (frame watchdog, Tab subtitle)
         ",\"app\":" + app_->state_json() +
         ",\"voice\":" + voice +
         ",\"frame\":" + std::to_string(frame_) + ",\"window\":{\"fb\":[" + std::to_string(sdl_.fb_w()) + "," +
         std::to_string(sdl_.fb_h()) + "],\"dpi\":" + std::to_string(sdl_.dpi()) + ",\"fullscreen\":" +
         quote(fs_name(sdl_.fullscreen())) + ",\"vsync\":" + (sdl_.vsync_effective() ? "true" : "false") +
         ",\"seen\":" + (window_presence_.seen ? "true" : "false") + ",\"seen_why\":" + quote(window_presence_.why) +   // V5R-P1
         ",\"presents_skipped\":" + std::to_string(presents_skipped_) + ",\"presents_slow\":" + std::to_string(presents_slow_) +   // [mac-ses]
         ",\"draws_skipped\":" + std::to_string(draws_skipped_) +   // [at1-8]
         "},\"session\":" + session_json() + ",\"ram_valid\":" + (in.match.ram.valid ? "true" : "false") + ",\"tags\":" + tags +
         ",\"own_slot\":" + std::to_string(in.match.ram.own_slot) +   // [v3.1 NAME-SEAT] the own seat (RAM own aid)
         ",\"roster\":" + roster + ",\"toasts\":" + toasts + ",\"problem\":" +
         (in.problem ? quote(app::problem_code(in.problem->code)) : std::string("null")) +
         ",\"settings\":{\"name_tags\":" + (in.settings.name_tags_on ? "true" : "false") +
         ",\"fps\":" + (in.settings.fps_counter_on ? "true" : "false") + ",\"sound\":" + (in.settings.sound_on ? "true" : "false") +
         ",\"volume\":" + std::to_string(app_->settings().volume) +
         ",\"music_volume\":" + std::to_string(app_->settings().music_volume) +   // [SES-AYRI-1]
         ",\"effects_volume\":" + std::to_string(app_->settings().effects_volume) +
         ",\"late_cushion_max\":" + std::to_string(app_->settings().late_cushion_max) +   // [KUCUK-2]
         ",\"late_cushion_in_force\":" + std::to_string(app_->late_cushion_in_force()) +   // [3.6 C-PAY-ODA] the room's number or the own value
         ",\"menu_sounds\":" + (app_->settings().menu_sounds ? "true" : "false") + ",\"menu_sound_set\":" + std::to_string(app_->settings().menu_sound_set) +
         ",\"son_an\":" + (app_->settings().son_an ? "true" : "false") +   // [3.5 SONAN-35]
         ",\"fullscreen\":" + quote(fs_name(in.settings.fullscreen)) + "},\"ok_wait\":" + ok + ",\"leave_guard\":" + guard + ",\"teams\":" + teams +
         ",\"karne\":{\"show\":" + (in.match.karne.show ? "true" : "false") + ",\"game\":" + std::to_string(in.match.karne.game) +   // [v3.1 KARNE]
         ",\"rounds\":" + std::to_string(in.match.karne.rounds) + ",\"key_mode\":" + (in.match.karne.key_mode ? "true" : "false") +
         ",\"tracker\":" + std::to_string(in.match.karne.tracker) + ",\"round_open\":" + (in.match.karne.round_open ? "true" : "false") +   // [v3.1 B13]
         ",\"key_holders\":" + std::to_string(unsigned(in.match.karne.key_holders)) +   // [ANAHTAR-HUD] bit s = seat s carries the key now (the list shows it)
         ",\"round_key\":" + std::to_string(in.match.karne.round_key) + ",\"results_total\":" + std::to_string(in.match.karne.results_total) +
         ",\"round_tick\":" + std::to_string(in.match.karne.round_tick) +   // [3.6 D-KAHIN] a pick made now carries it
         ",\"last\":" + last_result_json_text(in.match.karne) + "}" +
         ",\"kahin\":" + ui::bahis_judged_json(in.match.karne.game) +   // [3.6 D-KAHIN] the board judged (the gates compare it on every station)
         ",\"bets\":" + bets_json_text(in.room.bets) +   // [v3.1 B13] the room's picks as this device sees them
         // [3.5 SEC-8] this test port only (a gate hands the host's code to the joiners; never written to a log or an event)
         ",\"room_private\":{\"private\":" + (in.room.is_private ? "true" : "false") + ",\"code\":" + quote(in.room.join_code) +
         ",\"card\":" + (in.join_code.open ? "true" : "false") + ",\"card_error\":" + std::to_string(in.join_code.error) + "}" +
         // [3.5 ODA-YETKI] the owner's powers as this device sees them (gates: who owns the room, whether "Odayı kapat" is offered)
         ",\"room_owner\":{\"me\":" + (in.room.i_am_host ? "true" : "false") + ",\"can_close\":" + (in.room.can_close ? "true" : "false") +
         ",\"can_transfer\":" + (in.room.can_transfer ? "true" : "false") +
         ",\"leave_closes\":" + (in.room.leave_closes ? "true" : "false") + "}" +   // [3.5 UI-KUCUK]
         // [3.5 SURUM-BILDIRIM] the newest release an internet server announced, and the UI's card (gates only)
         ",\"update\":{\"known\":" + (in.update.known ? "true" : "false") + ",\"version\":" + quote(in.update.version) +
         ",\"build\":" + std::to_string(in.update.build) + ",\"download\":" + quote(in.update.download) +
         ",\"newer\":" + (ui::last_update_card().newer ? "true" : "false") + ",\"card\":" + (ui::last_update_card().up ? "true" : "false") +
         ",\"shown\":" + std::to_string(ui::last_update_card().shown) + ",\"closed\":" + (ui::last_update_card().closed ? "true" : "false") + "}" +
         ",\"alive\":" + alive_json_text(in.match.ram) +
         ",\"local_keys\":" + local_keys_json_text(in.match.local_keys) +   // [v3.1 BAHIS2] the DS keys of this machine's players
         ",\"pick_cursor\":" + pick_cursor_json_text(in.match.local_keys) +   // ... and where each one's direct-pick cursor is (-1 hidden)
         ",\"display\":" + filter_json() + ",\"menu_sfx\":" + sfx_json() +
         ",\"chord\":" + std::to_string(chord_progress_) + ",\"owner_input\":{\"off\":" + (test_input_only_ ? "true" : "false") +
         ",\"dropped\":" + std::to_string(owner_input_dropped_) + "}}";
}

void DesktopApp::push_synthetic(const std::vector<std::string>& a, std::string* reply) {
  // input key <name> [down|up|tap] | input pad <button> [down|up|tap] | input click X Y
  if (a.size() < 3) {
    *reply = "{\"ok\":false,\"error\":\"input key|pad|click ...\"}";
    return;
  }
  if (a[1] == "drop") {   // [v3-pub] `input drop <path>`: an SDL_DROPFILE as the OS sends it (the rest of the line is the path)
    std::string path = a[2];
    for (size_t i = 3; i < a.size(); ++i) path += " " + a[i];
    SDL_Event e{};
    e.type = SDL_DROPFILE;
    e.drop.windowID = sdl_.window_id();
    e.drop.file = SDL_strdup(path.c_str());
    SDL_PushEvent(&e);
    *reply = "{\"ok\":true}";
    return;
  }
  if (a[1] == "finger" && a.size() >= 6) {   // [MUI-2] `input finger down|move|up ID X Y` (framebuffer pixels): an SDL finger event, as SDL makes it of a touch
    SDL_Event f{};
    f.type = a[2] == "down" ? SDL_FINGERDOWN : a[2] == "move" ? SDL_FINGERMOTION : SDL_FINGERUP;
    f.tfinger.touchId = 77;   // a touch device of the test's own: no synthetic mouse follows (the first real finger drives SDL's)
    f.tfinger.fingerId = SDL_FingerID(std::atoi(a[3].c_str()));
    f.tfinger.x = float(std::atof(a[4].c_str())) / float(std::max(1, sdl_.fb_w()));
    f.tfinger.y = float(std::atof(a[5].c_str())) / float(std::max(1, sdl_.fb_h()));
    SDL_PushEvent(&f);
    *reply = "{\"ok\":true}";
    return;
  }
  const std::string how = a.size() > 3 ? a[3] : "tap";
  std::vector<SDL_Event> down, up;
  if (a[1] == "key") {
    const SDL_Scancode sc = SDL_GetScancodeFromName(a[2].c_str());
    if (sc == SDL_SCANCODE_UNKNOWN) {
      *reply = "{\"ok\":false,\"error\":\"unknown key\"}";
      return;
    }
    SDL_Event e{};
    e.key.windowID = sdl_.window_id();
    e.key.keysym.scancode = sc;
    e.key.keysym.sym = SDL_GetKeyFromScancode(sc);
    e.key.keysym.mod = KMOD_NONE;
    bool physical = false;   // [v22-polish-2] F-1: `physical` = untagged, the tests' stand-in for the owner's keyboard
    for (size_t i = 4; i < a.size(); ++i) {
      if (a[i] == "alt") e.key.keysym.mod |= KMOD_LALT;
      if (a[i] == "ctrl") e.key.keysym.mod |= KMOD_LCTRL;
      if (a[i] == "physical") physical = true;
    }
    if (!physical) e.key.padding2 = kSyntheticTag;
    e.type = SDL_KEYDOWN;
    e.key.state = SDL_PRESSED;
    down.push_back(e);
    e.type = SDL_KEYUP;
    e.key.state = SDL_RELEASED;
    up.push_back(e);
  } else if (a[1] == "pad") {
    const SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(a[2].c_str());
    if (b == SDL_CONTROLLER_BUTTON_INVALID) {
      *reply = "{\"ok\":false,\"error\":\"unknown pad button\"}";
      return;
    }
    SDL_Event e{};
    e.cbutton.which = pads_.empty() ? 1000 : pads_.begin()->first;   // a virtual pad when none is plugged in
    e.cbutton.button = uint8_t(b);
    if (!(a.size() > 4 && a[4] == "physical")) e.cbutton.padding1 = kSyntheticTag;   // [v22-polish-2] F-1
    e.type = SDL_CONTROLLERBUTTONDOWN;
    e.cbutton.state = SDL_PRESSED;
    down.push_back(e);
    e.type = SDL_CONTROLLERBUTTONUP;
    e.cbutton.state = SDL_RELEASED;
    up.push_back(e);
  } else if (a[1] == "click" && a.size() >= 4) {
    // framebuffer pixels -> window points (the host scales SDL's events back up)
    const int x = int(float(std::atoi(a[2].c_str())) / sdl_.dpi()), y = int(float(std::atoi(a[3].c_str())) / sdl_.dpi());
    SDL_Event m{};
    m.type = SDL_MOUSEMOTION;
    m.motion.windowID = sdl_.window_id();
    m.motion.x = x, m.motion.y = y;
    down.push_back(m);
    SDL_Event b{};
    b.type = SDL_MOUSEBUTTONDOWN;
    b.button.windowID = sdl_.window_id();
    b.button.button = SDL_BUTTON_LEFT;
    b.button.state = SDL_PRESSED;
    b.button.clicks = 1;
    b.button.x = x, b.button.y = y;
    down.push_back(b);
    b.type = SDL_MOUSEBUTTONUP;
    b.button.state = SDL_RELEASED;
    up.push_back(b);
    // the press must land on a frame where ImGui already hovers the item: move now, press next frame, release after
    for (auto& ev : down) {
      if (ev.type == SDL_MOUSEMOTION) SDL_PushEvent(&ev);
      else delayed_.push_back({frame_ + 1, ev});
    }
    for (auto& ev : up) delayed_.push_back({frame_ + 3, ev});
    synthetic_mouse_until_ = frame_ + 6;   // the OS cursor must not overwrite the injected position meanwhile
    *reply = "{\"ok\":true}";
    return;
  } else {
    *reply = "{\"ok\":false,\"error\":\"input key|pad|click ...\"}";
    return;
  }
  if (how == "down" || how == "tap") {
    for (auto& e : down) SDL_PushEvent(&e);
  }
  if (how == "up") {
    for (auto& e : up) SDL_PushEvent(&e);
  } else if (how == "tap") {
    for (auto& e : up) delayed_.push_back({frame_ + 2, e});
  }
  *reply = "{\"ok\":true}";
}

// `vpad attach [name] [physical]` | `vpad detach [n]` | `vpad button <name> down|up [n]` | `vpad axis <name> <value> [n]` -- SDL virtual game
// controllers inside this process (the pad gates of docs/U3_INTEG.md): they come back through the real path (SDL device event ->
// open_pad -> router -> ImGui's polling / the session), unlike the `input pad` verb, which only injects an SDL event.
std::string DesktopApp::vpad_command(const std::vector<std::string>& w) {
#if SDL_VERSION_ATLEAST(2, 24, 0)
  const std::string op = w.size() > 1 ? w[1] : "";
  auto nth = [&](size_t i) -> SDL_Joystick* {
    const size_t k = w.size() > i ? size_t(std::atoi(w[i].c_str())) : 0;
    if (k >= vpads_.size()) return nullptr;
    auto it = pads_.find(vpads_[k]);
    if (it != pads_.end()) return SDL_GameControllerGetJoystick(it->second);
    auto jt = vpad_joy_.find(vpads_[k]);   // [v22-polish-2] a `physical` one the host did not open (key-scripted run)
    return jt == vpad_joy_.end() ? nullptr : jt->second;
  };
  if (op == "attach") {
    const std::string name = w.size() > 2 ? w[2] : std::string("U3 virtual pad");
    SDL_VirtualJoystickDesc d;
    SDL_zero(d);
    d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    d.naxes = SDL_CONTROLLER_AXIS_MAX;
    d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    d.axis_mask = (1u << SDL_CONTROLLER_AXIS_MAX) - 1u;
    d.button_mask = (1u << SDL_CONTROLLER_BUTTON_MAX) - 1u;
    d.name = name.c_str();
    const int idx = SDL_JoystickAttachVirtualEx(&d);
    if (idx < 0) return std::string("{\"ok\":false,\"error\":") + quote(SDL_GetError()) + "}";
    const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(idx);
    vpads_.push_back(id);
    if (w.size() > 3 && w[3] == "physical") {
      // [v22-polish-2] F-1: this one stands in for an owner's real pad (a key-scripted run must ignore it); the test
      // drives it through its own handle, because the host may never open it
      vpads_physical_.push_back(id);
      if (SDL_Joystick* j = SDL_JoystickOpen(idx)) vpad_joy_[id] = j;
    }
    return "{\"ok\":true,\"n\":" + std::to_string(vpads_.size() - 1) + "}";   // the device event opens it on the next poll
  }
  if (op == "button" && w.size() > 3) {
    SDL_Joystick* j = nth(4);
    const SDL_GameControllerButton b = SDL_GameControllerGetButtonFromString(w[2].c_str());
    if (!j || b == SDL_CONTROLLER_BUTTON_INVALID) return "{\"ok\":false,\"error\":\"no such pad (not opened yet?) or button\"}";
    SDL_JoystickSetVirtualButton(j, int(b), w[3] == "down" ? 1 : 0);
    return "{\"ok\":true}";
  }
  if (op == "axis" && w.size() > 3) {
    SDL_Joystick* j = nth(4);
    const SDL_GameControllerAxis a = SDL_GameControllerGetAxisFromString(w[2].c_str());
    if (!j || a == SDL_CONTROLLER_AXIS_INVALID) return "{\"ok\":false,\"error\":\"no such pad or axis\"}";
    SDL_JoystickSetVirtualAxis(j, int(a), Sint16(std::clamp(std::atoi(w[3].c_str()), -32768, 32767)));
    return "{\"ok\":true}";
  }
  if (op == "detach") {
    const size_t k = w.size() > 2 ? size_t(std::atoi(w[2].c_str())) : 0;
    if (k >= vpads_.size()) return "{\"ok\":false,\"error\":\"no such pad\"}";
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
      if (SDL_JoystickGetDeviceInstanceID(i) == vpads_[k]) {
        if (auto jt = vpad_joy_.find(vpads_[k]); jt != vpad_joy_.end()) {   // [v22-polish-2]
          SDL_JoystickClose(jt->second);
          vpad_joy_.erase(jt);
        }
        vpads_physical_.erase(std::remove(vpads_physical_.begin(), vpads_physical_.end(), vpads_[k]), vpads_physical_.end());
        SDL_JoystickDetachVirtual(i);
        vpads_.erase(vpads_.begin() + long(k));
        return "{\"ok\":true}";
      }
    }
    return "{\"ok\":false,\"error\":\"not found\"}";
  }
  return "{\"ok\":false,\"error\":\"vpad attach [name] | vpad button <name> down|up [n] | vpad axis <name> <value> [n] | vpad detach [n]\"}";
#else
  (void)w;
  return "{\"ok\":false,\"error\":\"SDL < 2.24: no virtual joysticks\"}";
#endif
}

std::string DesktopApp::command(const std::string& raw) {
  std::string line = raw;
  if (!line.empty() && line[0] == '{') {   // {"cmd":"shot","arg":"room"}
    app::json::Value v;
    if (!app::json::parse(line, v) || !v.is_object()) return "{\"ok\":false,\"error\":\"bad json\"}";
    const app::json::Value* c = v.find("cmd");
    const app::json::Value* a = v.find("arg");
    line = (c ? c->as_string() : std::string());
    if (a && a->is_string() && !a->as_string().empty()) line += " " + a->as_string();
    if (a && a->is_number()) line += " " + std::to_string(a->as_int());
  }
  const std::vector<std::string> w = split_ws(line);
  if (w.empty()) return "{\"ok\":false,\"error\":\"empty\"}";
  const std::string& verb = w[0];
  if (verb == "ping") return "{\"ok\":true}";
  if (verb == "state") return state_json();
  if (verb == "session") return std::string("{\"ok\":true,\"session\":") + session_json() + "}";
  if (verb == "events") {
    const uint64_t since = w.size() > 1 ? std::strtoull(w[1].c_str(), nullptr, 10) : 0;
    std::string out = "{\"ok\":true,\"events\":[";
    bool first = true;
    for (const auto& e : events_) {
      if (e.seq <= since) continue;
      out += std::string(first ? "" : ",") + "{\"seq\":" + std::to_string(e.seq) + ",\"t\":" + std::to_string(e.t) +
             ",\"event\":" + quote(e.event) + ",\"detail\":" + (e.detail_json.empty() ? "{}" : e.detail_json) + "}";
      first = false;
    }
    return out + "],\"next\":" + std::to_string(event_seq_) + "}";
  }
  if (verb == "shot") {
    std::string safe;
    for (char ch : (w.size() > 1 ? w[1] : std::string("shot"))) {
      if (std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-') safe.push_back(ch);
    }
    pending_shot_ = shot_path(safe.empty() ? "shot" : safe);
    return "";   // deferred: answered after the next frame is drawn
  }
  if (verb == "vpad") return vpad_command(w);
  if (verb == "gcpad") {   // [3.7 Q-KOL] the TEST app on iOS: a controller through SDL's own MFi driver (input_kind.h g_gcpad_command)
    const auto f = g_gcpad_command.load();
    return f != nullptr ? f(line) : std::string("{\"ok\":false,\"error\":\"gcpad: the iOS TEST app only\"}");
  }
  if (verb == "touch" && w.size() > 1) {   // [3.7 Q-CUBUK] `touch tune ...` (ui/ui_input.h touch_tune_command): a TEST app only
    std::string rest;
    for (size_t i = 2; i < w.size(); ++i) rest += w[i] + " ";
    if (app::kLiveChannel || w[1] != "tune" || !touch_tune_command(rest)) return "{\"ok\":false,\"error\":\"touch tune [mode=ring|drag] [r=MM] [dead=X] [release=X] [lift=stay|fade] [start=MM] [turn=MM] [buttons=X] [gap=MM] | reset (a TEST app)\"}";
    return "{\"ok\":true,\"tune\":" + touch_tune_json() + "}";
  }
  if (verb == "touch") return touch_json();   // [MUI-2]
  if (verb == "items") {   // [AND-FIX1] phone tests: every named item of the last drawn frame in framebuffer pixels (the recording starts with the first call)
    ui::record_items(true);
    std::string o = "{\"ok\":true,\"items\":[";
    char b[160];
    bool first = true;
    for (const ui::ItemRec& r : ui::frame_items()) {
      std::snprintf(b, sizeof b, "[%.1f,%.1f,%.1f,%.1f,%d,%d]", double(r.x0), double(r.y0), double(r.x1), double(r.y1), r.enabled ? 1 : 0, r.scrolled ? 1 : 0);
      o += std::string(first ? "" : ",") + "{\"n\":" + quote(r.name) + ",\"r\":" + b + "}";
      first = false;
    }
    return o + "]}";
  }
  if (verb == "filter") return filter_command(w);   // [v3-upscale]
  if (verb == "voice" && (w.size() == 1 || w[1] == "ptt" || w[1] == "status")) return voice_.command(w);   // [v3-voice]
  if (verb == "input") {
    std::string reply;
    push_synthetic(w, &reply);
    return reply;
  }
  if (verb == "action" && w.size() > 1) {
    const auto k = action_by_name(w[1]);
    if (!k) return "{\"ok\":false,\"error\":\"unknown action\"}";
    UiAction a = make_action(*k);
    // action <name> [value] [text]  |  action <name> <text>   (a first argument that is not a number is text)
    if (w.size() > 2) {
      char* end = nullptr;
      const long v = std::strtol(w[2].c_str(), &end, 10);
      if (end != nullptr && *end == '\0') {
        a.value = int(v);
        if (w.size() > 3) a.text = rest_after(line, 3);
        if (*k == UiActionKind::PlaceBet && w.size() > 3) {   // [BAHIS2] action place_bet VALUE ALIVE_MASK [AT]: the mask a UI pick carries
          a.index = std::atoi(w[3].c_str());
          a.text = w.size() > 4 ? w[4] : std::string();   // [3.6 D-KAHIN] the pick's tick of the round (SetBet `at`)
        }
      } else {
        a.text = rest_after(line, 2);
      }
    }
    if (*k == UiActionKind::JoinRoom && w.size() > 3) {   // action join_room <room_id> <server>
      a.text = w[2];
      a.text2 = w[3];
      a.value = 0;
    }
    app_->apply(a);
    return "{\"ok\":true}";
  }
  if (verb == "stub") {
#if BLT2_SESSION_STUB
    if (!session_) return "{\"ok\":false,\"error\":\"no session\"}";
    // the rest of the line is the argument (task E: `stub ok press 1`; one-word arguments stay as they were)
    const std::string sv = w.size() > 1 ? w[1] : "", sa = w.size() > 2 ? rest_after(line, 2) : "";
    if (emu_thread_)   // [T2-17] the stub lives on the emulation thread: its verb runs there, between two steps
      return emu_thread_->call([sv, sa](session::EngineSession& s) { return session::stub::command(&s, sv, sa); });
    return session::stub::command(session_.get(), sv, sa);
#else
    return "{\"ok\":false,\"error\":\"not a stub build\"}";
#endif
  }
  if (verb == "quit") {
    app_->apply(make_action(UiActionKind::Quit));
    return "{\"ok\":true}";
  }
  if (verb == "window" && w.size() > 1) {   // [sw2d-s2] tests: minimise / restore (pacing and vsync with a hidden window)
    if (w[1] == "minimize") SDL_MinimizeWindow(sdl_.window());
    else if (w[1] == "restore") SDL_RestoreWindow(sdl_.window());
    else if (w[1] == "unseen") test_force_seen_ = 1;   // [at1-8] AT1-8 reproducer: the window counts as not seen (as covered /
    else if (w[1] == "shown") test_force_seen_ = 2;    //   locked), as seen whatever the probe says (a covered test window),
    else if (w[1] == "seen") test_force_seen_ = 0;     //   or as the probe says again
    else if (w[1] == "front") presence_detail::window_order_front(sdl_.window());   // [MAC-60SLOW] no focus change
    else return "{\"ok\":false,\"error\":\"window minimize|restore|front|unseen|shown|seen\"}";
    host_event("window", "{\"op\":" + quote(w[1]) + "}");
    return "{\"ok\":true,\"flags\":" + std::to_string(SDL_GetWindowFlags(sdl_.window())) + "}";
  }
#if defined(__ANDROID__) || BLT2_GL_SAME_WINDOW
  if (verb == "render_reset") {   // [AND-3] tests: the event SDL sends when the GL context was lost (host event render_reset)
    SDL_Event e{};
    e.type = SDL_RENDER_DEVICE_RESET;
    SDL_PushEvent(&e);
    return "{\"ok\":true}";
  }
#endif
  app_->post_command(line);   // AppMachine verbs: host, join, start, leave, ui ..., ui_size, single, party_add, ...
  return "{\"ok\":true,\"queued\":true}";
}

void DesktopApp::serve_port() {
  for (auto& r : port_.take()) {
    const std::string reply = command(r->line);
    if (reply.empty()) shot_waiters_.push_back(r);
    else r->answer(reply);
  }
}

// ───────────────────────────────────────────── [v3-upscale] display filter ─────────────────────────────────────────────
//
// The player picks a filter in Ayarlar > Ekran -> AppRequests::display_filter{f, check} -> apply_filter: the window is
// rebuilt in the GL present mode (sdl_host.h) and the filter drawn from the next frame on, behind the board when no
// match is on screen; present::FilterGuard measures 3 s and the result goes to the app (it saves only a passed
// filter). In play the guard watches the session's FPS and goes back to Standard after 10 s under 59.5. Standard in a
// running session keeps the GL window (the presenter's nearest, the same picture) and returns to the SDL_Renderer when
// the session ends, so no window is rebuilt in the middle of a match.

present::FilterOffer DesktopApp::filter_offer_now() const {
  present::FilterOfferInput fi;
  fi.build_offered = present::offered_filters();
  fi.gl_possible = sdl_.filters_possible();
  fi.gl_failed = !filter_unavailable_.empty();
  fi.gl_renderer = sdl_.gl_renderer();
  fi.unfit_env = filter_unfit_env_;
  return present::filter_offer(fi);
}

void DesktopApp::filter_init() {
  if (const char* u = std::getenv("BLT2_FILTER_UNFIT"); u != nullptr) filter_unfit_env_ = u;   // [AND-15] test knob
  if (const char* sf = std::getenv("BLT2_SHOT_AT_FRAMES"); sf != nullptr && *sf != '\0') {   // test knob (see frame())
    std::stringstream ss(sf);
    std::string item;
    while (std::getline(ss, item, ',')) {
      if (!item.empty()) shot_frames_.push_back(std::strtoull(item.c_str(), nullptr, 10));
    }
    std::sort(shot_frames_.begin(), shot_frames_.end());
  }
  if (const char* sc = std::getenv("BLT2_FILTER_SCALE"); sc != nullptr && *sc != '\0') filter_scale_ = std::atoi(sc);
  if (const char* ld = std::getenv("BLT2_FILTER_TEST_LOAD_MS"); ld != nullptr && *ld != '\0') filter_load_ms_ = std::atof(ld);
  filter_rate_only_ = std::getenv("BLT2_FILTER_WATCHDOG_RATE_ONLY") != nullptr;   // [V3U-2] test knob (control runs)
  if (const char* gl = std::getenv("BLT2_FILTER_TEST_GPU_LOAD"); gl != nullptr && *gl != '\0') {   // [V3U-2] test knob
    filter_gpu_load_ = std::max(0, std::atoi(gl));
    sdl_.set_filter_test_gpu_load(filter_gpu_load_);
  }
  DisplayFilter f = app_->display_filter();
  if (const char* forced = std::getenv("BLT2_DISPLAY_FILTER"); forced != nullptr && *forced != '\0') {
    std::string name = forced;
    const size_t colon = name.find(':');
    if (colon != std::string::npos) {
      filter_scale_ = std::atoi(name.substr(colon + 1).c_str());
      name = name.substr(0, colon);
    }
    DisplayFilter ff = DisplayFilter::Standard;
    if (display_filter_from_string(name, &ff)) {
      f = ff;
      filter_forced_ = true;
      std::fprintf(stderr, "[host] BLT2_DISPLAY_FILTER=%s: display filter %s forced (test run: no check%s)\n", forced,
                   to_string(f), std::getenv("BLT2_FILTER_WATCHDOG") ? "" : ", no watchdog");
    }
  }
  if (f != DisplayFilter::Standard) apply_filter(f, false, filter_forced_ ? "forced" : "saved");
}

// [3.7 Y-OYUNFILTRE] ruling 379: the in-game menu can turn a filter on in the middle of a match. Where the emulation shares this thread
// (Windows, Linux) a late frame makes every other player of a room wait, so what a filter needs is made before the match: in an open GL mode
// its programs, else (a room) the GL mode's window with them, hidden, beside the Renderer window (SdlHost::park_gl); the choice then only shows
// it. Where the emulation has its own thread (macOS, Android) a first choice builds them in the match: the picture stands still for that
// moment, the game does not. Test knob BLT2_FILTER_PARK=1 (prepare also with the emulation thread) / 0 (never; the rebuild of before).
fs::path DesktopApp::filter_prepare_mark() const {
  return fs::u8path(app_->data_dirs().root.empty() ? "." : app_->data_dirs().root) / "filter_prepare.mark";
}

void DesktopApp::filter_prepare_session(const session::SessionConfig& cfg, bool emu_thread) {
  const bool room = cfg.kind == session::SessionKind::RoomHost || cfg.kind == session::SessionKind::RoomClient;
  const char* pk = std::getenv("BLT2_FILTER_PARK");
  const bool never = pk != nullptr && std::strcmp(pk, "0") == 0, always = pk != nullptr && std::strcmp(pk, "1") == 0;
  filter_no_rebuild_ = room && !emu_thread && !never;
  if (cfg.headless || never) return;
  const present::FilterOffer fo = filter_offer_now();
  const uint8_t want = uint8_t(fo.offered & ~fo.unfit & ~present::filter_bit(DisplayFilter::Standard));
  if (!fo.available || want == 0) return;
  double ms = 0;
  if (sdl_.gl_mode()) {
    const uint8_t bad = sdl_.warm_filters(want, &ms);
    std::fprintf(stderr, "[filter] before the match: the programs of 0x%02x are ready (%.1f ms%s)\n", unsigned(want & ~bad), ms,
                 bad != 0 ? "; some did not build" : "");
    host_event("display_filter", "{\"op\":\"warm\",\"filters\":" + std::to_string(want & ~bad) + ",\"ms\":" + std::to_string(ms) + "}");
    return;
  }
  if (!filter_no_rebuild_ && !always) return;
  // a graphics driver that ends the process here would do so before every match: the mark of an attempt that never came back turns it off
  const fs::path mark = filter_prepare_mark();
  std::error_code ec;
  if (fs::exists(mark, ec)) {
    std::fprintf(stderr, "[filter] before the match: not prepared (an earlier attempt ended the app: %s)\n", mark.u8string().c_str());
    return;
  }
  std::string err;
  std::ofstream(mark, std::ios::binary).put('1');
  const bool ok = sdl_.park_gl(want, &ms, &err);
  fs::remove(mark, ec);
  std::fprintf(stderr, "[filter] before the match: the filter window is %s (%.1f ms)%s%s\n", ok ? "ready" : "NOT ready", ms, ok ? "" : ": ", err.c_str());
  host_event("display_filter", std::string("{\"op\":\"park\",\"ok\":") + (ok ? "true" : "false") + ",\"ms\":" + std::to_string(ms) + ",\"error\":" +
                                   quote(err) + "}");
}

void DesktopApp::apply_filter(DisplayFilter f, bool check, const char* why) {
  if (sdl_.gl_suspended()) {   // [3.7 Q-IOS5] iOS, hidden: no OpenGL call may be made; done on the first frame after the return
    filter_later_ = FilterLater{f, check, why};
    return;
  }
  const double now = platform_->now_s();
  filter_checking_ = DisplayFilter::Standard;
  if (f == DisplayFilter::Standard) {
    filter_guard_.stop();
    sdl_.set_display_filter(DisplayFilter::Standard);
    if (sdl_.gl_mode()) {
      if (session_) {
        renderer_back_pending_ = true;   // never a window rebuild in the middle of a session
      } else {
        std::string err;
        sdl_.set_present_mode(PresentMode::Renderer, &err);
      }
    }
    host_event("display_filter", std::string("{\"op\":\"standard\",\"why\":") + quote(why) + ",\"mode\":" +
                                     quote(sdl_.gl_mode() ? "gl" : "renderer") + "}");
    return;
  }
  if ((present::offered_filters() & (1u << unsigned(f))) == 0) {
    filter_report(app::DisplayFilterReport::Kind::Unavailable, f, 0, "not offered by this build");
    return;
  }
  if (!filter_forced_ && (filter_offer_now().unfit & present::filter_bit(f)) != 0) {
    // [AND-15] greyed on this device (measured never to fit, filter_offer.cpp; or BLT2_FILTER_UNFIT): Standart, no check.
    // The UI cannot pick it; this is the saved value at start (or a scripted action). No note: the row already shows why.
    filter_perf_.note("greyed on this device, Standart:", f, sdl_.gl_renderer());
    host_event("display_filter", std::string("{\"op\":\"unfit\",\"filter\":") + quote(to_string(f)) + ",\"why\":" + quote(why) +
                                     ",\"renderer\":" + quote(sdl_.gl_renderer()) + "}");
    if (sdl_.gl_mode() || sdl_.display_filter() != DisplayFilter::Standard) apply_filter(DisplayFilter::Standard, false, "unfit");
    return;
  }
  if (!sdl_.gl_mode()) {
    std::string err;
    if (!sdl_.filters_possible()) err = "no GL with this video driver (headless / dummy)";
    else if (session_ && filter_no_rebuild_ && !sdl_.gl_parked()) {   // [Y-OYUNFILTRE] not now; after the match the choice works as before
      filter_report(app::DisplayFilterReport::Kind::Unavailable, f, 0, "the filter window could not be prepared before this match");
      return;
    }
    else sdl_.set_present_mode(PresentMode::Gl, &err);
    if (session_ && sdl_.gl_mode()) {   // [Y-OYUNFILTRE]
      first_frame_ = FirstFrame{true, now, platform_->now_s()};
      std::fprintf(stderr, "[filter] chosen in the match: the window changed in %.1f ms (emulation %s)\n", sdl_.last_switch_ms(),
                   emu_thread_ ? "on its own thread: it did not wait" : "on this thread");
    }
    if (!sdl_.gl_mode()) {
      filter_unavailable_ = err.empty() ? "GL present mode failed" : err;
      filter_report(app::DisplayFilterReport::Kind::Unavailable, f, 0, filter_unavailable_);
      return;
    }
  }
  filter_unavailable_.clear();
  renderer_back_pending_ = false;
  sdl_.set_display_filter(f, filter_scale_);
  if (check) {
    filter_checking_ = f;
    filter_guard_.begin_check(now);
    filter_perf_.check_start(now, f);   // [AND-15]
  } else if (filter_forced_ && std::getenv("BLT2_FILTER_WATCHDOG") == nullptr) {
    filter_guard_.stop();
  } else {
    filter_guard_.watch(now);
  }
  host_event("display_filter", std::string("{\"op\":") + quote(check ? "check" : "on") + ",\"filter\":" + quote(to_string(f)) +
                                   ",\"why\":" + quote(why) + ",\"scale\":" + std::to_string(filter_scale_) + ",\"rebuilds\":" +
                                   std::to_string(sdl_.rebuilds()) + "}");
}

void DesktopApp::filter_report(app::DisplayFilterReport::Kind k, DisplayFilter f, double fps, const std::string& detail) {
  app::DisplayFilterReport r;
  r.kind = k;
  r.filter = f;
  r.fps = float(fps);
  r.detail = detail;
  app_->on_display_filter(r);
  char b[64];
  std::snprintf(b, sizeof b, "%.2f", fps);
  host_event("display_filter", std::string("{\"op\":") + quote(app::to_string(k)) + ",\"filter\":" + quote(to_string(f)) +
                                   ",\"fps\":" + b + ",\"detail\":" + quote(detail) + "}");
}

void DesktopApp::filter_after_present(const UiFrameInput& in) {
  present::FrameSample smp;
  smp.now_s = present_t0_;
  smp.visible = sdl_.visible();
  if (session_ && (in.state == AppState::Match || in.state == AppState::MatchMenu)) {
    const session::SessionStats& st = session_->stats();
    smp.session = true;   // [Y-OYUNFILTRE] a check started in the in-game menu measures only played frames of this game
    smp.session_live = session_->phase() == session::SessionPhase::InGame && !in.match.paused &&
                       st.relay_state != "stalled" && st.relay_state != "connecting";
    smp.session_frames = guard_session_frames(emu_thread_ != nullptr, st.frames, frame_);   // [T217FIX-1]
    guard_frames_ = smp.session_frames;
    // [3.5 KUCUK-4, ruling 261] the watchdog judges only normal play: not the round's end sequence, the round-end screen
    // (the Son An clips), a replay not at 1x, a spectator's catch-up, or a window nobody sees
    present::PlayPhase ph;
    ph.round_decided = in.match.ram.valid && in.match.ram.decided;
    ph.round_end_screen = in.match.ok_wait.active;
    ph.fast = in.match.spect.catching_up ||
              (in.match.kind == MatchKind::Replay &&
               (in.replay.player.speed > 1 || in.replay.player.seeking || in.replay.player.paused || in.replay.player.ended));
    ph.hidden = !window_presence_.seen;
    smp.not_play = present::not_play_of(ph);
  }
  // [V3U-2] this device's cost of the frame (and the filter's GPU time when it is drawn). Test knob
  // BLT2_FILTER_WATCHDOG_RATE_ONLY=1: no cost reported, so the watchdog keeps the rate-only rule of the first version
  // (the stall gate's control run)
  if (!filter_rate_only_) {
    smp.local_ms = frame_local_ms_;
    if (sdl_.gl_mode() && sdl_.display_filter() != DisplayFilter::Standard) smp.gpu_ms = sdl_.present_timing().gpu_ms;
  }
  if (std::string why; sdl_.take_filter_build_failed(&why)) {   // [CILA-MAC HQX-3] the shader did not build: say so, do not pretend
    const DisplayFilter f = sdl_.display_filter();
    std::fprintf(stderr, "[host] display filter %s turned off: %s\n", to_string(f), why.c_str());
    filter_perf_.note("shader build failed, Standart:", f, "");   // [AND-15]
    filter_report(app::DisplayFilterReport::Kind::BuildFailed, f, 0, why);
    apply_filter(DisplayFilter::Standard, false, "build_failed");
    return;
  }
  const present::GuardEvent ev = filter_guard_.on_frame(smp);
  if (present::FilterGuard::SkippedRun sk; filter_guard_.take_skipped(&sk) && sk.seconds() >= 0.5) {
    // [KUCUK-4] what the frames the watchdog did not judge cost (one line per run of half a second or more: the round end, ...)
    std::fprintf(stderr, "[filter] not judged (%s): %s %.1f s, %llu DS frames (room %.2f FPS), own cost mean/max %.1f/%.1f ms "
                 "(budget %.1f ms): the watchdog counts only played frames\n", present::not_play_text(sk.why).c_str(),
                 to_string(sdl_.display_filter()), sk.seconds(), (unsigned long long)sk.ds_frames, sk.room_fps(), sk.cost_mean_ms,
                 sk.cost_max_ms, filter_guard_.frame_budget_ms());
  }
  switch (ev) {
    case present::GuardEvent::None: break;
    case present::GuardEvent::CheckPassed: {
      const DisplayFilter f = filter_checking_;
      filter_checking_ = DisplayFilter::Standard;
      filter_perf_.check_end(smp.now_s, "passed", f, filter_guard_.measured_fps());   // [AND-15]
      if (filter_guard_.check_room_slow())   // [Y-OYUNFILTRE]
        std::fprintf(stderr, "[filter] the room ran at %.2f FPS during the check, this device's own frame cost %.1f ms is inside the budget: not its fault\n",
                     filter_guard_.measured_fps(), filter_guard_.check_cost_ms());
      if (!session_) {   // a GL mode that works: a mark of an earlier failed attempt no longer holds
        std::error_code ec;
        fs::remove(filter_prepare_mark(), ec);
      }
      filter_report(app::DisplayFilterReport::Kind::CheckPassed, f, filter_guard_.measured_fps());
      break;
    }
    case present::GuardEvent::CheckFailed:
    case present::GuardEvent::CheckNotMeasured: {
      const DisplayFilter f = filter_checking_;
      filter_perf_.check_end(smp.now_s, ev == present::GuardEvent::CheckNotMeasured ? "not_measured" : "failed", f,
                             filter_guard_.measured_fps());   // [AND-15]
      filter_report(ev == present::GuardEvent::CheckNotMeasured ? app::DisplayFilterReport::Kind::NotMeasured
                                                                : app::DisplayFilterReport::Kind::CheckFailed,
                    f, filter_guard_.measured_fps());
      apply_filter(app_->display_filter(), false, "check_failed");   // the saved one again (the app did not change it)
      break;
    }
    case present::GuardEvent::WatchdogFired: {
      const DisplayFilter f = sdl_.display_filter();
      char why[96];
      std::snprintf(why, sizeof why, "local frame cost %.1f ms > budget %.1f ms", filter_guard_.local_cost_ms(),
                    filter_guard_.frame_budget_ms());
      filter_perf_.watchdog(smp.now_s, f, filter_guard_.measured_fps(), filter_guard_.local_cost_ms(),
                            filter_guard_.frame_budget_ms());   // [AND-15]
      filter_report(app::DisplayFilterReport::Kind::WatchdogOff, f, filter_guard_.measured_fps(),
                    filter_guard_.local_cost_ms() >= 0 ? std::string(why) : std::string());
      apply_filter(DisplayFilter::Standard, false, "watchdog");
      break;
    }
  }
  if (filter_later_ && !sdl_.gl_suspended()) {   // [3.7 Q-IOS5]
    const FilterLater l = *filter_later_;
    filter_later_.reset();
    apply_filter(l.filter, l.check, l.why.c_str());
  }
  if (renderer_back_pending_ && !session_ && !sdl_.gl_suspended()) {
    renderer_back_pending_ = false;
    if (sdl_.gl_mode() && sdl_.display_filter() == DisplayFilter::Standard) {
      std::string err;
      sdl_.set_present_mode(PresentMode::Renderer, &err);
      host_event("display_filter", "{\"op\":\"renderer_again\"}");
    }
  }
}

// ── [3.7 Q-IOS5] BLT2_FILTER_MEASURE: every filter's cost on this device (filter_measure.h) ──

bool DesktopApp::measure_session(session::SessionConfig* cfg) {
  const fs::path root = fs::u8path(app_->data_dirs().root.empty() ? "." : app_->data_dirs().root);
  cfg->save_path = (root / "filter-measure-tmp" / "speed.sav").u8string();   // never the player's own save
  measure_.set_output((root / "filter_measure.jsonl").u8string());
  return speedtest_workload(cfg);
}

void DesktopApp::measure_frame(const UiFrameInput& in) {
  FilterMeasure::Frame f;
  f.now_s = present_t0_;
  f.home = in.state == AppState::Home;
  f.in_session = session_ != nullptr;
  f.battle = session_ && in.state == AppState::Match && in.match.ram.valid && in.match.ram.n_players == 8 && !in.match.ram.decided &&
             !in.match.ok_wait.active && window_presence_.seen;
  f.ds_frames = session_ ? session_->stats().frames : 0;
  f.k = sdl_.present_timing().xbrz_scale;
  f.cost_ms = frame_local_ms_;
  f.present_ms = filter_frames_.empty() ? -1 : filter_frames_.back().present_ms;
  if (sdl_.gl_mode()) {
    if (sdl_.display_filter() != DisplayFilter::Standard) f.gpu_ms = sdl_.present_timing().gpu_ms;
    f.finish_ms = sdl_.present_timing().finish_ms;
  }
  if (f.in_session)
    measure_.device("{\"fb\":[" + std::to_string(sdl_.fb_w()) + "," + std::to_string(sdl_.fb_h()) + "],\"ds\":[" + std::to_string(sdl_.ds_rect().w) +
                    "," + std::to_string(sdl_.ds_rect().h) + "],\"emu_thread\":" + (emu_thread_ ? "true" : "false") + "}");
  switch (measure_.frame(f)) {
    case FilterMeasure::Do::Nothing: break;
    case FilterMeasure::Do::StartSingle: app_->post_command("single_menu"); break;
    case FilterMeasure::Do::SetFilter:
      sdl_.set_gpu_finish(false);
      filter_forced_ = true;   // no check, no watchdog, nothing saved
      apply_filter(measure_.filter(), false, "measure");
      break;
    case FilterMeasure::Do::FinishOn: sdl_.set_gpu_finish(true); break;
    case FilterMeasure::Do::End: {
      sdl_.set_gpu_finish(false);
      filter_forced_ = false;
      apply_filter(app_->display_filter(), false, "measure_end");
      app_->post_command("leave");
      break;
    }
  }
}

std::string DesktopApp::filter_json() const {
  std::vector<double> loop, draw, gpu, pres, local;
  for (const FilterFrame& f : filter_frames_) {
    loop.push_back(f.loop_ms);
    draw.push_back(f.draw_ms);
    if (f.gpu_ms >= 0) gpu.push_back(f.gpu_ms);
    pres.push_back(f.present_ms);
    if (f.local_ms >= 0) local.push_back(f.local_ms);
  }
  auto mean = [](const std::vector<double>& v) {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? -1.0 : s / double(v.size());
  };
  auto pct = [](std::vector<double> v, double q) {
    if (v.empty()) return -1.0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(q * double(v.size())))];
  };
  const double now = platform_ ? platform_->now_s() : 0;
  char b[1600];
  std::snprintf(b, sizeof b,
                "{\"mode\":\"%s\",\"filter\":\"%s\",\"checking\":%s,\"checking_filter\":\"%s\",\"check_left_s\":%.2f,"
                "\"watching\":%s,\"guard_fps\":%.2f,\"bad_run_s\":%.2f,\"forced\":%s,\"scale\":%d,\"xbrz_scale\":%d,"
                "\"load_ms\":%.1f,\"rebuilds\":%lld,\"pending_renderer\":%s,\"possible\":%s,\"unavailable\":%s,"
                "\"frames\":%zu,\"loop_ms_mean\":%.3f,\"loop_ms_p95\":%.3f,\"loop_ms_p99\":%.3f,\"draw_ms_mean\":%.3f,"
                "\"gpu_ms_mean\":%.3f,\"gpu_ms_p95\":%.3f,\"present_ms_mean\":%.3f,\"fb\":[%d,%d],"
                "\"gpu_load\":%d,\"local_ms_mean\":%.3f,\"local_ms_p95\":%.3f,\"guard_local_ms\":%.3f,\"guard_local_fps\":%.2f,"
                "\"budget_ms\":%.3f,\"room_slow_not_local\":%s,\"guard_src\":\"%s\",\"guard_frames\":%llu}",
                sdl_.gl_mode() ? "gl" : "renderer", to_string(sdl_.gl_mode() ? sdl_.display_filter() : DisplayFilter::Standard),
                filter_guard_.checking() ? "true" : "false", to_string(filter_checking_), filter_guard_.check_left_s(now),
                filter_guard_.watching() ? "true" : "false", filter_guard_.measured_fps(), filter_guard_.bad_run_s(now),
                filter_forced_ ? "true" : "false", filter_scale_, sdl_.present_timing().xbrz_scale, filter_load_ms_,
                (long long)sdl_.rebuilds(), renderer_back_pending_ ? "true" : "false", sdl_.filters_possible() ? "true" : "false",
                quote(filter_unavailable_).c_str(), filter_frames_.size(), mean(loop), pct(loop, 0.95), pct(loop, 0.99),
                mean(draw), mean(gpu), pct(gpu, 0.95), mean(pres), sdl_.fb_w(), sdl_.fb_h(), filter_gpu_load_, mean(local),
                pct(local, 0.95), filter_guard_.local_cost_ms(), filter_guard_.local_fps(), filter_guard_.frame_budget_ms(),
                filter_guard_.room_slow_not_local() ? "true" : "false", emu_thread_ ? "host" : "session",
                (unsigned long long)guard_frames_);
  return b;
}

// `filter` (status) | `filter load MS` (test: busy time per frame while a filter is drawn) | `filter gpuload N` ([V3U-2]
// test: the filter's GPU passes N more times per frame) | `filter wait MS` ([V3U-2] test: a wait per session frame after
// its cost was taken; main thread) | `filter pace MS` ([T217-R1] the same wait where the pacer waits: the emulation thread's
// when it runs, else the main loop's) | `filter set NAME [check|force]
// [SCALE]` (as the player's choice: check; force = on without a check, as BLT2_DISPLAY_FILTER) | `filter reset_stats`
std::string DesktopApp::filter_command(const std::vector<std::string>& w) {
  if (w.size() >= 3 && w[1] == "load") {
    filter_load_ms_ = std::max(0.0, std::atof(w[2].c_str()));
    host_event("display_filter", "{\"op\":\"test_load\",\"ms\":" + std::to_string(filter_load_ms_) + "}");
    return "{\"ok\":true}";
  }
  if (w.size() >= 3 && w[1] == "wait") {   // [V3U-2] test: a wait per session frame outside the frame's own cost
    filter_wait_ms_ = std::max(0.0, std::atof(w[2].c_str()));
    host_event("display_filter", "{\"op\":\"test_wait\",\"ms\":" + std::to_string(filter_wait_ms_) + "}");
    return "{\"ok\":true}";
  }
  if (w.size() >= 3 && w[1] == "pace") {   // [T217-R1] test: the wait of `wait`, but where the pacer waits (the DS rate drops)
    // With the emulation thread the pacer is that thread's: the wait goes there (the main thread's frame cost stays what it
    // is). Without it the pacer is this loop: the same as `filter wait`.
    const double ms = std::max(0.0, std::atof(w[2].c_str()));
    if (emu_thread_) emu_thread_->set_test_pace_ms(ms);
    else filter_wait_ms_ = ms;
    host_event("display_filter", "{\"op\":\"test_pace\",\"ms\":" + std::to_string(ms) + ",\"on_emu_thread\":" +
                                     (emu_thread_ ? "true" : "false") + "}");
    return "{\"ok\":true}";
  }
  if (w.size() >= 3 && w[1] == "gpuload") {   // [V3U-2] test: the filter's GPU passes N more times per frame (same picture)
    filter_gpu_load_ = std::max(0, std::atoi(w[2].c_str()));
    sdl_.set_filter_test_gpu_load(filter_gpu_load_);
    host_event("display_filter", "{\"op\":\"test_gpu_load\",\"repeat\":" + std::to_string(filter_gpu_load_) + "}");
    return "{\"ok\":true}";
  }
  if (w.size() >= 3 && w[1] == "set") {
    DisplayFilter f = DisplayFilter::Standard;
    if (!display_filter_from_string(w[2], &f)) return "{\"ok\":false,\"error\":\"standard|xbrz|crt|hqx\"}";
    const bool force = w.size() > 3 && w[3] == "force";
    if (w.size() > 4) filter_scale_ = std::atoi(w[4].c_str());
    filter_forced_ = force;
    apply_filter(f, !force && f != DisplayFilter::Standard, force ? "port_force" : "port");
    return "{\"ok\":true,\"display\":" + filter_json() + "}";
  }
  if (w.size() >= 2 && w[1] == "reset_stats") {
    filter_frames_.clear();
    return "{\"ok\":true}";
  }
  return "{\"ok\":true,\"display\":" + filter_json() + "}";
}

// ───────────────────────────────────────────── lifetime ─────────────────────────────────────────────

void DesktopApp::shutdown() {
  if (haptic_ != nullptr) {   // [MUI-2]
    SDL_HapticClose(haptic_);
    haptic_ = nullptr;
  }
  if (!app_ && !ui_ready_) return;
  export_job_.reset();   // [h265] cancels and joins: the emulator is free again, no partial file stays
  speed_job_.reset();    // [3.5 HIZ-KAPI] the same for the speed test (its throw-away folder goes with it)
  analysis_job_.reset(); // [3.7 P-ANALIZ] the same for «Analiz» (no result file is written by a cancelled job)
  if (session_ && app_) {
    // a clean exit is not a crash: the app removes the crash marker when the session ends
    stop_session("quit");
    common::session_ended_by_exit(*app_);
  }
  emu_thread_ = nullptr;   // [T2-17]
  session_.reset();
  if (app_) {
    host_event("host_exit", "{\"frames\":" + std::to_string(frame_) + "}");
    app_->take_requests();
  }
  for (auto& w : shot_waiters_) w->answer("{\"ok\":false,\"error\":\"app exiting\"}");
  shot_waiters_.clear();
  port_.stop();
  voice_.shutdown();   // [v3-voice] BYE to the voice server before the room is left
  sfx_dev_.close();    // [B1]
  app_.reset();     // joins the app's jobs before the services go
  if (lan_) lan_->stop();
  relay_.reset();   // the LAN child keeps running on its own (--idle-exit-secs), as the Rust launcher left it
  lan_.reset();
  lobby_.reset();
  lobby_client_.reset();
  for (auto& [id, c] : pads_) SDL_GameControllerClose(c);
  pads_.clear();
  for (auto& [id, j] : vpad_joy_) SDL_JoystickClose(j);   // [v22-polish-2] the `physical` vpads' own handles
  vpad_joy_.clear();
  sdl_.close();     // backends first, then the ImGui context
  if (ui_ready_) ui::shutdown();
  ui_ready_ = false;
  SDL_Quit();
  AppLog::stop();   // [3.6 A-019] drain the last lines into the file; stderr is the original again
}

int DesktopApp::run(const HostOptions& o) {
  std::string err;
  if (!init(o, &err)) {
    std::fprintf(stderr, "blt2: %s\n", err.c_str());
    shutdown();
    AppLog::stop();   // [3.6 A-019] the error line reaches the file too
    return 1;
  }
  while (frame()) {
  }
  shutdown();
  return 0;
}

}  // namespace blt2::host
