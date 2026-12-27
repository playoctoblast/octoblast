// app20/tests/ui_host/main.cpp -- the UI test harness (owner: track B; skeleton by track A).
//
// SDL2 window + SDL_Renderer + the two ImGui backends, a placeholder DS picture (two generated 256x192 test patterns,
// never a game frame) and ui::draw() fed with UiFrameInput states (C++ fixtures, or JSON files in states/). It plays
// the role of host/ for the UI: same frame bracket, same "UI works in framebuffer pixels" rule, so what B sees here is
// what the real host will show. A small local stand-in for AppMachine (back stack, settings, party, controls, menu)
// applies the emitted actions, so boards can be clicked or pad-walked through.
//
//   ui_host [--state NAME|FILE.json] [--size WxH] [--dpi F] [--lang tr|en] [--platform mac|windows|linux|switch|android|ios]
//           [--ds|--ds-over|--no-ds] [--fps-counter] [--frames N] [--time T] [--headless]
//           [--shot FILE.png | --shot STATE WxH FILE.png] [--click X,Y] [--pad-script FILE | --pad "down,a,b"]
//           [--stats] [--prewarm] [--assets DIR] [--states DIR] [--list-states] [--quiet] [--print-ds-rect]
//
//   --state NAME   an AppState fixture (home party lan internet settings advanced controls room booting match match_menu)
//                  or a state file: states/NAME.json (base fixture + overrides, see json_state.h)
//   --shot ...     render --frames frames (default 3), save the last one as PNG, exit. The 3-argument form sets
//                  state and size too (`--shot room_host 1920x1080 /tmp/x.png`)
//   --dpi F        framebuffer pixels per window point (Retina = 2): --size is the framebuffer
//   --time T       fixed UI time in seconds (spinners, toasts; default in headless shots: 2.0 for every frame)
//   --click X,Y    inject a left click at framebuffer pixel X,Y after the second frame
//   --pad-script   d-pad/A/B only: lines "down", "a x3", "wait 5", "expect lan", "expect_action join_room", "shot F";
//                  "expect_no_action quit" (task E): that action was NOT emitted since the last expect_action/no_action;
//                  [v22-s1] either may name the value too: "expect_action leave_guard_answer=1"; [3.7 X-LIDERLIK] or the text: "stats_sort:kills";
//                  [B1] "expect_sfx focus|confirm|back" / "expect_no_sfx focus|confirm|back|any": the menu sound (ui::take_menu_sfx)
//                  raised since the last sfx expectation (printed as "[sfx] <name>" unless --quiet);
//                  "select_hold" plays the host's menu chord in a match (hold Select/- 0.6 s -> MenuOpen);
//                  [KUCUK-2] "device keyboard|mouse|pad|touch" sets the last input device the UI sees (default pad in a script);
//                  [3.6 B-DOKU-STANDART] "display_filter standard|xbrz|crt|hqx" changes the display filter while the screen is open,
//                  "round_next" = the tracker's next round of the game starts (round_key + 1, round open),
//                  [3.7 P-CILA2] "srv_from NAME" = Tekrarlar' Sunucu tab becomes that state file's (an answer to Yenile arrived),
//                  "sonan_hide" = the host's one-frame input.sonan_hide_shortcut (R3 / the key that hides and shows the Son An board; [3.6 D-SAHIP-CEVAP]),
//                  "matris" = the host's one-frame input.matris_shortcut (L3 / the key of "Patlatma skorları"; the UI decides),
//                  "minus_hold" plays the Switch host's − hold on Ana ekran (0.6 s -> input.quit_chord for one frame, SW-A2);
//                  [W1-QUIT] "hold a 8" keeps a key down for 8 frames (a real thumb), "stick left 8 [0.3]" pushes the left stick (through the Switch host's stick mapping, ui/stick_nav.h),
//                  [W5-CILAUI] "expect_focus fps/seg1" (an item name; "none"), "expect_cursor visible|hidden", "focus" prints it,
//                  "tap X Y" is a finger on the handheld screen (the mouse stays where the finger lifted, as on the Switch),
//                  [BAHIS2] "ds 0 right+a 4" holds DS keys (a b up down left right) of local player 0 for 4 frames (UiMatch::local_keys,
//                  the direct pick), "dshold 0 right" holds them until "dshold 0 none", "clock 1.0" moves the frozen UI clock on, "expect_pickcursor SEAT|none [LOCAL]" the pick cursor,
//                  [BAHIS3] "expect_bahis_text Seçimin: Şule" / "expect_no_bahis_text ..." (the rest of the line, no commas) reads the bet texts drawn in the last frame
//   --focus-map PREFIX  [DPAD-0] the controller navigation map of the state: a robot presses the four d-pad directions from
//                  every focusable item, then writes PREFIX.json (items, edges), PREFIX.plain.png and PREFIX.map.png (focusable
//                  items numbered, d-pad edges as arrows); see focus_map.h. Needs the soft renderer (no BLT2_RENDERER=gl)
//   [DPAD-1] --nav-pure: the return memory of the natural navigation off (the pure geometry of every move); --nav-return: with --focus-map, on the
//                  first visit of every item each D-pad key is pressed and then its opposite (a key pair that does not come back is printed
//                  as "[nav-return] FAIL ..."); tools: dpad1_check.py. --sdl-faces: ui::InitInfo::pad_face_swap on (the desktop / Android
//                  hosts' Nintendo-by-position layout: the steps "south" / "east" press SDL's raw bottom / right face button; "a" / "b" stay the
//                  confirm / back keys of the harness); --virtual-pad xbox|ps|nintendo: an SDL virtual game controller of that type that
//                  ImGui's real SDL2 backend reads (implies --sdl-faces), pad steps "vbtn south|east|west|north|up|down|left|right|start|back N"
//                  hold its button for N frames; "hold b+right 8" holds two keys; "drag_item NAME DX DY" / "drag X Y DX DY": a touch-screen
//                  finger (framebuffer pixels) goes down on the item (or at X,Y), travels DX,DY in 8 frames and lifts
//   --stats        UI cost per frame as JSON: build (ui::draw + ImGui::Render, the CPU part the gate measures),
//                  submit (RenderDrawData; with the software renderer of --headless this is pixel filling, not GPU)
//   --prewarm      run ui::prewarm() first and print its duration (gate: <= 20 ms once); --prewarm-all: boards too
//   --expect-mic-mark yes|no   [v3-voice2] RV2-P1 / RV2-P6 (ruling 75): after the last frame, the "Mikrofon açık" mark
//                  (ui::last_open_mic_mark) must be shown (inside the window, and off the DS picture when the band beside
//                  it leaves room) or must not be; prints "[mic_mark] kind x0 y0 x1 y1"; exit 1 when it does not hold.
//                  kind != 0 is also the flag both hosts report to the voice engine's heartbeat gate after each frame
//   --headless     SDL dummy video driver + software renderer (CI, cloud, no display)
//   --sonan-sim N  [B12] Son An (on by default; BLT2_SONAN=0 turns it off): N frames of a ROM-free stand-in battle
//                  (sonan_sim.h: procedural screens fed with ui::sonan_feed, three deaths), then the state's round-end
//                  screen (its ok_wait, or a single-player one); with --frames M > N the shot shows the board
//   --sonan-surv K [SONAN-35] with --sonan-sim: K survivors (1..7; slots 0..K-1 live, the rest die one by one); 0 = old table
//   --sonan-n N    [SONAN-DAR] with --sonan-sim: N players (1..8; a board of N clips)
//   --sonan-killers N [3.6 D-SAHIP-CEVAP K9] with --sonan-sim: who killed the dead seats (1 mix, 2 all by the last seat, 3 all by their own bomb; sonan_sim.h)
//   --sonan-win M  [3.6 D-SONAN] with --sonan-sim: the stand-in tracker closes the round with winners mask M (0 = a draw; -1 keeps the state's
//                  scorecard; -2 = no result in the ring); --sonan-undecided: that round was not decided by the game. A state file can ask
//                  for all of this with its "sonan_sim" key (json_state.h), so ekran_gate.sh renders the board
//   --resize-at F:WxH  [SONAN-DAR] at frame F the (headless) window changes to WxH (a rotation, a resize); --shot-at F:FILE one more PNG at frame F
//   --avatar-check [3.7 V-IKON] the player avatar at every size, colour and scale: inside its space, one draw command, under its vertex limit; exit 1
//   --voice-sweep  [v3-r-app] PLAN 8.1 rulings 83 / 84 (docs/V3_R_APP.md task 3): every fixture and every state file of
//                  --states drawn as a screen of a room with voice, at --size, twice: push-to-talk held (the gate opens on
//                  any finished frame, so no screen may block it; the "Mikrofon açık" mark is "Hep açık"'s, not shown)
//                  and "Hep açık" (the mark must be shown inside the window on every one of them, and the gate opens
//                  only with it). Prints one line per failing case and a summary; exit 1 on any failure
//
// Every emitted action is printed to stdout as "[action] <name> ...".
//
// SW-2D S2 (BLT2_RENDERER=gl): the same harness over an SDL OpenGL 3.3 core window, imgui_impl_opengl3 and the host's
// GL DS presenter (host/desktop/gl_present.*); screenshots read the back buffer (session/gl_readback.h). GL needs a
// real video driver: --headless (or SDL_VIDEODRIVER=dummy from the test scripts) is a hidden 1x window (no HiDPI, so
// the framebuffer is exactly --size) that never takes the focus. The screenshots equal the soft build's within the
// tolerance documented in tests/ui_host/compare_shots.py (ImGui's GL backend rasterises text and shapes on the GPU).
#include <SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "backends/imgui_impl_sdl2.h"
#if BLT2_RENDERER_GL
#include "backends/imgui_impl_opengl3.h"
#include "host/desktop/gl_present.h"
#include "session/gl_api.h"
#include "session/gl_readback.h"
#include "session/gl_consts.h"
#include <memory>
#else
#include "backends/imgui_impl_sdlrenderer2.h"
#include "gles2_sim2.h"   // [3.5 PS4-CIZIM-2] UI_HOST_GLES2_SIM_SCHEME, UI_HOST_PS4DRAW
#endif
#include "avatar_check.h"   // [3.7 V-IKON] --avatar-check
#include "fixtures.h"
#include "focus_map.h"   // [DPAD-0] --focus-map
#include "sonan_sim.h"   // [B12] --sonan-sim
#include "imgui.h"
#include "imgui_internal.h"
#include "json_state.h"
#include "png_writer.h"
#include "real_input.h"   // [3.5 SONAN-DAR REV-DAR-A] --real-input
#include "ui/touch_pad.h"   // [MUI-2] --touch-check: the controller itself
#include "ui/stick_nav.h"   // [W5-CILAUI] Q-2: the "stick" pad step runs the host's stick mapping
#include "ui/widgets.h"   // [DPAD-0] record_items / frame_items
#include "ui/build_stamp.h"   // [3.5 SURUM-YAZI] --label-check
#include "ui/draw_audit.h"   // [3.5 PS4-CIZIM] UI_HOST_DRAWAUDIT / UI_HOST_GLES2_LIMIT
#include "ui/theme.h"   // [v3-voice2] frame_for (--expect-mic-mark)
#include "ui/ctx.h"   // [AND-KB] expect_text reads a field's buffer
#include "ui/text_input_gate.h"   // [AND-KB] the recorder sink
#include "ui/ui.h"
#include "voice/ui_heartbeat.h"   // [v3-r-app] --voice-sweep: the engine's gate rule on the frame's mark flag

#include <dirent.h>

#ifndef BLT2_ASSETS_DIR
#define BLT2_ASSETS_DIR "assets"
#endif
#ifndef BLT2_STATES_DIR
#define BLT2_STATES_DIR "states"
#endif

namespace {

using blt2::AppState;
using blt2::UiAction;
using blt2::UiActionKind;
using blt2::UiFrameInput;

// [MUI-1] A neutral stand-in for the touch controller (MUI-2 draws the real one): grey discs inside the rectangles that
// ui_match_geom() reserves, so the renders show where the controller goes and how big the free area is. Never part of the UI.
void draw_touch_placeholder(ImDrawList* dl, const UiFrameInput& in) {
  const blt2::UiMobileGeom g = blt2::ui_match_geom(in);
  const ImU32 fill = IM_COL32(120, 130, 170, 90), edge = IM_COL32(200, 208, 235, 170), dash = IM_COL32(200, 208, 235, 60);
  auto disc = [&](float cx, float cy, float r, const char* label) {
    dl->AddCircleFilled(ImVec2(cx, cy), r, fill, 40);
    dl->AddCircle(ImVec2(cx, cy), r, edge, 40, 2.0f);
    if (label != nullptr && label[0] != 0) {
      const ImVec2 ts = ImGui::CalcTextSize(label);
      dl->AddText(ImVec2(cx - ts.x / 2, cy - ts.y / 2), IM_COL32(235, 238, 250, 220), label);
    }
  };
  auto outline = [&](const blt2::UiMobileGeomRect& r) {
    if (r.w > 0 && r.h > 0) dl->AddRect(ImVec2(float(r.x) + 1, float(r.y) + 1), ImVec2(float(r.x + r.w) - 1, float(r.y + r.h) - 1), dash, 0.0f, 1.5f);
  };
  if (g.portrait) {
    const blt2::UiMobileGeomRect& t = g.touch;
    if (t.w <= 0) return;
    outline(t);
    const float x0 = float(t.x), y0 = float(t.y), w = float(t.w), h = float(t.h);
    disc(x0 + 0.19f * w, y0 + 0.50f * h, 0.28f * h, "");
    disc(x0 + 0.19f * w, y0 + 0.50f * h, 0.13f * h, "");
    disc(x0 + 0.85f * w, y0 + 0.68f * h, 0.24f * h, "");
    disc(x0 + 0.59f * w, y0 + 0.73f * h, 0.16f * h, "");
    disc(x0 + 0.405f * w, y0 + 0.14f * h, 0.125f * h, "L");
    disc(x0 + 0.54f * w, y0 + 0.14f * h, 0.125f * h, "R");
    disc(x0 + 0.67f * w, y0 + 0.14f * h, 0.125f * h, "Y");
    return;
  }
  outline(g.touch_left);
  outline(g.touch_right);
  // [MUI-1B] sized from the bands themselves (they start under the top strip now, or are the bottom 250 pt on a tablet)
  if (g.touch_left.w > 0) {
    const float w = float(g.touch_left.w), h = float(g.touch_left.h);
    disc(float(g.touch_left.x) + 0.5f * w, float(g.touch_left.y) + 0.62f * h, std::min(0.23f * h, 0.42f * w), "");
  }
  if (g.touch_right.w > 0) {
    const float cx = float(g.touch_right.x), w = float(g.touch_right.w), y0 = float(g.touch_right.y), h = float(g.touch_right.h);
    disc(cx + 0.65f * w, y0 + 0.65f * h, 0.17f * h, "");
    disc(cx + 0.30f * w, y0 + 0.72f * h, 0.10f * h, "");
    disc(cx + 0.30f * w, y0 + 0.22f * h, 0.09f * h, "L");
    disc(cx + 0.50f * w, y0 + 0.22f * h, 0.09f * h, "R");
    disc(cx + 0.70f * w, y0 + 0.22f * h, 0.09f * h, "Y");
  }
}

struct Options {
  std::string state = "home";
  int width = 1280, height = 720;
  float dpi = 1.0f;
  std::string shot;
  int frames = 0;  // 0 = run until closed (or 3 with --shot)
  double fixed_time = -1;
  bool headless = false;
  bool stats = false;
  bool prewarm = false;
  bool prewarm_all = false;
  bool quiet = false;
  bool list = false;
  int ds = -1;  // -1 auto (session states), 0 off, 1 on (under the UI), 2 on top of the UI
  bool fps_counter = false;
  bool print_ds_rect = false;   // SW-2D S2 (compare_shots.py): "[ds_rect] x y w h" of the shot frame, 0 0 0 0 without DS
  int expect_mic_mark = -1;     // [v3-voice2] RV2-P1: -1 no check, 0 not shown, 1 shown (and placed well)
  bool voice_sweep = false;     // [v3-r-app] --voice-sweep
  bool avatar_check = false;    // [3.7 V-IKON] --avatar-check
  bool gate_selftest = false;   // [AND-KB] --gate-selftest
  int sonan_sim = 0;            // [B12] --sonan-sim N: battle frames of the stand-in battle (0 = off)
  int sonan_surv = 0;           // [SONAN-35] --sonan-surv K: K survivors (1..7) in that battle; 0 = the old three deaths
  int sonan_players = 8;        // [SONAN-DAR] --sonan-n N: N players (1..8) in that battle
  int sonan_win = -1;           // [3.6 D-SONAN] --sonan-win MASK: the stand-in tracker closes the round with this winners mask (-1: the state's scorecard, -2: no result)
  int sonan_killers = 0;        // [3.6 D-SAHIP-CEVAP K9] --sonan-killers N: who killed the dead seats (sonan_sim.h; needs the stand-in tracker)
  bool sonan_decided = true;    // [3.6 D-SONAN] --sonan-undecided: that round was not decided by the game (no winner)
  int resize_at = -1, resize_w = 0, resize_h = 0;   // [SONAN-DAR] --resize-at F:WxH: the window changes size (a rotation or a resize) at frame F
  int shot_at = -1;             // [SONAN-DAR] --shot-at F:FILE: one more PNG at frame F (the soft renderer)
  std::string shot_at_file;
  int lang = -1;
  std::string platform;
  bool force_party = false;     // [MUI-1] --force-party: platform.can_local_play = true (the Party layouts on an Android render)
  int pads = -1;                // [MUI-1] --pads N: UiInputInfo::pads_connected (the pad-connected match layouts)
  float kb_inset = 0;           // [MUI-1] --kb-inset PX: UiWindow::kb_inset_px (soft keyboard height, framebuffer pixels)
  bool touch_check = false;     // [MUI-1B] --touch-check: nothing but the controller inside the touch rectangles (toasts off)
  bool no_touch_placeholder = false;   // [MUI-1] --no-touch-placeholder (MUI-2: the real controller is drawn by ui::draw, the placeholder is off unless asked)
  bool touch_placeholder = false;      // [MUI-2] --touch-placeholder: the MUI-1 grey discs again, behind the real controller
  int touch_mode = -1;                 // [MUI-2] --touch-mode N: UiSettings::touch_mode (0 Otomatik, 1 Hep açık, 2 Kapalı)
  int touch_down = 0;                  // [MUI-2] --touch-down MASK: UiTouchPad::down (bit per TouchBtn), the pressed look
  float touch_stick_x = 0, touch_stick_y = 0;   // [MUI-2] --touch-stick X,Y: the knob's offset in ring radii (a finger on the stick)
  bool touch_stick = false;
  int touch_dpad = -1;                 // [3.7 T-DPAD] --touch-dpad N: UiSettings::touch_dpad (0 Sabit, 1 Serbest)
  float touch_pivot_x = 0, touch_pivot_y = 0;   // [3.7 T-DPAD] --touch-pivot X,Y: the floating pad's pivot from the ring's centre, in ring radii
  bool touch_pivot = false;
  float pt_per_mm = 0;                 // [3.7 Q-CUBUK] --pt-per-mm V: the device's points per millimetre (an iPad 5.197, an iPad mini 6.417, an iPhone 6.037)
  bool cut_report = false;      // [3.6 J-CILA-UI] --cut-report: print the texts cut with "…" (Painter::fit) or by a clip rect in the last frame
  bool label_check = false;     // [3.5 SURUM-YAZI] --label-check: the version label is in the bottom right corner and overlaps no item and no other text
  bool layout_check = false;    // [MUI-1] --layout-check: 48 dp targets, inside the frame, labels inside their buttons (exit 1 on a finding)
  bool real_input = false;      // [3.5 SONAN-DAR REV-DAR-A] --real-input: the host's TouchPadInput / InputRouter in front of ImGui
  bool click = false;
  int click_x = 0, click_y = 0;
  std::string pad_script;
  std::string focus_map;   // [DPAD-0] --focus-map PREFIX
  std::string virtual_pad;   // [PAD-NIN] --virtual-pad xbox|ps|nintendo: an SDL virtual game controller of that type, read by ImGui's SDL2 backend like a real pad
  bool sdl_faces = false;   // [PAD-NIN] --sdl-faces: ui::InitInfo::pad_face_swap on; the steps south / east then press SDL's raw buttons
  bool nav_pure = false;   // [DPAD-1] --nav-pure: the "opposite key returns" memory off (the pure geometry of the moves)
  bool nav_return = false;   // [DPAD-1] --nav-return: with --focus-map, every first visit presses each key and then its opposite
  std::string assets = BLT2_ASSETS_DIR;
  std::string states = BLT2_STATES_DIR;
};

bool parse_size(const std::string& s, int& w, int& h) { return std::sscanf(s.c_str(), "%dx%d", &w, &h) == 2 && w > 0 && h > 0; }

bool parse_args(int argc, char** argv, Options& o) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
    if (a == "--state") o.state = next();
    else if (a == "--size") {
      if (!parse_size(next(), o.width, o.height)) return false;
    } else if (a == "--dpi") o.dpi = float(std::atof(next().c_str()));
    else if (a == "--shot") {
      const std::string first = next();
      if (first.size() > 4 && first.substr(first.size() - 4) == ".png") {
        o.shot = first;
      } else {  // --shot STATE WxH FILE
        o.state = first;
        if (!parse_size(next(), o.width, o.height)) return false;
        o.shot = next();
      }
      o.headless = true;
    } else if (a == "--frames") o.frames = std::atoi(next().c_str());
    else if (a == "--time") o.fixed_time = std::atof(next().c_str());
    else if (a == "--headless") o.headless = true;
    else if (a == "--stats") o.stats = true;
    else if (a == "--prewarm") o.prewarm = true;
    else if (a == "--prewarm-all") o.prewarm = o.prewarm_all = true;
    else if (a == "--quiet") o.quiet = true;
    else if (a == "--list-states") o.list = true;
    else if (a == "--ds") o.ds = 1;
    else if (a == "--ds-over") o.ds = 2;
    else if (a == "--no-ds") o.ds = 0;
    else if (a == "--fps-counter") o.fps_counter = true;
    else if (a == "--print-ds-rect") o.print_ds_rect = true;
    else if (a == "--expect-mic-mark") {
      const std::string v = next();
      if (v != "yes" && v != "no") return false;
      o.expect_mic_mark = v == "yes" ? 1 : 0;
    }
    else if (a == "--voice-sweep") o.voice_sweep = true;
    else if (a == "--avatar-check") o.avatar_check = true;
    else if (a == "--gate-selftest") o.gate_selftest = true;
    else if (a == "--sonan-sim") o.sonan_sim = std::atoi(next().c_str());
    else if (a == "--sonan-surv") o.sonan_surv = std::atoi(next().c_str());
    else if (a == "--sonan-n") o.sonan_players = std::atoi(next().c_str());
    else if (a == "--sonan-win") o.sonan_win = std::atoi(next().c_str());
    else if (a == "--sonan-undecided") o.sonan_decided = false;
    else if (a == "--sonan-killers") o.sonan_killers = std::atoi(next().c_str());
    else if (a == "--resize-at") {   // F:WxH
      const std::string v = next();
      const size_t c1 = v.find(':');
      if (c1 == std::string::npos || !parse_size(v.substr(c1 + 1), o.resize_w, o.resize_h)) return false;
      o.resize_at = std::atoi(v.substr(0, c1).c_str());
    } else if (a == "--shot-at") {   // F:FILE
      const std::string v = next();
      const size_t c1 = v.find(':');
      if (c1 == std::string::npos) return false;
      o.shot_at = std::atoi(v.substr(0, c1).c_str());
      o.shot_at_file = v.substr(c1 + 1);
    }
    else if (a == "--lang") o.lang = next() == "en" ? 1 : 0;
    else if (a == "--platform") o.platform = next();
    else if (a == "--real-input") o.real_input = true;
    else if (a == "--force-party") o.force_party = true;
    else if (a == "--layout-check") o.layout_check = true;
    else if (a == "--label-check") o.label_check = true;
    else if (a == "--cut-report") o.cut_report = true;
    else if (a == "--touch-check") o.touch_check = true;
    else if (a == "--pads") o.pads = std::atoi(next().c_str());
    else if (a == "--kb-inset") o.kb_inset = float(std::atof(next().c_str()));
    else if (a == "--no-touch-placeholder") o.no_touch_placeholder = true;
    else if (a == "--touch-placeholder") o.touch_placeholder = true;
    else if (a == "--touch-mode") o.touch_mode = std::atoi(next().c_str());
    else if (a == "--touch-down") o.touch_down = std::atoi(next().c_str());
    else if (a == "--touch-stick") {
      const std::string v = next();
      o.touch_stick = std::sscanf(v.c_str(), "%f,%f", &o.touch_stick_x, &o.touch_stick_y) == 2;
    }
    else if (a == "--touch-dpad") o.touch_dpad = std::atoi(next().c_str());
    else if (a == "--touch-pivot") {
      const std::string v = next();
      o.touch_pivot = std::sscanf(v.c_str(), "%f,%f", &o.touch_pivot_x, &o.touch_pivot_y) == 2;
    }
    else if (a == "--pt-per-mm") o.pt_per_mm = float(std::atof(next().c_str()));
    else if (a == "--touch-tune") {   // [3.7 Q-CUBUK] --touch-tune "mode=drag r=14": the TEST app's live numbers (ui_input.h touch_tune_command)
      if (!blt2::touch_tune_command(next())) { std::fprintf(stderr, "ui_host: --touch-tune: bad words\n"); return false; }
    }
    else if (a == "--assets") o.assets = next();
    else if (a == "--states") o.states = next();
    else if (a == "--nav-pure") o.nav_pure = true;
    else if (a == "--sdl-faces") o.sdl_faces = true;
    else if (a == "--virtual-pad") {
      o.virtual_pad = next();
      o.sdl_faces = true;   // the point of the pad: the host's face-button swap runs
    }
    else if (a == "--nav-return") o.nav_return = true;
    else if (a == "--focus-map") {
      o.focus_map = next();
      if (o.focus_map.empty()) return false;
      o.headless = true;
    } else if (a == "--pad-script") {
      std::ifstream f(next());
      std::stringstream ss;
      ss << f.rdbuf();
      o.pad_script = ss.str();
      if (o.pad_script.empty()) return false;
    } else if (a == "--pad") {
      o.pad_script = next();
      std::replace(o.pad_script.begin(), o.pad_script.end(), ',', '\n');
    } else if (a == "--click") {
      o.click = true;
      if (std::sscanf(next().c_str(), "%d,%d", &o.click_x, &o.click_y) != 2) return false;
    } else {
      std::fprintf(stderr, "ui_host: unknown argument %s\n", a.c_str());
      return false;
    }
  }
  return true;
}

