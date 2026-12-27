// app20/ui/screens/common.cpp -- shared board pieces (owner: track B), ported from launcher/src/screens.rs.
#include "ui/screens/common.h"
#include "ui/screens/room_list.h"   // [3.6 I-EKRAN]
#include "ui/screens/mobile.h"   // [3.6 C-PAY-ODA] mobile_layout, kMinTouch

#include <cmath>
#include <algorithm>
#include <cstdio>
#include <map>

#include "imgui_internal.h"
#include "ui/texture.h"

namespace blt2::ui::screens {

namespace {

// ui.rs paint_scene: sky, stars, moon, a block wall, a perspective checker floor (used when background.png is missing)
void paint_scene(const Painter& p, const Rect& r, float wall_y, double t) {
  p.gradient_rrect(Rect{r.x0, r.y0, r.x1, wall_y}, 0, rgb(10, 16, 53), rgb(46, 37, 112));
  uint32_t seed = 0x9e3779b9u;
  for (int i = 0; i < 48; ++i) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    const float x = r.x0 + float(seed % 10000) / 10000.0f * r.w();
    const float y = r.y0 + float((seed / 10000) % 1000) / 1000.0f * (wall_y - r.y0) * 0.85f;
    const float tw = std::clamp(0.65f + 0.35f * float(std::sin(t * 1.3 + double(i))), 0.2f, 1.0f);
    p.circle_filled(ImVec2(x, y), i % 5 == 0 ? 1.6f : 1.0f, rgba(255, 255, 255, int(200 * tw)));
  }
  const ImVec2 moon(r.x0 + r.w() * 0.59f, r.y0 + (wall_y - r.y0) * 0.31f);
  p.circle_filled(moon, 52, rgba(255, 241, 196, 30));
  p.circle_filled(moon, 40, rgba(255, 241, 196, 50));
  p.circle_filled(moon, 30, rgb(255, 243, 207));
  const Rect wall{r.x0, wall_y - 50, r.x1, wall_y};
  p.rect_filled(wall, 0, rgb(44, 53, 112));
  p.rect_filled(Rect{wall.x0, wall.y0, wall.x1, wall.y0 + 9}, 0, rgb(75, 88, 153));
  for (float x = wall.x0; x < wall.x1; x += 48) {
    p.rect_stroke_mid(Rect::xywh(x + 6, wall.y0 + 15, 36, 29), 4, 3, rgb(34, 42, 92));
    p.line(ImVec2(x, wall.y0), ImVec2(x, wall.y1), 2, rgb(27, 33, 80));
  }
  p.rect_filled(Rect{r.x0, wall_y, r.x1, r.y1}, 0, rgb(77, 179, 82));
  const ImU32 dark = rgb(59, 154, 67);
  const ImVec2 vp(r.cx(), wall_y - 140);
  std::vector<float> ys;
  float y = 0, step = 22;
  while (y < (r.y1 - wall_y) + step) {
    ys.push_back(wall_y + y);
    y += step;
    step *= 1.32f;
  }
  const int cols = 26;
  const float cell = std::max(r.w(), 800.0f) * 2.4f / float(cols);
  auto x_at = [&](int k, float yy) {
    const float base_x = r.cx() + (float(k) - float(cols) / 2.0f) * cell;
    const float tt = (yy - vp.y) / (r.y1 + 200 - vp.y);
    return vp.x + (base_x - vp.x) * tt;
  };
  for (size_t ri = 0; ri + 1 < ys.size(); ++ri) {
    for (int k = 0; k < cols; ++k) {
      if ((size_t(k) + ri) % 2 == 0) continue;
      const float y0 = ys[ri], y1 = std::min(ys[ri + 1], r.y1);
      if (y0 >= r.y1) continue;
      p.convex({ImVec2(x_at(k, y0), y0), ImVec2(x_at(k + 1, y0), y0), ImVec2(x_at(k + 1, y1), y1), ImVec2(x_at(k, y1), y1)}, dark);
    }
  }
  const int v0 = p.dl->VtxBuffer.Size;
  p.rect_filled(Rect{r.x0, wall_y, r.x1, wall_y + 90}, 0, IM_COL32_WHITE);
  ImGui::ShadeVertsLinearColorGradientKeepAlpha(p.dl, v0, p.dl->VtxBuffer.Size, p.px(0, wall_y), p.px(0, wall_y + 90),
                                                rgba(27, 31, 94, 150), rgba(27, 31, 94, 0));
}

void cover(const Painter& p, const Rect& r) {
  const ImVec2 ts = background_size();
  const float sc = std::max(r.w() / ts.x, r.h() / ts.y);
  const float w = r.w() / (ts.x * sc), h = r.h() / (ts.y * sc);
  // clamped: float rounding gives e.g. -1e-8, and SDL_RenderGeometry refuses the whole quad for a UV outside [0, 1]
  auto cl = [](float v) { return std::clamp(v, 0.0f, 1.0f); };
  p.image(background_tex(), r, ImVec2(cl((1 - w) / 2), cl((1 - h) / 2)), ImVec2(cl((1 + w) / 2), cl((1 + h) / 2)));
}

}  // namespace

void background(Ctx& c) {
  Painter p = c.p;
  p.dl = ImGui::GetBackgroundDrawList();
  const Rect full = c.full();
  if (has_background()) {
    cover(p, full);
  } else {
    paint_scene(p, full, c.f.compact ? 165.0f : 200.0f, c.time());
  }
}

void background_sides(Ctx& c, const UiRect& ds) {
  Painter p = c.p;
  p.dl = ImGui::GetBackgroundDrawList();
  const Rect full = c.full();
  const float l = float(ds.x) / p.S, r = float(ds.x + ds.w) / p.S;
  const float t = float(ds.y) / p.S, b = float(ds.y + ds.h) / p.S;
  // clip to the four bands around the DS picture so the painting never covers it
  const Rect bands[4] = {Rect{0, 0, l, full.y1}, Rect{r, 0, full.x1, full.y1}, Rect{l, 0, r, t}, Rect{l, b, r, full.y1}};
  for (const Rect& band : bands) {
    if (band.w() <= 0.5f || band.h() <= 0.5f) continue;
    p.dl->PushClipRect(p.px(band.x0, band.y0), p.px(band.x1, band.y1), true);
    if (has_background()) cover(p, full);
    else p.gradient_rrect(full, 0, rgb(20, 28, 80), col::kBg);
    p.rect_filled(full, 0, rgba(8, 11, 32, 196));
    p.dl->PopClipRect();
  }
}

