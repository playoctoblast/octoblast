// app20/ui/ctx.h -- what every board and overlay function gets (owner: track B): the frame's input, the action sink,
// the scale frame, a Painter on the board window, and the UI's own small persistent state (text buffers and
// view-only toggles such as "chat hidden", which the app never needs to know).
#pragma once

#include <array>
#include <map>
#include <string>
#include <vector>

#include "ui/bahis.h"
#include "ui/olum_matris.h"   // [3.5 OLUM-MATRIS]
#include "ui/paint.h"
#include "ui/ui_input.h"

// [KUCUK-TEMIZLIK 2, REV-4 of ANAHTAR-KARNE] test-hook strings: BLT2_TEST_TEXT(x) puts the string x into UiState::bahis_texts, which only
// tests/ui_host reads (ui::bahis_text_drawn). With BLT2_UI_TEST_HOOKS 0 (release packaging; app20/CMakeLists.txt option of the same name)
// the macro is ((void)0): the argument is not even evaluated, so no string is built per frame and the literals are not in the binary.
#ifndef BLT2_UI_TEST_HOOKS
#define BLT2_UI_TEST_HOOKS 0
#endif

namespace blt2::ui {

// UI-owned state that survives frames. Everything the app must know is emitted as a UiAction instead.
struct UiState {
  AppState last_state = AppState::Home;
  bool first_frame = true;
  bool want_default_focus = true;     // focus the board's default item (set on every board change)
  bool had_bg_card = false;           // [3.7 Q-KOL] the «Oyun duraklatıldı» card was up in the last frame
  bool had_problem = false;
  bool modal_was_open = false;

  // text fields (ImGui buffers; ids as in UiTextOverride)
  struct Field {
    // [CILA2-UI] W1-G04-CHAT127: 512 bytes (was 256): 120 Turkish letters are up to 240 bytes of UTF-8 plus the IME's room
    std::array<char, 512> buf{};
    std::string synced;               // last value taken from UiFrameInput (re-sync when it changes and the field is idle)
    bool active = false;
  };
  std::map<std::string, Field> fields;
  // [AND-KB] the text field that is being edited: this frame's (written by text_field) and last frame's (the lift reads it before
  // the board draws). Pixels are framebuffer pixels as drawn (with the lift), pt are design points before the lift.
  struct ActiveField {
    bool on = false;
    std::string name;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float pt_y0 = 0, pt_y1 = 0;
    float below_pt = 0;   // [3.7 Q-IOS3] the lift keeps this much under the field in sight too (its «Kaydet»)
  };
  ActiveField field_now, field_prev;
  float kb_lift_pt = 0;               // [AND-KB] how far the whole picture is lifted over the soft keyboard (design points)
  bool esc_closed_field = false;      // [AND-KB] this frame the Back key closed a field (and was not a back)
  // [AND-KB] the Switch's keyboard rule on a phone: a ready joiner is "not ready" while a room's text field is open and gets it back after
  bool typing_unready = false;
  std::string typing_room;
  float restore_left_s = 0;           // > 0: the restore is still being asked for (the lobby may drop one while busy)
  float restore_next_s = 0;
  std::map<std::string, uint32_t> override_serial;
  uint32_t debug_serial = 0;

