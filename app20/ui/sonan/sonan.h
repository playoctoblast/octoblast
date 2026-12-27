// app20/ui/sonan/sonan.h -- Son An ("Last Moment") inside ui/ (V3_SONRASI B12, PLAN 8.1 rulings 101-102; reports
// docs/v31/w1_SONAN.md, docs/v35/SONAN-35.md). [SONAN-35, ruling 161] On by default in every mode (single player, Party, LAN,
// internet) on every platform; Ayarlar "Son An" (UiSettings::son_an, key son_an) turns it off, and so does BLT2_SONAN=0 for
// tests. Off, the only cost is one bool test per host frame (ui::sonan_feed) and one per ui::draw; nothing is allocated.
//
// What it does when on:
//  * every host frame of a battle, ring.h's Recorder keeps a ring of crops that follow each bomber (8 s at ~30 frames/s,
//    the DS picture's CPU pixels handed over by the host with ui::sonan_feed, positions and deaths from match.ram);
//  * [3.5 SONAN-DAR] the recording does not depend on the layout: phones, portrait and narrow windows record like a wide one;
//  * on the round-end waiting screen (match.ok_wait.active) the board replaces the two side panels (a wide layout) or lies over the DS
//    picture's area (a narrow one: board_geom.h; the strip and the touch controller stay usable): every player of the
//    round as a small tile in slot order (the same order on every device, whoever hosts), left half on the left, the
//    rest on the right; a player who died plays the death clip (7 s before, 1 s after), every survivor (all of them share the same
//    span, ending 1 s after the round-ending frame) 8 s; the
//    clips loop while the screen stays and stop when it goes (everyone pressed OK, the countdown ran out); this
//    device's player is framed; the countdown / reminder card keeps its place at the top of the right column;
//  * memory only: the rings are freed when the next round's battle view starts (ring.h); nothing is written anywhere.
// The emulator is never rewound and never touched: the frames come from the ring, the deaths from read-only RAM views.
#pragma once

#include <cstdint>

#include "ui/ctx.h"
#include "ui/overlay/overlay.h"
#include "ui/ui.h"

namespace blt2::ui::sonan {

bool enabled();   // not hard-off (BLT2_SONAN=0 / off, read once); the player's switch is UiSettings::son_an

// The host's pixels for this frame (ui::sonan_feed forwards here); taken by the next frame() and then forgotten.
void feed(const uint32_t* top, const uint32_t* bottom, uint64_t ds_frame);

// ui::draw, every frame before the boards: the recorder's step (prewarm frames record nothing). Off (UiSettings::son_an false):
// nothing is recorded or kept. [3.5 SONAN-DAR] The layout no longer matters: a window resize or a rotation in a round loses nothing.
void frame(const UiFrameInput& in, bool prewarm);

// The board is due: on, a round-end screen of a non-replay match, and clips of that round (any layout).
bool board_due(const Ctx& c, const overlay::Layout& L);
// The board: in place of draw_players + draw_room_panel in a wide layout, one panel over the DS picture's area in a narrow one
// (overlay::draw_all).
void draw_board(Ctx& c, const overlay::Layout& L);
// [3.5 SONAN-DAR] a narrow board is on the screen and covers the DS picture now (not while its small "hide" button has put it away):
// the name tags and the toast column stay out of the way (the board shows the notice cards itself).
bool covers_picture(const Ctx& c, const overlay::Layout& L);
// ... and the notice cards (countdown, reminder, toasts) are on the board itself (a layout with no free band beside the picture)
bool carries_toasts(const Ctx& c, const overlay::Layout& L);

// [3.5 SONAN-DAR REV-DAR-A] where the last draw() put the narrow board's touch targets, for the HOST's input routing (framebuffer pixels,
// as drawn): while the board covers the picture its whole panel belongs to the UI (no finger or click on it becomes a DS stylus tap or a
// dead finger); put away, only the small "show" button does. Empty (n = 0) whenever no narrow board is on the screen (wide layouts, other
// screens, a panel too small to draw). The host reads it right after draw() and applies it to the next frame's events.
using InputShield = SonanInputShield;   // (ui/ui.h: the host sees it as ui::sonan_input_shield())
InputShield input_shield();
// [3.7 Y-MOBIL] KARNE-TELEFON-DAR: another panel of a narrow layout that lies over the DS picture (the Oyun Karnesi, overlay/karne.cpp) claims
// its design-point rectangle the same way (at most two rectangles in all; the karne and the board never show together)
void shield_ui(const Ctx& c, const Rect& r);

// ui::shutdown, before the ImGui context goes: the board texture and the rings.
void release();

}  // namespace blt2::ui::sonan
