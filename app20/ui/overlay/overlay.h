// app20/ui/overlay/overlay.h -- the in-match overlay (SPEC items 1-6, U3_PLAN 2.2; owner: track B). Drawn for
// AppState::Match and MatchMenu around the DS picture the host has already drawn (in.match.ds_rect). Read-only: the
// UI never touches emulated state; everything comes from UiFrameInput (match.ram is ram_view's snapshot).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "ui/ctx.h"

namespace blt2::ui::overlay {

// Where the panels go (nothing of the overlay is drawn over the DS picture except the name tags) for this window: both side areas when they are wide enough, else the narrow strips.
struct Layout {
  Rect ds;            // the DS picture, design points
  bool wide = false;  // side panels fit
  Rect left, right;   // the two panels (wide) or the two strips (narrow)
  float k = 1;        // design points per DS pixel (ds.h / 384)
  // [MUI-1] mobile windows (Ctx::f.mobile_small()): the in-match top strip (portrait; full width, 56 pt) and the touch controller's
  // reserved rectangle (ui_match_geom), in design points. Empty (0) elsewhere and while a pad plays player 1.
  Rect strip;
  Rect touch;
  // [MUI-1B] phone landscape (C): the strip parts beside the picture (Adlar + the dots row on the left, FPS + menu on the right);
  // the touch rectangles start under them. Empty elsewhere.
  Rect strip_l, strip_r;
};
Layout layout_for(const Ctx& c);

void draw_players(Ctx& c, const Layout& L);     // left panel, one list in HUD order (teams grouped), ping / "CPU" / "koptu"; party: P1-P8 + device
void draw_room_panel(Ctx& c, const Layout& L);  // right panel: room, N/8 + M bot, Gecikme, read-only chat, "Tab: menü"
void draw_name_tags(Ctx& c, const Layout& L);   // tags from match.ram, clamped below the HUD band
void draw_toast(Ctx& c, const Layout& L);       // narrow layout only: the band right of the DS picture; never over it
// Toast cards stacked from `top_left` in a column of width `w` (the right panel); returns the height used.
float side_toasts(const Ctx& c, ImVec2 top_left, float w, bool draw);
void draw_tab_menu(Ctx& c, const Layout& L);    // Devam, İsim etiketleri, FPS sayacı, Ses, Tam ekran, Kontroller, Odadan çık
void draw_fps(Ctx& c, const Layout& L);         // top-right inside the right panel / a badge in the window corner when narrow
void draw_net_late(Ctx& c, const Layout& L);    // [B15] the own network icon while late fill substitutes (net_late.cpp)
void draw_narrow(Ctx& c, const Layout& L);      // colour-dot + initials strips when the side panels do not fit
void draw_seat_dot(Ctx& c, int seat, ImVec2 center, float k, const float* left_edge);   // [MUI-1B] one seat's dot + badges at scale k (narrow.cpp)
void draw_narrow_dots(Ctx& c, const Layout& L); // [MUI-1] its left strip alone (the dots column); the mobile strip adds its own buttons
void draw_mobile_strip(Ctx& c, const Layout& L, bool with_menu = true);   // [MUI-1] phone / tablet portrait and phone landscape: Adlar, the players' dots and the menu button (mobile_match.cpp)
void draw_chord(Ctx& c, const Layout& L);       // the hold-Select/− ring while the menu chord is held
// [MUI-2] the on-screen touch controller (touch_controller.cpp): the stick and the buttons inside ui_match_geom's touch rectangles
bool touch_controller_shown(const Ctx& c);
void draw_touch_controller(Ctx& c, const Layout& L);

// [v3.1 KARNE] the Oyun Karnesi (karne.cpp): on The Result screen of a tracked game the left panel shows the per-game report
// card instead of the players list (a pill switches); the names are latched per game. karne_update runs every frame of a
// match, draw_karne / draw_karne_pill replace / complement draw_players in the wide layout.
bool karne_showing(const Ctx& c);   // the card (not the players list) is the left panel now
void karne_update(Ctx& c);
// [CILA-UI, ruling 161] the card is spread evenly over BOTH side panels (left: the first half of the rows, right: the rest, no second page);
// `menu_hint` = the right panel keeps its "Tab: menü" pill (a live match; a replay has no menu)
void draw_karne(Ctx& c, const Layout& L, bool menu_hint = true);
Rect draw_menu_hint(Ctx& c, ImVec2 bottom_left, float max_w);   // room_panel.cpp: the "Tab: menü" / "− basılı tut: menü" pill
void draw_karne_pill(Ctx& c, const Layout& L);
// [3.6 I-EKRAN] where the card goes in a layout: ONE decision for the match and the replay (overlay.cpp draw_all, ui.cpp). SidePanels =
// both side panels (the wide layout); [3.7 Y-MOBIL] H-138: Over = one panel over the picture's area (the narrow window, phones and tablets
// upright: a full-width page between the strip and the controller); None = a window too small even for that.
enum class KarnePlace { None, SidePanels, Over };
KarnePlace karne_place(const Ctx& c, const Layout& L);
bool karne_covers_picture(const Ctx& c, const Layout& L);   // [3.7 Y-MOBIL] the Over card is up (not put away): no name tags over it
bool karne_carries_toasts(const Ctx& c, const Layout& L);   // ... and it shows the notice cards itself (no band beside the picture)
// draws the card where karne_place puts it when it is showing (Over: also its "Oyun karnesi" pill while put away); true = it took the
// panels (the players list is not drawn) or covers the picture
bool draw_karne_slot(Ctx& c, const Layout& L, bool menu_hint = true);
// the pill's words ("Oyuncuları göster" while the card shows, "Oyun karnesi" on the players list); nullptr: no card this game
const char* karne_pill_label(const Ctx& c);

// [3.5 OLUM-MATRIS, ruling 225] "Kim kimi patlattı?" (olum_matris.cpp; rules and texts in ui/olum_matris.h): the open button while the own
// bomber is dead / between rounds (a watcher, a replay: while the game is tracked), the card as a Tab-menu page (live) or a modal card
// (replay). matris_update runs every frame of a match or a replay (from karne_update).
bool matris_offered_now(const Ctx& c);
void matris_update(Ctx& c);
void matris_open(Ctx& c, bool direct);           // direct: the button / the shortcut L3 or K (Geri closes the menu too); else the Tab menu's row
void matris_close(Ctx& c);
bool matris_replay_open(const Ctx& c);           // the card is up over a replay (ui.cpp draws it in the modal window)
float matris_chip_width(Ctx& c);   // what draw_matris_chip wants for the label and the hint (0: not offered)
Rect draw_matris_chip(Ctx& c, const Rect& row, bool must_fit = false);  // the pill, left-aligned in `row` (empty rect: not offered / no room; must_fit: also when the name would be cut)
Rect draw_matris_round(Ctx& c, ImVec2 center, float d);   // the round button of the narrow strips and the phone strip
void draw_matris_menu(Ctx& c);                   // the card

// [v3.1 B13] Ölüler Bahsi, "Kim kazanır?" (bahis.cpp; rules in ui/bahis.h, docs/v31/w1_BAHIS.md): a dead player picks who wins the
// round, the pick is worth the players alive, the number of picks shows next to every alive player's name, the points go to the
// card's Kâhin row. bahis_update (called by karne_update every frame) feeds the board from the room's picks and the tracker.
void bahis_update(Ctx& c);
// [v3.1 BAHIS2] one of this device's players in the running room match: index 0 = the owner (P1), 1.. = the party guests in
// ascending lobby slot (the order of UiLocalKeys); seat = the DS aid, slot = the lobby slot (the bettor the server knows)
struct BahisLocal {
  int index = 0;
  int seat = -1;
  int slot = -1;
};
std::vector<BahisLocal> bahis_locals(const Ctx& c);       // empty outside a room match
BahisGate bahis_gate_now(const Ctx& c);                   // may a local player pick now (the first who may), who can be picked, the points
int bahis_count(const Ctx& c, int seat);                  // picks on an ALIVE seat in this round (0 elsewhere)
std::optional<UiBet> bahis_own(const Ctx& c);             // the pick of the player a click picks for (the first who may pick)
std::optional<UiBet> bahis_pick_of_local(const Ctx& c, const BahisLocal& l);   // a local player's pick of this round
int bahis_cursor_of(const Ctx& c, int local_index);       // the seat the local player's pad cursor is on, -1 hidden
void bahis_pick(Ctx& c, int seat);                        // pick `seat` for the first local player who may (the same pick again withdraws); emits PlaceBet
void bahis_pick_for(Ctx& c, const BahisLocal& l, int seat);   // ... for one local player
void paint_bahis_count(const Ctx& c, ImVec2 center, int n, float size, float alpha);
float draw_bahis_note(Ctx& c, const Rect& panel, float y, float limit_y);   // left panel note under the list; the height used
// [3.5 PS4-ARAYUZ] the Tab menu's pages (main, voice, players, "Kim kazanır?"): clamps the panel `r` to the window when its rows do not fit and
// says (`scroll`) whether the rows then go through screens::scroll_area; returns the list's rectangle (tab_menu.cpp)
Rect fit_page(const Ctx& c, Rect& r, bool mobile, float content_h, float footer, bool& scroll);
// [3.7 T-CILA6] whether those rows really scroll: the very test of screens::scroll_area (`content_h` with its 8-point tail), so a row
// leaves the scroll bar its 12 points exactly when the bar is there (a list whose rows fit but whose tail does not scrolled 8 points
// with full-width rows, and the bar's clip cut the focused row: check_fit at 960x540)
inline bool rows_scroll(float content_h, const Rect& list) { return content_h > list.h() + 1; }
void draw_bahis_menu(Ctx& c);                             // the Tab menu's pick page (UiState::bahis_menu)
// [v3.1 BAHIS3] the bet UI made readable (9 Nov): the pad cursor is a filled violet row with a
// pointer, the own pick a green "seçimin" badge, the own row a small "sen" tag while the bet shows; bots carry their bomber colour
// in the name ("Mavi CPU"); the note / a card in the free band (narrow layout) says what the cursor is on and what it is worth;
// the round-end card says what the pick won.
constexpr ImU32 kBahisCursorFill = IM_COL32(110, 60, 228, 255);   // the cursor row: the strongest thing in the list
bool bahis_ui_on(const Ctx& c);                           // the bet shows now (a gate open / a pick / picks on seats): coloured bot names, "sen" tag
std::string bahis_seat_name(const Ctx& c, int seat);      // seat_name (bots stay "CPU", owner 9 Nov)
int bahis_total(const Ctx& c, int lobby_slot);            // the running Kâhin total of a bettor (by lobby slot) in this game
void paint_bahis_pointer(const Ctx& c, ImVec2 center, float size, ImU32 fill, ImU32 edge);   // the cursor's right-pointing triangle
// [3.7 T-BAHIS-DIK] H-507: an upright phone (and a narrow window with no free band beside the picture) has no place for the card that does not cover
// the game: a round button stands in the strip instead, and it (or a tap on the card, where there is one) opens the pick page as a sheet.
bool cards_beside(const Ctx& c, const Layout& L, float* w = nullptr);   // the notice cards have a free band right of the picture (toast.cpp); w = a card's width
bool bahis_show_due(const Ctx& c);                        // there is something to pick or to show (the gate is open, a pick is out or locked)
bool bahis_button_due(const Ctx& c, const Layout& L);     // ... and no place for the card
void draw_bahis_button(Ctx& c, const Rect& r);            // round; violet = pick, the picked player's colour, a lock, a cross when the pick died
void bahis_sheet_open(Ctx& c);                            // the pick page straight from the game (Geri goes back to the game)
bool bahis_cursor_line(const Ctx& c, const Rect& r, bool draw);   // one line: what the pad's cursor would pick; false = no cursor is out
// The portrait strip's row (mobile_match.cpp), one place for all who draw in it: Adlar (its icon alone where the row is too full, empty where
// even that has no room), the players' dots, the bet's button, "Kim kimi?", the late mark, the FPS badge, the menu.
struct PortraitStrip {
  Rect adlar, bahis, menu, late;
  bool adlar_icon = false;
  ImVec2 matris{0, 0};
  float dots_x1 = 0;
};
PortraitStrip portrait_strip(const Ctx& c, const Layout& L, bool with_menu = true);
void notices_update(const Ctx& c);                        // every match frame, before the strip: when the own slow mark / the transfer's notice changed
bool slow_card_due(const Ctx& c, const Layout& L);        // over the picture: 5 s for a new or a heavier mark; beside it: as long as the mark lasts
int slow_icon_level(const Ctx& c, const Layout& L);       // the portrait strip's small mark once the card has gone (0 = none)
bool bahis_card_due(const Ctx& c);                        // narrow layout with a free band: the compact bet card is shown
float bahis_card(const Ctx& c, ImVec2 tl, float w, bool draw);   // ... its height (0 when not due)
bool bahis_result_due(const Ctx& c);                      // a round the own pick(s) were judged in closed a few seconds ago
float bahis_result_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw);   // the round-end card, in the toast style

