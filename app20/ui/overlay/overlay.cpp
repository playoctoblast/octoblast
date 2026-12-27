// app20/ui/overlay/overlay.cpp -- layout and z-order of the in-match overlay (owner: track B).
#include "ui/overlay/overlay.h"

#include <cstdio>

#include "ui/guest_name.h"   // [3.7 T-CILA4]
#include "ui/sonan/sonan.h"   // [B12] Son An prototype (TEST, BLT2_SONAN=1)

namespace blt2::ui::overlay {

Layout layout_for(const Ctx& c) {
  Layout L;
  UiRect r = c.in.match.ds_rect;
  if (r.w <= 0 || r.h <= 0) r = default_ds_rect(c.in.window.fb_w, c.in.window.fb_h);
  const float S = c.p.S;
  L.ds = Rect{float(r.x) / S, float(r.y) / S, float(r.x + r.w) / S, float(r.y + r.h) / S};
  L.k = L.ds.h() / 384.0f;
  if (c.f.mobile_small()) {   // [MUI-1] phone / tablet portrait and phone landscape: no side panels, the strip and the reserved controller area
    const UiMobileGeom g = ui_match_geom(c.in);
    auto pt = [&](const UiMobileGeomRect& q) { return Rect{float(q.x) / S, float(q.y) / S, float(q.x + q.w) / S, float(q.y + q.h) / S}; };
    L.wide = false;
    L.strip = pt(g.strip);
    L.touch = pt(g.touch);
    if (g.portrait) {
      L.left = Rect{0, 0, c.f.w * 0.5f, L.strip.y1};
      L.right = Rect{c.f.w * 0.5f, 0, c.f.w, L.strip.y1};
    } else {
      const float side_l = L.ds.x0, side_r = c.f.w - L.ds.x1;
      const float sw = std::clamp(std::min(side_l, side_r) - 8, 40.0f, 64.0f);
      // [MUI-1B] the strip parts beside the picture; the players' dots are one row in the left one (mobile_match.cpp). L.left is that
      // part (the dots no longer run down the band); L.right keeps the narrow strip's rectangle (the menu-chord ring, pad only)
      L.strip_l = pt(g.strip_left);
      L.strip_r = pt(g.strip_right);
      L.left = L.strip_l;
      L.right = Rect{std::min(c.f.w - 4 - sw, L.ds.x1 + side_r * 0.5f - sw * 0.5f), 12, 0, c.f.h - 12};
      L.right.x1 = L.right.x0 + sw;
    }
    return L;
  }
  const float side_l = L.ds.x0, side_r = c.f.w - L.ds.x1;
  const float side = std::min(side_l, side_r);
  const float margin = 20;
  L.wide = side >= 250;
  if (L.wide) {
    const float pw = std::min(side - 2 * margin, 360.0f);
    L.left = Rect{L.ds.x0 - margin - pw, margin, L.ds.x0 - margin, c.f.h - margin};
    L.right = Rect{L.ds.x1 + margin, margin, L.ds.x1 + margin + pw, c.f.h - margin};
    if (c.f.mob == Mob::TabletL && L.touch.w() <= 0) {   // [MUI-1] layout D: the panels end above the controller's area (stick left, buttons right)
      const UiMobileGeom g = ui_match_geom(c.in);
      if (g.touch_left.w > 0) {
        L.left.y1 = std::min(L.left.y1, c.f.h - margin - 250.0f);
        L.right.y1 = std::min(L.right.y1, c.f.h - margin - 250.0f);
        L.touch = Rect{0, c.f.h - 250.0f, c.f.w, c.f.h};
      }
    }
  } else {
    const float sw = std::clamp(side - 8, 40.0f, 64.0f);
    L.left = Rect{std::max(4.0f, side_l * 0.5f - sw * 0.5f), 12, 0, c.f.h - 12};
    L.left.x1 = L.left.x0 + sw;
    L.right = Rect{std::min(c.f.w - 4 - sw, L.ds.x1 + side_r * 0.5f - sw * 0.5f), 12, 0, c.f.h - 12};
    L.right.x1 = L.right.x0 + sw;
  }
  return L;
}

bool seat_is_cpu(const Ctx& c, int slot) {
  const UiMatch& m = c.in.match;
  if (slot < 0 || slot >= kMaxPlayers) return false;
  const UiRamSlot& rs = m.ram.slot[size_t(slot)];
  if (!(m.ram.valid && rs.valid && rs.kind == RamKind::Cpu && slot < m.ram.n_players)) return false;
  // [KARNE-CPU] a room seat (live, spectated, or a recording that carries the room's seat map) with a present member is that player's:
  // the RAM kind byte read "computer" for one frame at seat 0 on the host's Air (26 Nov) and the latched card name became "CPU"
  const bool seat_map = m.kind == MatchKind::Room || (m.kind == MatchKind::Replay && m.seats.from_server);
  if (seat_map && m.roster[size_t(slot)].present) return false;
  return true;
}

bool key_carrier(const Ctx& c, int slot) {
  const UiKarne& k = c.in.match.karne;
  if (slot < 0 || slot >= kMaxPlayers) return false;
  return k.key_mode && k.round_open && ((k.key_holders >> slot) & 1u) != 0;
}

// the key (ANAHTAR-HUD, design B3 of docs/v35/tasarim/video_anahtar_tasarim.html): a ring and a shaft with two teeth, drawn in the
// mockup's 24-unit box from rectangles and one stroked circle; `edge` outlines it (the shapes are drawn once widened, once plain)
void paint_key(const Painter& p, ImVec2 c, float size, ImU32 fill, ImU32 edge, float alpha) {
  const float k = size / 24.0f;
  const ImVec2 o(c.x - size * 0.5f, c.y - size * 0.5f);
  auto R = [&](float x0, float y0, float x1, float y1, float g, ImU32 col) {
    p.rect_filled(Rect{o.x + (x0 - g) * k, o.y + (y0 - g) * k, o.x + (x1 + g) * k, o.y + (y1 + g) * k}, 0.6f * k, col);
  };
  const float lw = 1.5f;   // outline width in box units
  const ImU32 e = with_alpha(edge, alpha), f = with_alpha(fill, alpha);
  const ImVec2 ring(o.x + 7.2f * k, o.y + 12.0f * k);
  p.circle_stroke(ring, 4.35f * k, (4.1f + 2 * lw) * k, e);   // the bow: a ring of mid radius 4.35, 4.1 thick
  R(13.0f, 9.6f, 23.4f, 14.2f, lw, e);
  R(18.8f, 14.2f, 22.0f, 18.6f, lw, e);
  R(14.4f, 14.2f, 17.6f, 17.6f, lw, e);
  p.circle_stroke(ring, 4.35f * k, 4.1f * k, f);
  R(13.0f, 9.6f, 23.4f, 14.2f, 0, f);
  R(18.8f, 14.2f, 22.0f, 18.6f, 0, f);
  R(14.4f, 14.2f, 17.6f, 17.6f, 0, f);
}

std::string seat_name(const Ctx& c, int slot, bool for_tag) {
  const UiMatch& m = c.in.match;
  const bool cpu = seat_is_cpu(c, slot);
  if (m.kind == MatchKind::Party) {
    char b[48];
    if (for_tag) {
      std::snprintf(b, sizeof b, "P%d", slot + 1);
      return b;
    }
    const UiPartySlot& ps = c.in.party.slots[size_t(slot)];
    if (cpu && !ps.joined && slot != 0) return "CPU";   // [KARNE-CPU] P1 is the local player (seat_status says the same)
    std::string n = slot == 0 && ps.name.empty() ? own_name(c.in) : guest_name_shown(c, ps.name);   // [3.7 T-CILA4] ruling 317
    if (n.empty()) {
      std::snprintf(b, sizeof b, c.T("Oyuncu %d", "Player %d"), slot + 1);
      n = b;
    }
    std::snprintf(b, sizeof b, "P%d \xC2\xB7 ", slot + 1);
    return b + n;
  }
  if (cpu) return "CPU";
  const UiMember& mem = m.roster[size_t(slot)];
  if (mem.present && !mem.name.empty()) return guest_name_shown(c, mem.name);   // [3.7 T-CILA4] ruling 317
  if (m.kind == MatchKind::Single && slot == std::max(0, m.ram.own_slot)) return own_name(c.in);
  // [CILA2-UI] NS-6: a room seat the roster no longer names (a leaver's K1 statue: the lobby drops the member ~25 s later) keeps
  // the name the Oyun Karnesi latched for this game (karne.cpp latch_names), so its row and tag read as the card does
  const UiState& st = state();
  if (m.kind == MatchKind::Room && m.karne.game != 0 && st.karne_game == m.karne.game && !st.karne_names[size_t(slot)].empty()) {
    return st.karne_names[size_t(slot)];
  }
  char b[16];
  std::snprintf(b, sizeof b, "P%d", slot + 1);
  return b;
}

void draw_all(Ctx& c) {
  const Layout L = layout_for(c);
  karne_update(c);   // [v3.1 KARNE] the names of the game's seats, latched while it runs
  notices_update(c);   // [3.7 T-BAHIS-DIK]
  const bool board = sonan::board_due(c, L);   // [SONAN-DAR] any layout: wide = the two panels, narrow = one panel over the picture's area
  if (L.wide && board) {
    sonan::draw_board(c, L);   // [B12] the round-end board takes both side panels (it keeps the countdown card)
  } else if (L.wide) {
    if (!draw_karne_slot(c, L)) {   // [v3.1 KARNE] The Result: the report card in place of the players list ([CILA-UI] and of the right panel: both panels)
      draw_players(c, L);
      if (karne_place(c, L) == KarnePlace::SidePanels && c.in.match.karne.show) draw_karne_pill(c, L);   // ... and the way back to it
      draw_room_panel(c, L);
    }
  } else {
    if (c.f.mobile_small()) draw_mobile_strip(c, L);   // [MUI-1]
    else draw_narrow(c, L);
    if (board) sonan::draw_board(c, L);   // [SONAN-DAR] after the strip: the board's panel lies in the picture's area, never over the strip
    else draw_karne_slot(c, L);   // [3.7 Y-MOBIL] H-138: The Result's card over the picture's area (or its pill while put away)
  }
  // the narrow board / card hides the picture: no name tags over it, its own notice cards
  const bool covers = sonan::covers_picture(c, L) || (!board && karne_covers_picture(c, L));
  if (!covers) draw_name_tags(c, L);
  draw_fps(c, L);
  draw_net_late(c, L);   // [B15]
  draw_chord(c, L);
  draw_touch_controller(c, L);   // [MUI-2] under the notice cards (the toast column stays readable)
  if (!sonan::carries_toasts(c, L) && !(!board && karne_carries_toasts(c, L))) draw_toast(c, L);   // the board shows the cards itself where the picture has no free band beside it
}

}  // namespace blt2::ui::overlay
