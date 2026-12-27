// app20/ui/screens/room_list.h -- [3.6 I-EKRAN] the content of LAN'da Oyna / İnternetten Oyna, shared by the desktop boards (lan.cpp,
// internet.cpp, common.cpp create_panel) and the phone / tablet-portrait board (mobile.cpp draw_lan_internet_mobile). What the board
// says and offers (the list's state, the create section's rows, texts and enabled flags, the empty message) is decided here once; each
// layout only places and sizes it. A new row of the create section or a new list state goes here and shows on both layouts.
#pragma once

#include <string>
#include <vector>

#include "ui/screens/common.h"

namespace blt2::ui::screens {

struct RoomListState {
  bool internet = false;
  // İnternetten Oyna
  bool address_form = false;   // first run, "Adresi değiştir", or a refused address: the form instead of the list
  bool connecting = false;     // the first poll of the server is out
  bool unreachable = false;
  // LAN'da Oyna
  bool no_link = false;         // [AND-8] the phone host says there is no Wi-Fi / Ethernet link (never set on a desktop host)
  bool local_problem = false;   // the problem card is the local-network permission / firewall card
  bool local_blocked = false;   // ... and the list waits for it (not when there is no link at all)
  bool wireless = false;        // [v3.1 LDN-7] the Switch's "Lokal oyun" list
  // the create section
  std::string blocked;          // why "Oda Kur" is off (shown under it), empty = not blocked
  bool busy = false;            // the room is being created
  bool join_busy = false;       // a join runs (Oda Kur and the rows' buttons wait)
  bool switch_note = false;     // this build cannot host this kind of room (the greyed button and its note)
  bool bios_lock = false;       // track D: no room without the real BIOS
  bool create_focus = false;    // Oda Kur takes the board's default focus (an empty list)
  // the list
  std::vector<UiRoomRow> rooms;   // İnternet: a room without its own round trip gets the server's
  size_t count = 0;               // the number beside the list's title (0 = none shown)
  const char* status = nullptr;   // the header's status word with a spinner ("Bağlanılıyor…", "Aranıyor"), or nullptr
};
RoomListState room_list_state(const Ctx& c, bool internet);

// The create section ("Kendi odanı kur"): its rows in order; the desktop panel and the phone rows draw the ones that are on.
struct CreateView {
  const char* desc = nullptr;          // the panel's sentence (the desktop panel; the phone has the header's sub line instead)
  std::string label;                   // "Oda Kur", "Lokal Oyun Odası Kur", "Kuruluyor…"
  bool enabled = false;
  const char* note_head = nullptr;     // switch_note: the Switch's own line ("Switch'te sonraki sürümde", "Switch odalara katılır"), else nullptr
  const char* note_body = nullptr;     // switch_note: "Bir bilgisayarın kurduğu odaya katılabilirsin."
  bool name_row = false;               // "Oda adı: …" with the pencil (not when blocked / switch_note)
  bool priv_row = false;               // [3.5 SEC-8] the "Özel oda" toggle
  bool priv_on = false;
  const char* priv_note = nullptr;     // "Odaya yalnızca kodu bilenler girer." while it is on
  bool lcap_row = false;               // [v3.1 LCAP] "Gecikme tavanı" and its stepper
  std::string lcap_advice;             // [B10] the last hosted match's suggestion, empty = none
  const char* win_note = nullptr;      // the Windows firewall line (LAN on Windows)
};
CreateView create_view(const Ctx& c, bool internet, const RoomListState& s);
// the create button's action
void create_room(Ctx& c, bool internet);

// The list's empty message (icon, title, sentence) and the LAN tips under it. `kind`: what the list shows instead of rows.
struct ListEmpty {
  enum class Kind { None, NoLink, Lan, Internet } kind = Kind::None;
  std::string title, body;
  std::vector<std::pair<Icon, std::string>> tips;   // LAN only: "Arkadaşının odası görünmüyor mu?"
};
// `secs_in_screen`: how long the LAN board has been open (the LAN message waits 10 s and a problem card)
ListEmpty list_empty(const Ctx& c, const RoomListState& s, double secs_in_screen);
const char* list_tips_title(const Ctx& c);
const char* list_title(const Ctx& c, bool internet);   // "Bulunan odalar" / "Açık odalar"
// the LAN board's seconds on screen (the app's count, else the board's own clock from its first frame)
double lan_seconds_in_screen(const Ctx& c);

}  // namespace blt2::ui::screens