float replays_pill(Ctx& c, float right, float y) {
  if (c.f.narrow) {
    if (icon_button(c, Rect::xywh(right - 48, y, 48, 48), "top_replays", Icon::Play).clicked) c.emit(nav_action(AppState::Replays));
    return right - 48;
  }
  const char* t = c.T("Tekrarlar", "Replays");
  const float w = c.p.measure(Face::Bold, 18, t).x + 72;
  if (button(c, Rect::xywh(right - w, y, w, 52), "top_replays", Btn::Nav, Icon::Play, t, 18).clicked) c.emit(nav_action(AppState::Replays));
  return right - w;
}

void top_buttons(Ctx& c, const Rect& content, float y, bool with_name, bool with_quit, bool with_replays) {
  const Painter& p = c.p;
  with_quit = with_quit && !c.in.platform.is_switch && c.in.platform.kind != PlatformKind::IOS;   // task E: HOME is the Switch's exit
  float& free_x1 = state().header_free_x1;   // [v3-voice2] RV2-P1: the header's free span ends left of the buttons
  if (c.f.narrow) {
    float gx = content.x1 - 48;
    if (with_quit) {
      if (icon_button(c, Rect::xywh(gx, y, 48, 48), "top_quit", Icon::Exit).clicked) c.emit(UiActionKind::Quit);
      gx -= 48 + 12;
    }
    if (icon_button(c, Rect::xywh(gx, y, 48, 48), "top_gear", Icon::Gear).clicked) c.emit(nav_action(AppState::Settings));
    free_x1 = gx - 14;
    if (with_replays) free_x1 = replays_pill(c, gx - 12, y) - 14;   // [v22-replay]
    return;
  }
  float right = content.x1;
  if (with_quit) {   // task E (U3-Q1): "Çıkış" at the far right, beside Ayarlar
    const char* q_txt = c.T("Çıkış", "Quit");
    const float qw = p.measure(Face::Bold, 18, q_txt).x + 72;
    if (button(c, Rect::xywh(right - qw, y, qw, 52), "top_quit", Btn::Nav, Icon::Exit, q_txt, 18).clicked) c.emit(UiActionKind::Quit);
    right -= qw + 12;
  }
  const char* set_txt = c.T("Ayarlar", "Settings");
  const float sw = p.measure(Face::Bold, 18, set_txt).x + 72;
  const Rect sr = Rect::xywh(right - sw, y, sw, 52);
  // the Nav pill uses the heavy face from 21.5 up; 18 stays Nunito Black, as the canvas
  if (button(c, sr, "top_settings", Btn::Nav, Icon::Gear, set_txt, 18).clicked) c.emit(nav_action(AppState::Settings));
  free_x1 = sr.x0 - 14;
  if (!with_name) {
    if (with_replays) free_x1 = replays_pill(c, sr.x0 - 12, y) - 14;   // [v22-replay]
    return;
  }
  const std::string name = own_name(c.in);
  const float nw = p.measure(Face::Bold, 18, name).x + 88;
  const Rect nr = Rect::xywh(sr.x0 - 12 - nw, y, nw, 52);
  const Hit h = hit(c, nr, "top_name");
  p.rect_filled(nr, 26, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
  p.rect_stroke(nr, 26, 2, col::kPanelBorder);
  paint_avatar(p, ImVec2(nr.x0 + 26, nr.cy() + 2), 24, 0);
  p.text(ImVec2(nr.x0 + 48, nr.cy()), Align::LeftCenter, Face::Bold, 18, col::kText, name);
  paint_icon(p, ImVec2(nr.x1 - 24, nr.cy()), Icon::Pencil, 16, col::kMuted);
  if (h.focused) focus_ring(c, nr, 26);
  if (h.clicked) c.emit(nav_action(AppState::Settings));
  free_x1 = nr.x0 - 14;
  if (with_replays) free_x1 = replays_pill(c, nr.x0 - 12, y) - 14;   // [v22-replay] Ana ekran: left of the name pill
}

Chrome chrome(Ctx& c, const Title& t, bool with_top_buttons, bool with_name, const char* back_id, bool back_default_focus) {
  const Painter& p = c.p;
  const Frame& f = c.f;
  const Rect cr = content_rect(c);
  Chrome out;
  const float logo_h = f.compact ? 84.0f : 118.0f;
  const Rect logo = paint_logo(p, ImVec2(cr.x0 + (f.narrow ? 0.0f : 6.0f), 8), logo_h, c.in.identity.public_brand);
  state().header_free_x0 = logo.x1 + 14;   // [v3-voice2] RV2-P1: the header's free span (the open-microphone mark)
  state().header_free_x1 = cr.x1;
  if (with_top_buttons) top_buttons(c, cr, 16, with_name && !f.narrow);
  const float ty = f.compact ? 100.0f : 136.0f;
  const float bh = f.compact ? 42.0f : 48.0f;
  const float bw = p.measure(Face::Black, 17, t.back).x + 50;
  out.back_rect = Rect::xywh(cr.x0, ty, bw, bh);
  out.back = button(c, out.back_rect, back_id, Btn::Nav, Icon::Back, t.back, 17, back_default_focus).clicked;
  float x = cr.x0 + bw + 16;
  const float th = f.compact ? 50.0f : 60.0f;
  if (t.icon) {
    const Rect tile = Rect::xywh(x, ty + bh / 2 - 26, 52, 52);
    p.gradient_rrect(tile, 16, t.icon->top, t.icon->bottom);
    p.rect_stroke(tile, 16, 2, rgba(255, 255, 255, 90));
    paint_icon(p, tile.center(), t.icon->icon, 28, col::kText);
    x = tile.x1 + 16;
  }
  const float tsize = f.compact ? 32.0f : 38.0f;
  float tag_w = 0;
  if (t.tag) tag_w = p.measure(Face::Black, 16, t.tag->second).x + 50 + 22;
  const std::string title = p.fit(t.title, Face::Display, tsize, cr.x1 - x - 10 - tag_w);
  const float title_cy = t.sub.empty() ? ty + bh / 2 : ty + bh / 2 - 12;
  p.text(ImVec2(x, title_cy + 3), Align::LeftCenter, Face::Display, tsize, col::kInk, title);
  const Rect tr = p.text(ImVec2(x, title_cy), Align::LeftCenter, Face::Display, tsize, col::kText, title);
  if (!t.sub.empty()) {
    p.text(ImVec2(x + 1, ty + bh / 2 + 20), Align::LeftCenter, Face::Bold, 16, col::kSoft,
           p.fit(t.sub, Face::Bold, 16, cr.x1 - x - 10));
  }
  if (t.tag) {
    const float gx = tr.x1 + 22;
    const float gw = p.measure(Face::Black, 16, t.tag->second).x + 50;
    const Rect g = Rect::xywh(gx, ty + bh / 2 - 17, gw, 34);
    p.rect_filled(g, 17, rgb(29, 62, 143));
    paint_icon(p, ImVec2(g.x0 + 20, g.cy()), t.tag->first, 18, col::kText);
    p.text(ImVec2(g.x0 + 34, g.cy()), Align::LeftCenter, Face::Black, 16, col::kText, t.tag->second);
  }
  out.body = Rect{cr.x0, ty + th + 4, cr.x1, c.f.h - 24};
  return out;
}

void lcap_stepper(Ctx& c, const Rect& r, const char* id_suffix, int l, int lo, int hi, bool enabled, int index) {
  const Painter& p = c.p;
  const float bw = r.h();
  char id_m[32], id_p[32];
  std::snprintf(id_m, sizeof id_m, "lcap_minus_%s", id_suffix);
  std::snprintf(id_p, sizeof id_p, "lcap_plus_%s", id_suffix);
  char ms[24];
  std::snprintf(ms, sizeof ms, "%d ms", lcap_shown_ms(l));
  if (!enabled) {
    p.text(ImVec2(r.x0, r.cy()), Align::LeftCenter, Face::Black, 17, col::kText, ms);
    return;
  }
  const bool can_down = l > lo, can_up = l < hi;
  if (button(c, Rect::xywh(r.x0, r.y0, bw, r.h()), id_m, can_down ? Btn::Nav : Btn::Off, std::nullopt, "-", 20).clicked && can_down)
    c.emit(UiActionKind::SetRoomLcap, l - 1, index);
  // ([DPAD-1] the pad's Right from "-" is "+" and Left from "+" is "-" by position now: the explicit links of MUI-1 are gone, they overrode the return stack)
  const float vw = r.w() - 2 * bw;
  p.text(ImVec2(r.x0 + bw + vw / 2, r.cy()), Align::CenterCenter, Face::Black, c.f.narrow ? 16.0f : 17.0f, col::kText, ms);
  if (button(c, Rect::xywh(r.x0 + bw + vw, r.y0, bw, r.h()), id_p, can_up ? Btn::Nav : Btn::Off, Icon::Plus, "", 16).clicked && can_up)
    c.emit(UiActionKind::SetRoomLcap, l + 1, index);
}

// [3.6 C-PAY-ODA] the room's "Yetişme payı" (common.h)
static constexpr int kRoomCushValues[5] = {-1, 0, 1, 2, 4};
static int room_cush_cell(int v) { return v == 0 ? 1 : v == 1 ? 2 : v == 2 ? 3 : v == 4 ? 4 : 0; }   // anything else = Oyuncu
const char* room_cush_label(const Ctx& c) { return c.T("Yetişme payı", "Catch-up margin"); }
float room_cush_cells_need(const Ctx& c) {
  const std::string player = room_cush_value(c, -1);
  return segmented_fit_need(c, {player, "0", "1", "2", "4"});
}
std::string room_cush_value(const Ctx& c, int cush) {
  const int cell = room_cush_cell(cush);
  return cell == 0 ? std::string(c.T("Oyuncu", "Player")) : std::to_string(kRoomCushValues[cell]);
}
void room_cush_cells(Ctx& c, const Rect& r, const char* id_suffix, int cush, int index, bool touch) {
  char id[32];
  std::snprintf(id, sizeof id, "cush_%s", id_suffix);
  const int sel = room_cush_cell(cush);
  const std::string player = room_cush_value(c, -1);
  const std::vector<std::string_view> labels = {player, "0", "1", "2", "4"};
  const int k = segmented_fit(c, r, id, labels, sel, touch || mobile_layout(c) ? kMinTouch : 0.0f);   // 48 dp cells on phones   // "Oyuncu" gets the room it needs
  if (k >= 0 && k < 5 && k != sel) c.emit(UiActionKind::SetRoomCush, kRoomCushValues[k], index);   // the value, never a toggle
}

// [3.6 TURBO-BOMBA] the room's "Turbo bomba" switch (common.h)
const char* turbo_label(const Ctx& c) { return c.T("Turbo bomba", "Turbo bomb"); }
const char* turbo_value(const Ctx& c, bool on) { return on ? c.T("Açık", "On") : c.T("Kapalı", "Off"); }
void turbo_toggle(Ctx& c, const Rect& r, const char* id_suffix, bool on, int index, bool enabled) {
  const Painter& p = c.p;
  char id[32];
  std::snprintf(id, sizeof id, "turbo_%s", id_suffix);
  const Hit h = enabled ? hit(c, r, id) : Hit{};
  if (h.hovered || h.focused) p.rect_filled(r, 12, col::kRowHover);
  const float fs = c.f.narrow ? 14.0f : 15.0f;
  const float sw = 54, sh = 30;
  p.text(ImVec2(r.x0 + 10, r.cy()), Align::LeftCenter, Face::Bold, fs, on ? col::kText : col::kMuted,
         p.fit(turbo_label(c), Face::Bold, fs, r.w() - 10 - sw - 14));
  const Rect pill = Rect::xywh(r.x1 - sw - 8, r.cy() - sh / 2, sw, sh);
  p.rect_filled(pill, sh / 2, on ? col::kAccent : col::kField);
  p.rect_stroke(pill, sh / 2, 2, on ? col::kAccent : col::kPanelBorder);
  p.circle_filled(ImVec2(on ? pill.x1 - sh / 2 : pill.x0 + sh / 2, pill.cy()), sh / 2 - 4, on ? col::kOnAccent : col::kSoft);
  if (h.focused) focus_ring(c, r, 12);
  if (h.clicked) c.emit(UiActionKind::SetRoomTurbo, on ? 0 : kUiTurboHalfDefault, index);
}

void private_toggle(Ctx& c, const Rect& r, bool internet, bool on) {
  const Painter& p = c.p;
  const Hit h = hit(c, r, internet ? "private_inet" : "private_lan");
  if (h.hovered || h.focused) p.rect_filled(r, 12, col::kRowHover);
  paint_icon(p, ImVec2(r.x0 + 16, r.cy()), Icon::Lock, 17, on ? col::kAccent : col::kMuted);
  const float sw = 54, sh = 30;
  p.text(ImVec2(r.x0 + 34, r.cy()), Align::LeftCenter, Face::Bold, c.f.narrow ? 14.0f : 15.0f, on ? col::kText : col::kMuted,
         p.fit(c.T("Özel oda", "Private room"), Face::Bold, c.f.narrow ? 14.0f : 15.0f, r.w() - 34 - sw - 14));
  const Rect pill = Rect::xywh(r.x1 - sw - 8, r.cy() - sh / 2, sw, sh);
  p.rect_filled(pill, sh / 2, on ? col::kAccent : col::kField);
  p.rect_stroke(pill, sh / 2, 2, on ? col::kAccent : col::kPanelBorder);
  p.circle_filled(ImVec2(on ? pill.x1 - sh / 2 : pill.x0 + sh / 2, pill.cy()), sh / 2 - 4, on ? col::kOnAccent : col::kSoft);
  if (h.focused) focus_ring(c, r, 12);
  if (h.clicked) c.emit(UiActionKind::SetRoomPrivate, on ? 0 : 1);
}

Rect create_panel(Ctx& c, const Rect& body, bool internet, const RoomListState& s) {
  const Painter& p = c.p;
  const CreateView v = create_view(c, internet, s);   // [3.6 I-EKRAN] the content (room_list.h); this panel only places it
  const std::string& blocked = s.blocked;
  const bool switch_note = s.switch_note;
  const bool wireless = s.wireless;
  const float w = c.f.narrow ? 300.0f : 360.0f;
  const float tw = w - 2 * kPad;
  // [v3.1 LCAP + B10] the ceiling stepper under the room name, and the last hosted match's suggestion (never selected)
  const bool lcap_row = v.lcap_row;
  const std::string& adv_text = v.lcap_advice;
  const float adv_h = !adv_text.empty() ? p.block_height(adv_text, Face::Bold, 13.5f, tw, 17) : 0.0f;
  // [3.5 SEC-8] the "Özel oda" toggle under the room name (not for a local-play (LDN) room: it has no server to hold a code)
  const bool priv_row = v.priv_row;
  const bool priv_on = v.priv_on;
  const float priv_h = priv_row ? 44.0f + (priv_on ? 20.0f : 0.0f) : 0.0f;
  // [3.6 C-PAY-ODA] "Yetişme payı" and its five cells under the ceiling: the label above the cells (64), or beside them (42) where the
  // panel would otherwise run past the bottom of the board (the 960x600 window)
  const char* desc = v.desc;
  const float dh = p.block_height(desc, Face::Bold, 16, tw);
  const bool win_note = v.win_note != nullptr;
  float h_base = kPad + 34 + 12 + dh + 16 + 74 + 20 + 22 + (win_note ? 44.0f : 0.0f) + kPad + (switch_note ? 22.0f : 0.0f) +
                       (lcap_row ? 46.0f + (!adv_text.empty() ? adv_h + 6 : 0.0f) + priv_h : 0.0f);
  // [3.6 TURBO-BOMBA] "Turbo bomba" under the cush (a 40-pt switch row, 44 with its gap)
  const float turbo_h = lcap_row ? 44.0f : 0.0f;
  const bool cush_inline = lcap_row && body.y0 + h_base + turbo_h + 64.0f > body.y1;
  const float cush_h = lcap_row ? (cush_inline ? 42.0f : 64.0f) : 0.0f;
  // [3.6 TURBO-BOMBA] where even the inline cush runs past the board (the 1024x576 window), the sentence under the title is left out
  // (the phone has none either); the controls stay
  const bool drop_desc = cush_inline && body.y0 + h_base + turbo_h + cush_h > body.y1;
  if (drop_desc) h_base -= dh + 16;
  const float lcap_h = lcap_row ? 46.0f + (!adv_text.empty() ? adv_h + 6 : 0.0f) + priv_h + cush_h + turbo_h : 0.0f;
  const float h = h_base + cush_h + turbo_h;
  const Rect rect = Rect::xywh(body.x0, body.y0, w, h);
  panel(c, rect);
  const float x = rect.x0 + kPad;
  float y = rect.y0 + kPad;
  p.text(ImVec2(x, y + 15), Align::LeftCenter, Face::Display, 26, col::kText, c.T("Kendi odanı kur", "Create your room"));
  y += 46;
  if (!drop_desc) {
    p.text_block(ImVec2(x, y), desc, Face::Bold, 16, col::kMuted, tw);
    y += dh + 16;
  }
  const bool enabled = v.enabled;
  // [v3.1 LDN-7T] 23 (the room rows' "Katıl" step): "Create Local Play Room" measured 263.3 of the label's 263.5 units at
  // 25 (no margin; 265.0 at 1.5x scale = an ellipsis), 243.0 at 23; "Lokal Oyun Odası Kur" 222.2 (measured, docs/v31/w1_LDN7T.md §3;
  // [3.5 L7T-5] the proportional estimate 242.3 / 221.6 was this comment's first text)
  const float label_size = wireless && !s.busy ? 23.0f : 32.0f;
  const Hit b = button(c, Rect::xywh(x, y, tw, 74), internet ? "create_inet" : "create_lan", enabled ? Btn::Yellow : Btn::Off,
                       Icon::Plus, v.label, label_size, s.create_focus && enabled);
  if (b.clicked && enabled) create_room(c, internet);
  y += 74 + 22;
  if (switch_note) {
    // PLAN 8.1 ruling 37: the Switch cannot host LAN rooms (the relay is a second process; Switch LAN hosting is the next
    // development, S-LAN). Internet rooms: only a "noinethost" NRO gets this note (B2-F1; since v3 stage 4 the shipped NRO
    // hosts them, ruling 69 F3, and F2 host migration covers a Switch host's HOME); joining works.
    // [3.6 I-EKRAN] a build that cannot host and is no Switch (the tablet in landscape) gets only the second line, as the phone
    paint_icon(p, ImVec2(x + 8, y + 6), Icon::Info, 16, col::kSoft);
    if (v.note_head != nullptr) {
      p.text_block(ImVec2(x + 24, y - 5), v.note_head, Face::Bold, 15, col::kSoft, tw - 24);
      p.text_block(ImVec2(x + 24, y + 15), v.note_body, Face::Bold, 13.5f, col::kMuted, tw - 24);
    } else {
      p.text_block(ImVec2(x + 24, y - 5), v.note_body, Face::Bold, 15, col::kSoft, tw - 24);
    }
  } else if (!blocked.empty()) {
    paint_icon(p, ImVec2(x + 8, y + 6), Icon::Shield, 16, col::kRedText);
    p.text(ImVec2(x + 24, y + 6), Align::LeftCenter, Face::Bold, 15, col::kRedText, p.fit(blocked, Face::Bold, 15, tw - 24));
  } else if (state().room_name_edit) {
    const std::string auto_name = c.in.settings.room_name_is_auto ? c.in.settings.room_name : std::string();
    const std::string cur = c.in.settings.room_name_is_auto ? std::string() : c.in.settings.room_name;
    static bool focused_once = false;
    const FieldResult fr = text_field(c, Rect::xywh(x, y - 14, tw, 40), "room_name", cur,
                                      auto_name.empty() ? c.T("Oda adı", "Room name") : auto_name, 15, 32, true, !focused_once);
    focused_once = true;
    if (fr.submitted || fr.deactivated) {
      c.emit(UiActionKind::SetRoomName, 0, -1, fr.text);
      state().room_name_edit = false;
      focused_once = false;
    }
  } else {
    const std::string pre = std::string(c.T("Oda adı:", "Room name:")) + " ";
    const Rect pr = p.text(ImVec2(x, y + 6), Align::LeftCenter, Face::Bold, 15, col::kMuted, pre);
    const std::string name = p.fit(c.in.settings.room_name.empty() ? std::string(c.T("Otomatik", "Automatic")) : c.in.settings.room_name,
                                   Face::Black, 15, tw - pr.w() - 24);
    const Rect nr = p.text(ImVec2(pr.x1, y + 6), Align::LeftCenter, Face::Black, 15, col::kText, name);
    paint_icon(p, ImVec2(nr.x1 + 12, nr.cy()), Icon::Pencil, 14, col::kMuted);
    const Rect hr{x, nr.y0 - 4, nr.x1 + 22, nr.y1 + 4};
    const Hit h = hit(c, hr, internet ? "room_name_inet" : "room_name_lan");
    if (h.focused) focus_ring(c, hr, 8);
    if (h.clicked) state().room_name_edit = true;
  }
  if (priv_row) {
    private_toggle(c, Rect::xywh(x - 6, y + 22, tw + 12, 40), internet, priv_on);
    if (v.priv_note != nullptr) p.text(ImVec2(x, y + 22 + 40 + 8), Align::LeftCenter, Face::Bold, 12.5f, col::kSoft, p.fit(v.priv_note, Face::Bold, 12.5f, tw));
  }
  if (lcap_row) {
    const float sy = y + 26 + priv_h;
    const char* lbl = c.T("Gecikme tavanı", "Delay ceiling");
    const float sw = lcap_stepper_w(c);
    p.text(ImVec2(x, sy + 18), Align::LeftCenter, Face::Bold, c.f.narrow ? 14.0f : 15.0f, col::kMuted,
           p.fit(lbl, Face::Bold, c.f.narrow ? 14.0f : 15.0f, tw - sw - 8));
    lcap_stepper(c, Rect::xywh(x + tw - sw, sy, sw, 36), internet ? "inet" : "lan", c.in.settings.room_lcap_l, kUiLcapMin, kUiLcapMax, true, 0);
    if (!adv_text.empty()) p.text_block(ImVec2(x, sy + 44), adv_text, Face::Bold, 13.5f, col::kSoft, tw, false, 17);
    // [3.6 C-PAY-ODA] the room's "Yetişme payı" for the next room
    const float cy = sy + 46 + (!adv_text.empty() ? adv_h + 6 : 0.0f);
    const float ls = c.f.narrow ? 14.0f : 15.0f;
    if (cush_inline) {
      const float cells_w = std::min(tw - 60.0f, room_cush_cells_need(c));
      p.text(ImVec2(x, cy + 19), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, p.fit(room_cush_label(c), Face::Bold, 13.5f, tw - cells_w - 6));
      room_cush_cells(c, Rect::xywh(x + tw - cells_w, cy, cells_w, 38), internet ? "inet" : "lan", c.in.settings.room_cush, 0);
    } else {
      p.text(ImVec2(x, cy + 9), Align::LeftCenter, Face::Bold, ls, col::kMuted, p.fit(room_cush_label(c), Face::Bold, ls, tw));
      room_cush_cells(c, Rect::xywh(x, cy + 22, tw, 38), internet ? "inet" : "lan", c.in.settings.room_cush, 0);
    }
    turbo_toggle(c, Rect::xywh(x - 6, cy + cush_h + 2, tw + 12, 40), internet ? "inet" : "lan", c.in.settings.room_turbo != 0, 0);   // [3.6 TURBO-BOMBA]
  }
  if (win_note) p.text_block(ImVec2(x, y + 26 + lcap_h), v.win_note, Face::Bold, 14, col::kSoft, tw);
  return rect;
}

void paint_signal_bars(const Painter& p, ImVec2 c, int level, float size, ImU32 on, ImU32 off) {
  const float bw = size * 0.24f, gap = size * 0.14f;
  const float x0 = c.x - (3 * bw + 2 * gap) / 2, base = c.y + size / 2;
  for (int i = 0; i < 3; ++i) {
    const float h = size * (0.42f + 0.29f * float(i));
    p.rect_filled(Rect{x0 + float(i) * (bw + gap), base - h, x0 + float(i) * (bw + gap) + bw, base}, bw * 0.3f,
                  i < level ? on : off);
  }
}

std::string rtt_word(const Ctx& c, float rtt) {
  if (rtt < 0) return "\xE2\x80\x94";
  if (rtt <= 50) return c.T("İyi", "Good");
  if (rtt <= 150) return c.T("Orta", "Fair");
  return c.T("Zayıf", "Weak");
}

RoomRowView room_row_view(const Ctx& c, const UiRoomRow& room, bool join_busy) {
  RoomRowView v;
  if (!room.compatible) v.blocked = c.T("Farklı sürüm", "Other version");
  else if (room.cast) v.blocked = c.T("Yerel oda", "LAN room");   // [3.7 P-LANCAST] a cast LAN room: watch only, its own label
  else if (room.in_game) v.blocked = c.T("Oyun sürüyor", "Playing");
  else if (room.players >= room.max_players) v.blocked = c.T("Dolu", "Full");
  else if (c.in.party_room.active && !room.supports_party) v.blocked = c.T("Desteklemiyor", "Not supported");   // [v22-party]
  else if (c.in.party_room.active && room.players + 1 + c.in.party_room.local_players > room.max_players) v.blocked = c.T("Yer yetmez", "No room");
  v.is_private = room.is_private;
  v.title = room.is_private ? std::string(c.T("Özel oda", "Private room")) : room.name;
  v.host = room.is_private ? std::string(c.T("Kodla katılınır", "Join with a code")) : std::string(c.T("Kuran:", "Host:")) + " " + room.host_name;
  if (room.l_max >= 0) {   // [v3.1 LCAP] the room's ceiling
    char lm[48];
    std::snprintf(lm, sizeof lm, c.T(" · tavan %d ms", " · ceiling %d ms"), lcap_shown_ms(room.l_max));
    v.host += lm;
  }
  v.can_join = v.blocked == nullptr && !join_busy;
  // [BOT-1] a running match with free computer seats, on a build that can take one: the join button is "Yerine geç"
  // [GEC-1] GEC0-R4: never on a device that brings several local players (a newcomer gets one seat)
  v.take = c.in.platform.can_take && room.takeable && room.in_game && room.compatible && !c.in.party_room.active;
  if (v.take) {
    v.host += room.take_seats.get(c.lang);
    v.take_label = room.take_label.get(c.lang);
    v.can_take = !join_busy;
  }
  v.watch = c.in.platform.can_spectate && room.watchable && room.compatible;
  if (v.watch) {
    v.can_watch = !room.watch_full() && !join_busy;
    if (room.spectators_max > 0) {   // [SEY-9] who watches: "izleyen 2/8"
      char sc[48];
      std::snprintf(sc, sizeof sc, c.T(" · izleyen %d/%d", " · watching %d/%d"), room.spectators, room.spectators_max);
      v.host += sc;
    }
  }
  return v;
}

void room_row_join(Ctx& c, const UiRoomRow& room) { c.emit(UiActionKind::JoinRoom, 0, -1, room.room_id, room.server_addr); }
void room_row_take(Ctx& c, const UiRoomRow& room) { c.emit(UiActionKind::TakeSeat, 0, -1, room.room_id, room.server_addr); }
void room_row_watch(Ctx& c, const UiRoomRow& room) { c.emit(UiActionKind::SpectateRoom, 0, -1, room.room_id, room.server_addr); }

namespace {

void room_row(Ctx& c, const Rect& rect, const UiRoomRow& room, bool join_busy, int idx, bool focus) {
  const Painter& p = c.p;
  const RoomRowView v = room_row_view(c, room, join_busy);   // [3.6 I-EKRAN] the content; this function only places it
  const char* blocked = v.blocked;
  p.rect_filled(rect, 18, col::kRow);
  p.rect_stroke(rect, 18, 2, col::kPanelBorder);
  auto dim = [&](ImU32 col) { return (blocked != nullptr && room.in_game) ? fade(col, 0.8f) : col; };
  const float bw = 124;
  const Rect btn = Rect::xywh(rect.x1 - 14 - bw, rect.cy() - 26, bw, 52);
  // [SEY-9] "İzle": a watchable room of a build that can watch gets a second button left of the join button; grey while the room's
  // watch seats are full. A room that cannot be joined right now (a match runs, full) has it as its main (yellow) button.
  const bool watch_btn = v.watch;
  // [3.6 J-CILA-UI] as wide as "Watch" needs beside its eye icon (96 cut it to "Wat…" in English)
  const float ww = watch_btn ? std::max(96.0f, p.measure(heavy_face(19), 19, c.T("İzle", "Watch")).x + 19 * 0.9f + 10 + 24) : 0.0f;
  const Rect wbtn = Rect::xywh(btn.x0 - 10 - ww, rect.cy() - 26, ww, 52);
  const float qual_w = 86;
  const float qx = (watch_btn ? wbtn.x0 : btn.x0) - 20 - qual_w;
  // a narrow row drops the eight seat dots (the "n/8" count stays) so the room name keeps its room
  bool dots = rect.w() >= 700;
  // [3.6 J-CILA-UI] the dots also give way when the room's name or the host line ("Kuran: Şule · 2 boş yer · izleyen 0/8") would be
  // cut beside them
  if (dots) {
    const float room_w = std::max(60.0f, qx - 16 - (8 * 16 + 40) - rect.x0 - 34);
    if (p.measure(Face::Bold, 15, v.host).x > room_w || p.measure(Face::Black, 21, v.title).x > room_w - (v.is_private ? 26.0f : 0.0f)) dots = false;
  }
  const float dots_w = dots ? 8 * 16 + 40 : 44.0f;
  const float dx = qx - 16 - dots_w;
  const float name_w = std::max(60.0f, dx - rect.x0 - 34);
  // [3.5 SEC-8] a private room: a lock before "Özel oda" (the server sent no name) and "Kodla katılınır" instead of the host
  const float lock_w = v.is_private ? 26.0f : 0.0f;
  if (v.is_private) paint_icon(p, ImVec2(rect.x0 + 31, rect.cy() - 11), Icon::Lock, 20, dim(col::kAccent));
  p.text(ImVec2(rect.x0 + 20 + lock_w, rect.cy() - 11), Align::LeftCenter, Face::Black, 21, dim(col::kText), p.fit(v.title, Face::Black, 21, name_w - lock_w));
  const std::string& host = v.host;
  const bool take_btn = v.take;
  float hx = rect.x0 + 20;
  if (room.wireless) {   // [v3.1 LDN-7] the Kablosuz badge before the host line
    const char* badge = c.T("Lokal Oyun", "Local Play");
    const float bw = p.measure(Face::Black, 12.5f, badge).x + 30;
    const Rect br = Rect::xywh(hx, rect.cy() + 4, bw, 21);
    p.rect_filled(br, 10.5f, rgb(29, 62, 143));
    paint_signal_bars(p, ImVec2(br.x0 + 11, br.cy()), 3, 11, col::kText, col::kText);
    p.text(ImVec2(br.x0 + 21, br.cy()), Align::LeftCenter, Face::Black, 12.5f, col::kText, badge);
    hx = br.x1 + 8;
  }
  const float host_w = std::max(20.0f, name_w - (hx - rect.x0 - 20));
  float host_size = 15.0f;   // [3.6 J-CILA-UI] down to 13 before "…" ("Host: İlker · 3 computer seats free · watching 1/8")
  while (host_size > 13.0f && p.measure(Face::Bold, host_size, host).x > host_w) host_size -= 0.5f;
  p.text(ImVec2(hx, rect.cy() + 14), Align::LeftCenter, Face::Bold, host_size, col::kMuted, p.fit(host, Face::Bold, host_size, host_w));
  for (int i = 0; i < 8 && dots; ++i) {
    const ImVec2 d(dx + 6 + float(i) * 16, rect.cy());
    if (i < std::min(room.players, 8)) {
      p.circle_filled(d, 6, kPlayer[i]);
      if (i == 1) p.circle_stroke(d, 5, 2, col::kFaint);
    } else {
      p.circle_stroke(d, 5, 2, col::kDash);
    }
  }
  char cnt[16];
  std::snprintf(cnt, sizeof cnt, "%d/%d", room.players, room.max_players);
  p.text(ImVec2(dots ? dx + 8 * 16 + 4 : dx, rect.cy()), Align::LeftCenter, Face::Black, 17, col::kText, cnt);
  if (room.wireless) {
    // [v3.1 LDN-7] an LDN room has no ping before Connect: the scan's signal as bars (none for this console's own room)
    if (room.link_level >= 0) paint_signal_bars(p, ImVec2(qx + 14, rect.cy()), room.link_level, 22, col::kGreen, col::kDash);
  } else {
    const ImU32 qc = rtt_color(room.rtt_ms);
    const ImVec2 qp(qx + 6, rect.cy());
    p.circle_filled(qp, 10, with_alpha(qc, 0.2f));
    p.circle_filled(qp, 6, qc);
    p.text(ImVec2(qx + 20, rect.cy()), Align::LeftCenter, Face::Black, 15, rgb(201, 207, 224), rtt_word(c, room.rtt_ms));
  }
  char id[48];
  std::snprintf(id, sizeof id, "join_%d", idx);
  const bool can = v.can_join;
  const Btn kind = can ? Btn::Yellow : Btn::Nav;
  // [CILA2-UI] W5-DESTEK: a blocked label takes the largest size that fits the button at this window's scale (the button's own
  // shrink measured one size and drew another raster: "Desteklemi…" at 1600x1000); a label that fits keeps 15.5
  float label_size = blocked != nullptr ? 15.5f : 23.0f;
  while (blocked != nullptr && label_size > 11.0f && p.measure(heavy_face(label_size), label_size, blocked).x > bw - 22) label_size -= 0.5f;
  if (!(take_btn && !can)) {   // [BOT-1] a takeable running match draws "Yerine geç" there instead
    const Hit h = button(c, btn, id, kind, std::nullopt, blocked != nullptr ? blocked : c.T("Katıl", "Join"), label_size, focus && can,
                         can);   // [DPAD-1] D-14: a blocked row ("Dolu", "Oyun sürüyor") is not a pad stop
    if (h.clicked && can) room_row_join(c, room);
  } else {   // [BOT-1] over the blocked "Oyun sürüyor" button, same place and size
    char tid[48];
    std::snprintf(tid, sizeof tid, "take_%d", idx);
    const Hit th = button(c, btn, tid, v.can_take ? Btn::Yellow : Btn::Nav, std::nullopt, v.take_label, 19, focus && v.can_take, v.can_take);
    if (th.clicked && v.can_take) room_row_take(c, room);
  }
  if (watch_btn) {   // [SEY-9]
    char wid[48];
    std::snprintf(wid, sizeof wid, "watch_%d", idx);
    const bool wcan = v.can_watch;
    // yellow when watching is the way in (a running match, a full room), outline when a join is possible too
    const Btn wk = !wcan ? Btn::Nav : (blocked != nullptr ? Btn::Yellow : Btn::Outline);
    const Hit wh = button(c, wbtn, wid, wk, Icon::Eye, c.T("İzle", "Watch"), 19, focus && wcan && blocked != nullptr && !can && !take_btn, wcan);
    if (wh.clicked && wcan) room_row_watch(c, room);
  }
}

}  // namespace

// [DPAD-1] AND-FIX1-LAND: a finger dragging a scroll area scrolls it (the phone has no wheel: in landscape the Tab menu's last rows,
// "Oyundan çık" and "Uygulamayı kapat", lay below the fold and could not be reached by touch). Called inside the child window, after
// its rows are drawn. Only for a touch screen's finger (ImGui's mouse source), only on the Android layouts: a desktop mouse keeps
// the wheel and the scroll bar. A small movement (8 points) stays a tap; past it the area follows the finger and the row under it
// is let go of (ClearActiveID), so lifting the finger does not press it.
static void touch_drag_scroll(float S) {
  if (!ui_mobile_state().enabled || state().prewarm) return;
  ImGuiIO& io = ImGui::GetIO();
  struct Drag {
    ImGuiID win = 0;
    float y0 = 0, scroll0 = 0;
    bool moving = false;
  };
  static Drag d;
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if (io.MouseSource != ImGuiMouseSource_TouchScreen) {
    if (d.win == w->ID) d = Drag();
    return;
  }
  if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    d.win = w->ID;
    d.y0 = io.MouseClickedPos[0].y;
    d.scroll0 = ImGui::GetScrollY();
    d.moving = false;
  }
  if (d.win != w->ID) return;
  if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
    d = Drag();
    return;
  }
  const float dy = io.MousePos.y - d.y0;
  if (!d.moving && std::fabs(dy) > 8.0f * S) {
    d.moving = true;
    ImGui::ClearActiveID();
  }
  if (d.moving) {
    if (ImGui::GetActiveID() != 0) ImGui::ClearActiveID();
    ImGui::SetScrollY(std::clamp(d.scroll0 - dy, 0.0f, ImGui::GetScrollMaxY()));
  }
}