bool load_state(const Options& o, const std::string& name, UiFrameInput& out, std::string* err) {
  if (name.size() > 5 && name.substr(name.size() - 5) == ".json") return blt2::tools::load_state_file(name, out, err);
  const std::string path = o.states + "/" + name + ".json";
  std::ifstream probe(path);
  if (probe) return blt2::tools::load_state_file(path, out, err);
  if (blt2::tools::fixture_for(name, out)) return true;
  *err = "unknown state '" + name + "' (no fixture, no " + path + ")";
  return false;
}

// ── the placeholder DS picture: two generated 256x192 test patterns (never a game frame) ──
std::vector<uint32_t> screen_pixels(bool bottom) {
  std::vector<uint32_t> px(256 * 192);
  for (int y = 0; y < 192; ++y) {
    for (int x = 0; x < 256; ++x) {
      const int v = 40 + y * 100 / 192;
      uint32_t c;
      if (!bottom) {
        c = 0xFF000000u | (uint32_t(v / 3) << 16) | (uint32_t(v / 2) << 8) | uint32_t(v);
        if (y < 16) c = 0xFF202848u;  // where the game's HUD band would be
      } else {
        const bool cell = ((x / 16) + (y / 16)) % 2 == 0;
        c = cell ? 0xFF2E6B3Au : 0xFF285C33u;
      }
      if ((x % 16 == 0) || (y % 16 == 0)) c = 0xFF000000u | ((c >> 1) & 0x7F7F7F);
      if (x == 0 || x == 255 || y == 0 || y == 191) c = 0xFFFFFFFFu;
      px[size_t(y) * 256 + size_t(x)] = c;
    }
  }
  // "TEST" marks in the corners so a rotated/flipped upload is obvious
  for (int y = 4; y < 10; ++y) {
    for (int x = 4; x < 28; ++x) px[size_t(y) * 256 + size_t(x)] = bottom ? 0xFFFFD23Fu : 0xFF3DB5FFu;
  }
  return px;
}

#if BLT2_RENDERER_GL
// [sw2d-s2] the GL host's presenter: the placeholder screens in its own texture array, the bombers as blended quads
void draw_ds(blt2::host::GlDsPresenter& p, const UiFrameInput& in, int fb_w, int fb_h) {
  const blt2::UiRect& d = in.match.ds_rect;
  const blt2::UiRect a{d.x, d.y, d.w, d.h / 2};
  const blt2::UiRect b{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2};
  p.draw(0, a, b, fb_w, fb_h);
  static const uint32_t cols[8] = {0xF4F6FB, 0x2B2F3A, 0xE5484D, 0x3B82F6, 0x34C759, 0xFFC72C, 0xF472B6, 0x22D3EE};
  if (!in.match.ram.valid) return;
  for (int s = 0; s < in.match.ram.n_players && s < 8; ++s) {
    const blt2::UiRamSlot& rs = in.match.ram.slot[size_t(s)];
    if (!rs.valid || !rs.visible) continue;
    const float k = float(d.h) / 384.0f;
    const blt2::UiRect q{d.x + int((float(rs.x) - 6) * k), d.y + int((float(rs.y) - 14) * k), int(12 * k), int(16 * k)};
    p.fill(q, cols[s], rs.dying ? 110 : 255, fb_w, fb_h);
  }
}
#else
SDL_Texture* make_screen(SDL_Renderer* r, bool bottom) {
  SDL_Texture* t = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, 256, 192);
  if (t == nullptr) return nullptr;
  const std::vector<uint32_t> px = screen_pixels(bottom);
  SDL_UpdateTexture(t, nullptr, px.data(), 256 * 4);
  return t;
}

void draw_ds(SDL_Renderer* r, SDL_Texture* top, SDL_Texture* bottom, const UiFrameInput& in) {
  const blt2::UiRect& d = in.match.ds_rect;
  const SDL_Rect a{d.x, d.y, d.w, d.h / 2};
  const SDL_Rect b{d.x, d.y + d.h / 2, d.w, d.h - d.h / 2};
  if (top != nullptr) SDL_RenderCopy(r, top, nullptr, &a);
  if (bottom != nullptr) SDL_RenderCopy(r, bottom, nullptr, &b);
  // stand-in bombers at the RAM positions (12 DS px squares in the slot colours), so the tags have something to sit on
  static const uint32_t cols[8] = {0xF4F6FB, 0x2B2F3A, 0xE5484D, 0x3B82F6, 0x34C759, 0xFFC72C, 0xF472B6, 0x22D3EE};
  if (!in.match.ram.valid) return;
  for (int s = 0; s < in.match.ram.n_players && s < 8; ++s) {
    const blt2::UiRamSlot& rs = in.match.ram.slot[size_t(s)];
    if (!rs.valid || !rs.visible) continue;
    const float k = float(d.h) / 384.0f;
    const SDL_Rect q{d.x + int((float(rs.x) - 6) * k), d.y + int((float(rs.y) - 14) * k), int(12 * k), int(16 * k)};
    SDL_SetRenderDrawColor(r, Uint8(cols[s] >> 16), Uint8(cols[s] >> 8), Uint8(cols[s]), rs.dying ? 110 : 255);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_RenderFillRect(r, &q);
  }
}
#endif

// ── a local stand-in for AppMachine (the real one is track C's app/app_state.cpp) ──
struct LocalApp {
  UiFrameInput cur;
  std::vector<AppState> stack;
  Options opt;
  uint32_t toast_id = 100;

  void toast(const char* tr, const char* en) {
    blt2::UiToast t;
    t.id = ++toast_id;
    t.text = blt2::UiText(tr, en);
    t.kind = blt2::ToastKind::Good;
    t.age_s = 1.0f;
    cur.toasts = {t};
  }
  void go(AppState s) {
    stack.push_back(cur.state);
    cur.back_to = cur.state;   // task E: where Back returns (Ayarlar asks before quitting when this is MatchMenu)
    cur.state = s;
  }
  void to_match(blt2::MatchKind kind) {
    UiFrameInput m;
    std::string err;
    blt2::tools::fixture_for("match", m);
    m.settings = cur.settings;
    m.platform = cur.platform;
    m.party = cur.party;
    m.match.kind = kind;
    if (kind != blt2::MatchKind::Room) {
      m.match.ram.n_players = kind == blt2::MatchKind::Party ? std::max(2, cur.party.count) : 4;
      for (int s = 0; s < 8; ++s) m.match.ram.slot[size_t(s)].kind = s == 0 || kind == blt2::MatchKind::Party ? blt2::RamKind::Human : blt2::RamKind::Cpu;
      m.toasts.clear();
    }
    stack.push_back(cur.state);
    cur = m;
  }
  void apply(const UiAction& a) {
    using K = UiActionKind;
    switch (a.kind) {
      case K::LeaveGuardAnswer:   // [v22-s1] the session would close the card (and pass the B on Evet)
        cur.match.leave_guard.asking = false;
        break;
      case K::Navigate:
        // [v3.1 LDN-7] LAN'da Oyna's Wi-Fi | Kablosuz selector: the Switch host takes it (host/switch/ldn/ldn_ui.h)
        if (static_cast<AppState>(a.value) == AppState::Lan && cur.state == AppState::Lan && (a.index == 0 || a.index == 1)) {
          cur.lan.wireless = a.index == 1;
          break;
        }
        if (static_cast<AppState>(a.value) == AppState::Controls) {
          cur.controls.player = a.index >= 0 ? a.index : 0;
          cur.controls.back_to = cur.state;
        }
        go(static_cast<AppState>(a.value));
        break;
      case K::Back:
        if (stack.empty()) cur.state = AppState::Home;
        else {
          cur.state = stack.back();
          stack.pop_back();
        }
        cur.back_to = stack.empty() ? AppState::Home : stack.back();
        break;
      case K::HostLanRoom:
      case K::HostInternetRoom:
        cur.room.i_am_host = true;
        cur.room.mode = a.kind == K::HostLanRoom ? blt2::RoomMode::Lan : blt2::RoomMode::Internet;
        go(AppState::Room);
        break;
      case K::JoinRoom:
        cur.room.i_am_host = false;
        cur.room.my_slot = 1;
        for (auto& m : cur.room.members) m.is_me = m.present && m.slot == 1;
        go(AppState::Room);
        break;
      case K::ConnectByIp: go(AppState::Room); break;
      case K::LeaveRoom:
        if (cur.state == AppState::Match || cur.state == AppState::MatchMenu) {
          const AppState back = cur.match.kind == blt2::MatchKind::Room ? AppState::Room : AppState::Party;
          UiFrameInput r;
          blt2::tools::fixture_for(back == AppState::Room ? "room" : "party", r);
          r.settings = cur.settings;
          r.platform = cur.platform;
          cur = r;
        } else {
          cur.state = cur.room.mode == blt2::RoomMode::Internet ? AppState::Internet : AppState::Lan;
        }
        while (!stack.empty() && stack.back() != cur.state) stack.pop_back();
        if (!stack.empty()) stack.pop_back();
        break;
      case K::StartMatch: to_match(blt2::MatchKind::Room); break;
      case K::StartSingle: to_match(blt2::MatchKind::Single); break;
      case K::PartyStart: to_match(blt2::MatchKind::Party); break;
      case K::SetReady: cur.room.members[size_t(std::clamp(cur.room.my_slot, 0, 7))].ready = a.value != 0; break;
      case K::SendChat: {
        blt2::UiChatLine l;
        l.slot = cur.room.my_slot;
        l.author = cur.settings.player_name;
        l.text = blt2::UiText::same(a.text);
        cur.room.chat.push_back(l);
        ++cur.room.chat_serial;
        break;
      }
      case K::SetRoomName:
        cur.settings.room_name = a.text.empty() ? cur.settings.player_name + "'in odası" : a.text;
        cur.settings.room_name_is_auto = a.text.empty();
        break;
      case K::SaveServerAddress:
        cur.settings.server_address = a.text;
        cur.settings.server_saved = !a.text.empty();
        cur.internet.has_address = !a.text.empty();
        cur.internet.address_rejected = false;
        break;
      case K::SetPlayerName: cur.settings.player_name = a.text; break;
      case K::SetLanguage: cur.settings.language = static_cast<blt2::Lang>(a.value); break;
      case K::SetFullscreen: cur.settings.fullscreen = static_cast<blt2::FullscreenMode>(a.value); break;
      case K::ToggleFullscreen:
        cur.settings.fullscreen = cur.settings.fullscreen == blt2::FullscreenMode::Off ? blt2::FullscreenMode::Borderless : blt2::FullscreenMode::Off;
        break;
      case K::SetNameTags: cur.settings.name_tags_on = a.value != 0; break;
      case K::SetFpsCounter: cur.settings.fps_counter_on = a.value != 0; break;
      case K::SetSound: cur.settings.sound_on = a.value != 0; break;
      case K::SetMenuSounds: cur.settings.menu_sounds = a.value != 0; break;                              // [B1]
      case K::SetSonAn: cur.settings.son_an = a.value != 0; break;                                        // [3.5 SONAN-35]
      case K::SetMenuSoundSet: cur.settings.menu_sound_set = std::clamp(a.value, 1, 3); break;           // [B1]
      case K::SetVolume:   // task E: as AppMachine: clamped, and the slider turns the sound on
        cur.settings.volume = std::clamp(a.value, 0, 100);
        cur.settings.sound_on = true;
        break;
      case K::SetMusicVolume:   // [3.5 SES-AYRI-1] as AppMachine
        cur.settings.music_volume = std::clamp(a.value, 0, 100);
        cur.settings.sound_on = true;
        break;
      case K::SetEffectsVolume:
        cur.settings.effects_volume = std::clamp(a.value, 0, 100);
        cur.settings.sound_on = true;
        break;
      case K::SetLateCushionMax: cur.settings.late_cushion_max = (a.value == 0 || a.value == 1 || a.value == 4) ? a.value : 2; break;   // [3.5 KUCUK-2] [KUCUK-3] as AppMachine
      case K::SetTextureSmoothing: cur.settings.texture_smoothing = a.value != 0; break;
      case K::SetDisplayFilter:   // [v3-upscale] no host here: as if the check had passed at once
        cur.display.chosen = static_cast<blt2::DisplayFilter>(a.value);
        cur.display.checking = false;
        break;
      case K::SetAutoBattleMenu: cur.settings.auto_battle_menu = a.value != 0; break;
      case K::SetLobbyPort: cur.settings.lobby_port = a.value; break;
      case K::PartyAdd:
        if (cur.party.count < 8) {
          auto& s = cur.party.slots[size_t(cur.party.count)];
          s.joined = true;
          s.name = "Oyuncu " + std::to_string(cur.party.count + 1);
          s.device = blt2::DeviceKind::Pad;
          s.pad_number = cur.party.count + 1;
          ++cur.party.count;
        }
        break;
      case K::PartyRemove:
        if (a.index > 0 && a.index < cur.party.count) {
          for (int i = a.index; i + 1 < 8; ++i) cur.party.slots[size_t(i)] = cur.party.slots[size_t(i + 1)];
          cur.party.slots[7] = blt2::UiPartySlot();
          --cur.party.count;
        }
        break;
      case K::GuestNameOpen:   // [3.5 YEREL-AD] as AppMachine: the sheet opens on the guest; Commit names it, Cancel closes it
        if (a.index >= 1 && a.index < 8) {
          cur.guest_entry.open = true;
          cur.guest_entry.seat = a.value == 1 ? std::max(1, a.index) : a.index;
          cur.guest_entry.room = a.value == 1;
          cur.guest_entry.current = cur.party.slots[size_t(std::clamp(a.index, 1, 7))].name;
          if (cur.guest_entry.current.rfind("Oyuncu ", 0) == 0) cur.guest_entry.current.clear();
        }
        break;
      case K::GuestNameCommit:
        if (cur.guest_entry.open) {
          auto& gs = cur.party.slots[size_t(std::clamp(cur.guest_entry.seat, 1, 7))];
          gs.name = a.text.empty() ? "Oyuncu " + std::to_string(cur.guest_entry.seat + 1) : a.text;
          cur.guest_entry.open = false;
        }
        break;
      case K::GuestNameCancel: cur.guest_entry.open = false; break;
      case K::JoinCodeCancel: cur.join_code.open = false; break;   // [3.5 SEC-8]
      case K::JoinCodeSubmit: cur.join_code.busy = true; break;
      case K::SetRoomPrivate: cur.lan.create_private = cur.internet.create_private = a.value != 0; break;
      case K::ControlsSelectPlayer: cur.controls.player = a.index; cur.controls.listening = blt2::UiListening(); break;
      case K::ControlsBeginListen:
        cur.controls.listening.active = true;
        cur.controls.listening.is_pad = a.value != 0;
        cur.controls.listening.target = a.text;
        break;
      case K::ControlsCancelListen: cur.controls.listening = blt2::UiListening(); break;
      case K::ControlsShowP1Pad: cur.controls.show_p1_pad = a.value != 0; break;
      case K::ControlsSetMovement: cur.controls.movement = static_cast<blt2::Movement>(a.value); break;
      case K::MenuOpen: if (cur.state == AppState::Match) cur.state = AppState::MatchMenu; break;
      case K::MenuClose: if (cur.state == AppState::MatchMenu) cur.state = AppState::Match; break;
      case K::ProblemDismiss: cur.problem.reset(); break;
      case K::CopyText: toast("Adres kopyalandı.", "Address copied."); break;
      default: break;
    }
  }
};

// ── the pad script ──
struct PadStep {
  enum Kind { Press, Wait, Expect, ExpectAction, ExpectNoAction, ExpectSfx, ExpectNoSfx, Shot, SelectHold, MinusHold, Matris, SonanHide, Device, RoundNext, Hold, Stick, Tap, ExpectFocus, ExpectCursor, PrintFocus, Ds, DsHold, GuestType, Clock, ExpectPickCursor, ExpectBahisText, RosterDrop, RamKindSet, KeyHolders, KarneShow, Type, WalkLook, WalkOverlay, PrintState, Seek, Wheel, RetMark, RetMove, RetCheck, Drag, VBtn, Kbd, ExpectIme, ExpectText, ExpectAbove, SdlText, SdlEdit, VAxis, ExpectLift, ExpectKey, ExpectStick, RealIn, ExpectStylus, ExpectApress, ExpectShield, ExpectDrawnText, ExpectFit, ExpectFocusVisible, ExpectClear, ExpectApart, SetFilter, LayoutNow, SrvFrom, ExpectDsFree } kind = Wait;
  ImGuiKey key = ImGuiKey_None;
  ImGuiKey key2 = ImGuiKey_None;   // [DPAD-1] hold a+right 8: a second key held with the first
  int count = 1;
  std::string arg;
  std::string arg2;   // [3.5 DONUS-DUGME] expect_clear: "items"
  int line = 0;
  float tap_x = 0, tap_y = 0;
  float drag_dx = 0, drag_dy = 0;   // [DPAD-1] drag: the finger's travel in framebuffer pixels
  float mag = 1.0f;   // [W5-CILAUI] stick: how far the stick is pushed (0..1)
  int player = 0;     // [BAHIS2] ds: the local player (0 = the owner)
  uint16_t ds_mask = 0;   // [BAHIS2] ds: the DS keys held
  double seconds = 0;     // [BAHIS2] clock: the UI clock moves on by this
  std::string text;       // [BAHIS3] expect_bahis_text: the part of a bet text (the rest of the line)
  bool negate = false;    // [BAHIS3] expect_no_bahis_text
};

