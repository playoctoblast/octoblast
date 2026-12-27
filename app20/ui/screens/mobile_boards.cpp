// app20/ui/screens/mobile_boards.cpp -- [MUI-1] Ayarlar, Kontroller and Sesli sohbet for the mobile layouts (one scrolling column of
// panels; phone landscape and tablet portrait use the same rows at their own width). Same actions as the desktop boards.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

#include "imgui_internal.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"
#include "ui/screens/controls_view.h"   // [3.6 I-EKRAN]
#include "ui/screens/settings_view.h"   // [3.6 I-EKRAN]

namespace blt2::ui::screens {

namespace {

// [3.7 T-CILA1 REV-2] a name that would wrap to more than `n` lines ends in "…" on the last of them (text_block draws every line it wraps,
// so a four-line name ran over the hint under it)
std::string cap_lines(const Painter& p, const std::string& s, Face f, float size, float w, float lh, int n) {
  const float max_h = float(n) * lh + 0.5f;
  if (p.block_height(s, f, size, w, lh) <= max_h) return s;
  std::string t = s;
  while (!t.empty()) {
    do t.pop_back(); while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xC0) == 0x80);   // one codepoint
    while (!t.empty() && t.back() == ' ') t.pop_back();
    if (p.block_height(t + "\xE2\x80\xA6", f, size, w, lh) <= max_h) return t + "\xE2\x80\xA6";
  }
  return "\xE2\x80\xA6";
}

// the body of a one-column board: the header, the problem card, then the rows in one scroll area
void run_board(Ctx& c, const Title& t, const char* scroll_id, std::vector<MRow> rows, bool back_to_controls_cancel = false) {
  const MobileChrome ch = mobile_chrome(c, t);
  if (ch.back) c.emit(UiActionKind::Back);
  (void)back_to_controls_cancel;
  Rect body = ch.body;
  std::vector<MRow> all;
  if (c.in.problem && shows_problem_inline(c.in.state)) {
    MRow r;
    const float w = body.w() - 12;
    r.h = problem_card_height(c, w, *c.in.problem);
    r.gap_after = 12;
    r.draw = [w](Ctx& cc, const Rect& rc) { problem_card(cc, ImVec2(rc.x0, rc.y0), w, *cc.in.problem, true); };
    all.push_back(r);
  }
  for (MRow& r : rows) all.push_back(std::move(r));
  mobile_rows(c, body, scroll_id, all);
}

}  // namespace

// ─────────────────────────────────────────────── Ayarlar ───────────────────────────────────────────────

