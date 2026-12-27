// app20/ui/screens/screens.h -- one function per board (owner: track B). Each reads the immutable UiFrameInput through
// the Ctx and appends UiActions; none has side effects. ui.cpp dispatches on in.state and owns the windows.
#pragma once

#include "ui/ctx.h"
#include "ui/bg_policy.h"   // [AND-11] BgCard
#include "ui/ui.h"   // [W1-QUIT] QuitCardInfo

namespace blt2::ui::screens {

void draw_home(Ctx& c);       // Ana ekran
void draw_party(Ctx& c);      // Bu Bilgisayarda Oyna
void draw_lan(Ctx& c);        // LAN'da Oyna (+ boş durum, Switch: Oda kur kapalı)
void draw_internet(Ctx& c);   // İnternetten Oyna (+ ilk adres, Kaydet, ulaşılamıyor)
void draw_room(Ctx& c);       // Oda: kurucu/katılan, durumlar A-D, dar, sohbet; Booting = "Açılıyor…"
void draw_settings(Ctx& c);   // Ayarlar
void draw_advanced(Ctx& c);   // Gelişmiş (+ Hakkında)
void draw_controls(Ctx& c);   // Kontroller (+ dinleme durumu)
void draw_about(Ctx& c);      // Hakkında: version, identity, licences (over Gelişmiş)
void draw_log(Ctx& c);        // log overlay (Günlüğü göster / debug cmd ui_logs)
void draw_setup(Ctx& c);      // [v3-pub] Kurulum: the player's own ROM + bios7/bios9 (desktop: pick / drop; Switch: SD paths)
void draw_voice(Ctx& c);      // [v3-voice] Sesli sohbet (Ayarlar > Sesli sohbet; desktop only)
void draw_events(Ctx& c);     // [3.5 EVT-UI] Etkinlikler: the event calendar of the internet server
void draw_leaders(Ctx& c);    // [3.7 W-LIDER] Liderlik Tablosu: the internet server's leaderboard
// [3.7 W-LIDER] the "Liderlik" button (İnternetten Oyna, desktop header and phone board); nothing while UiStats::available is off. Returns its width.
float leaders_button(Ctx& c, const Rect& r, bool icon_only);
void draw_servers(Ctx& c);    // [3.7 X-MASTER] Sunucular: the master's server list, the ping, a server's password
void draw_own_key(Ctx& c);    // [3.7 Z-ANAHTAR] Spiker: the player's own Claude key
void own_key_drop_typed();    // what was typed there goes
// [3.7 X-MASTER] "Sunucular" at the right end of `r` (İnternetten Oyna); 0 when not available. Returns the width it took.
float servers_button(Ctx& c, const Rect& r, bool icon_only);
// [3.5 EVT-UI] the line on Ana ekran (only drawn while UiEvents::available): the nearest event, a click opens Etkinlikler. Returns its height.
float events_home_line(Ctx& c, const Rect& r);
void draw_event_reminder(Ctx& c);   // [3.5 EVT-UI] the reminder card at an event's time (modal over a board)

// Whether the board shows the current problem itself (inline) or ui.cpp shows it as a modal card over it.
bool shows_problem_inline(AppState s);
// Whether the board has its own B / Esc handling (Room: B focuses "Odadan çık" first).
bool handles_back(AppState s);

// task E (U3-Q1): the UI-local quit confirmation, drawn in the modal window. `match_wording` adds the line that says
// what quitting does to the running match (quit_match_line); `return_id` is the ImGui id of the item that opened it
// (it gets the focus back on Vazgeç / B), 0 = the board's default. Only where quit_offered().
void open_quit_confirm(const Ctx& c, bool match_wording, unsigned int return_id);
// G06 fix F2: where the app offers its own quit. Desktop: everywhere task E put it. Switch: the Tab menu, Ayarlar and
// (SW-A2) Ana ekran, there opened only by the host's − hold; the Switch host maps Quit to the platform exit (hbmenu).
bool quit_offered(const UiFrameInput& in);
void draw_quit_confirm(Ctx& c);
// [W1-QUIT] the card's log record (ui::last_quit_card): draw_quit_confirm and the closings update it, never in prewarm
QuitCardInfo& quit_card_info();
void quit_card_closed_by_screen();   // on_state_change: the screen changed under an open card
// [3.5 YEREL-AD] the local guests' name sheet ("Adı değiştir"; UiFrameInput::guest_entry): a card over the Parti board and the room screen
void draw_guest_entry(Ctx& c);
// [3.5 SEC-8] the code card of a private room and the host's kick question (ui/screens/private_room.cpp)
void draw_join_code(Ctx& c);
void join_code_closed_by_screen();
void draw_kick_confirm(Ctx& c);
// [3.5 ODA-YETKI] the owner card (UiState::owner_card): the owner's choices, "{isim} oda sahibi olsun mu?", "Oda kapansın mı?". The Tab
// menu's "Odayı kapat" calls owner_card_close_asked (no question when the owner is alone in the room).
void draw_owner_card_layer(Ctx& c);
void owner_card_close_asked(Ctx& c, bool from_choices);
// [3.5 ODA-AT] ruling 253: the room host's kick list (owner card 4, ui/screens/room.cpp): a seat it may kick; whether there is one
bool room_kick_target(const Ctx& c, const UiMember& m);
bool room_kick_any(const Ctx& c);
// [3.5 UI-KUCUK] "Odadan çık" (room screen, Tab menu in a game): the close question first when leaving closes the room for others (LAN host)
void leave_room_asked(Ctx& c);
void rejoin_overlay(Ctx& c);   // [3.5 DONUS-DUGME] the red "Oyuna dön" on Ana ekran / LAN / İnternet
void draw_speed_card(Ctx& c);
// [AND-11] the card after the background (ui/bg_policy.h): returns true when "Tamam" or B closed it
bool draw_bg_card(Ctx& c, BgCard k);
// [3.5 SURUM-BILDIRIM] the "Yeni sürüm var" card (ui/screens/update_card.cpp): returns true when "Tamam" or B closed it
bool draw_update_card(Ctx& c);
// [AND-10] the microphone permission card of the phone (ui/voice_perm.h): kind 1 denied (ask again), 2 denied for good (settings); true when answered
bool draw_mic_card(Ctx& c, int kind);
void guest_entry_closed_by_screen();   // ui.cpp: the sheet is not drawn this frame (the next opening is a first frame again)
// "Oyun herkes için biter." (room host) / "Oyun diğerleri için sürer, karakterin yerinde durur." (room client) /
// "Oyunun kaydetmediği ilerleme kaybolur." (single player, party)
const char* quit_match_line(const Ctx& c);

}  // namespace blt2::ui::screens