bool parse_script(const std::string& src, std::vector<PadStep>& out) {
  std::istringstream ss(src);
  std::string line;
  int n = 0;
  while (std::getline(ss, line)) {
    ++n;
    const size_t hash = line.find('#');
    if (hash != std::string::npos) line = line.substr(0, hash);
    std::istringstream ls(line);
    std::string cmd, arg, arg2, arg3;
    ls >> cmd >> arg >> arg2 >> arg3;
    if (cmd.empty()) continue;
    PadStep st;
    st.line = n;
    static const struct { const char* n; ImGuiKey k; } keys[] = {{"up", ImGuiKey_GamepadDpadUp}, {"down", ImGuiKey_GamepadDpadDown},
                                                                 {"left", ImGuiKey_GamepadDpadLeft}, {"right", ImGuiKey_GamepadDpadRight},
                                                                 {"a", ImGuiKey_GamepadFaceDown}, {"b", ImGuiKey_GamepadFaceRight},
                                                                 {"south", ImGuiKey_GamepadFaceDown}, {"east", ImGuiKey_GamepadFaceRight},   // [PAD-NIN] SDL's raw buttons (what the backend feeds)
                                                                 // [v22-polish-1] V-2: two keyboard keys (the DS A / B keys of the fixture's Kontroller rows)
                                                                 {"key_z", ImGuiKey_Z}, {"key_x", ImGuiKey_X},
                                                                 // [3.7 Y-OYUNFILTRE] the keyboard's own way through a menu
                                                                 {"key_up", ImGuiKey_UpArrow}, {"key_down", ImGuiKey_DownArrow},
                                                                 {"key_enter", ImGuiKey_Enter}, {"backspace", ImGuiKey_Backspace},   // [AND-KB]
                                                                 {"esc", ImGuiKey_Escape}, {"tab", ImGuiKey_Tab}};   // [3.5 OLUM-MATRIS] "tab": the Tab key   // [AND-FIX1] Android's Back key reaches the UI as Esc (host_loop.cpp)   // [CILA2-UI] a text field's submit
    bool is_key = false;
    for (const auto& k : keys) {
      if (cmd == k.n) {
        st.kind = PadStep::Press, st.key = k.k, is_key = true;
        if (!arg.empty() && arg[0] == 'x') st.count = std::max(1, std::atoi(arg.c_str() + 1));
      }
    }
    if (!is_key) {
      if (cmd == "wait") st.kind = PadStep::Wait, st.count = std::max(1, std::atoi(arg.c_str()));
      else if (cmd == "expect") st.kind = PadStep::Expect, st.arg = arg;
      else if (cmd == "expect_action") st.kind = PadStep::ExpectAction, st.arg = arg;
      else if (cmd == "expect_no_action") st.kind = PadStep::ExpectNoAction, st.arg = arg;   // task E
      else if (cmd == "expect_sfx") st.kind = PadStep::ExpectSfx, st.arg = arg;              // [B1] focus | confirm | back
      else if (cmd == "expect_no_sfx") st.kind = PadStep::ExpectNoSfx, st.arg = arg;         // [B1] a name, or "any"
      else if (cmd == "expect_focus") st.kind = PadStep::ExpectFocus, st.arg = arg;           // [W5-CILAUI] "fps/seg1", "name", "back", "none"
      else if (cmd == "expect_not_focus") st.kind = PadStep::ExpectFocus, st.arg = arg, st.negate = true;   // [3.7 Q-TELEFON2] any item but that one
      else if (cmd == "expect_cursor") st.kind = PadStep::ExpectCursor, st.arg = arg;         // [W5-CILAUI] visible | hidden (ImGui's nav cursor)
      else if (cmd == "seek") st.kind = PadStep::Seek, st.arg = arg;                          // [DPAD-0] d-pad towards the item NAME (tools: dpad0_map.py)
      else if (cmd == "state") st.kind = PadStep::PrintState;                                 // [DPAD-0] prints "[state] name"
      else if (cmd == "focus") st.kind = PadStep::PrintFocus;                                 // [W5-CILAUI] prints "[focus] name"
      else if (cmd == "shot") st.kind = PadStep::Shot, st.arg = arg;
      else if (cmd == "clock") st.kind = PadStep::Clock, st.seconds = std::atof(arg.c_str());   // [BAHIS2] the (frozen) UI clock moves on
      else if (cmd == "guest_type") st.kind = PadStep::GuestType;   // [3.7 X-KONSOL H-031] a console guest's own confirm button on its name sheet
      // [CILA2-UI] NS-6: "roster_drop SEAT": the lobby forgets that seat's member (as ~25 s after a K1 leave): match.roster and room.members
      else if (cmd == "roster_drop") st.kind = PadStep::RosterDrop, st.player = std::atoi(arg.c_str());
      // [3.6 B-DOKU-STANDART] "display_filter standard|xbrz|crt|hqx": the app / host changes the display filter while the screen is open
      else if (cmd == "display_filter") st.kind = PadStep::SetFilter, st.arg = arg;
      // [3.7 P-CILA2 H-429] "srv_from NAME": the Sunucu tab of Tekrarlar becomes that state file's (an answer arrived: loading -> list / empty / failed)
      else if (cmd == "srv_from") st.kind = PadStep::SrvFrom, st.arg = arg;
      // [ANAHTAR-KARNE] "ram_kind SEAT cpu|human|unknown": the game's RAM reads that seat as ...; "key_holders MASK": the tracker's key carrier mask
      // (bit s = seat s; 0 = nobody); "karne_show on|off": The Result screen of the tracked game is up / not
      else if (cmd == "ram_kind") st.kind = PadStep::RamKindSet, st.player = std::atoi(arg.c_str()), st.arg = arg2;
      else if (cmd == "key_holders") st.kind = PadStep::KeyHolders, st.count = std::atoi(arg.c_str());
      else if (cmd == "karne_show") st.kind = PadStep::KarneShow, st.arg = arg;
      else if (cmd == "type") {   // [CILA2-UI] "type TEXT": the rest of the line as typed characters into the active text field (no commas)
        st.kind = PadStep::Type;
        const size_t at = line.find(cmd) + cmd.size();
        const size_t b = line.find_first_not_of(" \t", at), e = line.find_last_not_of(" \t\r");
        st.text = b == std::string::npos ? std::string() : line.substr(b, e - b + 1);
      }
      // [AND-KB] the soft keyboard, the text-input start / stop and text as SDL delivers it
      else if (cmd == "kbd") st.kind = PadStep::Kbd, st.mag = float(std::atof(arg.c_str()));   // "kbd 572": the keyboard is up with that height (px); "kbd 0": hidden
      else if (cmd == "expect_ime") st.kind = PadStep::ExpectIme, st.arg = arg, st.text = arg2;   // "expect_ime start [FIELD]|stop|none|start,stop": the sink's calls since the last check
      else if (cmd == "expect_above") st.kind = PadStep::ExpectAbove, st.arg = arg;              // "expect_above FIELD": the field ends above the keyboard and inside the window
      else if (cmd == "expect_lift") st.kind = PadStep::ExpectLift, st.mag = float(std::atof(arg.c_str()));   // "expect_lift 0|PT": the picture is lifted by that many points (0 = not at all)
      else if (cmd == "expect_text" || cmd == "sdltext" || cmd == "sdledit") {   // "expect_text FIELD rest-of-line" / "sdltext rest-of-line" (an SDL_TEXTINPUT) / "sdledit ..." (SDL_TEXTEDITING)
        st.kind = cmd == "expect_text" ? PadStep::ExpectText : cmd == "sdltext" ? PadStep::SdlText : PadStep::SdlEdit;
        const size_t at = line.find(cmd) + cmd.size();
        size_t b = line.find_first_not_of(" \t", at);
        const size_t e = line.find_last_not_of(" \t\r");
        if (cmd == "expect_text" && b != std::string::npos) {   // the field name, then the text
          const size_t sp = line.find_first_of(" \t", b);
          st.arg = line.substr(b, sp == std::string::npos ? std::string::npos : sp - b);
          b = sp == std::string::npos ? std::string::npos : line.find_first_not_of(" \t", sp);
        }
        st.text = b == std::string::npos || e < b ? std::string() : line.substr(b, e - b + 1);
        if (st.text == "<empty>") st.text.clear();
      }
      else if (cmd == "expect_key") st.kind = PadStep::ExpectKey, st.arg = arg, st.text = arg2;   // "expect_key dpadright down|up": ImGui's key state this frame (what the backend fed)
      else if (cmd == "expect_stick") st.kind = PadStep::ExpectStick, st.arg = arg;              // "expect_stick on|off": ui::draw's switch for the backend's stick-as-D-pad
      else if (cmd == "vaxis") {   // "vaxis lx|ly[+right|+left|+up|+down] V N": the virtual pad's left stick axis at V (-1..1) for N frames, optionally with a D-pad button held too (needs --virtual-pad)
        st.kind = PadStep::VAxis;
        st.mag = float(std::atof(arg2.c_str()));
        st.count = std::max(1, std::atoi(arg3.c_str()));
        st.negate = !arg3.empty() && arg3.back() == 'h';   // "6h": the axis (and button) stay held after the step, until the next vaxis
        const size_t plus = arg.find('+');
        const std::string ax = arg.substr(0, plus), db = plus == std::string::npos ? std::string() : arg.substr(plus + 1);
        st.text = db == "right" ? "dr" : db == "left" ? "dl" : db == "up" ? "du" : db == "down" ? "dd" : "";
        if (plus != std::string::npos && st.text.empty()) {
          std::fprintf(stderr, "ui_host: pad script line %d: vaxis: unknown D-pad button '%s'\n", n, db.c_str());
          return false;
        }
        st.player = ax == "lx" ? SDL_CONTROLLER_AXIS_LEFTX : ax == "ly" ? SDL_CONTROLLER_AXIS_LEFTY : -1;
        if (st.player < 0) {
          std::fprintf(stderr, "ui_host: pad script line %d: vaxis: unknown axis '%s'\n", n, arg.c_str());
          return false;
        }
      }
      else if (cmd == "expect_drawn_text" || cmd == "expect_no_drawn_text") {   // [3.5 SURUM-BILDIRIM] any text drawn in the last frame contains the rest of the line (no commas)
        st.kind = PadStep::ExpectDrawnText;
        st.negate = cmd == "expect_no_drawn_text";
        const size_t at = line.find(cmd) + cmd.size();
        const size_t b = line.find_first_not_of(" \t", at), e = line.find_last_not_of(" \t\r");
        st.text = b == std::string::npos ? std::string() : line.substr(b, e - b + 1);
      }
      else if (cmd == "expect_text_max") {   // [3.7 T-CILASON 8] "expect_text_max 90 TEXT": every drawn text that contains the rest of the line is at most 90 points wide (and one is drawn)
        st.kind = PadStep::ExpectDrawnText;
        st.mag = float(std::atof(arg.c_str()));
        const size_t at = line.find(arg, line.find(cmd) + cmd.size()) + arg.size();
        const size_t b = line.find_first_not_of(" \t", at), e = line.find_last_not_of(" \t\r");
        st.text = b == std::string::npos ? std::string() : line.substr(b, e - b + 1);
        st.count = -1;
      }
      else if (cmd == "expect_text_off") {   // [3.7 T-CILASON 8] "expect_text_off ITEM TEXT": the rest of the line is drawn, and not on that item
        st.kind = PadStep::ExpectDrawnText;
        const size_t at = line.find(arg, line.find(cmd) + cmd.size()) + arg.size();
        const size_t b = line.find_first_not_of(" \t", at), e = line.find_last_not_of(" \t\r");
        st.arg = arg;
        st.text = b == std::string::npos ? std::string() : line.substr(b, e - b + 1);
        st.count = -2;
      }
      else if (cmd == "expect_clear") st.kind = PadStep::ExpectClear, st.arg = arg, st.arg2 = arg2;   // [3.5 DONUS-DUGME] "expect_clear ITEM": the item is drawn, enabled, inside the window and no other item or text crosses it
      else if (cmd == "expect_apart") st.kind = PadStep::ExpectApart;   // [3.6 A-ODA-EKRAN] no two texts of the last frame lie on top of each other (a card over the seats, a name under a badge)
      else if (cmd == "expect_fit") st.kind = PadStep::ExpectFit;   // [3.5 PS4-ARAYUZ] every row / button and every text of the last frame lies inside the window (a scrolled list: the focused row inside what it shows)
      else if (cmd == "layout_now") st.kind = PadStep::LayoutNow;   // [3.7 P-VIDEO1] with --layout-check: the same check on this frame (a window a script opened)
      else if (cmd == "expect_ds_free") st.kind = PadStep::ExpectDsFree;   // [3.7 T-BAHIS-DIK] no button, card or text of the UI lies on the DS picture (run it with the name tags off)
      else if (cmd == "expect_focus_visible") st.kind = PadStep::ExpectFocusVisible;   // [3.5 PS4-ARAYUZ] the focused item is wholly inside the window and, in a scrolling list, inside what the list shows
      else if (cmd == "expect_bahis_text" || cmd == "expect_no_bahis_text") {   // [BAHIS3] the rest of the line is the text (no commas: they split steps)
        st.kind = PadStep::ExpectBahisText;
        st.negate = cmd == "expect_no_bahis_text";
        const size_t at = line.find(cmd) + cmd.size();
        const size_t b = line.find_first_not_of(" \t", at), e = line.find_last_not_of(" \t\r");
        st.text = b == std::string::npos ? std::string() : line.substr(b, e - b + 1);
      }
      else if (cmd == "expect_pickcursor") st.kind = PadStep::ExpectPickCursor, st.arg = arg, st.player = std::atoi(arg2.c_str());   // [BAHIS2] "expect_pickcursor SEAT|none [LOCAL]"
      else if (cmd == "ds" || cmd == "dshold") {   // [BAHIS2] "ds 0 right+a 4": the DS keys of local player 0 held for 4 frames
        st.kind = cmd == "ds" ? PadStep::Ds : PadStep::DsHold;   // (UiMatch::local_keys); "dshold 0 right" holds them until "dshold 0 none"
        st.player = std::atoi(arg.c_str());
        st.count = std::max(1, std::atoi(arg3.c_str()));
        std::string keys = arg2;
        for (size_t i = 0; i <= keys.size();) {
          const size_t j = keys.find('+', i);
          const std::string k = keys.substr(i, j == std::string::npos ? std::string::npos : j - i);
          i = j == std::string::npos ? keys.size() + 1 : j + 1;
          if (k.empty() || k == "none") continue;
          const uint16_t bit = k == "a" ? blt2::kDsKeyA : k == "b" ? blt2::kDsKeyB : k == "right" ? blt2::kDsKeyRight : k == "left" ? blt2::kDsKeyLeft
                             : k == "up" ? blt2::kDsKeyUp : k == "down" ? blt2::kDsKeyDown
                             : k == "select" ? blt2::kDsKeySelect : uint16_t(0);   // [3.5 OLUM-MATRIS] (the short Select: removed in KUCUK-2; the bit stays for the DS-key steps)
          if (bit == 0) {
            std::fprintf(stderr, "ui_host: pad script line %d: ds: unknown key '%s'\n", n, k.c_str());
            return false;
          }
          st.ds_mask = uint16_t(st.ds_mask | bit);
        }
      }
      else if (cmd == "select_hold") st.kind = PadStep::SelectHold;  // the host's menu chord, simulated here
      else if (cmd == "minus_hold") st.kind = PadStep::MinusHold;    // SW-A2: the Switch host's − hold on Ana ekran
      else if (cmd == "device") {   // [KUCUK-2] "device keyboard|mouse|pad|touch": the last input device the UI sees (a script defaults to the pad)
        st.kind = PadStep::Device;
        st.arg = arg;
        if (arg != "keyboard" && arg != "mouse" && arg != "pad" && arg != "touch") {
          std::fprintf(stderr, "ui_host: pad script line %d: device: unknown '%s'\n", n, arg.c_str());
          return false;
        }
      }
      else if (cmd == "round_next") st.kind = PadStep::RoundNext;   // [KUCUK-2] the tracker's next round starts (round_key + 1, round open): the card must close
      else if (cmd == "sonan_hide") st.kind = PadStep::SonanHide;     // [3.6 D-SAHIP-CEVAP DAR-2] R3 / the key that hides and shows the Son An board: the host's one-frame input.sonan_hide_shortcut
      else if (cmd == "matris") st.kind = PadStep::Matris;            // [KUCUK-2] L3 / the key of "Patlatma skorları": the host's one-frame input.matris_shortcut
      else if (cmd == "hold") {   // W1-QUIT: "hold a 8" = the key stays down for 8 frames (a real thumb, not a one-frame tap)
        st.kind = PadStep::Hold;
        st.count = std::max(1, std::atoi(arg2.c_str()));
        const size_t plus = arg.find('+');   // [DPAD-1] "hold b+right 8": two keys held together
        const std::string arg_a = arg.substr(0, plus), arg_b = plus == std::string::npos ? std::string() : arg.substr(plus + 1);
        for (const auto& k : keys) {
          if (arg_a == k.n) st.key = k.k;
          if (!arg_b.empty() && arg_b == k.n) st.key2 = k.k;
        }
        if (st.key == ImGuiKey_None || (!arg_b.empty() && st.key2 == ImGuiKey_None)) {
          std::fprintf(stderr, "ui_host: pad script line %d: hold: unknown key '%s'\n", n, arg.c_str());
          return false;
        }
      } else if (cmd == "stick") {   // W1-QUIT: "stick left|right|up|down 8" = the left stick deflected for 8 frames (analog nav keys)
        st.kind = PadStep::Stick;
        st.count = std::max(1, std::atoi(arg2.c_str()));
        if (!arg3.empty()) st.mag = float(std::atof(arg3.c_str()));   // [W5-CILAUI] "stick left 8 0.3": pushed 30 % of the way
        st.key = arg == "left" ? ImGuiKey_GamepadLStickLeft : arg == "right" ? ImGuiKey_GamepadLStickRight
               : arg == "up" ? ImGuiKey_GamepadLStickUp : arg == "down" ? ImGuiKey_GamepadLStickDown : ImGuiKey_None;
        if (st.key == ImGuiKey_None) {
          std::fprintf(stderr, "ui_host: pad script line %d: stick: unknown direction '%s'\n", n, arg.c_str());
          return false;
        }
      } else if (cmd == "wheel") {   // [AND-FIX1] "wheel X Y TICKS": the mouse wheel at X,Y (framebuffer px); TICKS < 0 scrolls the list down
        st.kind = PadStep::Wheel;
        if (!arg.empty() && (std::isdigit(static_cast<unsigned char>(arg[0])) == 0)) {   // "wheel ITEM TICKS": at the centre of an item
          st.arg = arg;
          st.mag = float(std::atof(arg2.c_str()));
        } else {
          st.tap_x = float(std::atof(arg.c_str()));
          st.tap_y = float(std::atof(arg2.c_str()));
          st.mag = float(std::atof(arg3.c_str()));
        }
      } else if (cmd == "vbtn") {   // [PAD-NIN] "vbtn south|east|west|north|up|down|left|right|start|back 4": the virtual pad's button held for 4 frames
        st.kind = PadStep::VBtn;
        st.arg = arg;
        st.count = std::max(1, std::atoi(arg2.c_str()));
        static const struct { const char* n; int b; } vb[] = {{"south", SDL_CONTROLLER_BUTTON_A}, {"east", SDL_CONTROLLER_BUTTON_B},
                                                              {"west", SDL_CONTROLLER_BUTTON_X}, {"north", SDL_CONTROLLER_BUTTON_Y},
                                                              {"up", SDL_CONTROLLER_BUTTON_DPAD_UP}, {"down", SDL_CONTROLLER_BUTTON_DPAD_DOWN},
                                                              {"left", SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {"right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT},
                                                              {"start", SDL_CONTROLLER_BUTTON_START}, {"back", SDL_CONTROLLER_BUTTON_BACK}};
        st.player = -1;
        for (const auto& v : vb)
          if (arg == v.n) st.player = v.b;
        if (st.player < 0) {
          std::fprintf(stderr, "ui_host: pad script line %d: vbtn: unknown button '%s'\n", n, arg.c_str());
          return false;
        }
      } else if (cmd == "drag_item" || cmd == "drag") {   // [DPAD-1] "drag_item NAME DX DY" / "drag X Y DX DY": a touch-screen finger goes down at the
        st.kind = PadStep::Drag;                          // centre of the item (or at X,Y), travels DX,DY framebuffer pixels in 8 frames and lifts
        if (cmd == "drag_item") {
          st.arg = arg;
          st.drag_dx = float(std::atof(arg2.c_str()));
          st.drag_dy = float(std::atof(arg3.c_str()));
        } else {
          std::string arg4;
          ls >> arg4;
          st.tap_x = float(std::atof(arg.c_str()));
          st.tap_y = float(std::atof(arg2.c_str()));
          st.drag_dx = float(std::atof(arg3.c_str()));
          st.drag_dy = float(std::atof(arg4.c_str()));
        }
      } else if (cmd == "tap_item") {   // [AND-FIX1] "tap_item NAME": a finger on the centre of the item NAME of the last frame (the registry of
        st.kind = PadStep::Tap;         // --layout-check / seek); the step fails when the item is not there (or is disabled)
        st.arg = arg;
      } else if (cmd == "rtouch" || cmd == "rclick") {   // [REV-DAR-A] "rtouch X Y": a finger down and up through the host's routers (SDL finger events + the
        st.kind = PadStep::RealIn;                       // synthetic touch mouse); "rclick X Y": a real mouse click; --real-input only
        st.arg = cmd == "rtouch" ? "f" : "m";
        st.tap_x = float(std::atof(arg.c_str()));
        st.tap_y = float(std::atof(arg2.c_str()));
      } else if (cmd == "rbomb") {   // [REV-DAR-A] a finger on the touch controller's bomb button (the game's A / the round-end OK)
        st.kind = PadStep::RealIn;
        st.arg = "b";
      } else if (cmd == "expect_stylus") {   // [REV-DAR-A] "expect_stylus N": DS stylus presses that reached the session since the last check
        st.kind = PadStep::ExpectStylus;
        st.count = std::atoi(arg.c_str());
      } else if (cmd == "expect_apress") {   // [REV-DAR-A] "expect_apress N": virtual-pad A presses (the bomb button) since the last check
        st.kind = PadStep::ExpectApress;
        st.count = std::atoi(arg.c_str());
      } else if (cmd == "expect_shield") {   // [REV-DAR-A] "expect_shield N": the narrow board's input shield holds N rectangles now
        st.kind = PadStep::ExpectShield;
        st.count = std::atoi(arg.c_str());
      } else if (cmd == "tap") {   // W1-QUIT: "tap X Y" = a finger on the handheld screen as the Switch host forwards it (mouse
        st.kind = PadStep::Tap;    // pos + left button for 3 frames; the position STAYS after the finger lifts)
        st.tap_x = float(std::atof(arg.c_str()));
        st.tap_y = float(std::atof(arg2.c_str()));
      }
      else {
        std::fprintf(stderr, "ui_host: pad script line %d: unknown command '%s' (d-pad/A/B only)\n", n, cmd.c_str());
        return false;
      }
    }
    out.push_back(st);
  }
  return true;
}

// "name" or [v22-s1] "name=value" (the action's value must match too: leave_guard_answer=1)
bool action_matches(const std::string& want, const UiAction& a) {
  const size_t eq = want.find('=');
  // [3.7 X-LIDERLIK] "stats_sort:kills" names the action's text ("stats_sort:" = the empty one)
  const size_t co = want.find(':');
  if (co != std::string::npos) return want.compare(0, co, blt2::to_string(a.kind)) == 0 && std::strlen(blt2::to_string(a.kind)) == co && a.text == want.substr(co + 1);
  if (eq == std::string::npos) return want == blt2::to_string(a.kind);
  return want.compare(0, eq, blt2::to_string(a.kind)) == 0 && std::strlen(blt2::to_string(a.kind)) == eq &&
         a.value == std::atoi(want.c_str() + eq + 1);
}

// [CILA2-UI] B1-F6: the steps that give the UI input (a key, the stick, a touch, the host's chords, the DS keys)
// [AND-KB] --gate-selftest: the text-input gate's rule (ui/text_input_gate.h) without a window
int gate_selftest() {
  using blt2::ui::TextInputGate;
  using Act = TextInputGate::Act;
  int fails = 0, cases = 0;
  const auto expect = [&](const char* name, bool ok) {
    ++cases;
    if (!ok) {
      ++fails;
      std::fprintf(stderr, "gate-selftest: FAIL %s\n", name);
    }
  };
  const float dt = 1.0f / 60.0f;
  {   // one Start when the field opens, one Stop when it closes, nothing in between however long it is edited
    TextInputGate g;
    int starts = 0, stops = 0, other = 0;
    for (int f = 0; f < 600; ++f) {
      const Act a = g.update(f >= 10 && f < 500, f >= 40 && f < 500 ? 560 : 0, dt);
      starts += a == Act::Start, stops += a == Act::Stop, other += a == Act::CloseField;
    }
    expect("one start, one stop over 490 frames", starts == 1 && stops == 1 && other == 0);
  }
  {   // the system hid the keyboard (Back): the field is closed after the delay, once, and then nothing more
    TextInputGate g;
    int closes = 0, starts = 0;
    for (int f = 0; f < 300; ++f) {
      const Act a = g.update(true, f < 60 ? 560 : 0, dt);   // the keyboard is seen from frame 0..59, then it is gone
      closes += a == Act::CloseField;
      starts += a == Act::Start;
    }
    // the app closes the field on CloseField; here it does not (want stays true) and the gate then starts again, once per such reopening
    expect("keyboard gone -> CloseField once after the delay", closes >= 1);
    expect("the start count is the opening plus the reopening", starts == closes + 1);
  }
  {
    TextInputGate g;
    int closed_at = -1;
    for (int f = 0; f < 200 && closed_at < 0; ++f)
      if (g.update(true, f < 30 ? 500 : 0, dt) == Act::CloseField) closed_at = f - 30;
    expect("the delay is 0.35 s (21 frames at 60 Hz)", closed_at >= 20 && closed_at <= 22);
  }
  {   // a hardware keyboard: no soft keyboard is ever shown, so nothing is ever closed
    TextInputGate g;
    int closes = 0;
    for (int f = 0; f < 3600; ++f) closes += g.update(true, 0, dt) == Act::CloseField;
    expect("no keyboard height ever seen: never closed (hardware / Bluetooth keyboard)", closes == 0);
  }
  {   // a rotation: the height drops to 0 for a moment and comes back (different value): the field stays
    TextInputGate g;
    int closes = 0;
    for (int f = 0; f < 400; ++f) {
      const int inset = f < 60 ? 560 : f < 60 + 12 ? 0 : 320;   // 12 frames (0.2 s) without a keyboard
      closes += g.update(true, inset, dt) == Act::CloseField;
    }
    expect("a 0.2 s gap while rotating does not close the field", closes == 0);
  }
  {   // a flickering height never accumulates
    TextInputGate g;
    int closes = 0;
    for (int f = 0; f < 600; ++f) closes += g.update(true, f % 10 < 6 ? 560 : 0, dt) == Act::CloseField;
    expect("a flickering height does not close the field", closes == 0);
  }
  {   // the field closes by itself while the keyboard is up: Stop, and a later field starts again
    TextInputGate g;
    expect("start", g.update(true, 0, dt) == Act::Start);
    expect("stop", g.update(false, 560, dt) == Act::Stop);
    expect("idle", g.update(false, 560, dt) == Act::None);
    expect("start again for the next field", g.update(true, 560, dt) == Act::Start);
  }
  std::printf("gate-selftest: %d cases, %d failed\n", cases, fails);
  return fails == 0 ? 0 : 1;
}

bool is_input_step(PadStep::Kind k) {
  return k == PadStep::Press || k == PadStep::Hold || k == PadStep::Stick || k == PadStep::Tap || k == PadStep::RealIn || k == PadStep::Drag || k == PadStep::VBtn || k == PadStep::Wheel || k == PadStep::SelectHold ||
         k == PadStep::MinusHold || k == PadStep::Matris || k == PadStep::SonanHide || k == PadStep::Device || k == PadStep::RoundNext || k == PadStep::Ds || k == PadStep::DsHold || k == PadStep::VAxis || k == PadStep::SdlText || k == PadStep::SdlEdit;
}

#if BLT2_RENDERER_GL
bool save_png(int w, int h, const std::string& path) {
  std::vector<uint8_t> pixels;
  if (!blt2::glrb::read_window(w, h, &pixels)) return false;
  return blt2::tools::write_png_rgba(path.c_str(), w, h, pixels.data());
}
#else
bool save_png(SDL_Renderer* r, int w, int h, const std::string& path) {
  std::vector<uint8_t> pixels(size_t(w) * size_t(h) * 4);
  if (SDL_RenderReadPixels(r, nullptr, SDL_PIXELFORMAT_RGBA32, pixels.data(), w * 4) != 0) return false;
  return blt2::tools::write_png_rgba(path.c_str(), w, h, pixels.data());
}
#endif

void stat_line(const char* name, std::vector<double> v, double* mean, double* p99, double* mx) {
  std::sort(v.begin(), v.end());
  double sum = 0;
  for (double x : v) sum += x;
  *mean = v.empty() ? 0 : sum / double(v.size());
  *p99 = v.empty() ? 0 : v[size_t(double(v.size() - 1) * 0.99)];
  *mx = v.empty() ? 0 : v.back();
  (void)name;
}

}  // namespace

int main(int argc, char** argv) {
  Options o;
  if (!parse_args(argc, argv, o)) return 2;
  if (o.gate_selftest) return gate_selftest();   // [AND-KB]
  if (o.list) {
    for (const char* s : {"home", "party", "lan", "internet", "settings", "advanced", "controls", "room", "booting", "match", "match_menu"}) std::printf("%s\n", s);
    return 0;
  }
  const bool scripted = !o.pad_script.empty() || !o.focus_map.empty();
  if (!o.shot.empty() && o.frames == 0) o.frames = 3;
  if (o.click) o.frames = std::max(o.frames, 6);
  if (o.stats && o.frames == 0) o.frames = 300;
  if (o.headless && o.fixed_time < 0 && (!o.shot.empty() || scripted)) o.fixed_time = 2.0;

  LocalApp app;
  app.opt = o;
  std::string err;
  if (!load_state(o, o.state, app.cur, &err)) {
    std::fprintf(stderr, "ui_host: %s\n", err.c_str());
    return 2;
  }
  UiFrameInput& current = app.cur;
  if (o.sonan_sim == 0 && blt2::tools::state_sonan_sim().set) {   // [3.6 D-SONAN] the state file asks for the stand-in battle itself (ekran_gate)
    const blt2::tools::SonanSimSpec& sp = blt2::tools::state_sonan_sim();
    o.sonan_sim = sp.frames;
    o.sonan_surv = sp.survivors;
    o.sonan_players = sp.players;
    o.sonan_win = sp.winners;
    o.sonan_decided = sp.decided;
    o.sonan_killers = sp.killers;
    o.frames = std::max(o.frames, sp.frames + 100);
    app.opt = o;
  }
  if (o.fps_counter) current.settings.fps_counter_on = true;
  if (o.lang >= 0) current.settings.language = o.lang == 1 ? blt2::Lang::En : blt2::Lang::Tr;
  if (!o.platform.empty()) {
    current.platform = blt2::UiPlatform();
    if (o.platform == "switch") {
      current.platform.kind = blt2::PlatformKind::Switch, current.platform.is_switch = true;
      current.platform.can_host_lan = true;        // [v3 stage 5] LAN_HOST ON since C3 (the "nolanhost" NRO: false)
      current.platform.can_host_internet = true;   // [v3 stage 4] BLT2_SWITCH_INET_HOST ON (the "noinethost" NRO: false)
      current.platform.can_open_folder = false, current.platform.has_keyboard = false, current.platform.has_mouse = false;
    } else if (o.platform == "android") {   // [AND-OS] what AppMachine::snapshot() sets for Os::Android (same flags as the json preset)
      current.platform.kind = blt2::PlatformKind::Android;
      current.platform.can_host_lan = true;         // AND-9 (ruling 161): the in-process LAN server
      current.platform.can_host_internet = true;    // [3.7 Y-ANDKUR] BLT2_ANDROID_INET_HOST ON (android_inet_host.cpp sets console_inet_host)
      current.platform.can_open_folder = false, current.platform.has_keyboard = false, current.platform.has_mouse = false;
      current.platform.has_touch = true, current.platform.online_party = true;   // [PARTY-MOB] s63
      current.platform.can_local_play = true, current.platform.can_export_video = true;   // [PARTY-MOB] ruling 175; [3.7 P-TELEFON] 419
      current.setup.can_drop = false;   // the system file picker only
    } else if (o.platform == "ios") {   // [IOS-OS] what AppMachine::snapshot() sets for Os::IOS: the Android flags, another kind
      current.platform.kind = blt2::PlatformKind::IOS;
      current.platform.can_host_lan = true;         // the in-process LAN server (as AND-9; IOS-n decides the product's value)
      current.platform.can_host_internet = false;   // no relay child
      current.platform.can_open_folder = false, current.platform.has_keyboard = false, current.platform.has_mouse = false;
      current.platform.has_touch = true, current.platform.online_party = true;
      current.platform.can_local_play = true, current.platform.can_export_video = true;   // rulings 173, 419
      current.setup.can_drop = false;   // the system file picker only (UIDocumentPicker)
    } else if (o.platform == "ps4") {   // [3.5 PS4-ARAYUZ] the json preset "ps4" (AppMachine::snapshot() for Os::Ps4)
      current.platform.kind = blt2::PlatformKind::Ps4;
      current.platform.can_host_lan = true, current.platform.can_host_internet = true;
      current.platform.can_open_folder = false, current.platform.has_keyboard = false, current.platform.has_mouse = false, current.platform.has_touch = false;
      current.platform.online_party = true, current.platform.clipboard = false, current.platform.text_entry = true;
    } else if (o.platform == "windows") {
      current.platform.kind = blt2::PlatformKind::Windows, current.platform.is_windows = true;
    } else if (o.platform == "mac") {
      current.platform.is_macos = true;
    } else {
      current.platform.kind = blt2::PlatformKind::Linux;
    }
  }
  if (o.force_party) current.platform.can_local_play = true, current.platform.online_party = true;   // [MUI-1] the product flag stays off; only this render forces it
  if (o.pads >= 0) current.input.pads_connected = o.pads;
  if (o.touch_mode >= 0 && o.touch_mode <= 2) current.settings.touch_mode = blt2::TouchMode(o.touch_mode);   // [MUI-2]
  current.input.touch.down = uint8_t(o.touch_down);
  if (o.touch_stick) current.input.touch.stick = true, current.input.touch.sx = o.touch_stick_x, current.input.touch.sy = o.touch_stick_y;
  if (o.touch_dpad >= 0 && o.touch_dpad <= 1) current.settings.touch_dpad = o.touch_dpad;   // [3.7 T-DPAD]
  if (o.touch_pivot) current.input.touch.pivot = true, current.input.touch.px = o.touch_pivot_x, current.input.touch.py = o.touch_pivot_y, current.input.touch.placed = true;
  if (o.touch_dpad == 1 && o.touch_stick) current.input.touch.dirs = blt2::touch_float_dirs(o.touch_stick_x, o.touch_stick_y, 0), current.input.touch.drag = blt2::touch_tune().drag;   // [Q-CUBUK]
  blt2::ui_mobile_state().pt_per_mm = o.pt_per_mm;
  if (o.touch_check) current.toasts.clear();   // [MUI-1B] a toast is transient and may lie over the controller's top (it sits under the strip)
  if (o.cut_report) blt2::ui::record_texts(true);
  if (o.layout_check || o.touch_check || o.label_check) {
    blt2::ui::record_items(true);
    blt2::ui::record_texts(true);
  }
  std::vector<PadStep> steps;
  if (!o.pad_script.empty() && !parse_script(o.pad_script, steps)) return 2;
  for (const PadStep& ps : steps) {
    if (ps.kind == PadStep::ExpectAbove || (ps.kind == PadStep::ExpectIme && !ps.text.empty())) blt2::ui::record_items(true);   // [AND-KB]
    if (ps.kind == PadStep::ExpectDrawnText && ps.count == -2) blt2::ui::record_items(true);   // [3.7 T-CILASON 8]
    if (ps.kind == PadStep::ExpectDrawnText) blt2::ui::record_texts(true);   // [3.5 SURUM-BILDIRIM]
    if (ps.kind == PadStep::ExpectFit || ps.kind == PadStep::ExpectDsFree || ps.kind == PadStep::ExpectApart || ps.kind == PadStep::ExpectFocusVisible || ps.kind == PadStep::ExpectClear) blt2::ui::record_items(true), blt2::ui::record_texts(true);   // [3.5 PS4-ARAYUZ]
    if (ps.kind == PadStep::Seek || ((ps.kind == PadStep::Tap || ps.kind == PadStep::Wheel || ps.kind == PadStep::Drag) && !ps.arg.empty())) blt2::ui::record_items(true);   // [DPAD-0] "seek NAME" / [AND-FIX1] "tap_item NAME" read the item registry
  }
  // [DPAD-0] --focus-map: the robot's first steps (settle, the plain shot, then the first look); it appends the rest itself
  blt2::tools::FocusWalker walker;
  unsigned ret_before = 0, ret_mid = 0;   // [DPAD-1] --nav-return
  std::string ret_dir;
  int ret_probes = 0, ret_fails = 0;
  if (o.nav_pure) blt2::ui::nav_test_crumbs(false);
  int walk_overlay = 0;   // 0 off, 1 numbers only, 2 numbers and arrows
  std::vector<std::string> walk_actions;
  if (!o.focus_map.empty()) {
#if BLT2_RENDERER_GL
    std::fprintf(stderr, "ui_host: --focus-map needs the soft renderer (the pixel reads of the focus-ring check)\n");
    return 2;
#endif
    blt2::ui::record_items(true);
    blt2::ui::record_texts(true);
    PadStep w;
    w.kind = PadStep::Wait, w.count = 3;
    steps.push_back(w);
    PadStep sh;
    sh.kind = PadStep::Shot, sh.arg = o.focus_map + ".plain.png";
    steps.push_back(sh);
    PadStep lk;
    lk.kind = PadStep::WalkLook;
    steps.push_back(lk);
  }

#if BLT2_RENDERER_GL
  // GL needs a real video driver: the scripts' SDL_VIDEODRIVER=dummy means "headless" here (a hidden 1x window)
  if (const char* vd = std::getenv("SDL_VIDEODRIVER"); vd != nullptr && std::string(vd) == "dummy") {
    SDL_setenv("SDL_VIDEODRIVER", "", 1);
    o.headless = true;   // the window part only; the UI clock stays as the caller asked (as with the dummy driver)
  }
  if (o.headless) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");   // never take the user's focus
#else
  // SW-2D S2 (compare_shots.py): UI_HOST_ACCEL=1 makes the headless shots with the ACCELERATED SDL_Renderer (Metal on
  // macOS: what the soft app shows) on a hidden 1x window that never takes the focus, instead of the dummy driver's
  // software renderer; the reference the GL screenshots are compared with
  const bool accel_shots = o.headless && std::getenv("UI_HOST_ACCEL") != nullptr;
  if (accel_shots) SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
  if (o.headless && !accel_shots && std::getenv("SDL_VIDEODRIVER") == nullptr) SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
#endif
  SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
  if (!o.virtual_pad.empty()) SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");   // [PAD-NIN] like the real host: a headless window has no focus
  if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | ((o.headless && o.virtual_pad.empty()) ? 0 : SDL_INIT_GAMECONTROLLER)) != 0) {
    std::fprintf(stderr, "ui_host: SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }
  Uint32 wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
  if (o.headless) wflags |= SDL_WINDOW_HIDDEN;
#if !BLT2_RENDERER_GL
  if (accel_shots) wflags &= ~Uint32(SDL_WINDOW_ALLOW_HIGHDPI);   // a 1x backing store: the framebuffer is --size
#endif
#if BLT2_RENDERER_GL
  if (o.headless) wflags &= ~Uint32(SDL_WINDOW_ALLOW_HIGHDPI);   // a 1x backing store: the framebuffer is --size
  wflags |= SDL_WINDOW_OPENGL;
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
#endif
  // --dpi in headless mode: the window is the framebuffer size, the UI is told the dpi (layout as on a Retina screen)
  SDL_Window* window = SDL_CreateWindow("ui_host (Bomberman Land Touch! 2 app20)", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                        o.headless ? o.width : int(float(o.width) / o.dpi), o.headless ? o.height : int(float(o.height) / o.dpi), wflags);
  if (window == nullptr) {
    std::fprintf(stderr, "ui_host: window failed: %s\n", SDL_GetError());
    return 1;
  }
#if BLT2_RENDERER_GL
  SDL_GLContext glctx = SDL_GL_CreateContext(window);
  if (glctx == nullptr || SDL_GL_MakeCurrent(window, glctx) != 0 || blt2::glapi::get() == nullptr) {
    std::fprintf(stderr, "ui_host: OpenGL 3.3 core context failed: %s\n", SDL_GetError());
    return 1;
  }
  SDL_GL_SetSwapInterval(o.headless ? 0 : 1);
  auto presenter = std::make_unique<blt2::host::GlDsPresenter>();
  if (!presenter->init(&err)) {
    std::fprintf(stderr, "ui_host: %s\n", err.c_str());
    return 1;
  }
  if (!o.quiet) std::fprintf(stderr, "ui_host: opengl %s | %s\n", blt2::glapi::string(GL_RENDERER), blt2::glapi::string(GL_VERSION));
  auto fb_size = [&](int* w, int* h) { SDL_GL_GetDrawableSize(window, w, h); };
#else
  SDL_Renderer* renderer =
      SDL_CreateRenderer(window, -1, accel_shots ? SDL_RENDERER_ACCELERATED
                                                 : (o.headless ? SDL_RENDERER_SOFTWARE : (SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC)));
  if (renderer == nullptr) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
  if (renderer == nullptr) {
    std::fprintf(stderr, "ui_host: renderer failed: %s\n", SDL_GetError());
    return 1;
  }
  auto fb_size = [&](int* w, int* h) { SDL_GetRendererOutputSize(renderer, w, h); };
#endif

  // [SONAN-35] Son An is on by default: --sonan-sim no longer sets BLT2_SONAN (BLT2_SONAN=0 in the environment still turns it off)
  blt2::ui::InitInfo info;
  info.pad_face_swap = o.sdl_faces;   // [PAD-NIN] --sdl-faces: the host's face-button swap on (default off: "a" / "b" are the confirm / back keys)
  info.assets_dir = o.assets;
  info.platform = current.platform;
  if (!blt2::ui::init(info, &err)) std::fprintf(stderr, "ui_host: ui::init: %s (continuing with defaults)\n", err.c_str());
#if BLT2_RENDERER_GL
  ImGui_ImplSDL2_InitForOpenGL(window, glctx);
  ImGui_ImplOpenGL3_Init("#version 330 core");
  presenter->upload(screen_pixels(false).data(), screen_pixels(true).data());
#else
  ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer2_Init(renderer);
  SDL_Joystick* vjoy = nullptr;   // [PAD-NIN] --virtual-pad: an SDL virtual controller read by the real ImGui SDL2 backend
  SDL_GameController* vgc = nullptr;
  if (!o.virtual_pad.empty()) {
    SDL_VirtualJoystickDesc vd;
    SDL_zero(vd);
    vd.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
    vd.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
    vd.naxes = SDL_CONTROLLER_AXIS_MAX;
    vd.nbuttons = SDL_CONTROLLER_BUTTON_MAX;
    vd.vendor_id = o.virtual_pad == "nintendo" ? 0x057e : o.virtual_pad == "ps" ? 0x054c : 0x045e;     // Switch Pro / DualShock 4 / Xbox One ids
    vd.product_id = o.virtual_pad == "nintendo" ? 0x2009 : o.virtual_pad == "ps" ? 0x09cc : 0x02ea;
    vd.name = o.virtual_pad == "nintendo" ? "Pro Controller" : o.virtual_pad == "ps" ? "PS4 Controller" : "Xbox One Controller";
    const int vidx = SDL_JoystickAttachVirtualEx(&vd);
    if (vidx >= 0) {
      vjoy = SDL_JoystickOpen(vidx);
      vgc = SDL_GameControllerOpen(vidx);
    }
    if (vgc == nullptr) {
      std::fprintf(stderr, "ui_host: --virtual-pad %s: no virtual controller (%s)\n", o.virtual_pad.c_str(), SDL_GetError());
      return 2;
    }
    ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode_Manual, &vgc, 1);
  }

  SDL_Texture* ds_top = make_screen(renderer, false);
  SDL_Texture* ds_bottom = make_screen(renderer, true);
#endif
  const uint64_t freq = SDL_GetPerformanceFrequency();
  const uint64_t t_start = SDL_GetPerformanceCounter();

  if (o.prewarm) {
    int fbw = 0, fbh = 0;
    fb_size(&fbw, &fbh);
    UiFrameInput base = current;
    base.window.fb_w = fbw, base.window.fb_h = fbh;
    base.window.dpi_scale = o.headless ? o.dpi : base.window.dpi_scale;
    const uint64_t p0 = SDL_GetPerformanceCounter();
    blt2::ui::prewarm(&base, o.prewarm_all);
    const double ms = double(SDL_GetPerformanceCounter() - p0) * 1000.0 / double(freq);
    const ImTextureData* at = ImGui::GetIO().Fonts->TexData;
    std::printf("{\"prewarm_ms\":%.2f,\"fb\":[%d,%d],\"atlas\":[%d,%d]}\n", ms, fbw, fbh, at ? at->Width : 0, at ? at->Height : 0);
  }

  if (o.avatar_check) return blt2::tools::avatar_check();   // [3.7 V-IKON]
  if (o.voice_sweep) {
    // [v3-r-app] rulings 83 / 84: push-to-talk sends on any room screen while the key is held (the heartbeat gate opens on
    // any finished frame: voice/ui_heartbeat.h, both hosts report every frame after its present), and "Hep açık" only with
    // the "Mikrofon açık" mark, which every screen must draw. Every fixture and state file is drawn as a room screen.
    std::vector<std::string> names = {"home", "party", "lan", "internet", "settings", "advanced", "controls",
                                      "room", "booting", "match", "match_menu", "setup"};
    std::vector<std::string> files;
    if (DIR* d = opendir(o.states.c_str())) {
      while (const dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.size() > 5 && n.compare(n.size() - 5, 5, ".json") == 0) files.push_back(n.substr(0, n.size() - 5));
      }
      closedir(d);
    }
    std::sort(files.begin(), files.end());
    names.insert(names.end(), files.begin(), files.end());
    auto sweep_frame = [&](UiFrameInput in) {
      SDL_PumpEvents();
      int fb_w = 0, fb_h = 0;
      fb_size(&fb_w, &fb_h);
      in.window.fb_w = fb_w;
      in.window.fb_h = fb_h;
      in.window.dpi_scale = o.headless ? o.dpi : 1.0f;
      blt2::ui_mobile_sync(in);   // [MUI-1]
      in.match.ds_rect = blt2::default_ds_rect(fb_w, fb_h);
      in.timing.time_s = 2.0;
#if BLT2_RENDERER_GL
      ImGui_ImplOpenGL3_NewFrame();
#else
      ImGui_ImplSDLRenderer2_NewFrame();
#endif
      ImGui_ImplSDL2_NewFrame();
      ImGuiIO& io = ImGui::GetIO();
      io.DisplaySize = ImVec2(float(fb_w), float(fb_h));
      io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
      io.DeltaTime = 1.0f / 60.0f;
      io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
      ImGui::NewFrame();
      std::vector<UiAction> acts;
      blt2::ui::draw(in, acts);
      ImGui::Render();
#if BLT2_RENDERER_GL
      ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
      SDL_GL_SwapWindow(window);
#else
      ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
      SDL_RenderPresent(renderer);
#endif
      return std::make_pair(fb_w, fb_h);
    };
    int cases = 0, fails = 0;
    for (const std::string& name : names) {
      UiFrameInput base;
      std::string lerr;
      if (!load_state(o, name, base, &lerr)) {
        std::fprintf(stderr, "voice-sweep: %s: %s\n", name.c_str(), lerr.c_str());
        ++fails;
        continue;
      }
      for (int mode = 0; mode < 2; ++mode) {   // 0: push-to-talk held, 1: "Hep açık"
        UiFrameInput in = base;
        blt2::UiVoice& v = in.voice;
        v.available = v.enabled = v.in_room = v.can_talk = true;
        v.link = blt2::VoiceLinkState::Live;
        v.gesture = 0.0f;
        v.always_on = mode == 1;
        v.always_on_override = false;
        v.ptt_down = v.talking = mode == 0;
        std::pair<int, int> fb{0, 0};
        for (int f = 0; f < 2; ++f) fb = sweep_frame(in);
        const blt2::ui::OpenMicMarkInfo mk = blt2::ui::last_open_mic_mark();
        const bool mark = mk.kind != 0;
        blt2::voice::UiHeartbeat hb;   // what both hosts report after the present: drawn(mark), then the net thread asks
        const uint64_t t = 5'000'000;
        hb.drawn(mark, t, t);
        std::string why;
        if (mode == 0) {
          if (!hb.open(false, t)) why = "push-to-talk gate closed after a finished frame";
          else if (mark) why = "the \"Mikrofon açık\" mark shown for push-to-talk";
          else if (hb.open(true, t)) why = "\"Hep açık\" gate open without the mark";
        } else {
          if (!mark) why = "\"Hep açık\" without the \"Mikrofon açık\" mark (its voice would be blocked)";
          else if (mk.x0 < 0 || mk.y0 < 0 || mk.x1 > float(fb.first) || mk.y1 > float(fb.second)) why = "the mark outside the window";
          else if (!hb.open(true, t)) why = "\"Hep açık\" gate closed with the mark";
        }
        ++cases;
        if (!why.empty()) {
          ++fails;
          std::fprintf(stderr, "voice-sweep: %s (%s, %dx%d): %s\n", name.c_str(), mode == 0 ? "push-to-talk" : "Hep açık", fb.first,
                       fb.second, why.c_str());
        }
      }
    }
    std::printf("voice-sweep: %d screens, %d cases, %d failed (%dx%d)\n", int(names.size()), cases, fails, o.width, o.height);
#if BLT2_RENDERER_GL
    presenter->shutdown();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    blt2::ui::shutdown();
    SDL_GL_DeleteContext(glctx);
#else
    if (ds_top != nullptr) SDL_DestroyTexture(ds_top);
    if (ds_bottom != nullptr) SDL_DestroyTexture(ds_bottom);
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    blt2::ui::shutdown();
    SDL_DestroyRenderer(renderer);
#endif
    SDL_DestroyWindow(window);
    SDL_Quit();
    return fails == 0 ? 0 : 1;
  }

  std::vector<double> build_ms, submit_ms;
  std::vector<UiAction> actions, step_actions;
  float kb_now = o.kb_inset;                  // [AND-KB] the soft keyboard's height as the script has it now ("kbd PX")
  std::vector<std::string> ime_log;           // [AND-KB] the text-input sink's calls: "start x,y,w,h" / "stop" / "rect x,y,w,h"
  size_t ime_checked = 0;
  {
    blt2::ui::TextInputSink sink;
    const auto rec = [&ime_log](const char* what, int x, int y, int w, int h) {
      char b[96];
      std::snprintf(b, sizeof b, "%s %d,%d,%d,%d", what, x, y, w, h);
      ime_log.push_back(b);
    };
    sink.start = [rec](int x, int y, int w, int h) { rec("start", x, y, w, h); };
    sink.stop = [&ime_log]() { ime_log.push_back("stop"); };
    sink.rect = [rec](int x, int y, int w, int h) { rec("rect", x, y, w, h); };
    blt2::ui::set_text_input_sink(std::move(sink));
  }
  // [CILA2-UI] B1-F6: how many of step_actions an expect_action / expect_no_action has looked at. They stay until the next input step
  // starts (then they are dropped), so consecutive expectations all check the same actions (a second expect_no_action used to see none)
  size_t step_actions_checked = 0;
  std::vector<blt2::UiSfxEvent> step_sfx;   // [B1] the menu sounds raised since the last expect_sfx / expect_no_sfx
  bool done = false, failed = false;
  int frame = 0;
  int last_fb_w = 0, last_fb_h = 0;
  size_t step = 0;
  std::array<uint16_t, blt2::kMaxPlayers> ds_hold{};   // [BAHIS2] "dshold": DS keys held until changed
  double clock_offset = 0;  // [BAHIS2] the pad script's "clock" steps: the UI clock (frozen in headless scripts) moves on
  int step_frame = 0;      // frames spent in the current step
  blt2::InputDevice script_device = blt2::InputDevice::Pad;   // [KUCUK-2] pad step "device"
  bool sonan_hide_pulse = false;   // [3.6 D-SAHIP-CEVAP DAR-2] the next frame carries input.sonan_hide_shortcut (pad step sonan_hide)
  bool matris_pulse = false;       // [KUCUK-2] the next frame carries input.matris_shortcut (pad step matris)
  bool quit_chord_pulse = false;   // SW-A2: the next frame carries input.quit_chord (pad step minus_hold)
  ImGuiKey held = ImGuiKey_None;
  blt2::ui::StickNav stick_nav;   // [W5-CILAUI] Q-2
  bool touch_pos_valid = false;   // W1-QUIT: a tap leaves the mouse where the finger was (the Switch host never moves it away)
  ImVec2 touch_pos(0, 0);
  blt2::tools::RealInput real;   // [REV-DAR-A]
  real.on = o.real_input;
  real.mobile = o.platform == "android" || o.platform == "ios";