// Everything for the current state, in z-order (the Tab menu is drawn by ui.cpp in its own window).
void draw_all(Ctx& c);

// Display name for a seat: room member name, party "P1 · name", single player; "CPU" for computer bombers.
std::string seat_name(const Ctx& c, int slot, bool for_tag);
// [ANAHTAR-HUD, rulings 205 / 207] seat `slot` carries the key now: a key-mode match (the card's key_mode: rules mode 4 / a key stage),
// a battle round in progress, and the tracker's key_holders says so. Nobody carries it -> false for every seat; any other rule -> false.
// The icon follows the same frame's read (the tracker runs after every emulated frame and the UI reads the newest value each frame).
bool key_carrier(const Ctx& c, int slot);
// the key icon drawn with strokes only (no game art): a ring (the bow) and a shaft with two teeth; `size` = its width in design points
void paint_key(const Painter& p, ImVec2 center, float size, ImU32 fill, ImU32 edge, float alpha = 1.0f);
// The seats to list, in slot order: the RAM's player count when the snapshot is valid, else the roster / party list.
std::vector<int> seats(const Ctx& c);
// HUD row of a seat (0 = top screen HUD: slots 0-3, 1 = bottom HUD: slots 4-7). [v22-s1] no longer splits the panel.
int hud_row(const Ctx& c, int slot);
// The seat's state word and colour for the panel ("12 ms", "CPU", "koptu", "Klavye"); dot_only: show the quality dot.
struct SeatStatus {
  std::string text;
  ImU32 col = 0;
  bool gone = false;
  bool cpu = false;
  bool dot_only = false;
  ImU32 dot = 0;
};
SeatStatus seat_status(const Ctx& c, int slot);
// [3.6 I-EKRAN] Everything one seat shows in a match, shared by its three pictures: the players panel's row (players.cpp), the dot
// with badges of the narrow strip and the phone landscape row (narrow.cpp draw_seat_dot) and the phone portrait strip's small dot
// (mobile_match.cpp). The pictures only place and size these; a mark added here reaches all of them (each shows what it has room for).
struct SeatPick {
  int local = 0;   // BahisLocal::index of the player who picked this seat
  int pts = 0;
  int cs = -1;     // [3.6 D-SONAN, O-016] bahis_pick_cs: the picker's seat colour in a Party (-1: the single player's green)
};
struct SeatMarks {
  SeatStatus st;
  int cs = 0;                          // colour_slot: the bomber colour the seat wears
  ImU32 edge = 0;                      // the dot's outline (the white bomber: grey)
  bool dead = false;                   // this round, by the game's RAM
  bool carrier = false;                // key_carrier
  OkMark ok = OkMark::None;            // None for a gone seat ("koptu" keeps its look)
  int bets = 0;                        // picks on this alive seat (0 when gone)
  int slow = 0;                        // slow_level (0 when gone)
  bool mic = false;                    // room matches with voice: a microphone mark shows (speaking, muted here, "Hep açık", listens only)
  bool mic_speaking = false;           // green (pulsing in the row)
  bool mic_off = false;                // struck through: muted here / listens only
  std::vector<SeatPick> picks;         // this device's players who picked this seat
  std::vector<BahisLocal> cursors;     // this device's players whose pad cursor is on it
  size_t n_locals = 0;                 // how many players this device has in the bet
};
SeatMarks seat_marks(const Ctx& c, int slot);
// [KARNE-CPU, ruling 206] the game's RAM reads seat `slot` as a computer bomber AND nobody human holds it: a room / spectated match
// seat with a present member (a recording with the room's seat map too) is that member's, whatever the RAM kind byte says for a frame
// (the host saw "CPU" for his own name on the card, 26 Nov). Every "CPU" word, tag letter and bot colour name of the overlay asks this.
bool seat_is_cpu(const Ctx& c, int slot);
// [v3.1 B9] the "slows the room" mark (0 none, 1, 2) of seat `slot` in a room match: shown to everybody next to the
// player (players.cpp, narrow.cpp); the own seat's level also raises the notice card (toast.cpp)
int slow_level(const Ctx& c, int slot);
void paint_slow_mark(const Ctx& c, ImVec2 center, int level, float size, float alpha);
bool slow_notice_due(const Ctx& c);
// [v22-polish-1] V-4: the slot whose bomber colour seat `slot` wears. In a team battle (match.ram.teams.on) the game
// paints a team in the colour of its lowest slot (U3_RAM_V22 5.2: the battle group, 0x0210E0A2 + s); a player without a
// team, and every seat outside a team battle, keeps its own slot colour.
int colour_slot(const Ctx& c, int slot);

