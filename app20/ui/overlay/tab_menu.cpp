// app20/ui/overlay/tab_menu.cpp -- the Tab menu over the game (SPEC 5): Devam, İsim etiketleri, FPS sayacı, Ses, Tam
// ekran, Kontroller, Odadan çık, Uygulamayı kapat. Multiplayer keeps running behind it (lockstep: no pause); single
// player and party may pause (match.paused). Pad: d-pad + A, B closes; the menu opens with Tab or by holding Select/−
// 0.6 s (host). Drawn in ui.cpp's modal window, so the pad focus stays inside. Owner: track B.
// Task E (v2.1): the "Ses" row is A = on/off and left/right = volume (V21-SES), with the bar and the value on the row
// (a click on the bar sets the volume); "Uygulamayı kapat" (U3-Q1; on the Switch too since the G06 fix round, where
// the host maps it to the platform exit) always asks first.
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "imgui_internal.h"
#include "ui/overlay/overlay.h"
#include "ui/pad_hint.h"
#include "ui/screens/common.h"
#include "ui/screens/screens.h"
#include "ui/screens/settings_view.h"   // [3.7 Y-OYUNFILTRE] the filter row of Ayarlar > Ekran
#include "ui/widgets.h"

namespace blt2::ui::overlay {

// [3.5 PS4-ARAYUZ] PS4-TABEKSIK / ST-2: a page whose rows do not fit the window (a short window, many rows) keeps its panel inside the
// window and its rows in a scrolling list (the phone's way: scroll_area, the pad focus scrolls the list); `r` is clamped to the window,
// `scroll` says the rows go through scroll_area (a phone always does: it draws them directly when they fit), the result is the list's
// rectangle. A window the rows fit in is laid out exactly as before.
Rect fit_page(const Ctx& c, Rect& r, bool mobile, float content_h, float footer, bool& scroll) {
  if (mobile) {
    scroll = true;
    return Rect{r.x0 + 24, r.y0 + 98, r.x1 - 24, r.y1 - 12};
  }
  const float maxh = std::max(c.f.h - 20.0f, 160.0f);
  const bool clamped = r.h() > maxh;
  if (clamped) r = Rect::xywh(r.x0, 10.0f, r.w(), maxh);
  const Rect l{r.x0 + 24, r.y0 + 98, r.x1 - 24, r.y1 - (clamped ? footer : 44.0f)};
  scroll = clamped && content_h > l.h() + 1;   // `footer`: the room the footer lines need when the list is cut (the PS4's page has two)
  return l;
}

namespace {

// [v3-voice] the Tab menu's voice page (room matches, desktop): on/off, the voices' volume (left/right), "Hep açık", one
// row per other real seat (A = mute / unmute, the mic mark while it speaks), Geri. UI-local: the app state stays
// MatchMenu, so the match keeps running behind it (a board change would pause this station).
// [v3-voice2] + "Senin sesin" (left/right, 0..200 %), the voices up to 200 %, "Yankıyı engelle", "Gürültüyü azalt", the
// "Hep açık" toggle key; a seat row stands for its whole device (ruling 77: a party's players are listed as "+N"). Rows
// shrink down to 30 points so 18 rows fit a 720-high window.
// [v3-switch-voice] the Switch (platform.is_switch): no keyboard rows; the microphone row is a read-only line (the input
// the Switch found, or why it only listens); the subtitle says "Bas-konuş: ZL" and how to toggle "Hep açık".
void draw_voice_menu(Ctx& c) {
  const Painter& p = c.p;
  const UiVoice& v = c.in.voice;
  const UiMatch& m = c.in.match;
  p.rect_filled(c.full(), 0, rgba(5, 8, 24, 150));
  struct Row {
    std::string id;
    Icon icon;
    std::string label;
    int toggle;   // -1 none, else 0/1
    int slot;     // a seat row, else -1
  };
  const bool sw = c.in.platform.is_switch || c.in.platform.kind == PlatformKind::Ps4;   // [v3-switch-voice] [3.5 PS4-11] the PS4: the same pad-only rows
  std::vector<Row> rows;
  rows.push_back({"v_on", v.enabled ? Icon::Mic : Icon::MicOff, c.T("Sesli sohbet", "Voice chat"), v.enabled ? 1 : 0, -1});
  rows.push_back({"v_vol", Icon::Sound, c.T("Konuşanlar", "Voices"), -1, -1});
  rows.push_back({"v_micvol", Icon::Mic, c.T("Senin sesin", "Your voice"), -1, -1});   // [v3-voice2]
  // [w1-hep] VOICE-HEP-UI: the row shows the "Hep açık" in effect (v.always_on), not the saved choice, so ZL+ZR / the toggle
  // key (this run only) and the row agree. While this run's toggle holds it apart from the saved choice the word says
  // "(bu oturum)". A click saves the opposite of what is in effect and ends the run's toggle (SetVoiceAlwaysOn does both).
  const bool effective_always = v.always_on;
  rows.push_back({"v_always", Icon::Mic, c.T("Hep açık", "Always on"), effective_always ? 1 : 0, -1});
  rows.push_back({"v_aec", Icon::Sound, c.T("Yankıyı engelle", "Cancel echo"), v.echo_cancel ? 1 : 0, -1});      // [v3-voice2]
  rows.push_back({"v_ns", Icon::Sound, c.T("Gürültüyü azalt", "Reduce noise"), v.noise_suppress ? 1 : 0, -1});   // [v3-voice2]
  if (!sw) rows.push_back({"v_key", Icon::Keyboard, c.T("Bas-konuş tuşu", "Push-to-talk key"), -1, -1});
  if (!sw) rows.push_back({"v_tkey", Icon::Keyboard, c.T("Hep açık tuşu", "Always-on key"), -1, -1});   // [v3-voice2]
  rows.push_back({"v_pad", Icon::Gamepad, c.T("Bas-konuş (kontrolcü)", "Push-to-talk (pad)"), -1, -1});
  if (!v.test_source) rows.push_back({"v_mic", sw && !v.can_talk ? Icon::MicOff : Icon::Mic, c.T("Mikrofon", "Microphone"), -1, -1});
  for (int seat = 0; seat < kMaxPlayers; ++seat) {
    const UiMember& mem = m.roster[size_t(seat)];
    const int s = mem.slot;   // [v3.1 NAME-SEAT] the lobby slot (UiVoice::seats); the roster is by seat, in bomber order
    if (!mem.present || mem.is_me || mem.owner_slot >= 0 || s < 0 || s >= kMaxPlayers) continue;   // one row per device
    int locals = 0;   // [v3-voice2] ruling 77: the party's players on that device share its microphone and this row
    for (int k = 0; k < kMaxPlayers; ++k) locals += (m.roster[size_t(k)].present && m.roster[size_t(k)].owner_slot == s) ? 1 : 0;
    std::string label = mem.name;
    if (locals > 0) label += " (+" + std::to_string(locals) + ")";
    rows.push_back({"v_seat" + std::to_string(s), v.seats[size_t(s)].muted ? Icon::MicOff : Icon::Mic, label,
                    v.seats[size_t(s)].muted ? 0 : 1, s});
  }
  rows.push_back({"v_back", Icon::Back, c.T("Geri", "Back"), -1, -1});
  // rows shrink to fit 8 seats on a 720-high window ([v3-voice2] down to 30 points: 18 rows)
  const bool mobile = c.f.mobile_small();   // [MUI-1] a bottom sheet / right panel, 48 pt rows that scroll
  const float step = mobile ? 54.0f : std::clamp((c.f.h - 20 - 154) / float(rows.size()), 30.0f, c.f.compact ? 46.0f : 50.0f);
  const float item_h = step - 6;
  const float label_size = step < 34.0f ? 15.0f : 17.0f;
  float mw = 460, mh = 110 + float(rows.size()) * step + 44;
  Rect r = Rect::xywh(c.f.w / 2 - mw / 2, std::max(10.0f, c.f.h / 2 - mh / 2), mw, mh);
  if (mobile) {
    if (c.f.portrait()) {
      mw = std::min(c.f.w, 560.0f);
      mh = std::min(mh, c.f.h - 40.0f);
      r = Rect::xywh(c.f.w / 2 - mw / 2, c.f.h - mh, mw, mh);
    } else {
      mw = std::min(440.0f, c.f.w * 0.55f);
      r = Rect::xywh(c.f.w - mw, 0, mw, c.f.h);
    }
  }
  bool scroll_rows = mobile;
  const Rect list_rect = fit_page(c, r, mobile, float(rows.size()) * step + 8, 44.0f, scroll_rows);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, rgb(96, 165, 250));
  p.text(ImVec2(r.x0 + 28, r.y0 + 38), Align::LeftCenter, Face::Display, 28, col::kText, c.T("Sesli sohbet", "Voice chat"));
  std::string sub = v.always_on ? std::string(c.T("Hep açık: ses duyunca gönderir.", "Always on: sends when it hears speech."))
                                : std::string(c.T("Bas-konuş: ", "Push-to-talk: ")) + v.ptt_key_label + " / " + v.ptt_pad_label;
  if (sw && !v.always_on) {   // [v3-switch-voice]
    sub = v.can_talk ? std::string(c.T("Bas-konuş: ", "Push-to-talk: ")) + v.ptt_pad_label + (c.in.platform.kind == PlatformKind::Ps4 ? c.T(" · L2+R2: Hep açık", " · L2+R2: Always on") : c.T(" · ZL+ZR: Hep açık", " · ZL+ZR: Always on"))
                     : std::string(c.T("Mikrofon yok: yalnız dinliyorsun.", "No microphone: you only listen."));
  }
  if (v.always_on_override) sub = open_mic_session_note(c, v);   // [v3-voice2] RV-E3: this run's toggle, not the row's choice
  if (!v.enabled) sub = c.T("Kapalı: hiçbir ses gitmez, gelmez.", "Off: nothing is sent or received.");
  p.text(ImVec2(r.x0 + 28, r.y0 + 72), Align::LeftCenter, Face::Bold, 15, col::kMuted, p.fit(sub, Face::Bold, 15, mw - 56));
  auto draw_rows = [&](Ctx& c) {
  const Painter& p = c.p;
  float y = mobile ? list_rect.y0 : r.y0 + 98;
  for (size_t i = 0; i < rows.size(); ++i) {
    const Row& it = rows[i];
    const Rect ir = Rect::xywh(r.x0 + 24, y, mw - 48 - (scroll_rows && rows_scroll(float(rows.size()) * step + 8, list_rect) ? 12.0f : 0.0f), item_h);
    const bool enabled = it.id == "v_on" || it.id == "v_back" || v.enabled;
    const Hit h = hit(c, ir, it.id.c_str(), enabled, i == 0);
    const bool vol_row = it.id == "v_vol" || it.id == "v_micvol";   // [v3-voice2] two level rows, 0..200 %
    const int steps = vol_row && enabled ? claim_left_right() : 0;
    const bool hot = h.focused || h.hovered;
    p.rect_filled(ir, item_h / 2, hot ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
    p.rect_stroke(ir, item_h / 2, hot ? 3.0f : 1.5f, hot ? col::kFocus : col::kPanelBorder);
    const ImU32 tc = enabled ? col::kText : col::kMuted;
    paint_icon(p, ImVec2(ir.x0 + 26, ir.cy()), it.icon, 19, it.slot >= 0 && v.seats[size_t(it.slot)].speaking ? col::kGreen : tc);
    const Rect lr = p.text(ImVec2(ir.x0 + 48, ir.cy()), Align::LeftCenter, Face::Black, label_size, tc,
                           p.fit(it.label, Face::Black, label_size, ir.w() - 48 - (it.id == "v_always" && v.always_on_override ? 230 : 150)));
    if (it.toggle >= 0) {
      const bool on = it.toggle == 1;
      const Rect sw = Rect::xywh(ir.x1 - 16 - 58, ir.cy() - 13, 58, 26);
      p.rect_filled(sw, 13, on ? col::kGoTop : col::kField);
      p.rect_stroke(sw, 13, 2, on ? col::kGoBorder : col::kPanelBorder);
      p.circle_filled(ImVec2(on ? sw.x1 - 13 : sw.x0 + 13, sw.cy()), 9, on ? col::kText : col::kMuted);
      const char* word = it.slot >= 0 ? (on ? c.T("duyuluyor", "heard") : c.T("sessiz", "muted")) : (on ? c.T("açık", "on") : c.T("kapalı", "off"));
      if (it.id == "v_always" && v.always_on_override)   // [w1-hep] on or off for this run only
        word = on ? c.T("Açık (bu oturum)", "On (this session)") : c.T("Kapalı (bu oturum)", "Off (this session)");
      p.text(ImVec2(sw.x0 - 10, sw.cy()), Align::RightCenter, Face::Bold, 14, on ? col::kGreen : col::kMuted, word);
    }
    // the binding and the microphone: the value on the right, A starts the rebinding / picks the next microphone
    std::string value;
    if (it.id == "v_key") value = v.binding_key ? c.T("bir tuşa bas…", "press a key…") : v.ptt_key_label;
    else if (it.id == "v_tkey") value = v.binding_toggle ? c.T("bir tuşa bas…", "press a key…") : v.toggle_key_label;   // [v3-voice2]
    else if (it.id == "v_pad") value = v.binding_pad ? c.T("tuşa / tetiğe bas…", "press a button…") : v.ptt_pad_label;
    else if (it.id == "v_mic" && sw) {   // [v3-switch-voice] read only: the input the Switch found, or why it only listens
      switch (v.mic_kind) {
        case 1: value = c.T("USB mikrofon", "USB microphone"); break;
        case 2: value = v.can_talk ? c.T("Kulaklık girişi", "Headset jack")
                         : c.in.platform.kind == PlatformKind::Ps4 ? c.T("Mikrofondan ses yok", "No sound from the microphone")   // [PS4-MIK-1]
                                                                   : c.T("Kulaklıkta mikrofon yok", "No headset microphone"); break;
        case 3: value = c.T("Mikrofon", "Microphone"); break;
        case 4: value = c.T("Yok: yalnız dinliyorsun", "None: listening only"); break;
        default: value = c.T("aranıyor…", "looking…"); break;
      }
      if (v.mic_failed && c.in.platform.kind == PlatformKind::Ps4 && v.mic_refused)   // [3.6 PS4-MIK-YOK-YAZI] the console refuses it: re-plugging does not help
        value = c.T("açılamadı: oyunu yeniden başlat", "could not open: restart the game");
      else if (v.mic_failed && v.can_talk) value = c.T("ses gelmiyor: yeniden tak", "no sound: plug in again");
    } else if (it.id == "v_mic") value = v.mic.empty() ? c.T("Sistemin varsayılanı", "System default") : v.mic;
    if (!value.empty()) {
      const bool listening = (it.id == "v_key" && v.binding_key) || (it.id == "v_pad" && v.binding_pad) || (it.id == "v_tkey" && v.binding_toggle);
      p.text(ImVec2(ir.x1 - 18, ir.cy()), Align::RightCenter, Face::Bold, 14, listening ? col::kYellow : col::kSoft,
             p.fit(value, Face::Bold, 14, ir.w() - (lr.x1 - ir.x0) - 40));
    }
    if (vol_row) {   // [v3-voice2] both level rows go to 200 % (ruling 76); the bar marks 100 %
      const bool mic_row = it.id == "v_micvol";
      const int cur = std::clamp(mic_row ? v.mic_gain : v.volume, 0, 200);
      int vol = cur;
      if (steps != 0) vol = volume_step(vol, steps, 200);
      const std::string pct = percent_text(c, vol, 200);
      const float vw = p.measure(Face::Bold, 14, percent_text(c, 200, 200)).x;
      const Rect bar = Rect{lr.x1 + 18, ir.y0, ir.x1 - 16 - vw - 12, ir.y1};
      if (bar.w() >= 40) paint_level_bar(p, bar.shrink2(6, 0), vol, !v.enabled, hot, 200);
      p.text(ImVec2(ir.x1 - 16, ir.cy()), Align::RightCenter, Face::Bold, 14, v.enabled ? col::kText : col::kMuted, pct);
      if (vol != cur) c.emit(mic_row ? UiActionKind::SetVoiceMicGain : UiActionKind::SetVoiceVolume, vol);
    }
    if (h.clicked) {
      if (it.id == "v_on") c.emit(UiActionKind::SetVoiceEnabled, v.enabled ? 0 : 1);
      else if (it.id == "v_always") c.emit(UiActionKind::SetVoiceAlwaysOn, effective_always ? 0 : 1);
      else if (it.id == "v_aec") c.emit(UiActionKind::SetVoiceEchoCancel, v.echo_cancel ? 0 : 1);         // [v3-voice2]
      else if (it.id == "v_ns") c.emit(UiActionKind::SetVoiceNoiseSuppress, v.noise_suppress ? 0 : 1);   // [v3-voice2]
      else if (it.id == "v_tkey") c.emit(UiActionKind::VoiceBeginBind, 2);                                 // [v3-voice2]
      else if (it.id == "v_key") c.emit(UiActionKind::VoiceBeginBind, 0);
      else if (it.id == "v_pad") c.emit(UiActionKind::VoiceBeginBind, 1);
      else if (it.id == "v_mic" && sw) {   // [v3-switch-voice] the Switch picks its input itself: nothing to choose
      } else if (it.id == "v_mic") {   // the next microphone (the system default first)
        std::vector<std::string> names{""};
        names.insert(names.end(), v.mics.begin(), v.mics.end());
        size_t k = 0;
        for (size_t i = 0; i < names.size(); ++i) {
          if (names[i] == v.mic) k = i;
        }
        c.emit(UiActionKind::SetVoiceMic, 0, -1, names[(k + 1) % names.size()]);
      }
      else if (it.slot >= 0) c.emit(UiActionKind::VoiceMuteSeat, it.toggle == 1 ? 1 : 0, it.slot);
      else if (it.id == "v_back") {
        state().voice_menu = false;
        state().want_default_focus = true;
      }
    }
    y += step;
  }
  };
  if (scroll_rows) screens::scroll_area(c, list_rect, "m_menu_rows", float(rows.size()) * step + 8, draw_rows);
  else draw_rows(c);
  const bool pad = pad_hints(c.in);   // [3.5 PS4-12]
  if (!mobile && !touch_hints(c.in)) paint_hint_centered(p, ImVec2(r.cx(), r.y1 - 26), Face::Bold, 14, col::kFaint, pad ? std::string(back_name(c.in)) + c.T(": geri", ": back") : std::string(c.T("Esc: geri", "Esc: back")), r.w() - 24);
  if (back_pressed()) {
    state().voice_menu = false;
    state().want_default_focus = true;
  }
}

// [3.5 SEC-8B] ruling 192: the Tab menu's "Oyuncular" page (the room's host only): one row per other real player, A / a tap / a click
// asks "{isim} odadan atılsın mı?" (the room screen's question and card; the match keeps running behind it, a kick takes K1's path:
// the character stays where it is), Geri. UI-local like the voice page. 48 pt rows on a phone, so every platform has a real target.
// [3.5 ODA-AT] ruling 253: the row and the page are "Oyuncu at" now (the only kick in a game: the "At" chips beside the players are gone);
// a row shows the seat number (the room screen's badge) and the name; offered alive or dead (players_page_due reads no life state).
bool players_page_due(const Ctx& c) {
  const UiMatch& m = c.in.match;
  if (m.kind != MatchKind::Room || m.spect.active) return false;
  for (int seat = 0; seat < kMaxPlayers; ++seat)
    if (m.roster[size_t(seat)].present && match_kick_ok(c, m.roster[size_t(seat)].slot)) return true;
  return false;
}

void draw_players_menu(Ctx& c) {
  const Painter& p = c.p;
  const UiMatch& m = c.in.match;
  struct Row {
    std::string id;
    int seat, slot;
  };
  std::vector<Row> rows;
  for (int seat = 0; seat < kMaxPlayers; ++seat) {   // the HUD order, like the panel
    const UiMember& mem = m.roster[size_t(seat)];
    if (!mem.present || !match_kick_ok(c, mem.slot)) continue;
    bool dup = false;
    for (const Row& r : rows) dup = dup || r.slot == mem.slot;
    if (!dup) rows.push_back({"p_kick_" + std::to_string(mem.slot), seat, mem.slot});
  }
  rows.push_back({"p_back", -1, -1});
  const bool mobile = c.f.mobile_small();
  const float step = mobile ? 54.0f : std::clamp((c.f.h - 20 - 154) / float(rows.size()), 30.0f, c.f.compact ? 46.0f : 50.0f);
  const float item_h = step - 6;
  float mw = 460, mh = 110 + float(rows.size()) * step + 44;
  Rect r = Rect::xywh(c.f.w / 2 - mw / 2, std::max(10.0f, c.f.h / 2 - mh / 2), mw, mh);
  if (mobile) {
    if (c.f.portrait()) {
      mw = std::min(c.f.w, 560.0f);
      mh = std::min(mh, c.f.h - 40.0f);
      r = Rect::xywh(c.f.w / 2 - mw / 2, c.f.h - mh, mw, mh);
    } else {
      mw = std::min(440.0f, c.f.w * 0.55f);
      r = Rect::xywh(c.f.w - mw, 0, mw, c.f.h);
    }
  }
  bool scroll_rows = mobile;
  const Rect list_rect = fit_page(c, r, mobile, float(rows.size()) * step + 8, 44.0f, scroll_rows);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, rgb(255, 138, 61));
  p.text(ImVec2(r.x0 + 28, r.y0 + 38), Align::LeftCenter, Face::Display, 28, col::kText, c.T("Oyuncu at", "Kick player"));   // [3.5 ODA-AT]
  auto draw_rows = [&](Ctx& c) {
    const Painter& p = c.p;
    float y = mobile ? list_rect.y0 : r.y0 + 98;
    for (size_t i = 0; i < rows.size(); ++i) {
      const Row& it = rows[i];
      const Rect ir = Rect::xywh(r.x0 + 24, y, mw - 48 - (scroll_rows && rows_scroll(float(rows.size()) * step + 8, list_rect) ? 12.0f : 0.0f), item_h);
      const Hit h = hit(c, ir, it.id.c_str(), true, i == 0);
      const bool hot = h.focused || h.hovered;
      p.rect_filled(ir, item_h / 2, hot ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
      p.rect_stroke(ir, item_h / 2, hot ? 3.0f : 1.5f, hot ? col::kFocus : col::kPanelBorder);
      if (it.seat >= 0) {
        const SeatStatus st = seat_status(c, it.seat);
        const int cs = colour_slot(c, it.seat);
        const float a = st.gone ? 0.5f : 1.0f;
        const ImVec2 dc(ir.x0 + 26, ir.cy());
        p.circle_filled(dc, 13, with_alpha(player_col(cs), a));
        p.circle_stroke(dc, 13, 2, with_alpha(cs == 1 ? rgb(135, 144, 181) : col::kInk, a));
        // [3.5 ODA-AT] the seat number in the dot (the room screen's badge: lobby slot + 1); the whole row is the choice
        p.text(dc, Align::CenterCenter, Face::Black, 14, with_alpha(cs == 1 ? col::kText : col::kBg, a), std::to_string(it.slot + 1));
        paint_icon(p, ImVec2(ir.x1 - 24, ir.cy()), Icon::Chevron, 18, col::kText);
        float tx1 = ir.x1 - 44;
        if (st.gone) {   // "koptu" / "çıktı" on the row: a dropped seat can be kicked too (its return key goes)
          const Rect sr = p.text(ImVec2(tx1, ir.cy()), Align::RightCenter, Face::Bold, 14, col::kRedText, st.text);
          tx1 = sr.x0 - 10;
        }
        p.text(ImVec2(ir.x0 + 50, ir.cy()), Align::LeftCenter, Face::Black, 17, col::kText,
               p.fit(seat_name(c, it.seat, false), Face::Black, 17, std::max(40.0f, tx1 - (ir.x0 + 50))));
      } else {
        paint_icon(p, ImVec2(ir.x0 + 26, ir.cy()), Icon::Back, 19, col::kText);
        p.text(ImVec2(ir.x0 + 48, ir.cy()), Align::LeftCenter, Face::Black, 17, col::kText, c.T("Geri", "Back"));
      }
      if (h.clicked) {
        if (it.seat >= 0) {
          state().kick_slot = it.slot;   // ui.cpp draws the question (card) over this page
          state().want_default_focus = true;   // ... and Vazgeç takes the focus (the menu already was a modal: no "opened" edge)
        } else {
          state().players_menu = false;
          state().want_default_focus = true;
        }
      }
      y += step;
    }
  };
  if (scroll_rows) screens::scroll_area(c, list_rect, "m_players_rows", float(rows.size()) * step + 8, draw_rows);
  else draw_rows(c);
  const bool pad = pad_hints(c.in);   // [3.5 PS4-12]
  if (!mobile && !touch_hints(c.in)) paint_hint_centered(p, ImVec2(r.cx(), r.y1 - 26), Face::Bold, 14, col::kFaint, pad ? std::string(back_name(c.in)) + c.T(": geri", ": back") : std::string(c.T("Esc: geri", "Esc: back")), r.w() - 24);
  if (state().kick_slot < 0 && back_pressed()) {
    state().players_menu = false;
    state().want_default_focus = true;
  }
}

// [3.7 Y-OYUNFILTRE] ruling 379 (OYUNICI-FILTRE): the Tab menu's "Görüntü filtresi" page: Ayarlar > Ekran's filter row as a list. The label,
// the cells, the greyed cells, the shown choice and the status line all come from settings_filter (ui/screens/settings_view.cpp), a press goes
// through settings_pick_filter: the same saved setting, the same 3 s check, no rule of its own. UI-local like the voice page (the app state
// stays MatchMenu): the match keeps running, the picture behind the page changes at once.
const char* menu_run_line(const Ctx& c);

void draw_filter_menu(Ctx& c) {
  const Painter& p = c.p;
  screens::SettingsView v;
  screens::settings_filter(c, v);
  p.rect_filled(c.full(), 0, rgba(5, 8, 24, 40));   // lighter than the other pages: the picture beside the panel shows the chosen filter
  static constexpr const char* kIds[kDisplayFilterCount] = {"f_standard", "f_xbrz", "f_crt", "f_hqx"};
  const size_t n = v.filter_kinds.size();
  const bool mobile = c.f.mobile_small();
  float mw = 460;
  if (mobile) mw = c.f.portrait() ? std::min(c.f.w, 560.0f) : std::min(440.0f, c.f.w * 0.55f);
  const float step = mobile ? 54.0f : (c.f.compact ? 46.0f : 50.0f), item_h = step - 6;
  // the status (the hint, "Deneniyor…", the check's result) under the choices, as on Ayarlar; room for its longest text, so nothing moves
  constexpr float kNoteLh = 19.0f;
  const float note_w = mw - 48 - 16, note_h = std::max(3 * kNoteLh, p.block_height(v.filter_status, Face::Bold, 14, note_w, kNoteLh)) + 10;
  const float content_h = float(n + 1) * step + note_h;
  float mh = 98 + content_h + 44;
  Rect r = Rect::xywh(c.f.w / 2 - mw / 2, std::max(10.0f, c.f.h / 2 - mh / 2), mw, mh);
  if (mobile) {
    if (c.f.portrait()) {
      mh = std::min(mh, c.f.h - 40.0f);
      r = Rect::xywh(c.f.w / 2 - mw / 2, c.f.h - mh, mw, mh);
    } else {
      r = Rect::xywh(c.f.w - mw, 0, mw, c.f.h);
    }
  }
  bool scroll_rows = mobile;
  const Rect list_rect = fit_page(c, r, mobile, content_h + 8, 44.0f, scroll_rows);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, rgb(96, 165, 250));
  p.text(ImVec2(r.x0 + 28, r.y0 + 38), Align::LeftCenter, Face::Display, 28, col::kText, p.fit(v.filter_label, Face::Display, 28, mw - 56));
  p.text(ImVec2(r.x0 + 28, r.y0 + 72), Align::LeftCenter, Face::Bold, 15, col::kMuted, p.fit(menu_run_line(c), Face::Bold, 15, mw - 56));
  bool close = false;
  auto draw_rows = [&](Ctx& c) {
    const Painter& p = c.p;
    const float rw = mw - 48 - (scroll_rows && rows_scroll(content_h + 8, list_rect) ? 12.0f : 0.0f);
    float y = mobile ? list_rect.y0 : r.y0 + 98;
    for (size_t i = 0; i < n; ++i, y += step) {
      const Rect ir = Rect::xywh(r.x0 + 24, y, rw, item_h);
      const bool sel = int(i) == v.filter_sel;
      const bool enabled = v.filter_usable && (v.filter_grey & (1u << unsigned(i))) == 0;
      const Hit h = hit(c, ir, kIds[size_t(v.filter_kinds[i])], enabled, sel);   // the page opens on the shown choice
      const bool hot = h.focused || h.hovered;
      p.rect_filled(ir, item_h / 2, hot ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
      p.rect_stroke(ir, item_h / 2, hot ? 3.0f : 1.5f, hot ? col::kFocus : sel ? col::kGreen : col::kPanelBorder);
      const ImU32 sel_col = c.in.display.checking ? col::kYellow : col::kGreen;
      if (sel) paint_icon(p, ImVec2(ir.x0 + 26, ir.cy()), c.in.display.checking ? Icon::Clock : Icon::Check, 19, enabled ? sel_col : col::kMuted);
      p.text(ImVec2(ir.x0 + 48, ir.cy()), Align::LeftCenter, Face::Black, 17, enabled ? col::kText : with_alpha(col::kMuted, 0.5f), v.filter_names[i]);
      if (h.clicked) screens::settings_pick_filter(c, v, int(i));
    }
    p.text_block(ImVec2(r.x0 + 24 + 8, y + 2), v.filter_status, Face::Bold, 14, v.filter_status_col, note_w, false, kNoteLh);
    y += note_h;
    const Rect ir = Rect::xywh(r.x0 + 24, y, rw, item_h);
    const Hit h = hit(c, ir, "f_back", true, !v.filter_usable);
    const bool hot = h.focused || h.hovered;
    p.rect_filled(ir, item_h / 2, hot ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
    p.rect_stroke(ir, item_h / 2, hot ? 3.0f : 1.5f, hot ? col::kFocus : col::kPanelBorder);
    paint_icon(p, ImVec2(ir.x0 + 26, ir.cy()), Icon::Back, 19, col::kText);
    p.text(ImVec2(ir.x0 + 48, ir.cy()), Align::LeftCenter, Face::Black, 17, col::kText, c.T("Geri", "Back"));
    close = h.clicked;
  };
  if (scroll_rows) screens::scroll_area(c, list_rect, "m_filter_rows", content_h + 8, draw_rows);
  else draw_rows(c);
  const bool pad = pad_hints(c.in);
  if (!mobile && !touch_hints(c.in)) paint_hint_centered(p, ImVec2(r.cx(), r.y1 - 26), Face::Bold, 14, col::kFaint, pad ? std::string(back_name(c.in)) + c.T(": geri", ": back") : std::string(c.T("Esc: geri", "Esc: back")), r.w() - 24);
  if (back_pressed()) close = true;
  if (close) {
    state().filter_menu = false;
    state().want_default_focus = true;
  }
}

const char* menu_run_line(const Ctx& c) {
  if (c.in.match.kind != MatchKind::Room && c.in.match.paused) return c.T("Oyun duraklatıldı.", "The game is paused.");
  return c.T("Oyun arkada sürüyor.", "The game keeps running behind.");
}

}  // namespace

void draw_tab_menu(Ctx& c, const Layout& L) {
  (void)L;
  const Painter& p = c.p;
  const UiSettings& s = c.in.settings;
  const UiMatch& m = c.in.match;
  const bool voice_row = c.in.voice.available && m.kind == MatchKind::Room;   // [v3-voice]
  const BahisGate bahis = bahis_gate_now(c);   // [v3.1 B13] a dead player's pick of the round's winner
  // the round was decided (or this seat lives again). [3.7 T-BAHIS-DIK] opened from the game: it also only shows (a locked or a lost pick), and it
  // leaves nothing behind when it ends
  const bool bahis_page = state().bahis_menu && (bahis.open || (state().bahis_direct && bahis_show_due(c)));
  if (state().bahis_menu && !bahis_page) {
    const bool direct = state().bahis_direct;
    state().bahis_menu = state().bahis_direct = false;
    if (direct && !state().prewarm) {
      c.emit(UiActionKind::MenuClose);
      return;
    }
  }
  // [3.7 T-CILASON 4] YOF-8: Tab closes the menu from its pages too, as on its first page and on "Kim kimi patlattı?" (the pages reset with the menu:
  // ui.cpp). While a push-to-talk key is being chosen the keys do not come here
  const auto tab_closes = [&] {
    if (state().prewarm || state().kick_slot >= 0 || !ImGui::IsKeyPressed(ImGuiKey_Tab, false)) return;
    state().bahis_menu = false;
    c.emit(UiActionKind::MenuClose);
  };
  if (bahis_page && !c.modal) {
    draw_bahis_menu(c);
    tab_closes();
    return;
  }
  if (voice_row && state().voice_menu && !c.modal) {
    draw_voice_menu(c);
    tab_closes();
    return;
  }
  if (state().filter_menu && !c.modal) {   // [3.7 Y-OYUNFILTRE]
    draw_filter_menu(c);
    tab_closes();
    return;
  }
  const bool matris_row = matris_offered_now(c);   // [3.5 OLUM-MATRIS] "Kim kimi patlattı?"
  if (state().matris_menu && !c.modal) {
    draw_matris_menu(c);
    return;
  }
  const bool players_row = players_page_due(c);   // [3.5 SEC-8B] the host's "Oyuncular" page
  if (state().players_menu && !players_row) state().players_menu = false;
  if (players_row && state().players_menu && (!c.modal || state().kick_slot >= 0)) {   // the kick card lies over the page, its rows disabled
    draw_players_menu(c);
    tab_closes();
    return;
  }
  p.rect_filled(c.full(), 0, rgba(5, 8, 24, 150));
  struct Item {
    const char* id;
    Icon icon;
    std::string label;
    int toggle;  // -1 none, else 0/1
    bool danger;
  };
  std::vector<Item> items;
  items.push_back({"m_resume", Icon::Play, c.T("Devam", "Resume"), -1, false});
  // [3.6 DURUM-UYGULAMA] the host's answer to the first newcomer's question (the card over the match names it)
  const UiDurumAsk* ask = c.in.durum.on && !c.in.durum.asks.empty() ? &c.in.durum.asks.front() : nullptr;
  if (ask) {
    items.push_back({"m_durum_yes", Icon::Check, durum_yes_label(c, *ask), -1, false});
    items.push_back({"m_durum_no", Icon::Close, c.T("Hayır, bu tur katılmasın", "No, not this time"), -1, false});   // PROPOSAL
  }
  if (matris_row) items.push_back({"m_matris", Icon::Info, c.T(matris_text::kMenuRow.tr, matris_text::kMenuRow.en), -1, false});   // [3.5 OLUM-MATRIS]
  items.push_back({"m_tags", Icon::Tag, c.T("İsim etiketleri", "Name tags"), s.name_tags_on ? 1 : 0, false});
  items.push_back({"m_fps", Icon::Gauge, c.T("FPS sayacı", "FPS counter"), s.fps_counter_on ? 1 : 0, false});
  screens::SettingsView fv;   // [3.7 Y-OYUNFILTRE] ruling 379: Ayarlar > Ekran's "Görüntü filtresi", the same saved choice (A opens its page)
  screens::settings_filter(c, fv);
  const bool mobile = c.f.mobile_small();   // [MUI-1] a bottom sheet (portrait) or a right-hand panel (phone landscape); the rows scroll
  // [3.7 T-CILASON 4] YOF-9: a phone held sideways shows about four rows: there the sound rows come before the filter
  if (!mobile) items.push_back({"m_filter", Icon::Eye, fv.filter_label, -1, false});
  items.push_back({"m_sound", s.sound_on ? Icon::Sound : Icon::SoundOff, c.T("Ses", "Sound"), s.sound_on ? 1 : 0, false});
  // [3.5 SES-TAB] ruling 256: the settings board's "Müzik" / "Efektler" sliders (the same two values, this device only) right under "Ses"
  items.push_back({"m_music", Icon::Sound, c.T("Müzik", "Music"), -1, false});
  items.push_back({"m_effects", Icon::Sound, c.T("Efektler", "Effects"), -1, false});
  if (mobile) items.push_back({"m_filter", Icon::Eye, fv.filter_label, -1, false});
  if (bahis.open) items.push_back({"m_bahis", Icon::Info, c.T("Kim kazanır?", "Who wins?"), -1, false});   // [v3.1 B13]
  if (voice_row) items.push_back({"m_voice", c.in.voice.enabled ? Icon::Mic : Icon::MicOff, c.T("Sesli sohbet", "Voice chat"), -1, false});
  if (players_row) items.push_back({"m_players", Icon::Exit, c.T("Oyuncu at", "Kick player"), -1, false});   // [3.5 SEC-8B; ODA-AT: "Oyuncu at"]
  if (!pad_only(c.in.platform) && !c.in.platform.mobile()) {   // [3.5 PS4-12] no Tam ekran on the PS4 either. [MUI-1] the phone's window is always immersive
    items.push_back({"m_full", Icon::Fullscreen, c.T("Tam ekran", "Fullscreen"), s.fullscreen != FullscreenMode::Off ? 1 : 0, false});
  }
  // [CILA2-UI] V3V-1: no "Kontroller" in a room match: that board is no session state, so this station would stop stepping and the
  // whole room would wait for it (the voice rule of ui_input.h); single player, party and replay keep the row
  // [3.7 X-GIRIS H-353] nor on a seat of a running network match without a room around it (a returned player, a newcomer: menu_runs)
  if (m.kind != MatchKind::Room && !(m.kind == MatchKind::Party && m.menu_runs)) items.push_back({"m_controls", Icon::Gamepad, c.T("Kontroller", "Controls"), -1, false});
  // [v22-replay] this match is being recorded: keep it for good (a switch: [3.7 CO-1] the same row turns it off again)
  // [T-CILA2 CO-1-NAME] PROPOSED wording (was "Tekrarı kaydet" / "Keep the replay"): the row keeps this match's replay for good; the owner decides
  if (m.replay_recording) items.push_back({"m_replay", Icon::Play, c.T("Bu oyunu sakla", "Keep this game"), m.replay_kept ? 1 : 0, false});
  items.push_back({"m_leave", Icon::Exit,
                   m.spect.active && m.spect.replay ? c.T("Tekrardan çık", "Leave the replay")   // [B5-2]
                   : m.spect.active                 ? c.T("İzlemeyi bırak", "Stop watching")   // [SEY-9]
                   : m.kind == MatchKind::Room && !(m.menu_runs && !c.in.room.present) ? c.T("Odadan çık", "Leave the room")   // [3.7 X-GIRIS H-353] a returned player that is not in the room leaves the game
                                               : c.T("Oyundan çık", "Quit the game"),
                   -1, true});
  // [3.5 ODA-YETKI] ruling 213: the owner of an internet room closes it for everybody (asks first when others are in it)
  if (m.kind == MatchKind::Room && !m.spect.active && c.in.room.can_close)
    items.push_back({"m_close_room", Icon::Close, c.T("Odayı kapat", "Close the room"), -1, true});
  if (screens::quit_offered(c.in)) items.push_back({"m_quit", Icon::Close, c.T("Uygulamayı kapat", "Quit the app"), -1, true});   // task E, G06 F2
  float item_h = mobile ? 52.0f : (c.f.compact ? 44.0f : 48.0f), step = item_h + 8;
  if (!mobile) {   // [3.5 SES-TAB] two more rows: shrink the rows (down to 36 + 6) so the longest list still fits the window as the voice page does
    const float fit = std::floor((c.f.h - 20 - 154) / float(items.size()));
    if (fit < step) {
      step = std::max(fit, 42.0f);
      item_h = step - 6;
    }
  }
  // [CILA2-UI] W1-E-K4: 440 wide (was 400, as the "Kim kazanır?" page): the Ses row's volume bar was ~95 points at 1280x720, now ~135
  float mw = 440, mh = 110 + float(items.size()) * step + 44;
  Rect r = Rect::xywh(c.f.w / 2 - mw / 2, std::max(10.0f, c.f.h / 2 - mh / 2), mw, mh);
  if (mobile) {
    if (c.f.portrait()) {
      mw = std::min(c.f.w, 560.0f);
      mh = std::min(mh, c.f.h - 40.0f);
      r = Rect::xywh(c.f.w / 2 - mw / 2, c.f.h - mh, mw, mh);
    } else {
      mw = std::min(420.0f, c.f.w * 0.5f);
      r = Rect::xywh(c.f.w - mw, 0, mw, c.f.h);
    }
  }
  bool scroll_rows = mobile;
  const Rect list_rect = fit_page(c, r, mobile, float(items.size()) * step + 8, is_ps4(c.in.platform) ? 68.0f : 44.0f, scroll_rows);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, rgb(255, 138, 61));
  p.text(ImVec2(r.x0 + 28, r.y0 + 38), Align::LeftCenter, Face::Display, 28, col::kText, c.T("Menü", "Menu"));
  const char* sub = menu_run_line(c);
  p.text(ImVec2(r.x0 + 28, r.y0 + 72), Align::LeftCenter, Face::Bold, 15, col::kMuted, sub);
  // [3.7 T-CILASON 4] YOF-6: "açık" / "kapalı" beside the switches only when every such row has room for the longer one (a narrow phone has not: it
  // lay over the label); the switch itself says it. All rows or none, so the column stays even
  const float item_w = mw - 48 - (scroll_rows && rows_scroll(float(items.size()) * step + 8, list_rect) ? 12.0f : 0.0f);
  const float word_w = std::max(p.measure(Face::Bold, 14, c.T("açık", "on")).x, p.measure(Face::Bold, 14, c.T("kapalı", "off")).x);
  bool words = true;
  for (const Item& it : items)
    if (it.toggle >= 0 && std::string(it.id) != "m_sound") words = words && 52 + p.measure(Face::Black, 18, it.label).x + 8 + word_w + 10 + 62 + 18 <= item_w;
  auto draw_items = [&](Ctx& c) {
  const Painter& p = c.p;
  float y = mobile ? list_rect.y0 : r.y0 + 98;
  for (size_t i = 0; i < items.size(); ++i) {
    const Item& it = items[i];
    const Rect ir = Rect::xywh(r.x0 + 24, y, item_w, item_h);
    const Hit h = hit(c, ir, it.id, true, i == 0);
    const std::string id = it.id;
    const bool sound_row = id == "m_sound";
    const bool mix_row = id == "m_music" || id == "m_effects";   // [3.5 SES-TAB]
    const int steps = (sound_row || mix_row) && !c.modal ? claim_left_right() : 0;   // task E: left/right = volume, the focus stays
    const unsigned int item_id = ImGui::GetItemID();
    const bool hot = h.focused || h.hovered;
    const ImU32 fill = it.danger ? rgb(90, 26, 42) : col::kRow;
    p.rect_filled(ir, item_h / 2, hot ? mix(fill, IM_COL32_WHITE, 0.08f) : fill);
    p.rect_stroke(ir, item_h / 2, hot ? 3.0f : 1.5f, hot ? col::kFocus : col::kPanelBorder);
    const ImU32 tc = it.danger ? rgb(255, 190, 190) : col::kText;
    paint_icon(p, ImVec2(ir.x0 + 28, ir.cy()), it.icon, 20, tc);
    const Rect lr = p.text(ImVec2(ir.x0 + 52, ir.cy()), Align::LeftCenter, Face::Black, 18, tc, it.label);
    bool bar_click = false;
    // the level bar of a row (the Ses row and, [3.5 SES-TAB], Müzik / Efektler): left/right steps, a mouse press or a sideways finger drag
    // sets it where the pointer is, a tap too; returns the new value (the caller draws the percent and emits)
    auto level_bar = [&](const Rect& bar, int vol, bool dim) {
      if (steps != 0) vol = volume_step(vol, steps);
      if (bar.w() >= 40) {
        const Rect bar_hit = bar.expand(6);
        const ImGuiIO& io = ImGui::GetIO();
        const ImVec2 press(p.to_design_x(io.MouseClickedPos[0].x), p.to_design_y(io.MouseClickedPos[0].y));
        // a mouse press that started on the bar (not a pad A after an old click there: MouseClickedPos is stale then)
        bar_click = bar_hit.contains(press) && (ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsMouseReleased(ImGuiMouseButton_Left));
        const bool finger = io.MouseSource == ImGuiMouseSource_TouchScreen;   // [DPAD-1] a vertical drag on the bar scrolls the rows, it does not move the volume
        if (h.held && bar_click && ImGui::IsMouseDown(ImGuiMouseButton_Left) && (!finger || touch_drag_is_horizontal(p.S))) {
          const float mx = p.to_design_x(io.MousePos.x);
          vol = int(std::lround(std::clamp((mx - bar.x0) / bar.w(), 0.0f, 1.0f) * 20.0f)) * 5;
        } else if (finger && h.clicked && bar_click) {   // a tap on the bar sets it where the finger lay
          const float mx = p.to_design_x(io.MouseClickedPos[0].x);
          vol = int(std::lround(std::clamp((mx - bar.x0) / bar.w(), 0.0f, 1.0f) * 20.0f)) * 5;
        }
        paint_level_bar(p, bar.shrink2(6, 0), vol, dim, hot);
      }
      return vol;
    };
    if (mix_row) {   // [3.5 SES-TAB] [icon] [label] [bar] [%80]: no switch (the sound switch is the Ses row)
      const int cur = std::clamp(id == "m_music" ? s.music_volume : s.effects_volume, 0, 100);
      const float vw = p.measure(Face::Bold, 14, percent_text(c, 100)).x;
      const float vx = mobile ? ir.x1 - 22 : ir.x1 - 18 - 62 - 10;   // the Ses row's percent column, so the three values line up (a phone needs the width)
      const float lw = std::max(p.measure(Face::Black, 18, c.T("Müzik", "Music")).x, p.measure(Face::Black, 18, c.T("Efektler", "Effects")).x);
      const Rect bar = Rect{ir.x0 + 52 + lw + 18, ir.y0, vx - vw - 14, ir.y1};   // both bars start at the same x
      const int vol = level_bar(bar, cur, !s.sound_on);
      p.text(ImVec2(vx, ir.cy()), Align::RightCenter, Face::Bold, 14, s.sound_on ? col::kText : col::kMuted, percent_text(c, vol));
      if (vol != cur) c.emit(id == "m_music" ? UiActionKind::SetMusicVolume : UiActionKind::SetEffectsVolume, vol);
    }
    if (it.toggle >= 0) {
      const bool on = it.toggle == 1;
      const Rect sw = Rect::xywh(ir.x1 - 18 - 62, ir.cy() - 14, 62, 28);
      p.rect_filled(sw, 14, on ? col::kGoTop : col::kField);
      p.rect_stroke(sw, 14, 2, on ? col::kGoBorder : col::kPanelBorder);
      p.circle_filled(ImVec2(on ? sw.x1 - 14 : sw.x0 + 14, sw.cy()), 10, on ? col::kText : col::kMuted);
      if (sound_row) {
        // task E: the volume on the row: [Ses] [bar] [%80] [switch]; a click or drag on the bar sets it
        int vol = std::clamp(s.volume, 0, 100);
        const float vx = sw.x0 - 10;
        const float vw = p.measure(Face::Bold, 14, percent_text(c, 100)).x;
        const Rect bar = Rect{lr.x1 + 18, ir.y0, vx - vw - 14, ir.y1};
        vol = level_bar(bar, vol, !on);
        const std::string pct = percent_text(c, vol);
        p.text(ImVec2(vx, sw.cy()), Align::RightCenter, Face::Bold, 14, on ? col::kText : col::kMuted, pct);
        if (vol != std::clamp(s.volume, 0, 100)) c.emit(UiActionKind::SetVolume, vol);
      } else if (words) {
        p.text(ImVec2(sw.x0 - 10, sw.cy()), Align::RightCenter, Face::Bold, 14, on ? col::kGreen : col::kMuted, on ? c.T("açık", "on") : c.T("kapalı", "off"));
      }
    }
    if (id == "m_bahis") {   // [v3.1 B13] the own pick (or "seç") and a chevron: A opens the pick page
      const std::optional<UiBet> own = bahis_own(c);
      const std::string st = own ? bahis_seat_name(c, own->pick) : std::string(c.T("seç", "pick"));
      paint_icon(p, ImVec2(ir.x1 - 26, ir.cy()), Icon::Chevron, 18, col::kText);
      p.text(ImVec2(ir.x1 - 44, ir.cy()), Align::RightCenter, Face::Bold, 14, own ? col::kFocusPurple : col::kMuted,
             p.fit(st, Face::Bold, 14, ir.w() - (lr.x1 - ir.x0) - 60));
    }
    if (id == "m_players" || id == "m_matris") paint_icon(p, ImVec2(ir.x1 - 26, ir.cy()), Icon::Chevron, 18, col::kText);   // [3.5 SEC-8B] A opens the page
    if (id == "m_filter") {   // [3.7 Y-OYUNFILTRE] the shown filter (yellow while it is tried) and a chevron: A opens the page
      paint_icon(p, ImVec2(ir.x1 - 26, ir.cy()), Icon::Chevron, 18, col::kText);
      p.text(ImVec2(ir.x1 - 44, ir.cy()), Align::RightCenter, Face::Bold, 14, c.in.display.checking ? col::kYellow : fv.filter_usable ? col::kSoft : col::kMuted,
             p.fit(fv.filter_names[size_t(fv.filter_sel)], Face::Bold, 14, ir.x1 - 44 - 6 - lr.x1));
    }
    if (id == "m_voice") {   // [v3-voice] "açık · %80" / "kapalı" and a chevron: A opens the voice page
      const std::string st = c.in.voice.enabled ? std::string(c.T("açık · ", "on · ")) + percent_text(c, std::clamp(c.in.voice.volume, 0, 200), 200)
                                                : std::string(c.T("kapalı", "off"));
      paint_icon(p, ImVec2(ir.x1 - 26, ir.cy()), Icon::Chevron, 18, col::kText);
      p.text(ImVec2(ir.x1 - 44, ir.cy()), Align::RightCenter, Face::Bold, 14, c.in.voice.enabled ? col::kGreen : col::kMuted, st);
    }
    if (h.clicked && !bar_click) {
      if (id == "m_bahis") {   // [v3.1 B13]
        state().bahis_menu = true;
        state().want_default_focus = true;
      } else if (id == "m_voice") {
        state().voice_menu = true;
        state().want_default_focus = true;
      } else if (id == "m_filter") {   // [3.7 Y-OYUNFILTRE]
        state().filter_menu = true;
        state().want_default_focus = true;
      } else if (id == "m_players") {   // [3.5 SEC-8B]
        state().players_menu = true;
        state().want_default_focus = true;
      } else if (id == "m_matris") {   // [3.5 OLUM-MATRIS] the card as a page; Geri comes back here
        matris_open(c, false);
      } else if (id == "m_durum_yes" && ask) c.emit(UiActionKind::DurumAnswer, 1, ask->spect);   // [3.6 DURUM-UYGULAMA]
      else if (id == "m_durum_no" && ask) c.emit(UiActionKind::DurumAnswer, 0, ask->spect);
      else if (id == "m_resume") c.emit(UiActionKind::MenuClose);
      else if (id == "m_tags") c.emit(UiActionKind::SetNameTags, s.name_tags_on ? 0 : 1);
      else if (id == "m_fps") c.emit(UiActionKind::SetFpsCounter, s.fps_counter_on ? 0 : 1);
      else if (id == "m_sound") c.emit(UiActionKind::SetSound, s.sound_on ? 0 : 1);
      else if (id == "m_full") c.emit(UiActionKind::ToggleFullscreen);
      else if (id == "m_controls" && m.kind != MatchKind::Room) c.emit(nav_action(AppState::Controls, 0));
      else if (id == "m_replay") c.emit(UiActionKind::ReplayKeepCurrent);   // [v22-replay]
      else if (id == "m_leave") screens::leave_room_asked(c);   // [3.5 UI-KUCUK] a LAN host in a game with players in the room is asked first
      else if (id == "m_close_room") screens::owner_card_close_asked(c, false);   // [3.5 ODA-YETKI]
      else if (id == "m_quit") screens::open_quit_confirm(c, true, item_id);   // task E: always asks, with the match line
    }
    y += step;
  }
  };
  if (scroll_rows) screens::scroll_area(c, list_rect, "m_tab_rows", float(items.size()) * step + 8, draw_items);
  else draw_items(c);
  const bool pad = pad_hints(c.in);   // [3.5 PS4-12]
  if (!mobile && !touch_hints(c.in)) paint_hint_centered(p, ImVec2(r.cx(), r.y1 - 26), Face::Bold, 14, col::kFaint,
         pad ? std::string(back_name(c.in)) + c.T(": devam", ": resume") : std::string(c.T("Esc ya da Tab: devam", "Esc or Tab: resume")), r.w() - 24);
  if (!mobile && is_ps4(c.in.platform))   // [3.5 PS4-12] the touch hint: the lower screen is touched with the right stick + R2 (PS4-9)
    paint_hint_centered(p, ImVec2(r.cx(), r.y1 - 48), Face::Bold, 14, col::kFaint, c.T("Alt ekran: sağ çubuk + {R2}", "Lower screen: right stick + {R2}"), r.w() - 24);
  // while the quit card is open, B / Esc belongs to it (it closes the card, not the menu)
  if (!c.modal && !state().quit_confirm && state().kick_slot < 0 && state().owner_card == 0 && (back_pressed() || (!state().prewarm && ImGui::IsKeyPressed(ImGuiKey_Tab, false)))) c.emit(UiActionKind::MenuClose);
}

}  // namespace blt2::ui::overlay