#if BLT2_RENDERER_GL
  std::string pre_shot;    // a pad-script shot already read before the swap
#endif
  const blt2::UiOkWait sonan_ok = current.match.ok_wait;   // [B12] --sonan-sim: the state's round-end screen
  std::vector<uint32_t> sonan_top, sonan_bottom;

  while (!done) {
    if (o.resize_at >= 0 && frame == o.resize_at) SDL_SetWindowSize(window, o.resize_w, o.resize_h);   // [SONAN-DAR]
    int win_w = 0, win_h = 0, fb_w = 0, fb_h = 0;
    SDL_GetWindowSize(window, &win_w, &win_h);
    fb_size(&fb_w, &fb_h);
    const float dpi = o.headless ? o.dpi : (win_w > 0 ? float(fb_w) / float(win_w) : 1.0f);
    const float mouse_k = o.headless ? 1.0f : dpi;
    last_fb_w = fb_w;
    last_fb_h = fb_h;

    SDL_Event e;
    real.shield();   // [REV-DAR-A] the board of the last draw(), as the host reads it before the events
    while (SDL_PollEvent(&e)) {
      // The UI works in framebuffer pixels; the host scales mouse events on Retina.
      if (e.type == SDL_MOUSEMOTION) {
        e.motion.x = int(float(e.motion.x) * mouse_k);
        e.motion.y = int(float(e.motion.y) * mouse_k);
      } else if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
        e.button.x = int(float(e.button.x) * mouse_k);
        e.button.y = int(float(e.button.y) * mouse_k);
      }
      if (real.route(e, double(SDL_GetPerformanceCounter() - t_start) / double(freq))) ImGui_ImplSDL2_ProcessEvent(&e);   // [REV-DAR-A]
      if (e.type == SDL_QUIT) done = true;
      if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_q && (e.key.keysym.mod & (KMOD_CTRL | KMOD_GUI))) done = true;
    }
    if (o.click && frame == 2) {  // after two frames the layout exists: move, press, release
      SDL_Event m{};
      m.type = SDL_MOUSEMOTION;
      m.motion.windowID = SDL_GetWindowID(window);
      m.motion.x = int(float(o.click_x) / mouse_k);
      m.motion.y = int(float(o.click_y) / mouse_k);
      SDL_PushEvent(&m);
    } else if (o.click && (frame == 3 || frame == 4)) {
      SDL_Event b{};
      b.type = frame == 3 ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
      b.button.windowID = SDL_GetWindowID(window);
      b.button.button = SDL_BUTTON_LEFT;
      b.button.state = frame == 3 ? SDL_PRESSED : SDL_RELEASED;
      b.button.clicks = 1;
      b.button.x = int(float(o.click_x) / mouse_k);
      b.button.y = int(float(o.click_y) / mouse_k);
      SDL_PushEvent(&b);
    }

    UiFrameInput in = current;
    const double now = double(SDL_GetPerformanceCounter() - t_start) / double(freq);
    in.timing.time_s = (o.fixed_time >= 0 ? o.fixed_time : now) + clock_offset;   // [BAHIS2] + the pad script's "clock" steps
    in.timing.frame = uint64_t(frame);
    if (scripted) {   // [BAHIS2] the DS keys of the local players: "ds" steps hold them for their frames (n from the fixture)
      in.match.local_keys.keys.fill(0);
      if (in.match.kind == blt2::MatchKind::Room) in.match.local_keys.n = std::max(in.match.local_keys.n, 1);   // the host always reports P1
      for (int pl = 0; pl < blt2::kMaxPlayers; ++pl) {
        if (ds_hold[size_t(pl)] == 0) continue;
        in.match.local_keys.keys[size_t(pl)] = ds_hold[size_t(pl)];
        in.match.local_keys.n = std::max(in.match.local_keys.n, pl + 1);
      }
      if (step < steps.size() && steps[step].kind == PadStep::Ds && step_frame < steps[step].count) {
        const int pl = std::clamp(steps[step].player, 0, blt2::kMaxPlayers - 1);
        in.match.local_keys.keys[size_t(pl)] = uint16_t(in.match.local_keys.keys[size_t(pl)] | steps[step].ds_mask);
        in.match.local_keys.n = std::max(in.match.local_keys.n, pl + 1);
      }
    }
    in.window.fb_w = fb_w;
    in.window.fb_h = fb_h;
    in.window.dpi_scale = dpi;
    in.window.kb_inset_px = kb_now;
    blt2::ui_mobile_sync(in);   // [MUI-1] the process-wide mobile switch before the host's default_ds_rect
    in.match.ds_rect = blt2::default_ds_rect(fb_w, fb_h);
    real.geometry(in);   // [REV-DAR-A] for the next frame's events
    if (scripted) in.input.last_device = script_device;
    in.input.quit_chord = quit_chord_pulse;   // SW-A2: one frame, as the Switch host sends it
    quit_chord_pulse = false;
    in.input.sonan_hide_shortcut = sonan_hide_pulse;   // [3.6 D-SAHIP-CEVAP DAR-2] one frame, as the host sends it
    sonan_hide_pulse = false;
    in.input.matris_shortcut = matris_pulse;   // [KUCUK-2] one frame, as the host sends it
    matris_pulse = false;
    if (o.sonan_sim > 0) {   // [B12] the stand-in battle, its pixels fed as the real host feeds the DS picture's
      blt2::tools::sonan_sim_frame(frame, o.sonan_sim, sonan_ok, in, sonan_top, sonan_bottom, o.sonan_surv, o.sonan_players, o.sonan_killers > 0 && o.sonan_win == -1 ? 0 : o.sonan_win, o.sonan_decided, o.sonan_killers);
      blt2::ui::sonan_feed(sonan_top.data(), sonan_bottom.data(), uint64_t(frame) + 1);
#if !BLT2_RENDERER_GL
      if (ds_top != nullptr) SDL_UpdateTexture(ds_top, nullptr, sonan_top.data(), 256 * 4);
      if (ds_bottom != nullptr) SDL_UpdateTexture(ds_bottom, nullptr, sonan_bottom.data(), 256 * 4);
#else
      presenter->upload(sonan_top.data(), sonan_bottom.data());
#endif
    }

