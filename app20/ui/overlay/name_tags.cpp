// app20/ui/overlay/name_tags.cpp -- a small label above each bomber (SPEC 2; U3_PLAN 2.2, U3_RAM 3.3 and 6). Rules:
//  * positions from match.ram (session/ram_view, read-only): (x, y) in the stacked 256x384 picture, already including
//    the (+8, +24) field offset, scaled into the DS rect; no tags when the snapshot is invalid (menus, Results);
//  * the tag sits 32 DS pixels above the anchor (the sprite is ~24 px tall), clamped below the top-screen HUD band
//    (16 DS pixels) and inside the DS picture;
//  * dimmed while the bomber dies (object state 6) and for a dropped player ("Mert (duruyor)"), hidden once the object
//    is invisible (+0x0C == 0); overlapping tags are spread upwards;
//  * on/off from the Tab menu (settings.name_tags_on), remembered by the app.
// Owner: track B.
#include <algorithm>

#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

void draw_name_tags(Ctx& c, const Layout& L) {
  const UiMatch& m = c.in.match;
  if (!c.in.settings.name_tags_on || !m.ram.valid || m.ram.n_players < 2 || m.ram.n_players > kMaxPlayers) return;
  const Painter& p = c.p;
  struct Tag {
    int slot;
    std::string text;
    Rect r;
    float alpha;
  };
  std::vector<Tag> tags;
  const float k = L.k;                       // design points per DS pixel
  const float size = std::clamp(6.6f * k, 11.0f, 15.0f);
  const float hud_band = L.ds.y0 + 16 * k;   // top-screen HUD
  for (int s = 0; s < m.ram.n_players; ++s) {
    const UiRamSlot& rs = m.ram.slot[size_t(s)];
    if (!rs.valid || !rs.visible) continue;
    const float ax = L.ds.x0 + float(rs.x) * L.ds.w() / 256.0f;
    const float ay = L.ds.y0 + float(rs.y) * L.ds.h() / 384.0f;
    const bool gone = m.kind == MatchKind::Room && m.roster[size_t(s)].present && m.roster[size_t(s)].conn == MemberConn::Gone;
    std::string text = seat_name(c, s, true);
    if (gone) text += c.T(" (duruyor)", " (standing)");
    const float tw = p.measure(Face::Black, size, text).x;
    const float th = size * 1.45f;
    float cy = ay - 32 * k;
    float top = cy - th / 2;
    if (top < hud_band + 2) top = hud_band + 2;
    float left = std::clamp(ax - tw / 2 - 6, L.ds.x0 + 2, L.ds.x1 - tw - 14);
    float alpha = 0.85f;
    if (rs.dying || !rs.alive) alpha = 0.45f;
    if (gone) alpha = std::min(alpha, 0.5f);
    tags.push_back({s, std::move(text), Rect::xywh(left, top, tw + 12, th), alpha});
  }
  // spread overlapping tags (several COMs on one cell at "GO!", U3_RAM 6): later ones move up, at most three times
  std::sort(tags.begin(), tags.end(), [](const Tag& a, const Tag& b) { return a.r.y0 > b.r.y0; });
  for (size_t i = 0; i < tags.size(); ++i) {
    for (int pass = 0; pass < 3; ++pass) {
      bool moved = false;
      for (size_t j = 0; j < i; ++j) {
        const Rect& a = tags[i].r;
        const Rect& b = tags[j].r;
        if (a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1) {
          const float dy = a.y1 - b.y0 + 2;
          if (tags[i].r.y0 - dy >= hud_band + 2) tags[i].r = tags[i].r.translate(0, -dy);
          else tags[i].r = tags[i].r.translate(0, b.y1 - a.y0 + 2);
          moved = true;
        }
      }
      if (!moved) break;
    }
  }
  for (const Tag& t : tags) {
    const float a = t.alpha;
    p.rect_filled(t.r, t.r.h() * 0.4f, with_alpha(col::kBg, a * 0.85f));
    const int cs = colour_slot(c, t.slot);   // [v22-polish-1] V-4: the team's colour in a team battle
    p.rect_stroke(t.r, t.r.h() * 0.4f, 1.5f, with_alpha(cs == 1 ? rgb(135, 144, 181) : player_col(cs), a));
    p.text(ImVec2(t.r.x0 + 6, t.r.cy()), Align::LeftCenter, Face::Black, size, with_alpha(col::kText, std::min(1.0f, a + 0.1f)), t.text);
  }
}

}  // namespace blt2::ui::overlay
