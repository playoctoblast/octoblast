// app20/ui/screens/common.h -- pieces shared by the full-screen boards (owner: track B): the background, the header
// (word mark, top buttons, back pill, title row), the LAN/İnternet create panel and room rows, scroll lists and the
// inline problem card. Ported from launcher/src/screens.rs.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "ui/widgets.h"

namespace blt2::ui::screens {

constexpr float kPad = 22.0f;

// The whole window: the user's painting (aspect-filled) or, without it, the painted night arena (ui.rs paint_scene).
// Drawn on ImGui's background draw list so every window sits on top of it.
void background(Ctx& c);
// The same painting dimmed behind the side panels of the match layout, never over the DS picture.
void background_sides(Ctx& c, const UiRect& ds);

struct TitleIcon {
  Icon icon;
  ImU32 top, bottom;
};
struct Title {
  std::string back;
  std::optional<TitleIcon> icon;
  std::string title;
  std::string sub;
  std::optional<std::pair<Icon, std::string>> tag;
  float reserve = 0;   // [3.7 Y-MOBIL] mobile_chrome: points the title leaves free before the tag (a button the board puts there)
};
struct Chrome {
  Rect body;
  bool back = false;   // the back pill was clicked
  Rect back_rect;
};
// Header and title row of a sub-board; `top_buttons`: the name pill + Ayarlar (not on the settings pages).
Chrome chrome(Ctx& c, const Title& t, bool top_buttons, bool with_name, const char* back_id = "back",
              bool back_default_focus = false);
// `with_quit` (task E, Ana ekran only): the "Çıkış" pill (an icon when narrow) beside Ayarlar; never on the Switch
void top_buttons(Ctx& c, const Rect& content, float y, bool with_name, bool with_quit = false, bool with_replays = false);
// [v22-replay] the "Tekrarlar" pill (an icon button when narrow) with its right edge at `right`; returns its left edge.
// Ana ekran draws it in top_buttons (left of the name pill), the room board at its top right after a match.
float replays_pill(Ctx& c, float right, float y);

// "Kendi odanı kur" panel of LAN'da Oyna / İnternetten Oyna (ui.rs left_create_panel); `blocked` non-empty = Oda Kur
// off with that reason; `switch_note` = the Switch's greyed "Oda kur" with its short note. Returns the panel rect.
// [v3.1 LDN-7] `wireless`: LAN'da Oyna on "Lokal oyun" (the Switch's LDN; code name Kablosuz): "Lokal Oyun Odası Kur" and
// the Switch-only line (texts: ruling 139, LDN-7T).
// [3.5 SEC-8] the "Özel oda" toggle of the create panels (desktop and phone): label left, switch right; emits SetRoomPrivate
void private_toggle(Ctx& c, const Rect& r, bool internet, bool on);
struct RoomListState;   // [3.6 I-EKRAN] room_list.h: the list's state, shared with the phone board
Rect create_panel(Ctx& c, const Rect& body, bool internet, const RoomListState& s);

// [v3.1 LDN-7] three signal bars centred on `c` (`size` high): `level` 0..3 of them lit (UiRoomRow::link_level)
void paint_signal_bars(const Painter& p, ImVec2 c, int level, float size, ImU32 on, ImU32 off);

// [v3.1 LCAP] the key-delay ceiling stepper ("-" 83 ms "+", ruling 93) in `r` (height ~36): L in [lo, hi]; `id_suffix`
// names its two buttons (lcap_minus_<s>, lcap_plus_<s>). Emits SetRoomLcap (value = the new L, index = `index`) on a
// press; disabled draws the value only.
void lcap_stepper(Ctx& c, const Rect& r, const char* id_suffix, int l, int lo, int hi, bool enabled, int index);
// its width: two 36-pt buttons and the value (narrower in the narrow layout)
inline float lcap_stepper_w(const Ctx& c) { return 36 * 2 + (c.f.narrow ? 64.0f : 78.0f); }
// the stepper's range (app_api.h kLcapMin / kLcapMax; ruling 111: 33..150 ms)
constexpr int kUiLcapMin = 2, kUiLcapMax = 9;
// [v3.1 LCAP] the ms the stepper shows for L (one DS frame as 16.7 ms: 33, 50, 67, 83, 100, 117, 133, 150)
inline int lcap_shown_ms(int l) { return (l * 50 + 1) / 3; }

// [3.6 C-PAY-ODA, owner 7 Dec 2026] the room's "Yetişme payı" next to the ceiling: five cells Oyuncu | 0 | 1 | 2 | 4 in `r` (height
// ~36), segmented id "cush_<id_suffix>". Emits SetRoomCush (value -1 = Oyuncu, else the number; index = `index`: 0 the "Oda kur"
// panel, 1 the room). "Yetişme payı" is the approved Gelişmiş label (ruling 248); "Oyuncu" is the owner's word, its EN "Player" approved (ruling 278).
void room_cush_cells(Ctx& c, const Rect& r, const char* id_suffix, int cush, int index, bool touch = false);   // touch: 48 dp cells
// the label and a choice as text ("Oyuncu" or the number), for a member who cannot change it
const char* room_cush_label(const Ctx& c);
std::string room_cush_value(const Ctx& c, int cush);
// the width at which the five cells show every label whole
float room_cush_cells_need(const Ctx& c);

// [3.6 TURBO-BOMBA, owner 3 Dec 2026] the room's "Turbo bomba" switch (PROPOSED texts "Turbo bomba" / "Turbo bomb"; the owner approves later,
// ruling 289): label left, switch right, like "Özel oda"; hit id "turbo_<id_suffix>". Emits SetRoomTurbo (value kUiTurboHalfDefault = Açık, 0 = Kapalı;
// index = `index`: 0 the "Oda kur" panel, 1 the room). `enabled` false draws it without a hit (a member who cannot change it).
void turbo_toggle(Ctx& c, const Rect& r, const char* id_suffix, bool on, int index, bool enabled = true);
const char* turbo_label(const Ctx& c);
const char* turbo_value(const Ctx& c, bool on);   // "Açık" / "Kapalı"

// The room rows (name, host, 8 dots, n/8, İyi/Orta/Zayıf, Katıl / Dolu / Oyun sürüyor / Farklı sürüm), scrolled when
// they do not fit. `focus_first`: the first Katıl takes the board's default focus.
void room_rows(Ctx& c, const Rect& r, const std::vector<UiRoomRow>& rooms, bool join_busy, const char* id, bool focus_first);

// [3.6 I-EKRAN] what one room row says and offers, shared by the desktop row (room_row) and the phone row (mobile.cpp room_row_m);
// the layouts only place and size it. A new line or button of a room row goes here and shows on both.
struct RoomRowView {
  const char* blocked = nullptr;   // why "Katıl" is off ("Farklı sürüm", "Oyun sürüyor", "Dolu", "Desteklemiyor", "Yer yetmez"), else nullptr
  bool is_private = false;         // [3.5 SEC-8] a lock before the title
  std::string title;               // the room's name, "Özel oda" for a private room
  std::string host;                // "Kuran: X" / "Kodla katılınır", the ceiling, the free seats of "Yerine geç", "izleyen a/b"
  bool can_join = false;           // "Katıl" (or the blocked word) is pressable
  bool take = false;               // [BOT-1] "Yerine geç" stands where the blocked join button would
  bool can_take = false;
  std::string take_label;
  bool watch = false;              // [SEY-9] an "İzle" button
  bool can_watch = false;          // grey while the watch seats are full
};
RoomRowView room_row_view(const Ctx& c, const UiRoomRow& room, bool join_busy);
// the row's three actions (emit only; the caller checks the view's can_*)
void room_row_join(Ctx& c, const UiRoomRow& room);
void room_row_take(Ctx& c, const UiRoomRow& room);
void room_row_watch(Ctx& c, const UiRoomRow& room);

// A vertical list taller than its rect: an ImGui child window that scrolls (wheel, nav). `draw` paints in design
// points as if unscrolled, with its own Ctx (the child's draw list).
void scroll_area(Ctx& c, const Rect& r, const char* id, float content_h, const std::function<void(Ctx&)>& draw,
                 bool stick_to_bottom = false, bool scroll_now = false);

// [AND-FIX1] AND-QUIT: a full-frame layer for a modal card that is drawn after a scroll_area of the same window (the phone's Tab menu
// rows scroll in a child window). ImGui gives the hover to the topmost WINDOW under the finger, and a child window lies over its
// parent's items: a card button drawn in the parent, over the rows' rect, was never hovered, so a touch did nothing. The card is
// drawn in a later child (above the rows' child, as a window), with its own draw list. `draw` gets that layer's Ctx.
void card_layer(Ctx& c, const std::function<void(Ctx&)>& draw);

// The current problem card inline at the top of a list (LAN, İnternet, Oda, Ayarlar, Gelişmiş); returns its height or 0.
float inline_problem(Ctx& c, ImVec2 top_left, float w);
// The current problem card as an overlay over the board (Ana ekran, Parti, Kontroller): a scrim and the card.
void overlay_problem(Ctx& c, const Rect& over, float top);

std::string rtt_word(const Ctx& c, float rtt_ms);

// [v22-party] V22 online party: while UiPartyRoom::active, the strip at the top of the LAN / İnternet room list that says
// who comes along ("Bu bilgisayardan 3 kişi: Ayşe, Oyuncu 2, Oyuncu 3") with Vazgeç (PartyRoomCancel). Returns its
// height plus the gap below it, or 0 when inactive.
float party_room_banner(Ctx& c, ImVec2 top_left, float w);

}  // namespace blt2::ui::screens