#if BLT2_RENDERER_GL
    ImGui_ImplOpenGL3_NewFrame();
#else
    ImGui_ImplSDLRenderer2_NewFrame();
#endif
    ImGui_ImplSDL2_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(fb_w), float(fb_h));  // framebuffer pixels (see above)
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
    if (o.fixed_time >= 0) io.DeltaTime = 1.0f / 60.0f;
    // HOST GOTCHA (also for host/sdl_host.cpp): imgui_impl_sdl2's NewFrame re-queues the OS cursor position in
    // window POINTS every frame while the window is focused, which undoes the dpi scaling done on the events.
    // Queue the scaled position again, last, so it wins (--click injection queues its own position instead).
    if (o.click && frame >= 2 && frame <= 5) {
      io.AddMousePosEvent(float(o.click_x), float(o.click_y));
    } else if (!o.headless && SDL_GetMouseFocus() == window) {
      int mx = 0, my = 0;
      SDL_GetMouseState(&mx, &my);
      io.AddMousePosEvent(float(mx) * dpi, float(my) * dpi);
    } else if (o.headless && touch_pos_valid) {
      io.AddMousePosEvent(touch_pos.x, touch_pos.y);   // W1-QUIT: the last touch position stays
    } else if (o.headless) {
      io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);  // no mouse: nothing hovers in screenshots
    }
    // the pad script: one d-pad/A/B press = down on the first frame of the step, up on the next
    if (scripted) {
      io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
      if (held != ImGuiKey_None) {
        io.AddKeyEvent(held, false);
        held = ImGuiKey_None;
      } else if (step < steps.size() && steps[step].kind == PadStep::Press && step_frame % 4 == 0 && frame > 2) {   // [DPAD-1] not before the script starts (step_frame stays 0 for three frames: a first press came three times)
        held = steps[step].key;
        if (std::getenv("UI_HOST_ARROWS") != nullptr && held == ImGuiKey_GamepadDpadRight) held = ImGuiKey_RightArrow;
        io.AddKeyEvent(held, true);
      } else if (step < steps.size() && steps[step].kind == PadStep::Hold) {   // W1-QUIT: down for `count` frames, then up
        io.AddKeyEvent(steps[step].key, step_frame < steps[step].count);
        if (steps[step].key2 != ImGuiKey_None) io.AddKeyEvent(steps[step].key2, step_frame >= 2 && step_frame < steps[step].count);   // [DPAD-1] the second key joins one frame later
      } else if (step < steps.size() && steps[step].kind == PadStep::Stick) {
        // [W5-CILAUI] Q-2: through the host's stick mapping (ui/stick_nav.h), as the Switch host feeds it
        const bool on = step_frame < steps[step].count;
        const float m = on ? steps[step].mag : 0.0f;
        const ImGuiKey k = steps[step].key;
        const float sx = k == ImGuiKey_GamepadLStickLeft ? -m : k == ImGuiKey_GamepadLStickRight ? m : 0.0f;
        const float sy = k == ImGuiKey_GamepadLStickUp ? -m : k == ImGuiKey_GamepadLStickDown ? m : 0.0f;
        blt2::ui::emit_dpad_and_stick_keys(io, stick_nav.update(sx, sy), false, false, false, false);
      } else if (step < steps.size() && steps[step].kind == PadStep::Wheel) {
        if (!steps[step].arg.empty() && step_frame == 0) {
          for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
            if (r.name == steps[step].arg) {
              steps[step].tap_x = (r.x0 + r.x1) * 0.5f;
              steps[step].tap_y = (r.y0 + r.y1) * 0.5f;
              break;
            }
        }
        io.AddMousePosEvent(steps[step].tap_x, steps[step].tap_y);
        touch_pos = ImVec2(steps[step].tap_x, steps[step].tap_y);
        touch_pos_valid = true;
        if (step_frame == 1) io.AddMouseWheelEvent(0.0f, steps[step].mag);
      } else if (step < steps.size() && steps[step].kind == PadStep::RealIn) {   // [REV-DAR-A] SDL events as the platform makes them
        PadStep& rs = steps[step];
        if (step_frame == 0 && rs.arg == "b") {
          rs.arg = "f";
          rs.tap_x = real.bomb_x;
          rs.tap_y = real.bomb_y;
          if (!real.have_bomb) {
            std::fprintf(stderr, "ui_host: pad script line %d: rbomb: no touch controller here\n", rs.line);
            failed = true;
            done = true;
          }
        }
        if (step_frame == 1 || step_frame == 4) {
          const bool down = step_frame == 1;
          const float k = o.headless ? 1.0f : dpi;   // the loop head scales the mouse by it
          touch_pos = ImVec2(rs.tap_x, rs.tap_y);
          touch_pos_valid = true;
          SDL_Event ev{};
          if (rs.arg == "f") {   // a finger: the finger event, then the synthetic mouse SDL makes of it
            ev.type = down ? SDL_FINGERDOWN : SDL_FINGERUP;
            ev.tfinger.touchId = 1;
            ev.tfinger.fingerId = 1;
            ev.tfinger.x = rs.tap_x / float(fb_w);
            ev.tfinger.y = rs.tap_y / float(fb_h);
            SDL_PushEvent(&ev);
          }
          SDL_Event m{};
          m.type = SDL_MOUSEMOTION;
          m.motion.windowID = SDL_GetWindowID(window);
          m.motion.which = rs.arg == "f" ? SDL_TOUCH_MOUSEID : 0;
          m.motion.x = int(rs.tap_x / k);
          m.motion.y = int(rs.tap_y / k);
          if (down) SDL_PushEvent(&m);
          SDL_Event b{};
          b.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
          b.button.windowID = SDL_GetWindowID(window);
          b.button.which = rs.arg == "f" ? SDL_TOUCH_MOUSEID : 0;
          b.button.button = SDL_BUTTON_LEFT;
          b.button.state = down ? SDL_PRESSED : SDL_RELEASED;
          b.button.clicks = 1;
          b.button.x = int(rs.tap_x / k);
          b.button.y = int(rs.tap_y / k);
          SDL_PushEvent(&b);
        }
        io.AddMousePosEvent(touch_pos.x, touch_pos.y);
      } else if (step < steps.size() && steps[step].kind == PadStep::Tap) {
        if (!steps[step].arg.empty() && step_frame == 0) {   // [AND-FIX1] tap_item: resolved from the last frame's registry
          const blt2::ui::ItemRec* tgt = nullptr;
          for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
            if (r.name == steps[step].arg && tgt == nullptr) tgt = &r;
          if (tgt == nullptr || !tgt->enabled) {
            std::fprintf(stderr, "ui_host: pad script line %d: tap_item %s: %s\n", steps[step].line, steps[step].arg.c_str(), tgt == nullptr ? "no such item" : "item disabled");
            if (tgt == nullptr) {
              std::string have;
              for (const blt2::ui::ItemRec& r : blt2::ui::frame_items()) have += (have.empty() ? "" : ", ") + r.name;
              std::fprintf(stderr, "ui_host:   items of the last frame: %s\n", have.c_str());
            }
            failed = true;
            done = true;
          } else {
            steps[step].tap_x = (tgt->x0 + tgt->x1) * 0.5f;
            steps[step].tap_y = (tgt->y0 + tgt->y1) * 0.5f;
            if (o.real_input) std::printf("[item] %s (%.0f,%.0f,%.0f,%.0f)\n", tgt->name.c_str(), double(tgt->x0), double(tgt->y0), double(tgt->x1), double(tgt->y1));   // [REV-DAR-A]
          }
        }
        touch_pos = ImVec2(steps[step].tap_x, steps[step].tap_y);
        touch_pos_valid = true;
        io.AddMousePosEvent(touch_pos.x, touch_pos.y);
        io.AddMouseButtonEvent(0, step_frame >= 1 && step_frame < 4);
      } else if (step < steps.size() && (steps[step].kind == PadStep::SdlText || steps[step].kind == PadStep::SdlEdit) && step_frame == 0) {
        // [AND-KB] text as SDL delivers it (the Android keyboard's commit / composing path): SDL_TEXTINPUT / SDL_TEXTEDITING events through
        // the real backend (ImGui_ImplSDL2_ProcessEvent). One event holds 31 bytes at most: split between characters.
        const std::string& tx = steps[step].text;
        const Uint32 type = steps[step].kind == PadStep::SdlText ? SDL_TEXTINPUT : SDL_TEXTEDITING;
        for (size_t i = 0; i < tx.size();) {
          size_t j = std::min(tx.size(), i + 24);
          while (j < tx.size() && (static_cast<unsigned char>(tx[j]) & 0xC0) == 0x80) --j;
          SDL_Event te{};
          te.type = type;
          te.text.windowID = SDL_GetWindowID(window);
          std::snprintf(type == SDL_TEXTINPUT ? te.text.text : te.edit.text, 32, "%s", tx.substr(i, j - i).c_str());
          SDL_PushEvent(&te);
          i = j;
        }
      } else if (step < steps.size() && steps[step].kind == PadStep::VAxis && vjoy != nullptr) {   // [DPAD-STICK] the virtual pad's stick
        const bool on = step_frame >= 1 && (steps[step].negate || step_frame < 1 + steps[step].count);
        SDL_JoystickSetVirtualAxis(vjoy, steps[step].player, on ? Sint16(std::clamp(steps[step].mag, -1.0f, 1.0f) * 32767.0f) : Sint16(0));
        if (!steps[step].text.empty()) {   // the D-pad button held together with the stick (the no-double-step case)
          const int btn = steps[step].text == "dr" ? SDL_CONTROLLER_BUTTON_DPAD_RIGHT : steps[step].text == "dl" ? SDL_CONTROLLER_BUTTON_DPAD_LEFT
                        : steps[step].text == "du" ? SDL_CONTROLLER_BUTTON_DPAD_UP : SDL_CONTROLLER_BUTTON_DPAD_DOWN;
          SDL_JoystickSetVirtualButton(vjoy, btn, on ? 1 : 0);
        }
        SDL_JoystickUpdate();
      } else if (step < steps.size() && steps[step].kind == PadStep::VBtn && vjoy != nullptr) {   // [PAD-NIN] the virtual pad's button, for count frames
        SDL_JoystickSetVirtualButton(vjoy, steps[step].player, (step_frame >= 1 && step_frame < 1 + steps[step].count) ? 1 : 0);
        SDL_JoystickUpdate();
      } else if (step < steps.size() && steps[step].kind == PadStep::Drag) {   // [DPAD-1] a finger drags (a touch screen: ImGui's mouse source)
        PadStep& ds = steps[step];
        if (step_frame == 0 && !ds.arg.empty()) {
          const blt2::ui::ItemRec* tgt = nullptr;
          for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
            if (r.name == ds.arg && tgt == nullptr) tgt = &r;
          if (tgt == nullptr || !tgt->enabled) {
            std::fprintf(stderr, "ui_host: pad script line %d: drag_item %s: %s\n", ds.line, ds.arg.c_str(), tgt == nullptr ? "no such item" : "item disabled");
            failed = true;
            done = true;
          } else {
            ds.tap_x = (tgt->x0 + tgt->x1) * 0.5f;
            ds.tap_y = (tgt->y0 + tgt->y1) * 0.5f;
          }
        }
        const float t = std::clamp(float(step_frame - 1) / 8.0f, 0.0f, 1.0f);
        touch_pos = ImVec2(ds.tap_x + ds.drag_dx * t, ds.tap_y + ds.drag_dy * t);
        touch_pos_valid = true;
        io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        io.AddMousePosEvent(touch_pos.x, touch_pos.y);
        io.AddMouseButtonEvent(0, step_frame >= 1 && step_frame < 11);
      } else if (step < steps.size() && steps[step].kind == PadStep::Type && step_frame == 0) {   // [CILA2-UI] typed characters
        io.AddInputCharactersUTF8(steps[step].text.c_str());
      }
    }
    ImGui::NewFrame();
    if (std::getenv("UI_HOST_NAVDEBUG") != nullptr) {
      ImGuiContext& g = *GImGui;
      std::printf("[nav] after NewFrame f=%d movedir=%d scoring=%d flags=%x rect=%.0f,%.0f-%.0f,%.0f\n", frame, int(g.NavMoveDir), int(g.NavMoveScoringItems), int(g.NavMoveFlags), g.NavScoringRect.Min.x, g.NavScoringRect.Min.y, g.NavScoringRect.Max.x, g.NavScoringRect.Max.y);
    }

