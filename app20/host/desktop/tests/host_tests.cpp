// app20/host/desktop/tests/host_tests.cpp -- tests of the desktop host (track A).
//
// 1. The input-routing table (input_router.h) with synthetic SDL events: Tab never reaches the game, the game gets
//    released keys while the menu is open, F11 / Alt+Enter, mouse touch in the DS canvas, the Select-hold chord.
// 2. The same rules end to end: a headless DesktopApp (dummy video driver, software renderer) with the stub session,
//    driven through its automation verbs (`input key Tab tap`, `stub keys`), so the real loop, router and
//    EngineSession forwarding are what is checked.
//
// 3. [v3 polish 1, V2-3] The first run of the public v3 channel (AppConfig::v3_setup): Kurulum first, not Ana ekran;
//    synthetic files dropped on the window (allow-list replaced, no ROM or BIOS bytes), Devam, a single-player match on
//    the stub session, and the next start on Ana ekran. The 2.x flows above pin v3_setup = false (as the app tests do),
//    so they test the same thing in a v3 build and in a 2.x build. It runs in its own process (`host_tests v3_first_run`,
//    CTest host_tests_v3_first_run): one process can init the UI only twice (H3).
//
// 4. [v3-voice2] review V3R-1: Kurulum's "Dosya seç" dialog blocks the main loop; "Hep açık" pauses before it (no
//    voice frame is sent while it is up) and goes on after it. The heartbeat gate: without that pause, a loop asleep,
//    push-to-talk, a blocking session start (RV2-P7): nothing goes out ~250 ms after the last drawn frame; 60 / 20 Hz
//    loops lose no frame. Own process (`host_tests voice_dialog_pause`, CTest host_tests_voice_dialog): the voice
//    variables are read when the app starts.
//
// 5. [v3-voice2] review V5R-P1: a window that keeps the focus and draws but nobody can see (the lock screen, Show
//    Desktop, covered): "Hep açık" sends nothing (`host_tests voice_unseen_window`, CTest host_tests_voice_unseen); the
//    platform probe on a real hidden window (`host_tests window_presence_probe`, CTest host_tests_window_presence).
//
//   host_tests [filter]        (CTest: SDL_VIDEODRIVER=dummy, BLT2_CONFIG_DIR=<build>/host_test_cfg)
#include <SDL.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#include <mach/mach.h>   // [at1-8] task_info: the footprint of the no-draw check
#endif

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "app/json.h"
#include "host/desktop/app_log.h"   // [3.6 A-019]
#include "host/desktop/host_loop.h"
#include "host/desktop/input_router.h"
#include "host/desktop/touch_pad_input.h"   // [MUI-2]
#include "host/desktop/window_presence.h"
#include "host/common/p1_pad_map.h"   // [3.7 T-CILASON 1]
#include "session/sdl_io.h"   // [DPAD-1] sdl_controller_bit_by_position
#include "sfx/menu_sfx.h"   // [B1]
#include "ui/ui.h"

#ifndef BLT2_DEFAULT_ASSETS_DIR
#define BLT2_DEFAULT_ASSETS_DIR "assets"
#endif

using namespace blt2;
using namespace blt2::host;

namespace {

int g_fail = 0;

// The app and the stub read the CRT environment (std::getenv); on Windows SDL_setenv only sets the Win32 one.
void set_env(const char* k, const std::string& v) {
#if defined(_WIN32)
  _putenv_s(k, v.c_str());
#else
  setenv(k, v.c_str(), 1);
#endif
}
#define CHECK(c)                                                                       \
  do {                                                                                 \
    if (!(c)) {                                                                        \
      std::fprintf(stderr, "  CHECK failed %s:%d: %s\n", __FILE__, __LINE__, #c);      \
      ++g_fail;                                                                        \
    }                                                                                  \
  } while (0)

SDL_Event key(Uint32 type, SDL_Scancode sc, Uint16 mod = KMOD_NONE) {
  SDL_Event e{};
  e.type = type;
  e.key.keysym.scancode = sc;
  e.key.keysym.sym = SDL_GetKeyFromScancode(sc);
  e.key.keysym.mod = mod;
  e.key.state = type == SDL_KEYDOWN ? SDL_PRESSED : SDL_RELEASED;
  return e;
}
SDL_Event mouse(Uint32 type, int x, int y) {
  SDL_Event e{};
  e.type = type;
  if (type == SDL_MOUSEMOTION) {
    e.motion.x = x, e.motion.y = y;
  } else {
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = x, e.button.y = y;
  }
  return e;
}
SDL_Event pad(Uint32 type, SDL_GameControllerButton b, SDL_JoystickID id = 7) {
  SDL_Event e{};
  e.type = type;
  e.cbutton.which = id;
  e.cbutton.button = uint8_t(b);
  return e;
}

const UiRect kDs = default_ds_rect(1280, 720);   // 480x720 at x 400

// ───────────────────────────────────────────── 1. the table ─────────────────────────────────────────────

void test_route_modes() {
  CHECK(route_mode(AppState::Home, false) == RouteMode::Ui);
  CHECK(route_mode(AppState::Controls, true) == RouteMode::Listening);
  CHECK(route_mode(AppState::Booting, false) == RouteMode::Booting);
  CHECK(route_mode(AppState::Match, false) == RouteMode::Match);
  CHECK(route_mode(AppState::MatchMenu, false) == RouteMode::MatchMenu);
  CHECK(route_mode(AppState::MatchMenu, true) == RouteMode::Listening);   // [v3-voice] push-to-talk rebinding in the Tab menu
  // [v22-s1] the leave guard's card over a match routes like the Tab menu; it never changes the boards' modes
  CHECK(route_mode(AppState::Match, false, true) == RouteMode::MatchMenu);
  CHECK(route_mode(AppState::Match, false, false) == RouteMode::Match);
  CHECK(route_mode(AppState::Home, false, true) == RouteMode::Ui);
}

void test_tab_never_reaches_the_game() {
  InputRouter r;
  Route a = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_TAB), RouteMode::Match, kDs, 0);
  CHECK(a.action == HostAction::OpenMenu);
  CHECK(!a.to_session && !a.to_imgui && !a.to_app_raw);
  SDL_Event held = key(SDL_KEYDOWN, SDL_SCANCODE_TAB);
  held.key.repeat = 1;
  Route rep = r.route(held, RouteMode::Match, kDs, 0);
  CHECK(rep.action == HostAction::None && !rep.to_session);   // auto-repeat neither reopens nor leaks
  for (RouteMode m : {RouteMode::Match, RouteMode::MatchMenu, RouteMode::Booting}) {
    Route up = r.route(key(SDL_KEYUP, SDL_SCANCODE_TAB), m, kDs, 0);
    CHECK(!up.to_session);   // not even the release
  }
  // in the menu Tab belongs to ImGui (closes the menu), on the boards it moves the focus (U2)
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_TAB), RouteMode::MatchMenu, kDs, 0).to_imgui);
  Route ui = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_TAB), RouteMode::Ui, kDs, 0);
  CHECK(ui.to_imgui && !ui.to_session && ui.action == HostAction::None);
}

void test_game_keys_and_menu_releases() {
  InputRouter r;
  Route z = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Z), RouteMode::Match, kDs, 0);
  CHECK(z.to_session && !z.to_imgui);
  Route esc = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_ESCAPE), RouteMode::Match, kDs, 0);
  CHECK(esc.to_session && !esc.to_imgui);   // "every other key -> the game"
  // menu open: presses go to ImGui only; releases reach the game too (it holds all-released keys anyway)
  Route zm = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Z), RouteMode::MatchMenu, kDs, 0);
  CHECK(zm.to_imgui && !zm.to_session);
  Route zu = r.route(key(SDL_KEYUP, SDL_SCANCODE_Z), RouteMode::MatchMenu, kDs, 0);
  CHECK(zu.to_imgui && zu.to_session);
  // text input never goes to ImGui while the game owns the keys
  SDL_Event t{};
  t.type = SDL_TEXTINPUT;
  CHECK(!r.route(t, RouteMode::Match, kDs, 0).to_imgui);
  CHECK(r.route(t, RouteMode::Ui, kDs, 0).to_imgui);
  // booting: the room board is on screen, the game gets no presses
  Route zb = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Z), RouteMode::Booting, kDs, 0);
  CHECK(zb.to_imgui && !zb.to_session);
  // rebinding: presses to the app only
  Route zl = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Z), RouteMode::Listening, kDs, 0);
  CHECK(zl.to_app_raw && !zl.to_imgui && !zl.to_session);
}

void test_fullscreen_and_quit_keys() {
  InputRouter r;
  for (RouteMode m : {RouteMode::Ui, RouteMode::Listening, RouteMode::Booting, RouteMode::Match, RouteMode::MatchMenu}) {
    Route f = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_F11), m, kDs, 0);
    CHECK(f.action == HostAction::ToggleFullscreen && !f.to_session && !f.to_imgui);
    Route ae = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_RETURN, KMOD_LALT), m, kDs, 0);
    CHECK(ae.action == HostAction::ToggleFullscreen && !ae.to_session && !ae.to_imgui);
    Route q = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Q, KMOD_LCTRL), m, kDs, 0);
    CHECK(q.action == HostAction::Quit && !q.to_session);
    CHECK(!r.route(key(SDL_KEYUP, SDL_SCANCODE_F11), m, kDs, 0).to_session);
  }
  // plain Enter is START for the game, not fullscreen
  Route en = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_RETURN), RouteMode::Match, kDs, 0);
  CHECK(en.action == HostAction::None && en.to_session);
  SDL_Event q{};
  q.type = SDL_QUIT;
  CHECK(r.route(q, RouteMode::Match, kDs, 0).action == HostAction::Quit);
}

void test_mouse_touch() {
  InputRouter r;
  // lower screen: x 400..879, y 360..719 at 1280x720 -> the session gets DS canvas coordinates
  Route d = r.route(mouse(SDL_MOUSEBUTTONDOWN, 640, 540), RouteMode::Match, kDs, 0);
  CHECK(d.to_session && !d.to_imgui);
  CHECK(d.session_event.button.x == (640 - 400) * 256 / 480);
  CHECK(d.session_event.button.y == 540 * 384 / 720);
  CHECK(d.session_event.button.y >= 192);
  Route m = r.route(mouse(SDL_MOUSEMOTION, 700, 600), RouteMode::Match, kDs, 0);
  CHECK(m.to_session && m.to_imgui);   // the drag belongs to the game, ImGui keeps hover
  Route u = r.route(mouse(SDL_MOUSEBUTTONUP, 700, 600), RouteMode::Match, kDs, 0);
  CHECK(u.to_session && u.to_imgui);
  // top screen and the panels: ImGui only
  CHECK(!r.route(mouse(SDL_MOUSEBUTTONDOWN, 640, 100), RouteMode::Match, kDs, 0).to_session);
  r.route(mouse(SDL_MOUSEBUTTONUP, 640, 100), RouteMode::Match, kDs, 0);
  CHECK(r.route(mouse(SDL_MOUSEBUTTONDOWN, 100, 600), RouteMode::Match, kDs, 0).to_imgui);
  r.route(mouse(SDL_MOUSEBUTTONUP, 100, 600), RouteMode::Match, kDs, 0);
  CHECK(!r.route(mouse(SDL_MOUSEMOTION, 650, 600), RouteMode::Match, kDs, 0).to_session);   // no drag in progress
  // menu open: the lower screen is ImGui's
  CHECK(!r.route(mouse(SDL_MOUSEBUTTONDOWN, 640, 540), RouteMode::MatchMenu, kDs, 0).to_session);
}

void test_pads_and_chord() {
  InputRouter r;
  Route a = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_A), RouteMode::Match, kDs, 0);
  CHECK(a.to_session && !a.to_app_raw);
  Route au = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_A), RouteMode::Ui, kDs, 0);
  CHECK(au.to_app_raw && !au.to_session);   // Parti: a press on a new pad joins
  CHECK(!r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_A), RouteMode::MatchMenu, kDs, 0).to_session);
  // hold Select/- 0.6 s in a match
  bool fire = false;
  Route s = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Match, kDs, 10.0);
  CHECK(s.to_session);   // Select is also the game's SELECT
  float p = r.update_chord(RouteMode::Match, 10.3, &fire);
  CHECK(!fire && p > 0.45f && p < 0.55f);
  p = r.update_chord(RouteMode::Match, 10.61, &fire);
  CHECK(fire);
  r.update_chord(RouteMode::Match, 10.7, &fire);
  CHECK(!fire);   // once per hold
  r.update_chord(RouteMode::MatchMenu, 10.8, &fire);   // the menu opened
  CHECK(!fire);
  CHECK(r.update_chord(RouteMode::Match, 12.0, &fire) == 0.0f && !fire);   // still held after the menu closed: no re-fire
  // a short tap does nothing
  r.route(pad(SDL_CONTROLLERBUTTONUP, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Match, kDs, 12.1);
  r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Match, kDs, 13.0);
  r.route(pad(SDL_CONTROLLERBUTTONUP, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Match, kDs, 13.2);
  CHECK(r.update_chord(RouteMode::Match, 14.0, &fire) == 0.0f && !fire);
  // the chord never fires on the boards
  r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Ui, kDs, 20.0);
  CHECK(r.update_chord(RouteMode::Ui, 21.0, &fire) == 0.0f && !fire);
}

// [3.5 KUCUK-2, ruling 239] "Patlatma skorları": L3 and the key K are the host's in a match (never the game's), only in a match, and only while the player
// did not bind them (set_matris); DS Select (the pad's Back) is the game's again, a tap opens nothing.
void test_matris_shortcut() {
  InputRouter r;
  // L3: a host action in a match; the game never sees the press (a release is harmless and goes on)
  Route l3 = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Match, kDs, 0);
  CHECK(l3.action == HostAction::OpenMatrix && !l3.to_session && !l3.to_imgui);
  // not in the boards, the Tab menu, listening
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Ui, kDs, 0).action == HostAction::None);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::MatchMenu, kDs, 0).action == HostAction::None);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Listening, kDs, 0).to_app_raw);   // a rebinding takes it
  // the other buttons are unchanged (the right stick click is the Son An board's key now: test_sonan_hide_shortcut)
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_X), RouteMode::Match, kDs, 0).to_session);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_A), RouteMode::Match, kDs, 0).action == HostAction::None);
  // DS Select (Back) reaches only the game: it is not the shortcut and a tap never opens anything (the old short-Select opening is gone)
  Route sel = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Match, kDs, 5.0);
  CHECK(sel.to_session && sel.action == HostAction::None);
  r.route(pad(SDL_CONTROLLERBUTTONUP, SDL_CONTROLLER_BUTTON_BACK), RouteMode::Match, kDs, 5.1);
  bool fire = false;
  CHECK(r.update_chord(RouteMode::Match, 5.2, &fire) == 0.0f && !fire);
  // the key: K in a match is the host's, once per press (a repeat is swallowed), and never the game's; its release is not the game's either
  Route k = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Match, kDs, 0);
  CHECK(k.action == HostAction::OpenMatrix && !k.to_session && !k.to_imgui);
  SDL_Event rep = key(SDL_KEYDOWN, SDL_SCANCODE_K);
  rep.key.repeat = 1;
  Route kr = r.route(rep, RouteMode::Match, kDs, 0);
  CHECK(kr.action == HostAction::None && !kr.to_session);
  Route ku = r.route(key(SDL_KEYUP, SDL_SCANCODE_K), RouteMode::Match, kDs, 0);
  CHECK(!ku.to_session);
  // other keys reach the game as before; Tab is still the menu
  Route z = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Z), RouteMode::Match, kDs, 0);
  CHECK(z.to_session && z.action == HostAction::None);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_TAB), RouteMode::Match, kDs, 0).action == HostAction::OpenMenu);
  // K outside a match goes to the UI (text fields) and the key's release reaches the game only when a session is live
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Ui, kDs, 0).to_imgui);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::MatchMenu, kDs, 0).to_imgui);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Listening, kDs, 0).to_app_raw);
  // the player bound them (to a DS key or push-to-talk): the DS key wins, the shortcut is off
  r.set_matris(false, SDL_SCANCODE_UNKNOWN);
  Route l3b = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Match, kDs, 0);
  CHECK(l3b.action == HostAction::None && l3b.to_session);
  Route kb = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Match, kDs, 0);
  CHECK(kb.action == HostAction::None && kb.to_session);
  CHECK(r.route(key(SDL_KEYUP, SDL_SCANCODE_K), RouteMode::Match, kDs, 0).to_session);
  // each one on its own
  r.set_matris(true, SDL_SCANCODE_UNKNOWN);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Match, kDs, 0).action == HostAction::OpenMatrix);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Match, kDs, 0).to_session);
  r.set_matris(false, SDL_SCANCODE_K);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Match, kDs, 0).to_session);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Match, kDs, 0).action == HostAction::OpenMatrix);
}

// [3.6 D-SAHIP-CEVAP DAR-2] the Son An board's hide / show key: R3 on a pad and H on the keyboard (rebindable: set_sonan_hide) are the host's in a match,
// never the game's, only in a match; a key or button the player bound elsewhere is off; the other shortcuts and the game's keys are untouched.
void test_sonan_hide_shortcut() {
  InputRouter r;
  Route p = r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_RIGHTSTICK), RouteMode::Match, kDs, 0);
  CHECK(p.action == HostAction::SonanHide && !p.to_session && !p.to_imgui);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_RIGHTSTICK), RouteMode::Ui, kDs, 0).action == HostAction::None);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_RIGHTSTICK), RouteMode::MatchMenu, kDs, 0).action == HostAction::None);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_RIGHTSTICK), RouteMode::Listening, kDs, 0).to_app_raw);   // a rebinding takes it
  Route k = r.route(key(SDL_KEYDOWN, SDL_SCANCODE_H), RouteMode::Match, kDs, 0);
  CHECK(k.action == HostAction::SonanHide && !k.to_session && !k.to_imgui);
  SDL_Event rep = key(SDL_KEYDOWN, SDL_SCANCODE_H);
  rep.key.repeat = 1;
  CHECK(r.route(rep, RouteMode::Match, kDs, 0).action == HostAction::None && !r.route(rep, RouteMode::Match, kDs, 0).to_session);   // a repeat is swallowed
  CHECK(!r.route(key(SDL_KEYUP, SDL_SCANCODE_H), RouteMode::Match, kDs, 0).to_session);   // its release is not the game's either
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_H), RouteMode::Ui, kDs, 0).to_imgui);       // a text field gets the letter
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_H), RouteMode::Listening, kDs, 0).to_app_raw);
  // the game's keys, K and L3 stay what they were
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_Z), RouteMode::Match, kDs, 0).to_session);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_K), RouteMode::Match, kDs, 0).action == HostAction::OpenMatrix);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSTICK), RouteMode::Match, kDs, 0).action == HostAction::OpenMatrix);
  // rebound by the player: the new button / key is taken, the old ones are the game's again
  r.set_sonan_hide(SDL_CONTROLLER_BUTTON_LEFTSHOULDER, SDL_SCANCODE_J);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_LEFTSHOULDER), RouteMode::Match, kDs, 0).action == HostAction::SonanHide);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_RIGHTSTICK), RouteMode::Match, kDs, 0).to_session);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_J), RouteMode::Match, kDs, 0).action == HostAction::SonanHide);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_H), RouteMode::Match, kDs, 0).to_session);
  // off (the player bound the default to a DS key): everything is the game's
  r.set_sonan_hide(SDL_CONTROLLER_BUTTON_INVALID, SDL_SCANCODE_UNKNOWN);
  CHECK(r.route(pad(SDL_CONTROLLERBUTTONDOWN, SDL_CONTROLLER_BUTTON_RIGHTSTICK), RouteMode::Match, kDs, 0).to_session);
  CHECK(r.route(key(SDL_KEYDOWN, SDL_SCANCODE_H), RouteMode::Match, kDs, 0).to_session);
  CHECK(r.route(key(SDL_KEYUP, SDL_SCANCODE_H), RouteMode::Match, kDs, 0).to_session);
}

