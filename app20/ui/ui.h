// app20/ui/ui.h -- the UI's entry points (owner: track B). Callers: host/ (real app) and tests/ui_host (harness).
// Everything else in ui/ is private to track B.
//
// Frame bracket, owned by the HOST (ui/ knows no backend):
//
//     ImGui_ImplSDLRenderer2_NewFrame(); ImGui_ImplSDL2_NewFrame(); ImGui::NewFrame();
//     ui::draw(input, actions);            // builds the ImDrawList content only
//     ImGui::Render(); ImGui_ImplSDLRenderer2_RenderDrawData(...); SDL_RenderPresent(...);
//
// ui::draw must not call NewFrame/Render/EndFrame, SDL, libnx, the filesystem outside `assets_dir`
// at init, the network or the emulator. It reads `in` and appends to `out`.
//
// Textures: the background painting is handed to ImGui as an ImTextureData (RegisterUserTexture), like the font
// atlas, so the renderer backend must support ImGuiBackendFlags_RendererHasTextures (imgui_impl_sdlrenderer2 1.92
// does). Without it the boards fall back to the painted night arena.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ui/ui_input.h"

namespace blt2::ui {

struct InitInfo {
  std::string assets_dir;     // folder holding background.png, fonts/, shadow9.png (romfs:/ on the Switch)
  float dpi_scale = 1.0f;     // initial; draw() takes the live value from UiFrameInput.window
  UiPlatform platform;
  // [PAD-NIN] true where the ImGui SDL2 backend feeds the pad (desktop, Android): the south / east face buttons trade places, so the
  // default layout is Nintendo by position (east confirms, south goes back). False: the Switch host (feeds ImGui by position already),
  // the PS4 host (Cross confirms) and the test harnesses, whose "a" / "b" steps name the confirm / back key itself.
  bool pad_face_swap = false;
};
// [PAD-NIN] changes it later (ui_host --sdl-faces)
void set_pad_face_swap(bool on);

// Creates the ImGui context, applies the theme, loads the shipped fonts. The HOST then initialises its
// ImGui backends (they need the context). Call once. Returns false and fills `error` on failure
// (missing font file etc.); the UI must still be able to draw with ImGui's default font so a broken
// asset folder shows a readable screen instead of a crash.
bool init(const InitInfo& info, std::string* error = nullptr);

// Draw the session layer once, unpresented (its own NewFrame/EndFrame pairs, no Render), so first-use glyph
// rasterisation happens before a session starts (gate: <= 20 ms once): the match overlay (room, party, single), the Tab
// menu, Kontroller and the in-match Sorun card, plus a pass over the letters names and chat may use. Call after the
// backends are up, outside a frame bracket, before the match (e.g. when OYUNA BAŞLA / BAŞLAT is pressed or on
// Booting). `include_boards` also warms every full-screen board (app start-up, when time is free; the boards run
// outside the game loop, so their first-use glyphs are harmless otherwise). `base` gives the window size, language and
// platform (glyphs are baked per pixel size: a later window-size change rasterises its new sizes on first use);
// nullptr = io.DisplaySize. Emits nothing and leaves the UI's own state (text fields, toggles, focus) as it was.
void prewarm(const UiFrameInput* base = nullptr, bool include_boards = false);

// [B12 Son An prototype, TEST: BLT2_SONAN=1] the DS picture's CPU pixels of the frame the host is about to draw (0xAARRGGBB,
// 256x192 each) and the session's frame count, for the round-end board's recorder (ui/sonan/sonan.h). Call before
// draw() on every frame that shows the DS picture; nullptr = no CPU pixels (the GL renderer). The UI reads them only
// inside the next draw() and keeps no pointer past it. Off (the default) it returns at once.
void sonan_feed(const uint32_t* top, const uint32_t* bottom, uint64_t ds_frame);

// [3.5 SONAN-DAR REV-DAR-A] the narrow Son An board's touch targets of the last draw(), framebuffer pixels (x0, y0, x1, y1): the whole
// panel while the board covers the DS picture, only its small "show" button once put away, none (n = 0) otherwise. The HOST gives them
// to its input routing before the next frame's events: a finger or a click inside belongs to the UI and never becomes a DS stylus tap
// or a dead finger. Call right after draw().
struct SonanInputShield {
  int n = 0;
  int r[2][4] = {};
};
SonanInputShield sonan_input_shield();

// One frame. Must be called between ImGui::NewFrame() and ImGui::Render().
void draw(const UiFrameInput& in, std::vector<UiAction>& out);

// [v3-voice2] RV2-P1 / RV2-P6 (PLAN 8.1 ruling 75: a clear mark while the microphone is open): where the last draw()
// painted the "Mikrofon açık" mark, for the test harness (tests/ui_host --expect-mic-mark). Framebuffer pixels.
// The heartbeat gate (voice/ui_heartbeat.h): both hosts read kind != 0 right after every draw() and report it to the
// voice engine after the present ("Hep açık" sends only while frames with the mark come). prewarm() leaves it as it was.
struct OpenMicMarkInfo {
  int kind = 0;   // 0 not shown; 1 the screen's own place (room board, players panel); 2 a board's top centre;
                  // 3 the match strips' bottom left (one line); 4 the same, the two-line chip of a narrow band
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};
OpenMicMarkInfo last_open_mic_mark();

// [W1-QUIT] SW-QUIT-CANCEL: what the "Uygulama kapatılsın mı?" card did, for the Switch host's log (the next console session
// reads it; nothing else uses it). `open` = drawn in the last draw(); `focus` is ImGui's navigation focus, shown or not;
// opened / closed count the transitions, closed_by names the last closing ("vazgec" button, "back" B / Esc, "pad_a_hidden"
// A answered Vazgeç while the nav cursor was hidden, "kapat" Quit emitted, "screen" the screen changed under it).
struct QuitCardInfo {
  bool open = false;
  bool nav_cursor_visible = false;
  int focus = 0;                     // 0 neither, 1 Vazgeç, 2 Kapat
  unsigned int opened = 0;
  unsigned int closed = 0;
  unsigned int pad_a_hidden = 0;     // times A was answered as Vazgeç with the cursor hidden
  const char* closed_by = "";
};
QuitCardInfo last_quit_card();
// [3.5 SURUM-BILDIRIM] the "Yeni sürüm var" card of the last draw(), for the hosts' test port and ui_host: `newer` = an internet server
// announced a newer release than this app; `up` = the card was drawn; `shown` = how many times it came up (once per start: 1 at most,
// unless a game or another card covered it meanwhile); `closed` = "Tamam" / B closed it (it never comes back in this run)
struct UpdateCardInfo {
  bool newer = false;
  bool up = false;
  unsigned int shown = 0;
  bool closed = false;
};
UpdateCardInfo last_update_card();
// [W5-CILAUI] test hook (ui_host "expect_focus"): the name of the item that has the nav focus after the last frame ("" = none)
std::string last_focus_name();
// [v3.1 BAHIS2] test hook (ui_host): the seat the direct pick's cursor of local player `local` (0 = the owner) is on, -1 hidden
int bahis_pad_cursor(int local);
// [3.6 D-KAHIN] the bets' board of game `game` judged (ui/bahis.h BahisBoard::judged_json: rounds, picks with their ticks, right / late /
// score, the Kâhin tally): the automation state's "kahin", compared byte for byte on every station by the gates
std::string bahis_judged_json(uint32_t game);
// [v3.1 BAHIS3] test hook (ui_host "expect_bahis_text"): was a bet text containing `part` drawn in the last frame (the note, the compact card, the
// round-end card, the names in them)
bool bahis_text_drawn(const std::string& part);

// [B1] menu sounds: the sound events the last draw() raised, for the host to play (host/desktop/host_loop.cpp, the Switch
// host). Copies up to `cap` of them to `out` in the order raised (at most one of each kind class a frame in practice) and
// forgets them; returns the count. Focus = the pad / keyboard cursor moved; Confirm = an item was pressed (mouse, touch, A,
// Enter); Back = B / Esc / a back button / a card closed. Raised only while UiSettings::menu_sounds is on, and never in a
// match's own screen (AppState::Match: the touch buttons of the game itself; the Tab menu is a menu and does sound).
int take_menu_sfx(UiSfxEvent* out, int cap);

// Destroys the ImGui context. Call after the host shut its backends down.
void shutdown();

}  // namespace blt2::ui