#if BLT2_RENDERER_GL
    {
      const blt2::glapi::Api* gl = blt2::glapi::get();
      gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
      gl->Viewport(0, 0, fb_w, fb_h);
      gl->Disable(GL_SCISSOR_TEST);
      gl->ClearColor(0.0f, 0.0f, 0.0f, 1.0f);
      gl->Clear(GL_COLOR_BUFFER_BIT);
    }
    const bool show_ds = o.ds >= 1 || (o.ds == -1 && blt2::is_session_state(in.state) && in.state != AppState::Booting);
    if (show_ds && o.ds != 2) draw_ds(*presenter, in, fb_w, fb_h);
#else
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    const bool show_ds = o.ds >= 1 || (o.ds == -1 && blt2::is_session_state(in.state) && in.state != AppState::Booting);
    // The real host draws the DS picture BEFORE the UI pass; UI states cover it with their own background.
    if (show_ds && o.ds != 2) draw_ds(renderer, ds_top, ds_bottom, in);
#endif

    const uint64_t t0 = SDL_GetPerformanceCounter();
    actions.clear();
    blt2::ui::draw(in, actions);
    {   // [B1] the menu sounds this frame raised (the host plays them; here they are printed and kept for expect_sfx)
      blt2::UiSfxEvent ev[4];
      const int n = blt2::ui::take_menu_sfx(ev, 4);
      for (int i = 0; i < n; ++i) {
        if (!o.quiet) std::printf("[sfx] %s\n", ev[i] == blt2::UiSfxEvent::Focus ? "focus" : ev[i] == blt2::UiSfxEvent::Confirm ? "confirm" : "back");
        step_sfx.push_back(ev[i]);
      }
    }
    {   // [W1-QUIT] the quit card's log record (what the Switch host writes to stderr), printed here when it changes
      static blt2::ui::QuitCardInfo seen;
      const blt2::ui::QuitCardInfo q = blt2::ui::last_quit_card();
      if (q.opened != seen.opened) std::printf("[quitcard] open #%u cursor=%d focus=%d\n", q.opened, q.nav_cursor_visible ? 1 : 0, q.focus);
      if (q.closed != seen.closed) std::printf("[quitcard] closed by %s (#%u)\n", q.closed_by, q.closed);
      seen = q;
    }
    if (o.touch_placeholder && !o.no_touch_placeholder && in.platform.mobile() && show_ds &&
        in.match.kind != blt2::MatchKind::Replay)
      draw_touch_placeholder(ImGui::GetBackgroundDrawList(), in);   // [MUI-1] stands in for MUI-2's controller
    if (walk_overlay != 0) walker.draw_overlay(ImGui::GetForegroundDrawList(), walk_overlay == 2);   // [DPAD-0]
    ImGui::Render();
    const uint64_t t1 = SDL_GetPerformanceCounter();
    if (std::getenv("UI_HOST_DRAWDEBUG") != nullptr) {
      const ImDrawData* dd = ImGui::GetDrawData();
      for (const ImDrawList* l : dd->CmdLists) {
        std::printf("[draw] list %s vtx=%d cmds=%d", l->_OwnerName ? l->_OwnerName : "?", l->VtxBuffer.Size, l->CmdBuffer.Size);
        for (const ImDrawCmd& cmd : l->CmdBuffer) std::printf(" [tex=%llx n=%u clip=%.0f,%.0f,%.0f,%.0f]", (unsigned long long)cmd.GetTexID(), cmd.ElemCount, cmd.ClipRect.x, cmd.ClipRect.y, cmd.ClipRect.z, cmd.ClipRect.w);
        std::printf("\n");
        if (l->VtxBuffer.Size == 4)
          for (const ImDrawVert& v : l->VtxBuffer) std::printf("   v %.2f,%.2f uv %.4f,%.4f col %08x\n", v.pos.x, v.pos.y, v.uv.x, v.uv.y, v.col);
      }
    }
    if (std::getenv("UI_HOST_DRAWAUDIT") != nullptr || std::getenv("UI_HOST_GLES2_LIMIT") != nullptr) {
      // [3.5 PS4-CIZIM] the frame as SDL 2.0.18's GLES2 renderer (the PS4) streams it: every index = 20 bytes, in draw order.
      // UI_HOST_DRAWAUDIT=1 prints totals and one line per command (byte range, owner, vertex y range) for the last frame
      // (=all: every frame); UI_HOST_GLES2_LIMIT=N draws only what lies below byte N of that stream (a cut vertex upload).
      ImDrawData* dd = ImGui::GetDrawData();
      const blt2::ui::draw_audit::Totals tt = blt2::ui::draw_audit::measure(dd);
      const char* aud_s = std::getenv("UI_HOST_DRAWAUDIT");
      const bool audit = aud_s != nullptr && ((!scripted && o.frames > 0 && frame + 1 >= o.frames) || std::string(aud_s) == "all");
      const char* lim_s = std::getenv("UI_HOST_GLES2_LIMIT");
      const long long lim = lim_s ? std::atoll(lim_s) : -1;
      if (audit)
        std::printf("[drawaudit] f=%d lists=%d cmds=%d vtx=%d idx=%d max_list_vtx=%d (%s) max_cmd_idx=%u vtxoff_cmds=%d uv_out=%d gles2_bytes=%lld disp=%.0fx%.0f\n",
                    frame, tt.lists, tt.cmds, tt.vtx, tt.idx, tt.max_list_vtx, tt.max_list_name, tt.max_cmd_idx, tt.vtx_offset_cmds, tt.uv_out, tt.gles2_bytes,
                    tt.disp_w, tt.disp_h);
      long long off = 0;
      for (ImDrawList* l : dd->CmdLists)
        for (ImDrawCmd& c : l->CmdBuffer) {
          if (c.UserCallback != nullptr) continue;
          const long long b0 = off, b1 = off + (long long)c.ElemCount * blt2::ui::draw_audit::kGles2BytesPerIndex;
          off = b1;
          if (audit) {
            float y0 = 1e9f, y1 = -1e9f;
            const ImDrawIdx* ix = l->IdxBuffer.Data + c.IdxOffset;
            for (unsigned i = 0; i < c.ElemCount; ++i) {
              const float y = l->VtxBuffer[int(c.VtxOffset + ix[i])].pos.y;
              y0 = y < y0 ? y : y0;
              y1 = y > y1 ? y : y1;
            }
            std::printf("[drawaudit] %9lld..%9lld %-28s n=%6u y=%.0f..%.0f clip=%.0f,%.0f,%.0f,%.0f\n", b0, b1, l->_OwnerName ? l->_OwnerName : "?", c.ElemCount,
                        y0, y1, c.ClipRect.x, c.ClipRect.y, c.ClipRect.z, c.ClipRect.w);
            if (const char* bs = std::getenv("UI_HOST_DRAWAUDIT_BLOCK")) {   // y range of every BLOCK bytes of the stream inside this command
              const long long blk = std::max(60LL, std::atoll(bs) / 60 * 60);
              for (long long s = 0; s < (long long)c.ElemCount * 20; s += blk) {
                float a = 1e9f, z = -1e9f, xa = 1e9f, xz = -1e9f;
                for (long long i = s / 20; i < std::min<long long>((s + blk) / 20, c.ElemCount); ++i) {
                  const ImVec2 q = l->VtxBuffer[int(c.VtxOffset + ix[i])].pos;
                  a = std::min(a, q.y); z = std::max(z, q.y); xa = std::min(xa, q.x); xz = std::max(xz, q.x);
                }
                std::printf("[drawaudit]    @%9lld y=%5.0f..%5.0f x=%5.0f..%5.0f\n", b0 + s, a, z, xa, xz);
              }
            }
          }
          if (lim >= 0) {
            if (b0 >= lim) c.ElemCount = 0;
            else if (b1 > lim) c.ElemCount = unsigned((lim - b0) / blt2::ui::draw_audit::kGles2BytesPerIndex / 3 * 3);
          }
        }
    }
#if BLT2_RENDERER_GL
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
#else
    if (std::getenv("UI_HOST_GLES2_SIM_SCHEME") != nullptr) {   // [3.5 PS4-CIZIM-2] driver model with a hard limit and a budget
      gles2sim2::frame(ImGui::GetDrawData(), renderer, frame, !scripted && o.frames > 0 && frame + 1 >= o.frames);
    } else if (std::getenv("UI_HOST_PS4DRAW") != nullptr) {   // [3.5 PS4-CIZIM-2] the PS4 host's own draw over this SDL
      ps4draw::Report prep;
      ps4draw::render(ImGui::GetDrawData(), renderer, &prep);
      if (!scripted && o.frames > 0 && frame + 1 >= o.frames)
        std::printf("[ps4draw] %s\n", ps4draw::line(ImGui::GetDrawData(), prep, frame).c_str());
    } else if (const char* sim_l = std::getenv("UI_HOST_GLES2_SIM_LIMIT")) {
      // [3.5 PS4-CIZIM] the PS4 model of docs/v35/PS4-CIZIM.md: SDL 2.0.18's GLES2 renderer streams the frame as one array
      // of 20-byte vertices (one per index, draw order) into a vertex buffer; glBufferData when the buffer must grow (all
      // bytes land), glBufferSubData otherwise, and in the model a SubData lands only its first LIMIT bytes, so the buffer
      // keeps an OLDER frame's bytes beyond LIMIT. UI_HOST_GLES2_SIM_IN=FILE starts from such a buffer (written by a run of
      // another screen with UI_HOST_GLES2_SIM_OUT=FILE); UI_HOST_GLES2_SIM_CHUNK=N uploads every N bytes into a fresh
      // buffer (the fix: a flush + glBufferData per chunk). Draws come from the buffer, as the GPU's would.
      struct SimRec { float x, y; ImU32 col; float u, v; };
      struct SimCmd { size_t first, count; SDL_Texture* tex; SDL_Rect clip; };
      static std::vector<SimRec> vbo;
      static bool vbo_loaded = false;
      const size_t limit_recs = size_t(std::max(0LL, std::atoll(sim_l))) / sizeof(SimRec);
      const char* chunk_s = std::getenv("UI_HOST_GLES2_SIM_CHUNK");
      const size_t chunk_recs = chunk_s ? size_t(std::atoll(chunk_s)) / sizeof(SimRec) : 0;
      static_assert(sizeof(SimRec) == 20, "SDL 2.0.18 GLES2 textured vertex");
      if (!vbo_loaded) {
        vbo_loaded = true;
        if (const char* in_f = std::getenv("UI_HOST_GLES2_SIM_IN")) {
          std::ifstream f(in_f, std::ios::binary);
          std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
          vbo.resize(bytes.size() / sizeof(SimRec));
          if (!vbo.empty()) std::memcpy(vbo.data(), bytes.data(), vbo.size() * sizeof(SimRec));
        }
      }
      ImDrawData* dd = ImGui::GetDrawData();
      if (dd->Textures != nullptr)   // the font atlas uploads the backend would do first
        for (ImTextureData* tex : *dd->Textures)
          if (tex->Status != ImTextureStatus_OK) ImGui_ImplSDLRenderer2_UpdateTexture(tex);
      std::vector<SimRec> stream;
      std::vector<SimCmd> cmds;
      for (ImDrawList* l : dd->CmdLists)
        for (ImDrawCmd& c : l->CmdBuffer) {
          if (c.UserCallback != nullptr || c.ElemCount == 0) continue;
          ImVec4 cr = c.ClipRect;
          cr.x = std::max(cr.x, 0.0f); cr.y = std::max(cr.y, 0.0f);
          cr.z = std::min(cr.z, dd->DisplaySize.x); cr.w = std::min(cr.w, dd->DisplaySize.y);
          if (cr.z <= cr.x || cr.w <= cr.y) continue;
          SimCmd sc{stream.size(), c.ElemCount, (SDL_Texture*)c.GetTexID(), SDL_Rect{int(cr.x), int(cr.y), int(cr.z - cr.x), int(cr.w - cr.y)}};
          const ImDrawIdx* ix = l->IdxBuffer.Data + c.IdxOffset;
          for (unsigned i = 0; i < c.ElemCount; ++i) {
            const ImDrawVert& v = l->VtxBuffer[int(c.VtxOffset + ix[i])];
            stream.push_back(SimRec{v.pos.x, v.pos.y, v.col, v.uv.x, v.uv.y});
          }
          cmds.push_back(sc);
        }
      std::vector<SimRec> drawn(stream.size());
      if (chunk_recs > 0) {
        drawn = stream;   // every chunk is uploaded whole into fresh storage (each below LIMIT)
      } else {
        if (stream.size() > vbo.size()) vbo = stream;   // glBufferData: the buffer grows, every byte lands
        else std::memcpy(vbo.data(), stream.data(), std::min(stream.size(), limit_recs) * sizeof(SimRec));   // glBufferSubData, cut at LIMIT
        std::memcpy(drawn.data(), vbo.data(), stream.size() * sizeof(SimRec));
      }
      SDL_RenderSetViewport(renderer, nullptr);
      std::vector<SDL_Vertex> sv;
      for (const SimCmd& sc : cmds) {
        sv.clear();
        for (size_t i = sc.first; i < sc.first + sc.count; ++i) {
          const SimRec& q = drawn[i];
          SDL_Vertex t;
          t.position = SDL_FPoint{q.x, q.y};
          t.color = SDL_Color{Uint8(q.col), Uint8(q.col >> 8), Uint8(q.col >> 16), Uint8(q.col >> 24)};
          t.tex_coord = SDL_FPoint{std::clamp(q.u, 0.0f, 1.0f), std::clamp(q.v, 0.0f, 1.0f)};
          sv.push_back(t);
        }
        SDL_RenderSetClipRect(renderer, &sc.clip);
        SDL_RenderGeometry(renderer, sc.tex, sv.data(), int(sv.size()), nullptr, 0);
      }
      SDL_RenderSetClipRect(renderer, nullptr);
      const char* out_f = std::getenv("UI_HOST_GLES2_SIM_OUT");
      if (out_f != nullptr && !scripted && o.frames > 0 && frame + 1 >= o.frames) {
        std::ofstream f(out_f, std::ios::binary);
        const std::vector<SimRec>& keep = chunk_recs > 0 ? stream : vbo;
        f.write(reinterpret_cast<const char*>(keep.data()), std::streamsize(keep.size() * sizeof(SimRec)));
      }
      if (!o.quiet || std::getenv("UI_HOST_DRAWAUDIT") != nullptr)
        std::printf("[gles2sim] frame %d stream %zu bytes, buffer %zu bytes, limit %zu, chunk %zu\n", frame, stream.size() * sizeof(SimRec),
                    vbo.size() * sizeof(SimRec), limit_recs * sizeof(SimRec), chunk_recs * sizeof(SimRec));
    } else {
      ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
    }
#endif
    const uint64_t t2 = SDL_GetPerformanceCounter();
    build_ms.push_back(double(t1 - t0) * 1000.0 / double(freq));
    submit_ms.push_back(double(t2 - t1) * 1000.0 / double(freq));
#if BLT2_RENDERER_GL
    if (show_ds && o.ds == 2) draw_ds(*presenter, in, fb_w, fb_h);
#else
    if (show_ds && o.ds == 2) draw_ds(renderer, ds_top, ds_bottom, in);