void draw_settings_mobile(Ctx& c) {
  const UiSettings& s = c.in.settings;
  const SettingsView v = settings_view(c);   // [3.6 I-EKRAN] the desktop board's content (settings_view.h); this board only places it
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Ayarlar", "Settings");
  const float W = mobile_column(c).w() - 12;
  std::vector<MRow> rows;
  // a shared row as panel lines: a switch row, or the label line and its slider / cells (+ the caption)
  auto add = [](MPanel& pn, const SettingRow& r) {
    const auto apply = r.apply;
    if (r.kind == SettingRow::Kind::OnOff) {
      pn.onoff(r.id, r.label, r.value != 0, r.enabled, apply);
      return;
    }
    pn.label(r.label);
    if (r.kind == SettingRow::Kind::Slider) {
      const int val = r.value;
      pn.slider(r.id, [val](const Ctx&) { return val; }, !r.enabled, 100, apply);
    } else {
      pn.seg(r.id, r.options, r.value, r.enabled, apply);
    }
    if (!r.caption.empty()) pn.note(r.caption, col::kMuted, 13.5f);
  };
  {   // Oyuncu
    MPanel pn(c, W, c.T("Oyuncu", "Player"));
    pn.label(c.T("Adın", "Your name"));
    pn.field("name", [](const Ctx& cc) { return cc.in.settings.player_name; }, c.T("En fazla 10 harf", "Up to 10 letters"), 10,
             [](Ctx& cc, const std::string& val) { cc.emit(UiActionKind::SetPlayerName, 0, -1, val); });
    pn.note(v.in_game_note, col::kSoft, 14);
    pn.label(c.T("Dil", "Language"));
    pn.seg("lang", {"Türkçe", "English"}, s.language == Lang::En ? 1 : 0, true,
           [](Ctx& cc, int k) { cc.emit(UiActionKind::SetLanguage, k == 1 ? int(Lang::En) : int(Lang::Tr)); });
    rows.push_back(pn.row());
  }
  {   // Ses: the switch, the volume and the shared one-line rows (Müzik, Efektler, Menü sesleri, the TEST sound set)
    MPanel pn(c, W, c.T("Ses", "Sound"));
    add(pn, v.sound);
    add(pn, v.volume);
    for (const SettingRow& r : v.sound_rows) add(pn, r);
    rows.push_back(pn.row());
  }
  {   // Ekran
    MPanel pn(c, W, c.T("Ekran", "Display"));
    if (v.fullscreen_row) add(pn, v.fullscreen);
    add(pn, v.fps);
    add(pn, v.son_an);
    pn.label(v.filter_label);
    pn.seg("display_filter", v.filter_names, v.filter_sel, v.filter_usable, v.filter_grey, [v](Ctx& cc, int k) { settings_pick_filter(cc, v, k); });
    pn.note(v.filter_status, v.filter_status_col, 14);
    rows.push_back(pn.row());
  }
  {   // Oyunları kaydet
    MPanel pn(c, W, c.T("Oyunları kaydet", "Record games"));
    add(pn, v.replay_record);
    pn.note(v.replay_note, v.replay_note_col, 14);
    rows.push_back(pn.row());
  }
  {   // Kontroller
    MPanel pn(c, W, c.T("Kontroller", "Controls"));
    pn.note(v.controls_note, col::kMuted, 15);
    pn.button("to_controls", Btn::Outline, Icon::Gamepad, c.T("Kontrolcüleri ve tuşları ayarla", "Set up pads and buttons"), 16.5f,
              [](Ctx& cc) { cc.emit(nav_action(AppState::Controls, 0)); });
    add(pn, v.bomb_turbo);   // [3.6 TURBO-AYAR] "Turbo bomba" and its hint
    pn.note(v.bomb_turbo_note, col::kMuted, 14);
    rows.push_back(pn.row());
  }
  {   // Gelişmiş, Sesli sohbet, Uygulamayı kapat: rows with a chevron
    auto nav_row = [&](const char* id, const std::string& title, const std::string& sub, bool sub_yellow, Icon ic, AppState to) {
      MRow r;
      r.h = 72;
      r.gap_after = 12;
      r.draw = [=](Ctx& cc, const Rect& rc) {
        const Painter& p = cc.p;
        const Hit h = hit(cc, rc, id);
        panel(cc, rc, 20);
        p.circle_filled(ImVec2(rc.x0 + 36, rc.cy()), 20, rgb(29, 62, 143));
        paint_icon(p, ImVec2(rc.x0 + 36, rc.cy()), ic, 22, col::kText);
        p.text(ImVec2(rc.x0 + 70, rc.cy() - 12), Align::LeftCenter, Face::Display, 21, col::kText, p.fit(title, Face::Display, 21, rc.w() - 130));
        p.text(ImVec2(rc.x0 + 70, rc.cy() + 14), Align::LeftCenter, Face::Bold, 13.5f, sub_yellow ? col::kYellow : col::kMuted, p.fit(sub, Face::Bold, 13.5f, rc.w() - 130));
        paint_icon(p, ImVec2(rc.x1 - 28, rc.cy()), Icon::Chevron, 22, col::kText);
        if (h.focused) focus_ring(cc, rc, 20);
        if (h.clicked) cc.emit(nav_action(to));
      };
      rows.push_back(r);
    };
    if (v.voice_row) nav_row("to_voice", c.T("Sesli sohbet", "Voice chat"), v.voice_sub, v.voice_sub_yellow, v.voice_icon, AppState::Voice);
    if (v.own_key_row) nav_row("to_own_key", c.T("Spiker", "Commentator"), v.own_key_sub, false, Icon::Chat, AppState::OwnKey);   // [3.7 Z-ANAHTAR]
    nav_row("to_adv", c.T("Gelişmiş", "Advanced"), c.T("Çoğu kişinin buna ihtiyacı olmaz.", "Most people never need this."), false, Icon::Gear, AppState::Advanced);
    if (v.quit_row) {
      MRow r;
      r.h = 56;
      r.gap_after = 12;
      r.draw = [](Ctx& cc, const Rect& rc) {
        const bool quit = button(cc, rc, "quit_app", Btn::Danger, Icon::Exit, cc.T("Uygulamayı kapat", "Quit the app"), 18).clicked;
        const unsigned int quit_id = ImGui::GetItemID();
        if (quit) settings_quit(cc, quit_id);
      };
      rows.push_back(r);
    }
  }
  run_board(c, t, "m_settings", std::move(rows));
}

