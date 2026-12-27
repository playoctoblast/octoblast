// app20/ui/ui.cpp -- entry points, windows and state dispatch (owner: track B). No SDL, libnx or emulator calls here.
//
// Per frame: the background (painting, or dimmed side bands in a match), one full-window "board" window with the
// current board or the match overlay, and, when something is open over it (the Sorun card on boards that do not show
// it inline, Hakkında, the log, the Tab menu), a second "modal" window that takes the nav focus while the board's
// items are disabled. B / Esc goes back (or closes the open thing).
#include "ui/ui.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "imgui.h"
#include "imgui_internal.h"
#include "ui/licences/licence_data.h"   // [3.7 V-LISANS]
#include "ui/overlay/overlay.h"
#include "ui/replay/replay_ui.h"   // [v22-replay] Tekrarlar and the playback bar (task H)
#include "ui/screens/common.h"
#include "ui/screens/screens.h"
#include "ui/sonan/sonan.h"   // [B12] Son An prototype (TEST, BLT2_SONAN=1)
#include "ui/texture.h"
#include "ui/stick_nav.h"   // [DPAD-STICK]
#include "ui/net_activity.h"   // [AND-8]
#include "ui/app_lifecycle.h"   // [AND-11]
#include "ui/bg_policy.h"       // [AND-11]
#include "ui/voice_perm.h"      // [AND-10]
#include "ui/text_input_gate.h"   // [AND-KB]
#include "ui/screens/build_label.h"   // [3.5 SURUM-BILDIRIM]
#include "ui/update_notice.h"         // [3.5 SURUM-BILDIRIM]