#endif

    if (std::getenv("UI_HOST_NAVDEBUG") != nullptr) {
      ImGuiContext& g = *GImGui;
      std::printf("[nav] f=%d navid=%08x win=%s vis=%d held=%d result=%08x name_id=%08x focus=%s\n", frame, g.NavId, g.NavWindow ? g.NavWindow->Name : "-", int(g.NavCursorVisible), int(held), g.NavMoveResultLocal.ID,
                  ImGuiID(ImHashStr("##field_name", 0, ImGui::FindWindowByName("##board") ? ImGui::FindWindowByName("##board")->ID : 0)), blt2::ui::last_focus_name().c_str());
    }
    ++frame;
    const bool last = !scripted && o.frames > 0 && frame >= o.frames;
    if (last && o.print_ds_rect) {
      const blt2::UiRect& d = in.match.ds_rect;
      if (show_ds) std::printf("[ds_rect] %d %d %d %d\n", d.x, d.y, d.w, d.h);
      else std::printf("[ds_rect] 0 0 0 0\n");
    }
    if ((last || (step < steps.size() && steps[step].kind == PadStep::LayoutNow)) && o.layout_check) {
      // [MUI-1] acceptance (3): every enabled interactive item at least 48 x 48 dp, nothing outside the frame, every label inside the
      // smallest item that holds its centre. Pixels / px_per_pt = design points (= dp on a phone or tablet window).
      const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
      int bad = 0;
      auto report = [&](const char* what, const std::string& name, float a, float b, float c2, float d2) {
        std::fprintf(stderr, "layout-check: %s: %s (%.1f %.1f %.1f %.1f dp) state %s %dx%d\n", what, name.c_str(), a / pxpp, b / pxpp, c2 / pxpp, d2 / pxpp, o.state.c_str(), fb_w, fb_h);
        ++bad;
      };
      // a Sorun card laid over Ana ekran / Parti / Kontroller: the board's own texts lie under it (drawn, but unreachable and covered)
      bool modal_under = in.problem && (in.state == AppState::Home || in.state == AppState::Party || in.state == AppState::Controls);
      for (const blt2::ui::ItemRec& it : blt2::ui::frame_items())   // the quit / leave cards lie over their board the same way
        if (it.enabled && (it.name == "quit" || it.name == "yes" || it.name == "no" || it.name == "m_resume")) modal_under = true;
      if (in.join_code.open) modal_under = true;   // [3.5 SEC-8] the code card lies over its board the same way
      for (const blt2::ui::ItemRec& it : blt2::ui::frame_items())
        if (it.enabled && it.name == "kick") modal_under = true;   // ... and the kick question over the room
      const auto& items = blt2::ui::frame_items();
      for (const blt2::ui::ItemRec& it : items) {
        if (!it.enabled) continue;
        const float w = it.x1 - it.x0, h = it.y1 - it.y0;
        if (w < 47.5f * pxpp || h < 47.5f * pxpp) report("target under 48 dp", it.name, it.x0, it.y0, it.x1, it.y1);
        if (it.x0 < -0.5f || it.x1 > float(fb_w) + 0.5f) report("outside the frame", it.name, it.x0, it.y0, it.x1, it.y1);
        if (!it.scrolled && (it.y0 < -0.5f || it.y1 > float(fb_h) + 0.5f)) report("outside the frame", it.name, it.x0, it.y0, it.x1, it.y1);
      }
      for (const blt2::ui::TextRec& t : blt2::ui::frame_texts()) {
        const float x0 = t.cx - t.w / 2, x1 = t.cx + t.w / 2;
        if (t.cy < 0 || t.cy > float(fb_h)) continue;   // scrolled out of view
        if (t.scrolled) continue;                        // inside a scroll area: clipped by it, not by the frame
        if (x0 < -1.0f || x1 > float(fb_w) + 1.0f) report("text outside the frame", t.s, x0, t.cy, x1, t.cy);
        const blt2::ui::ItemRec* in_item = nullptr;
        for (const blt2::ui::ItemRec& it : items) {
          if (!it.enabled || t.cx < it.x0 || t.cx > it.x1 || t.cy < it.y0 || t.cy > it.y1) continue;
          if (in_item == nullptr || (it.x1 - it.x0) * (it.y1 - it.y0) < (in_item->x1 - in_item->x0) * (in_item->y1 - in_item->y0)) in_item = &it;
        }
        if (!modal_under && in_item != nullptr && (x0 < in_item->x0 - 1.0f || x1 > in_item->x1 + 1.0f)) report("label wider than its item", t.s + " in " + in_item->name, x0, t.cy, x1, t.cy);
      }
      if (bad > 0) failed = true;
      else std::printf("[layout-check] ok %zu items %zu texts\n", items.size(), blt2::ui::frame_texts().size());
    }
    if (last && o.cut_report) {
      // [3.6 J-CILA-UI] one line per cut text: "[cut] fit<TAB>full text<TAB>shown text" / "[cut] clip<TAB>text" (a text cut by a panel's
      // or window's clip rect; texts inside a scroll area are skipped: the area scrolls them). Information only: the exit code is unchanged.
      // a fit() result that is never drawn (a width measured for a layout choice) is no cut the player sees
      for (const blt2::ui::CutRec& k : blt2::ui::frame_cuts()) {
        bool drawn = false;
        for (const blt2::ui::TextRec& t : blt2::ui::frame_texts()) drawn = drawn || t.s == k.shown;
        if (drawn) std::printf("[cut] fit\t%s\t%s\n", k.s.c_str(), k.shown.c_str());
      }
      for (const blt2::ui::TextRec& t : blt2::ui::frame_texts())
        if (t.clipped && !t.scrolled) std::printf("[cut] clip\t%s\n", t.s.c_str());
    }
    if (last && o.label_check) {
      // [3.5 SURUM-YAZI] the version label ("3.5 (1234)": identity.version, identity.build or the compiled number) of the Ana ekran: drawn
      // text (no item, no focus), inside the frame, in the bottom right corner (right of the middle, in the bottom 40 dp), and touching
      // no item and no other text (an approximate 16 dp tall box for the others: the records keep the centre and the width only)
      const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
      const std::string want = blt2::ui::build_label(in.identity.version, in.identity.build.empty() ? blt2::ui::build_stamp_number() : in.identity.build);
      int bad = 0;
      auto report = [&](const std::string& what) {
        std::fprintf(stderr, "label-check: %s: state %s %dx%d\n", what.c_str(), o.state.c_str(), fb_w, fb_h);
        ++bad;
      };
      const blt2::ui::TextRec* lab = nullptr;
      for (const blt2::ui::TextRec& t : blt2::ui::frame_texts())
        if (t.s == want) lab = &t;   // the last record is the top one (the shadow is drawn first)
      bool hidden = false;
      if (want.empty()) report("nothing to show (no version, no build)");
      else if (lab == nullptr) {
        // not drawn: allowed only when the board's own items run into the bottom strip (a window too short for it: the cards are cut off
        // by the window anyway); check_build_label.sh accepts that on its list of small sizes only
        for (const blt2::ui::ItemRec& it : blt2::ui::frame_items())
          if (!it.scrolled && it.y1 > float(fb_h) - 30.0f * pxpp) hidden = true;
        if (float(fb_w) < 700.0f * pxpp && !in.platform.mobile()) hidden = true;   // a desktop window under 700 dp wide
        if (!hidden) report("label '" + want + "' not drawn");
      }
      else {
        const float lx0 = lab->cx - lab->w / 2, lx1 = lab->cx + lab->w / 2, ly0 = lab->cy - 8.0f * pxpp, ly1 = lab->cy + 8.0f * pxpp;
        if (lx0 < 0 || lx1 > float(fb_w) || ly0 < 0 || ly1 > float(fb_h)) report("label outside the frame");
        if (lx1 < float(fb_w) * 0.5f || lab->cy < float(fb_h) - 40.0f * pxpp) report("label not in the bottom right corner");
        if (fb_w - lx1 < 8.0f * pxpp || fb_h - ly1 < 3.0f * pxpp) report("label closer than 8 / 3 dp to the right / bottom edge");
        for (const blt2::ui::ItemRec& it : blt2::ui::frame_items())
          if (in.problem || it.scrolled || (it.x1 <= lx0 || it.x0 >= lx1 || it.y1 <= ly0 || it.y0 >= ly1)) continue;
          else report("label overlaps item " + it.name);
        for (const blt2::ui::TextRec& t : blt2::ui::frame_texts()) {
          if (&t == lab || t.s == want || in.problem) continue;   // itself and its shadow; a Sorun card lies over the board (drawn after the label)
          const float x0 = t.cx - t.w / 2, x1 = t.cx + t.w / 2, y0 = t.cy - 8.0f * pxpp, y1 = t.cy + 8.0f * pxpp;
          if (x1 > lx0 && x0 < lx1 && y1 > ly0 && y0 < ly1) report("label overlaps the text '" + t.s + "'");
        }
      }
      if (bad > 0) failed = true;
      else std::printf(hidden ? "[label-check] hidden '%s' (the board reaches the bottom strip)\n" : "[label-check] ok '%s'\n", want.c_str());
    }
    if (last && o.touch_check) {
      const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
      int bad = 0;
      auto report = [&](const char* what, const std::string& name, float a, float b, float c2, float d2) {
        std::fprintf(stderr, "touch-check: %s: %s (%.1f %.1f %.1f %.1f dp) state %s %dx%d\n", what, name.c_str(), a / pxpp, b / pxpp, c2 / pxpp, d2 / pxpp, o.state.c_str(), fb_w, fb_h);
        ++bad;
      };
      bool modal_under = in.problem.has_value();
      const auto& items = blt2::ui::frame_items();
      for (const blt2::ui::ItemRec& it : items)   // the quit / leave / resume cards cover the controller
        if (it.enabled && (it.name == "quit" || it.name == "yes" || it.name == "no" || it.name == "m_resume")) modal_under = true;
      // [MUI-1B] --touch-check: in a mobile match (not a replay: its bar takes the controller's area; not under a modal card: the
      // menu / leave card covers the controller) no item and no text may touch a touch rectangle (touch, touch_left, touch_right of
      // ui_match_geom): they hold the stick and the buttons and nothing else. Texts are measured as their width x one em line.
      if (o.touch_check && in.platform.mobile() && in.state == AppState::Match &&
          in.match.kind != blt2::MatchKind::Replay && !modal_under) {
        const blt2::UiMobileGeom g = blt2::ui_match_geom(in);
        const blt2::UiMobileGeomRect* tr[3] = {&g.touch, &g.touch_left, &g.touch_right};
        auto hits = [&](float x0, float y0, float x1, float y1) {
          for (const blt2::UiMobileGeomRect* r : tr)
            if (r->w > 0 && r->h > 0 && x0 < float(r->x + r->w) && float(r->x) < x1 && y0 < float(r->y + r->h) && float(r->y) < y1) return true;
          return false;
        };
        for (const blt2::ui::ItemRec& it : items)
          if (hits(it.x0, it.y0, it.x1, it.y1)) report("item inside a touch rectangle", it.name, it.x0, it.y0, it.x1, it.y1);
        // [MUI-2] the controller's own letters (L, R, Y on the small buttons) are the controller, not other content
        const blt2::TouchLayout tl = blt2::touch_layout(g, in.voice.available);
        auto is_controller_letter = [&](const blt2::ui::TextRec& t) {
          if (t.s != "L" && t.s != "R" && t.s != "Y") return false;
          for (const blt2::TouchDisc& d : tl.btn)
            if (d.shown && std::hypot(t.cx - d.cx, t.cy - d.cy) <= d.r) return true;
          return false;
        };
        for (const blt2::ui::TextRec& t : blt2::ui::frame_texts())
          if (!t.scrolled && !is_controller_letter(t) && hits(t.cx - t.w / 2, t.cy - 0.5f * 12.0f * pxpp, t.cx + t.w / 2, t.cy + 0.5f * 12.0f * pxpp))
            report("text inside a touch rectangle", t.s, t.cx - t.w / 2, t.cy, t.cx + t.w / 2, t.cy);
        // [MUI-2] the controller itself: every disc inside its rectangle, no two discs touching, every hit zone >= 48 dp across,
        // the highest button of a landscape right band clear of the notice cards' column (they stack from y = 64 pt)
        if (tl.any && !blt2::ui_pad_plays_p1(in)) {
          auto inside = [&](const blt2::TouchDisc& d) {
            for (int i = 0; i < tl.n_area; ++i) {
              const blt2::UiMobileGeomRect& a = tl.area[i];
              if (d.cx - d.r >= float(a.x) - 0.5f && d.cx + d.r <= float(a.x + a.w) + 0.5f && d.cy - d.r >= float(a.y) - 0.5f && d.cy + d.r <= float(a.y + a.h) + 0.5f) return true;
            }
            return false;
          };
          std::vector<std::pair<std::string, blt2::TouchDisc>> ds;
          ds.push_back({"stick", tl.stick});
          static const char* kNames[] = {"bomb", "stop", "talk", "Y", "R", "L"};
          for (size_t i = 0; i < size_t(blt2::TouchBtn::Count); ++i)
            if (tl.btn[i].shown) {
              ds.push_back({kNames[i], tl.btn[i]});
              if (2 * tl.hit_r[i] < 47.5f * pxpp) report("controller hit zone under 48 dp", kNames[i], tl.btn[i].cx, tl.btn[i].cy, tl.hit_r[i], 0);
            }
          for (size_t i = 0; i < ds.size(); ++i) {
            const blt2::TouchDisc& d = ds[i].second;
            if (!inside(d)) report("controller disc outside its rectangle", ds[i].first, d.cx - d.r, d.cy - d.r, d.cx + d.r, d.cy + d.r);
            for (size_t j = i + 1; j < ds.size(); ++j) {
              const blt2::TouchDisc& e2 = ds[j].second;
              if (std::hypot(d.cx - e2.cx, d.cy - e2.cy) < d.r + e2.r) report("controller discs overlap", ds[i].first + "/" + ds[j].first, d.cx, d.cy, e2.cx, e2.cy);
            }
          }
          if (g.strip_right.h > 0) {   // phone landscape: the notice cards stack from y = 64 pt in the right band, about 120 pt tall
            float top = 1e9f;
            for (size_t i = 0; i < size_t(blt2::TouchBtn::Count); ++i)
              if (tl.btn[i].shown) top = std::min(top, tl.btn[i].cy - tl.btn[i].r);
            if (top < (64.0f + 120.0f) * pxpp) report("controller button under the notice cards' column (y < 184 pt)", "top", 0, top, 0, top);
          }
        }
      }
      if (bad > 0) failed = true;
      else std::printf("[touch-check] ok %zu items %zu texts%s\n", items.size(), blt2::ui::frame_texts().size(), modal_under ? " (modal card: skipped)" : "");
    }
    if (last && o.expect_mic_mark >= 0) {
      // [v3-voice2] RV2-P1 / RV2-P6: the open-microphone mark of this frame
      const blt2::ui::OpenMicMarkInfo mk = blt2::ui::last_open_mic_mark();
      std::printf("[mic_mark] %d %.0f %.0f %.0f %.0f\n", mk.kind, mk.x0, mk.y0, mk.x1, mk.y1);
      std::string why;
      if (o.expect_mic_mark == 0 && mk.kind != 0) why = "shown, expected none";
      if (o.expect_mic_mark == 1) {
        if (mk.kind == 0) {
          why = "not shown";
        } else if (mk.x0 < 0 || mk.y0 < 0 || mk.x1 > float(fb_w) || mk.y1 > float(fb_h) || mk.x1 - mk.x0 < 40 || mk.y1 - mk.y0 < 20) {
          why = "outside the window or too small";
        } else if (show_ds) {
          // off the DS picture whenever the band left of it is wide enough for the narrow chip (64 pt + margins)
          blt2::UiRect d = in.match.ds_rect;
          if (d.w <= 0 || d.h <= 0) d = blt2::default_ds_rect(fb_w, fb_h);
          const bool overlap = mk.x1 > float(d.x) && mk.x0 < float(d.x + d.w) && mk.y1 > float(d.y) && mk.y0 < float(d.y + d.h);
          const float room = float(d.x) / blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;   // design points
          if (overlap && room >= 84.0f) why = "over the DS picture although the band beside it has room";
        }
      }
      if (!why.empty()) {
        std::fprintf(stderr, "ui_host: --expect-mic-mark %s: %s (state %s, %dx%d)\n", o.expect_mic_mark ? "yes" : "no", why.c_str(),
                     o.state.c_str(), fb_w, fb_h);
        failed = true;
      }
    }
#if BLT2_RENDERER_GL
    if (last && !o.shot.empty()) {
      if (save_png(fb_w, fb_h, o.shot)) std::printf("[shot] %s %dx%d\n", o.shot.c_str(), fb_w, fb_h);
      else std::fprintf(stderr, "ui_host: screenshot failed (glReadPixels)\n");
    }
    // a pad script "shot" step that runs this iteration (below) saves this frame, so read it before the swap
    if (scripted && frame > 2 && step < steps.size() && steps[step].kind == PadStep::Shot &&
        save_png(fb_w, fb_h, steps[step].arg))
      pre_shot = steps[step].arg;
    SDL_GL_SwapWindow(window);
#else
    if (last && !o.shot.empty()) {
      if (save_png(renderer, fb_w, fb_h, o.shot)) std::printf("[shot] %s %dx%d\n", o.shot.c_str(), fb_w, fb_h);
      else std::fprintf(stderr, "ui_host: screenshot failed: %s\n", SDL_GetError());
    }
    if (o.shot_at >= 0 && frame == o.shot_at) {   // [SONAN-DAR]
      if (save_png(renderer, fb_w, fb_h, o.shot_at_file)) std::printf("[shot] %s %dx%d\n", o.shot_at_file.c_str(), fb_w, fb_h);
    }
    SDL_RenderPresent(renderer);
