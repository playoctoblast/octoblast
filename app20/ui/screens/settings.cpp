// app20/ui/screens/settings.cpp -- Ayarlar (canvas Ayarlar.dc.html + NotAyarlar; screens.rs s_settings). U3 changes
// (U3_PLAN 4): "İki ekran" and "Görüntü keskinliği" are gone (one window), the FPS counter toggle is new (SPEC 6).
// Every change is emitted at once ("Değişiklikler kendiliğinden kaydedilir"). Owner: track B.
// Task E (v2.1): a "Ses" panel under Ekran (on/off + the "Ses seviyesi" slider, V21-SES) and a "Uygulamayı kapat"
// button under Gelişmiş (U3-Q1; on the Switch too since the G06 fix round, mapped to the platform exit by the host):
// direct outside a match, asks first when Ayarlar was opened from the Tab menu (back_to == MatchMenu), with the Tab
// menu's wording.
#include "imgui_internal.h"
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"
#include "ui/screens/settings_view.h"   // [3.6 I-EKRAN] the content, shared with the phone board

namespace blt2::ui::screens {

namespace {

// [3.6 I-EKRAN] a Kapalı / Açık switch of a shared row in `r`
void onoff_cells(Ctx& c, const Rect& r, const SettingRow& row) {
  const int k = segmented(c, r, row.id, {row.options[0], row.options[1]}, row.value);
  if (k >= 0 && k != row.value) row.apply(c, k);
}

// the Ses panel's rows after the volume: the advance of one (the roomy rhythm: 52 a slider row, 54 a switch row, + 22 a caption; tight:
// 40 each, + 24 a caption), the panel's height from them (330 roomy = 1.0's 172 + 54 + 104; 208 tight; + 76 / 64 for the TEST sound set)
float sound_row_advance(const SettingRow& r, bool tight) {
  float a = r.kind == SettingRow::Kind::Slider ? (tight ? 40.0f : 52.0f) : (tight ? 40.0f : 54.0f);
  if (!r.caption.empty()) a += tight ? 24.0f : 22.0f;
  return a;
}
float sound_panel_h(const SettingsView& v, bool tight) {
  float h = tight ? 44.0f + 40.0f : 162.0f;   // the first one-line row's top (tight: the volume is one of them)
  for (const SettingRow& r : v.sound_rows) h += sound_row_advance(r, tight);
  return h + (tight ? 4.0f : 10.0f);
}

// one line of the Ses panel at `y`: the label left, the slider (mixw) or the switch (segw) right; returns the advance to the next row
float sound_row(Ctx& c, float x, float w, float y, float lh, float mixw, float segw, bool tight, const SettingRow& r) {
  const Painter& p = c.p;
  if (r.kind == SettingRow::Kind::Slider) {
    p.text(ImVec2(x, y + lh / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, p.fit(r.label, Face::Black, 15, w - mixw - 8));
    const int nv = slider(c, Rect::xywh(x + w - mixw, y, mixw, lh), r.id, r.value, !r.enabled);
    if (nv >= 0) r.apply(c, nv);
    return sound_row_advance(r, tight);
  }
  // [CILA-UI, CILA2UI-4] the label is cut with an ellipsis before its switch at narrow widths (it was clipped by the switch)
  p.text(ImVec2(x, y + lh / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, p.fit(r.label, Face::Black, 15, w - segw - 8));
  const std::vector<std::string_view> cells(r.options.begin(), r.options.end());
  const int k = segmented(c, Rect::xywh(x + w - segw, y, segw, lh), r.id, cells, r.value, r.enabled);
  if (k >= 0 && k != r.value) r.apply(c, k);
  if (!r.caption.empty())
    p.text(ImVec2(x, y + (tight ? 52.0f : 60.0f)), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, p.fit(r.caption, Face::Bold, 13.5f, w));
  return sound_row_advance(r, tight);
}

}  // namespace

void draw_settings(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1]
    draw_settings_mobile(c);
    return;
  }
  const Painter& p = c.p;
  const UiSettings& s = c.in.settings;
  const SettingsView v = settings_view(c);   // [3.6 I-EKRAN] what the board says and offers; this function only places it
  // [DPAD-1] the pad walks the three columns by position (widgets.cpp natural navigation)
  Title t;
  t.back = c.T("Geri", "Back");
  t.icon = TitleIcon{Icon::Gear, rgb(45, 212, 191), rgb(15, 118, 110)};
  t.title = c.T("Ayarlar", "Settings");
  t.sub = c.T("Değişiklikler kendiliğinden kaydedilir.", "Changes are saved by themselves.");
  const Chrome ch = chrome(c, t, false, false);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const float nh = inline_problem(c, body.min(), body.w());
  const float top = body.y0 + (nh > 0 ? nh + 14 : 0.0f);
  const float gap = 20;
  const float cw = (body.w() - 2 * gap) / 3;
  const float x0 = body.x0;
  // Oyuncu
  {
    const Rect pr = Rect::xywh(x0, top, cw, 310);
    panel(c, pr);
    const float x = pr.x0 + kPad, w = cw - 2 * kPad;
    p.text(ImVec2(x, pr.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Oyuncu", "Player"));
    p.text(ImVec2(x, pr.y0 + 72), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Adın", "Your name"));
    const FieldResult fr = text_field(c, Rect::xywh(x, pr.y0 + 88, w, 52), "name", s.player_name, c.T("En fazla 10 harf", "Up to 10 letters"), 19, 10);
    if (fr.changed) c.emit(UiActionKind::SetPlayerName, 0, -1, fr.text);
    const std::string& note = v.in_game_note;
    p.circle_stroke(ImVec2(x + 8, pr.y0 + 160), 7, 1.5f, col::kSoft);
    p.text(ImVec2(x + 8, pr.y0 + 160), Align::CenterCenter, Face::Black, 10, col::kSoft, "i");
    p.text_block(ImVec2(x + 24, pr.y0 + 150), note, Face::Bold, 14, col::kSoft, w - 24, false, 19);
    p.text(ImVec2(x, pr.y0 + 222), Align::LeftCenter, Face::Black, 15, col::kSoft, c.T("Dil", "Language"));
    const int sel = s.language == Lang::En ? 1 : 0;
    const int k = segmented(c, Rect::xywh(x, pr.y0 + 238, w, 52), "lang", {"Türkçe", "English"}, sel);
    if (k >= 0 && k != sel) c.emit(UiActionKind::SetLanguage, k == 1 ? int(Lang::En) : int(Lang::Tr));
    // [v22-replay] "Oyunları kaydet" (on/off beside the title, as Ses) and, since v3.1, a read-only line on how many are kept
    // [v31 replaykeep] the count is no longer a choice (3.0 offered 3 / 5 / 10): the app keeps the newest matches within a disk
    // cap, oldest deleted first (replay_store.h Retention; settings-file keys replay_keep_matches / replay_cap_mb)
    const char* rb = v.replay_note.c_str();
    // [CILA2-UI] CILAUI K1: the switch stays beside the title when both fit (narrower than 190 if it must, down to 128); else (the
    // 960-point window) it goes on a line of its own under the title. Where 24 points leave the switch under 176 wide (1280x720) the
    // title takes 22 (as Gelişmiş's): a switch that narrow would turn the pad's walk down from Dil's right cell to "Kapalı" (the grid
    // takes the cell nearest in x; check_cila_ui.sh name_rows). The panel grows if the note needs more room.
    const char* rtitle = c.T("Oyunları kaydet", "Record games");
    float tsize = 24.0f;
    float beside = w - p.measure(Face::Display, 24, rtitle).x - 14;
    if (beside < 176.0f) {
      const float b22 = w - p.measure(Face::Display, 22, rtitle).x - 14;
      if (b22 >= 128.0f) tsize = 22.0f, beside = b22;
      if (beside < 176.0f) {   // [TEXT-OYUN] "Oyunları kaydet" is one letter longer than "Maçları kaydet" was: 22 left 1280x720 a switch under 176; 20 gives it back
        const float b20 = w - p.measure(Face::Display, 20, rtitle).x - 14;
        if (b20 >= 176.0f) tsize = 20.0f, beside = b20;
      }
    }
    const bool stacked = beside < 128.0f;
    const float segw = stacked ? std::min(190.0f, w) : std::min({190.0f, w * 0.6f, beside});
    const float note_y = stacked ? 100.0f : 84.0f;   // [SONAN-DAR SO-5] stacked (the 960-point window): 4 points tighter, with the two below, so the row fits above the window's bottom edge
    // [3.5 SONAN-35] under the note, a one-line row "Son An" (Kapalı / Açık): the round-end clips of every player (the label "Son An" / "Last Moment" was approved by the owner, 24 Nov 2026)
    const float son_y = note_y + p.block_height(rb, Face::Bold, 14, w, 19) + (stacked ? 4.0f : 8.0f);   // the row's top, from the panel's top
    const float son_h = 40.0f;
    const float rr_h = std::clamp(son_y + son_h + (stacked ? 6.0f : 10.0f), 172.0f, std::max(172.0f, body.y1 - pr.y1 - 22));
    const Rect rr = Rect::xywh(pr.x0, pr.y1 + 22, cw, rr_h);
    panel(c, rr);
    p.text(ImVec2(x, rr.y0 + 34), Align::LeftCenter, Face::Display, tsize, col::kText, rtitle);
    const Rect seg = stacked ? Rect::xywh(x, rr.y0 + 54, segw, 40) : Rect::xywh(rr.x0 + kPad + w - segw, rr.y0 + 12, segw, 44);
    onoff_cells(c, seg, v.replay_record);
    p.text_block(ImVec2(x, rr.y0 + note_y), rb, Face::Bold, 14, v.replay_note_col, w, false, 19);
    {
      const float sy = rr.y0 + son_y;
      const float ssegw = std::min(190.0f, w * 0.6f);
      p.text(ImVec2(x, sy + son_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, v.son_an.label);
      onoff_cells(c, Rect::xywh(rr.x0 + kPad + w - ssegw, sy, ssegw, son_h), v.son_an);
    }
  }
  // Ekran. [v3-upscale] Tam ekran and FPS sayacı became one-line rows (the label left, the switch right, as "Ses") to
  // make room for "Görüntü filtresi": Standart / xBRZ / CRT / HQx and one status line (the hint, "Deneniyor… N sn" during
  // the 3 s check, or the app's note on the last result); the FPS counter's hint line gave way to it.
  {
    const bool can_fullscreen = v.fullscreen_row;   // [3.5 PS4-12] [3.6 I-EKRAN] not on a phone / tablet either (settings_view.cpp)
    // [W5-CILAUI] SFX-OVERFLOW: when the roomy rows of Ekran + Ses (B1's two sound rows, the TEST channel's third) do not fit
    // under the header, both panels take a tighter rhythm (40-point rows, 16 between the panels): 1280x720 (compact) on every
    // platform and the TEST channel, 1280x800 on the desktop's TEST build
    const bool sfx_test = c.in.identity.is_test_build;
    // [3.5 SES-AYRI-1] + the two one-line rows "Müzik" / "Efektler" (2 x 52 in the roomy rhythm)
    // [3.6 I-EKRAN] the Ses panel's height follows its rows (sound_rows_h): 330 roomy, + 76 for the TEST channel's sound set
    (void)sfx_test;
    const bool tight = top + (can_fullscreen ? 310.0f : 262.0f) + 22.0f + sound_panel_h(v, false) > body.y1;
    const float rh = tight ? 40.0f : 44.0f;   // the height of a one-line row's switch
    const Rect er = Rect::xywh(x0 + cw + gap, top, cw, tight ? (can_fullscreen ? 262.0f : 216.0f) : (can_fullscreen ? 310.0f : 262.0f));
    panel(c, er);
    const float x = er.x0 + kPad, w = cw - 2 * kPad;
    const float rowsegw = std::min(190.0f, w * 0.6f);
    p.text(ImVec2(x, er.y0 + (tight ? 26 : 34)), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Ekran", "Display"));
    float y = er.y0 + (tight ? 44 : 58);
    if (can_fullscreen) {
      p.text(ImVec2(x, y + rh / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, v.fullscreen.label);
      onoff_cells(c, Rect::xywh(x + w - rowsegw, y, rowsegw, rh), v.fullscreen);
      y += tight ? 46 : 52;
    }
    p.text(ImVec2(x, y + rh / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, v.fps.label);
    onoff_cells(c, Rect::xywh(x + w - rowsegw, y, rowsegw, rh), v.fps);
    y += tight ? 54 : 68;
    // [v3-upscale] Görüntü filtresi (the Switch: the value of the current mode, docked or handheld)
    p.text(ImVec2(x, y), Align::LeftCenter, Face::Black, 15, col::kSoft, v.filter_label);
    {
      const std::vector<std::string_view> names(v.filter_names.begin(), v.filter_names.end());
      const int dk = segmented(c, Rect::xywh(x, y + (tight ? 14 : 16), w, tight ? 40.0f : 52.0f), "display_filter", names, v.filter_sel, v.filter_usable, v.filter_grey);
      if (dk >= 0) settings_pick_filter(c, v, dk);
    }
    const std::string& status = v.filter_status;
    const ImU32 scol = v.filter_status_col;
    p.text_block(ImVec2(x, y + (tight ? 62 : 76)), status, Face::Bold, 14, scol, w, false, 19);
    // task E (V21-SES): Ses -- on/off beside the title, the volume slider under it (fits 1280x720 compact)
    // [B1] + "Menü sesleri" (a row of its own under the slider) and, on the TEST channel only, "Ses seti (deneme)": the three
    // candidate sets to listen to and choose from (the live build has the one chosen set and no such row)
    // [3.5 SES-AYRI-1] + "Müzik" and "Efektler" (texts PROPOSED): one-line rows, the label left and a slider of the game volume's
    // look on the right; keyboard, pad (left / right on the focused slider) and touch as the volume slider, applied while dragging.
    // Roomy: the volume keeps its label line and full-width slider, the two rows follow (44 high, 52 apart). Tight (1280x720, the
    // 1280x800 TEST build): every row is one line, 36 high and 40 apart, the volume too, so the TEST channel's panel still ends
    // above the window's edge (8 points more than before the two rows).
    const float lh = tight ? 36.0f : rh;          // a one-line row's height in this panel
    const float step = tight ? 40.0f : 52.0f;     // and the distance between two rows
    const Rect sr = Rect::xywh(er.x0, er.y1 + (tight ? 16.0f : 22.0f), cw, sound_panel_h(v, tight));
    panel(c, sr);
    p.text(ImVec2(x, sr.y0 + (tight ? 22 : 34)), Align::LeftCenter, Face::Display, 24, col::kText, v.sound.label);
    const float segw = std::min(190.0f, w * 0.6f);
    onoff_cells(c, Rect::xywh(sr.x0 + kPad + w - segw, sr.y0 + (tight ? 4 : 12), segw, lh), v.sound);
    const float mixw = std::max(150.0f, w - 112.0f);   // [3.5 SES-AYRI-1] a one-line row's slider
    float ry = sr.y0 + (tight ? 44 : 162);              // the first one-line slider row's top
    if (tight) {
      sound_row(c, x, w, ry, lh, mixw, segw, true, v.volume);
      ry += step;
    } else {
      p.text(ImVec2(x, sr.y0 + 82), Align::LeftCenter, Face::Black, 15, col::kSoft, v.volume.label);
      const int nv = slider(c, Rect::xywh(x, sr.y0 + 98, w, 52.0f), v.volume.id, v.volume.value, !v.volume.enabled);
      if (nv >= 0) v.volume.apply(c, nv);
    }
    // [3.6 I-EKRAN] Müzik, Efektler, Menü sesleri and the TEST channel's sound set: the shared list (settings_view.h), one line each
    for (const SettingRow& r : v.sound_rows) ry += sound_row(c, x, w, ry, lh, mixw, segw, tight, r);
  }
  // Kontroller + Gelişmiş
  {
    // [3.6 TURBO-AYAR] under the button: the "Turbo bomba" switch row and its hint (the panel grows by them)
    const float tb_y = 210.0f, tb_h = 40.0f;   // the switch row's top (from the panel's top) and height
    const float tb_note_h = p.block_height(v.bomb_turbo_note, Face::Bold, 14, cw - 2 * kPad, 19);
    // [3.7 Z-ANAHTAR] with the "Spiker" row the rows under the panel are one more: where they do not fit at their size they are lower and closer together,
    // and in a small window (800x600, 1024x576: they ran out of it before) they are short buttons, two in a line; the turbo hint gives way if it must
    const float kr_h = tb_y + tb_h + 6 + tb_note_h + 14, quit_h = v.quit_row ? (c.f.compact ? 50.0f : 54.0f) : 0.0f;
    const float rows_n = v.voice_row ? 3.0f : 2.0f, rows_g = rows_n + (v.quit_row ? 1.0f : 0.0f);
    const bool tiles = v.own_key_row && rows_n * 52 + rows_g * 8 + quit_h > body.y1 - top - kr_h;
    const bool hint = !tiles || body.y1 - top - kr_h >= 2 * 42 + 2 * 8;
    const Rect kr = Rect::xywh(x0 + 2 * (cw + gap), top, cw, hint ? kr_h : tb_y + tb_h + 12);
    panel(c, kr);
    const float x = kr.x0 + kPad, w = cw - 2 * kPad;
    p.text(ImVec2(x, kr.y0 + 34), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Kontroller", "Controls"));
    // [CILA2-UI] CILAUI K3: no keyboard on a Switch: Parti Modu's sentence for P1 there, then the other two (text approval pending)
    p.text_block(ImVec2(x, kr.y0 + 56), v.controls_note, Face::Bold, 15, col::kMuted, w, false, 20);   // [3.5 PS4-12] [3.6 I-EKRAN] settings_view.cpp
    const bool to_controls = button(c, Rect::xywh(x, kr.y0 + 140, w, 54), "to_controls", Btn::Outline, Icon::Gamepad, c.T("Kontrolcüleri ve tuşları ayarla", "Set up pads and buttons"), 17).clicked;
    nav_link(ImGuiDir_Up, "back");   // [DPAD-1] D-11 / REV-CILAUI-1: up from the first button of the third column is "Geri" (the owner's reading of the report)
    if (to_controls) c.emit(nav_action(AppState::Controls, 0));
    {   // [3.6 TURBO-AYAR] "Turbo bomba": the label left, the switch right (as "Son An"), the hint under it
      const float ty = kr.y0 + tb_y;
      const float tsegw = std::min(190.0f, w * 0.5f);   // (half: the label stays whole at 960x720)
      p.text(ImVec2(x, ty + tb_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, p.fit(v.bomb_turbo.label, Face::Black, 15, w - tsegw - 8));
      onoff_cells(c, Rect::xywh(x + w - tsegw, ty, tsegw, tb_h), v.bomb_turbo);
      if (hint) p.text_block(ImVec2(x, ty + tb_h + 6), v.bomb_turbo_note, Face::Bold, 14, col::kMuted, w, false, 19);
    }
    if (tiles) {
      const float g = 8, tw = (cw - g) / 2, th = std::clamp((body.y1 - kr.y1 - 2 * g) / 2, 40.0f, 48.0f);
      int at = 0;
      const auto tile = [&](const char* id, Btn kind, const std::string& text) {
        const Rect r = Rect::xywh(kr.x0 + float(at % 2) * (tw + g), kr.y1 + g + float(at / 2) * (th + g), tw, th);
        ++at;
        return button(c, r, id, kind, std::nullopt, p.fit(text, Face::Black, 14.5f, tw - 20), 14.5f).clicked;
      };
      if (tile("to_adv", Btn::Nav, c.T("Gelişmiş", "Advanced"))) c.emit(nav_action(AppState::Advanced));
      if (v.voice_row && tile("to_voice", Btn::Nav, c.T("Sesli sohbet", "Voice chat"))) c.emit(nav_action(AppState::Voice));
      if (tile("to_own_key", Btn::Nav, c.T("Spiker", "Commentator"))) c.emit(nav_action(AppState::OwnKey));
      if (v.quit_row) {
        const bool quit = tile("quit_app", Btn::Danger, c.T("Kapat", "Quit"));
        const unsigned int quit_id = ImGui::GetItemID();
        if (quit) settings_quit(c, quit_id);
      }
      return;
    }
    float rh_adv = 76, rh_voice = c.f.compact ? 70.0f : 76.0f, rgap = 22;
    if (v.own_key_row) {
      const float n = rows_n, room = body.y1 - kr.y1 - quit_h, gaps = rows_g;
      if (rh_adv + (n - 1) * rh_voice + gaps * rgap > room) {
        rgap = std::clamp((room - n * 60.0f) / gaps, 8.0f, 22.0f);
        rh_adv = rh_voice = std::clamp((room - gaps * rgap) / n, 52.0f, 76.0f);
      }
    }
    const Rect ar = Rect::xywh(kr.x0, kr.y1 + rgap, cw, rh_adv);
    const Hit h = hit(c, ar, "to_adv");
    const bool voice = v.voice_row;   // [v3-voice] the Sesli sohbet row
    panel(c, ar);
    p.text(ImVec2(ar.x0 + kPad, ar.cy() - 12), Align::LeftCenter, Face::Display, 22, col::kText, c.T("Gelişmiş", "Advanced"));
    const Rect ib = Rect::xywh(ar.x1 - 16 - 48, ar.cy() - 24, 48, 48);
    // [CILA-UI, CILA2UI-4] the subtitle stops before the chevron box (at 960 px it ran under it)
    p.text(ImVec2(ar.x0 + kPad, ar.cy() + 14), Align::LeftCenter, Face::Bold, 14.5f, col::kMuted,
           p.fit(c.T("Çoğu kişinin buna ihtiyacı olmaz.", "Most people never need this."), Face::Bold, 14.5f, ib.x0 - 10 - (ar.x0 + kPad)));
    p.rect_filled(ib, 12, h.hovered ? col::kRowHover : col::kRow);
    p.rect_stroke(ib, 12, 2, col::kPanelBorder);
    paint_icon(p, ib.center(), Icon::Chevron, 22, col::kText);
    if (h.focused) focus_ring(c, ar, 22);
    if (h.clicked) c.emit(nav_action(AppState::Advanced));
    // [v3-voice] "Sesli sohbet" under Gelişmiş, in the same look (a row with a chevron)
    float below = ar.y1;
    if (voice) {
      const Rect vr = Rect::xywh(kr.x0, ar.y1 + rgap, cw, rh_voice);
      const Hit vh = hit(c, vr, "to_voice");
      panel(c, vr);
      paint_icon(p, ImVec2(vr.x0 + kPad + 10, vr.cy()), v.voice_icon, 22, col::kText);
      p.text(ImVec2(vr.x0 + kPad + 32, vr.y0 + (v.own_key_row ? vr.h() / 2 - 12 : 25)), Align::LeftCenter, Face::Display, 22, col::kText, c.T("Sesli sohbet", "Voice chat"));
      // the sub line (push-to-talk keys, "şimdilik …" in yellow while this run's toggle holds the other mode): settings_view.cpp
      p.text(ImVec2(vr.x0 + kPad + 32, vr.y0 + (v.own_key_row ? vr.h() / 2 + 14 : 50)), Align::LeftCenter, Face::Bold, 14.5f, v.voice_sub_yellow ? col::kYellow : col::kMuted,
             p.fit(v.voice_sub, Face::Bold, 14.5f, vr.w() - kPad - 32 - 74));
      const Rect vb = Rect::xywh(vr.x1 - 16 - 48, vr.cy() - 24, 48, 48);
      p.rect_filled(vb, 12, vh.hovered ? col::kRowHover : col::kRow);
      p.rect_stroke(vb, 12, 2, col::kPanelBorder);
      paint_icon(p, vb.center(), Icon::Chevron, 22, col::kText);
      if (vh.focused) focus_ring(c, vr, 22);
      if (vh.clicked) c.emit(nav_action(AppState::Voice));
      below = vr.y1;
    }
    if (v.own_key_row) {   // [3.7 Z-ANAHTAR] "Spiker", in the look of "Sesli sohbet"
      const Rect kk = Rect::xywh(kr.x0, below + rgap, cw, rh_voice);
      const Hit kh = hit(c, kk, "to_own_key");
      panel(c, kk);
      paint_icon(p, ImVec2(kk.x0 + kPad + 10, kk.cy()), Icon::Chat, 22, col::kText);
      p.text(ImVec2(kk.x0 + kPad + 32, kk.cy() - 12), Align::LeftCenter, Face::Display, 22, col::kText, c.T("Spiker", "Commentator"));
      p.text(ImVec2(kk.x0 + kPad + 32, kk.cy() + 14), Align::LeftCenter, Face::Bold, 14.5f, col::kMuted, p.fit(v.own_key_sub, Face::Bold, 14.5f, kk.w() - kPad - 32 - 74));
      const Rect kb = Rect::xywh(kk.x1 - 16 - 48, kk.cy() - 24, 48, 48);
      p.rect_filled(kb, 12, kh.hovered ? col::kRowHover : col::kRow);
      p.rect_stroke(kb, 12, 2, col::kPanelBorder);
      paint_icon(p, kb.center(), Icon::Chevron, 22, col::kText);
      if (kh.focused) focus_ring(c, kk, 22);
      if (kh.clicked) c.emit(nav_action(AppState::OwnKey));
      below = kk.y1;
    }
    // task E (U3-Q1): quit the app; asks first while a match runs (Ayarlar opened from the Tab menu)
    if (v.quit_row) {   // G06 fix F2
      const Rect qr = Rect::xywh(kr.x0, below + rgap, cw, c.f.compact ? 50.0f : 54.0f);
      const bool quit = button(c, qr, "quit_app", Btn::Danger, Icon::Exit, c.T("Uygulamayı kapat", "Quit the app"), 18).clicked;
      const unsigned int quit_id = ImGui::GetItemID();
      if (quit) settings_quit(c, quit_id);
    }
  }
}

}  // namespace blt2::ui::screens