void scroll_area(Ctx& c, const Rect& r, const char* id, float content_h, const std::function<void(Ctx&)>& draw, bool stick_to_bottom,
                 bool scroll_now) {
  if (content_h <= r.h() + 1) {
    draw(c);
    return;
  }
  const float S = c.p.S;
  ImGui::SetCursorScreenPos(c.p.px(r.x0, r.y0));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, col::kPanelBorder);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, col::kHoverBlue);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, col::kHoverBlue);
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8 * S);
  ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 4 * S);
  const ImGuiID area_id = ImGui::GetID(id);
  ImGui::BeginChild(id, ImVec2(r.w() * S, r.h() * S), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_NoBackground);
  {
    // [DPAD-1] a list that comes back after being away (the Tab menu opened again, a board entered again) starts at the top, not where a
    // finger or the pad left it last time (ImGui keeps a window's scroll for as long as the window exists); a chat log sticks to the bottom
    static std::map<ImGuiID, int> last_frame;
    int& last = last_frame[area_id];
    if (!stick_to_bottom && !state().prewarm && ImGui::GetFrameCount() > last + 2) ImGui::SetScrollY(0.0f);
    last = ImGui::GetFrameCount();
  }
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  Ctx cc = c;
  cc.p.dl = ImGui::GetWindowDrawList();
  cc.p.base = ImVec2(origin.x - r.x0 * S, origin.y - r.y0 * S);
  draw(cc);
  ImGui::SetCursorScreenPos(origin);
  ImGui::Dummy(ImVec2(1, content_h * S));
  touch_drag_scroll(S);   // [DPAD-1] AND-FIX1-LAND
  if (scroll_now || (stick_to_bottom && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 2 * S)) ImGui::SetScrollHereY(1.0f);
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(4);
}