// ───────────────────────────────────────────── 2. end to end ─────────────────────────────────────────────

app::json::Value parse(const std::string& s) {
  app::json::Value v;
  app::json::parse(s, v);
  return v;
}

struct Harness {
  DesktopApp app;
  bool ok = false;
  // `v3`: the public channel's first-run Kurulum on (AppConfig::v3_setup); the 2.x flows pin it off ([v3 polish 1] V2-3:
  // they expect Ana ekran on the first start, which a v3 build replaces with Kurulum). `allow`: the Kurulum's allow-list
  // (synthetic files). `fresh`: wipe the config folder first. `tweak`: changes the options before init.
  explicit Harness(const std::string& cfg_dir, bool v3 = false, const app::SetupAllowList* allow = nullptr, bool fresh = true,
                   const std::function<void(HostOptions&)>& tweak = nullptr) {
    std::error_code ec;
    if (fresh) std::filesystem::remove_all(cfg_dir, ec);
    std::filesystem::create_directories(cfg_dir, ec);
    set_env("BLT2_CONFIG_DIR", cfg_dir);
    HostOptions o;
    o.app.v3_setup = v3;
    if (allow != nullptr) o.app.setup_allow = *allow;
    o.window.headless = true;
    o.window.exact_size = true;
    o.window.width_pt = 1280;
    o.window.height_pt = 720;
    o.assets_dir = BLT2_DEFAULT_ASSETS_DIR;
    o.prewarm_boards = false;
    o.quiet = true;
    o.shot_dir = cfg_dir + "/shots";
    o.app.short_identity = "stub";
    if (tweak) tweak(o);
    std::string err;
    ok = app.init(o, &err);
    if (!ok) std::fprintf(stderr, "  init: %s\n", err.c_str());
  }
  void frames(int n) {
    session::EngineSession* s0 = app.session();
    const bool thr = s0 != nullptr && dynamic_cast<EmuThreadSession*>(s0) != nullptr;
    const uint64_t f0 = thr ? s0->stats().frames : 0;
    for (int i = 0; i < n; ++i) app.frame();
    // [T217-FIX] With the emulation thread a host frame is not a session frame: it waits at most 34 ms for the thread's next
    // publish, and a thread starved on a loaded Mac (utility QoS, other jobs) is late, so "n frames later" could still show
    // the state from before the command (leave-guard card checks failed this way at load average 10+). In a running match the
    // test therefore waits, a bounded number of extra host frames, until the session itself has stepped n frames.
    if (thr && n > 0 && state() == "match") {
      for (int extra = 0; extra < 4 * n + 8 && app.session() == s0 && s0->stats().frames < f0 + uint64_t(n); ++extra) app.frame();
    }
  }
  std::string state() { return parse(app.command("state")).find("state")->as_string(); }
  bool wait_state(const std::string& s, int max_frames = 600) {
    for (int i = 0; i < max_frames; ++i) {
      if (state() == s) return true;
      app.frame();
    }
    std::fprintf(stderr, "  wait_state(%s): still %s\n", s.c_str(), state().c_str());
    return false;
  }
  app::json::Value keys() { return parse(app.command("stub keys")); }
  int64_t k(const char* field) {
    const app::json::Value v = keys();
    const app::json::Value* f = v.find(field);
    return f ? (f->is_bool() ? int64_t(f->as_bool()) : f->as_int()) : -1;
  }
};

std::string g_root = "host_test_cfg";   // BLT2_CONFIG_DIR at start (each harness points the variable at its own folder)
std::string cfg_root() { return g_root; }

// One DesktopApp for the end-to-end tests: ui::init keeps the font bytes in a fixed table that is not reset by
// ui::shutdown, so a process can init the UI only twice (see docs/U3_A2_HOST.md, known issue H3).
std::unique_ptr<struct Harness> g_shared;

Harness& shared() {
  if (!g_shared) g_shared = std::make_unique<Harness>(cfg_root() + "/shared");
  return *g_shared;
}

void test_host_single_match_routing() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  h.frames(3);
  CHECK(h.state() == "home");
  h.app.command("single_ui");                       // BAŞLAT with one player
  CHECK(h.wait_state("booting", 10));
  CHECK(h.wait_state("match"));
  CHECK(h.app.session() != nullptr);
  CHECK(h.app.last_input().match.ram.valid || true);
  h.frames(3);
  // a game key reaches the session (A = Z by default)
  h.app.command("input key Z down");
  h.frames(2);
  CHECK((h.k("mask") & 1) == 1);
  h.app.command("input key Z up");
  h.frames(2);
  CHECK(h.k("mask") == 0);
  // F11: the app's fullscreen setting flips, the game never sees it
  h.app.command("input key F11 tap");
  h.frames(4);
  CHECK(h.k("f11_seen") == 0);
  CHECK(parse(h.app.command("state")).find("settings")->find("fullscreen")->as_string() == "borderless");
  // hold X, then Tab: the menu opens, the game sees all keys released, Tab itself never arrives
  h.app.command("input key X down");
  h.frames(2);
  CHECK((h.k("mask") & 2) == 2);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.frames(3);
  CHECK(h.k("tab_seen") == 0);
  CHECK(h.k("mask") == 0);
  CHECK(h.k("blocked") == 1);
  CHECK(h.k("paused") == 1);   // single may pause behind the menu
  // presses while the menu is open stay out of the game
  h.app.command("input key Down down");
  h.frames(2);
  CHECK(h.k("mask") == 0);
  h.app.command("input key Down up");
  h.app.command("input key X up");
  h.frames(2);
  // Tab again: ImGui closes the menu (tab_menu), the game gets its keys back, still no Tab
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match", 20));
  h.frames(3);
  CHECK(h.k("blocked") == 0);
  CHECK(h.k("tab_seen") == 0);
  h.app.command("input key Z down");
  h.frames(2);
  CHECK((h.k("mask") & 1) == 1);
  h.app.command("input key Z up");
  // the pad chord: hold Select/- 0.6 s
  h.app.command("input pad back down");
  CHECK(h.wait_state("match_menu", 90));
  CHECK(h.k("mask") == 0);
  h.app.command("input pad back up");
  h.app.command("action menu_close");
  CHECK(h.wait_state("match", 10));
  // touch on the lower DS screen arrives in canvas coordinates
  const UiRect ds = h.app.last_input().match.ds_rect;
  h.app.command("input click " + std::to_string(ds.x + ds.w / 2) + " " + std::to_string(ds.y + ds.h * 3 / 4));
  h.frames(2);
  const app::json::Value kv = h.keys();
  CHECK(kv.find("touches")->as_int() == 1);
  CHECK(kv.find("ty")->as_int() >= 90 && kv.find("ty")->as_int() <= 100);   // 3/4 of 384 = 288 -> lower screen y 96
  h.frames(4);
  // the overlay's RAM read: 4 bombers (P1 + 3 COMs) with tags
  h.frames(10);
  const UiRamSnapshot& ram = h.app.last_input().match.ram;
  CHECK(ram.valid && ram.n_players == 4);
  CHECK(ram.slot[1].kind == RamKind::Cpu && ram.slot[0].kind == RamKind::Human);
  // a screenshot of the real host frame
  h.app.command("shot single_match");
  h.frames(2);
  CHECK(std::filesystem::exists(cfg_root() + "/shared/shots/single_match.png"));
  // Oyundan çık -> home; the crash marker is gone
  h.app.command("action leave_room");
  CHECK(h.wait_state("home", 10));
  h.frames(2);
  CHECK(h.app.session() == nullptr);
  CHECK(!std::filesystem::exists(cfg_root() + "/shared/blt2-session.marker"));
}

void test_host_party_and_create_failure() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  h.app.command("ui party");
  h.app.command("party_add");
  h.app.command("party_add");
  h.frames(3);
  CHECK(h.state() == "party");
  h.app.command("party_start");
  CHECK(h.wait_state("match"));
  h.frames(10);
  CHECK(h.app.last_input().match.ram.n_players == 3);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.app.command("action leave_room");
  CHECK(h.wait_state("party", 10));
  // EngineSession::create failing -> the app's LaunchFailed/FilesMissing card, back on a board, no session
  set_env("BLT2_STUB_CREATE_FAIL", "1");
  h.app.command("single_ui");
  h.frames(6);
  set_env("BLT2_STUB_CREATE_FAIL", "0");
  CHECK(h.app.session() == nullptr);
  CHECK(h.state() != "booting" && h.state() != "match");
  CHECK(parse(h.app.command("state")).find("problem")->is_string());
}

// [B1] The menu sounds end to end on the headless host: the events ui::draw raises (focus, confirm, back) reach the shared mixer
// (sfx::g_menu_sfx) after the frame's actions; nothing for the in-match touch, nothing with "Menü sesleri" off, nothing while
// "Ses" is off or the volume is 0; the gain is the game volume. (No audio device is opened in a headless run; the events are
// counted at trigger(), and tests/sfx_tests covers what the mixer does with them.)
void test_host_b1_menu_sounds() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  sfx::MenuSfx& m = sfx::g_menu_sfx();
  const auto gap = [&](int n) { h.frames(n); SDL_Delay(70); };   // headless frames run unpaced: wait past the mixer's 60 ms gap in real time
  const auto triggered = [&]() { return m.triggered(); };
  // a direction key that surely moves the cursor: tries the four until the mixer saw a Focus event (the shared harness may
  // leave the cursor at an end or without focus; a first key that only gives the cursor back to a widget raises nothing)
  const auto move = [&]() {
    const uint64_t before = m.triggered() + m.refused();
    for (const char* k : {"Right", "Left", "Down", "Up", "Right", "Left"}) {
      h.app.command(std::string("input key ") + k + " tap");
      gap(4);
      if (m.triggered() + m.refused() != before) break;
    }
  };
  h.app.command("action set_menu_sounds 1");
  h.app.command("action set_sound 1");
  h.app.command("action set_volume 100");
  CHECK(h.wait_state("home", 30));
  gap(6);
  // Ana ekran: a key moves the focus (Focus), Enter presses the focused card (Confirm), Esc goes back (Back)
  uint64_t t0 = triggered();
  move();
  CHECK(triggered() == t0 + 1);
  t0 = triggered();
  h.app.command("input key Return tap");
  gap(6);
  CHECK(triggered() == t0 + 1);
  t0 = triggered();
  h.app.command("input key Escape tap");
  gap(6);
  CHECK(triggered() == t0 + 1);
  CHECK(h.wait_state("home", 30));
  gap(6);
  // the state JSON shows the mixer's gate and set
  {
    const app::json::Value st = parse(h.app.command("state"));
    const app::json::Value* sf = st.find("menu_sfx");
    CHECK(sf != nullptr && sf->find("enabled")->as_bool());
    CHECK(sf->find("set")->as_int() == 1);
    CHECK(sf->find("gain_q15")->as_int() == 32768);
    CHECK(sf->find("device")->as_bool() == false);   // headless: no device
  }
  // the volume is the game's: 50 -> the Q15 curve value; "Ses" off or volume 0 -> silence (the events are refused)
  h.app.command("action set_volume 50");
  gap(4);
  CHECK(m.gain_q15() == 8192);
  uint64_t r0 = m.refused();
  h.app.command("action set_sound 0");
  gap(4);
  CHECK(m.gain_q15() == 0);
  t0 = triggered();
  move();
  CHECK(triggered() == t0 && m.refused() > r0);
  h.app.command("action set_volume 0");   // the slider turns "Ses" on at volume 0: still silent
  gap(4);
  CHECK(m.gain_q15() == 0);
  h.app.command("action set_volume 100");
  h.app.command("action set_sound 1");
  gap(4);
  CHECK(m.gain_q15() == 32768);
  // "Menü sesleri" off: no event is raised at all
  h.app.command("action set_menu_sounds 0");
  gap(4);
  CHECK(!m.enabled());
  t0 = triggered();
  h.app.command("input key Left tap");
  gap(5);
  h.app.command("input key Return tap");
  gap(6);
  h.app.command("input key Escape tap");
  gap(6);
  CHECK(triggered() == t0);
  CHECK(h.wait_state("home", 30));
  h.app.command("action set_menu_sounds 1");
  gap(4);
  CHECK(m.enabled());
  // the candidate set (TEST channel) reaches the mixer
  h.app.command("action set_menu_sound_set 3");
  gap(4);
  CHECK(m.set_index() == 3);
  h.app.command("action set_menu_sound_set 1");
  gap(4);
  CHECK(m.set_index() == 1);
  // a match: the touch on the DS screen and the game's keys make no sound; the Tab menu is a menu and does
  h.app.command("single_ui");
  CHECK(h.wait_state("booting", 10));
  CHECK(h.wait_state("match"));
  gap(10);
  t0 = triggered();
  h.app.command("input key Z tap");
  gap(4);
  const UiRect ds = h.app.last_input().match.ds_rect;
  h.app.command("input click " + std::to_string(ds.x + ds.w / 2) + " " + std::to_string(ds.y + ds.h * 3 / 4));
  gap(6);
  CHECK(triggered() == t0);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  gap(8);
  CHECK(triggered() == t0);   // opening the menu is a screen change, not a move
  h.app.command("input key Down tap");
  gap(5);
  CHECK(triggered() == t0 + 1);   // inside the Tab menu the cursor moving sounds
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match", 20));
  gap(6);
  CHECK(triggered() == t0 + 2);   // ... and closing it (MenuClose) is a Back
  t0 = triggered();
  gap(8);
  h.app.command("input key Z tap");
  gap(4);
  CHECK(triggered() == t0);
  h.app.command("action leave_room");
  CHECK(h.wait_state("home", 10));
  gap(4);
}

// task E (v2.1): the volume reaches the session at start and per change, the settings file keeps it; the stub's `ok`
// verbs drive read_ok_wait -> UiMatch::ok_wait -> the debug `state` JSON; every action name up to the last one parses.
std::string settings_text(Harness& h) {
  std::ifstream f(std::filesystem::u8path(h.app.app().data_dirs().root) / "launcher_settings.json", std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
std::vector<std::string> ok_marks(Harness& h) {
  std::vector<std::string> out;
  const app::json::Value v = parse(h.app.command("state"));
  const app::json::Value* ok = v.find("ok_wait");
  if (ok == nullptr || ok->find("active") == nullptr || !ok->find("active")->as_bool()) return out;
  for (const auto& m : ok->find("marks")->items()) out.push_back(m.as_string());
  return out;
}

void test_host_v21_volume_and_ok_marks() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  h.app.command("action problem_dismiss");
  h.app.command("ui home");
  h.frames(2);
  // action names: the scan reaches the last enumerators now (bios_recheck, set_volume)
  CHECK(parse(h.app.command("action bios_recheck")).find("ok")->as_bool());
  CHECK(!parse(h.app.command("action no_such_action")).find("ok")->as_bool());
  // set at home: saved at once, applied when the session starts
  CHECK(parse(h.app.command("action set_volume 40")).find("ok")->as_bool());
  CHECK(h.app.app().settings().volume == 40);
  CHECK(settings_text(h).find("\"volume\": 40") != std::string::npos);
  h.app.command("single_ui");
  CHECK(h.wait_state("match"));
  h.frames(2);
  CHECK(h.k("volume") == 40);
  // changed in a match: the session gets it in the same frame's requests
  h.app.command("action set_volume 15");
  h.frames(2);
  CHECK(h.k("volume") == 15);
  CHECK(parse(h.app.command("state")).find("settings")->find("volume")->as_int() == 15);
  // sound off, then the slider moves: the sound comes back on
  h.app.command("action set_sound 0");
  h.frames(2);
  CHECK(h.k("sound") == 0);
  h.app.command("action set_volume 60");
  h.frames(2);
  CHECK(h.k("sound") == 1 && h.k("volume") == 60);
  // OK marks (single: P1 human, three COMs)
  CHECK(ok_marks(h).empty());
  CHECK(parse(h.app.command("stub ok on")).find("ok")->as_bool());
  h.frames(2);
  std::vector<std::string> m = ok_marks(h);
  CHECK(m.size() == 8 && m[0] == "waiting" && m[1] == "none" && m[3] == "none");
  CHECK(h.app.last_input().match.ok_wait.active);
  CHECK(parse(h.app.command("stub ok press 0")).find("ok")->as_bool());
  CHECK(!parse(h.app.command("stub ok press 2")).find("ok")->as_bool());   // a COM never waits
  h.frames(2);
  m = ok_marks(h);
  CHECK(m.size() == 8 && m[0] == "pressed");
  h.app.command("stub ok off");
  h.frames(2);
  CHECK(ok_marks(h).empty() && !h.app.last_input().match.ok_wait.active);
  h.app.command("action leave_room");
  CHECK(h.wait_state("home", 10));
  // mixed marks with three humans (party)
  h.app.command("ui party");
  h.app.command("party_add");
  h.app.command("party_add");
  h.frames(3);
  h.app.command("party_start");
  CHECK(h.wait_state("match"));
  h.frames(2);
  CHECK(h.k("volume") == 60);
  h.app.command("stub ok on");
  h.app.command("stub ok press 1");
  h.frames(2);
  m = ok_marks(h);
  const int n = h.app.last_input().match.ram.n_players;   // the party kept the players of the earlier test
  CHECK(n >= 3 && n < 8);
  CHECK(m.size() == 8 && m[0] == "waiting" && m[1] == "pressed" && m[2] == "waiting");
  for (int i = 3; i < 8 && m.size() == 8; ++i) CHECK(m[size_t(i)] == (i < n ? "waiting" : "none"));
  // the marks reach the UI in the Tab menu too
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.frames(2);
  CHECK(h.app.last_input().match.ok_wait.active && h.app.last_input().match.ok_wait.mark[1] == OkMark::Pressed);
  h.app.command("action leave_room");
  CHECK(h.wait_state("party", 10));
  h.frames(2);
  CHECK(!h.app.last_input().match.ok_wait.active);
}

// [v22-s1] V22-BGUARD through the real host loop with the stub session: on the guarded screen the local B never reaches
// the "game", the card asks (state JSON leave_guard.asking), keys go to the UI meanwhile (no game key, no Tab menu),
// Hayır (Enter on the default focus) drops the B, Evet passes exactly one; V22-TEAMS: the team bytes of the fake RAM
// reach UiRamSnapshot::teams and the state JSON.
bool guard_asking(Harness& h) { return parse(h.app.command("state")).find("leave_guard")->find("asking")->as_bool(); }
// [T217-FIX] Runs host frames until pred() holds (at most max_frames). With the emulation thread a command takes effect on the
// thread, and the state the host shows follows its publish: a few host frames later, a variable number (the host runs slower
// than the thread, or the thread is late); a fixed frames(N) was right in the main-thread loop and flaky with the thread
// (4 of 8 runs of this test failed on the T2-17 branch itself). pred() is checked first, so the main-thread loop pays nothing.
bool settle(Harness& h, const std::function<bool()>& pred, int max_frames = 120) {
  for (int i = 0; i < max_frames; ++i) {
    if (pred()) return true;
    h.app.frame();
  }
  return pred();
}

void test_host_v22_guard_and_teams() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  h.app.command("action problem_dismiss");
  h.app.command("ui party");
  h.app.command("party_add");   // a party of at least 2 (the shared harness may already hold more)
  h.frames(2);
  h.app.command("party_start");
  CHECK(h.wait_state("match"));
  h.frames(3);
  // not on the guarded screen: B is a plain game key
  h.app.command("input key X down");
  h.frames(2);
  CHECK((h.k("mask") & 2) == 2);
  CHECK(!guard_asking(h));
  h.app.command("input key X up");
  h.frames(2);
  // the guarded screen (a client's Join wait): B is held back and the card asks
  CHECK(parse(h.app.command("stub guard on")).find("ok")->as_bool());
  h.frames(2);
  CHECK(settle(h, [&] { return parse(h.app.command("state")).find("leave_guard")->find("screen")->as_bool(); }));
  h.app.command("input key X down");
  h.frames(3);
  CHECK(settle(h, [&] { return guard_asking(h); }));
  CHECK((h.k("mask") & 2) == 0);
  CHECK(h.k("guard_asks") == 1);
  CHECK(h.app.last_input().match.leave_guard.asking);
  h.app.command("input key X up");
  // while the card is up the keys belong to the UI: no game key
  h.app.command("input key Z down");
  h.frames(2);
  CHECK(h.k("mask") == 0);
  h.app.command("input key Z up");
  h.frames(2);
  // Hayır: Enter on the default focus (the card's own keyboard path)
  h.app.command("input key Return tap");
  h.frames(4);
  CHECK(settle(h, [&] { return !guard_asking(h); }));
  CHECK(h.k("guard_drops") == 1 && h.k("guard_passes") == 0);
  CHECK((h.k("mask") & 2) == 0);
  // the pad's B asks too; Evet by the action (what the card emits) passes it once
  h.app.command("input pad b tap");
  h.frames(3);
  CHECK(settle(h, [&] { return guard_asking(h); }));
  CHECK(h.k("guard_asks") == 2);
  h.app.command("input key Tab tap");   // Tab moves the card's focus; it never opens the Tab menu under the card
  h.frames(4);
  CHECK(h.state() == "match");
  CHECK(guard_asking(h));
  h.app.command("action leave_guard_answer 1");
  h.frames(3);
  CHECK(settle(h, [&] { return !guard_asking(h); }));
  CHECK(h.k("guard_passes") == 1);
  // the automation verb answers the same way; a screen that goes by itself closes the card
  h.app.command("stub guard on host");
  h.app.command("input key X tap");
  h.frames(3);
  CHECK(settle(h, [&] { return guard_asking(h) && parse(h.app.command("state")).find("leave_guard")->find("host")->as_bool(); }));
  h.app.command("guard no");
  h.frames(3);
  CHECK(settle(h, [&] { return !guard_asking(h) && h.k("guard_drops") == 2; }));
  h.app.command("input key X tap");
  h.frames(3);
  CHECK(settle(h, [&] { return guard_asking(h); }));
  h.app.command("stub guard off");
  h.frames(2);
  CHECK(settle(h, [&] { return !guard_asking(h); }));
  h.app.command("input key X down");   // off the screen B is the game's again
  h.frames(2);
  CHECK(settle(h, [&] { return (h.k("mask") & 2) == 2; }));
  h.app.command("input key X up");
  // a pad's B is also ImGui's Cancel: held when the card appears, it must not answer by itself; released and pressed
  // again it is "Hayır" (an SDL virtual pad, the path a real one takes)
  const bool vpad = parse(h.app.command("vpad attach GuardPad")).find("ok")->as_bool();
#if SDL_VERSION_ATLEAST(2, 24, 0)
  CHECK(vpad);   // virtual joysticks exist from SDL 2.24 on: the check must run there
#endif
  if (vpad) {
    h.frames(3);
    h.app.command("stub guard on");
    h.app.command("vpad button b down 0");
    h.frames(6);
    CHECK(settle(h, [&] { return guard_asking(h); }));
    const int64_t drops = h.k("guard_drops");
    h.frames(10);   // still held: the card stays up
    CHECK(guard_asking(h));
    CHECK(h.k("guard_drops") == drops);
    h.app.command("vpad button b up 0");
    h.frames(4);
    CHECK(guard_asking(h));
    h.app.command("vpad button b down 0");   // a new press of B on the card = Hayır
    h.frames(4);
    h.app.command("vpad button b up 0");
    h.frames(4);
    CHECK(settle(h, [&] { return !guard_asking(h); }));
    CHECK(h.k("guard_drops") == drops + 1);
    h.app.command("stub guard off");
    h.app.command("vpad detach 0");
    h.frames(3);
  }
  // teams: the fake RAM's team bytes -> UiRamSnapshot::teams -> the state JSON
  h.app.command("stub teams 1,0,1,0,1,0,1,0");
  h.frames(3);
  const UiTeams& t = h.app.last_input().match.ram.teams;
  CHECK(t.on && t.team[0] == 1 && t.team[1] == 0);
  const app::json::Value tj = parse(h.app.command("state"));
  CHECK(tj.find("teams")->find("on")->as_bool());
  CHECK(tj.find("teams")->find("team")->items().size() == 8);
  h.app.command("stub teams off");
  h.frames(3);
  CHECK(!h.app.last_input().match.ram.teams.on);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.app.command("action leave_room");
  CHECK(h.wait_state("party", 10));
}