  // view toggles (U2 kept these in the egui app struct)
  bool problem_detail_open = false;
  bool chat_hidden = false;
  bool chat_open_short = false;       // [3.6 C-PAY-ODA] a small phone room: the chat opened over the seats from its folded button
  size_t chat_seen = 0;
  uint32_t chat_serial_seen = 0;
  bool inet_edit = false;             // "Adresi değiştir": the address form over a saved address
  bool room_name_edit = false;        // "Oda adı" edited in place on the create panel
  bool show_port_help = false;
  bool show_logs = false;
  bool show_about = false;            // Gelişmiş > Hakkında
  int about_page = 0;                // 0 = Uygulama, 1 = the licence list, 2 + i = a component's text (screens/about.cpp)
  int about_return = 0;              // [3.7 V-LISANS] the text page the list comes back from: its scroll position and row
  float about_scroll = 0;
  unsigned about_product = 0;        // test hook: another platform's licence list (licences::kProduct*), 0 = this one's
  bool p1_pad_view = false;           // debug "ui p1pad on" (the app's controls.show_p1_pad wins when set)
  bool fps_detail = false;
  double lan_entered_at = -1;         // fallback for the 10 s empty state when the app sends no seconds_in_screen
  bool prewarm = false;               // drawing for ui::prewarm(): emit nothing, change nothing
  bool prewarm_board = false;         // [SONAN-35 RV-1] ... and this frame warms the Son An board (the other prewarm frames warm the players panel it replaces)
  unsigned int nav_target = 0;        // explicit neighbour requested by nav_link (ImGui id), taken when that item is drawn
  int nav_target_frame = 0;           // ... on a later frame, after ImGui applied its own move result
  // task E (U3-Q1): the "Uygulama kapatılsın mı?" card, UI-local (the app only ever sees the Quit it may end with)
  bool quit_confirm = false;
  int kick_frame = 0;                 // [3.5 SEC-8B] ImGui frame of a players-panel "At" click (the question waits for the Tab menu)
  int kick_slot = -1;                 // [3.5 SEC-8] the seat the host is asked about ("Oyuncu odadan atılsın mı?"); -1 = no question
  int owner_card = 0;                 // [3.5 ODA-YETKI] 0 none, 1 the owner's choices, 2 the hand-over question, 3 the close question,
                                      // [3.5 ODA-AT] 4 the "Oyuncu at" list (a pick asks the kick question)
  int owner_pick = -1;                // ... the lobby slot of the hand-over question
  int owner_card_back = 0;            // ... where B / Vazgeç of the close question / the kick list goes (1 = the choices, 0 = closed)
  bool owner_card_leave = false;      // [3.5 UI-KUCUK] the close question (3) was opened by "Odadan çık" of a LAN host: "Kapat" emits LeaveRoom
  bool quit_confirm_match = false;    // the Tab-menu wording: one line on what quitting does to the running match
  unsigned int quit_return_id = 0;    // the item that opened it gets the focus back on Vazgeç / B (0 = the board default)
  int quit_opened_frame = -1;         // [W1-QUIT] ImGui frame count of the opening (the card's pad shortcut waits one frame)
  // [v22-s1] V22-BGUARD card: open since the last frame; armed once the input that raised it is released (a pad's B is
  // also ImGui's Cancel: still held when the card appears, it must not answer "Hayır" by itself)
  bool leave_guard_open = false;
  bool leave_guard_armed = false;
  // [v22-party] Bu Bilgisayarda Oyna: "Odaya katıl / Oda kur" opened the LAN / İnternet choice in the bottom bar
  bool party_room_pick = false;
  // [3.5 EVT-UI] the Etkinlikler board: the "Yeni etkinlik" form's choices and the open "İptal et" question (UI-local; the app only ever sees EventCreate / EventCancel)
  bool evt_form = false, evt_form_init = false, evt_focus_title = false;
  int evt_day = 1, evt_minutes = 21 * 60;
  std::string evt_title, evt_note, evt_confirm;
  // [3.7 W-LIDER] the Liderlik board: the open "İstatistiklerimi sıfırla" question, the row opened for all its numbers (UI-local); and the
  // game whose scorecard went to the app (tracker serial, game serial) and since when the card of the current game shows
  bool lb_confirm = false;
  std::string lb_open;
  bool lb_show = false;         // [3.7 X-LIDERLIK] the row / question that just opened still has to scroll into view
  std::string lb_focus;         // ... the item that takes the pad's focus when it draws next (its name)
  unsigned int lb_first = 0;    // [3.7 T-CILASON 7] the board's first control as it was drawn last ("lb_on"; its id depends on the list scrolling or not)
  bool lb_note_low = false;     // ... the last request was the reset (its answer is written beside that button, not at the top)
  std::string lb_fell;          // ... the remembered sort key without a column that was already replaced by wins
  bool srv_pw_forget = false;   // [3.7 X-MASTER] the password panel's "Şifreyi hatırla" unticked (default: remember)
  bool own_key_ask = false;     // [3.7 Z-ANAHTAR] «Sil» asks
  uint32_t lb_sent_tracker = 0, lb_sent_game = 0;
  uint32_t lb_show_tracker = 0, lb_show_game = 0;
  double lb_show_at = -1;
  // [v3-voice] the Tab menu shows its voice page (UI-local: the app state stays MatchMenu, so a room match keeps running)
  bool players_menu = false;          // [3.5 SEC-8B] the Tab menu's "Oyuncular" page (the host's "At" in a running match)
  bool voice_menu = false;
  bool filter_menu = false;           // [3.7 Y-OYUNFILTRE] the Tab menu's "Görüntü filtresi" page
  // [v3-voice2] RV2-P1 / RV2-P6: this frame's place of the "Mikrofon açık" pill, set by open_mic_anchor() while a screen
  // draws (design points of a painter whose origin is open_mic_base) and cleared by ui::draw first; ui::draw paints the
  // pill last, there or at the screen's default place (widgets.h)
  bool open_mic_anchored = false;
  ImVec2 open_mic_at{0, 0};
  ImVec2 open_mic_base{0, 0};
  // ... and a board header's free span between the word mark and the top buttons (design points; set by the header
  // while it draws, cleared by ui::draw first; x1 <= x0 = not known), where a board's default place keeps the pill
  float header_free_x0 = 0, header_free_x1 = 0;
  Rect toast_row{};   // [3.7 Q-IOS5] where this frame's short message goes (the phone's Room screen, [3.7 T-CILASON 8] the mobile Party board; empty = the bottom of the window)
  // [v3.1 KARNE] the Oyun Karnesi: the game it was latched for, the seats' names seen while it ran (NS-6), and whether the
  // left panel shows the players list instead of the card on The Result
  uint32_t karne_game = 0;
  uint32_t karne_tracker = 0;   // [CILA-UI, CILA2UI-6] the session's tracker serial: a new session starts a new latch even when its first game is serial 1 again
  std::array<std::string, 8> karne_names{};
  std::array<bool, 8> karne_flip_logged{};   // [KARNE-CPU] the one log line per seat and game: a latched human name "CPU" would have replaced
  bool karne_players_view = false;
  // [v3.1 B13] Ölüler Bahsi: the picks of the match and the judged rounds (ui/bahis.h), the Tab menu's pick page
  BahisBoard bahis;
  bool bahis_menu = false;
  // [3.7 T-BAHIS-DIK] the pick page opened from the game itself (the strip's round button, the card): Geri goes back to the game, not to the
  // Tab menu; the frame of the request; the round and the time the button came (its short pulse)
  bool bahis_direct = false;
  int bahis_frame = 0;
  int bahis_btn_key = -1;
  double bahis_btn_at = 0;
  Rect bahis_card_at{};   // where this frame's bet card was drawn (narrow layout with a free band): a tap on it opens the page
  // ... an upright phone's notices lie over the picture: when the own slow mark came or grew, when the transfer's notice last changed
  int slow_lv = 0;
  double slow_at = -1e9;
  std::string durum_key;
  double durum_at = -1e9;
  // [3.6 DURUM-UYGULAMA] the board text last handed to the app (DurumAppPart) and the newest restore applied (UiDurum)
  std::string durum_part_sent;
  uint32_t durum_restore_seen = 0;
  std::array<BahisPadCursor, kMaxPlayers> bahis_pad{};   // [v3.1 BAHIS2] the direct pick's cursor of each local player (P1, guests)
  // [3.5 OLUM-MATRIS] "Kim kimi patlattı?" (ui/overlay/olum_matris.cpp): the card is up (a page of the Tab menu in a live game, a modal
  // card over a replay), whether it was opened directly (the button / the shortcut L3 or K: Geri closes the menu too) or from the Tab menu's row
  // (Geri goes back to the menu), the frame and time it opened (the request waits for the Tab menu; the cells' stagger, the crown's hop),
  // the Select tap, and the seats seen dropped in this game ("koptu" / "çıktı" stay on the row after the lobby forgot the member)
  bool matris_menu = false;
  bool hl_menu = false;   // [3.6 G-ONE-CIKAN-2] the «Öne çıkan anlar» card over a replay (replay/replay_highlights.cpp)
  bool clip_menu = false;   // [3.7 P-ANLAR] the settings window of «Paylaş» over a replay (the same layer, the same file); [3.7 P-VIDEO1] and of «Video oluştur»
  bool matris_direct = false;
  int matris_frame = 0;
  double matris_t0 = 0;
  std::string matris_shortcut_last;   // [KUCUK-2] the last shortcut's result ("open" | "ignored"), kept for the ui_host's text list
  int matris_autoclosed = 0;          // [KUCUK-2] cards closed by a round start (ui_host)
  MatrisRoundIn matris_in;   // [KUCUK-2] the tracker's round when the card opened (and now): a new round closes the card
  uint32_t matris_game = 0, matris_tracker = 0;
  std::array<uint8_t, 8> matris_gone{};   // 0 never, 1 dropped, 2 left
  std::vector<std::string> bahis_texts;   // [v3.1 BAHIS3] the bet texts drawn this frame (the note / card / result card), for the ui_host checks
  // [B1] menu sounds (ui.cpp raises the events at the end of draw): what this frame's widgets saw, and the focus tracking
  bool sfx_confirm = false;           // a hit() was clicked this frame (set by hit())
  bool sfx_back = false;              // back_pressed() was true this frame (set by back_pressed())
  unsigned int sfx_prev_focus = 0;    // ImGui's nav focus at the end of the last frame
  int sfx_quiet = 0;                  // frames left in which a focus change is a screen change, not a move (no sound)
};

UiState& state();
#if BLT2_UI_TEST_HOOKS
#define BLT2_TEST_TEXT(x) (state().bahis_texts.push_back(x))
#else
#define BLT2_TEST_TEXT(x) ((void)0)
#endif

struct Ctx {
  const UiFrameInput& in;
  std::vector<UiAction>& out;
  Frame f;
  Painter p;
  Lang lang = Lang::Tr;
  bool modal = false;                 // a card or overlay is open above the board: board widgets are disabled