namespace blt2::ui {

namespace {

bool g_ready = false;

constexpr ImGuiWindowFlags kFullFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing;

void apply_style() {
  ImGuiStyle& st = ImGui::GetStyle();
  ImGui::StyleColorsDark(&st);
  st.WindowPadding = ImVec2(0, 0);
  st.WindowBorderSize = 0;
  st.WindowRounding = 0;
  st.ChildBorderSize = 0;
  st.FrameRounding = 14;
  st.ItemSpacing = ImVec2(0, 0);
  st.Colors[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0);  // the design's yellow focus ring is drawn by the widgets
  st.Colors[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0);
  st.Colors[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
  st.Colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0);
  // fewer vertices on the many rounded shapes (default 0.30 px error): invisible at these sizes, ~a fifth less UI cost
  st.CircleTessellationMaxError = 0.60f;
  st.CurveTessellationTol = 1.50f;
}

// automation hooks of the U2 `ui` family that only change how the UI draws (UiDebugCmd)
void apply_debug_cmds(const UiFrameInput& in) {
  UiState& st = state();
  for (const UiDebugCmd& d : in.debug_cmds) {
    if (d.serial <= st.debug_serial) continue;
    st.debug_serial = d.serial;
    const bool on = d.arg != "off" && d.arg != "0";
    if (d.verb == "ui_notice_detail") st.problem_detail_open = on;
    else if (d.verb == "ui_inet_edit") st.inet_edit = on;
    else if (d.verb == "ui_logs") st.show_logs = on;
    else if (d.verb == "ui_about") st.show_about = on;
    else if (d.verb == "ui_about_page") {   // Hakkında (shots): "0" the app, "list" the licence list, or a component's id ("freebios")
      st.about_page = d.arg == "list" ? 1 : 0;
      for (int i = 0; i < licences::kComponentCount; ++i)
        if (d.arg == licences::kComponents[i].id) st.about_page = 2 + i;
    } else if (d.verb == "ui_about_product") st.about_product = unsigned(std::atoi(d.arg.c_str()));   // [3.7 V-LISANS] licences::kProduct* (shots)
    else if (d.verb == "ui_chat") st.chat_hidden = !on;
    else if (d.verb == "ui_p1pad") st.p1_pad_view = on;
    else if (d.verb == "ui_room_name") st.room_name_edit = on;
    else if (d.verb == "ui_fps_detail") st.fps_detail = on;
    else if (d.verb == "ui_party_pick") st.party_room_pick = on;   // [v22-party] the LAN / İnternet choice of the Parti bar
    else if (d.verb == "ui_voice_menu") st.voice_menu = on;   // [v3-voice] the Tab menu's voice page
    else if (d.verb == "ui_filter_menu") st.filter_menu = on;   // [3.7 Y-OYUNFILTRE] the Tab menu's "Görüntü filtresi" page
    else if (d.verb == "ui_players_menu") st.players_menu = on;   // [3.5 SEC-8B] the Tab menu's "Oyuncular" page (shots)
    else if (d.verb == "ui_kick") st.kick_slot = on ? std::atoi(d.arg.c_str()) : -1;
    else if (d.verb == "ui_owner_card") st.owner_card = on ? std::clamp(std::atoi(d.arg.c_str()), 1, 4) : 0;   // [3.5 ODA-YETKI] shots ([ODA-AT] 4 = the kick list)
    else if (d.verb == "ui_owner_pick") st.owner_pick = std::atoi(d.arg.c_str());   // [3.5 SEC-8B] the kick question of a lobby slot (shots)
    else if (d.verb == "ui_evt_form") {   // [3.5 EVT-UI] the "Yeni etkinlik" form open (shots)
      st.evt_form = on;
      st.evt_form_init = true;
      st.evt_day = in.events.default_day;
      st.evt_minutes = in.events.default_minutes;
    } else if (d.verb == "ui_evt_confirm") st.evt_confirm = on ? d.arg : std::string();   // [3.5 EVT-UI] the "Etkinlik iptal edilsin mi?" question of an event id
    else if (d.verb == "ui_evt_title") st.evt_title = d.arg;   // [3.5 EVT-UI] a typed title (shots)
    else if (d.verb == "ui_quit_confirm") {   // task E: on | match (the Tab-menu wording) | off
      st.quit_confirm = on && screens::quit_offered(in);   // G06 fix F2: the Switch's Tab menu and Ayarlar too
      st.quit_confirm_match = d.arg == "match";
      st.quit_return_id = 0;
      st.want_default_focus = true;
    }
  }
}

void on_state_change(AppState from, AppState to) {
  UiState& st = state();
  st.want_default_focus = true;
  if (to != AppState::Lan) st.lan_entered_at = -1;
  if (to != AppState::Internet) st.inet_edit = false;
  if (to != AppState::Lan && to != AppState::Internet) st.room_name_edit = false;
  if (to != AppState::Advanced) {
    st.show_about = false;
    if (from == AppState::Advanced) st.show_logs = false;
  }
  if (to != AppState::Controls) st.p1_pad_view = false;
  if (to != AppState::Party) st.party_room_pick = false;   // [v22-party]
  if (to != AppState::Events) {   // [3.5 EVT-UI] a fresh form and no open question the next visit
    st.evt_form = st.evt_form_init = st.evt_focus_title = false;
    st.evt_confirm.clear();
    st.evt_title.clear();
    st.evt_note.clear();
  }
  if (to != AppState::Leaders) {   // [3.7 W-LIDER] no open question or row the next visit
    st.lb_confirm = st.lb_show = st.lb_note_low = false;
    st.lb_open.clear();
    st.lb_fell.clear();
    st.lb_focus.clear();
  }
  if (from == AppState::OwnKey) st.own_key_ask = false, screens::own_key_drop_typed();   // [3.7 Z-ANAHTAR]
  if (to != AppState::Servers) st.srv_pw_forget = false;   // [3.7 X-MASTER] "Şifreyi hatırla" ticked again the next visit
  if (to != AppState::MatchMenu) st.voice_menu = st.players_menu = st.filter_menu = false;     // [v3-voice] the Tab menu opens on its first page
  if (from == AppState::MatchMenu) st.bahis_menu = st.bahis_direct = false;   // [3.7 T-BAHIS-DIK] however the menu was closed
  if (to != AppState::Match && to != AppState::MatchMenu) st.slow_lv = 0, st.durum_key.clear();   // ... the next match's notices start over
  if (to != AppState::Room && to != AppState::Booting) st.chat_hidden = false;
  if (to == AppState::Replays && from != AppState::Replays) replay::reset_state();   // [v22-replay] a fresh board state
  st.quit_confirm = false;   // task E: the confirmation belongs to the screen that opened it
  if (!(from == AppState::Match && to == AppState::MatchMenu)) st.kick_slot = -1;   // [3.5 SEC-8] likewise the host's kick question
  st.owner_card = 0;   // [3.5 ODA-YETKI] the owner card belongs to the screen (or the Tab menu) that opened it
                                                                                       // ([SEC-8B] the players panel's "At" asks it over the Tab menu)
  st.owner_card_leave = false;   // [3.5 UI-KUCUK]
  st.quit_return_id = 0;
}

bool is_board(AppState s) { return s != AppState::Match && s != AppState::MatchMenu; }

// [B1] the menu sound events of the last draw() (ui.h take_menu_sfx). At most four a frame; draw() starts them afresh.
constexpr int kSfxCap = 4;
UiSfxEvent g_sfx[kSfxCap];
int g_sfx_n = 0;
void sfx_raise(UiSfxEvent e) {
  if (g_sfx_n < kSfxCap) g_sfx[g_sfx_n++] = e;
}

// [v22-replay] the replay screens emit ReplayActions (task H); the app takes them as UiActions (one to one)
void replay_actions(Ctx& c, const std::vector<ReplayAction>& ra) {
  for (const ReplayAction& a : ra) {
    switch (a.kind) {
      case ReplayActionKind::None: break;
      case ReplayActionKind::Play: c.emit(UiActionKind::ReplayPlay, 0, -1, a.path); break;
      case ReplayActionKind::Pin: c.emit(UiActionKind::ReplayPin, 0, -1, a.path); break;
      case ReplayActionKind::Unpin: c.emit(UiActionKind::ReplayUnpin, 0, -1, a.path); break;
      case ReplayActionKind::Delete: c.emit(UiActionKind::ReplayDelete, 0, -1, a.path); break;
      case ReplayActionKind::Back: c.emit(UiActionKind::Back); break;
      case ReplayActionKind::TogglePause: c.emit(UiActionKind::ReplayTogglePause); break;
      case ReplayActionKind::SetSpeed: c.emit(UiActionKind::ReplaySetSpeed, a.value); break;
      case ReplayActionKind::NextRound: c.emit(UiActionKind::ReplayNextRound); break;
      case ReplayActionKind::Exit: c.emit(UiActionKind::ReplayExit); break;
      case ReplayActionKind::Export: c.emit(UiActionKind::ReplayExport, a.value, -1, a.path); break;   // [h265] [3.5 VIDEO-CERCEVE] value = the dialog's choice
      case ReplayActionKind::ExportCancel: c.emit(UiActionKind::ReplayExportCancel); break;
      case ReplayActionKind::ExportClose: c.emit(UiActionKind::ReplayExportClose); break;
      case ReplayActionKind::ServerTab: c.emit(UiActionKind::ServerReplayTab, a.value); break;   // [B5-2]
      case ReplayActionKind::ServerRefresh: c.emit(UiActionKind::ServerReplayRefresh); break;
      case ReplayActionKind::ServerOpen: c.emit(UiActionKind::ServerReplayOpen, 0, -1, a.path); break;
      case ReplayActionKind::ServerCancel: c.emit(UiActionKind::ServerReplayCancel); break;
      case ReplayActionKind::ServerClose: c.emit(UiActionKind::ServerReplayClose); break;
      case ReplayActionKind::ServerRetry: c.emit(UiActionKind::ServerReplayRetry); break;
      case ReplayActionKind::Share: c.emit(UiActionKind::ReplayShare, 0, -1, a.path); break;   // [3.7 P-YEREL]
      case ReplayActionKind::PrevRound: c.emit(UiActionKind::ReplayPrevRound); break;   // [DURUM-TEKRAR]
      case ReplayActionKind::HighlightsOpen: replay::highlights_toggle(true); break;   // [3.6 G-ONE-CIKAN-2] UI-only: the card
      case ReplayActionKind::Highlight: c.emit(UiActionKind::ReplayHighlight, a.value); break;
      case ReplayActionKind::Clip: c.emit(UiActionKind::ReplayClip, a.value); break;   // [3.7 P-KLIP]
      case ReplayActionKind::ClipShare: c.emit(UiActionKind::ReplayClipShare); break;
      case ReplayActionKind::ClipResume: c.emit(UiActionKind::ReplayClipResume); break;
      case ReplayActionKind::Analyse: c.emit(UiActionKind::ReplayAnalyse, a.value, -1, a.path); break;   // [3.7 P-ANALIZ]
      case ReplayActionKind::AnalyseCancel: c.emit(UiActionKind::ReplayAnalyseCancel); break;
      case ReplayActionKind::AnalyseClose: c.emit(UiActionKind::ReplayAnalyseClose); break;
      case ReplayActionKind::ServerKeep: c.emit(UiActionKind::ServerReplayKeep, 0, -1, a.path); break;   // [3.7 P-ANLAR]
      case ReplayActionKind::Summary: c.emit(UiActionKind::ReplaySummary, a.value, 0, a.path); break;   // [3.7 P-OZET]
      case ReplayActionKind::ServerSummary: c.emit(UiActionKind::ReplaySummary, a.value, 1, a.path); break;
    }
  }
}

void draw_replays_board(Ctx& c) {
  std::vector<ReplayAction> ra;
  replay::draw_replays(c, c.in.replay.list, ra);
  replay_actions(c, ra);
}

// a replay plays in Match: the players panel and the bar instead of the room panel (no Tab menu, the game gets no keys)
void draw_replay_match(Ctx& c) {
  std::vector<ReplayAction> ra;
  overlay::karne_update(c);   // [v3.1 KARNE] a replay's The Result shows the card too (drawn over the players list); [ANAHTAR-KARNE] before the bar: it starts the frame's ui_host text list, the players panel (drawn by the bar) writes into it
  replay::draw_replay_bar(c, c.in.replay.player, ra);
  replay_actions(c, ra);
  const overlay::Layout L = overlay::layout_for(c);
  if (L.wide) {
    // [CILA-UI] both panels; a replay has no menu. [3.6 I-EKRAN] the same placement decision as a match (overlay::karne_place)
    if (!overlay::draw_karne_slot(c, L, false) && overlay::karne_place(c, L) == overlay::KarnePlace::SidePanels && c.in.match.karne.show)
      overlay::draw_karne_pill(c, L);
    // [3.5 OLUM-MATRIS] "Kim kimi?" at the foot of the left panel (right of the card's pill when that is there)
    const char* kl = overlay::karne_pill_label(c);
    const float x0 = L.left.x0 + 16 + (kl != nullptr ? c.p.measure(Face::Black, 15, kl).x + 30 + 8 : 0.0f);
    overlay::draw_matris_chip(c, Rect{x0, L.left.y1 - 16 - 34, L.left.x1 - 16, L.left.y1 - 16});
  } else {
    overlay::draw_karne_slot(c, L, false);   // [3.7 Y-MOBIL] H-138: a narrow window's / a phone's replay shows the card over the picture too
  }
  overlay::draw_fps(c, L);
}

void draw_board(Ctx& c) {
  using namespace screens;
  switch (c.in.state) {
    case AppState::Home: draw_home(c); break;
    case AppState::Party: draw_party(c); break;
    case AppState::Lan: draw_lan(c); break;
    case AppState::Internet: draw_internet(c); break;
    case AppState::Settings: draw_settings(c); break;
    case AppState::Advanced: draw_advanced(c); break;
    case AppState::Controls: draw_controls(c); break;
    case AppState::Room:
    case AppState::Booting: draw_room(c); break;
    case AppState::Match:
    case AppState::MatchMenu:
      if (c.in.match.kind == MatchKind::Replay) draw_replay_match(c);   // [v22-replay]
      else overlay::draw_all(c);
      break;
    case AppState::Replays: draw_replays_board(c); break;   // [v22-replay]
    case AppState::Setup: draw_setup(c); break;   // [v3-pub]
    case AppState::Voice: draw_voice(c); break;   // [v3-voice]
    case AppState::Events: draw_events(c); break;   // [3.5 EVT-UI]
    case AppState::Leaders: draw_leaders(c); break;   // [3.7 W-LIDER]
    case AppState::Servers: draw_servers(c); break;   // [3.7 X-MASTER]
    case AppState::OwnKey: draw_own_key(c); break;    // [3.7 Z-ANAHTAR]
  }
}

// toasts over the full-screen boards: U2's short-lived pill at the bottom ("Adres kopyalandı.")
void board_toasts(Ctx& c) {
  if (c.in.toasts.empty()) return;
  const Painter& p = c.p;
  const UiToast& t = c.in.toasts.back();
  const float a = std::clamp(t.age_s * 6.0f, 0.0f, 1.0f) * std::clamp(t.ttl_s - t.age_s, 0.0f, 1.0f);
  if (a <= 0.01f) return;
  const Rect& over = state().toast_row;   // [3.7 Q-IOS5] the phone's room gives the pill a row of its own
  const bool placed = over.w() > 0;
  const ImU32 dot = t.kind == ToastKind::Good ? col::kGreen : t.kind == ToastKind::Info ? col::kAccent : rgb(255, 138, 61);
  // [3.7 T-CILASON 8] T2-1: on a phone or tablet every message that does not fit its line wraps, in the place its screen gave it too (growing upwards)
  if ((t.wrap || c.in.platform.mobile()) && p.measure(Face::Bold, 14, c.T(t.text)).x > (placed ? over.w() - 44 : c.f.w - 120)) {
    // [3.7 Q-IOS4] a wrapped card at the bottom, as wide as the screen allows: no word of it is cut
    const float w = std::min(placed ? over.w() : c.f.w - 24, 560.0f), lh = 14 * 1.3f;
    const float th = p.block_height(c.T(t.text), Face::Bold, 14, w - 44, lh), h = th + 18;
    const Rect r = Rect::xywh((placed ? over.cx() : c.f.w / 2) - w / 2, (placed ? over.y1 : c.f.h - 10) - h, w, h);
    p.rect_filled(r, 16, with_alpha(rgba(11, 16, 48, 236), a));
    p.rect_stroke(r, 16, 1.5f, with_alpha(col::kPanelBorder, a));
    p.circle_filled(ImVec2(r.x0 + 16, r.y0 + 9 + lh / 2), 5, with_alpha(dot, a));
    p.text_block(ImVec2(r.x0 + 28, r.y0 + 9), c.T(t.text), Face::Bold, 14, with_alpha(col::kText, a), w - 44, false, lh);
    return;
  }
  const std::string text = p.fit(c.T(t.text), Face::Bold, 14, placed ? over.w() - 44 : c.f.w - 120);
  const float w = p.measure(Face::Bold, 14, text).x + 44;
  const Rect r = placed ? Rect::xywh(over.cx() - w / 2, over.y0, w, over.h()) : Rect::xywh(c.f.w / 2 - w / 2, c.f.h - 42, w, 32);
  p.rect_filled(r, 16, with_alpha(rgba(11, 16, 48, 230), a));
  p.rect_stroke(r, 16, 1.5f, with_alpha(col::kPanelBorder, a));
  p.circle_filled(ImVec2(r.x0 + 16, r.cy()), 5, with_alpha(dot, a));
  p.text(ImVec2(r.x0 + 28, r.cy()), Align::LeftCenter, Face::Bold, 14, with_alpha(col::kText, a), text);
}

// [v3-voice2] RV2-P1 / RV2-P6 (ruling 75: a clear mark while the microphone is open): the one "Mikrofon açık" mark,
// painted last on ImGui's foreground list (above the board, any card, the Tab menu) on every frame it is shown
// (open_mic_shown: in a room, "Hep açık" in effect or its toggle held, and this device can talk). Its place: the one the
// screen gave it (open_mic_anchor: the room board, the players panel of a match or a replay), else the screen's default:
//   * a board (Tekrarlar, Ayarlar, Gelişmiş, Kontroller, Sesli sohbet, ...): the top centre, in the header row between
//     the logo and the top buttons;
//   * a match or a replay without a players panel (the narrow strips): the bottom of the left band, centred, mirroring
//     the menu button on the right; outside the DS picture. A band too narrow for the pill gets the two-line chip; only
//     a window with no band left for even that puts the chip over the picture's edge.
OpenMicMarkInfo g_open_mic_mark;

void draw_open_mic_mark(const Ctx& c, bool session) {
  g_open_mic_mark = OpenMicMarkInfo{};
  if (!open_mic_shown(c.in.voice)) return;
  const UiState& st = state();
  Ctx m(c.in, c.out);
  m.lang = c.lang;
  m.f = c.f;
  m.p = c.p;
  m.p.dl = ImGui::GetForegroundDrawList();
  m.p.base = ImVec2(0, 0);
  if (st.prewarm) (void)open_mic_two_line_size(m);   // ui::prewarm: the narrow chip's face size too (the alphabet pass)
  Rect r;
  int kind = 0;
  if (st.open_mic_anchored) {
    m.p.base = st.open_mic_base;
    r = paint_open_mic(m, st.open_mic_at.x, st.open_mic_at.y);
    kind = 1;
  } else if (!session) {
    // the window's centre, moved into the header's free span (between the word mark and the top buttons) when it fits
    const float w = open_mic_pill_width(m);
    float x = m.f.w * 0.5f - w * 0.5f;
    const bool fits = st.header_free_x1 - st.header_free_x0 >= w;
    if (fits) x = std::clamp(x, st.header_free_x0, st.header_free_x1 - w);
    // [MUI-1] a mobile header is a 48 pt row (centre 34): the pill sits in its free span, else just under the row
    r = paint_open_mic(m, x, m.f.mobile_small() ? (fits ? 34.0f : 68.0f) : 42.0f);
    kind = 2;
  } else if (m.f.portrait()) {
    // [MUI-1] a portrait window has no side band: the pill sits in the top strip, between the Adlar pill and the menu button
    const float w = open_mic_pill_width(m);
    const float x0 = 16.0f + 112.0f, x1 = m.f.w - 16.0f - 48.0f - 8.0f;
    const float x = std::clamp(m.f.w * 0.5f - w * 0.5f, x0, std::max(x0, x1 - w));
    r = paint_open_mic(m, x, 28.0f);
    kind = 3;
  } else if (m.f.mob == Mob::PhoneL) {
    // [MUI-1B] phone landscape: the bottom of the left band is the touch controller's (stick); the pill sits in the strip part above it,
    // in the Adlar pill's row, right of that pill (x = 20 + its width + 10; pulled left to end 8 pt before the picture when the band is narrow)
    const float w = open_mic_pill_width(m);
    const float band = overlay::layout_for(m).ds.x0;
    const float adlar_w = m.p.measure(Face::Bold, 16, m.T("Adlar", "Names")).x + 62;
    const float x = std::max(20.0f + adlar_w + 4.0f, std::min(20.0f + adlar_w + 10.0f, band - 8.0f - w));
    r = paint_open_mic(m, x, 32.0f);
    kind = 3;
  } else {
    const float band = overlay::layout_for(m).ds.x0;   // the left band (the DS picture is centred)
    const float w = open_mic_pill_width(m);
    if (band >= w + 16) {
      r = paint_open_mic(m, band * 0.5f - w * 0.5f, m.f.h - 32);
      kind = 3;
    } else {
      const float cw = open_mic_two_line_size(m).w();
      r = paint_open_mic(m, std::max(4 + cw * 0.5f, band * 0.5f), m.f.h - 12, true);
      kind = 4;
    }
  }
  const ImVec2 a = m.p.px(r.x0, r.y0), b = m.p.px(r.x1, r.y1);
  g_open_mic_mark = OpenMicMarkInfo{kind, a.x, a.y, b.x, b.y};
}

// [AND-KB] The text-input step, once per frame after everything is drawn: the platform's keyboard follows the edited field (start /
// stop through the sink, text_input_gate.h), a keyboard the system hid closes the field, and on a phone a ready joiner is "not ready"
// while a room's text field is open (the Switch's keyboard rule: the network keeps running, the seat does not say "ready" behind a
// keyboard that may hide the start of the match). The lift over the keyboard is computed at the top of draw().
TextInputGate g_text_gate;

void text_input_step(Ctx& c) {
  UiState& st = state();
  const UiFrameInput& in = c.in;
  if (st.prewarm) return;
  const bool want = st.field_now.on;
  const bool was = g_text_gate.active();
  const bool phone = in.platform.mobile();   // [3.7 Q-IOS3] iPhone and iPad too
  const float dt = std::clamp(in.timing.dt_s, 0.0f, 0.25f);
  const TextInputGate::Act act = g_text_gate.update(want, int(in.window.kb_inset_px), dt);
  const UiState::ActiveField& f = st.field_now;
  TextInputSink& sink = text_input_sink();
  const int fx = int(f.x0), fy = int(f.y0), fw = int(f.x1 - f.x0), fh = int(f.y1 - f.y0);
  if (act == TextInputGate::Act::Start) {
    if (sink.start) sink.start(fx, fy, fw, fh);
  } else if (act == TextInputGate::Act::Stop || act == TextInputGate::Act::CloseField) {
    if (act == TextInputGate::Act::CloseField) ImGui::ClearActiveID();   // the keyboard is gone: the field lets go (its text stays)
    if (sink.stop) sink.stop();
  } else if (want && was && sink.rect &&
             (fx != int(st.field_prev.x0) || fy != int(st.field_prev.y0) || fw != int(st.field_prev.x1 - st.field_prev.x0))) {
    sink.rect(fx, fy, fw, fh);
  }
  if (!phone) return;
  // "not ready" while typing in a room
  const UiRoom& room = in.room;
  const bool mine = room.present && room.my_slot >= 0 && room.my_slot < int(room.members.size());
  const bool me_ready = mine && room.members[size_t(room.my_slot)].ready;
  if (want && !was && mine && !room.i_am_host && me_ready && room.phase == RoomPhase::Lobby) {
    c.emit(UiActionKind::SetReady, 0);
    st.typing_unready = true;
    st.typing_room = room.room_id;
    st.restore_left_s = 0;
  }
  if (!want && was && st.typing_unready) {   // the field closed: ask for "ready" back (only in the same room)
    st.typing_unready = false;
    if (mine && room.room_id == st.typing_room && !room.i_am_host && !me_ready) {
      c.emit(UiActionKind::SetReady, 1);
      st.restore_left_s = 3.0f;   // the lobby drops a ready change while its one job is busy: ask again until it shows
      st.restore_next_s = 0.5f;
    }
  } else if (st.restore_left_s > 0) {
    st.restore_left_s -= dt;
    st.restore_next_s -= dt;
    if (!mine || room.room_id != st.typing_room || me_ready || want) {
      st.restore_left_s = 0;
    } else if (st.restore_next_s <= 0) {
      c.emit(UiActionKind::SetReady, 1);
      st.restore_next_s = 0.5f;
    }
  }
}

}  // namespace

OpenMicMarkInfo last_open_mic_mark() { return g_open_mic_mark; }

SonanInputShield sonan_input_shield() { return sonan::input_shield(); }
QuitCardInfo last_quit_card() { return screens::quit_card_info(); }   // [W1-QUIT]

namespace {
UpdateNoticeOnce& update_once() {   // [3.5 SURUM-BILDIRIM] once per app start (the process)
  static UpdateNoticeOnce o;
  return o;
}
UpdateCardInfo g_update_card;
}  // namespace
UpdateCardInfo last_update_card() { return g_update_card; }
std::string last_focus_name() { return focus_name(); }   // [W5-CILAUI]
int bahis_pad_cursor(int local) { return local >= 0 && local < kMaxPlayers ? state().bahis_pad[size_t(local)].cursor() : -1; }   // [v3.1 BAHIS2]
std::string bahis_judged_json(uint32_t game) { return state().bahis.judged_json(game); }   // [3.6 D-KAHIN]

bool bahis_text_drawn(const std::string& part) {   // [v3.1 BAHIS3] (test builds only: always false when BLT2_UI_TEST_HOOKS is 0)
  for (const std::string& t : state().bahis_texts)
    if (t.find(part) != std::string::npos) return true;
  return false;
}

int take_menu_sfx(UiSfxEvent* out, int cap) {   // [B1]
  int n = 0;
  for (; n < g_sfx_n && n < cap; ++n) out[n] = g_sfx[n];
  g_sfx_n = 0;
  return n;
}

// [PAD-NIN] the default pad layout is Nintendo BY POSITION (owner, 17 Nov 2026): the right face button (SDL B: Xbox B, PlayStation
// Circle) confirms, the bottom one (SDL A: Xbox A, PlayStation Cross) goes back. The SDL2 backend feeds ImGui's FaceDown (the
// Activate / confirm key) from SDL's south button and FaceRight (Cancel) from the east one; where the host asks for it
// (InitInfo::pad_face_swap: the desktop, Android and iOS hosts; the Switch and PS4 hosts feed ImGui themselves, already by position)
// the two keys trade places before ImGui reads them. Two context hooks: at the start of NewFrame the two keys'
// records and this frame's queued events are exchanged, at the end of EndFrame the records are put back, so the backend's own
// "did it change" test (it compares the new state with the key's record) keeps seeing the raw buttons of its own frames.
namespace {
bool g_face_swap = false;
bool g_face_swapped = false;
ImU32 g_face_last_event = 0;   // events up to this id were exchanged already (a trickled event stays queued for the next frame)
ImGuiContextHook g_face_pre, g_face_post;

void swap_face_records(ImGuiContext* g) {
  std::swap(*ImGui::GetKeyData(g, ImGuiKey_GamepadFaceDown), *ImGui::GetKeyData(g, ImGuiKey_GamepadFaceRight));
}

void face_pre(ImGuiContext* g, ImGuiContextHook*) {
  if (!g_face_swap || g_face_swapped) return;
  swap_face_records(g);
  g_face_swapped = true;
  for (ImGuiInputEvent& e : g->InputEventsQueue) {
    if (e.EventId <= g_face_last_event) continue;
    g_face_last_event = std::max(g_face_last_event, e.EventId);
    if (e.Type != ImGuiInputEventType_Key) continue;
    if (e.Key.Key == ImGuiKey_GamepadFaceDown) e.Key.Key = ImGuiKey_GamepadFaceRight;
    else if (e.Key.Key == ImGuiKey_GamepadFaceRight) e.Key.Key = ImGuiKey_GamepadFaceDown;
  }
}

void face_post(ImGuiContext* g, ImGuiContextHook*) {
  if (!g_face_swapped) return;
  swap_face_records(g);
  g_face_swapped = false;
}
}  // namespace

void set_pad_face_swap(bool on) { g_face_swap = on; }

bool init(const InitInfo& info, std::string* error) {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  g_face_swap = info.pad_face_swap;   // [PAD-NIN]
  g_face_swapped = false;
  g_face_last_event = 0;
  g_face_pre.Type = ImGuiContextHookType_NewFramePre;
  g_face_pre.Callback = face_pre;
  g_face_post.Type = ImGuiContextHookType_EndFramePost;
  g_face_post.Callback = face_post;
  ImGui::AddContextHook(ImGui::GetCurrentContext(), &g_face_pre);
  ImGui::AddContextHook(ImGui::GetCurrentContext(), &g_face_post);
  io.IniFilename = nullptr;  // no imgui.ini next to the app
  io.LogFilename = nullptr;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.ConfigNavCursorVisibleAuto = true;
  apply_style();
  // A roomy atlas from the start: when ImGui 1.92's dynamic atlas fills up it discards every baked size unused for two
  // frames (the pre-warmed ones included) and repacks, a multi-ms hitch in the middle of a match. 2048x2048 RGBA
  // (16 MiB) holds every size of the boards and the overlay at 2560x1440 (measured: the default grew to 1024x2048).
  io.Fonts->TexMinWidth = 2048;
  io.Fonts->TexMinHeight = 2048;
  std::string ferr, berr;
  const bool fonts_ok = load_fonts(info.assets_dir, &ferr);
  const bool bg_ok = load_background(info.assets_dir, &berr);
  if (error != nullptr) *error = ferr + (ferr.empty() || berr.empty() ? "" : "; ") + berr;
  state() = UiState();
  ui_mobile_state().enabled = info.platform.mobile();   // [MUI-1] before the first draw()
  ui_mobile_state().dpi = info.dpi_scale > 0 ? info.dpi_scale : 1.0f;
  g_ready = true;
  return fonts_ok && bg_ok;
}

namespace {
BgPolicy& bg_policy() {   // [AND-11]
  static BgPolicy p;
  return p;
}
void bg_card_closed(BgCard k) {
  bg_policy().dismiss();
  std::fprintf(stderr, "[ui] bg: card %s closed\n", bg_card_name(k));
}
}  // namespace

void draw(const UiFrameInput& in, std::vector<UiAction>& out) {
  if (!g_ready) {
    g_open_mic_mark = OpenMicMarkInfo{};   // [v3-voice2] nothing drawn: no mark (the hosts' heartbeat fails closed)
    return;
  }
  UiState& st = state();
  g_sfx_n = 0;                                          // [B1] menu sounds: this frame's events start empty
  widgets_begin_frame();                                // [W5-CILAUI]
  st.field_prev = st.field_now;                         // [AND-KB] the edited field of the last frame (the lift reads it)
  st.field_now = UiState::ActiveField{};
  st.esc_closed_field = false;
  st.sfx_confirm = st.sfx_back = false;
  const size_t sfx_n0 = out.size();
  const bool sfx_screen_changed = st.first_frame || in.state != st.last_state;
  st.open_mic_anchored = false;   // [v3-voice2] RV2-P1: a screen places it again this frame (open_mic_anchor)
  st.header_free_x0 = st.header_free_x1 = 0;
  st.toast_row = Rect{};
  Ctx c(in, out);
  c.lang = in.settings.language;
  c.f = frame_for(in.window.fb_w, in.window.fb_h, ui_dpi(in.window));
  c.p.S = c.f.px;
  {   // [AND-KB] the soft keyboard is up and the field being edited would sit under it: the whole picture is lifted so that the field
      // ends 10 points above the keyboard (never so far that the field's own top leaves the window). Layout A and C, every field.
    float lift = 0;   // pixels
    if (in.window.kb_inset_px > 1.0f && st.field_prev.on && !st.prewarm) {
      const float prev = st.kb_lift_pt * c.p.S;   // the field was drawn this far up already: its place without the lift
      const float y0 = st.field_prev.y0 + prev, y1 = st.field_prev.y1 + prev + st.field_prev.below_pt * c.p.S;
      const float limit = float(in.window.fb_h) - in.window.kb_inset_px - 10.0f * c.p.S;
      lift = std::max(0.0f, y1 - limit);
      lift = std::min(lift, std::max(0.0f, y0 - 6.0f * c.p.S));
    }
    st.kb_lift_pt = lift / c.p.S;
    c.p.base.y = -lift;
  }
  ui_mobile_sync(in);   // [MUI-1] the process-wide mobile switch (default_ds_rect) follows the frame
  if (in.platform.mobile()) c.f.mob = mobile_class(in.window.fb_w, in.window.fb_h, ui_dpi(in.window));
  if (st.first_frame || in.state != st.last_state) {
    on_state_change(st.last_state, in.state);
    st.last_state = in.state;
    st.first_frame = false;
  }
  apply_debug_cmds(in);   // after the state change (task E): a hook sent with the screen change applies to the new screen
  sonan::frame(in, st.prewarm);   // [B12] the Son An recorder's step (a no-op while the switch is off)
  if (bool(in.problem) != st.had_problem) {
    st.had_problem = bool(in.problem);
    st.want_default_focus = true;
    if (!in.problem) st.problem_detail_open = false;
  }
  {   // [DPAD-STICK] the SDL2 backend runs the left stick as a D-pad in the menus of the desktop and Android hosts (stick_nav.h)
    const PlatformKind pk = in.platform.kind;
    const bool played = in.state == AppState::Match || in.state == AppState::Booting;
    stick_nav_enabled().store(!st.prewarm && pk != PlatformKind::Switch && pk != PlatformKind::Ps4 && !in.platform.is_switch && !played,
                              std::memory_order_relaxed);
  }
  {   // [AND-8] the mobile host's radio locks follow the screen (ui/net_activity.h)
    NetActivity a = NetActivity::None;
    if (in.state == AppState::Lan) a = NetActivity::Search;
    else if (in.state == AppState::Room) a = NetActivity::Room;
    else if ((in.state == AppState::Booting || in.state == AppState::Match || in.state == AppState::MatchMenu) && in.match.kind == MatchKind::Room)
      a = NetActivity::Room;
    ui_net_activity().store(int(a), std::memory_order_relaxed);
  }
  // [AND-11] the mobile host's background policy (ui/bg_policy.h): inert until the host reports a background
  BgPolicy& s_bg = bg_policy();
  BgCard bg_card_now = BgCard::None;
  if (!st.prewarm) {
    ui_session_shown().store(is_session_state(in.state), std::memory_order_relaxed);
    ui_room_held().store(in.room.present || (is_session_state(in.state) && in.match.kind == MatchKind::Room), std::memory_order_relaxed);   // [3.7 Q-IOS1]
    const BgView bv = bg_view(in, ui_app_background().load(std::memory_order_relaxed), ui_app_background_seq().load(std::memory_order_relaxed));
    const unsigned ep0 = s_bg.episodes();
    const bool away0 = s_bg.away();
    const BgOut bo = s_bg.step(bv);
    if (s_bg.episodes() != ep0)
      std::fprintf(stderr, "[ui] bg: the app went to the background (screen %s, room %d, match kind %d, own LAN server %d)\n", to_string(in.state),
                   in.room.present ? 1 : 0, int(in.match.kind), in.advanced.lan_server_running ? 1 : 0);
    for (int i = 0; i < bo.n; ++i) {
      c.emit(bo.action[i]);
      std::fprintf(stderr, "[ui] bg: %.1f s away on %s: %s\n", s_bg.away_s(), to_string(in.state), to_string(bo.action[i]));
    }
    if (away0 && !s_bg.away()) std::fprintf(stderr, "[ui] bg: back on screen after %.1f s (screen %s, card %s)\n", s_bg.away_s(), to_string(in.state), bg_card_name(s_bg.card(bv)));
    // a card nobody closed goes when the game screen runs again (Devam in the paused game's menu, a new match): it would be stale
    // the card belongs to the screen it came back to: another screen (a new room, a list, Ana ekran) closes it as well
    static AppState s_card_screen = AppState::Home;
    static bool s_card_up = false;
    const BgCard pending = s_bg.card(bv);
    if (pending == BgCard::None) {
      s_card_up = false;
    } else if (!s_card_up) {
      s_card_up = true;
      s_card_screen = in.state;
    } else if (in.state != s_card_screen && !(s_card_screen == AppState::MatchMenu && in.state == AppState::Match)) {
      bg_card_closed(pending);
    }
    if (!s_bg.away() && in.state == AppState::Match && s_bg.card(bv) != BgCard::None) bg_card_closed(s_bg.card(bv));
    bg_card_now = s_bg.card(bv);
  }
  // [AND-10] the phone's microphone permission: "voice switched on" (off -> on in the settings) is the first time it is asked; the card
  // (host -> UI) over a board or the Tab menu. Inert on every other platform (the host never sets it).
  static int s_voice_on_prev = -1;
  if (!st.prewarm) {
    const int on_now = in.voice.available && in.voice.enabled ? 1 : 0;
    if (s_voice_on_prev == 0 && on_now == 1) ui_voice_perm_wish().store(4);
    s_voice_on_prev = on_now;
  }
  const int mic_card_now = in.voice.available ? ui_voice_perm_card().load(std::memory_order_relaxed) : 0;
  const bool session = is_session_state(in.state) && in.state != AppState::Booting;
  if (!session) screens::background(c);
  else screens::background_sides(c, in.match.ds_rect.w > 0 ? in.match.ds_rect : default_ds_rect(in.window.fb_w, in.window.fb_h));

  const bool problem_modal = in.problem && !session && !screens::shows_problem_inline(in.state);
  const bool about = in.state == AppState::Advanced && st.show_about;
  const bool logs = st.show_logs && !session;
  const bool menu = in.state == AppState::MatchMenu;
  const bool quit_confirm = st.quit_confirm && screens::quit_offered(in);   // task E (U3-Q1), G06 fix F2
  const bool leave_guard = overlay::leave_guard_open(c);                  // [v22-s1] V22-BGUARD
  if (!leave_guard) st.leave_guard_open = false;
  // [3.5 EVT-UI] an event's time has come: the reminder card over any board (never in a match; the app waits for the next board)
  const bool evt_card = in.events.available && in.events.reminder && !session && !problem_modal && !about && !logs && !quit_confirm;
  // [3.5 YEREL-AD] a local guest's name sheet, over the Parti board or the room screen (the app owns it and closes it when the screen goes)
  const bool guest_card = in.guest_entry.open && !session && !problem_modal && !about && !logs && !quit_confirm && !evt_card &&
                          (in.state == AppState::Party || in.state == AppState::Room);
  if (!guest_card) screens::guest_entry_closed_by_screen();
  // [3.5 SEC-8] the code card of a private room (the app owns it) and the host's kick question (UI-local), over a list board / the room
  const bool code_card = in.join_code.open && !session && !problem_modal && !about && !logs && !quit_confirm && !evt_card && !guest_card;
  if (!code_card) screens::join_code_closed_by_screen();
  // [SEC-8B] ruling 192: also over the Tab menu of a running room match (the same question, the same card)
  const bool kick_card = st.kick_slot >= 0 && in.room.can_kick && in.room.members[size_t(std::min(st.kick_slot, kMaxPlayers - 1))].present &&
                         ((in.state == AppState::Room && !session && !problem_modal && !about && !logs && !quit_confirm && !evt_card && !guest_card && !code_card) ||
                          (in.state == AppState::MatchMenu && in.match.kind == MatchKind::Room && !quit_confirm));
  if (st.kick_slot >= 0 && !kick_card && !st.prewarm) {
    if (in.state == AppState::Match) {   // [SEC-8B] the panel's chip asked: the Tab menu follows within a few frames, else the question lapses
      if (ImGui::GetFrameCount() - st.kick_frame > 20) st.kick_slot = -1;
    } else if (in.state != AppState::Room || !in.room.can_kick) {
      st.kick_slot = -1;
    }
  }
  // [3.5 ODA-YETKI] the owner card: over the room screen (choices, hand-over and close questions) or over the Tab menu of a running
  // room game (the close question only); it lapses when the room is no longer this device's to close
  const bool owner_card = st.owner_card > 0 &&
                          (in.room.can_close || (st.owner_card_leave && in.room.leave_closes) ||   // [3.5 UI-KUCUK] or a LAN host's leave question
                           (st.owner_card == 4 && in.room.can_kick)) &&   // [3.5 ODA-AT] or any room host's kick list
                          ((in.state == AppState::Room && !session && !problem_modal && !about && !logs && !quit_confirm && !evt_card && !guest_card &&
                            !code_card && !kick_card) ||
                           (in.state == AppState::MatchMenu && in.match.kind == MatchKind::Room && st.owner_card == 3 && !quit_confirm && !kick_card));
  if (st.owner_card > 0 && !owner_card && !kick_card && !st.prewarm) st.owner_card = 0;   // [3.5 ODA-AT] the kick question over the list keeps it
  // [3.5 HIZ-KAPI] the speed-test card (the app owns it): over any board that is not a match, before the other cards
  const bool speed_card = in.speed.stage != 0 && !session && !menu;
  // [AND-11] back from the background: what happened meanwhile (UI-local), over a board or the paused game's Tab menu, after any app card
  const bool bg_card = bg_card_now != BgCard::None && (menu || !session) && !problem_modal && !about && !logs && !quit_confirm && !leave_guard &&
                       !evt_card && !guest_card && !code_card && !kick_card && !owner_card && !speed_card;
  // [3.5 OLUM-MATRIS] "Kim kimi patlattı?" over a replay (a live game shows it as a page of the Tab menu)
  const bool mic_card = mic_card_now != 0 && (menu || !session) && !problem_modal && !about && !logs && !quit_confirm && !leave_guard && !evt_card &&
                        !guest_card && !code_card && !kick_card && !owner_card && !speed_card && !bg_card;   // [AND-10]
  // [3.7 Q-KOL] this card comes up over a menu that is already open (the app paused while it was away): its button takes the focus from the row below,
  // which it disables, and the menu's own first row gets it back; before, a pad's confirm button did nothing until a direction was pressed
  if (!st.prewarm && bg_card != st.had_bg_card) st.had_bg_card = bg_card, st.want_default_focus = true;
  const bool matris_card = overlay::matris_replay_open(c) && !bg_card && !mic_card;
  // [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» over a replay (closed whenever no replay plays)
  if (st.hl_menu && !(in.state == AppState::Match && in.match.kind == MatchKind::Replay) && !st.prewarm) st.hl_menu = false;
  const bool hl_card = replay::highlights_open(c) && !bg_card && !mic_card && !matris_card;
  // [3.5 SURUM-BILDIRIM] "Yeni sürüm var": once per app start, over a board (never in a game, never over another card), from the first
  // frame an internet server's announced build is above this app's own one until "Tamam" / B closes it
  const bool update_newer = screens::update_newer(c);
  const bool update_card = update_once().show(update_newer) && !session && !menu && !problem_modal && !about && !logs && !quit_confirm &&
                           !leave_guard && !evt_card && !guest_card && !code_card && !kick_card && !owner_card && !speed_card && !bg_card &&
                           !mic_card && !matris_card && !hl_card;
  if (!st.prewarm) {
    if (update_card && !g_update_card.up && g_update_card.shown == 0)
      std::fprintf(stderr, "[ui] update: card shown (version %s, build %u, own build %s, screen %s)\n", in.update.version.c_str(),
                   unsigned(in.update.build), screens::own_build_number(c).c_str(), to_string(in.state));
    if (update_card && !g_update_card.up) g_update_card.shown += 1;
    g_update_card.newer = update_newer;
    g_update_card.up = update_card;
  }
  const bool modal = problem_modal || about || logs || menu || quit_confirm || leave_guard || evt_card || guest_card || code_card || kick_card ||
                     owner_card || speed_card || bg_card || mic_card || matris_card || hl_card || update_card;

  // [W5-CILAUI] Q-1: a touch or a click on empty space hides ImGui's navigation cursor, and while it is hidden a pad's A activates
  // nothing (ImGui reads it before this frame is drawn); only a D-pad press brought the cursor back. On every board and card the
  // A press now brings the cursor back itself (the focus ring shows where the pad is; the next A acts on it), so no press falls
  // into the void. Not in a match's own screen (the game keeps its A), not while a field is edited, and not on the quit card,
  // whose A answers Vazgeç (W1-QUIT). A touch still hides the ring again, so touch players never see it.
  if (!nav_cursor_visible() && (!session || modal) && !quit_confirm && !st.prewarm && ImGui::GetActiveID() == 0 &&
      ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false)) {
    ImGui::SetNavCursorVisible(true);
    if (ImGui::GetFocusID() == 0) st.want_default_focus = true;   // nothing was focused: the board's default item
  }
  const ImVec2 size(float(in.window.fb_w), float(in.window.fb_h));
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(size);
  ImGui::Begin("##board", nullptr, kFullFlags | ImGuiWindowFlags_NoBringToFrontOnFocus);
  c.p.dl = ImGui::GetWindowDrawList();
  c.modal = modal;
  draw_board(c);
  if (!session && !modal && (in.state == AppState::Home || in.state == AppState::Lan || in.state == AppState::Internet)) screens::rejoin_overlay(c);   // [3.5 DONUS-DUGME]
  if (session && in.problem) {
    // during a match nothing can be clicked (the game owns the keys): the card is shown, the app acts on it. It goes
    // over the right panel, never over the DS picture; only a window without side panels puts it on top.
    const overlay::Layout L = overlay::layout_for(c);
    if (L.wide) {
      screens::inline_problem(c, ImVec2(L.right.x0 + 6, L.right.y0 + 56), L.right.w() - 12);
    } else {
      const float w = std::min(560.0f, c.f.w - 40);
      screens::inline_problem(c, ImVec2(c.f.w / 2 - w / 2, 80), w);
    }
  }
  if (is_board(in.state) && !modal && st.want_default_focus) {
    // boards without a default item: the back pill (pads start from a known place)
    ImGui::SetFocusID(ImGui::GetID("back"), ImGui::GetCurrentWindow());
    ImGui::SetNavCursorVisible(true);
    st.want_default_focus = false;
  }
  // [v3-pub] the first-run Kurulum has no way back (nothing behind it yet): B / Esc do nothing there
  const bool setup_first = in.state == AppState::Setup && in.setup.first_run;
  const bool inline_card = in.problem && screens::shows_problem_inline(in.state) && in.state != AppState::Booting;
  if (is_board(in.state) && !modal && inline_card && back_pressed()) {
    // [DPAD-1] D-15: B closes the card standing on the list (the Home card already did); the screen stays
    c.emit(UiActionKind::ProblemDismiss);
  } else if (is_board(in.state) && !modal && !screens::handles_back(in.state) && in.state != AppState::Home && !setup_first && back_pressed()) {
    if (in.state == AppState::Party && st.party_room_pick) {   // [v22-party] B closes the LAN / İnternet choice first
      st.party_room_pick = false;
      st.nav_target = ImGui::GetID("party_room");   // the opener gets the focus back (widgets.cpp hit)
      st.nav_target_frame = ImGui::GetFrameCount();
    } else {
      c.emit(UiActionKind::Back);
    }
  }
  // task E (U3-Q1): Esc / B on Ana ekran asks before quitting (on the Switch B stays "back", HOME is the platform's exit)
  if (in.state == AppState::Home && !modal && !in.platform.is_switch && back_pressed()) screens::open_quit_confirm(c, false, 0);
  // SW-A2: on the Switch the host's − hold (0.6 s, as the Tab menu in a match) asks the same question on Ana ekran
  if (in.state == AppState::Home && !modal && pad_only(in.platform) && in.input.quit_chord) screens::open_quit_confirm(c, false, 0);
  if (is_board(in.state) && !modal) board_toasts(c);
  if (in.state == AppState::Match && in.match.kind != MatchKind::Replay && !modal && !st.prewarm &&
      ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
    c.emit(UiActionKind::MenuOpen);   // [v22-replay] a replay has no Tab menu (its bar has Çık)
  } else if (in.state == AppState::Match && in.match.kind == MatchKind::Replay && in.replay.player.hl_state != 0 && !modal && !st.prewarm &&
             ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
    replay::highlights_toggle(true);   // [3.6 G-ONE-CIKAN-2] Tab in a replay: «Öne çıkan anlar»
  }
  ImGui::End();