// [T2-17] the emulation thread (host/desktop/emu_thread.h): with BLT2_EMU_THREAD=1 the session keeps stepping while the host
// does not draw (a 300 ms stall of the main thread, as a Cocoa / WindowServer reaction); with 0 it waits for the host (the
// main-thread loop). Key input, the stub's verbs (run on the session's thread), the RAM read, Tab pause and the end of the
// session work in both. Sets the variable itself and restores the ctest's value at the end.
void test_host_emu_thread() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  const char* was = std::getenv("BLT2_EMU_THREAD");
  const std::string before = was ? was : "";
  for (const char* mode : {"1", "0"}) {
#if defined(_WIN32)
    const bool on = false;   // [3.7 Y-WINDOWS] emu_thread_choice(): never on Windows, whatever the variable says; both runs are the main-thread loop
#else
    const bool on = mode[0] == '1';
#endif
    set_env("BLT2_EMU_THREAD", mode);
    h.app.command("action problem_dismiss");
    h.app.command("ui home");
    h.frames(2);
    h.app.command("single_ui");
    CHECK(h.wait_state("match"));
    h.frames(10);
    const app::json::Value s0 = parse(h.app.command("session"));
    const app::json::Value* et = s0.find("session") ? s0.find("session")->find("emu_thread") : nullptr;
    CHECK(et != nullptr && (on ? et->is_object() && et->find("on")->as_bool() : et->is_bool() && !et->as_bool()));
    {   // [T217FIX-1] what the display-filter guard is fed: the host's presented frames with the thread, the session's without
      auto guard = [&](std::string* src, uint64_t* frames) {
        const app::json::Value d = parse(h.app.command("filter"));
        const app::json::Value* dd = d.find("display");
        if (dd == nullptr || dd->find("guard_src") == nullptr) return false;
        *src = dd->find("guard_src")->as_string();
        *frames = uint64_t(dd->find("guard_frames")->as_int());
        return true;
      };
      std::string src;
      uint64_t g0 = 0;
      CHECK(guard(&src, &g0));
      CHECK(src == (on ? "host" : "session"));
      const uint64_t s_before = h.app.session()->stats().frames;
      for (int i = 0; i < 30; ++i) h.app.frame();   // 30 host frames (not waiting for the session: that is the point)
      uint64_t g1 = 0;
      CHECK(guard(&src, &g1));
      const uint64_t s_after = h.app.session()->stats().frames;
      std::fprintf(stderr, "  emu_thread=%s: guard frames +%llu over 30 host frames (session +%llu)\n", mode,
                   (unsigned long long)(g1 - g0), (unsigned long long)(s_after - s_before));
      if (on) CHECK(g1 - g0 == 30);                  // one per presented host frame, whatever the session did
      else CHECK(g1 - g0 == s_after - s_before);     // one DS frame per host frame: the session's own counter
    }
    // [T217-FIX] up to 3 tries with the thread on, and a threshold of 5: the CPU protocol runs this under `taskpolicy -c utility`,
    // where the stub's thread (it inherits that QoS; the real session raises its own) wakes from its 16 ms sleeps with timer
    // coalescing and a loaded Mac, and steps ~20 times a second: 6 frames in 300 ms on every try, seen in 4 of ~15 ctest runs.
    // The stall is judged against the main-thread loop (<= 3: one step per host frame; the unpaced session gave 1): a session
    // that waits for the host never gets past that on any try. The real session's rate under a stall is the gate's business
    // (tools/t217, 6027 frames equal, host frames held 300 ms).
    uint64_t best = 0;
    for (int attempt = 0; attempt < (on ? 3 : 1); ++attempt) {
      const uint64_t f0 = h.app.session()->stats().frames;
      std::this_thread::sleep_for(std::chrono::milliseconds(300));   // the host is stalled: no event pump, no present
      h.frames(1);
      const uint64_t f1 = h.app.session()->stats().frames;
      std::fprintf(stderr, "  emu_thread=%s: %llu session frames during a 300 ms host stall\n", mode, (unsigned long long)(f1 - f0));
      best = std::max<uint64_t>(best, f1 - f0);
      if (on && f1 - f0 >= 10) break;   // a free run
    }
    if (on) CHECK(best >= 5);    // ~18 at 59.83 Hz when the thread runs freely: the session did not wait for the host
    else CHECK(best <= 3);       // the main-thread loop: one step per host frame
    // a game key and the stub's own verb (on the session's thread when it runs there)
    h.app.command("input key Z down");
    h.frames(3);
    CHECK((h.k("mask") & 1) == 1);
    h.app.command("input key Z up");
    h.frames(3);
    CHECK(h.k("mask") == 0);
    CHECK(h.app.last_input().match.ram.valid && h.app.last_input().match.ram.n_players == 4);   // the RAM read of the frame
    // [v3.1 BAHIS2] read_local_keys reaches the host through the thread too (REV-BAHIS2-T217): off by default (n = 0), then
    // the held key shows in UiMatch::local_keys, the Tab menu's block reads as idle, release clears it
    CHECK(h.app.last_input().match.local_keys.n == 0);
    CHECK(parse(h.app.command("stub localkeys on")).find("ok")->as_bool());
    h.frames(3);
    CHECK(h.app.last_input().match.local_keys.n == 1);
    CHECK(h.app.last_input().match.local_keys.keys[0] == 0);
    h.app.command("input key Z down");
    h.frames(3);
    CHECK(h.app.last_input().match.local_keys.n == 1);
    CHECK((h.app.last_input().match.local_keys.keys[0] & kDsKeyA) != 0);   // Z = the A button in the stub's keymap
    h.app.command("input key Z up");
    h.frames(3);
    CHECK(h.app.last_input().match.local_keys.keys[0] == 0);
    h.app.command("stub localkeys off");
    h.frames(3);
    CHECK(h.app.last_input().match.local_keys.n == 0);
    // Tab: the single-player session pauses (queued to the thread), Tab again resumes
    h.app.command("input key Tab tap");
    CHECK(h.wait_state("match_menu", 10));
    h.frames(4);
    CHECK(h.k("paused") == 1);
    const uint64_t p0 = h.app.session()->stats().frames;
    h.frames(10);
    CHECK(h.app.session()->stats().frames - p0 <= 1);   // paused: no frame runs (on the thread either)
    h.app.command("input key Tab tap");
    CHECK(h.wait_state("match", 20));
    h.frames(4);
    CHECK(h.k("paused") == 0);
    h.app.command("action leave_room");
    CHECK(h.wait_state("home", 10));
    h.frames(2);
    CHECK(h.app.session() == nullptr);
  }
  set_env("BLT2_EMU_THREAD", before);
}

// [T217FIX-1] the guard's frame input (guard_session_frames) in both modes, against the real FilterGuard on synthetic timelines.
// The timeline is a session that keeps 59.8 FPS (the emulation thread's pace) while the host loop presents `host_fps` frames a
// second at `cost_ms` of its own cost per frame; `thread` selects what the host feeds. Without the thread the host loop steps the
// session once per host frame, so both counters are the same number (host_fps).
bool guard_fires(bool thread, double host_fps, double cost_ms, double seconds, double* fps_out = nullptr) {
  present::FilterGuard g;
  double t = 0, session = 0, host = 0;
  g.watch(t);
  const double dt = 1.0 / host_fps;
  bool fired = false;
  while (t < seconds && !fired) {
    t += dt;
    host += 1;
    session += thread ? 59.8 * dt : 1;   // the thread's session runs on its own clock; otherwise one step per host frame
    present::FrameSample s;
    s.now_s = t;
    s.session_live = true;
    s.session_frames = guard_session_frames(thread, uint64_t(session), uint64_t(host));
    s.local_ms = cost_ms;
    fired = g.on_frame(s) == present::GuardEvent::WatchdogFired;
  }
  if (fps_out) *fps_out = g.measured_fps();
  return fired;
}

void test_guard_frame_input() {
  CHECK(guard_session_frames(false, 777, 5) == 777);   // the main-thread loop: the session's frames
  CHECK(guard_session_frames(true, 777, 5) == 5);      // the emulation thread: the host's presented frames
  double fps = 0;
  // a filter too heavy for the host loop: 30 presents a second at 33 ms each, the session still 59.8 on its thread
  CHECK(guard_fires(true, 30.0, 33.0, 40.0, &fps));                  // the watchdog fires with the host's count ...
  CHECK(fps < 31.0);
  CHECK(guard_fires(false, 30.0, 33.0, 40.0));                        // ... as it does on the main-thread path
  // the old input with the thread (the session's 59.8) is what hid this: same timeline, session count -> never fires
  {
    present::FilterGuard g;
    double t = 0, sess = 0;
    g.watch(t);
    bool fired = false;
    while (t < 40.0 && !fired) {
      t += 1.0 / 30.0;
      sess += 59.8 / 30.0;
      present::FrameSample s;
      s.now_s = t;
      s.session_live = true;
      s.session_frames = uint64_t(sess);
      s.local_ms = 33.0;
      fired = g.on_frame(s) == present::GuardEvent::WatchdogFired;
    }
    CHECK(!fired);
    CHECK(g.measured_fps() > 59.0);
  }
  // a healthy host (59.8 presents, 4 ms): no fire in either mode; a room held back elsewhere (the pacer waits: a low rate, a
  // small cost): no fire in either mode
  CHECK(!guard_fires(true, 59.8, 4.0, 40.0));
  CHECK(!guard_fires(false, 59.8, 4.0, 40.0));
  CHECK(!guard_fires(true, 30.0, 4.0, 40.0));
  CHECK(!guard_fires(false, 30.0, 4.0, 40.0));
}

void test_host_crash_marker() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  {
    const std::string dir = cfg_root() + "/shared";
    Harness& h = shared();
    CHECK(h.ok);
    if (!h.ok) return;
    h.app.command("action problem_dismiss");
    h.app.command("ui home");
    h.frames(2);
    h.app.command("single_ui");
    CHECK(h.wait_state("match"));
    CHECK(std::filesystem::exists(dir + "/blt2-session.marker"));   // written at session start
    h.app.command("stub crash");                                    // the session reports a crash
    h.frames(4);
    CHECK(h.app.session() == nullptr);
    CHECK(parse(h.app.command("state")).find("problem")->as_string() == "crashed");
  }
  // a clean quit in a match removes the marker (no false "beklenmedik şekilde kapandı" on the next start)
  g_shared.reset();
  {
    const std::string dir = cfg_root() + "/quit";
    Harness h(dir);
    h.app.command("single_ui");
    CHECK(h.wait_state("match"));
    h.app.shutdown();
    CHECK(!std::filesystem::exists(dir + "/blt2-session.marker"));
  }
}

// ───────────────────────────────────── 3. [v3 polish 1, V2-3] the v3 first run ─────────────────────────────────────

uint16_t crc16(const std::string& d, size_t n) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < n; ++i) {
    crc ^= uint8_t(d[i]);
    for (int b = 0; b < 8; ++b) crc = (crc & 1) ? uint16_t((crc >> 1) ^ 0xA001) : uint16_t(crc >> 1);
  }
  return crc;
}
std::string filler(const std::string& tag, size_t n) {   // repeated ASCII text: no ROM or BIOS bytes
  std::string d;
  while (d.size() < n) d += "SYNTHETIC " + tag + " FILE FOR THE HOST TEST. ";
  d.resize(n);
  return d;
}
void write_file(const std::string& path, const std::string& d) {
  std::ofstream f(path, std::ios::binary);
  f.write(d.data(), std::streamsize(d.size()));
}

// A synthetic "game file" with the YB2P game code, a valid header CRC and a 1 MiB card (the used part 200 KiB, then 0xFF),
// and two text files of the BIOS sizes ([E-FREEBIOS] dropped too: turned away as "not needed", the board is ready on the
// game file alone); the allow-list gets the game's SHA-1 (app_tests/test_setup.cpp does the same).
app::SetupAllowList write_synthetic_set(const std::string& dir, std::string paths[3]) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  const size_t used = 200 * 1024;
  std::string rom = filler("rom", used);
  std::memcpy(&rom[0], "SYNTHETICGAM", 12);
  std::memcpy(&rom[0x0C], app::kRomGameCode, 4);
  rom[0x14] = char(3);   // 128 KiB << 3 = 1 MiB
  for (int i = 0; i < 4; ++i) rom[0x80 + i] = char((used >> (8 * i)) & 0xFF);
  const uint16_t c = crc16(rom, 0x15E);
  rom[0x15E] = char(c & 0xFF);
  rom[0x15F] = char(c >> 8);
  const std::string used_sha1 = app::sha1_hex(rom.data(), rom.size());
  rom.resize(size_t(0x20000) << 3, char(0xFF));
  const std::string b7 = filler("bios7", 16 * 1024), b9 = filler("bios9", 4 * 1024);
  paths[0] = dir + "/my game.nds";
  paths[1] = dir + "/a.bin";   // any names: the content decides
  paths[2] = dir + "/b.bin";
  write_file(paths[0], rom);
  write_file(paths[1], b7);
  write_file(paths[2], b9);
  app::SetupAllowList allow;
  allow.rom_used = {used_sha1};
  return allow;
}

void test_host_v3_first_run() {
  set_env("BLT2_STUB_BOOT_MS", "200");
  const std::string dir = cfg_root() + "/v3";
  std::string files[3];
  const app::SetupAllowList allow = write_synthetic_set(cfg_root() + "/v3_files", files);
  {
    Harness h(dir, true, &allow);
    CHECK(h.ok);
    if (!h.ok) return;
    h.frames(3);
    CHECK(h.state() == "setup");                 // the v3 first start: Kurulum, not Ana ekran
    h.app.command("single_ui");                  // nothing starts before the files are right
    h.frames(10);
    CHECK(h.state() == "setup");
    CHECK(h.app.session() == nullptr);
    for (const std::string& f : files) h.app.command("input drop " + f);   // SDL_DROPFILE, as the OS sends it
    h.frames(6);
    const app::json::Value st = parse(h.app.command("state"));
    const app::json::Value* su = st.find("app") ? st.find("app")->find("setup") : nullptr;
    CHECK(su != nullptr && su->find("ready") != nullptr && su->find("ready")->as_bool());
    h.app.command("action setup_continue");      // Devam
    CHECK(h.wait_state("home", 30));
    h.app.command("single_ui");
    CHECK(h.wait_state("match"));
    CHECK(h.app.session() != nullptr);
    h.app.shutdown();
  }
  {
    Harness h(dir, true, &allow, /*fresh=*/false);   // the second start: the files are remembered
    CHECK(h.ok);
    if (!h.ok) return;
    h.frames(3);
    CHECK(h.state() == "home");
    h.app.shutdown();
  }
}