// ─────────────────────────────────────────────── Kontroller ───────────────────────────────────────────────

// [MUI-2] "Dokunmatik tuşlar": the mode of the on-screen controller, the d-pad's kind, haptics. [3.7 Q-IOS5] one panel for every layout of a
// mobile platform: this board and the wide one of a tablet held sideways (controls.cpp)
MRow touch_buttons_panel(const Ctx& c, float W) {
  MPanel pn(c, W, c.T("Dokunmatik tuşlar", "Touch buttons"));
  const TouchMode tm = c.in.settings.touch_mode;
  pn.label(c.T("Ekrandaki tuşlar", "On-screen buttons"));
  pn.seg("touch_mode", {c.T("Otomatik", "Automatic"), c.T("Hep açık", "Always on"), c.T("Kapalı", "Off")}, int(tm), true,
         [](Ctx& cc, int k) { cc.emit(UiActionKind::SetTouchMode, k); });
  // [MUI2-METIN] the owner's approved sentences for Hep açık and Kapalı (17 Nov 2026, "Onay"; MUI_SAHIP_NOTLARI.md), then the touch note
  pn.note(tm == TouchMode::Auto
              ? c.T("Otomatik: kumanda takılınca tuşlar gizlenir, çıkarınca geri gelir. Alt ekrana her zaman parmağınla dokunabilirsin.",
                    "Automatic: the buttons hide when a pad is connected and come back when it leaves. You can always touch the lower screen with your finger.")
          : tm == TouchMode::Always
              ? c.T("Kumanda takılsa da tuşlar ekranda kalır; kumandalar 2. oyuncudan başlar. Alt ekrana her zaman parmağınla dokunabilirsin.",
                    "The buttons stay on screen even when a pad is connected; pads start from player 2. You can always touch the lower screen with your finger.")
              : c.T("Ekranda tuş görünmez; yalnız kumandayla oynarsın. Alt ekrana her zaman parmağınla dokunabilirsin.",
                    "No buttons on screen; you play only with a pad. You can always touch the lower screen with your finger."),
          col::kSoft, 14);
  // [3.7 T-DPAD] "Yön tuşu": the fixed ring (the default, ruling 359) or the floating one (ruling 358); a player preference
  pn.label(c.T("Yön tuşu", "D-pad"));
  pn.seg("touch_dpad", {c.T("Sabit", "Fixed"), c.T("Serbest", "Floating")}, c.in.settings.touch_dpad == 1 ? 1 : 0, true,
         [](Ctx& cc, int k) { cc.emit(UiActionKind::SetTouchDpad, k); });
  if (c.in.settings.touch_dpad == 1)
    pn.note(c.T("Serbest: dokunduğun yer yön tuşunun merkezi olur.", "Floating: where you touch becomes the d-pad's centre."), col::kSoft, 14);
  if (c.in.platform.can_vibrate) pn.onoff("touch_haptic", c.T("Dokununca titreşsin", "Vibrate on touch"), c.in.settings.touch_haptic, true,
           [](Ctx& cc, int k) { cc.emit(UiActionKind::SetTouchHaptic, k); });
  pn.note(c.T("Tuşların boyutu ve saydamlığı ekranın boyuna göre kendiliğinden ayarlanır.", "The size and opacity of the buttons follow the screen size automatically."),
          col::kMuted, 14);
  return pn.row(12);
}