#endif

    for (const UiAction& a : actions) {
      if (!o.quiet) {
        std::printf("[action] %s text='%s' text2='%s' index=%d value=%d\n", blt2::to_string(a.kind),
                    a.kind == blt2::UiActionKind::OwnKeySave ? "***" : a.text.c_str(), a.text2.c_str(), a.index,   // [3.7 Z-ANAHTAR] a key is never printed
                    a.value);
      }
      app.apply(a);
      step_actions.push_back(a);
      if (!o.focus_map.empty()) {
        std::string an = blt2::to_string(a.kind);
        if (a.value != 0) an += "=" + std::to_string(a.value);
        walk_actions.push_back(an);
      }
      if (a.kind == UiActionKind::Quit && !scripted) done = true;   // a pad script checks it with expect_action quit
    }

    if (scripted && frame > 2) {  // two frames for the first layout, then one step after the other
      if (step >= steps.size()) {
        done = true;
      } else {
        PadStep& st = steps[step];
        ++step_frame;
        bool advance = false;
        switch (st.kind) {
          case PadStep::Press: advance = step_frame >= 4 * st.count; break;  // down, up, two frames to settle, per press
          case PadStep::Wait: advance = step_frame >= st.count; break;
          case PadStep::Hold:
          case PadStep::Stick: advance = step_frame >= st.count + 2; break;   // the release frame, one to settle
          case PadStep::Tap: advance = step_frame >= 6; break;
          case PadStep::RealIn: advance = step_frame >= 9; break;   // [REV-DAR-A] down on frame 1, up on frame 4, two to settle
          case PadStep::ExpectStylus:
          case PadStep::ExpectApress: {
            int& got = st.kind == PadStep::ExpectStylus ? real.stylus : real.a_press;
            if (got != st.count) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected %d %s, got %d\n", st.line, st.count,
                           st.kind == PadStep::ExpectStylus ? "DS stylus presses" : "A presses", got);
              failed = true;
              done = true;
            }
            got = 0;
            advance = true;
            break;
          }
          case PadStep::ExpectShield: {
            const blt2::ui::SonanInputShield sh = blt2::ui::sonan_input_shield();
            const int got = sh.n;
            std::printf("[shield] %d", sh.n);
            for (int i = 0; i < sh.n; ++i) std::printf(" (%d,%d,%d,%d)", sh.r[i][0], sh.r[i][1], sh.r[i][2], sh.r[i][3]);
            std::printf("\n");
            if (got != st.count) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected %d shield rectangles, got %d\n", st.line, st.count, got);
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::Drag: advance = step_frame >= 14; break;
          case PadStep::VBtn: advance = step_frame >= st.count + 3; break;
          case PadStep::VAxis: advance = step_frame >= st.count + 3; break;
          case PadStep::SdlText:
          case PadStep::SdlEdit: advance = step_frame >= 3; break;   // [AND-KB] the event went in on the step's first frame
          case PadStep::Wheel: advance = step_frame >= 5; break;
          case PadStep::Ds: advance = step_frame >= st.count + 2; break;   // the release frame, one to settle
          case PadStep::DsHold:
            ds_hold[size_t(std::clamp(st.player, 0, blt2::kMaxPlayers - 1))] = st.ds_mask;
            advance = true;
            break;
          case PadStep::GuestType:
            ++current.guest_entry.type_serial;
            advance = true;
            break;
          case PadStep::Clock:
            clock_offset += st.seconds;
            advance = true;
            break;
          case PadStep::Type: advance = step_frame >= 3; break;   // [CILA2-UI] the characters went in on the step's first frame
          case PadStep::SetFilter: {   // [3.6 B-DOKU-STANDART]
            blt2::DisplayFilter f = blt2::DisplayFilter::Standard;
            if (!blt2::display_filter_from_string(st.arg, &f)) {
              std::fprintf(stderr, "pad script line %d: display_filter: unknown filter '%s'\n", st.line, st.arg.c_str());
              std::exit(2);
            }
            current.display.chosen = f;
            advance = true;
            break;
          }
          case PadStep::SrvFrom: {   // [3.7 P-CILA2 H-429]
            blt2::UiFrameInput other;
            std::string serr;
            if (!load_state(o, st.arg, other, &serr)) {
              std::fprintf(stderr, "pad script line %d: srv_from: %s\n", st.line, serr.c_str());
              std::exit(2);
            }
            current.replay.list.server = other.replay.list.server;
            advance = true;
            break;
          }
          case PadStep::RosterDrop: {   // [CILA2-UI] NS-6
            const size_t seat = size_t(std::clamp(st.player, 0, blt2::kMaxPlayers - 1));
            current.match.roster[seat] = blt2::UiMember();
            current.room.members[seat] = blt2::UiMember();
            advance = true;
            break;
          }
          case PadStep::RamKindSet: {   // [ANAHTAR-KARNE] KARNE-CPU: the RAM kind byte of a seat flips
            const size_t seat = size_t(std::clamp(st.player, 0, blt2::kMaxPlayers - 1));
            current.match.ram.slot[seat].valid = true;
            current.match.ram.slot[seat].kind = st.arg == "cpu" ? blt2::RamKind::Cpu : st.arg == "human" ? blt2::RamKind::Human : blt2::RamKind::Unknown;
            advance = true;
            break;
          }
          case PadStep::KeyHolders:   // [ANAHTAR-KARNE] ANAHTAR-HUD: who carries the key now
            current.match.karne.key_holders = uint8_t(st.count);
            advance = true;
            break;
          case PadStep::KarneShow:   // [ANAHTAR-KARNE] The Result of the tracked game comes up / goes
            current.match.karne.show = st.arg != "off";
            advance = true;
            break;
          case PadStep::ExpectFit: {   // [3.5 PS4-ARAYUZ] nothing a player could press or read lies outside the window
            const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
            const std::vector<blt2::ui::ItemRec>& its = blt2::ui::frame_items();
            int bad = 0;
            auto report = [&](const char* what, const std::string& name, float x0, float y0, float x1, float y1) {
              std::fprintf(stderr, "ui_host: pad script line %d: expect_fit: %s: %s (%.1f %.1f %.1f %.1f dp) state %s %dx%d\n", st.line, what, name.c_str(),
                           x0 / pxpp, y0 / pxpp, x1 / pxpp, y1 / pxpp, o.state.c_str(), fb_w, fb_h);
              ++bad;
            };
            if (its.empty()) report("no item drawn", "-", 0, 0, 0, 0);
            for (const blt2::ui::ItemRec& r : its) {
              if (r.scrolled) continue;   // inside a scrolling list: only the focused row is held to account (expect_focus_visible)
              if (r.x0 < -0.5f || r.y0 < -0.5f || r.x1 > float(fb_w) + 0.5f || r.y1 > float(fb_h) + 0.5f) report("item outside the window", r.name, r.x0, r.y0, r.x1, r.y1);
            }
            for (const blt2::ui::TextRec& t : blt2::ui::frame_texts()) {
              if (t.scrolled) continue;
              const float x0 = t.cx - t.w / 2, x1 = t.cx + t.w / 2;
              if (x0 < -1.0f || x1 > float(fb_w) + 1.0f || t.cy - 8.0f * pxpp < -1.0f || t.cy + 8.0f * pxpp > float(fb_h) + 1.0f) report("text outside the window", t.s, x0, t.cy, x1, t.cy);
            }
            if (bad > 0) {
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectApart: {   // [3.6 A-ODA-EKRAN] H-001 / H-208: no two drawn texts overlap (a text is 14 dp high; adjacent lines may touch)
            const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
            const std::vector<blt2::ui::TextRec>& tx = blt2::ui::frame_texts();
            int bad = 0;
            // [T-CILA3] a blank text (the Tekrarlar header's " " between its two lines) has no letters to cover
            const auto blank = [](const std::string& s) { return s.find_first_not_of(" ") == std::string::npos; };
            for (size_t a = 0; a < tx.size(); ++a) {
              if (tx[a].scrolled || blank(tx[a].s)) continue;
              for (size_t b = a + 1; b < tx.size(); ++b) {
                if (tx[b].scrolled || blank(tx[b].s)) continue;
                if (tx[a].s == tx[b].s) continue;   // the same text drawn again (an outline / a shadow is several offset copies)
                const float ox = std::min(tx[a].cx + tx[a].w / 2, tx[b].cx + tx[b].w / 2) - std::max(tx[a].cx - tx[a].w / 2, tx[b].cx - tx[b].w / 2);
                const float oy = 14.0f * pxpp - std::fabs(tx[a].cy - tx[b].cy);
                if (ox > 1.0f * pxpp && oy > 3.0f * pxpp) {
                  std::fprintf(stderr, "ui_host: pad script line %d: expect_apart: \"%s\" (%.0f,%.0f w %.0f) lies on \"%s\" (%.0f,%.0f w %.0f) (state %s %dx%d)\n", st.line, tx[a].s.c_str(), tx[a].cx / pxpp, tx[a].cy / pxpp, tx[a].w / pxpp, tx[b].s.c_str(), tx[b].cx / pxpp, tx[b].cy / pxpp, tx[b].w / pxpp, o.state.c_str(), fb_w, fb_h);
                  ++bad;
                }
              }
            }
            if (bad > 0) {
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectClear: {   // [3.5 DONUS-DUGME] the red "Oyuna dön" stands in its own place: nothing else lies under it
            const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
            const blt2::ui::ItemRec* me = nullptr;
            const std::string want = st.arg;
            for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
              if (r.name == want) me = &r;
            auto fail_clear = [&](const char* what, const std::string& other) {
              std::fprintf(stderr, "ui_host: pad script line %d: expect_clear %s: %s %s (state %s %dx%d)\n", st.line, st.arg.c_str(), what, other.c_str(), o.state.c_str(), fb_w, fb_h);
              failed = true;
              done = true;
            };
            if (me == nullptr || !me->enabled) {
              fail_clear("item not drawn or not enabled", "");
              advance = true;
              break;
            }
            std::fprintf(stderr, "ui_host: expect_clear %s: %.1f %.1f %.1f %.1f dp (state %s %dx%d)\n", st.arg.c_str(), me->x0 / pxpp, me->y0 / pxpp, me->x1 / pxpp, me->y1 / pxpp, o.state.c_str(), fb_w, fb_h);
            if (me->x0 < -0.5f || me->y0 < -0.5f || me->x1 > float(fb_w) + 0.5f || me->y1 > float(fb_h) + 0.5f) fail_clear("outside the window", "");
            for (const blt2::ui::ItemRec& r : blt2::ui::frame_items()) {
              if (&r == me || r.scrolled) continue;
              if (r.x0 < me->x1 - 1.0f && r.x1 > me->x0 + 1.0f && r.y0 < me->y1 - 1.0f && r.y1 > me->y0 + 1.0f) fail_clear("another item crosses it:", r.name);
            }
            const bool items_only = st.arg2 == "items";   // "expect_clear NAME items": texts may lie under it (a phone's bottom strip)
            for (const blt2::ui::TextRec& t : blt2::ui::frame_texts()) {
              if (items_only) break;
              const float tx0 = t.cx - t.w / 2, tx1 = t.cx + t.w / 2, ty0 = t.cy - 8.0f * pxpp, ty1 = t.cy + 8.0f * pxpp;
              const bool inside = tx0 >= me->x0 - 1.0f && tx1 <= me->x1 + 1.0f && ty0 >= me->y0 - 1.0f && ty1 <= me->y1 + 1.0f;
              const bool cross = tx0 < me->x1 - 1.0f && tx1 > me->x0 + 1.0f && ty0 < me->y1 - 1.0f && ty1 > me->y0 + 1.0f;
              if (cross && !inside) fail_clear("a text crosses it:", t.s);
            }
            advance = true;
            break;
          }
          case PadStep::LayoutNow:   // [3.7 P-VIDEO1] checked above
            if (failed) done = true;
            advance = true;
            break;
          case PadStep::ExpectDsFree: {   // [3.7 T-BAHIS-DIK] every card carries a text, so items and texts find it
            const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
            const blt2::UiRect& d = in.match.ds_rect;
            const float dx0 = float(d.x) + 0.5f * pxpp, dy0 = float(d.y) + 0.5f * pxpp, dx1 = float(d.x + d.w) - 0.5f * pxpp, dy1 = float(d.y + d.h) - 0.5f * pxpp;
            auto on_ds = [&](const std::string& what, float x0, float y0, float x1, float y1) {
              if (x0 >= dx1 || x1 <= dx0 || y0 >= dy1 || y1 <= dy0) return;
              std::fprintf(stderr, "ui_host: pad script line %d: expect_ds_free: %s lies on the picture (%.1f %.1f %.1f %.1f dp) state %s %dx%d\n", st.line, what.c_str(),
                           x0 / pxpp, y0 / pxpp, x1 / pxpp, y1 / pxpp, o.state.c_str(), fb_w, fb_h);
              failed = true;
              done = true;
            };
            for (const blt2::ui::ItemRec& r : blt2::ui::frame_items()) on_ds("item " + r.name, r.x0, r.y0, r.x1, r.y1);
            for (const blt2::ui::TextRec& t : blt2::ui::frame_texts()) on_ds("text '" + t.s + "'", t.cx - t.w / 2, t.cy - 8 * pxpp, t.cx + t.w / 2, t.cy + 8 * pxpp);
            advance = true;
            break;
          }
          case PadStep::ExpectFocusVisible: {   // [3.5 PS4-ARAYUZ]
            const float pxpp = blt2::ui::frame_for(fb_w, fb_h, in.window.dpi_scale).px;
            const unsigned nav = GImGui != nullptr ? unsigned(GImGui->NavId) : 0u;
            const blt2::ui::ItemRec* cur = nullptr;
            for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
              if (r.id == nav && cur == nullptr) cur = &r;
            bool ok = cur != nullptr;
            if (cur != nullptr) {
              ok = cur->x0 >= -0.5f && cur->y0 >= -0.5f && cur->x1 <= float(fb_w) + 0.5f && cur->y1 <= float(fb_h) + 0.5f;
              if (cur->scrolled) ok = ok && cur->y0 >= cur->cy0 - 0.5f && cur->y1 <= cur->cy1 + 0.5f && cur->x0 >= cur->cx0 - 0.5f && cur->x1 <= cur->cx1 + 0.5f;
            }
            if (!ok) {
              std::fprintf(stderr, "ui_host: pad script line %d: expect_focus_visible: %s (%.1f %.1f %.1f %.1f dp, list shows %.1f..%.1f) state %s %dx%d\n", st.line,
                           cur == nullptr ? "no focused item" : "the focused item is not wholly visible", cur ? cur->x0 / pxpp : 0, cur ? cur->y0 / pxpp : 0, cur ? cur->x1 / pxpp : 0,
                           cur ? cur->y1 / pxpp : 0, cur ? cur->cy0 / pxpp : 0, cur ? cur->cy1 / pxpp : 0, o.state.c_str(), fb_w, fb_h);
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectDrawnText: {   // [3.5 SURUM-BILDIRIM] a text drawn in the last frame contains the text (or, negated, none does)
            bool seen = false;
            float widest = 0;
            for (const blt2::ui::TextRec& t : blt2::ui::frame_texts())
              if (t.s.find(st.text) != std::string::npos) seen = true, widest = std::max(widest, t.w / blt2::ui::frame_for(fb_w, fb_h, current.window.dpi_scale).px);
            if (st.count == -2)
              for (const blt2::ui::ItemRec& it : blt2::ui::frame_items())
                for (const blt2::ui::TextRec& t : blt2::ui::frame_texts())
                  if (it.name == st.arg && t.s.find(st.text) != std::string::npos && t.cx + t.w / 2 > it.x0 && t.cx - t.w / 2 < it.x1 && t.cy > it.y0 && t.cy < it.y1) {
                    std::fprintf(stderr, "ui_host: pad script line %d: \"%s\" lies on %s\n", st.line, st.text.c_str(), st.arg.c_str());
                    failed = true;
                    done = true;
                  }
            if (st.count == -1 && seen && widest > st.mag) {
              std::fprintf(stderr, "ui_host: pad script line %d: \"%s\" is %.1f points wide (at most %.1f)\n", st.line, st.text.c_str(), widest, st.mag);
              failed = true;
              done = true;
            }
            if (seen == st.negate) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected %s drawn text \"%s\"\n", st.line, st.negate ? "no" : "a", st.text.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectBahisText: {   // [BAHIS3] a bet text drawn in the last frame contains the text (or, negated, none does)
            if (blt2::ui::bahis_text_drawn(st.text) == st.negate) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected %s bet text \"%s\"\n", st.line, st.negate ? "no" : "a", st.text.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectPickCursor: {   // [BAHIS2] the direct pick's cursor of a local player: a seat or "none"
            const int want = st.arg == "none" ? -1 : std::atoi(st.arg.c_str());
            const int got = blt2::ui::bahis_pad_cursor(st.player);
            if (got != want) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected the pick cursor of player %d on %s, got %d\n", st.line, st.player, st.arg.c_str(), got);
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::RoundNext:  // [KUCUK-2] a new round of the same game
            current.match.karne.round_key = uint16_t(current.match.karne.round_key + 1);
            current.match.karne.round_open = true;
            advance = true;
            break;
          case PadStep::Device:  // [KUCUK-2]
            script_device = st.arg == "keyboard" ? blt2::InputDevice::Keyboard : st.arg == "mouse" ? blt2::InputDevice::Mouse
                          : st.arg == "touch" ? blt2::InputDevice::Touch : blt2::InputDevice::Pad;
            advance = true;
            break;
          case PadStep::SonanHide:  // [3.6 D-SAHIP-CEVAP DAR-2] R3 / the key (the host takes it; here the pulse is the host's)
            sonan_hide_pulse = true;
            advance = true;
            break;
          case PadStep::Matris:  // [KUCUK-2] L3 / the key (the host takes it; here the pulse is the host's)
            matris_pulse = true;
            advance = true;
            break;
          case PadStep::MinusHold:  // SW-A2: 0.6 s at 60 Hz, then the Switch host's one-frame quit chord
            if (step_frame >= 36) {
              quit_chord_pulse = true;
              advance = true;
            }
            break;
          case PadStep::SelectHold:  // 0.6 s at 60 Hz: the ring fills, then the host opens the menu
            current.input.menu_chord_progress = float(step_frame) / 36.0f;
            if (step_frame >= 36) {
              current.input.menu_chord_progress = 0;
              app.apply(blt2::make_action(UiActionKind::MenuOpen));
              advance = true;
            }
            break;
          case PadStep::Seek: {   // [DPAD-0] press the d-pad towards the named item (needs --focus-map's item registry); at most 90 presses
            const std::vector<blt2::ui::ItemRec>& its = blt2::ui::frame_items();
            const unsigned nav = GImGui != nullptr ? unsigned(GImGui->NavId) : 0u;
            const blt2::ui::ItemRec* tgt = nullptr;
            const blt2::ui::ItemRec* cur = nullptr;
            for (const blt2::ui::ItemRec& r : its) {
              if (r.name == st.arg && tgt == nullptr) tgt = &r;
              if (r.id == nav && cur == nullptr) cur = &r;
            }
            static unsigned last_nav = 0;
            static int cand = 0;
            const int tries = st.count;
            PadStep self = st;
            if (tgt != nullptr && cur != nullptr && cur->id == tgt->id) {
              std::printf("[seek] %s ok after %d presses\n", st.arg.c_str(), tries);
            } else if (tgt == nullptr || tries >= 90) {
              std::printf("[seek] %s FAILED (%s)\n", st.arg.c_str(), tgt == nullptr ? "no such item" : "press budget");
            } else {
              if (tries == 0 || nav != last_nav) cand = 0; else ++cand;   // the last press did not move the focus: the next direction
              last_nav = nav;
              const float fx = cur != nullptr ? (cur->x0 + cur->x1) * 0.5f : 0.0f, fy = cur != nullptr ? (cur->y0 + cur->y1) * 0.5f : 0.0f;
              const float dx = (tgt->x0 + tgt->x1) * 0.5f - fx, dy = (tgt->y0 + tgt->y1) * 0.5f - fy;
              const ImGuiKey vert = dy > 0 ? ImGuiKey_GamepadDpadDown : ImGuiKey_GamepadDpadUp, horz = dx > 0 ? ImGuiKey_GamepadDpadRight : ImGuiKey_GamepadDpadLeft;
              const ImGuiKey vopp = dy > 0 ? ImGuiKey_GamepadDpadUp : ImGuiKey_GamepadDpadDown, hopp = dx > 0 ? ImGuiKey_GamepadDpadLeft : ImGuiKey_GamepadDpadRight;
              const bool v_first = cur == nullptr || std::fabs(dy) >= std::fabs(dx);
              const ImGuiKey order[4] = {v_first ? vert : horz, v_first ? horz : vert, v_first ? vopp : hopp, v_first ? hopp : vopp};
              PadStep pr;
              pr.kind = PadStep::Press, pr.key = order[cand % 4];
              self.count = tries + 1;
              steps.insert(steps.begin() + std::ptrdiff_t(step) + 1, self);   // Press, then Seek again
              steps.insert(steps.begin() + std::ptrdiff_t(step) + 1, pr);
            }
            advance = true;
            break;
          }
          case PadStep::RetMark:   // [DPAD-1] remember the focus before a key / opposite-key pair
            ret_before = GImGui != nullptr ? unsigned(GImGui->NavId) : 0u;
            ret_dir = st.arg;
            advance = true;
            break;
          case PadStep::RetMove: {
            ret_mid = GImGui != nullptr ? unsigned(GImGui->NavId) : 0u;
            ++ret_probes;
            if (ret_mid == ret_before) steps.erase(steps.begin() + std::ptrdiff_t(step) + 1, steps.begin() + std::ptrdiff_t(step) + 3);   // the key stayed: no way back to check
            advance = true;
            break;
          }
          case PadStep::RetCheck: {
            const unsigned now = GImGui != nullptr ? unsigned(GImGui->NavId) : 0u;
            bool known = false;   // a focus that is no item of ours (a screen that starts without one) has nothing to come back to
            for (const blt2::ui::ItemRec& r : blt2::ui::frame_items()) known = known || r.id == ret_before;
            if (now != ret_before && known) {
              ++ret_fails;
              auto nm = [&](unsigned id) {
                for (const blt2::ui::ItemRec& r : blt2::ui::frame_items()) if (r.id == id) return r.name;
                return std::string("?");
              };
              std::printf("[nav-return] FAIL %s: %s -> %s, the opposite key -> %s\n", o.state.c_str(), (nm(ret_before) + " " + ret_dir).c_str(), nm(ret_mid).c_str(), nm(now).c_str());
            }
            advance = true;
            break;
          }
          case PadStep::WalkOverlay:
            walk_overlay = st.count;
            advance = true;
            break;
          case PadStep::WalkLook: {   // [DPAD-0] observe the screen after the last press, decide the next press
            blt2::tools::WalkObservation ob;
            ob.nav_id = GImGui != nullptr ? unsigned(GImGui->NavId) : 0u;
            ob.cursor_visible = GImGui != nullptr && GImGui->NavCursorVisible;
            ob.state = blt2::to_string(current.state);
            ob.actions = walk_actions;
            walk_actions.clear();
            ob.items = blt2::ui::frame_items();
            ob.texts = blt2::ui::frame_texts();
            std::vector<uint8_t> px;
#if !BLT2_RENDERER_GL
            px.resize(size_t(fb_w) * size_t(fb_h) * 4);
            if (SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_RGBA32, px.data(), fb_w * 4) == 0) ob.rgba = px.data(), ob.w = fb_w, ob.h = fb_h;
#endif
            const int d = walker.look(ob);
            if (std::getenv("UI_HOST_WALKTRACE") != nullptr) {
              std::string nm = "?";
              for (const blt2::ui::ItemRec& r : ob.items) if (r.id == ob.nav_id) nm = r.name;
              std::printf("[walk] at %s -> press %s\n", nm.c_str(), d >= 0 ? blt2::tools::FocusWalker::dir_name(d) : "(end)");
            }
            if (d >= 0) {
              static const ImGuiKey dk[4] = {ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight};
              if (o.nav_return && walker.last_first_visit()) {   // [DPAD-1] every key and then its opposite must come back to this item
                static const int opp[4] = {1, 0, 3, 2};
                for (int k = 0; k < 4; ++k) {
                  PadStep mk, p1, mv, p2, ck;
                  mk.kind = PadStep::RetMark, mk.arg = std::string(blt2::tools::FocusWalker::dir_name(k));
                  p1.kind = PadStep::Press, p1.key = dk[k];
                  mv.kind = PadStep::RetMove;
                  p2.kind = PadStep::Press, p2.key = dk[opp[k]];
                  ck.kind = PadStep::RetCheck;
                  for (const PadStep& x : {mk, p1, mv, p2, ck}) steps.push_back(x);
                }
              }
              PadStep pr;
              pr.kind = PadStep::Press, pr.key = dk[d];
              PadStep lk;
              lk.kind = PadStep::WalkLook;
              steps.push_back(pr);
              steps.push_back(lk);
            } else {
              const std::string jp = o.focus_map + ".json";
              if (std::FILE* f = std::fopen(jp.c_str(), "wb")) {
                const std::string js = walker.json(o.state, fb_w, fb_h, o.platform.empty() ? "state" : o.platform);
                std::fwrite(js.data(), 1, js.size(), f);
                std::fclose(f);
              }
              std::printf("[focus-map] %s presses=%d%s%s\n", o.state.c_str(), walker.presses(), walker.aborted().empty() ? "" : " aborted: ", walker.aborted().c_str());
              if (o.nav_return) std::printf("[nav-return] %s %dx%d: %d key pairs, %d did not come back\n", o.state.c_str(), fb_w, fb_h, ret_probes, ret_fails);
              PadStep ov;
              ov.kind = PadStep::WalkOverlay, ov.count = 1;
              PadStep w;
              w.kind = PadStep::Wait, w.count = 3;
              PadStep sh;
              sh.kind = PadStep::Shot, sh.arg = o.focus_map + ".map.png";
              steps.push_back(ov);
              steps.push_back(w);
              steps.push_back(sh);
              ov.count = 2, sh.arg = o.focus_map + ".arrows.png";   // the same with every d-pad edge drawn
              steps.push_back(ov);
              steps.push_back(w);
              steps.push_back(sh);
            }
            advance = true;
            break;
          }
          case PadStep::Expect:
            if (blt2::to_string(current.state) != st.arg) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected state %s, got %s\n", st.line, st.arg.c_str(), blt2::to_string(current.state));
              failed = true;
              done = true;
            }
            advance = true;
            break;
          case PadStep::Kbd:   // [AND-KB]
            kb_now = st.mag;
            advance = true;
            break;
          case PadStep::ExpectIme: {   // [AND-KB] the text-input sink's calls since the last check: "start", "stop", "none", "start,stop" (kinds only; "rect" calls are ignored)
            std::string got;
            std::string last_start;
            for (size_t i = ime_checked; i < ime_log.size(); ++i) {
              const std::string kind = ime_log[i].substr(0, ime_log[i].find(' '));
              if (kind == "rect") continue;
              got += (got.empty() ? "" : ",") + kind;
              if (kind == "start") last_start = ime_log[i];
            }
            ime_checked = ime_log.size();
            const std::string want = st.arg;
            bool ok = got == (want == "none" ? std::string() : want);
            if (ok && want == "start" && !st.text.empty()) {   // the start's rectangle is the named field's
              int x = 0, y = 0, w = 0, h = 0;
              std::sscanf(last_start.c_str(), "start %d,%d,%d,%d", &x, &y, &w, &h);
              const blt2::ui::ItemRec* it = nullptr;
              for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
                if (r.name == st.text && it == nullptr) it = &r;
              ok = it != nullptr && std::fabs(it->x0 - float(x)) <= 2.0f && std::fabs(it->y0 - float(y)) <= 2.0f && std::fabs((it->x1 - it->x0) - float(w)) <= 2.0f;
            }
            if (!ok) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected text input calls \"%s\"%s%s, got \"%s\" (%s)\n", st.line, want.c_str(),
                           st.text.empty() ? "" : " for ", st.text.c_str(), got.c_str(), last_start.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectText: {   // [AND-KB] a field's content (UTF-8 bytes), "<empty>" = none
            const auto itf = blt2::ui::state().fields.find(st.arg);
            const std::string got = itf == blt2::ui::state().fields.end() ? std::string() : std::string(itf->second.buf.data());
            if (got != st.text) {
              std::fprintf(stderr, "ui_host: pad script line %d: field %s holds \"%s\", expected \"%s\"\n", st.line, st.arg.c_str(), got.c_str(), st.text.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectAbove: {   // [AND-KB] the field's rectangle (as drawn, after the lift) ends above the keyboard and starts inside the window
            const blt2::ui::ItemRec* it = nullptr;
            for (const blt2::ui::ItemRec& r : blt2::ui::frame_items())
              if (r.name == st.arg && it == nullptr) it = &r;
            const float limit = float(fb_h) - kb_now;
            if (it == nullptr || it->y1 > limit + 0.5f || it->y0 < 0.0f) {
              std::fprintf(stderr, "ui_host: pad script line %d: field %s: %s (keyboard top %.0f, window height %d)\n", st.line, st.arg.c_str(),
                           it == nullptr ? "not on screen" : ("rect y " + std::to_string(int(it->y0)) + ".." + std::to_string(int(it->y1))).c_str(), double(limit), fb_h);
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectLift: {   // [AND-KB] ui::draw's lift over the keyboard, design points (0 = none)
            const float got = blt2::ui::state().kb_lift_pt;
            if ((st.mag == 0.0f && got != 0.0f) || (st.mag != 0.0f && got < st.mag * 0.5f)) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected the lift %s %.1f pt, got %.1f\n", st.line, st.mag == 0.0f ? "=" : ">=", double(st.mag), double(got));
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectKey: {   // [DPAD-STICK] ImGui's key state of the named gamepad key (what the SDL2 backend fed this frame)
            const ImGuiKey k = st.arg == "dpadright" ? ImGuiKey_GamepadDpadRight : st.arg == "dpadleft" ? ImGuiKey_GamepadDpadLeft
                             : st.arg == "dpadup" ? ImGuiKey_GamepadDpadUp : st.arg == "dpaddown" ? ImGuiKey_GamepadDpadDown
                             : st.arg == "lstickright" ? ImGuiKey_GamepadLStickRight : st.arg == "lstickleft" ? ImGuiKey_GamepadLStickLeft : ImGuiKey_None;
            if (k == ImGuiKey_None || ImGui::IsKeyDown(k) != (st.text == "down")) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected key %s %s\n", st.line, st.arg.c_str(), st.text.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectStick: {   // [DPAD-STICK] the switch ui::draw sets every frame (off while a match is played)
            if (blt2::ui::stick_nav_enabled().load() != (st.arg == "on")) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected the stick navigation %s\n", st.line, st.arg.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectAction: {
            const bool seen = std::any_of(step_actions.begin(), step_actions.end(), [&](const UiAction& a) { return action_matches(st.arg, a); });
            if (!seen) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected action %s\n", st.line, st.arg.c_str());
              failed = true;
              done = true;
            }
            step_actions_checked = step_actions.size();   // [CILA2-UI] B1-F6: kept until the next input step
            advance = true;
            break;
          }
          case PadStep::ExpectNoAction: {   // task E
            const bool seen = std::any_of(step_actions.begin(), step_actions.end(), [&](const UiAction& a) { return action_matches(st.arg, a); });
            if (seen) {
              std::fprintf(stderr, "ui_host: pad script line %d: action %s was emitted\n", st.line, st.arg.c_str());
              failed = true;
              done = true;
            }
            step_actions_checked = step_actions.size();   // [CILA2-UI] B1-F6: kept until the next input step
            advance = true;
            break;
          }
          case PadStep::ExpectFocus: {   // [W5-CILAUI] the nav-focused item's name (with or without the visible cursor)
            const std::string got = blt2::ui::last_focus_name();
            if ((got != (st.arg == "none" ? std::string() : st.arg)) != st.negate) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected focus %s%s, got %s\n", st.line, st.negate ? "other than " : "", st.arg.c_str(), got.empty() ? "none" : got.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::ExpectCursor: {  // [W5-CILAUI] ImGui's nav cursor (the focus ring) shown or hidden
            const bool vis = GImGui != nullptr && GImGui->NavCursorVisible;
            if (vis != (st.arg == "visible")) {
              std::fprintf(stderr, "ui_host: pad script line %d: expected the nav cursor %s\n", st.line, st.arg.c_str());
              failed = true;
              done = true;
            }
            advance = true;
            break;
          }
          case PadStep::PrintState:
            std::printf("[state] %s\n", blt2::to_string(current.state));
            advance = true;
            break;
          case PadStep::PrintFocus:
            std::printf("[focus] %s\n", blt2::ui::last_focus_name().c_str());
            advance = true;
            break;
          case PadStep::ExpectSfx:
          case PadStep::ExpectNoSfx: {   // [B1] menu sounds since the last sfx expectation
            const auto named = [&](blt2::UiSfxEvent e) {
              const char* nm = e == blt2::UiSfxEvent::Focus ? "focus" : e == blt2::UiSfxEvent::Confirm ? "confirm" : "back";
              return st.arg == "any" || st.arg == nm;
            };
            const bool seen = std::any_of(step_sfx.begin(), step_sfx.end(), named);
            const bool want = st.kind == PadStep::ExpectSfx;
            if (seen != want) {
              std::fprintf(stderr, "ui_host: pad script line %d: menu sound %s was %s\n", st.line, st.arg.c_str(), seen ? "raised" : "not raised");
              failed = true;
              done = true;
            }
            step_sfx.clear();
            advance = true;
            break;
          }
          case PadStep::Shot:
#if BLT2_RENDERER_GL
            // taken before the swap (pre_shot below): a GL back buffer is undefined after SDL_GL_SwapWindow
            if (!pre_shot.empty()) std::printf("[shot] %s %dx%d\n", pre_shot.c_str(), fb_w, fb_h);
            pre_shot.clear();
#else
            if (save_png(renderer, fb_w, fb_h, st.arg)) std::printf("[shot] %s %dx%d\n", st.arg.c_str(), fb_w, fb_h);
#endif
            advance = true;
            break;
        }
        if (advance) {
          ++step;
          step_frame = 0;
          // [CILA2-UI] B1-F6: an input step starts: the actions the expectations before it checked are done with (later ones stay)
          if (step < steps.size() && is_input_step(steps[step].kind) && step_actions_checked > 0) {
            step_actions.erase(step_actions.begin(), step_actions.begin() + std::ptrdiff_t(std::min(step_actions_checked, step_actions.size())));
            step_actions_checked = 0;
          }
        }
      }
    }
    if (last) done = true;
  }

  if (o.stats && !build_ms.empty()) {
    // drop the first frame (atlas upload and first-use rasterisation unless --prewarm)
    std::vector<double> b(build_ms.begin() + (build_ms.size() > 1 ? 1 : 0), build_ms.end());
    std::vector<double> s(submit_ms.begin() + (submit_ms.size() > 1 ? 1 : 0), submit_ms.end());
    double bm, bp, bx, sm, sp, sx;
    stat_line("build", b, &bm, &bp, &bx);
    stat_line("submit", s, &sm, &sp, &sx);
    const ImDrawData* dd = ImGui::GetDrawData();
    std::printf(
        "{\"state\":\"%s\",\"frames\":%zu,\"fb\":[%d,%d],\"build_ms_mean\":%.3f,\"build_ms_p99\":%.3f,\"build_ms_max\":%.3f,"
        "\"first_frame_ms\":%.3f,\"submit_ms_mean\":%.3f,\"submit_ms_p99\":%.3f,\"vtx\":%d,\"idx\":%d,\"cmd_lists\":%d,\"renderer\":\"%s\"}\n",
        o.state.c_str(), b.size(), last_fb_w, last_fb_h, bm, bp, bx, build_ms.front(), sm, sp, dd ? dd->TotalVtxCount : 0, dd ? dd->TotalIdxCount : 0,
#if BLT2_RENDERER_GL
        dd ? dd->CmdLists.Size : 0, "opengl");
#else
        dd ? dd->CmdLists.Size : 0, o.headless ? "software" : "accelerated");
#endif
  }

#if BLT2_RENDERER_GL
  presenter->shutdown();
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  blt2::ui::shutdown();
  SDL_GL_DeleteContext(glctx);
  SDL_DestroyWindow(window);
#else
  if (ds_top != nullptr) SDL_DestroyTexture(ds_top);
  if (ds_bottom != nullptr) SDL_DestroyTexture(ds_bottom);
  ImGui_ImplSDLRenderer2_Shutdown();
  ImGui_ImplSDL2_Shutdown();
  blt2::ui::shutdown();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
#endif
  SDL_Quit();
  if (scripted && !failed) std::printf("[pad] script passed (%zu steps)\n", steps.size());
  return failed ? 1 : 0;
}
