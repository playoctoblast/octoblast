// app20/ui/screens/controls.cpp -- Kontroller (canvas Kontroller.dc.html; screens.rs s_controls): P1-P8 list, P1's
// keyboard rows or a pad page (picture, movement, the 8 button rows), the listen state. While listening the host routes
// the next raw key / pad press to the app (AppMachine::on_raw_input), so the UI only shows the state. Owner: track B.
#include <algorithm>
#include <cstdio>

#include "ui/screens/common.h"
#include "ui/screens/controls_view.h"   // [3.6 I-EKRAN]
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

void draw_controls(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1]
    draw_controls_mobile(c);
    return;
  }
  const Painter& p = c.p;
  const UiControls& ct = c.in.controls;
  const ControlsView v = controls_view(c);   // [3.6 I-EKRAN] the content; this board only places it
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Kontroller", "Controls");
  t.sub = c.T("Her oyuncunun kontrolcüsünü ve tuşlarını buradan ayarla.", "Set every player's pad and buttons here.");
  const Chrome ch = chrome(c, t, false, false);
  if (ch.back) c.emit(UiActionKind::Back);
  if (!c.modal && back_pressed()) c.emit(ct.listening.active ? UiActionKind::ControlsCancelListen : UiActionKind::Back);
  const Rect body = ch.body;
  const float lw = c.f.narrow ? 230.0f : 260.0f;
  const Rect left{body.x0, body.y0, body.x0 + lw, body.y1 - 8};
  panel(c, left);
  // [3.7 Q-IOS5] a tablet held sideways: a ninth row, "Dokunmatik tuşlar", with the phone board's own panel on the right
  const bool touch_row = c.in.platform.mobile();
  static bool touch_page = false;   // the ninth row is the open one; a player is again after leaving Kontroller
  static int last_frame = -2;
  if (last_frame < ImGui::GetFrameCount() - 1 || !touch_row) touch_page = false;
  last_frame = ImGui::GetFrameCount();
  const float row_h = std::min((left.h() - 24) / (touch_row ? 9 : 8), 62.0f);
  for (int i = 0; i < 8; ++i) {
    const ControlsPlayer& pl = v.players[size_t(i)];
    const Rect rr = Rect::xywh(left.x0 + 12, left.y0 + 12 + float(i) * row_h, lw - 24, row_h - 4);
    char id[16];
    std::snprintf(id, sizeof id, "ctrl_p%d", i);
    const Hit h = hit(c, rr, id, true, i == v.player);
    const bool sel = v.player == i && !touch_page;
    if (sel) {
      p.rect_filled(rr, 14, rgb(34, 46, 100));
      p.rect_stroke(rr, 14, 2.5f, col::kFocus);
    } else if (h.hovered) {
      p.rect_filled(rr, 14, col::kRow);
    }
    const ImVec2 ic(rr.x0 + 26, rr.cy());
    if (pl.joined) paint_avatar(p, ImVec2(ic.x, ic.y + 2), 24, i);
    else p.circle_stroke(ic, 12, 2.5f, kPlayer[i]);
    p.text(ImVec2(rr.x0 + 50, rr.cy() - 9), Align::LeftCenter, Face::Black, 16, col::kText, p.fit(pl.name, Face::Black, 16, rr.w() - 60));
    p.text(ImVec2(rr.x0 + 50, rr.cy() + 11), Align::LeftCenter, Face::Bold, 13, col::kMuted, pl.sub);
    if (h.focused) focus_ring(c, rr, 14);
    if (h.clicked) {
      touch_page = false;
      controls_pick(c, v, i);
    }
  }
  if (touch_row) {
    const Rect rr = Rect::xywh(left.x0 + 12, left.y0 + 12 + 8 * row_h, lw - 24, row_h - 4);
    const Hit h = hit(c, rr, "ctrl_touch");
    if (touch_page) {
      p.rect_filled(rr, 14, rgb(34, 46, 100));
      p.rect_stroke(rr, 14, 2.5f, col::kFocus);
    } else if (h.hovered) {
      p.rect_filled(rr, 14, col::kRow);
    }
    paint_icon(p, ImVec2(rr.x0 + 26, rr.cy()), Icon::Gamepad, 24, col::kText);
    p.text(ImVec2(rr.x0 + 50, rr.cy()), Align::LeftCenter, Face::Black, 16, col::kText, p.fit(c.T("Dokunmatik tuşlar", "Touch buttons"), Face::Black, 16, rr.w() - 60));
    if (h.focused) focus_ring(c, rr, 14);
    if (h.clicked) {
      if (ct.listening.active) c.emit(UiActionKind::ControlsCancelListen);
      touch_page = true;
    }
  }
  if (touch_page) {
    const Rect page{left.x1 + 20, body.y0, body.x1, body.y1 - 8};
    mobile_rows(c, page, "w_touch", {touch_buttons_panel(c, page.w())}, 0);
    return;
  }
  const Rect right{left.x1 + 20, body.y0, body.x1, body.y1 - 8};
  panel(c, right);
  const Rect inner = right.shrink2(kPad, 18);
  const int i = v.player;
  const Rect hr = p.text(ImVec2(inner.x0, inner.y0 + 22), Align::LeftCenter, Face::Display, 26, col::kText, v.head);
  const float dw = 150, dh = touch_row ? 48.0f : 46.0f;   // [3.7 Q-CILA2 KONTROLLER-46] a touch tablet: 48 points (the touch rule)
  if (button(c, Rect::xywh(inner.x1 - dw, inner.y0, dw, dh), "ctrl_default", Btn::Nav, std::nullopt, c.T("Varsayılana dön", "Defaults"), 15).clicked) controls_defaults(c, v);
  // [3.6 J-CILA-UI] "Başka kontrolcü seç" was cut at 150 points (1280x720 and smaller): as wide as its label needs, up to 210
  const float ow = v.other_row ? std::clamp(p.measure(heavy_face(15), 15, v.other).x + 24, 150.0f, 210.0f) : 150.0f;
  if (v.pad_name_row)   // [3.6 J-CILA-UI] the pad's name keeps clear of both buttons (380 = the two 150-point buttons and the gaps)
    p.text(ImVec2(hr.x1 + 14, inner.y0 + 24), Align::LeftCenter, Face::Bold, 14.5f, col::kSoft, p.fit(v.pad_name, Face::Bold, 14.5f, inner.w() - hr.w() - 80 - dw - ow));
  if (v.other_row &&
      button(c, Rect::xywh(inner.x1 - dw - 12 - ow, inner.y0, ow, dh), "ctrl_other", v.other_enabled ? Btn::Outline : Btn::Off, std::nullopt, v.other, 15).clicked)
    controls_other(c, v);
  const float top = inner.y0 + 62;
  float rows_top = top;
  const UiListening& ls = ct.listening;
  if (v.movement_row) {
    const Rect pic = Rect::xywh(inner.x0, top, std::min(330.0f, inner.w() * 0.4f), 200);
    p.rect_filled(pic, 16, col::kLogBg);
    paint_pad(p, pic.shrink(18), (ls.active && ls.is_pad) ? ls.target.c_str() : nullptr);
    const float x = pic.x1 + 22, w = inner.x1 - x;
    p.text(ImVec2(x, top + 40), Align::LeftCenter, Face::Black, 16, col::kText, c.T("Hareket", "Movement"));
    std::vector<std::string_view> mv(v.movement.begin(), v.movement.end());
    controls_movement(c, v, segmented(c, Rect::xywh(x, top + 58, w, touch_row ? 58.0f : 52.0f), "move", mv, v.movement_sel));
    if (v.note_glyphs) hint_block(p, ImVec2(x, top + 122), v.note, Face::Bold, 14.5f, col::kSoft, w, 19);
    else p.text_block(ImVec2(x, top + 122), v.note, Face::Bold, 14.5f, col::kSoft, w, false, 19);
    rows_top = pic.y1 + 18;
  }
  const std::vector<ControlsBinding>& rows = v.bindings;
  const float gap = 16;
  const float colw = (inner.w() - gap) / 2;
  const size_t per_col = (rows.size() + 1) / 2;
  if (per_col == 0) return;
  const float avail = inner.y1 - rows_top;
  const float rh = std::clamp((avail - float(per_col - 1) * 8) / float(per_col), 40.0f, 54.0f);
  for (size_t k = 0; k < rows.size(); ++k) {
    const ControlsBinding& row = rows[k];
    const size_t colk = k / per_col, rowk = k % per_col;
    const Rect rr = Rect::xywh(inner.x0 + float(colk) * (colw + gap), rows_top + float(rowk) * (rh + 8), colw, rh);
    const bool listening = row.listening;
    if (listening) {
      p.rect_filled(rr, 14, col::kChipYellowBg);
      p.rect_stroke(rr, 14, 2.5f, col::kAccent);
    } else {
      p.rect_filled(rr, 14, col::kRow);
    }
    const std::string& label = row.badge;
    const bool wide = label.size() > 1 && (unsigned char)label[0] < 0x80;
    const float bw = wide ? 66.0f : 34.0f;
    const Rect br = Rect::xywh(rr.x0 + 12, rr.cy() - 17, bw, 34);
    p.rect_filled(br, 17, col::kAccent);
    p.text(br.center(), Align::CenterCenter, Face::Black, wide ? 12.5f : 17.0f, col::kOnAccent, label);
    const float tx = br.x1 + 14;
    // [3.7 T-CILA7 K1-960] a narrow column (the 960-point window: 312 points) gives every row the same slimmer button and a
    // smaller gap, so the hint «Panoyu gizle / göster» stays whole there; wider columns are unchanged
    const bool slim = colw < 330.0f;
    const float bwid = slim ? 84.0f : 104.0f;
    const float tw = rr.x1 - tx - bwid - (slim ? 10.0f : 20.0f);
    // [3.6 J-CILA-UI] a long name ("Turbo bomba (basılı tut; oda izin verirse)", "Son An panosunu gizle / göster") or hint steps down
    // to 13 / 11 points before it is cut with "…" (the 1280x720 window and the phones cut them at 16 / 13)
    float s1 = 16.0f, s2 = 13.0f;
    while (s1 > 13.0f && p.measure(Face::Black, s1, row.line1).x > tw) s1 -= 0.5f;
    while (s2 > 11.0f && hint_width(p, Face::Bold, s2, row.line2, 1e6f) > tw) s2 -= 0.5f;
    p.text(ImVec2(tx, rr.cy() - 9), Align::LeftCenter, Face::Black, s1, listening ? col::kAccentTop : col::kText, p.fit(row.line1, Face::Black, s1, tw));
    paint_hint(p, ImVec2(tx, rr.cy() + 11), Face::Bold, s2, listening ? col::kAccentTop : col::kMuted, row.line2, tw);
    // [3.7 Q-CILA1 DEGISTIR48] a touch tablet: «Değiştir» as tall as the row allows, up to 48 points (the touch rule); keys and pads keep 26-40
    const float bh = touch_row ? std::max(rh - 14, std::min(48.0f, rh)) : rh - 14;
    const Rect btn = Rect::xywh(rr.x1 - bwid - 8, rr.cy() - bh / 2, bwid, bh);
    if (button(c, btn, row.id.c_str(), Btn::Nav, std::nullopt, row.button, 15).clicked) controls_bind(c, v, row);
  }
  (void)i;
  if (v.no_pad) p.text(ImVec2(inner.x0, inner.y1 + 2), Align::LeftBottom, Face::Bold, 13, col::kRedText, v.no_pad_text);
}

}  // namespace blt2::ui::screens