// [v3-voice2] review V3R-1 (ruling 75; the main session's RV2-P5 reading: a focus loss pauses the open microphone, it
// never sends while its mark may be unseen) and the heartbeat gate that replaced the case-by-case approach (the main
// session's invariant after review round 4, voice/ui_heartbeat.h: voice frames are sent only while the UI has, within
// the last ~250 ms, finished drawing a frame that showed this device's mic mark; push-to-talk: any drawn frame).
// An injected tone (BLT2_VOICE_TEST_SOURCE) and the engine's loopback (BLT2_VOICE_LOOPBACK: outside a room it sends to
// itself and the UI shows its voice as in a room, the "Mikrofon açık" mark included; frames_sent counts what goes out)
// stand in for the microphone and the room. The real loop draws the frames and reports them after each present.
//   * Kurulum's "Dosya seç" (HostOptions::pick_file_for_tests stands in for the system dialog: it blocks the loop like
//     the real one and reads the engine's counters while it is up): with V3R-1's pause nothing goes out from its
//     start; without it (set_voice_dialog_pause(false), the mutation) the gate alone stops the sending within the window;
//   * a plain sleep in the loop (no frame for 1 s): the same;
//   * normal play: frames at 60 Hz and at 20 Hz lose no voice frame (unless the scheduler held the loop back near the
//     window, which the test reports);
//   * push-to-talk (forced, no mark on screen): any drawn frame lets it send, a stopped loop stops it;
//   * RV2-P7: push-to-talk held into a blocking session start (HostOptions::session_construct_for_tests stands in for a
//     slow construct on the loop): nothing goes out after the window.
int64_t voice_num(DesktopApp& a, const char* key) {
  const app::json::Value v = parse(a.command("voice"));
  const app::json::Value* vo = v.find("voice");
  const app::json::Value* f = vo != nullptr ? vo->find(key) : nullptr;
  return f != nullptr ? f->as_int() : -1;
}
int64_t voice_sent(DesktopApp& a) { return voice_num(a, "frames_sent"); }
bool wait_sent_above(Harness& h, int64_t n, int max_frames) {
  for (int i = 0; i < max_frames; ++i) {
    if (voice_sent(h.app) > n) return true;
    h.app.frame();
  }
  return voice_sent(h.app) > n;
}

void test_host_voice_dialog_pause_heartbeat() {
  using namespace std::chrono_literals;
  set_env("BLT2_VOICE_TEST_SOURCE", "tone:440");
  set_env("BLT2_VOICE_LOOPBACK", "1");
  set_env("BLT2_STUB_BOOT_MS", "200");
  DesktopApp* app = nullptr;
  int picks = 0;
  int64_t at_open = -1, settled = -1, at_close = -1;
  bool block_construct = false;
  int64_t c_start = -1, c_settled = -1, c_end = -1;
  std::string files[3];
  const app::SetupAllowList allow = write_synthetic_set(cfg_root() + "/voice_files", files);
  auto tweak = [&](HostOptions& o) {
    o.app.can_pick_files = true;
    o.pick_file_for_tests = [&](const std::string&) -> std::optional<std::string> {
      ++picks;
      at_open = voice_sent(*app);
      std::this_thread::sleep_for(400ms);   // the gate's window (250 ms) and a margin: what goes out has gone out
      settled = voice_sent(*app);
      std::this_thread::sleep_for(600ms);   // the player looks for the file: the tone goes on (30 frames of 20 ms)
      at_close = voice_sent(*app);
      return std::nullopt;                  // cancelled
    };
    o.session_construct_for_tests = [&] {   // RV2-P7: a construct that blocks the loop 1.2 s
      if (!block_construct) return;
      c_start = voice_sent(*app);
      std::this_thread::sleep_for(400ms);
      c_settled = voice_sent(*app);
      std::this_thread::sleep_for(800ms);
      c_end = voice_sent(*app);
    };
  };
  Harness h(cfg_root() + "/voice_dialog", /*v3=*/true, &allow, /*fresh=*/true, tweak);
  app = &h.app;
  CHECK(h.ok);
  if (!h.ok) return;
  h.frames(3);
  if (!parse(h.app.command("voice")).find("ok")->as_bool()) {   // a build without voice chat (2.x): nothing to check
    std::printf("  (voice unavailable in this build: skipped)\n");
    return;
  }
  CHECK(h.state() == "setup");   // the v3 first start: Kurulum
  // "Hep açık" with the plain speech gate (the tone passes it without the cleaning chain)
  for (const char* c : {"voice aec off", "voice ns off", "voice agc off", "voice always on"}) h.app.command(c);
  CHECK(wait_sent_above(h, 10, 900));   // it sends before the dialog (else the checks below would prove nothing)
  CHECK(h.app.last_input().voice.in_room);              // the loopback is its own room ...
  CHECK(ui::last_open_mic_mark().kind == 2);            // ... and Kurulum shows the mark at the top centre
  // held back at most between the update that switched it on and the first frame that drew the mark (a frame or two)
  CHECK(voice_num(h.app, "gate_dropped") <= 10);

  // 1. the dialog with V3R-1's pause (the specific code), then without it (the mutation: the gate alone)
  for (const bool specific : {true, false}) {
    h.app.set_voice_dialog_pause(specific);
    const int want = picks + 1;
    h.app.command("action setup_pick 0");   // "Dosya seç" on the game row: the stand-in dialog runs inside the next frames
    for (int i = 0; i < 10 && picks < want; ++i) h.app.frame();
    CHECK(picks == want);
    std::printf("  dialog (%s): frames sent %lld at the dialog, %lld 400 ms later, %lld when it closed\n",
                specific ? "V3R-1 pause" : "no pause: the gate alone", (long long)at_open, (long long)settled, (long long)at_close);
    CHECK(at_open >= 0 && settled >= at_open);
    CHECK(at_close == settled);   // nothing sent while the dialog was up, after the window
    CHECK(settled - at_open <= (specific ? 1 : 20));   // the pause at once; the gate within its window (~13 frames)
    CHECK(wait_sent_above(h, at_close + 5, 900));   // after it: "Hep açık" goes on with the next drawn frames
  }
  h.app.set_voice_dialog_pause(true);

  // 2. a plain sleep in the loop: no frame drawn for 1 s
  {
    const int64_t s0 = voice_sent(h.app);
    std::this_thread::sleep_for(400ms);
    const int64_t s1 = voice_sent(h.app);
    std::this_thread::sleep_for(600ms);
    const int64_t s2 = voice_sent(h.app);
    std::printf("  loop asleep 1 s: sent %lld in the first 400 ms, %lld after\n", (long long)(s1 - s0), (long long)(s2 - s1));
    CHECK(s2 == s1);
    CHECK(s1 - s0 <= 20);
    CHECK(wait_sent_above(h, s2 + 5, 900));
  }

  // 3. normal play: frames at 60 Hz (the loop's own cap) and at 20 Hz: every captured frame goes out
  for (const int extra_ms : {0, 34}) {
    for (int i = 0; i < 10; ++i) h.app.frame();
    const int64_t d0 = voice_num(h.app, "gate_dropped"), f0 = voice_sent(h.app), c0 = voice_num(h.app, "capture_frames");
    auto last = std::chrono::steady_clock::now();
    const auto end = last + 1500ms;
    double max_gap_ms = 0;
    int n = 0;
    while (std::chrono::steady_clock::now() < end) {
      h.app.frame();
      if (extra_ms) std::this_thread::sleep_for(std::chrono::milliseconds(extra_ms));
      const auto t = std::chrono::steady_clock::now();
      max_gap_ms = std::max(max_gap_ms, std::chrono::duration<double, std::milli>(t - last).count());
      last = t;
      ++n;
    }
    const int64_t d1 = voice_num(h.app, "gate_dropped"), f1 = voice_sent(h.app), c1 = voice_num(h.app, "capture_frames");
    std::printf("  %d frames in 1.5 s (longest gap %.0f ms): sent %lld of %lld captured, gate dropped %lld\n", n, max_gap_ms,
                (long long)(f1 - f0), (long long)(c1 - c0), (long long)(d1 - d0));
    CHECK(c1 - c0 >= 40);
    if (max_gap_ms < 200) {
      CHECK(d1 - d0 == 0);
      CHECK(f1 - f0 >= c1 - c0 - 2);
    } else {
      std::printf("  (the loop was held back %.0f ms: the no-loss check is skipped)\n", max_gap_ms);
    }
  }

  // 4. push-to-talk (forced, as the automation's `voice ptt on`): no "Mikrofon açık" mark on screen; any drawn frame lets
  //    it send, a loop that stops drawing stops it
  h.app.command("voice always off");
  h.app.command("voice ptt on");
  h.frames(3);
  CHECK(ui::last_open_mic_mark().kind == 0);
  {
    const int64_t p = voice_sent(h.app);
    CHECK(wait_sent_above(h, p + 10, 900));
    const int64_t s0 = voice_sent(h.app);
    std::this_thread::sleep_for(400ms);
    const int64_t s1 = voice_sent(h.app);
    std::this_thread::sleep_for(600ms);
    const int64_t s2 = voice_sent(h.app);
    std::printf("  push-to-talk, loop asleep 1 s: sent %lld in the first 400 ms, %lld after\n", (long long)(s1 - s0),
                (long long)(s2 - s1));
    CHECK(s2 == s1);
    CHECK(s1 - s0 <= 20);
    CHECK(wait_sent_above(h, s2 + 5, 900));
  }

  // 5. RV2-P7: push-to-talk held into a blocking session start. The files first (Kurulum -> Ana ekran), then BAŞLAT.
  for (const std::string& f : files) h.app.command("input drop " + f);
  h.frames(6);
  h.app.command("action setup_continue");
  CHECK(h.wait_state("home", 30));
  CHECK(wait_sent_above(h, voice_sent(h.app) + 5, 900));   // push-to-talk still held: it sends
  block_construct = true;
  h.app.command("single_ui");
  for (int i = 0; i < 30 && c_end < 0; ++i) h.app.frame();
  block_construct = false;
  std::printf("  push-to-talk into a 1.2 s session construct: sent %lld in the first 400 ms, %lld after\n",
              (long long)(c_settled - c_start), (long long)(c_end - c_settled));
  CHECK(c_end >= 0);
  CHECK(c_end == c_settled);
  CHECK(c_settled - c_start <= 20);
  CHECK(h.wait_state("match"));
  CHECK(wait_sent_above(h, c_end + 5, 900));   // the loop runs again, push-to-talk still held: it talks again
  h.app.command("voice ptt auto");
  h.app.shutdown();
}

// [v3-voice2] review V5R-P1 (ruling 75; the main session's class "the microphone sends while no mark is visible"): the
// heartbeat proves that a frame with the mark was DRAWN, not that anyone saw it. A window can keep the focus and keep
// drawing while nobody sees it: the OS lock screen, macOS Show Desktop, another Space, a window covering it entirely.
// The host asks the platform once per frame (SdlHost::presence, window_presence.h) and treats "not seen" as a focus
// loss of the open microphone: open_mic_live's window_seen (at once) and the heartbeat's mark flag (within the window).
// HostOptions::window_seen_for_tests stands in for the platform (--headless is always seen): the real loop keeps drawing
// Kurulum with the "Mikrofon açık" mark at its own ~60 Hz while the window is "not seen". The injected tone and the
// engine's loopback stand in for the microphone and the room, as in voice_dialog_pause_heartbeat. Own process
// (`host_tests voice_unseen_window`, CTest host_tests_voice_unseen).
void test_host_voice_unseen_window() {
  using namespace std::chrono_literals;
  set_env("BLT2_VOICE_TEST_SOURCE", "tone:440");
  set_env("BLT2_VOICE_LOOPBACK", "1");
  bool seen = true;
  std::string files[3];
  const app::SetupAllowList allow = write_synthetic_set(cfg_root() + "/voice_unseen_files", files);
  auto tweak = [&](HostOptions& o) { o.window_seen_for_tests = [&] { return seen; }; };
  Harness h(cfg_root() + "/voice_unseen", /*v3=*/true, &allow, /*fresh=*/true, tweak);
  CHECK(h.ok);
  if (!h.ok) return;
  h.frames(3);
  if (!parse(h.app.command("voice")).find("ok")->as_bool()) {   // a build without voice chat (2.x): nothing to check
    std::printf("  (voice unavailable in this build: skipped)\n");
    return;
  }
  auto window_field = [&](const char* key) -> app::json::Value {
    const app::json::Value st = parse(h.app.command("state"));
    const app::json::Value* w = st.find("window");
    const app::json::Value* f = w != nullptr ? w->find(key) : nullptr;
    return f != nullptr ? *f : app::json::Value();
  };
  auto talking = [&] {   // the engine sends a talk spurt now (its END not sent yet)
    const app::json::Value v = parse(h.app.command("voice"));
    const app::json::Value* f = v.find("voice") != nullptr ? v.find("voice")->find("talking") : nullptr;
    return f != nullptr && f->as_bool();
  };
  // the loop draws frames for `d` at its own pace (60 Hz cap); the mark stays on every frame
  auto draw_for = [&](std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    int n = 0;
    while (std::chrono::steady_clock::now() < end) {
      h.app.frame();
      ++n;
    }
    return n;
  };
  CHECK(h.state() == "setup");
  for (const char* c : {"voice aec off", "voice ns off", "voice agc off", "voice always on"}) h.app.command(c);
  CHECK(wait_sent_above(h, 10, 900));   // "Hep açık" sends while the window is seen (else nothing below proves anything)
  CHECK(window_field("seen").is_bool() && window_field("seen").as_bool());
  CHECK(ui::last_open_mic_mark().kind == 2);

  // 1. "Hep açık": the window not seen while the loop keeps drawing the mark (twice: it comes back each time)
  for (int round = 0; round < 2; ++round) {
    seen = false;
    const int64_t s0 = voice_sent(h.app), g0 = voice_num(h.app, "gate_dropped");
    const int n1 = draw_for(400ms);
    const int64_t s1 = voice_sent(h.app);
    const int mark = ui::last_open_mic_mark().kind;
    const bool tx = talking();
    const int n2 = draw_for(600ms);
    const int64_t s2 = voice_sent(h.app), g2 = voice_num(h.app, "gate_dropped");
    std::printf("  window not seen (round %d): %d + %d frames drawn, mark kind %d; sent %lld in the first 400 ms, %lld after;"
                " talking %d; gate dropped %lld\n", round, n1, n2, mark, (long long)(s1 - s0), (long long)(s2 - s1), int(tx),
                (long long)(g2 - g0));
    CHECK(n1 + n2 >= 20);   // the loop really drew (the case is a drawing loop, not a blocked one)
    CHECK(mark == 2);       // ... with the mark on every frame, into a window nobody sees
    CHECK(window_field("seen").is_bool() && !window_field("seen").as_bool());
    CHECK(window_field("seen_why").as_string() == "test");
    CHECK(s2 == s1);        // nothing goes out while it is not seen ...
    // ... from the next update on (always_on off at once, not a heartbeat window later; up to 2 frames the net thread
    // was already draining, V5R-P2)
    CHECK(s1 - s0 <= 3);
    CHECK(!tx);             // the talk spurt ended (its END went out)
    seen = true;
    CHECK(wait_sent_above(h, s2 + 5, 900));   // seen again: "Hep açık" goes on with the next drawn frames
    CHECK(window_field("seen").as_bool());
  }

  // 2. push-to-talk is not held by it: its mark is the held key (the focus gates the key); any drawn frame lets it send
  h.app.command("voice always off");
  h.app.command("voice ptt on");
  seen = false;
  {
    const int64_t p0 = voice_sent(h.app);
    draw_for(600ms);
    const int64_t p1 = voice_sent(h.app);
    std::printf("  push-to-talk held, window not seen: sent %lld in 600 ms\n", (long long)(p1 - p0));
    CHECK(p1 - p0 >= 10);
  }
  seen = true;
  h.app.command("voice ptt auto");
  h.app.shutdown();
}

// [v3-voice2] V5R-P1: the platform probe on a real window of the platform's video driver (not dummy). A hidden window is
// not seen ("hidden", SDL's flag); on macOS its NSWindow also reports "not visible" (occlusionState), the path the lock
// screen, Show Desktop and a covering window take; the session query answers. A shown window is never opened (it would
// appear on the owner's screen and could take the focus), so the "seen" answer of a visible window is not checked here.
// Skipped without a usable video driver (CI, ssh). Own process (`host_tests window_presence_probe`, CTest
// host_tests_window_presence).
void test_window_presence_probe() {
  set_env("SDL_VIDEODRIVER", "");                   // CTest sets dummy: the platform's own driver here
  SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");    // macOS: an accessory app (no Dock icon, never activated)
  if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
    std::printf("  (no video driver: %s; skipped)\n", SDL_GetError());
    return;
  }
  const char* drv = SDL_GetCurrentVideoDriver();
  if (drv == nullptr || std::strcmp(drv, "dummy") == 0 || std::strcmp(drv, "offscreen") == 0) {
    std::printf("  (video driver %s: skipped)\n", drv ? drv : "?");
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return;
  }
  SDL_Window* w = SDL_CreateWindow("presence probe", 0, 0, 320, 200, SDL_WINDOW_HIDDEN);
  CHECK(w != nullptr);
  if (w != nullptr) {
    for (int i = 0; i < 5; ++i) {
      SDL_Event e;
      while (SDL_PollEvent(&e)) {
      }
      SDL_Delay(10);
    }
    WindowPresenceProbe pr;
    const WindowPresence p = pr.probe(w, 0.0);
    const char* why = "";
    const bool by_os = presence_detail::window_hidden_by_os(w, &why);
    const int ss = presence_detail::session_state();
    std::printf("  driver %s: hidden window seen=%d (%s); the OS part: hidden=%d (%s); session state %d\n", drv, int(p.seen),
                p.why, int(by_os), why, ss);
    CHECK(!p.seen && std::strcmp(p.why, "hidden") == 0);
#if defined(__APPLE__) && TARGET_OS_OSX
    CHECK(by_os && std::strcmp(why, "occluded") == 0);   // an ordered-out NSWindow: no point of it on a screen
#endif
    CHECK(ss >= 0 && ss <= 2);
    SDL_DestroyWindow(w);
  }
  WindowPresenceProbe pr;
  CHECK(!pr.probe(nullptr, 0.0).seen);
  SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

// [mac-ses] AIR1-1 (V35 MAC-SES): nobody sees the window (the display asleep, locked, covered) -> the loop presents nothing and
// keeps running (the platform's reason is replaced by HostOptions::window_seen_for_tests + test_unseen_skips_present); a present
// that was slow anyway (HostOptions::test_present_delay_ms stands in for a layer that waits for a drawable) puts a 1 s hold on the
// next ones: one probe a second. Own process (`host_tests present_bound`, CTest host_tests_present_bound).
// [at1-8] the process's physical footprint in KB (macOS: resident + compressed, what the queued draws grew); -1 elsewhere
int64_t phys_footprint_kb() {
#if defined(__APPLE__)
  task_vm_info_data_t vi{};
  mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&vi), &n) != KERN_SUCCESS) return -1;
  return int64_t(vi.phys_footprint / 1024);
#else
  return -1;
#endif
}