  if (modal) {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(size);
    if (!st.modal_was_open) {
      ImGui::SetNextWindowFocus();
      st.want_default_focus = true;
    }
    ImGui::Begin("##modal", nullptr, kFullFlags);
    if (!st.modal_was_open) ImGui::FocusWindow(ImGui::GetCurrentWindow());
    // [3.5 PS4-PARTIKART] a card is above everything the board draws (Parti Modu's empty-player box lay over the quit card on the console):
    // the modal window goes to the front of the display order on every frame it is open, not only on the first one
    if (!st.prewarm) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    Ctx m(in, out);
    m.lang = c.lang;
    m.f = c.f;
    m.p = c.p;
    m.p.dl = ImGui::GetWindowDrawList();
    if (menu) {
      m.modal = quit_confirm || kick_card || owner_card || bg_card || mic_card;   // the menu stays visible under the card, its rows disabled
      overlay::draw_tab_menu(m, overlay::layout_for(m));
      m.modal = false;
      if (quit_confirm) screens::draw_quit_confirm(m);
      else if (kick_card) screens::draw_kick_confirm(m);   // [3.5 SEC-8B]
      else if (owner_card) screens::draw_owner_card_layer(m);   // [3.5 ODA-YETKI] "Oda kapansın mı?"
      else if (bg_card && screens::draw_bg_card(m, bg_card_now)) bg_card_closed(bg_card_now);   // [AND-11]
      else if (mic_card && screens::draw_mic_card(m, mic_card_now)) ui_voice_perm_card().store(0);   // [AND-10]
    } else if (mic_card) {
      if (screens::draw_mic_card(m, mic_card_now)) ui_voice_perm_card().store(0);   // [AND-10]
    } else if (bg_card) {
      if (screens::draw_bg_card(m, bg_card_now)) bg_card_closed(bg_card_now);   // [AND-11]
    } else if (update_card) {
      if (screens::draw_update_card(m) && !st.prewarm) {   // [3.5 SURUM-BILDIRIM]
        update_once().close();
        g_update_card.closed = true;
        std::fprintf(stderr, "[ui] update: card closed\n");
      }
    } else if (matris_card) {
      overlay::draw_matris_menu(m);   // [3.5 OLUM-MATRIS] over a replay
    } else if (hl_card) {
      replay::draw_highlights_card(m);   // [3.6 G-ONE-CIKAN-2] over a replay
    } else if (leave_guard) {
      overlay::draw_leave_guard(m);   // [v22-s1] over the match; the quit card cannot be open in a Match
    } else if (quit_confirm) {
      screens::draw_quit_confirm(m);
    } else if (speed_card) {
      screens::draw_speed_card(m);    // [3.5 HIZ-KAPI]
    } else if (guest_card) {
      screens::draw_guest_entry(m);   // [3.5 YEREL-AD]
    } else if (code_card) {
      screens::draw_join_code(m);     // [3.5 SEC-8]
    } else if (kick_card) {
      screens::draw_kick_confirm(m);  // [3.5 SEC-8]
    } else if (owner_card) {
      screens::draw_owner_card_layer(m);   // [3.5 ODA-YETKI]
    } else if (evt_card) {
      screens::draw_event_reminder(m);   // [3.5 EVT-UI]
    } else if (logs) {
      screens::draw_log(m);
    } else if (about) {
      screens::draw_about(m);
    } else if (problem_modal) {
      screens::overlay_problem(m, m.full(), m.f.mobile_small() ? (m.f.portrait() ? 110.0f : 10.0f) : (m.f.compact ? 200.0f : 250.0f));
      if (back_pressed()) m.emit(UiActionKind::ProblemDismiss);
    }
    ImGui::End();
  }
  if (!quit_confirm) screens::quit_card_closed_by_screen();   // [W1-QUIT] the host's log: a card that vanished under a screen change
  {
    // [B1] menu sounds. Back (B / Esc / a back button / a card closed) beats Confirm (an item pressed) beats Focus (the
    // pad / keyboard cursor moved). A focus change that comes with a screen change or a card opening or closing is not a
    // move (the default item takes the focus there), nor is the mouse (no visible cursor). Nothing in a match's own
    // screen (AppState::Match: the bomb, pause and push-to-talk buttons, the replay bar) and nothing with the setting off.
    const unsigned int fid = unsigned(ImGui::GetFocusID());
    const bool changed = sfx_screen_changed || modal != st.modal_was_open || st.prewarm;
    if (changed) st.sfx_quiet = 3;
    else if (st.sfx_quiet > 0) --st.sfx_quiet;
    bool back = st.sfx_back;
    for (size_t i = sfx_n0; i < out.size(); ++i) {
      const UiActionKind k = out[i].kind;
      if (k == UiActionKind::Back || k == UiActionKind::MenuClose || k == UiActionKind::ProblemDismiss) back = true;
    }
    if (in.settings.menu_sounds && in.state != AppState::Match && !st.prewarm) {
      if (back) sfx_raise(UiSfxEvent::Back);
      else if (st.sfx_confirm) sfx_raise(UiSfxEvent::Confirm);
      else if (st.sfx_quiet == 0 && st.sfx_prev_focus != 0 && fid != 0 && fid != st.sfx_prev_focus && nav_cursor_visible())
        sfx_raise(UiSfxEvent::Focus);
    }
    st.sfx_prev_focus = fid;
  }
  st.modal_was_open = modal;
  nav_frame_end();   // [DPAD-1] natural pad navigation: this frame's key press, applied by hit() on the next frame
  text_input_step(c);   // [AND-KB]
  draw_open_mic_mark(c, session);   // [v3-voice2] RV2-P1 / RV2-P6: last, above everything
}