void draw_controls_mobile(Ctx& c) {
  const UiControls& ct = c.in.controls;
  const auto v = std::make_shared<const ControlsView>(controls_view(c));   // [3.6 I-EKRAN] the content; this board only places it
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Kontroller", "Controls");
  if (!c.modal && back_pressed()) c.emit(ct.listening.active ? UiActionKind::ControlsCancelListen : UiActionKind::Back);
  const float W = mobile_column(c).w() - 12;
  std::vector<MRow> rows;
  {   // the player chips: P1..P8 in one wrapped strip (48 pt each)
    MRow r;
    const int per_row = c.f.mob == Mob::TabletP ? 8 : 4;
    const int n_rows = 8 / per_row;
    r.h = float(n_rows) * 56.0f;
    r.gap_after = 12;
    r.draw = [=](Ctx& cc, const Rect& rc) {
      const Painter& p = cc.p;
      const float g = 8;
      const float cw = (rc.w() - g * float(per_row - 1)) / float(per_row);
      for (int i = 0; i < 8; ++i) {
        const Rect rr = Rect::xywh(rc.x0 + float(i % per_row) * (cw + g), rc.y0 + float(i / per_row) * 56.0f, cw, 48);
        char id[16];
        std::snprintf(id, sizeof id, "ctrl_p%d", i);
        const Hit h = hit(cc, rr, id, true, i == v->player);
        const bool sel = v->player == i;
        p.rect_filled(rr, 24, sel ? rgb(34, 46, 100) : (h.hovered ? col::kRowHover : col::kPanel));
        p.rect_stroke(rr, 24, sel ? 2.5f : 2.0f, sel ? col::kFocus : col::kPanelBorder);
        const ImVec2 ic(rr.x0 + 24, rr.cy());
        if (v->players[size_t(i)].joined) paint_avatar(p, ImVec2(ic.x, ic.y + 2), 22, i);
        else p.circle_stroke(ic, 11, 2.5f, kPlayer[i]);
        char nm[8];
        std::snprintf(nm, sizeof nm, "P%d", i + 1);
        p.text(ImVec2(rr.x0 + 44, rr.cy()), Align::LeftCenter, Face::Black, 16, col::kText, nm);
        if (h.focused) focus_ring(cc, rr, 24);
        if (h.clicked) controls_pick(cc, *v, i);
      }
    };
    rows.push_back(r);
  }
  if (c.in.platform.mobile()) rows.push_back(touch_buttons_panel(c, W));
  {   // the selected player's head: who, which pad, Varsayılana dön, the pad switch
    MPanel pn(c, W, "");
    const std::string headS = v->head;
    pn.custom(40, [headS](Ctx& cc, const Rect& r) { cc.p.text(ImVec2(r.x0, r.cy()), Align::LeftCenter, Face::Display, 24, col::kText, cc.p.fit(headS, Face::Display, 24, r.w())); });
    if (v->pad_name_row) pn.note(v->pad_name, col::kSoft, 14.5f);
    pn.button("ctrl_default", Btn::Nav, std::nullopt, c.T("Varsayılana dön", "Defaults"), 16, [v](Ctx& cc) { controls_defaults(cc, *v); });
    if (v->other_row) pn.button("ctrl_other", v->other_enabled ? Btn::Outline : Btn::Off, std::nullopt, v->other, 16, [v](Ctx& cc) { controls_other(cc, *v); });
    if (v->movement_row) {
      pn.label(c.T("Hareket", "Movement"));
      pn.seg("move", v->movement, v->movement_sel, true, [v](Ctx& cc, int k) { controls_movement(cc, *v, k); });
      pn.note(v->note, col::kSoft, 14);
    }
    rows.push_back(pn.row(12));
  }
  // the binding rows
  for (size_t k = 0; k < v->bindings.size(); ++k) {
    MRow r;
    // [3.6 J-CILA-UI] a name or a hint too long for one line ("Turbo bomba (basılı tut; oda izin verirse)", "Son An panosunu gizle /
    // göster" on a 360-dp phone) wraps (the name at 15 points, up to three lines; the hint up to two) and the row grows, instead of
    // being cut with "…"; a row that fits keeps the old 64-point look
    const ControlsBinding& row0 = v->bindings[k];
    const bool wide0 = row0.badge.size() > 1 && (unsigned char)row0.badge[0] < 0x80;
    const float tw0 = W - 12 - (wide0 ? 60.0f : 34.0f) - 12 - 100 - 18;
    const bool two = c.p.measure(Face::Black, 16, row0.line1).x > tw0;
    const bool hint2 = hint_width(c.p, Face::Bold, 13, row0.line2, 1e6f) > tw0;
    const std::string name3 = two ? cap_lines(c.p, row0.line1, Face::Black, 15, tw0, 18, 3) : row0.line1;   // at most three lines
    const float l1h = two ? c.p.block_height(name3, Face::Black, 15, tw0, 18) : 18.0f;
    const float l2h = hint2 ? std::min(32.0f, hint_block(c.p, ImVec2(0, 0), row0.line2, Face::Bold, 13, 0, tw0, 16, false)) : 16.0f;
    const bool grow = two || hint2;
    r.h = grow ? std::max(64.0f, 10.0f + l1h + 4.0f + l2h + 10.0f) : 64.0f;
    r.gap_after = 8;
    r.draw = [v, k, grow, two, hint2, l1h, name3](Ctx& cc, const Rect& rc) {
      const ControlsBinding& row = v->bindings[k];
      const Painter& p = cc.p;
      const bool listening = row.listening;
      p.rect_filled(rc, 16, listening ? col::kChipYellowBg : col::kRow);
      if (listening) p.rect_stroke(rc, 16, 2.5f, col::kAccent);
      const std::string& lab = row.badge;
      const bool wide = lab.size() > 1 && (unsigned char)lab[0] < 0x80;
      const float bw = wide ? 60.0f : 34.0f;
      const Rect br = Rect::xywh(rc.x0 + 12, rc.cy() - 17, bw, 34);
      p.rect_filled(br, 17, col::kAccent);
      p.text(br.center(), Align::CenterCenter, Face::Black, wide ? 12.5f : 17.0f, col::kOnAccent, lab);
      const float tx = br.x1 + 12;
      const float bwid = 100;
      const float tw = rc.x1 - tx - bwid - 18;
      const ImU32 c1 = listening ? col::kAccentTop : col::kText, c2 = listening ? col::kAccentTop : col::kMuted;
      if (grow) {
        const float ty = rc.y0 + 10;
        if (two) p.text_block(ImVec2(tx, ty), name3, Face::Black, 15, c1, tw, false, 18);
        else p.text(ImVec2(tx, ty + 9), Align::LeftCenter, Face::Black, 16, c1, row.line1);
        if (hint2) hint_block(p, ImVec2(tx, ty + l1h + 4), row.line2, Face::Bold, 13, c2, tw, 16, true);
        else paint_hint(p, ImVec2(tx, ty + l1h + 12), Face::Bold, 13, c2, row.line2, tw);
      } else {
        p.text(ImVec2(tx, rc.cy() - 10), Align::LeftCenter, Face::Black, 16, c1, p.fit(row.line1, Face::Black, 16, tw));
        paint_hint(p, ImVec2(tx, rc.cy() + 12), Face::Bold, 13, c2, row.line2, tw);
      }
      if (button(cc, Rect::xywh(rc.x1 - bwid - 8, rc.cy() - 24, bwid, 48), row.id.c_str(), Btn::Nav, std::nullopt, row.button, 15).clicked) controls_bind(cc, *v, row);
    };
    rows.push_back(r);
  }
  if (v->no_pad) {
    MRow r;
    const std::string m = v->no_pad_text;
    r.h = c.p.block_height(m, Face::Bold, 13.5f, W, 18);
    r.draw = [m, W](Ctx& cc, const Rect& rc) { cc.p.text_block(ImVec2(rc.x0, rc.y0), m, Face::Bold, 13.5f, col::kRedText, W, false, 18); };
    rows.push_back(r);
  }
  run_board(c, t, "m_controls", std::move(rows));
}

}  // namespace blt2::ui::screens