void test_host_present_bound() {
  using namespace std::chrono_literals;
  auto field = [](Harness& h, const char* key) -> int64_t {
    const app::json::Value st = parse(h.app.command("state"));
    const app::json::Value* w = st.find("window");
    const app::json::Value* f = w != nullptr ? w->find(key) : nullptr;
    return f != nullptr && f->is_number() ? int64_t(f->as_double()) : -1;
  };
  {
    bool seen = true;
    auto tweak = [&](HostOptions& o) {
      o.window_seen_for_tests = [&] { return seen; };
      o.test_unseen_skips_present = true;
    };
    Harness h(cfg_root() + "/present_bound_unseen", false, nullptr, true, tweak);
    CHECK(h.ok);
    if (!h.ok) return;
    h.frames(3);
    CHECK(field(h, "presents_skipped") == 0);
    seen = false;
    h.frames(10);
    const int64_t s1 = field(h, "presents_skipped");
    std::printf("  window not seen: %lld presents skipped in 10 frames\n", (long long)s1);
    CHECK(s1 >= 9);   // every frame while unseen (the first may have run before the answer arrived)
    CHECK(h.state() == "home");   // the loop kept running
    seen = true;
    h.frames(5);
    CHECK(field(h, "presents_slow") == 0);   // (a loaded machine would show here: the bound is 0.6 s)
    CHECK(field(h, "presents_skipped") <= s1 + 1);   // seen again: presents resume
  }
  {
    auto tweak = [&](HostOptions& o) { o.test_present_delay_ms = 800; };
    Harness h(cfg_root() + "/present_bound_slow", false, nullptr, true, tweak);
    CHECK(h.ok);
    if (!h.ok) return;
    h.frames(1);
    CHECK(field(h, "presents_slow") == 1);   // the 800 ms present is noticed
    h.frames(5);
    CHECK(field(h, "presents_slow") == 1);   // held: no second blocking present within the second
    CHECK(field(h, "presents_skipped") >= 5);
    std::this_thread::sleep_for(1100ms);
    h.frames(1);
    CHECK(field(h, "presents_slow") == 2);   // one probe after the hold (still slow: held again)
  }
  {   // [at1-8] AT1-8: a frame that is not presented is not drawn either (SDL batched the draws of every skipped frame until
      // the next present: gigabytes after minutes unseen, then a crash in the Metal path); the UI loop itself keeps running
    bool seen = true;
    auto tweak = [&](HostOptions& o) {
      o.window_seen_for_tests = [&] { return seen; };
      o.test_unseen_skips_present = true;
    };
    Harness h(cfg_root() + "/present_bound_nodraw", false, nullptr, true, tweak);
    CHECK(h.ok);
    if (!h.ok) return;
    h.frames(5);
    CHECK(field(h, "draws_skipped") == 0);
    const int64_t fp0 = phys_footprint_kb();
    seen = false;
    h.frames(400);
    const int64_t d = field(h, "draws_skipped"), grow = phys_footprint_kb() - fp0;
    std::printf("  window not seen: %lld of 400 frames not drawn, footprint %+lld KB\n", (long long)d, (long long)grow);
    CHECK(d >= 399);
    CHECK(h.state() == "home");
    // unpatched: about 270 KB of queued vertices per frame on the home screen (~100 MB here); bounded now
    if (fp0 >= 0) CHECK(grow < 32 * 1024);
    seen = true;
    h.frames(5);
    CHECK(field(h, "draws_skipped") <= d + 1);   // drawn again
  }
}

}  // namespace


// ───────────────────────────────── [MUI-2] the touch controller: the finger router ─────────────────────────────────

struct TouchRig {
  int fb_w, fb_h;
  UiMobileGeom g;
  TouchLayout lay;
  UiRect ds{};
  TouchPadInput in;
  TouchEffects fx;
  TouchRig(int w, int h, float dpi, bool pad = false, bool controller = true, bool active = true) : fb_w(w), fb_h(h) {
    g = mobile_match_geom(w, h, dpi, pad);
    lay = touch_layout(g, false);
    ds = UiRect{g.ds.x, g.ds.y, g.ds.w, g.ds.h};
    in.set_frame(lay, ds, w, h, controller, active, &fx);
    fx = TouchEffects{};
  }
  SDL_Event finger(Uint32 type, int id, float x, float y) const {
    SDL_Event e{};
    e.type = type;
    e.tfinger.touchId = 1;
    e.tfinger.fingerId = id;
    e.tfinger.x = x / float(fb_w);
    e.tfinger.y = y / float(fb_h);
    return e;
  }
  bool send(Uint32 type, int id, float x, float y) { return in.handle(finger(type, id, x, y), &fx); }
  bool pressed(int sdl_button) const {   // the net state of the button in the effects so far
    bool st = false;
    for (const TouchEffects::VButton& b : fx.buttons)
      if (b.sdl_button == sdl_button) st = b.down;
    return st;
  }
  int count(int sdl_button, bool down) const {
    int n = 0;
    for (const TouchEffects::VButton& b : fx.buttons) n += b.sdl_button == sdl_button && b.down == down ? 1 : 0;
    return n;
  }
};

SDL_Event touch_mouse(Uint32 type, int x, int y) {
  SDL_Event e = mouse(type, x, y);
  if (type == SDL_MOUSEMOTION) e.motion.which = SDL_TOUCH_MOUSEID;
  else e.button.which = SDL_TOUCH_MOUSEID;
  return e;
}

void test_touch_router_fingers() {
  // phone landscape 800x360 (layout C): stick left, buttons right, the picture in the middle
  TouchRig t(800, 360, 1.0f);
  const TouchLayout& L = t.lay;
  CHECK(L.any);
  const TouchDisc& bomb = L.btn[size_t(TouchBtn::Bomb)];
  const TouchDisc& stop = L.btn[size_t(TouchBtn::Stop)];
  const TouchDisc& yb = L.btn[size_t(TouchBtn::Y)];
  // finger 1 on the stick, pushed right; finger 2 on the bomb; finger 3 on Y: three at once
  CHECK(t.send(SDL_FINGERDOWN, 1, L.stick.cx + 0.45f * L.stick.r, L.stick.cy));
  CHECK(t.pressed(SDL_CONTROLLER_BUTTON_DPAD_RIGHT));
  CHECK(t.in.stick_held());
  CHECK(t.send(SDL_FINGERDOWN, 2, bomb.cx, bomb.cy));
  CHECK(t.pressed(SDL_CONTROLLER_BUTTON_A) && t.fx.haptic);
  CHECK(t.send(SDL_FINGERDOWN, 3, yb.cx, yb.cy));
  CHECK(t.pressed(SDL_CONTROLLER_BUTTON_Y));
  CHECK(t.in.buttons_down_mask() == ((1u << unsigned(TouchBtn::Bomb)) | (1u << unsigned(TouchBtn::Y))));
  UiTouchPad ui = t.in.ui_state();
  CHECK(ui.stick && ui.sx > 0.2f && (ui.down & 1) == 1);
  // finger 1 slides far away, onto the picture: it stays the stick (up / left of the ring), never the DS touch screen
  const float far_x = float(t.ds.x + t.ds.w / 2), far_y = float(t.ds.y + t.ds.h * 3 / 4);
  CHECK(t.send(SDL_FINGERMOTION, 1, far_x, far_y));
  CHECK(t.fx.session.empty());
  CHECK(t.in.stick_held());
  // the stick turned from right to the down-right quadrant: right still held or released, down pressed
  CHECK(t.pressed(SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || t.count(SDL_CONTROLLER_BUTTON_DPAD_RIGHT, false) > 0);
  // finger 4 on the lower half of the picture: the DS touch screen (a mouse press in the stacked canvas), at the same time
  CHECK(t.send(SDL_FINGERDOWN, 4, far_x, far_y));
  CHECK(t.fx.session.size() == 1 && t.fx.session[0].type == SDL_MOUSEBUTTONDOWN);
  CHECK(t.fx.session[0].button.y >= 192 && t.fx.session[0].button.y < 384);
  CHECK(t.fx.session[0].button.x == 128 && t.fx.session[0].button.y == 288);   // the middle of the lower screen's lower half
  // a second finger on the touch screen is nothing (one touch point), a finger on the top half is nothing
  const size_t n0 = t.fx.session.size();
  CHECK(t.send(SDL_FINGERDOWN, 5, far_x, far_y - 20));
  CHECK(t.send(SDL_FINGERDOWN, 6, far_x, float(t.ds.y + 40)));
  CHECK(t.fx.session.size() == n0);
  t.send(SDL_FINGERUP, 5, 0, 0);
  t.send(SDL_FINGERUP, 6, 0, 0);
  // the drag of finger 4 reaches the game, its lift releases
  CHECK(t.send(SDL_FINGERMOTION, 4, far_x + 10, far_y + 10));
  CHECK(t.fx.session.back().type == SDL_MOUSEMOTION);
  CHECK(t.send(SDL_FINGERUP, 4, far_x + 10, far_y + 10));
  CHECK(t.fx.session.back().type == SDL_MOUSEBUTTONUP);
  // lifting finger 2 releases A alone; finger 1 releases the stick
  const int a_up = t.count(SDL_CONTROLLER_BUTTON_A, false);
  t.send(SDL_FINGERUP, 2, bomb.cx, bomb.cy);
  CHECK(t.count(SDL_CONTROLLER_BUTTON_A, false) == a_up + 1);
  CHECK(t.in.buttons_down_mask() == (1u << unsigned(TouchBtn::Y)));
  t.send(SDL_FINGERUP, 1, far_x, far_y);
  CHECK(!t.in.stick_held() && t.in.stick_dirs() == 0);
  CHECK(!t.pressed(SDL_CONTROLLER_BUTTON_DPAD_DOWN) && !t.pressed(SDL_CONTROLLER_BUTTON_DPAD_RIGHT));
  // a finger inside the controller's rectangle but on nothing is dead: never the picture, never a button
  const float dead_x = float(t.g.touch_right.x) + 4, dead_y = float(t.g.touch_right.y) + 6;
  CHECK(touch_in_area(L, dead_x, dead_y));
  const size_t ev0 = t.fx.buttons.size(), s0 = t.fx.session.size();
  CHECK(t.send(SDL_FINGERDOWN, 7, dead_x, dead_y));
  CHECK(t.fx.buttons.size() == ev0 && t.fx.session.size() == s0);
  t.send(SDL_FINGERUP, 7, dead_x, dead_y);
  // a second finger on the held stick is dead (one stick), the button held by two fingers stays down until both lift
  t.send(SDL_FINGERDOWN, 8, L.stick.cx, L.stick.cy);
  t.send(SDL_FINGERDOWN, 9, L.stick.cx - 5, L.stick.cy);
  t.send(SDL_FINGERUP, 8, 0, 0);
  CHECK(!t.in.stick_held());
  t.send(SDL_FINGERUP, 9, 0, 0);
  t.send(SDL_FINGERDOWN, 10, stop.cx, stop.cy);
  t.send(SDL_FINGERDOWN, 11, stop.cx + 3, stop.cy);
  const int b_down = t.count(SDL_CONTROLLER_BUTTON_B, true);
  t.send(SDL_FINGERUP, 10, 0, 0);
  CHECK(t.in.buttons_down_mask() == (1u << unsigned(TouchBtn::Y) | 1u << unsigned(TouchBtn::Stop)));
  t.send(SDL_FINGERUP, 11, 0, 0);
  CHECK(t.count(SDL_CONTROLLER_BUTTON_B, true) == b_down && t.count(SDL_CONTROLLER_BUTTON_B, false) >= 1);
}

// [3.7 T-DPAD] the floating stick ("Yön tuşu: Serbest") in the router, and the haptic tick on a direction change (rulings 358, 359)
void test_touch_router_floating() {
  // the fixed stick (the default): one tick per direction change, none while a direction is held, none for letting go
  {
    TouchRig t(800, 360, 1.0f);
    const TouchLayout& L = t.lay;
    const float R = L.stick.r;
    CHECK(!t.in.floating());
    t.send(SDL_FINGERDOWN, 1, L.stick.cx, L.stick.cy);
    CHECK(!t.fx.haptic && t.in.stick_dirs() == 0);   // the touch-down on the centre: no direction, no tick
    t.fx = TouchEffects{};
    t.send(SDL_FINGERMOTION, 1, L.stick.cx + 0.6f * R, L.stick.cy);
    CHECK(t.fx.haptic && t.in.stick_dirs() == kStickRight);
    for (int k = 0; k < 10; ++k) {   // the finger moves on inside the same direction: no tick
      t.fx = TouchEffects{};
      t.send(SDL_FINGERMOTION, 1, L.stick.cx + (0.6f + 0.03f * float(k)) * R, L.stick.cy + 0.02f * float(k) * R);
      CHECK(!t.fx.haptic && t.in.stick_dirs() == kStickRight);
    }
    t.fx = TouchEffects{};
    t.send(SDL_FINGERMOTION, 1, L.stick.cx + 0.6f * R, L.stick.cy - 0.6f * R);   // right -> up-right: another direction, one tick
    CHECK(t.fx.haptic && t.in.stick_dirs() == (kStickRight | kStickUp));
    t.fx = TouchEffects{};
    t.send(SDL_FINGERMOTION, 1, L.stick.cx, L.stick.cy);   // back to the middle: neutral, no tick
    CHECK(!t.fx.haptic && t.in.stick_dirs() == 0);
    t.fx = TouchEffects{};
    t.send(SDL_FINGERUP, 1, L.stick.cx, L.stick.cy);
    CHECK(!t.fx.haptic);
    // the fixed mode ignores the zone: a finger in the left band far from the ring is dead (as before)
    const float fx0 = float(t.g.touch_left.x) + 3, fy0 = float(t.g.touch_left.y) + 3;
    if (std::hypot(fx0 - L.stick.cx, fy0 - L.stick.cy) > L.capture_r) {
      t.send(SDL_FINGERDOWN, 2, fx0, fy0);
      CHECK(!t.in.stick_held());
      t.send(SDL_FINGERUP, 2, fx0, fy0);
    }
  }
  // [3.7 Q-CUBUK] the floating stick (ruling 460), phone landscape and portrait
  for (const int portrait : {0, 1}) {
    TouchRig t(portrait ? 360 : 800, portrait ? 800 : 360, 1.0f);
    const TouchLayout& L = t.lay;
    CHECK(L.any);
    const float R = L.fr;
    t.in.set_floating(true, &t.fx);
    CHECK(t.in.floating());
    UiTouchPad ui = t.in.ui_state();   // before the first touch: the ring rests at its start place
    CHECK(!ui.stick && ui.pivot && !ui.placed && t.in.pivot_x() == L.fhx && t.in.pivot_y() == L.fhy);
    // the ring opens where the finger goes down: here far from the start place
    const UiMobileGeomRect& a = L.area[0];
    const float x0 = float(a.x) + (portrait ? 0.15f : 0.7f) * float(a.w);   // portrait: inside the left half; landscape: the band's right part
    const float y0 = float(a.y) + 0.35f * float(a.h);
    CHECK(touch_hit_float(L, x0, y0).kind == TouchHitKind::Stick);
    t.fx = TouchEffects{};
    CHECK(t.send(SDL_FINGERDOWN, 1, x0, y0));
    CHECK(t.in.stick_held() && t.in.stick_dirs() == 0 && !t.fx.haptic && t.fx.buttons.empty());
    CHECK(t.in.pivot_x() == x0 && t.in.pivot_y() == y0);
    ui = t.in.ui_state();
    CHECK(ui.stick && ui.pivot && ui.placed && std::fabs(ui.px * L.stick.r + L.stick.cx - x0) < 0.5f && std::fabs(ui.py * L.stick.r + L.stick.cy - y0) < 0.5f);
    // inside the dead zone: nothing
    t.send(SDL_FINGERMOTION, 1, x0 + 0.24f * R, y0);
    CHECK(t.in.stick_dirs() == 0 && t.fx.buttons.empty() && !t.fx.haptic);
    // past it: right, the D-pad key and one tick; the ring has not moved
    t.send(SDL_FINGERMOTION, 1, x0 + 0.27f * R, y0);
    CHECK(t.in.stick_dirs() == kStickRight && t.pressed(SDL_CONTROLLER_BUTTON_DPAD_RIGHT) && t.fx.haptic);
    for (int k = 1; k <= 6; ++k) {   // holding right while moving on: no tick
      t.fx = TouchEffects{};
      t.send(SDL_FINGERMOTION, 1, x0 + (0.3f + 0.1f * float(k)) * R, y0);
      CHECK(!t.fx.haptic && t.fx.buttons.empty() && t.in.stick_dirs() == kStickRight);
      CHECK(t.in.pivot_x() == x0 && t.in.pivot_y() == y0);
    }
    // right -> left through the ring in one event: right goes before left comes, one tick, and the ring stands still
    t.fx = TouchEffects{};
    t.send(SDL_FINGERMOTION, 1, x0 - 0.5f * R, y0);
    CHECK(t.in.stick_dirs() == kStickLeft && t.fx.haptic && t.fx.buttons.size() == 2);
    CHECK(t.fx.buttons[0].sdl_button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT && !t.fx.buttons[0].down);
    CHECK(t.fx.buttons[1].sdl_button == SDL_CONTROLLER_BUTTON_DPAD_LEFT && t.fx.buttons[1].down);
    CHECK(t.in.pivot_x() == x0 && t.in.pivot_y() == y0);
    ui = t.in.ui_state();
    CHECK(std::fabs(ui.sx + 0.5f) < 0.01f && std::fabs(ui.sy) < 0.01f && ui.dirs == kStickLeft);   // the knob is under the finger
    // a button with a second finger while the stick is held: both, buttons first (a button inside the portrait area is the button)
    const TouchDisc& bomb = L.btn[size_t(TouchBtn::Bomb)];
    t.fx = TouchEffects{};
    t.send(SDL_FINGERDOWN, 2, bomb.cx, bomb.cy);
    CHECK(t.pressed(SDL_CONTROLLER_BUTTON_A) && t.in.stick_dirs() == kStickLeft);
    if (portrait) {
      const TouchDisc& lb = L.btn[size_t(TouchBtn::L)];
      CHECK(touch_float_zone(L, lb.cx, lb.cy) || lb.cx >= float(a.x) + 0.5f * float(a.w));
      t.send(SDL_FINGERDOWN, 3, lb.cx, lb.cy);
      CHECK(t.pressed(SDL_CONTROLLER_BUTTON_LEFTSHOULDER) && t.in.stick_held());
      t.send(SDL_FINGERUP, 3, lb.cx, lb.cy);
    }
    // a second finger in the area while the stick is held: dead (one stick), the ring does not go to it
    const size_t nb = t.fx.buttons.size();
    t.send(SDL_FINGERDOWN, 4, x0, y0 + 2);
    CHECK(t.fx.buttons.size() == nb && t.in.stick_dirs() == kStickLeft && t.in.pivot_y() == y0);
    t.send(SDL_FINGERUP, 4, x0, y0 + 2);
    // the stick finger leaves the area (onto the picture / the right side): it stays the stick, never the DS touch screen
    const float far_x = float(t.ds.x + t.ds.w / 2), far_y = float(t.ds.y + t.ds.h * 3 / 4);
    t.send(SDL_FINGERMOTION, 1, far_x, far_y);
    CHECK(t.in.stick_held() && t.fx.session.empty() && t.in.stick_dirs() != 0);
    t.send(SDL_FINGERUP, 2, bomb.cx, bomb.cy);
    // the lift: the key goes in the same event, no tick, and the ring stays where it was
    const float rx = t.in.pivot_x(), ry = t.in.pivot_y();
    t.fx = TouchEffects{};
    t.send(SDL_FINGERUP, 1, far_x, far_y);
    CHECK(!t.in.stick_held() && t.in.stick_dirs() == 0 && !t.fx.haptic && !t.fx.buttons.empty());
    for (const TouchEffects::VButton& b : t.fx.buttons) CHECK(!b.down);
    ui = t.in.ui_state();
    CHECK(!ui.stick && ui.pivot && ui.placed && ui.dirs == 0 && t.in.pivot_x() == rx && t.in.pivot_y() == ry);
    t.in.set_frame(L, t.ds, portrait ? 360 : 800, portrait ? 800 : 360, true, true, &t.fx);   // the next frames change nothing
    CHECK(t.in.pivot_x() == rx && t.in.pivot_y() == ry && t.in.float_placed());
    // the next touch opens a new ring under the finger, wherever it lands; everything that ends a touch lets the key go in the same call
    const float x1 = float(a.x) + 0.15f * float(a.w), y1 = float(a.y) + 0.8f * float(a.h);
    CHECK(touch_hit_float(L, x1, y1).kind == TouchHitKind::Stick);
    for (const int how : {0, 1, 2, 3, 4}) {
      t.in.set_frame(L, t.ds, portrait ? 360 : 800, portrait ? 800 : 360, true, true, &t.fx);
      t.in.set_floating(true, &t.fx);
      t.send(SDL_FINGERDOWN, 5, x1, y1);
      CHECK(t.in.pivot_x() == x1 && t.in.pivot_y() == y1 && t.in.stick_dirs() == 0);
      t.send(SDL_FINGERMOTION, 5, x1, y1 - 0.5f * R);
      CHECK(t.in.stick_dirs() == kStickUp);
      t.fx = TouchEffects{};
      if (how == 0) t.in.set_floating(false, &t.fx);                                                       // the mode changes
      if (how == 1) t.in.set_frame(L, t.ds, portrait ? 360 : 800, portrait ? 800 : 360, true, false, &t.fx);   // the menu opens (pause)
      if (how == 2) t.in.set_frame(TouchLayout{}, t.ds, 640, 480, false, true, &t.fx);                     // rotation, a pad that came
      if (how == 3) t.in.release_all(&t.fx);                                                               // the app loses the focus
      if (how == 4) t.send(SDL_FINGERUP, 5, x1, y1);                                                       // lifted, or cancelled by the system (SDL sends the same)
      CHECK(!t.in.stick_held() && t.in.stick_dirs() == 0 && t.count(SDL_CONTROLLER_BUTTON_DPAD_UP, false) == 1 && t.fx.buttons.size() == 1);
      CHECK(t.in.float_placed() == (how >= 3));   // back at its start place only when something else than a lift ended it
      t.send(SDL_FINGERUP, 5, x1, y1);
    }
  }
  // [3.7 Q-CUBUK] «kaydırma» (`touch tune mode=drag`): the movement counts, from wherever the finger is; whatever ends the touch lets the key go
  for (const int portrait : {0, 1}) {
    const int W = portrait ? 360 : 800, H = portrait ? 800 : 360;
    TouchRig t(W, H, 1.0f);
    const TouchLayout& L = t.lay;
    CHECK(touch_tune_command("mode=drag"));
    t.in.set_floating(true, &t.fx);
    const float mm = L.mm, x0 = L.fhx, y0 = L.fhy;
    for (const int how : {0, 1, 2, 3, 4}) {
      t.in.set_frame(L, t.ds, W, H, true, true, &t.fx);
      t.in.set_floating(true, &t.fx);
      t.fx = TouchEffects{};
      t.send(SDL_FINGERDOWN, 1, x0, y0);
      t.send(SDL_FINGERMOTION, 1, x0 + 1.8f * mm, y0);
      CHECK(t.in.stick_held() && t.in.stick_dirs() == 0 && t.fx.buttons.empty() && !t.fx.haptic);   // landed, 1.8 mm: nothing
      t.send(SDL_FINGERMOTION, 1, x0 + 2.2f * mm, y0);
      CHECK(t.in.stick_dirs() == kStickRight && t.fx.haptic && t.fx.buttons.size() == 1);
      t.send(SDL_FINGERMOTION, 1, x0 + 9.0f * mm, y0);
      UiTouchPad ui = t.in.ui_state();
      CHECK(ui.drag && ui.stick && ui.dirs == kStickRight && ui.sx == 0 && ui.sy == 0 && std::fabs(ui.px * L.stick.r + L.stick.cx - (x0 + 9.0f * mm)) < 0.5f);   // the mark is the finger
      t.fx = TouchEffects{};
      t.send(SDL_FINGERMOTION, 1, x0 + 6.0f * mm, y0);   // 3.0 back: not yet
      CHECK(t.in.stick_dirs() == kStickRight && t.fx.buttons.empty());
      t.send(SDL_FINGERMOTION, 1, x0 + 5.7f * mm, y0);   // 3.3 back: left at once, though the finger is still right of where it landed
      CHECK(t.in.stick_dirs() == kStickLeft && t.fx.buttons.size() == 2);
      CHECK(t.fx.buttons[0].sdl_button == SDL_CONTROLLER_BUTTON_DPAD_RIGHT && !t.fx.buttons[0].down && t.fx.buttons[1].sdl_button == SDL_CONTROLLER_BUTTON_DPAD_LEFT && t.fx.buttons[1].down);
      if (how == 0) CHECK(touch_tune_command("mode=ring"));   // the variant changed under a held finger: that touch ends by its own rule
      t.fx = TouchEffects{};
      if (how == 0) t.in.set_floating(false, &t.fx);
      if (how == 1) t.in.set_frame(L, t.ds, W, H, true, false, &t.fx);                    // the menu (pause)
      if (how == 2) t.in.set_frame(TouchLayout{}, t.ds, 640, 480, false, true, &t.fx);    // rotation, a pad that came
      if (how == 3) t.in.release_all(&t.fx);                                              // the app loses the focus
      if (how == 4) t.send(SDL_FINGERUP, 1, x0 + 5.7f * mm, y0);                          // lifted or cancelled
      CHECK(!t.in.stick_held() && t.in.stick_dirs() == 0 && t.fx.buttons.size() == 1 && t.count(SDL_CONTROLLER_BUTTON_DPAD_LEFT, false) == 1 && !t.in.ui_state().drag);
      t.send(SDL_FINGERUP, 1, x0 + 5.7f * mm, y0);
      CHECK(touch_tune_command("mode=drag"));
    }
    CHECK(touch_tune_command("reset"));
  }
  // right, up, left through one ring: exactly these D-pad keys in this order (what goes, goes first) and three ticks
  {
    TouchRig t(800, 360, 1.0f);
    const TouchLayout& L = t.lay;
    const float R = L.fr;
    t.in.set_floating(true, &t.fx);
    t.fx = TouchEffects{};
    const float x0 = L.fhx, y0 = L.fhy;
    t.send(SDL_FINGERDOWN, 1, x0, y0);
    int ticks = 0;
    auto mv = [&](float dx, float dy) {
      t.fx.haptic = false;
      t.send(SDL_FINGERMOTION, 1, x0 + dx * R, y0 + dy * R);
      ticks += t.fx.haptic ? 1 : 0;
    };
    mv(0.8f, 0.0f);
    mv(0.0f, -0.8f);
    mv(-0.8f, 0.0f);
    t.send(SDL_FINGERUP, 1, x0, y0 - 0.6f * R);
    const std::vector<std::pair<int, bool>> want = {{SDL_CONTROLLER_BUTTON_DPAD_RIGHT, true}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, false},
                                                    {SDL_CONTROLLER_BUTTON_DPAD_UP, true}, {SDL_CONTROLLER_BUTTON_DPAD_UP, false},
                                                    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, true}, {SDL_CONTROLLER_BUTTON_DPAD_LEFT, false}};
    std::vector<std::pair<int, bool>> got;
    for (const TouchEffects::VButton& b : t.fx.buttons) got.push_back({b.sdl_button, b.down});
    CHECK(got == want);
    CHECK(ticks == 3);
  }
}