void card_layer(Ctx& c, const std::function<void(Ctx&)>& draw) {
  const float S = c.p.S;
  ImGui::SetCursorScreenPos(c.p.px(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
  ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, 0.0f);
  ImGui::BeginChild("##card_layer", ImVec2(c.f.w * S, c.f.h * S), ImGuiChildFlags_NavFlattened,
                    ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings);
  Ctx cc = c;
  cc.p.dl = ImGui::GetWindowDrawList();
  cc.p.base = ImGui::GetCursorScreenPos();   // = design (0, 0): the layer starts at the frame's corner, no padding
  draw(cc);
  ImGui::EndChild();
  ImGui::PopStyleVar(2);
}

void room_rows(Ctx& c, const Rect& r, const std::vector<UiRoomRow>& rooms, bool join_busy, const char* id, bool focus_first) {
  const float row_h = 76, gap = 10;
  const float total = float(rooms.size()) * (row_h + gap);
  scroll_area(c, Rect{r.x0, r.y0, r.x1, r.y1}, id, total, [&](Ctx& cc) {
    const bool scrolled = total > r.h() + 1;
    for (size_t i = 0; i < rooms.size(); ++i) {
      const Rect rr = Rect::xywh(r.x0, r.y0 + float(i) * (row_h + gap), r.w() - (scrolled ? 14.0f : 0.0f), row_h);
      room_row(cc, rr, rooms[i], join_busy, int(i), focus_first);
    }
  });
}

float party_room_banner(Ctx& c, ImVec2 tl, float w) {
  const UiPartyRoom& pr = c.in.party_room;
  if (!pr.active) return 0;
  const Painter& p = c.p;
  const float h = 60;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r, 16, col::kChipYellowBg);
  p.rect_stroke(r, 16, 2, col::kAccent);
  paint_icon(p, ImVec2(r.x0 + 30, r.cy()), Icon::Gamepad, 24, col::kAccent);
  std::string names;
  for (size_t i = 0; i < pr.names.size(); ++i) names += (i ? ", " : "") + pr.names[i];
  char head[96];
  std::snprintf(head, sizeof head, c.T("Bu cihazdan %d kişi aynı odaya girer", "%d players from this device join one room"),
                pr.local_players + 1);
  const float bw = 118;
  const float tw = r.w() - 56 - bw - 30;
  p.text(ImVec2(r.x0 + 52, r.cy() - 10), Align::LeftCenter, Face::Black, 17, col::kText, p.fit(head, Face::Black, 17, tw));
  p.text(ImVec2(r.x0 + 52, r.cy() + 12), Align::LeftCenter, Face::Bold, 14.5f, col::kSoft, p.fit(names, Face::Bold, 14.5f, tw));
  const float cbh = c.f.mobile_small() ? 48.0f : 42.0f;   // [MUI-1]
  if (button(c, Rect::xywh(r.x1 - 14 - bw, r.cy() - cbh / 2, bw, cbh), "party_room_cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 16)
          .clicked) {
    c.emit(UiActionKind::PartyRoomCancel);
  }
  return h + 12;
}

float inline_problem(Ctx& c, ImVec2 tl, float w) {
  if (!c.in.problem) return 0;
  return problem_card(c, tl, w, *c.in.problem, true);
}

void overlay_problem(Ctx& c, const Rect& over, float top) {
  if (!c.in.problem) return;
  c.p.rect_filled(over, 24, col::kDim);
  const Rect cr = content_rect(c);
  const float w = c.f.mobile_small() ? std::min(cr.w(), 560.0f) : std::clamp(cr.w() * 0.62f, 520.0f, 760.0f);   // [MUI-1] a phone's frame is narrower than 520
  problem_card(c, ImVec2(cr.cx() - w / 2, top), w, *c.in.problem, true);
}

}  // namespace blt2::ui::screens