void prewarm(const UiFrameInput* base, bool include_boards) {
  if (!g_ready) return;
  ImGuiIO& io = ImGui::GetIO();
  UiState saved = state();
  UiFrameInput in = base != nullptr ? *base : UiFrameInput();
  if (base == nullptr && io.DisplaySize.x > 0) {
    in.window.fb_w = int(io.DisplaySize.x);
    in.window.fb_h = int(io.DisplaySize.y);
  }
  // data for every code path (sizes and glyphs; the real names come later and are covered by the alphabet pass)
  in.room.present = true;
  in.room.name = "Oda";
  for (int i = 0; i < kMaxPlayers; ++i) {
    UiMember& m = in.room.members[size_t(i)];
    m.present = true;
    m.slot = i;
    m.name = "Oyuncu";
    m.is_host = i == 0;
    m.is_me = i == 0;
    m.conn = MemberConn(i % 4);
    m.rtt_ms = i * 20 - 1;
  }
  in.room.chat.resize(2);
  in.room.chat[0].slot = 1;
  in.room.chat[0].author = "Ayşe";
  in.room.chat[0].text = UiText::same("merhaba");
  in.room.chat[1].system = true;
  in.room.chat[1].text = UiText::same("Oda kuruldu.");
  in.lan.rooms.resize(2);
  in.internet.has_address = true;
  in.internet.reach = Reach::Reachable;
  in.internet.rooms = in.lan.rooms;
  in.match.kind = MatchKind::Room;
  in.match.roster = in.room.members;
  in.match.ram.valid = true;
  in.match.ram.n_players = kMaxPlayers;
  for (int i = 0; i < kMaxPlayers; ++i) {
    in.match.ram.slot[size_t(i)].valid = true;
    in.match.ram.slot[size_t(i)].x = int16_t(20 + 28 * i);
    in.match.ram.slot[size_t(i)].y = int16_t(60 + 36 * i);
  }
  in.match.ds_rect = default_ds_rect(in.window.fb_w, in.window.fb_h);
  // task E (V21-OK): the marks and the "Devam etmek için A'ya bas" card (own seat 0 waiting for 5 s)
  in.match.ok_wait.active = true;
  in.match.ok_wait.seconds = 5.0f;
  for (int i = 0; i < kMaxPlayers; ++i) in.match.ok_wait.mark[size_t(i)] = i % 2 == 0 ? OkMark::Waiting : OkMark::Pressed;
  in.settings.fps_counter_on = true;
  in.toasts.resize(1);
  in.toasts[0].text = UiText::same("Oyuncu koptu");
  in.toasts[0].age_s = 1;
  UiProblem pr;
  pr.title = UiText::same("Sorun");
  pr.action = UiText::same("Tekrar deneyin.");
  pr.fix = FixKind::OpenLocalNetworkSettings;
  pr.fix_label = UiText::same("Ayarları Aç");
  pr.steps = {UiText::same("Sistem Ayarları")};
  pr.detail = "detail";
  pr.detail_always_visible = true;

  const auto t_begin = std::chrono::steady_clock::now();
  const OpenMicMarkInfo mark_was = g_open_mic_mark;   // [v3-voice2] the hosts' heartbeat reads the last real frame's
  state().prewarm = true;
  g_record_sizes = true;
  std::vector<UiAction> sink;
  auto frame = [&](const UiFrameInput& f) {
    io.DisplaySize = ImVec2(float(f.window.fb_w), float(f.window.fb_h));
    if (io.DeltaTime <= 0) io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    draw(f, sink);
    ImGui::EndFrame();
  };
  // The session layer is what must never hitch (U3_ARCH_IMGUI: "pre-warm the overlay states and the Tab menu before
  // the match starts"): the match overlay in its three kinds, the Tab menu, Kontroller (reachable from the menu), the
  // in-match Sorun card. The boards run outside the game loop (vsync-paced UI), where a first-use glyph costs nothing
  // that matters; include_boards warms them too (start-up of the app, when time is free).
  for (MatchKind k : {MatchKind::Room, MatchKind::Party, MatchKind::Single}) {
    UiFrameInput f = in;
    f.match.kind = k;
    if (k == MatchKind::Room) {   // [v3-voice2] RV2-P1: the "Mikrofon açık" mark of a room (its glyphs before the match)
      f.voice.available = f.voice.enabled = f.voice.in_room = f.voice.always_on = f.voice.can_talk = true;
    }
    f.state = AppState::Match;
    frame(f);
    f.state = AppState::MatchMenu;
    frame(f);
  }
  {
    // [SONAN-35 RV-1] the Son An board's own sizes, in a frame of its own (it takes the players panel's place, which the frames
    // above warm)
    UiFrameInput f = in;
    f.match.kind = MatchKind::Room;
    f.state = AppState::Match;
    state().prewarm_board = true;
    frame(f);
    state().prewarm_board = false;
  }
  {
    // [v22-replay] the playback bar (playing, fast-forwarding, at the end)
    UiFrameInput f = in;
    f.match.kind = MatchKind::Replay;
    f.state = AppState::Match;
    f.replay.player.room_name = "Oda";
    f.replay.player.when = "21 Eki 23:40";
    f.replay.player.rounds = 3;
    f.replay.player.speed = 2;
    f.replay.player.can_next_round = true;
    f.replay.player.can_prev_round = true;   // [DURUM-TEKRAR] "Önceki tur"
    frame(f);
    f.replay.player.seeking = true;
    frame(f);
    f.replay.player.seeking = false;
    f.replay.player.ended = true;
    frame(f);
  }
  {
    // task E (U3-Q1): the quit card over the Tab menu, with its match line
    UiFrameInput f = in;
    f.state = AppState::MatchMenu;
    state().quit_confirm = true;
    state().quit_confirm_match = true;
    frame(f);
    state().quit_confirm = false;
  }
  {
    // [3.7 Y-OYUNFILTRE] the Tab menu's "Görüntü filtresi" page, as it opens and with a check running
    UiFrameInput f = in;
    f.match.kind = MatchKind::Room;
    f.state = AppState::MatchMenu;
    frame(f);   // the page belongs to an open menu (on_state_change closes the pages when a state begins)
    state().filter_menu = true;
    frame(f);
    f.display.checking = true;
    f.display.check_left_s = 3;
    frame(f);
    state().filter_menu = false;
  }
  {
    // [v22-s1] the leave-guard card (host wording) over a match, and the team-grouped players panel
    UiFrameInput f = in;
    f.state = AppState::Match;
    f.match.leave_guard.screen = f.match.leave_guard.asking = f.match.leave_guard.host = true;
    f.match.ram.teams.on = true;
    for (int i = 0; i < kMaxPlayers; ++i) f.match.ram.teams.team[size_t(i)] = int8_t(i < 7 ? i % 4 : -1);
    frame(f);
  }
  {
    UiFrameInput f = in;
    f.state = AppState::Controls;
    frame(f);
    f.state = AppState::Match;
    f.problem = pr;
    frame(f);
  }
  if (include_boards) {
    const AppState boards[] = {AppState::Home, AppState::Party, AppState::Lan, AppState::Internet, AppState::Settings,
                               AppState::Advanced, AppState::Room, AppState::Booting, AppState::Replays, AppState::Setup,
                               AppState::Voice, AppState::Events, AppState::Leaders, AppState::Servers, AppState::OwnKey};
    for (AppState s : boards) {
      if (s == AppState::Voice && !in.voice.available) continue;   // [v3-voice] desktop only
      if (s == AppState::OwnKey && !in.own_key.available) continue;   // [3.7 Z-ANAHTAR] not on the consoles
      UiFrameInput f = in;
      f.state = s;
      frame(f);
      if (s == AppState::Lan || s == AppState::Home) {
        f.problem = pr;  // the Sorun card: inline (LAN) and modal (Ana ekran)
        frame(f);
      }
    }
    UiFrameInput f = in;
    f.state = AppState::Advanced;
    state().show_about = true;
    frame(f);
    state().show_about = false;
  }
  const auto t_frames = std::chrono::steady_clock::now();
  // the alphabet pass: every (face, size) seen above gets the Latin + Turkish letters rasterised now
  static const char* kAlphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 .,:;!?'()-_"
      "\xC3\xA7\xC4\x9F\xC4\xB1\xC3\xB6\xC5\x9F\xC3\xBC\xC3\x87\xC4\x9E\xC4\xB0\xC3\x96\xC5\x9E\xC3\x9C"  // çğıöşüÇĞİÖŞÜ
      "\xE2\x80\xA6\xC2\xB7";  // … ·
  // Only the faces and sizes that carry text the app supplies at run time (names, chat lines, room names: Nunito, up
  // to 21 points); fixed labels were rasterised by the frames above. Budget: the whole pre-warm <= 20 ms on the M1.
  const float var_max_px = 21.0f * face(Face::Bold).k * frame_for(in.window.fb_w, in.window.fb_h, ui_dpi(in.window)).px + 0.5f;
  for (const auto& fs : g_used_sizes) {
    const Face f = Face(fs.first);
    if ((f != Face::Bold && f != Face::Black) || fs.second > var_max_px) continue;
    const FaceInfo& fi = face(f);
    if (fi.font != nullptr) fi.font->CalcTextSizeA(fs.second, 1e9f, 0.0f, kAlphabet);
  }
  if (std::getenv("BLT2_PREWARM_DEBUG") != nullptr) {
    const auto t_end = std::chrono::steady_clock::now();
    std::fprintf(stderr, "[prewarm] frames %.1f ms, alphabet %.1f ms, %zu face sizes\n",
                 std::chrono::duration<double, std::milli>(t_frames - t_begin).count(),
                 std::chrono::duration<double, std::milli>(t_end - t_frames).count(), g_used_sizes.size());
  }
  g_record_sizes = false;
  g_used_sizes.clear();
  state() = saved;
  state().want_default_focus = true;
  state().first_frame = true;
  g_open_mic_mark = mark_was;
}

void shutdown() {
  if (!g_ready) return;
  release_background();
  sonan::release();   // [B12]
  ImGui::DestroyContext();
  g_ready = false;
}

}  // namespace blt2::ui