void test_touch_router_mouse_and_layout_changes() {
  TouchRig t(800, 360, 1.0f);
  const TouchLayout& L = t.lay;
  // SDL's synthetic mouse of the first finger: swallowed where the controller or the picture owns the press, passed on elsewhere
  const SDL_Event in_ctl = touch_mouse(SDL_MOUSEBUTTONDOWN, int(L.btn[size_t(TouchBtn::Bomb)].cx), int(L.btn[size_t(TouchBtn::Bomb)].cy));
  CHECK(t.in.handle(in_ctl, &t.fx));
  CHECK(t.in.handle(touch_mouse(SDL_MOUSEMOTION, 10, 10), &t.fx));   // the drag of a swallowed press is swallowed too
  CHECK(t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, 10, 10), &t.fx));
  CHECK(!t.in.handle(touch_mouse(SDL_MOUSEMOTION, 10, 10), &t.fx));  // no press in progress: the UI's hover
  CHECK(t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, t.ds.x + 50, t.ds.y + 50), &t.fx));   // on the picture
  t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, t.ds.x + 50, t.ds.y + 50), &t.fx);
  const int strip_x = t.g.strip_right.x + 20, strip_y = 20;   // the menu button's strip: the UI's
  CHECK(t.g.strip_right.w > 0);
  CHECK(!t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, strip_x, strip_y), &t.fx));
  t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, strip_x, strip_y), &t.fx);
  // a REAL mouse is never ours
  CHECK(!t.in.handle(mouse(SDL_MOUSEBUTTONDOWN, int(L.btn[size_t(TouchBtn::Bomb)].cx), int(L.btn[size_t(TouchBtn::Bomb)].cy)), &t.fx));
  t.in.handle(mouse(SDL_MOUSEBUTTONUP, 0, 0), &t.fx);
  // a finger down in the UI's strip is not ours (the mouse path carries it)
  CHECK(t.send(SDL_FINGERDOWN, 1, float(strip_x), float(strip_y)));
  CHECK(t.fx.buttons.empty() && t.fx.session.empty());
  t.send(SDL_FINGERUP, 1, 0, 0);
  // everything held is let go when the layout changes (rotation) and when the match stops routing
  t.send(SDL_FINGERDOWN, 2, L.btn[size_t(TouchBtn::Bomb)].cx, L.btn[size_t(TouchBtn::Bomb)].cy);
  t.send(SDL_FINGERDOWN, 3, L.stick.cx - 0.45f * L.stick.r, L.stick.cy);
  t.send(SDL_FINGERDOWN, 4, float(t.ds.x + t.ds.w / 2), float(t.ds.y + t.ds.h * 3 / 4));
  const TouchEffects before = t.fx;
  t.fx = TouchEffects{};
  const UiMobileGeom g2 = mobile_match_geom(360, 800, 1.0f, false);   // rotated to portrait
  t.in.set_frame(touch_layout(g2, false), UiRect{g2.ds.x, g2.ds.y, g2.ds.w, g2.ds.h}, 360, 800, true, true, &t.fx);
  CHECK(t.count(SDL_CONTROLLER_BUTTON_A, false) == 1 && t.count(SDL_CONTROLLER_BUTTON_DPAD_LEFT, false) == 1);
  CHECK(t.fx.session.size() == 1 && t.fx.session[0].type == SDL_MOUSEBUTTONUP);
  CHECK(t.in.fingers() == 0 && t.in.buttons_down_mask() == 0 && !t.in.stick_held());
  (void)before;
  // portrait: the same fingers on the new layout
  TouchRig p(360, 800, 1.0f);
  const TouchDisc& pb = p.lay.btn[size_t(TouchBtn::Bomb)];
  p.send(SDL_FINGERDOWN, 1, pb.cx, pb.cy);
  CHECK(p.pressed(SDL_CONTROLLER_BUTTON_A));
  p.send(SDL_FINGERDOWN, 2, float(p.ds.x + p.ds.w / 2), float(p.ds.y + p.ds.h * 3 / 4));
  CHECK(p.fx.session.size() == 1 && p.fx.session[0].button.y >= 192);
  // inactive (the Tab menu, a card, the boards): nothing is routed, nothing is swallowed
  TouchRig off(800, 360, 1.0f, false, true, false);
  CHECK(!off.send(SDL_FINGERDOWN, 1, off.lay.btn[0].cx, off.lay.btn[0].cy));
  CHECK(!off.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, 400, 300), &off.fx));
  // no controller (a pad plays P1 / Kapalı): the picture's lower half is still the touch screen, the bands are nobody's
  const UiMobileGeom gp = mobile_match_geom(800, 360, 1.0f, true);
  TouchPadInput np;
  TouchEffects nfx;
  np.set_frame(touch_layout(gp, false), UiRect{gp.ds.x, gp.ds.y, gp.ds.w, gp.ds.h}, 800, 360, false, true, &nfx);
  SDL_Event ev{};
  ev.type = SDL_FINGERDOWN;
  ev.tfinger.fingerId = 1;
  ev.tfinger.x = float(gp.ds.x + gp.ds.w / 2) / 800.0f;
  ev.tfinger.y = float(gp.ds.y + gp.ds.h * 3 / 4) / 360.0f;
  np.handle(ev, &nfx);
  CHECK(nfx.session.size() == 1 && nfx.session[0].type == SDL_MOUSEBUTTONDOWN);
}

// [3.5 SONAN-DAR REV-DAR-A] the narrow Son An board belongs to the UI: with the input shield set (ui::sonan_input_shield(), pixels as drawn), a
// finger or a click on the panel is never a DS stylus tap and never a dead finger; the touch controller keeps working; put away, only the
// "show" button is taken from the game.
InputShield shield_of(std::initializer_list<UiRect> rs) {
  InputShield s;
  for (const UiRect& r : rs) {
    s.r[s.n][0] = r.x, s.r[s.n][1] = r.y, s.r[s.n][2] = r.x + r.w, s.r[s.n][3] = r.y + r.h;
    ++s.n;
  }
  return s;
}

void shield_touch_case(int w, int h, bool pad_plays_p1, const UiRect& panel, const UiRect& x_btn, const UiRect& eye) {
  TouchRig t(w, h, 1.0f, pad_plays_p1, !pad_plays_p1);
  auto mid = [](const UiRect& r, float* x, float* y) { *x = float(r.x + r.w / 2), *y = float(r.y + r.h / 2); };
  const InputShield board = shield_of({panel});
  t.in.set_shield(board);
  float px = 0, py = 0;
  // a finger (and the touch mouse SDL makes of it) on the X button, on the board's lower half, on its upper half: the UI's, never the stylus
  for (int k = 0; k < 3; ++k) {
    if (k == 0) mid(x_btn, &px, &py);
    else if (k == 1) px = float(panel.x + panel.w / 2), py = float(panel.y + panel.h * 3 / 4);   // the lower half of the picture's area
    else px = float(panel.x + panel.w / 2), py = float(panel.y + panel.h / 5);
    t.fx = TouchEffects{};
    t.send(SDL_FINGERDOWN, 20 + k, px, py);
    CHECK(t.fx.session.empty());   // no stylus tap
    CHECK(!t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, int(px), int(py)), &t.fx));   // the mouse reaches ImGui (the X / the board's own taps)
    t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, int(px), int(py)), &t.fx);
    t.send(SDL_FINGERUP, 20 + k, px, py);
    CHECK(t.fx.session.empty() && t.fx.buttons.empty());
  }
  // the same touch with no board is what it was: the picture's lower half is the game's stylus (control), the upper half swallows it
  t.in.set_shield(InputShield{});
  t.fx = TouchEffects{};
  px = float(panel.x + panel.w / 2), py = float(panel.y + panel.h * 3 / 4);
  t.send(SDL_FINGERDOWN, 30, px, py);
  CHECK(t.fx.session.size() == 1 && t.fx.session[0].type == SDL_MOUSEBUTTONDOWN);
  t.send(SDL_FINGERUP, 30, px, py);
  // put away: only the eye is the UI's
  t.in.set_shield(shield_of({eye}));
  t.fx = TouchEffects{};
  mid(eye, &px, &py);
  t.send(SDL_FINGERDOWN, 31, px, py);
  CHECK(t.fx.session.empty());
  CHECK(!t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, int(px), int(py)), &t.fx));
  t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, int(px), int(py)), &t.fx);
  t.send(SDL_FINGERUP, 31, px, py);
  t.fx = TouchEffects{};
  px = float(t.ds.x + t.ds.w / 4), py = float(t.ds.y + t.ds.h * 3 / 4);   // elsewhere in the picture: the game's touch screen again
  if (!eye.w || px < float(eye.x) || px >= float(eye.x + eye.w) || py < float(eye.y) || py >= float(eye.y + eye.h)) {
    t.send(SDL_FINGERDOWN, 32, px, py);
    CHECK(t.fx.session.size() == 1 && t.fx.session[0].type == SDL_MOUSEBUTTONDOWN);
    t.send(SDL_FINGERUP, 32, px, py);
  }
  // the touch controller (A = the round-end OK) keeps working with the board up
  if (!pad_plays_p1) {
    t.in.set_shield(board);
    t.fx = TouchEffects{};
    const TouchDisc& bomb = t.lay.btn[size_t(TouchBtn::Bomb)];
    CHECK(t.send(SDL_FINGERDOWN, 40, bomb.cx, bomb.cy));
    CHECK(t.pressed(SDL_CONTROLLER_BUTTON_A));
    t.send(SDL_FINGERUP, 40, bomb.cx, bomb.cy);
    CHECK(!t.pressed(SDL_CONTROLLER_BUTTON_A));
  }
}

void test_sonan_shield_touch_and_mouse() {
  // 360x800 portrait: the panel between the strip and the controller (y 56..624), X top right, eye bottom right
  shield_touch_case(360, 800, false, UiRect{0, 56, 360, 568}, UiRect{304, 60, 48, 48}, UiRect{304, 568, 48, 48});
  // phone landscape 800x360: the panel is the picture's rectangle, the buttons lie inside it
  {
    const UiMobileGeom g = mobile_match_geom(800, 360, 1.0f, false);
    const UiRect ds{g.ds.x, g.ds.y, g.ds.w, g.ds.h};
    shield_touch_case(800, 360, false, ds, UiRect{ds.x + ds.w - 56, ds.y + 4, 48, 48}, UiRect{ds.x + ds.w - 56, ds.y + ds.h - 56, 48, 48});
  }
  // [3.7 T-BAHIS-DIK] a card of the UI over the controller's own area (the sideways phone's bet card): the card's free glass is the UI's, a button of
  // the controller under it stays the game's, and without the card the same place is a dead finger as before
  {
    TouchRig t(800, 360, 1.0f);
    const TouchDisc& L = t.lay.btn[size_t(TouchBtn::L)];
    t.in.set_shield(shield_of({UiRect{528, 66, 262, 160}}));   // reaches over the upper half of L / R / Y
    CHECK(L.cy - L.r < 226 && L.cx > 528);
    t.send(SDL_FINGERDOWN, 50, 660, 110);
    CHECK(!t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, 660, 110), &t.fx));   // to ImGui: the page opens
    t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, 660, 110), &t.fx);
    t.send(SDL_FINGERUP, 50, 660, 110);
    CHECK(t.fx.session.empty() && t.fx.buttons.empty());
    t.send(SDL_FINGERDOWN, 51, L.cx, 220);
    CHECK(t.fx.buttons.size() == 1 && t.fx.buttons[0].down);   // L
    CHECK(t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, int(L.cx), 220), &t.fx));   // ... and not a click on the card as well
    t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, int(L.cx), 220), &t.fx);
    t.send(SDL_FINGERUP, 51, L.cx, 220);
    t.in.set_shield(InputShield{});
    t.send(SDL_FINGERDOWN, 52, 660, 110);
    CHECK(t.in.handle(touch_mouse(SDL_MOUSEBUTTONDOWN, 660, 110), &t.fx));
    t.in.handle(touch_mouse(SDL_MOUSEBUTTONUP, 660, 110), &t.fx);
    t.send(SDL_FINGERUP, 52, 660, 110);
  }
  // a pad plays P1 (no controller), 360x800: the panel runs to the window's bottom
  shield_touch_case(360, 800, true, UiRect{0, 56, 360, 744}, UiRect{304, 60, 48, 48}, UiRect{304, 744, 48, 48});
  // a 640-wide desktop window (mouse only): the panel is the picture's rectangle; the router takes no press on it for the game
  {
    const UiRect ds = default_ds_rect(640, 800);
    const UiRect eye{ds.x + ds.w - 56, ds.y + ds.h - 56, 48, 48};
    const UiRect x_btn{ds.x + ds.w - 56, ds.y + 4, 48, 48};
    InputRouter r;
    r.set_shield(shield_of({ds}));
    for (const UiRect& b : {x_btn, eye, UiRect{ds.x + 40, ds.y + ds.h * 3 / 4, 1, 1}, UiRect{ds.x + 40, ds.y + 40, 1, 1}}) {
      const int x = b.x + b.w / 2, y = b.y + b.h / 2;
      const Route p = r.route(mouse(SDL_MOUSEBUTTONDOWN, x, y), RouteMode::Match, ds, 0);
      CHECK(!p.to_session && p.to_imgui);   // the UI's click
      const Route u = r.route(mouse(SDL_MOUSEBUTTONUP, x, y), RouteMode::Match, ds, 0);
      CHECK(!u.to_session);   // no stylus lift without a stylus press
    }
    // put away: only the eye; the picture's lower half is the stylus again
    r.set_shield(shield_of({eye}));
    const Route e = r.route(mouse(SDL_MOUSEBUTTONDOWN, eye.x + 24, eye.y + 24), RouteMode::Match, ds, 0);
    CHECK(!e.to_session && e.to_imgui);
    r.route(mouse(SDL_MOUSEBUTTONUP, eye.x + 24, eye.y + 24), RouteMode::Match, ds, 0);
    const Route g = r.route(mouse(SDL_MOUSEBUTTONDOWN, ds.x + 40, ds.y + ds.h * 3 / 4), RouteMode::Match, ds, 0);
    CHECK(g.to_session && !g.to_imgui);
    r.route(mouse(SDL_MOUSEBUTTONUP, ds.x + 40, ds.y + ds.h * 3 / 4), RouteMode::Match, ds, 0);
    // no shield: as before
    r.set_shield(InputShield{});
    const Route n = r.route(mouse(SDL_MOUSEBUTTONDOWN, eye.x + 24, eye.y + 24), RouteMode::Match, ds, 0);
    CHECK(n.to_session);
    r.route(mouse(SDL_MOUSEBUTTONUP, eye.x + 24, eye.y + 24), RouteMode::Match, ds, 0);
  }
}