  Ctx(const UiFrameInput& i, std::vector<UiAction>& o) : in(i), out(o) {}
  const char* T(const char* tr, const char* en) const { return lang == Lang::En ? en : tr; }
  const std::string& T(const UiText& t) const { return t.get(lang); }
  void emit(UiAction a) {
    if (!state().prewarm) out.push_back(std::move(a));
  }
  void emit(UiActionKind k, int value = 0, int index = -1, std::string text = {}, std::string text2 = {}) {
    emit(make_action(k, std::move(text), value, index, std::move(text2)));
  }
  double time() const { return in.timing.time_s; }
  // the whole window in design points
  Rect full() const { return Rect{0, 0, f.w, f.h}; }
};

// The centred content column (<= 1600 points, 40-point gutters, 20 on a narrow window). ui.rs content_rect.
inline Rect content_rect(const Ctx& c) {
  const float gutter = c.f.narrow ? 20.0f : 40.0f;
  const float w = std::min(c.f.w, 1600.0f) - 2.0f * gutter;
  const float x0 = c.f.w * 0.5f - w * 0.5f;
  return Rect{x0, 0, x0 + w, c.f.h};
}

// Display names: the room / party / settings name, Turkish letters kept; "Bomber1" when empty (U2).
inline std::string own_name(const UiFrameInput& in) {
  std::string n = in.settings.player_name;
  while (!n.empty() && n.back() == ' ') n.pop_back();
  while (!n.empty() && n.front() == ' ') n.erase(n.begin());
  return n.empty() ? std::string("Bomber1") : n;
}

}  // namespace blt2::ui