// task E (V21-OK): the seat's mark on the round-end waiting screen (None while match.ok_wait is inactive), the own seat
// (room: the roster's is_me, else ram.own_slot) and whether the "Devam etmek için A'ya bas" card is due (own seat
// Waiting for 4 s or more). The mark icon: a green check (Pressed) or a gently pulsing yellow clock (Waiting).
OkMark ok_mark(const Ctx& c, int slot);
int own_seat(const Ctx& c);
bool ok_reminder_due(const Ctx& c);
void paint_ok_mark(const Ctx& c, ImVec2 center, OkMark m, float size, float alpha = 1.0f);
// [v3 T1] F1 (ruling 69): the round-start countdown is on (ok_wait active and countdown_s >= 0; every station, whatever
// its own mark) and its whole seconds, ceil(countdown_s), never negative, 0 kept at the deadline. While it is on, the
// countdown card "Tur n sn içinde başlıyor" takes the reminder card's place and ok_reminder_due() is false.
bool ok_countdown_on(const Ctx& c);
int ok_countdown_secs(const Ctx& c);

// [3.6 DURUM-UYGULAMA] the state transfer's cards (durum.cpp; UiDurum): the held OK takes the reminder's place (ok card),
// the question / returning player / progress line come right under it in the toast column; durum_yes_label = the Tab
// menu's "Evet" row of the first question.
bool start_wait_due(const Ctx& c);   // [3.7 X-GIRIS H-125] the host's START waits for the members on their way (durum.cpp)
float start_wait_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw);
bool durum_hold_due(const Ctx& c);
float durum_hold_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw);
bool durum_card_due(const Ctx& c);
float durum_card(const Ctx& c, ImVec2 tl, float w, float size, bool draw);
std::string durum_yes_label(const Ctx& c, const UiDurumAsk& a);

// [v22-s1] V22-BGUARD: the "Odadan çıkmak istediğine emin misin?" card (leave_guard.cpp), drawn by ui.cpp in the modal
// window while match.leave_guard.asking in a Match; emits LeaveGuardAnswer 1 (Evet) / 0 (Hayır, Esc / B).
bool leave_guard_open(const Ctx& c);
void draw_leave_guard(Ctx& c);

// [v22-s1] V22-TEAMS: the players panel is one list in HUD order; in a team battle (match.ram.teams.on) it is grouped
// under "Takım 1..4" headings (non-empty teams only), the players without a team last under "Takımsız".
struct PanelRow {
  int slot = -1;        // a seat, or -1 for a heading
  int team = -1;        // heading: 0..3 = Takım n+1, 4 = Takımsız; seat: its team (-1 none)
};
std::vector<PanelRow> panel_rows(const Ctx& c);

// [3.5 SEC-8B] ruling 192: the host's "At" in a running room match (the players panel's chip, the Tab menu's "Oyuncular" page). True when
// `lobby_slot` is another real player of the room this device owns: never itself, the host, a local guest, a watcher or a newcomer.
bool match_kick_ok(const Ctx& c, int lobby_slot);

}  // namespace blt2::ui::overlay