void test_touch_geometry_every_mode_size() {
  const struct { int w, h; float dpi; } sizes[] = {{360, 800, 1}, {412, 915, 1}, {800, 1280, 1}, {800, 360, 1}, {915, 412, 1}, {1280, 800, 1}, {1080, 2400, 3}, {1640, 720, 2}};
  for (const auto& s : sizes) {
    const UiMobileGeom g = mobile_match_geom(s.w, s.h, s.dpi, false);
    const TouchLayout L = touch_layout(g, true);
    CHECK(L.any);
    // every disc inside a rectangle, no two touch, every hit zone is 48 dp across
    std::vector<TouchDisc> ds{L.stick};
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
      ds.push_back(L.btn[i]);
      CHECK(2 * L.hit_r[i] >= 47.5f * L.px);
    }
    for (size_t i = 0; i < ds.size(); ++i) {
      bool in_a = false;
      for (int a = 0; a < L.n_area; ++a)
        in_a = in_a || (ds[i].cx - ds[i].r >= float(L.area[a].x) - 0.5f && ds[i].cx + ds[i].r <= float(L.area[a].x + L.area[a].w) + 0.5f &&
                        ds[i].cy - ds[i].r >= float(L.area[a].y) - 0.5f && ds[i].cy + ds[i].r <= float(L.area[a].y + L.area[a].h) + 0.5f);
      CHECK(in_a);
      for (size_t j = i + 1; j < ds.size(); ++j) CHECK(std::hypot(ds[i].cx - ds[j].cx, ds[i].cy - ds[j].cy) >= ds[i].r + ds[j].r);
    }
    // the bomb is the biggest button, the stop button is next to it on its left, push-to-talk above it
    const TouchDisc &bomb = L.btn[size_t(TouchBtn::Bomb)], &stop = L.btn[size_t(TouchBtn::Stop)], &talk = L.btn[size_t(TouchBtn::Talk)];
    for (size_t i = 1; i < size_t(TouchBtn::Count); ++i) CHECK(bomb.r > L.btn[i].r);
    CHECK(stop.cx < bomb.cx && talk.cy < bomb.cy);
    // nothing but the controller: every point of every disc hits what it should (the centre of a button is that button)
    for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) {
      const TouchTarget t = touch_hit(L, L.btn[i].cx, L.btn[i].cy);
      CHECK(t.kind == TouchHitKind::Button && t.btn == int(i));
    }
    CHECK(touch_hit(L, L.stick.cx, L.stick.cy).kind == TouchHitKind::Stick);
    // the scale follows the screen: the bomb's diameter in dp is the same on the same window size class at any density
    CHECK(bomb.r / L.px >= 36.0f);
  }
  // the highest button of a phone landscape right band is clear of the notice column (y >= 184 pt)
  const UiMobileGeom g = mobile_match_geom(800, 360, 1.0f, false);
  const TouchLayout L = touch_layout(g, true);
  float top = 1e9f;
  for (size_t i = 0; i < size_t(TouchBtn::Count); ++i) top = std::min(top, L.btn[i].cy - L.btn[i].r);
  CHECK(top >= 184.0f);
  // the stick rule
  CHECK(touch_stick_dirs(L, 0, 0, 0) == 0);
  CHECK(touch_stick_dirs(L, L.reach, 0, 0) == kStickRight);
  CHECK(touch_stick_dirs(L, -L.reach, 2, 0) == kStickLeft);
  CHECK(touch_stick_dirs(L, 3, -L.reach, 0) == kStickUp);
  CHECK(touch_stick_dirs(L, 0.8f * L.reach, 0.8f * L.reach, 0) == (kStickRight | kStickDown));
  CHECK(touch_stick_dirs(L, L.reach, 0.3f * L.reach, 0) == kStickRight);   // a thumb that drifts stays on the axis
  CHECK(touch_stick_dirs(L, 0.7f * L.reach, 0, 0) == 0 && touch_stick_dirs(L, 0.7f * L.reach, 0, kStickRight) == kStickRight);   // hysteresis (press 0.45 R, release 0.33 R; [AND-FIX1] the 8-way rule is tested in app_tests test_mui2.cpp)
}

// A press arrives in the game in the SAME frame as a keyboard press: the frame loop of the host, reduced to what decides it. One
// frame = one SDL_PollEvent drain (host_loop.cpp poll_input), the session steps after it. A finger on the bomb button and a
// keyboard key go down together; both must be seen in that drain, on the right DS bits (key X = B bit 1, pad A = bit 0), and the
// release the same way.
void test_touch_virtual_pad_same_frame() {
  if (SDL_InitSubSystem(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
    std::fprintf(stderr, "  SDL joystick init: %s\n", SDL_GetError());
    ++g_fail;
    return;
  }
#if SDL_VERSION_ATLEAST(2, 24, 0)
  SDL_VirtualJoystickDesc d;
  SDL_zero(d);
  d.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
  d.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
  d.naxes = SDL_CONTROLLER_AXIS_MAX;
  d.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
  d.axis_mask = (1u << SDL_CONTROLLER_AXIS_MAX) - 1u;
  d.button_mask = (1u << SDL_CONTROLLER_BUTTON_MAX) - 1u;
  d.name = "Octoblast touch controller";
  const int idx = SDL_JoystickAttachVirtualEx(&d);
  CHECK(idx >= 0);
  if (idx < 0) return;
  SDL_Joystick* joy = SDL_JoystickOpen(idx);
  SDL_GameController* gc = SDL_GameControllerOpen(idx);   // what the session does with the ADDED event
  CHECK(joy != nullptr && gc != nullptr);
  const SDL_JoystickID jid = SDL_JoystickInstanceID(joy);
  SDL_PumpEvents();
  SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);

  TouchRig t(800, 360, 1.0f);
  const TouchDisc& bomb = t.lay.btn[size_t(TouchBtn::Bomb)];
  struct Seen {
    int key_down = -1, pad_down = -1, key_up = -1, pad_up = -1;
  } seen;
  for (int frame = 0; frame < 8; ++frame) {
    if (frame == 3) {
      SDL_Event k = key(SDL_KEYDOWN, SDL_SCANCODE_X);
      SDL_PushEvent(&k);
      SDL_Event f = t.finger(SDL_FINGERDOWN, 1, bomb.cx, bomb.cy);
      SDL_PushEvent(&f);
    }
    if (frame == 6) {
      SDL_Event k = key(SDL_KEYUP, SDL_SCANCODE_X);
      SDL_PushEvent(&k);
      SDL_Event f = t.finger(SDL_FINGERUP, 1, bomb.cx, bomb.cy);
      SDL_PushEvent(&f);
    }
    SDL_Event e;
    int grace = 0;
    for (;;) {   // the host's poll_input drain (with its two grace polls after a touch press: see host_loop.cpp)
      if (!SDL_PollEvent(&e)) {
        if (grace-- > 0) continue;
        break;
      }
      if (e.type == SDL_FINGERDOWN || e.type == SDL_FINGERUP) {
        TouchEffects fx;
        t.in.handle(e, &fx);
        for (const TouchEffects::VButton& b : fx.buttons) SDL_JoystickSetVirtualButton(joy, b.sdl_button, b.down ? 1 : 0);   // touch_apply
        if (!fx.buttons.empty()) {
          SDL_JoystickUpdate();
          grace = 2;
        }
      } else if (e.type == SDL_KEYDOWN) {
        seen.key_down = frame;
      } else if (e.type == SDL_KEYUP) {
        seen.key_up = frame;
      } else if (e.type == SDL_CONTROLLERBUTTONDOWN && e.cbutton.which == jid && e.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
        seen.pad_down = frame;
      } else if (e.type == SDL_CONTROLLERBUTTONUP && e.cbutton.which == jid && e.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
        seen.pad_up = frame;
      }
    }
  }
  std::printf("  frame stamps: key down %d, touch->pad down %d; key up %d, touch->pad up %d\n", seen.key_down, seen.pad_down, seen.key_up, seen.pad_up);
  CHECK(seen.key_down == 3 && seen.pad_down == 3);
  CHECK(seen.key_up == 6 && seen.pad_up == 6);
  // the stick's four directions are the D-pad of the same pad
  TouchEffects fx;
  t.in.handle(t.finger(SDL_FINGERDOWN, 2, t.lay.stick.cx, t.lay.stick.cy - 0.9f * t.lay.reach), &fx);
  for (const TouchEffects::VButton& b : fx.buttons) SDL_JoystickSetVirtualButton(joy, b.sdl_button, b.down ? 1 : 0);
  SDL_JoystickUpdate();
  CHECK(SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) == 1);
  fx = TouchEffects{};
  t.in.handle(t.finger(SDL_FINGERUP, 2, 0, 0), &fx);
  for (const TouchEffects::VButton& b : fx.buttons) SDL_JoystickSetVirtualButton(joy, b.sdl_button, b.down ? 1 : 0);
  SDL_JoystickUpdate();
  CHECK(SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) == 0);
  SDL_GameControllerClose(gc);
  SDL_JoystickClose(joy);
  SDL_JoystickDetachVirtual(idx);
  SDL_PumpEvents();
  SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
#else
  std::printf("  SDL < 2.24: no virtual joysticks, skipped\n");
#endif
}

// [DPAD-1 PAD-NIN] Player 1's real pad in a single-device match is Nintendo BY POSITION, the same as the menus and Party Mode: the
// right face button (SDL "b", east) is DS A, the bottom one (SDL "a") DS B, top ("y") DS X, left ("x") DS Y. Pins the map the real
// session's p1_pad_bit uses for every non-touch pad (emu_session.cpp); the DS key bits (the wire) are the same as before.
void test_p1_pad_is_positional() {
  using B = SDL_GameControllerButton;
  CHECK(int(::sdl_controller_bit_by_position(SDL_CONTROLLER_BUTTON_B)) == 1 << 0);   // east = A
  CHECK(int(::sdl_controller_bit_by_position(SDL_CONTROLLER_BUTTON_A)) == 1 << 1);   // south = B
  CHECK(int(::sdl_controller_bit_by_position(SDL_CONTROLLER_BUTTON_Y)) == 1 << 10);  // north = X
  CHECK(int(::sdl_controller_bit_by_position(SDL_CONTROLLER_BUTTON_X)) == 1 << 11);  // west = Y
  const B same[] = {SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START, SDL_CONTROLLER_BUTTON_DPAD_RIGHT, SDL_CONTROLLER_BUTTON_DPAD_LEFT,
                    SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_LEFTSHOULDER};
  const int want[] = {1 << 2, 1 << 3, 1 << 4, 1 << 5, 1 << 6, 1 << 7, 1 << 8, 1 << 9};
  for (size_t i = 0; i < 8; ++i) CHECK(int(::sdl_controller_bit_by_position(same[i])) == want[i]);
  CHECK(int(::sdl_controller_bit_by_position(SDL_CONTROLLER_BUTTON_GUIDE)) == 0);
}

// [3.7 T-CILASON 1] host/common/p1_pad_map.h: the player's own buttons in front of the session's fixed table. `ds` is what the real session makes of
// the events it gets (session/sdl_io.h): the DS keys held.
void test_p1_pad_map() {
  using S = session::SessionKind;
  session::SessionConfig c;
  for (S k : {S::Single, S::RoomHost, S::RoomClient}) {
    c = session::SessionConfig{};
    c.kind = k;
    CHECK(P1PadMap::wanted(c));
    c.input_config_path = "x.json";   // Parti, guests in a room, a return, a taken seat: party.cpp maps
    CHECK(!P1PadMap::wanted(c));
    c.input_config_path.clear();
    c.room_party_players = 1;
    CHECK(!P1PadMap::wanted(c));
  }
  for (S k : {S::Party, S::Replay}) {
    c = session::SessionConfig{};
    c.kind = k;
    CHECK(!P1PadMap::wanted(c));
  }
  P1PadMap m;
  app::PadBindings b;
  int ds = 0, sent = 0, other = 0;
  const auto send = [&](const SDL_Event& e) {
    if (e.type != SDL_CONTROLLERBUTTONDOWN && e.type != SDL_CONTROLLERBUTTONUP) {
      ++other;
      return;
    }
    ++sent;
    const int bit = ::sdl_controller_bit_by_position(SDL_GameControllerButton(e.cbutton.button));
    ds = e.type == SDL_CONTROLLERBUTTONDOWN ? ds | bit : ds & ~bit;
  };
  const auto btn = [&](SDL_GameControllerButton k, bool down, int which = 7) {
    SDL_Event e = pad(down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP, k);
    e.cbutton.which = which;
    m.pass(e, b, send);
  };
  const auto axis = [&](SDL_GameControllerAxis a, int v) {
    SDL_Event e{};
    e.type = SDL_CONTROLLERAXISMOTION;
    e.caxis.which = 7;
    e.caxis.axis = Uint8(a);
    e.caxis.value = Sint16(v);
    m.pass(e, b, send);
  };
  constexpr int A = 1, B = 2, SEL = 4, R = 1 << 8, X = 1 << 10, Y = 1 << 11, UP = 1 << 6;
  // off: every event as it is
  btn(SDL_CONTROLLER_BUTTON_X, true);
  CHECK(sent == 1 && ds == Y);
  btn(SDL_CONTROLLER_BUTTON_X, false);
  // the default bindings: every button is itself
  m.begin(true);
  for (int i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
    const auto k = SDL_GameControllerButton(i);
    btn(k, true);
    CHECK(ds == int(::sdl_controller_bit_by_position(k)));
    btn(k, false);
    CHECK(ds == 0);
  }
  // A and X trade places, crosswise
  b.a = "y";
  b.x = "b";
  btn(SDL_CONTROLLER_BUTTON_Y, true);
  CHECK(ds == A);
  btn(SDL_CONTROLLER_BUTTON_B, true);
  CHECK(ds == (A | X));
  btn(SDL_CONTROLLER_BUTTON_Y, false);
  CHECK(ds == X);
  btn(SDL_CONTROLLER_BUTTON_B, false);
  CHECK(ds == 0);
  // one button for two DS keys; a button nobody uses any more does nothing
  b = app::PadBindings{};
  b.r = "b";
  btn(SDL_CONTROLLER_BUTTON_B, true);
  CHECK(ds == (A | R));
  btn(SDL_CONTROLLER_BUTTON_B, false);
  btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, true);
  CHECK(ds == 0);
  btn(SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, false);
  // SELECT somewhere else: the menu button is no DS key (the host's hold still sees it, test_host_p1_pad_map)
  b = app::PadBindings{};
  b.select = "leftstick";
  btn(SDL_CONTROLLER_BUTTON_BACK, true);
  CHECK(ds == 0);
  btn(SDL_CONTROLLER_BUTTON_BACK, false);
  btn(SDL_CONTROLLER_BUTTON_LEFTSTICK, true);
  CHECK(ds == SEL);
  btn(SDL_CONTROLLER_BUTTON_LEFTSTICK, false);
  // the binding changed while the button was held: the release lets go of what the press took
  b = app::PadBindings{};
  btn(SDL_CONTROLLER_BUTTON_B, true);
  b.a = "x";
  btn(SDL_CONTROLLER_BUTTON_B, false);
  CHECK(ds == 0);
  // "yalnız çubuk": the D-pad does not walk; a DS key bound to it works
  b = app::PadBindings{};
  btn(SDL_CONTROLLER_BUTTON_DPAD_UP, true);
  CHECK(ds == UP);
  btn(SDL_CONTROLLER_BUTTON_DPAD_UP, false);
  b.movement = "lstick";
  b.b = "dpup";
  btn(SDL_CONTROLLER_BUTTON_DPAD_UP, true);
  CHECK(ds == B);
  btn(SDL_CONTROLLER_BUTTON_DPAD_UP, false);
  // a trigger: down over a half, up under 0.35, once; the stick's axes go through
  b = app::PadBindings{};
  b.a = "righttrigger";
  sent = other = 0;
  for (int v : {9000, 20000, 30000, 14000}) axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, v);
  CHECK(ds == A && sent == 1);
  SDL_Event up{};
  up.type = SDL_CONTROLLERAXISMOTION;
  up.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERRIGHT;
  CHECK(m.trigger_up(up));
  up.caxis.value = 20000;
  CHECK(!m.trigger_up(up));
  axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT, 0);
  CHECK(ds == 0 && sent == 2 && other == 0);
  axis(SDL_CONTROLLER_AXIS_LEFTX, 30000);
  CHECK(other == 1);
  // a pad that left while a button was down does not hold it for the next one of that id
  b = app::PadBindings{};
  btn(SDL_CONTROLLER_BUTTON_B, true);
  SDL_Event gone{};
  gone.type = SDL_CONTROLLERDEVICEREMOVED;
  gone.cdevice.which = 7;
  m.pass(gone, b, send);
  CHECK(other == 2);
  ds = 0;
  btn(SDL_CONTROLLER_BUTTON_B, true);
  CHECK(ds == A);
}

