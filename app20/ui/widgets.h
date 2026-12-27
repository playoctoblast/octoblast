// app20/ui/widgets.h -- the interactive pieces of the U2 design on ImGui items (owner: track B): every control is a
// real ImGui item, so mouse, keyboard (Tab/arrows/Enter/Space) and pad navigation (d-pad, A) reach it the same way.
// The look is painted by us; ImGui's own nav highlight is turned off and replaced by the design's yellow focus ring.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ui/ctx.h"
#include "ui/pad_hint.h"   // [3.5 PS4-12] is_ps4 / pad_only / pad_hints
#include "ui/test_pill.h"   // [CILA-UI] test_pill_version (std only, so app_tests can check it)

namespace blt2::ui {

enum class Btn {
  Nav,      // translucent navy pill ("Ana menü", "Ayarlar", "Değiştir")
  Yellow,   // yellow ("Katıl", "Kaydet", "Oda Kur")
  Go,       // the green start button ("OYUNA BAŞLA", "BAŞLAT")
  Outline,  // blue-outlined secondary ("Bağlantıyı test et")
  Off,      // greyed, not clickable
  Danger,   // red
};

struct Hit {
  bool clicked = false;
  bool hovered = false;
  bool held = false;
  bool focused = false;   // nav focus with the cursor visible (draw the focus ring)
};

// An invisible ImGui item over `r` (design points). `enabled = false` makes it unreachable (no nav, no hover).
// `default_focus`: takes nav focus when the board is entered (UiState::want_default_focus).
// `nav = false`: a finger or the mouse only; a pad or a keyboard can neither reach nor press it.
Hit hit(Ctx& c, const Rect& r, const char* id, bool enabled = true, bool default_focus = false, bool nav = true);
bool nav_cursor_visible();
// [W5-CILAUI] test hook: the nav-focused item's name this frame ("fps/seg1"; empty when none of ours); reset by ui::draw
const std::string& focus_name();
// [DPAD-0] test hook (ui_host --focus-map): every hit() item and text field of the last frame, with its ImGui id, name, rect
// in framebuffer pixels and whether it could take the focus. Off unless record_items(true); it changes nothing on screen.
struct ItemRec {
  unsigned int id = 0;
  std::string name;   // "fps/seg1", "name", "back" (same naming as focus_name())
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool enabled = false;
  bool scrolled = false;   // [MUI-1] inside a scrolling child window (it may lie partly or wholly off screen)
  float cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;   // [3.5 PS4-ARAYUZ] what its window shows (the scrolling child's inner clip), framebuffer pixels: the fit check
};
void record_items(bool on);
const std::vector<ItemRec>& frame_items();
// [W5-CILAUI] called by ui::draw first: forgets the frame's test-hook and pad-grid state
void widgets_begin_frame();
// [DPAD-1] natural pad / keyboard navigation: every enabled hit() item and text field of the frame takes part (widgets.cpp has the
// rules). ui::draw calls nav_frame_end() once, last; a pressed direction moves the focus (applied by hit() one frame later).
void nav_frame_end();
// [DPAD-1] test hook (ui_host --nav-pure): false switches the "opposite key returns" memory off, leaving the pure geometry
void nav_test_crumbs(bool on);
// [DPAD-1] REV-CILAUI-2: for this frame no direction key moves the focus (a card that waits for the input that raised it to be released)
void nav_suppress_frame();
// An explicit pad/keyboard neighbour where the position rule picks a worse one (call right after the item):
// while that item has the focus, `dir` moves to the item with id `target` (same ID stack) instead. [DPAD-1] The opposite key of the
// last move still goes back where it came from (the link gives way), and a link move is on the return stack like any other.
void nav_link(ImGuiDir dir, const char* target);
void nav_link(ImGuiDir dir, ImGuiID target);   // [3.7 P-VIDEO1] the same to an item of another window (a scrolling list's row -> the footer); 0 = none
// [v3-upscale] the same between two segmented controls: while cell i of `from` (from_n cells) has the focus, `dir`
// moves to cell map[i] of `to` (the one-line rows of Ayarlar > Ekran sit right-aligned, where ImGui's spatial scoring
// would jump to the next column)
void segmented_nav(const char* from, int from_n, ImGuiDir dir, const char* to, const int* map);
// [v3-upscale] while cell `cell` of segmented `from` has the focus, `dir` moves to the item `target` (same ID stack)
void cell_nav(const char* from, int cell, ImGuiDir dir, const char* target);
void focus_ring(const Ctx& c, const Rect& r, float radius);

// [DPAD-1] D-14: `focusable = false` paints the kind as it is but takes no hover, click or pad focus (a "Dolu" / "Oyun sürüyor" join
// button: A would do nothing, the pad walks past it)
Hit button(Ctx& c, const Rect& r, const char* id, Btn kind, std::optional<Icon> icon, std::string_view text, float size,
           bool default_focus = false, bool focusable = true);
Hit icon_button(Ctx& c, const Rect& r, const char* id, Icon icon);
// "Alt alta | Ayrı pencereler": returns the clicked index or -1
int segmented(Ctx& c, const Rect& r, const char* id, const std::vector<std::string_view>& labels, int selected,
              bool enabled = true);
// [AND-15] the same control with single cells greyed: bit i of `disabled_mask` = cell i cannot be clicked or focused and
// draws in the muted colour (the display filters a device cannot run, present/filter_offer.h)
int segmented(Ctx& c, const Rect& r, const char* id, const std::vector<std::string_view>& labels, int selected, bool enabled,
              uint32_t disabled_mask);
// [3.6 C-PAY-ODA] the same control with cells as wide as their labels need (the rest of the width shared evenly), for a row whose
// first label is much longer than the others ("Oyuncu | 0 | 1 | 2 | 4"); the same items ("<id>/seg<i>") and colours as segmented.
// segmented_fit_need: the width at which every label fits whole.
// `min_cell`: no cell narrower than this while the width allows it (48 on phones).
int segmented_fit(Ctx& c, const Rect& r, const char* id, const std::vector<std::string_view>& labels, int selected, float min_cell = 0.0f);
float segmented_fit_need(const Ctx& c, const std::vector<std::string_view>& labels);
// [v3 integration 2, HQX-1 / VP-4] the same control broken into rows when one row cannot hold every label whole
// (Hakkında's eleven tabs at 960 px): the fewest rows (1..3) whose cells fit the widest label, as even as possible
// (11 -> 6 + 5). Each row is a strip `row_h` high, `gap` below the one before, `r.w()` wide, from (r.x0, r.y0); the
// rows' items are "<id>" (row 0, the same id as one row) and "<id>_r<k>". Returns the clicked index or -1; `*height`
// (optional) gets the strips' total height.
int segmented_rows(Ctx& c, const Rect& r, float row_h, float gap, const char* id, const std::vector<std::string_view>& labels,
                   int selected, float* height = nullptr);
// a checkbox row (Gelişmiş technical options)
bool checkbox(Ctx& c, const Rect& r, const char* id, bool value, std::string_view label);

// ── task E (V21-SES): the volume slider ──
// Left/right on the item submitted last, while it has the nav focus: the arrow keys, the d-pad and the left stick
// change a value instead of moving the focus (the keys are claimed for the item while it is focused, so ImGui's nav
// never sees them; Ayarlar has three columns). Returns the net steps of this frame (negative = left).
int claim_left_right();
// [DPAD-1] D-10: a pad stop for a scrolling text pane (About's licence text). Call it inside the pane's scroll_area, with the
// pane's rectangle as the pane draws it unscrolled; the stop takes the pane's visible area. While it has the pad focus Up / Down
// scroll the pane by `step` design points a press until its ends, then they move on like on any item. Returns whether it has the
// focus (the caller draws the ring around the pane outside the child window).
bool scroll_stop(Ctx& cc, const Rect& pane, const char* id, float step);
// [DPAD-1] see widgets.cpp: a touch-screen finger that went down on a slider is dragging the slider only when it moved sideways
bool touch_drag_is_horizontal(float S);
// A percentage in the UI language: "%80" in Turkish, "80%" in English. ([v3-voice2] `max`: the top of the range)
std::string percent_text(const Ctx& c, int value, int max = 100);
// One step of the volume: snaps to the multiple of 5 and moves `steps` of 5, clamped to 0..max.
int volume_step(int value, int steps, int max = 100);
// The bar of a 0..max value inside `track` (a thin rounded groove, the filled part, the knob); `dim` when the sound is
// off. [v3-voice2] With max above 100 a small tick marks 100 % (the voices and the microphone go to 200 %, ruling 76).
void paint_level_bar(const Painter& p, const Rect& track, int value, bool dim, bool hot, int max = 100);
// The design's slider: a field with the bar and the value on the right. Mouse click/drag, left/right ±5 while
// focused (claim_left_right). Values are multiples of 5, so the caller emits at most one action per 5-point change.
// Returns the new value when the player moved it, else -1. [v3-voice2] `max`: 100 (the default) or 200.
int slider(Ctx& c, const Rect& r, const char* id, int value, bool dim = false, bool default_focus = false, int max = 100);

struct FieldResult {
  bool changed = false;     // the text changed this frame
  bool submitted = false;   // Enter pressed
  bool active = false;      // the field has keyboard focus
  bool deactivated = false; // lost focus this frame
  std::string text;         // current text (UTF-8)
};
// A text field in the design's style (dark, 2-point blue border, purple and 3 points when focused). `field_id` is the
// UiTextOverride id ("name" "server" "ip" "room_name" "chat" or any other UI-local id); `value` is what the app holds:
// the buffer re-syncs from it whenever the field is idle. `max_chars` counts UTF-8 characters (0 = no limit).
FieldResult text_field(Ctx& c, const Rect& r, const char* field_id, const std::string& value, std::string_view hint,
                       float size, int max_chars = 0, bool highlight = false, bool focus_now = false,
                       bool numbers_only = false, bool password = false /* [3.7 X-MASTER] drawn as dots */);
void set_field_text(const char* field_id, const std::string& text);
// [v3.1 CILA2-SW] W1-G04-255: the `max_chars` (UTF-8 characters) the text field with this ImGui item id (ImGui::GetActiveID()
// while it is being edited) was last drawn with, for a host keyboard that opens over the field (the Switch's inline and
// full-screen keyboards); 0 = no limit, or not a text_field. Drawing only records it; nothing on the screen changes.
int text_field_max_chars(unsigned int imgui_id);

// [v3-voice2] ruling 75: the open-microphone mark. Shown in a room while "Hep açık" is on ("Mikrofon açık", green while it
// sends) and while both triggers are held to toggle it (the pill fills over the 0.5 s). Review fix RV2-P1 / RV2-P6 (a
// clear mark on every screen while the microphone can send): ONE mark, painted by ui::draw last on every frame, above
// every card and menu. A screen with a natural place for it (the room board and the players panel: beside the players
// count) calls open_mic_anchor() while it draws; every other screen and layout gets the default place (ui.cpp
// draw_open_mic_mark: a board's top centre, the match strips' bottom left; never over the DS picture where the window
// leaves room). Only while this device can talk (UiVoice::can_talk: a listen-only Switch sends nothing; RV2-P9) or its
// capture is open or asked to open (UiVoice::mic_live, review V3R-2: the next sound it hears is sent).
bool open_mic_shown(const UiVoice& v);
float open_mic_pill_width(const Ctx& c);   // the one-line pill's width (0 = not shown)
// The pill's place on this screen: left edge `x`, centred on `cy`, at most `max_w` wide (design points of c.p). Returns
// the pill's width, or 0 when it is not shown or does not fit (the default place takes it then).
float open_mic_anchor(const Ctx& c, float x, float cy, float max_w = 1e9f);
// Paints the pill: one line with its left edge at `x`, centred on `cy` (returns its rect), or, `two_lines`, the narrow
// strips' chip (the microphone above two short lines) centred on `x`, its bottom at `cy`.
Rect paint_open_mic(const Ctx& c, float x, float cy, bool two_lines = false);
Rect open_mic_two_line_size(const Ctx& c);   // the chip's size (x0 = y0 = 0)
// [v3-voice2] RV-E3: while this run's toggle holds "Hep açık" apart from Ayarlar' saved choice (always_on_override), the
// line the Sesli sohbet board and the Tab page show: the mode now and the one the next start brings back
const char* open_mic_session_note(const Ctx& c, const UiVoice& v);

// a small coloured status chip ("Kurucu", "Hazır", "Bekliyor") centred on `center`; returns its rect
Rect chip(const Ctx& c, ImVec2 center, std::string_view text, ImU32 fg, ImU32 bg, std::optional<Icon> icon, float max_w = 0);   // max_w > 0: a wider one gets smaller type

// The design's panel: translucent navy, 2-point border, a solid 8-point shadow under it.
void panel(const Ctx& c, const Rect& r, float radius = 22.0f);

// The Sorun card (ui.rs problem_card): red frame, shield badge, title, one action sentence, the settings-path chips,
// the yellow fix button, "Ayrıntı" (or the detail always visible for BuildMismatch), a close cross. Drawn with its top
// at `top_left`, width `w`; returns its height. Emits ProblemFix / ProblemDismiss.
float problem_card(Ctx& c, ImVec2 top_left, float w, const UiProblem& pr, bool default_focus);
float problem_card_height(const Ctx& c, float w, const UiProblem& pr);

// One chat line: the author in its seat colour, then the message wrapped after it. Returns the height; draws when `draw`.
float chat_line(const Painter& p, ImVec2 pos, const std::string& who, const std::string& msg, ImU32 who_col, float width, bool draw,
                float size, float lh);

// Toggle B/Esc handling: true once when the player asked to go back (B on a pad, Esc on the keyboard) and no text
// field is being edited.
bool back_pressed();

}  // namespace blt2::ui