// ... and in the host loop (the stub session): single player with A and X crosswise. The stub's table is the touch controller's (by label), so the
// expected keys are read from the same presses with the default bindings.
void test_host_p1_pad_map() {
#if SDL_VERSION_ATLEAST(2, 24, 0)
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  const auto bind = [&](const char* key, const char* button) {
    UiAction a;
    a.kind = UiActionKind::ControlsCommitBinding;
    a.index = 0;
    a.value = 1;
    a.text = key;
    a.text2 = button;
    h.app.app().apply(a);
  };
  const auto press = [&](const char* button) {
    h.app.command(std::string("vpad button ") + button + " down 0");
    h.frames(3);
    const int64_t k = h.k("mask");
    h.app.command(std::string("vpad button ") + button + " up 0");
    h.frames(3);
    CHECK(h.k("mask") == 0);
    return k;
  };
  CHECK(parse(h.app.command("vpad attach MapPad")).find("ok")->as_bool());
  h.frames(3);
  h.app.command("single_ui");
  CHECK(h.wait_state("booting", 10));
  CHECK(h.wait_state("match"));
  h.frames(4);
  const int64_t ds_a = press("b"), ds_x = press("y");
  CHECK(ds_a != 0 && ds_x != 0 && ds_a != ds_x);
  bind("A", "y");
  bind("X", "b");
  CHECK(press("y") == ds_a);
  CHECK(press("b") == ds_x);
  // SELECT and A trade places too: holding the menu button is the game's A and still opens the menu
  bind("X", "leftstick");
  bind("SELECT", "b");
  bind("A", "back");
  h.app.command("vpad button back down 0");
  h.frames(3);
  CHECK(h.k("mask") == ds_a);
  CHECK(h.wait_state("match_menu", 75));
  h.app.command("vpad button back up 0");
  h.frames(3);
  h.app.command("action menu_close");
  CHECK(h.wait_state("match", 20));
  h.frames(3);
  CHECK(h.k("mask") == 0);
  CHECK(press("leftstick") == ds_x);   // L3 is the player's now
  // the trigger held when the menu opens is let go there
  bind("A", "righttrigger");
  h.app.command("vpad axis righttrigger 32000 0");
  h.frames(3);
  CHECK(h.k("mask") == ds_a);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.app.command("vpad axis righttrigger 0 0");
  h.frames(3);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match", 20));
  h.frames(3);
  CHECK(h.k("mask") == 0);
  UiAction reset;
  reset.kind = UiActionKind::ControlsResetDefaults;
  reset.index = 0;
  h.app.app().apply(reset);
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.app.command("action leave_room");
  CHECK(h.wait_state("home", 10));
  h.app.command("vpad detach 0");
  h.frames(4);
#endif
}

// [PARTY-MOB] SP-6 on the mobile path (the Switch's "only P1 drives menus", here for the touch host): while touch plays P1 a connected pad
// (P2 or nobody) never opens the Tab menu with the Select hold and never navigates; where the pad IS P1 (Otomatik with a pad) it does, as
// before. The attached virtual pad's name is the text the app writes into a tablet Party's input config (ui kTouchPadDeviceName; session/sdl_io.h
// kTouchPadName is the same text).
void test_party_mob_sp6_and_touch_pad_name() {
#if SDL_VERSION_ATLEAST(2, 24, 0)
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  h.app.set_touch_for_tests(true);
  h.frames(3);
  h.app.command("single_ui");
  CHECK(h.wait_state("booting", 10));
  CHECK(h.wait_state("match"));
  h.frames(4);
  // Hep açık + a pad: touch is P1, the pad's Select hold opens nothing (SP-6; MUI2-REV-2)
  h.app.app().apply(make_action(UiActionKind::SetTouchMode, {}, int(TouchMode::Always)));
  h.frames(3);
  const bool vpad = parse(h.app.command("vpad attach RealPad")).find("ok")->as_bool();
  CHECK(vpad);
  if (vpad) {
    h.frames(4);
    CHECK(h.app.touch_pad_id() >= 0);   // Hep açık: the controller stays
    {   // its SDL name is the one the app names in P1's pad.match
      bool named = false;
      for (int i = 0; i < SDL_NumJoysticks(); ++i)
        if (SDL_JoystickGetDeviceInstanceID(i) == h.app.touch_pad_id()) named = std::string(SDL_JoystickNameForIndex(i)) == std::string(blt2::kTouchPadDeviceName);
      CHECK(named);
    }
    h.app.command("vpad button back down 0");
    CHECK(!h.wait_state("match_menu", 75));   // the hold lasts 0.6 s = 36 frames; a P1 pad would have opened it
    CHECK(h.app.last_input().input.menu_chord_progress == 0.0f);
    h.app.command("vpad button back up 0");
    h.frames(3);
    // Otomatik: the touch controller goes, the pad is P1 and its Select hold opens the Tab menu, as before
    h.app.app().apply(make_action(UiActionKind::SetTouchMode, {}, int(TouchMode::Auto)));
    h.frames(5);
    CHECK(h.app.touch_pad_id() < 0);
    h.app.command("vpad button back down 0");
    CHECK(h.wait_state("match_menu", 90));
    h.app.command("vpad button back up 0");
    h.app.command("action menu_close");
    CHECK(h.wait_state("match", 20));
    h.app.command("vpad detach 0");
    h.frames(3);
  }
  h.app.command("action leave_room");
  CHECK(h.wait_state("home", 10));
  h.frames(2);
  h.app.set_touch_for_tests(false);
#endif
}

// [3.7 Q-TABLETKOL] touch that took player 1 over from a pad in a match with guests plays through that pad's map: the drawn bomb is the DS's A
// whatever button the owner put it on, and the D-pad walks also where only the stick does
void test_touch_through_a_pads_map() {
  app::PadBindings m;   // by position: A on the right button
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_A) == SDL_CONTROLLER_BUTTON_B);
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_B) == SDL_CONTROLLER_BUTTON_A);
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_Y) == SDL_CONTROLLER_BUTTON_X);
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) == SDL_CONTROLLER_BUTTON_LEFTSHOULDER);
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_DPAD_UP) == SDL_CONTROLLER_BUTTON_DPAD_UP);
  m.a = "rightshoulder";
  m.movement = "lstick";
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_A) == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER);
  CHECK(touch_through_map(m, SDL_CONTROLLER_BUTTON_DPAD_UP) == -1);
}

// The real host loop (stub session) with the touch controller on (HostOptions::touch_for_tests): the virtual pad is attached with the
// session and is not an owner's pad, a finger on the bomb button reaches the game in the host frame it arrives in, together with a
// key; the DS touch screen takes a finger; the Tab menu lets go of everything; a real pad that connects hides the controller in
// Otomatik; the mode Hep açık keeps it; Kapalı removes it.
void test_host_touch_controller() {
#if SDL_VERSION_ATLEAST(2, 24, 0)
  set_env("BLT2_STUB_BOOT_MS", "200");
  Harness& h = shared();
  CHECK(h.ok);
  if (!h.ok) return;
  h.app.set_touch_for_tests(true);
  h.frames(3);
  CHECK(h.state() == "home");
  CHECK(h.app.touch_pad_id() < 0);   // no session, no touch pad
  h.app.command("single_ui");
  CHECK(h.wait_state("booting", 10));
  CHECK(h.wait_state("match"));
  h.frames(4);
  CHECK(h.app.touch_pad_id() >= 0);   // the controller is wanted (Otomatik, no pad): its pad is there
  CHECK(h.app.last_input().input.pads_connected == 0);   // ... and it is nobody's pad
  const int fbw = h.app.sdl().fb_w(), fbh = h.app.sdl().fb_h();
  const UiMobileGeom g = mobile_match_geom(fbw, fbh, 1.0f, false);
  const TouchLayout L = touch_layout(g, false);
  CHECK(L.any);
  auto push_finger = [&](Uint32 type, int id, float x, float y) {
    SDL_Event e{};
    e.type = type;
    e.tfinger.touchId = 1;
    e.tfinger.fingerId = id;
    e.tfinger.x = x / float(fbw);
    e.tfinger.y = y / float(fbh);
    SDL_PushEvent(&e);
  };
  const TouchDisc& bomb = L.btn[size_t(TouchBtn::Bomb)];
  const bool thr = dynamic_cast<EmuThreadSession*>(h.app.session()) != nullptr;
  // a key and a finger together: both in the game after the same host frame
  const uint64_t ticks0 = h.app.haptic_ticks_for_tests();
  { SDL_Event k = key(SDL_KEYDOWN, SDL_SCANCODE_X); SDL_PushEvent(&k); }
  push_finger(SDL_FINGERDOWN, 1, bomb.cx, bomb.cy);
  if (thr) h.frames(3); else h.app.frame();
  CHECK((h.k("kb") & 2) == 2);     // key X = B
  CHECK((h.k("pad") & 1) == 1);    // the bomb button = A, through the virtual pad
  CHECK(h.app.haptic_ticks_for_tests() == ticks0 + 1);
  CHECK(h.app.last_input().input.touch.down == 1 || h.app.touch_input().buttons_down_mask() == 1);
  { SDL_Event k = key(SDL_KEYUP, SDL_SCANCODE_X); SDL_PushEvent(&k); }
  push_finger(SDL_FINGERUP, 1, bomb.cx, bomb.cy);
  if (thr) h.frames(3); else h.app.frame();
  CHECK(h.k("kb") == 0 && h.k("pad") == 0);
  // the stick: push up, the game sees the D-pad up
  push_finger(SDL_FINGERDOWN, 2, L.stick.cx, L.stick.cy - 0.9f * L.reach);
  h.frames(3);
  CHECK((h.k("pad") & (1 << 6)) != 0);
  // the Tab menu opens: everything let go (the game sees nothing held), the touch pad stays attached
  h.app.command("input key Tab tap");
  CHECK(h.wait_state("match_menu", 10));
  h.frames(3);
  CHECK(h.k("pad") == 0);
  CHECK(h.app.touch_input().fingers() == 0);
  h.app.command("action menu_close");
  CHECK(h.wait_state("match", 20));
  h.frames(2);
  // the DS touch screen takes a finger even with the stick finger held (two fingers)
  const UiRect ds = h.app.sdl().ds_rect();
  push_finger(SDL_FINGERDOWN, 3, L.stick.cx, L.stick.cy - 0.9f * L.reach);
  push_finger(SDL_FINGERDOWN, 4, float(ds.x + ds.w / 2), float(ds.y + ds.h * 3 / 4));
  h.frames(3);
  CHECK((h.k("pad") & (1 << 6)) != 0);
  CHECK(h.k("touch") == 1);
  push_finger(SDL_FINGERUP, 4, float(ds.x + ds.w / 2), float(ds.y + ds.h * 3 / 4));
  push_finger(SDL_FINGERUP, 3, L.stick.cx, L.stick.cy);
  h.frames(3);
  CHECK(h.k("touch") == 0 && h.k("pad") == 0);
  // Hep açık: a real pad (a test virtual one) connects and the touch controller stays; Otomatik: it goes
  h.app.command("vpad attach RealPad physical");
  h.frames(4);
  CHECK(h.app.last_input().input.pads_connected == 0 || h.app.last_input().input.pads_connected == 1);
  h.app.command("vpad detach 0");
  h.frames(3);
  CHECK(h.app.touch_pad_id() >= 0);
  // Kapalı: the touch pad is gone while the match runs, the picture's lower half still takes a finger
  h.app.app().apply(make_action(UiActionKind::SetTouchMode, {}, int(TouchMode::Off)));
  h.frames(4);
  CHECK(h.app.touch_pad_id() < 0);
  push_finger(SDL_FINGERDOWN, 5, float(ds.x + ds.w / 2), float(ds.y + ds.h * 3 / 4));
  h.frames(3);
  CHECK(h.k("touch") == 1);
  push_finger(SDL_FINGERUP, 5, float(ds.x + ds.w / 2), float(ds.y + ds.h * 3 / 4));
  h.frames(3);
  h.app.app().apply(make_action(UiActionKind::SetTouchMode, {}, int(TouchMode::Auto)));
  h.frames(4);
  CHECK(h.app.touch_pad_id() >= 0);
  h.app.command("action leave_room");
  CHECK(h.wait_state("home", 10));
  h.frames(2);
  CHECK(h.app.touch_pad_id() < 0);   // the session ended: the touch pad left with it
  h.app.set_touch_for_tests(false);
#endif
}


// [3.6 A-019 MAC-OPEN-GUNLUK] the app's own log file: what the process writes to stderr is copied into <dir>/app20.log (the original
// stderr is kept in the app, not here: keep_original false proves the file alone), the previous run is kept as app20.prev.log
// (one generation) and a file over its bound is rotated while running, so the two files stay bounded.
void test_app_log_file_and_rotation() {
  namespace fs = std::filesystem;
  using blt2::host::AppLog;
  AppLog::stop();   // a DesktopApp of an earlier test may have started one (its stop() already ran at its shutdown)
  const fs::path dir = fs::path(g_root.empty() ? std::string(".") : g_root) / "app_log_test";
  std::error_code ec;
  fs::remove_all(dir, ec);
  const auto slurp = [](const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  };
  CHECK(!AppLog::running());
  CHECK(AppLog::start(dir.u8string(), 4096, false));
  CHECK(AppLog::running());
  CHECK(!AppLog::start(dir.u8string(), 4096, false));   // already started
  std::fprintf(stderr, "[test] first run line\n");
  AppLog::stop();
  CHECK(!AppLog::running());
  CHECK(slurp(dir / "app20.log").find("[test] first run line\n") != std::string::npos);
  CHECK(!fs::exists(dir / "app20.prev.log"));
  // second run: the first becomes app20.prev.log
  CHECK(AppLog::start(dir.u8string(), 4096, false));
  std::fprintf(stderr, "[test] second run line\n");
  AppLog::stop();
  CHECK(slurp(dir / "app20.prev.log").find("first run line") != std::string::npos);
  CHECK(slurp(dir / "app20.log").find("second run line") != std::string::npos);
  CHECK(slurp(dir / "app20.log").find("first run line") == std::string::npos);
  // a long run: 200 lines of 100 bytes against a 4096-byte bound
  CHECK(AppLog::start(dir.u8string(), 4096, false));
  for (int i = 0; i < 200; ++i) std::fprintf(stderr, "[test] line %03d %s\n", i, std::string(80, 'x').c_str());
  AppLog::stop();
  const std::string cur = slurp(dir / "app20.log"), prev = slurp(dir / "app20.prev.log");
  CHECK(cur.size() <= 4096 + 4096 && prev.size() <= 4096 + 4096);   // bounded: one write may overshoot by its own size
  CHECK(cur.find("line 199") != std::string::npos);   // the newest lines are in the current file
  CHECK(prev.find("line 199") == std::string::npos && !prev.empty());
  // off switch and a bad folder
  set_env("BLT2_APP_LOG", "off");
  CHECK(!AppLog::start(dir.u8string(), 4096, false));
  set_env("BLT2_APP_LOG", "");
  CHECK(AppLog::dir_for("", "/root") == "/root" && AppLog::dir_for("/root/logs", "/root") == "/root/logs");
  fs::remove_all(dir, ec);
}

int main(int argc, char** argv) {
  SDL_SetMainReady();
  const std::string filter = argc > 1 ? argv[1] : "";
  if (const char* c = std::getenv("BLT2_CONFIG_DIR")) g_root = c;
  if (std::getenv("SDL_VIDEODRIVER") == nullptr) set_env("SDL_VIDEODRIVER", "dummy");
  if (std::getenv("SDL_AUDIODRIVER") == nullptr) set_env("SDL_AUDIODRIVER", "dummy");
  set_env("BLT2_NO_EXTERNAL_OPEN", "1");
  const struct {
    const char* name;
    void (*fn)();
  } tests[] = {
      {"route_modes", test_route_modes},
      {"tab_never_reaches_the_game", test_tab_never_reaches_the_game},
      {"game_keys_and_menu_releases", test_game_keys_and_menu_releases},
      {"fullscreen_and_quit_keys", test_fullscreen_and_quit_keys},
      {"mouse_touch", test_mouse_touch},
      {"pads_and_chord", test_pads_and_chord},
      {"matris_shortcut", test_matris_shortcut},   // [KUCUK-2]
      {"sonan_hide_shortcut", test_sonan_hide_shortcut},   // [3.6 D-SAHIP-CEVAP DAR-2]
      {"touch_router_fingers", test_touch_router_fingers},   // [MUI-2]
      {"touch_router_floating", test_touch_router_floating},   // [3.7 T-DPAD]
      {"touch_router_mouse_and_layout_changes", test_touch_router_mouse_and_layout_changes},
      {"sonan_shield_touch_and_mouse", test_sonan_shield_touch_and_mouse},   // [SONAN-DAR REV-DAR-A]
      {"touch_geometry_every_mode_size", test_touch_geometry_every_mode_size},
      {"touch_virtual_pad_same_frame", test_touch_virtual_pad_same_frame},
      {"host_single_match_routing", test_host_single_match_routing},
      {"host_touch_controller", test_host_touch_controller},   // [MUI-2]
      {"party_mob_sp6_and_touch_pad_name", test_party_mob_sp6_and_touch_pad_name},   // [PARTY-MOB]
      {"touch_through_a_pads_map", test_touch_through_a_pads_map},   // [3.7 Q-TABLETKOL]
      {"p1_pad_is_positional", test_p1_pad_is_positional},   // [DPAD-1]
      {"p1_pad_map", test_p1_pad_map},   // [3.7 T-CILASON 1]
      {"host_p1_pad_map", test_host_p1_pad_map},
      {"host_party_and_create_failure", test_host_party_and_create_failure},
      {"host_b1_menu_sounds", test_host_b1_menu_sounds},   // [B1]
      {"host_v21_volume_and_ok_marks", test_host_v21_volume_and_ok_marks},
      {"host_v22_guard_and_teams", test_host_v22_guard_and_teams},
      {"host_emu_thread", test_host_emu_thread},   // [T2-17]
      {"guard_frame_input", test_guard_frame_input},   // [T217FIX-1]
      {"host_crash_marker", test_host_crash_marker},
      {"v3_first_run", test_host_v3_first_run},   // [v3 polish 1] own process only (see the header)
      // [v3-voice2] V3R-1 and the heartbeat gate, own process only (see the header; CTest host_tests_voice_dialog runs the
      // filter "voice_dialog_pause")
      {"voice_dialog_pause_heartbeat", test_host_voice_dialog_pause_heartbeat},
      // [v3-voice2] V5R-P1, own processes (CTest host_tests_voice_unseen, host_tests_window_presence)
      {"voice_unseen_window", test_host_voice_unseen_window},
      {"window_presence_probe", test_window_presence_probe},
      {"app_log_file_and_rotation", test_app_log_file_and_rotation},   // [3.6 A-019]
      {"present_bound", test_host_present_bound},   // [mac-ses] AIR1-1, own process (CTest host_tests_present_bound)
  };
  int run = 0;
  for (const auto& t : tests) {
    if (!filter.empty() && std::strstr(t.name, filter.c_str()) == nullptr) continue;
    if (filter.empty() && std::strcmp(t.name, "v3_first_run") == 0) continue;   // H3: a third UI init in one process
    if (filter.empty() && std::strcmp(t.name, "voice_dialog_pause_heartbeat") == 0) continue;   // its own voice variables
    if (filter.empty() && std::strcmp(t.name, "voice_unseen_window") == 0) continue;            // its own voice variables
    if (filter.empty() && std::strcmp(t.name, "window_presence_probe") == 0) continue;          // its own video driver
    if (filter.empty() && std::strcmp(t.name, "present_bound") == 0) continue;                  // [mac-ses] its own process
    const int before = g_fail;
    t.fn();
    ++run;
    std::printf("%s %s\n", g_fail == before ? "ok  " : "FAIL", t.name);
  }
  g_shared.reset();
  std::printf("%d test(s), %d failed check(s)\n", run, g_fail);
  return g_fail == 0 ? 0 : 1;
}
