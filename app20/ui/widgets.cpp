// app20/ui/widgets.cpp -- interactive pieces on ImGui items (owner: track B); look ported from launcher/src/ui.rs.
#include "ui/widgets.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "imgui_internal.h"
#include "ui/build_stamp.h"     // [3.5 SURUM-BILDIRIM]
#include "ui/update_notice.h"

namespace blt2::ui {

UiState& state() {
  static UiState s;
  return s;
}

bool nav_cursor_visible() { return GImGui != nullptr && GImGui->NavCursorVisible; }

namespace {
// [DPAD-1] a focus a nav move asked for: the item takes it, a text field that was being edited lets go (ImGui's own moves do that; ours
// set the focus directly), a row below the fold of a scrolling child window comes into view
void take_nav_focus(ImGuiID id) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  const ImGuiID active = ImGui::GetActiveID();
  if (active != 0 && active != id && ImGui::GetInputTextState(active) != nullptr) ImGui::ClearActiveID();
  ImGui::SetFocusID(id, w);
  ImGui::SetNavCursorVisible(true);
  if ((w->Flags & ImGuiWindowFlags_ChildWindow) != 0) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
}
}  // namespace

// [W5-CILAUI] test hook: the name of the item that has the nav focus this frame ("fps/seg1", "name", "back"). Filled by hit() and
// text_field() while they draw (segmented() sets the prefix), read by ui_host's "expect_focus" through ui::last_focus_name().
namespace {
std::string g_focus_name;
const char* g_hit_prefix = nullptr;
void note_focus(const char* id) {
  if (!ImGui::IsItemFocused()) return;
  g_focus_name = g_hit_prefix != nullptr ? std::string(g_hit_prefix) + "/" + id : std::string(id);
}
}  // namespace
const std::string& focus_name() { return g_focus_name; }

// [DPAD-0] the item registry of ui_host's focus map (record_items); nothing reads it in the apps
namespace {
bool g_record_items = false;
std::vector<ItemRec> g_items;
void note_item(const char* id, bool enabled) {
  if (!g_record_items) return;
  ItemRec r;
  r.id = ImGui::GetItemID();
  r.name = g_hit_prefix != nullptr ? std::string(g_hit_prefix) + "/" + id : std::string(id);
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  r.x0 = a.x, r.y0 = a.y, r.x1 = b.x, r.y1 = b.y;
  r.enabled = enabled;
  r.scrolled = ImGui::GetCurrentWindow() != nullptr && (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_ChildWindow) != 0;
  if (ImGui::GetCurrentWindow() != nullptr) {   // [3.5 PS4-ARAYUZ]
    const ImRect& ic = ImGui::GetCurrentWindow()->InnerClipRect;
    r.cx0 = ic.Min.x, r.cy0 = ic.Min.y, r.cx1 = ic.Max.x, r.cy1 = ic.Max.y;
  }
  g_items.push_back(std::move(r));
}
}  // namespace
void record_items(bool on) { g_record_items = on; }
const std::vector<ItemRec>& frame_items() { return g_items; }

// [DPAD-1] natural pad / keyboard navigation (16 Nov 2026: from the right panel the Left key goes to
// the left panel straight, no detour up or down). ONE engine for every board, card and menu; it replaces ImGui's own directional
// scoring (which remembers where a run started, D-16) and the Ayarlar-only grid of W5-CILAUI. Every enabled hit() item and text
// field registers its rectangle (screen pixels) while the frame draws; ui::draw calls nav_frame_end() last. A pressed direction then
// moves the focus to:
//   1. where the player came from, when the key is the opposite of the last move (a stack, so a whole walk can be retraced);
//   2. else the item ahead of the focused one: the candidates lie beyond its edge in that direction; those that share a band with it
//      (>= 30 % of the smaller height / width) beat the others, then the nearest wins (the distance edge to edge);
//      with nothing in the band the nearest item that is not far off it (left / right: the neighbour panel, from any row within
//      2.5 item heights; up / down: within three times the gap ahead);
//      with none, up goes to the nearest header item (Geri / Ana menü / the top bar pills) when there is one above; left / right
//      then take the nearest item on that side wherever it lies (every enabled item is reachable); else the focus stays.
// A slider keeps left / right for its value; a text field being edited keeps all four. The keys are claimed for the next frame
// (SetKeyOwner) so ImGui's own move never runs; the frame's result is applied by hit() one frame later (nav_target).
namespace {
struct NavItem {
  ImGuiID id;
  float x0, y0, x1, y1;
  bool header;   // the back pill and the top bar pills: where "up" goes from the first row of a column
  ImGuiID win;     // the window that holds it (a scrolling list is a child window)
  bool hidden;     // inside a scrolling child and wholly outside what it shows (scrolled away)
  float cx() const { return (x0 + x1) * 0.5f; }
  float cy() const { return (y0 + y1) * 0.5f; }
};
std::vector<NavItem> g_nav;
struct Crumb {
  ImGuiID from, to;
  int dir;
};
bool g_nav_suppress = false;   // nav_suppress_frame(): this frame's key press moves nothing
bool g_crumbs_on = true;   // test hook (nav_test_crumbs): off = the pure geometry
std::vector<Crumb> g_crumbs;   // the walk so far (from -> to by `dir`), newest last; popped by the opposite key
ImGuiID g_grid_lr_claimed = 0;   // the slider that has the focus: left and right are its own
struct ScrollClaim {   // the scrolling pane that has the focus: up / down scroll it while it can
  ImGuiID id = 0;
  bool up = false, down = false;
} g_scroll_claim;
constexpr int kDirL = 0, kDirR = 1, kDirU = 2, kDirD = 3;
int opposite(int d) { return d == kDirL ? kDirR : d == kDirR ? kDirL : d == kDirU ? kDirD : kDirU; }

bool is_header_name(const char* id) { return std::strncmp(id, "top_", 4) == 0 || std::strcmp(id, "back") == 0; }

void nav_add(ImGuiID id, const char* name) {
  if (id == 0) return;
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const ImGuiWindow* w = ImGui::GetCurrentWindow();
  const bool hidden = (w->Flags & ImGuiWindowFlags_ChildWindow) != 0 && !w->InnerClipRect.Overlaps(ImRect(a, b));
  g_nav.push_back(NavItem{id, a.x, a.y, b.x, b.y, name != nullptr && is_header_name(name), w->ID, hidden});
}

float overlap1(float a0, float a1, float b0, float b1) { return std::max(0.0f, std::min(a1, b1) - std::max(a0, b0)); }

// the geometry of one move; `d` is the key; returns the index into g_nav or -1
int pick_target(size_t fi, int d, bool header_fallback) {
  const NavItem& s = g_nav[fi];
  const bool horiz = d == kDirL || d == kDirR;
  // source extents along (a0 = edge behind, a1 = edge ahead) and across (p0, p1) the move
  auto along0 = [&](const NavItem& n) { return d == kDirR ? n.x0 : d == kDirL ? -n.x1 : d == kDirD ? n.y0 : -n.y1; };
  auto along1 = [&](const NavItem& n) { return d == kDirR ? n.x1 : d == kDirL ? -n.x0 : d == kDirD ? n.y1 : -n.y0; };
  auto across0 = [&](const NavItem& n) { return horiz ? n.y0 : n.x0; };
  auto across1 = [&](const NavItem& n) { return horiz ? n.y1 : n.x1; };
  const float s_len = along1(s) - along0(s);
  const float s_across_c = (across0(s) + across1(s)) * 0.5f;
  const float s_along_c = (along0(s) + along1(s)) * 0.5f;
  struct Cand {
    int i;
    float weight, ahead_c;
    bool beam, cone;
  };
  std::vector<Cand> cands;
  for (size_t i = 0; i < g_nav.size(); ++i) {
    if (i == fi) continue;
    const NavItem& n = g_nav[i];
    if (n.hidden && s.header) continue;                             // a row scrolled out of a list is not "above" the header outside it (up from Geri stays)
    const float gap = along0(n) - along1(s);                         // beyond our edge (negative: overlapping)
    const float ahead_c = (along0(n) + along1(n)) * 0.5f - s_along_c;   // centre to centre
    if (ahead_c <= 1.0f) continue;                                 // not on that side
    if (gap < -0.1f * s_len - 2.0f) continue;                       // beside / over us, not ahead
    const float n_across_c = (across0(n) + across1(n)) * 0.5f;
    const float off = std::fabs(n_across_c - s_across_c);
    const float ov = overlap1(across0(s), across1(s), across0(n), across1(n));
    const float need = 0.3f * std::min(across1(s) - across0(s), across1(n) - across0(n));
    Cand c;
    c.i = int(i);
    const float major = std::max(0.0f, gap);
    const float minor = std::max(0.0f, std::max(across0(s), across0(n)) - std::min(across1(s), across1(n)));   // the gap between the two bands
    c.weight = major * major + minor * minor + 0.01f * off * off;   // the nearest edge to edge; the centre offset only breaks ties
    c.ahead_c = ahead_c;
    c.beam = ov > 0.0f && ov >= need;
    // out of the band: left / right only as far as the neighbour panel's rows are (2.5 item heights up or down, so "Geri" does not
    // jump into a panel two rows below it), up / down as far as three times the gap ahead (the next row of another column)
    // [3.6 TURBO-BOMBA] up / down out of the band reach the next row of another column, not one far down it (at most three item
    // heights ahead): the last open room of the LAN / İnternet list went down into the "Oda kur" panel's lowest row once that panel
    // grew a row (D-14, check_dpad1 d14_blocked_rows)
    c.cone = horiz ? minor <= 2.5f * (across1(s) - across0(s)) + 20.0f
                   : minor <= 3.0f * std::max(major, 24.0f) && major <= 3.0f * std::max(s_len, 40.0f);
    cands.push_back(c);
  }
  auto best_of = [&](auto pred) {
    int best = -1;
    float bw = 1e30f, ba = 1e30f;
    for (const Cand& c : cands) {
      if (!pred(c)) continue;
      if (c.weight < bw - 0.01f || (std::fabs(c.weight - bw) <= 0.01f && c.ahead_c < ba)) best = c.i, bw = c.weight, ba = c.ahead_c;
    }
    return best;
  };
  // [3.6 I-EKRAN] a row of a scrolling list keeps "up" inside its own list while the list has a row straight above it, even one
  // scrolled under the header: the header (Geri) is nearer then only because the list is scrolled (the one-column Gelişmiş at 800x600:
  // up from "Günlüğü göster" skipped the Yetişme payı row). take_nav_focus scrolls that row into view.
  bool own_row_ahead = false;
  for (const Cand& c : cands) {
    const NavItem& n = g_nav[size_t(c.i)];
    own_row_ahead = own_row_ahead || (c.beam && !n.header && !s.header && n.win == s.win);
  }
  int t = best_of([&](const Cand& c) { return c.beam && !(own_row_ahead && g_nav[size_t(c.i)].header && g_nav[size_t(c.i)].win != s.win); });
  if (t >= 0) return t;
  t = best_of([](const Cand& c) { return c.cone; });   // left / right: the neighbour panel, from any row (within 45 degrees)
  if (t >= 0) return t;
  if (d == kDirU && header_fallback) {
    // nothing straight above: a header item (Geri, Ana menü, the top bar) above us, the nearest
    int best = -1;
    float bw = 1e30f;
    for (const Cand& c : cands) {
      if (!g_nav[size_t(c.i)].header) continue;
      if (c.weight < bw) best = c.i, bw = c.weight;
    }
    if (best >= 0) return best;
  }
  // left / right far off the band: still the nearest item on that side (every enabled item stays reachable); up / down at the end of a
  // column stay (they never jump into another panel's rows)
  return horiz ? best_of([](const Cand&) { return true; }) : -1;
}

bool key_pressed(int d) {
  static const ImGuiKey keys[4][2] = {{ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft}, {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight},
                                      {ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp}, {ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown}};
  // the same repeat as ImGui's own moves (0.2 s, then every 40 ms)
  constexpr ImGuiInputFlags kRepeat = ImGuiInputFlags_Repeat | ImGuiInputFlags_RepeatRateNavMove;
  const ImGuiID owner = ImGui::GetID("##blt2_nav_owner");
  return ImGui::IsKeyPressed(keys[d][0], kRepeat, owner) || ImGui::IsKeyPressed(keys[d][1], kRepeat, owner);
}
}  // namespace

void widgets_begin_frame() {
  g_focus_name.clear();
  g_items.clear();
  texts_begin_frame();
  g_nav.clear();
  g_grid_lr_claimed = 0;
  g_scroll_claim = ScrollClaim();
  g_nav_suppress = false;
  if (state().nav_target != 0 && ImGui::GetFrameCount() > state().nav_target_frame + 2) state().nav_target = 0;   // a target that never came back
}

void nav_test_crumbs(bool on) { g_crumbs_on = on; }
void nav_suppress_frame() { g_nav_suppress = true; }

void nav_frame_end() {
  UiState& st = state();
  if (st.prewarm || g_nav.empty()) return;
  const ImGuiID focus = ImGui::GetFocusID();
  size_t fi = g_nav.size();
  for (size_t i = 0; i < g_nav.size(); ++i) {
    if (g_nav[i].id == focus) fi = i;
  }
  if (fi == g_nav.size()) {
    g_crumbs.clear();
    return;   // nothing of ours has the focus: ImGui's own start (the board's default item) stays in charge
  }
  // a text field being edited keeps left / right (the cursor); up / down still leave it, like ImGui's own single-line field
  const ImGuiID active = ImGui::GetActiveID();
  const bool editing = active != 0 && active == focus && ImGui::GetInputTextState(active) != nullptr;
  if (active != 0 && !editing) return;   // a button held by the mouse, a drag: nothing moves
  const bool slider = g_grid_lr_claimed == focus || editing;
  const bool pane_up = g_scroll_claim.id == focus && g_scroll_claim.up, pane_down = g_scroll_claim.id == focus && g_scroll_claim.down;
  // keep ImGui's own directional move away from the next frame (it reads these keys with no owner); a slider owns left / right
  static const ImGuiKey claim_h[] = {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight};
  const ImGuiID owner = ImGui::GetID("##blt2_nav_owner");
  if (!pane_up) {
    ImGui::SetKeyOwner(ImGuiKey_UpArrow, owner);
    ImGui::SetKeyOwner(ImGuiKey_GamepadDpadUp, owner);
  }
  if (!pane_down) {
    ImGui::SetKeyOwner(ImGuiKey_DownArrow, owner);
    ImGui::SetKeyOwner(ImGuiKey_GamepadDpadDown, owner);
  }
  if (!slider) {
    for (ImGuiKey k : claim_h) ImGui::SetKeyOwner(k, owner);
  }
  if (st.nav_target != 0 && st.nav_target_frame == ImGui::GetFrameCount()) {   // an explicit link (nav_link) asked for this frame
    for (int d : {kDirU, kDirD, kDirL, kDirR}) {   // ... and the opposite key comes back along it like along any move
      if (!key_pressed(d)) continue;
      if (!g_crumbs_on) break;
      if (!g_crumbs.empty() && g_crumbs.back().to != focus) g_crumbs.clear();
      if (st.nav_target != focus) g_crumbs.push_back(Crumb{focus, st.nav_target, d});
      break;
    }
    return;
  }
  if (g_nav_suppress) {   // [DPAD-1] REV-CILAUI-2: a card that is not armed yet: the focus stays
    for (int d : {kDirU, kDirD, kDirL, kDirR})
      if (key_pressed(d)) {
        st.nav_target = focus;
        st.nav_target_frame = ImGui::GetFrameCount();
        break;
      }
    return;
  }
  int dir = -1;
  for (int d : {kDirU, kDirD, kDirL, kDirR}) {
    if (slider && (d == kDirL || d == kDirR)) continue;
    if ((d == kDirU && pane_up) || (d == kDirD && pane_down)) continue;   // the pane scrolls
    if (key_pressed(d)) {
      dir = d;
      break;
    }
  }
  if (dir < 0) return;
  if (!g_crumbs_on) g_crumbs.clear();
  if (!g_crumbs.empty() && g_crumbs.back().to != focus) g_crumbs.clear();   // the focus moved by other means (mouse, touch, a screen)
  int target = -1;
  if (!g_crumbs.empty() && g_crumbs.back().dir == opposite(dir)) {   // the opposite key: back where we came from
    const ImGuiID from = g_crumbs.back().from;
    for (size_t i = 0; i < g_nav.size(); ++i) {
      if (g_nav[i].id == from) target = int(i);
    }
    g_crumbs.pop_back();
    if (target < 0) g_crumbs.clear();
  }
  const bool returned = target >= 0;
  if (target < 0) target = pick_target(fi, dir, true);
  if (target >= 0 && !returned && g_crumbs_on) {
    g_crumbs.push_back(Crumb{focus, g_nav[size_t(target)].id, dir});
    if (g_crumbs.size() > 24) g_crumbs.erase(g_crumbs.begin());
  }
  // no item on that side: stay (set the focus again) so ImGui's own scoring cannot jump somewhere odd
  st.nav_target = target >= 0 ? g_nav[size_t(target)].id : focus;
  st.nav_target_frame = ImGui::GetFrameCount();
}

void focus_ring(const Ctx& c, const Rect& r, float radius) {
  const Rect o = r.expand(4.0f + 1.5f);
  c.p.rect_stroke_mid(o, radius + 5.5f, 3.0f, col::kFocus);
}

void nav_link(ImGuiDir dir, const char* target) { nav_link(dir, ImGui::GetID(target)); }
void nav_link(ImGuiDir dir, ImGuiID target) {
  if (target == 0 || !ImGui::IsItemFocused() || state().prewarm) return;
  {   // [DPAD-1] the opposite key goes back where the last move came from, a link or not
    static const int to_internal[4] = {kDirL, kDirR, kDirU, kDirD};   // ImGuiDir: Left, Right, Up, Down
    const int d = to_internal[int(dir)];
    if (g_crumbs_on && !g_crumbs.empty() && g_crumbs.back().to == ImGui::GetItemID() && g_crumbs.back().dir == opposite(d)) return;
  }
  static const ImGuiKey keys[4][2] = {{ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft}, {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight},
                                      {ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp}, {ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown}};
  if (ImGui::IsKeyPressed(keys[dir][0]) || ImGui::IsKeyPressed(keys[dir][1])) {
    state().nav_target = target;
    state().nav_target_frame = ImGui::GetFrameCount();
  }
}

void segmented_nav(const char* from, int from_n, ImGuiDir dir, const char* to, const int* map) {
  if (state().prewarm) return;
  const ImGuiID focus = ImGui::GetFocusID();
  if (focus == 0) return;
  static const ImGuiKey keys[4][2] = {{ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft}, {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight},
                                      {ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp}, {ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown}};
  char sid[16];
  for (int i = 0; i < from_n; ++i) {
    std::snprintf(sid, sizeof sid, "seg%d", i);
    ImGui::PushID(from);
    const ImGuiID id = ImGui::GetID(sid);
    ImGui::PopID();
    if (id != focus) continue;
    if (ImGui::IsKeyPressed(keys[dir][0]) || ImGui::IsKeyPressed(keys[dir][1])) {
      std::snprintf(sid, sizeof sid, "seg%d", map[i]);
      ImGui::PushID(to);
      state().nav_target = ImGui::GetID(sid);
      ImGui::PopID();
      state().nav_target_frame = ImGui::GetFrameCount();
    }
    return;
  }
}

void cell_nav(const char* from, int cell, ImGuiDir dir, const char* target) {
  if (state().prewarm) return;
  const ImGuiID focus = ImGui::GetFocusID();
  if (focus == 0) return;
  static const ImGuiKey keys[4][2] = {{ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft}, {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight},
                                      {ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp}, {ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown}};
  char sid[16];
  std::snprintf(sid, sizeof sid, "seg%d", cell);
  ImGui::PushID(from);
  const ImGuiID id = ImGui::GetID(sid);
  ImGui::PopID();
  if (id != focus) return;
  if (ImGui::IsKeyPressed(keys[dir][0]) || ImGui::IsKeyPressed(keys[dir][1])) {
    state().nav_target = ImGui::GetID(target);
    state().nav_target_frame = ImGui::GetFrameCount();
  }
}

Hit hit(Ctx& c, const Rect& r, const char* id, bool enabled, bool default_focus, bool nav) {
  Hit h;
  if (r.w() <= 0.5f || r.h() <= 0.5f) return h;
  const bool on = enabled && !c.modal;
  ImGui::SetCursorScreenPos(c.p.px(r.x0, r.y0));
  ImGui::BeginDisabled(!on);
  // EnableNav: InvisibleButton is not a nav target by default since 1.91; without it NoNavFocus: a finger that lands does not leave the focus there
  const ImGuiButtonFlags bf = nav ? ImGuiButtonFlags(ImGuiButtonFlags_EnableNav) : ImGuiButtonFlags(ImGuiButtonFlags_NoNavFocus);
  h.clicked = ImGui::InvisibleButton(id, ImVec2(r.w() * c.p.S, r.h() * c.p.S), bf) && on && !state().prewarm;
  h.hovered = on && ImGui::IsItemHovered();
  h.held = on && ImGui::IsItemActive();
  if (on && nav && state().nav_target != 0 && ImGui::GetItemID() == state().nav_target && ImGui::GetFrameCount() > state().nav_target_frame) {
    take_nav_focus(state().nav_target);   // [DPAD-1]
    state().nav_target = 0;
  }
  if (on && nav && default_focus && state().want_default_focus) {
    ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
    ImGui::SetNavCursorVisible(true);
    state().want_default_focus = false;
  }
  h.focused = on && nav && ImGui::IsItemFocused() && nav_cursor_visible();
  note_item(id, on);
  if (on && nav) note_focus(id);
  if (on && nav) nav_add(ImGui::GetItemID(), id);   // [DPAD-1]
  ImGui::EndDisabled();
  if (h.clicked) state().sfx_confirm = true;   // [B1] ui.cpp turns it into the confirm sound (not in a match's own screen)
  return h;
}

Hit button(Ctx& c, const Rect& rect, const char* id, Btn kind, std::optional<Icon> icon, std::string_view text, float size,
           bool default_focus, bool focusable) {
  const Painter& p = c.p;
  const bool enabled = kind != Btn::Off;
  Hit h = hit(c, rect, id, enabled && focusable, default_focus);
  const bool hov = h.hovered || h.focused;
  const float r = std::min(rect.h() * 0.5f, 26.0f);
  ImU32 fg = col::kText;
  bool raised = false;
  ImU32 top = 0, bottom = 0, edge = 0;
  switch (kind) {
    case Btn::Nav:
      p.rect_filled(rect, r, hov ? col::kRowHover : col::kPanel);
      p.rect_stroke(rect, r, 2, hov ? col::kHoverBlue : col::kPanelBorder);
      break;
    case Btn::Yellow:
      fg = col::kOnAccent, raised = true, top = col::kAccentTop, bottom = col::kAccent, edge = col::kAccentEdge;
      break;
    case Btn::Go:
      raised = true, top = col::kGoTop, bottom = col::kGoBottom, edge = col::kGoEdge;
      break;
    case Btn::Outline:
      p.rect_filled(rect, r, hov ? col::kRowHover : col::kRow);
      p.rect_stroke(rect, r, 2, col::kOutlineBlue);
      break;
    case Btn::Off:
      p.rect_filled(rect.translate(0, 6), r, rgb(20, 27, 64));
      p.rect_filled(rect, r, rgb(38, 49, 105));
      p.rect_stroke(rect, r, 2, rgb(58, 74, 140));
      fg = col::kSoft;
      break;
    case Btn::Danger:
      p.rect_filled(rect, r, hov ? rgb(200, 70, 70) : rgb(160, 52, 52));
      break;
  }
  const float lift = (h.held && raised) ? 2.0f : 0.0f;
  if (raised) {
    const Rect face = rect.translate(0, lift);
    if (kind == Btn::Go) p.glow(rect, r, rgba(52, 199, 89, hov ? 120 : 80), 36);
    p.rect_filled(rect.translate(0, kind == Btn::Go ? 7.0f : 5.0f), r, edge);
    const ImU32 t = hov ? mix(top, IM_COL32_WHITE, 0.15f) : top;
    const ImU32 b = hov ? mix(bottom, IM_COL32_WHITE, 0.12f) : bottom;
    p.gradient_rrect(face, r, t, b);
    if (kind == Btn::Go) p.rect_stroke(face, r, 3, col::kGoBorder);
  }
  // a label wider than the button shrinks (down to 75 %), then gets an ellipsis
  const float room = rect.w() - (icon ? size * 0.9f + 10 : 0.0f) - 20;
  if (!text.empty()) {
    const float w0 = p.measure(heavy_face(size), size, text).x;
    if (w0 > room) {
      const float floor_size = size * 0.75f;
      size = std::max(floor_size, size * room / w0);
      // [3.6 J-CILA-UI] the glyphs are rasterised at whole pixels, so the proportional size can still measure a little wider than the room
      // ("LAN sunucusunu kap…" at 1280x720): step down in half points until it fits or the 75 % floor is reached
      while (size - 0.5f >= floor_size && p.measure(heavy_face(size), size, text).x > room) size -= 0.5f;
    }
  }
  const Face f = heavy_face(size);
  std::string label(text);
  if (!label.empty() && p.measure(f, size, label).x > room) label = p.fit(label, f, size, room);
  text = label;
  const float tw = text.empty() ? 0.0f : p.measure(f, size, text).x;
  const float isz = size * 0.9f;
  const float iw = icon ? (isz + (text.empty() ? 0.0f : 10.0f)) : 0.0f;
  const float total = tw + iw;
  const float x0 = rect.cx() - total * 0.5f;
  const float cy = rect.cy() + lift;
  if (icon) paint_icon(p, ImVec2(x0 + isz * 0.5f, cy), *icon, isz, fg);
  if (!text.empty()) {
    if (kind == Btn::Go) p.text(ImVec2(x0 + iw, cy + 3), Align::LeftCenter, f, size, col::kGoEdge, text);
    p.text(ImVec2(x0 + iw, cy), Align::LeftCenter, f, size, fg, text);
  }
  if (h.focused) focus_ring(c, rect, r);
  return h;
}

Hit icon_button(Ctx& c, const Rect& r, const char* id, Icon icon) {
  Hit h = hit(c, r, id);
  c.p.rect_filled(r, 12, (h.hovered || h.focused) ? col::kRowHover : col::kRow);
  c.p.rect_stroke(r, 12, 2, col::kPanelBorder);
  paint_icon(c.p, r.center(), icon, r.h() * 0.5f, col::kText);
  if (h.focused) focus_ring(c, r, 12);
  return h;
}

int segmented(Ctx& c, const Rect& r, const char* id, const std::vector<std::string_view>& labels, int selected, bool enabled) {
  return segmented(c, r, id, labels, selected, enabled, 0u);
}

int segmented(Ctx& c, const Rect& r, const char* id, const std::vector<std::string_view>& labels, int selected, bool enabled,
              uint32_t disabled_mask) {
  const Painter& p = c.p;
  p.rect_filled(r, 14, col::kField);
  p.rect_stroke(r, 14, 2, col::kPanelBorder);
  const int n = std::max<int>(1, int(labels.size()));
  const Rect inner = r.shrink(5);
  const float w = inner.w() / float(n);
  int out = -1;
  ImGui::PushID(id);
  g_hit_prefix = id;
  for (int i = 0; i < n; ++i) {
    const Rect cell = Rect::xywh(inner.x0 + w * float(i), inner.y0, w, inner.h());
    char sid[16];
    std::snprintf(sid, sizeof sid, "seg%d", i);
    const bool on = enabled && (i >= 32 || (disabled_mask & (1u << unsigned(i))) == 0);   // [AND-15] a greyed cell
    const Hit h = hit(c, cell, sid, on);
    const bool sel = i == selected;
    if (sel) p.rect_filled(cell, 10, on ? col::kAccent : fade(col::kAccent, 0.55f));
    else if (h.hovered) p.rect_filled(cell, 10, col::kRowHover);
    p.text(cell.center(), Align::CenterCenter, Face::Bold, 15.5f, sel ? col::kOnAccent : (on ? col::kText : col::kMuted),
           p.fit(labels[size_t(i)], Face::Bold, 15.5f, cell.w() - 8));
    if (h.focused) focus_ring(c, cell, 10);
    if (h.clicked) out = i;
  }
  g_hit_prefix = nullptr;
  ImGui::PopID();
  return out;
}

// [3.6 C-PAY-ODA] (widgets.h)
float segmented_fit_need(const Ctx& c, const std::vector<std::string_view>& labels) {
  float need = 10.0f;
  for (std::string_view l : labels) need += c.p.measure(Face::Bold, 15.5f, l).x + 14.0f;
  return need;
}
int segmented_fit(Ctx& c, const Rect& r, const char* id, const std::vector<std::string_view>& labels, int selected, float min_cell) {
  const Painter& p = c.p;
  p.rect_filled(r, 14, col::kField);
  p.rect_stroke(r, 14, 2, col::kPanelBorder);
  const int n = std::max<int>(1, int(labels.size()));
  const Rect inner = r.shrink(5);
  std::vector<float> w(size_t(n), 0.0f);
  float sum = 0.0f;
  if (min_cell * float(n) > inner.w()) min_cell = 0.0f;   // cannot hold: as the labels need
  for (int i = 0; i < n && i < int(labels.size()); ++i)
    sum += (w[size_t(i)] = std::max(min_cell, p.measure(Face::Bold, 15.5f, labels[size_t(i)]).x + 14.0f));
  if (min_cell > 0.0f && sum > inner.w()) {   // the widest label gives up what is missing first, so the small cells keep min_cell
    auto widest = std::max_element(w.begin(), w.end());
    const float take = std::min(sum - inner.w(), *widest - min_cell);
    *widest -= take;
    sum -= take;
  }
  const float extra = (inner.w() - sum) / float(n);   // negative when even the labels do not fit: every cell gives up the same
  int out = -1;
  ImGui::PushID(id);
  g_hit_prefix = id;
  float x = inner.x0;
  for (int i = 0; i < n; ++i) {
    const float cw = std::max(8.0f, w[size_t(i)] + extra);
    const Rect cell = Rect::xywh(x, inner.y0, cw, inner.h());
    x += cw;
    char sid[16];
    std::snprintf(sid, sizeof sid, "seg%d", i);
    const Hit h = hit(c, cell, sid, true);
    const bool sel = i == selected;
    if (sel) p.rect_filled(cell, 10, col::kAccent);
    else if (h.hovered) p.rect_filled(cell, 10, col::kRowHover);
    p.text(cell.center(), Align::CenterCenter, Face::Bold, 15.5f, sel ? col::kOnAccent : col::kText,
           p.fit(i < int(labels.size()) ? labels[size_t(i)] : std::string_view(), Face::Bold, 15.5f, cell.w() - 8));
    if (h.focused) focus_ring(c, cell, 10);
    if (h.clicked) out = i;
  }
  g_hit_prefix = nullptr;
  ImGui::PopID();
  return out;
}

int segmented_rows(Ctx& c, const Rect& r, float row_h, float gap, const char* id, const std::vector<std::string_view>& labels,
                   int selected, float* height) {
  const int n = std::max<int>(1, int(labels.size()));
  float widest = 0.0f;
  for (std::string_view l : labels) widest = std::max(widest, c.p.measure(Face::Bold, 15.5f, l).x);
  // segmented(): cells share r.shrink(5); a label is fitted to its cell minus 8 points. Keep 6 more as breathing room.
  int rows = 1;
  // [3.6 J-CILA-UI] up to seven rows (was three): Hakkında's twelve to fourteen tabs on a 360-dp phone (two a row) were cut to three letters
  while (rows < 7 && rows < n && widest > (r.w() - 10.0f) / float((n + rows - 1) / rows) - 14.0f) ++rows;
  int out = -1;
  int start = 0;
  for (int k = 0; k < rows; ++k) {
    const int count = (n - start + (rows - k) - 1) / (rows - k);   // even split, the longer rows first
    const std::vector<std::string_view> part(labels.begin() + start, labels.begin() + std::min<int>(n, start + count));
    char rid[64];
    if (k == 0) std::snprintf(rid, sizeof rid, "%s", id);
    else std::snprintf(rid, sizeof rid, "%s_r%d", id, k);
    const Rect row = Rect::xywh(r.x0, r.y0 + float(k) * (row_h + gap), r.w(), row_h);
    const int sel = (selected >= start && selected < start + count) ? selected - start : -1;
    const int got = segmented(c, row, rid, part, sel);
    if (got >= 0) out = start + got;
    start += count;
  }
  if (height) *height = float(rows) * row_h + float(rows - 1) * gap;
  return out;
}

bool checkbox(Ctx& c, const Rect& r, const char* id, bool value, std::string_view label) {
  const Painter& p = c.p;
  const Hit h = hit(c, r, id);
  const Rect box = Rect::xywh(r.x0, r.cy() - 11, 22, 22);
  p.rect_filled(box, 6, value ? col::kAccent : col::kField);
  p.rect_stroke(box, 6, 2, value ? col::kAccent : (h.hovered ? col::kHoverBlue : col::kPanelBorder));
  if (value) paint_icon(p, box.center(), Icon::Check, 16, col::kOnAccent);
  p.text(ImVec2(box.x1 + 10, r.cy()), Align::LeftCenter, Face::Black, 15, col::kText, p.fit(label, Face::Black, 15, r.w() - 34));
  if (h.focused) focus_ring(c, r, 8);
  return h.clicked;
}

// [DPAD-1] a finger that went down on a slider and moved: it drags the slider only when it went sideways (and past 8 points); a vertical
// movement belongs to the scrolling list under it (touch_drag_scroll), so scrolling the Tab menu or a phone board never moves the volume
bool touch_drag_is_horizontal(float S) {
  const ImGuiIO& io = ImGui::GetIO();
  const float dx = std::fabs(io.MousePos.x - io.MouseClickedPos[0].x), dy = std::fabs(io.MousePos.y - io.MouseClickedPos[0].y);
  return dx > 8.0f * S && dx >= dy;
}

// ── task E: the volume slider ──

int claim_left_right() {
  if (state().prewarm) return 0;
  const ImGuiID id = ImGui::GetItemID();
  if (id == 0 || !ImGui::IsItemFocused()) return 0;
  g_grid_lr_claimed = id;   // [DPAD-1] nav_frame_end: left / right stay here
  static const ImGuiKey kLeft[] = {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft};
  static const ImGuiKey kRight[] = {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight};
  int steps = 0;
  for (int i = 0; i < 3; ++i) {
    // [W5-CILAUI] Q-2: a host that turns the left stick into D-pad keys (ui/stick_nav.h) sends both at once; the stick key
    // then counts for nothing while its D-pad key is down, so one push is one step
    const bool stick_is_dpad_l = i == 2 && ImGui::IsKeyDown(ImGuiKey_GamepadDpadLeft);
    const bool stick_is_dpad_r = i == 2 && ImGui::IsKeyDown(ImGuiKey_GamepadDpadRight);
    // the owner set here holds from the next frame on (ImGui moves OwnerNext to OwnerCurr at NewFrame, before its nav
    // reads the keys with "no owner"), so while the item keeps the focus, left/right never reach the nav
    if (!stick_is_dpad_l && ImGui::IsKeyPressed(kLeft[i], ImGuiInputFlags_Repeat, id)) --steps;
    if (!stick_is_dpad_r && ImGui::IsKeyPressed(kRight[i], ImGuiInputFlags_Repeat, id)) ++steps;
    ImGui::SetKeyOwner(kLeft[i], id);
    ImGui::SetKeyOwner(kRight[i], id);
  }
  return steps;
}

// [DPAD-1] D-10: a pad stop for a scrolling pane
bool scroll_stop(Ctx& cc, const Rect& pane, const char* id, float step) {
  const float S = cc.p.S;
  const float sy = ImGui::GetScrollY();
  // the pane's visible rectangle: the child scrolls its content, so the stop follows the scroll offset and stays where it is on screen
  hit(cc, Rect::xywh(pane.x0, pane.y0 + sy / S, pane.w(), pane.h()), id);
  if (state().prewarm || !ImGui::IsItemFocused()) return false;
  const ImGuiID item = ImGui::GetItemID();
  const bool can_up = sy > 0.5f, can_down = sy < ImGui::GetScrollMaxY() - 0.5f;
  g_scroll_claim = ScrollClaim{item, can_up, can_down};
  int steps = 0;
  if (can_up && (ImGui::IsKeyPressed(ImGuiKey_UpArrow, ImGuiInputFlags_Repeat, item) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadUp, ImGuiInputFlags_Repeat, item))) --steps;
  if (can_down && (ImGui::IsKeyPressed(ImGuiKey_DownArrow, ImGuiInputFlags_Repeat, item) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown, ImGuiInputFlags_Repeat, item))) ++steps;
  // the owner set here holds from the next frame on (see claim_left_right), only for the directions that can still scroll
  if (can_up) {
    ImGui::SetKeyOwner(ImGuiKey_UpArrow, item);
    ImGui::SetKeyOwner(ImGuiKey_GamepadDpadUp, item);
  }
  if (can_down) {
    ImGui::SetKeyOwner(ImGuiKey_DownArrow, item);
    ImGui::SetKeyOwner(ImGuiKey_GamepadDpadDown, item);
  }
  if (steps != 0) ImGui::SetScrollY(std::clamp(sy + float(steps) * step * S, 0.0f, ImGui::GetScrollMaxY()));
  return true;
}

std::string percent_text(const Ctx& c, int value, int max) {
  char b[16];
  std::snprintf(b, sizeof b, c.lang == Lang::En ? "%d%%" : "%%%d", std::clamp(value, 0, max));
  return b;
}

int volume_step(int value, int steps, int max) { return std::clamp((std::clamp(value, 0, max) + 2) / 5 * 5 + 5 * steps, 0, max); }

void paint_level_bar(const Painter& p, const Rect& track, int value, bool dim, bool hot, int max) {
  const float t = float(std::clamp(value, 0, max)) / float(max);
  const float cy = track.cy();
  const Rect groove = Rect{track.x0, cy - 5, track.x1, cy + 5};
  p.rect_filled(groove, 5, rgb(30, 40, 92));
  p.rect_stroke(groove, 5, 1.5f, col::kPanelBorder);
  const ImU32 fill = dim ? col::kGreyDot : col::kAccent;
  const float x = groove.x0 + groove.w() * t;
  if (t > 0.0f) p.rect_filled(Rect{groove.x0, groove.y0, std::max(x, groove.x0 + 10), groove.y1}, 5, fill);
  if (max > 100) {   // [v3-voice2] where 100 % is: a short bright tick across the groove
    const float x100 = groove.x0 + groove.w() * (100.0f / float(max));
    p.line(ImVec2(x100, groove.y0 - 5), ImVec2(x100, groove.y1 + 5), 2.0f, dim ? col::kGreyDot : col::kSoft);
  }
  p.circle_filled(ImVec2(x, cy + 2), 12, col::kBg);
  p.circle_filled(ImVec2(x, cy), 11, hot ? col::kText : (dim ? col::kMuted : rgb(240, 244, 255)));
  p.circle_stroke(ImVec2(x, cy), 11, 2.5f, dim ? col::kGreyDot : col::kAccentEdge);
}

int slider(Ctx& c, const Rect& r, const char* id, int value, bool dim, bool default_focus, int max) {
  const Painter& p = c.p;
  const Hit h = hit(c, r, id, true, default_focus);
  int v = std::clamp(value, 0, max);
  const int steps = (c.modal || state().prewarm) ? 0 : claim_left_right();
  if (ImGui::IsItemFocused()) g_grid_lr_claimed = ImGui::GetItemID();   // [W5-CILAUI] nav_frame_end: left / right stay here
  const float value_w = p.measure(Face::Black, 17, percent_text(c, max, max)).x + 8;
  const Rect track = Rect{r.x0 + 26, r.y0, r.x1 - 22 - value_w - 12, r.y1};
  if (steps != 0) v = volume_step(v, steps, max);
  const ImGuiIO& io = ImGui::GetIO();
  const bool touch = io.MouseSource == ImGuiMouseSource_TouchScreen;
  if (h.held && ImGui::IsMouseDown(ImGuiMouseButton_Left) && track.w() > 1 && (!touch || touch_drag_is_horizontal(p.S))) {
    const float mx = p.to_design_x(io.MousePos.x);
    v = int(std::lround(std::clamp((mx - track.x0) / track.w(), 0.0f, 1.0f) * float(max / 5))) * 5;
  } else if (touch && h.clicked && track.w() > 1) {   // [DPAD-1] a finger's tap sets the value where it lay (a vertical drag starting here scrolls the list instead)
    const float mx = p.to_design_x(io.MouseClickedPos[0].x);
    v = int(std::lround(std::clamp((mx - track.x0) / track.w(), 0.0f, 1.0f) * float(max / 5))) * 5;
  }
  const bool hot = h.hovered || h.focused || h.held;
  p.rect_filled(r, 14, col::kField);
  p.rect_stroke(r, 14, 2, hot ? col::kHoverBlue : col::kPanelBorder);
  paint_level_bar(p, track, v, dim, hot, max);
  p.text(ImVec2(r.x1 - 18, r.cy()), Align::RightCenter, Face::Black, 17, dim ? col::kMuted : col::kText, percent_text(c, v, max));
  if (h.focused) focus_ring(c, r, 14);
  return v != std::clamp(value, 0, max) ? v : -1;
}

// ── text fields ──

namespace {

int utf8_count(const char* s) {
  int n = 0;
  for (; *s; ++s) n += ((unsigned char)*s & 0xC0) != 0x80;
  return n;
}

struct FieldCb {
  int max_chars;
};

int field_callback(ImGuiInputTextCallbackData* d) {
  const FieldCb* cb = static_cast<const FieldCb*>(d->UserData);
  if (d->EventFlag == ImGuiInputTextFlags_CallbackEdit && cb->max_chars > 0 && utf8_count(d->Buf) > cb->max_chars) {
    int n = 0, i = 0;
    for (; i < d->BufTextLen; ++i) {
      if (((unsigned char)d->Buf[i] & 0xC0) != 0x80) {
        if (n == cb->max_chars) break;
        ++n;
      }
    }
    d->DeleteChars(i, d->BufTextLen - i);
  }
  return 0;
}

void copy_to(UiState::Field& fd, const std::string& s) {
  std::snprintf(fd.buf.data(), fd.buf.size(), "%s", s.c_str());
}

// [v3.1 CILA2-SW] W1-G04-255: each text field's max_chars by its ImGui item id (a handful of fields, ids stable per label)
std::map<ImGuiID, int>& field_max_chars() {
  static std::map<ImGuiID, int> m;
  return m;
}

}  // namespace

int text_field_max_chars(unsigned int imgui_id) {
  const auto& m = field_max_chars();
  const auto it = m.find(static_cast<ImGuiID>(imgui_id));
  return it == m.end() ? 0 : std::max(0, it->second);
}

void set_field_text(const char* field_id, const std::string& text) {
  auto& fd = state().fields[field_id];
  copy_to(fd, text);
}

FieldResult text_field(Ctx& c, const Rect& r, const char* field_id, const std::string& value, std::string_view hint, float size,
                       int max_chars, bool highlight, bool focus_now, bool numbers_only, bool password) {
  UiState& st = state();
  UiState::Field& fd = st.fields[field_id];
  FieldResult res;
  for (const UiTextOverride& o : c.in.text_overrides) {
    if (o.field == field_id && st.override_serial[o.field] != o.serial && !st.prewarm) {
      st.override_serial[o.field] = o.serial;
      copy_to(fd, o.text);
      res.changed = true;
    }
  }
  if (!fd.active && fd.synced != value) {
    copy_to(fd, value);
    fd.synced = value;
  }
  const Painter& p = c.p;
  p.rect_filled(r, 14, col::kField);

  const FaceInfo& fi = face(Face::Bold);
  const float spx = std::max(1.0f, std::round(size * fi.k * p.S));
  if (g_record_sizes) g_used_sizes.insert(std::make_pair(int(Face::Bold), spx));
  const float cy_px = p.px(0, r.cy()).y;
  const float text_top = cy_px - (fi.asc - fi.cap * 0.5f) * size * p.S;
  const float top_px = p.px(0, r.y0).y;
  const float pad_y = std::max(0.0f, text_top - top_px);
  ImGui::PushFont(fi.font, spx);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(14 * p.S, pad_y));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Text, col::kText);
  ImGui::PushStyleColor(ImGuiCol_TextDisabled, rgb(120, 130, 170));
  ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, rgba(150, 110, 20, 200));
  ImGui::SetCursorScreenPos(ImVec2(p.px(r.x0, 0).x, top_px));
  ImGui::SetNextItemWidth(r.w() * p.S);
  const std::string before(fd.buf.data());
  FieldCb cb{max_chars};
  ImGuiInputTextFlags flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackEdit;
  if (numbers_only) flags |= ImGuiInputTextFlags_CharsDecimal;
  if (password) flags |= ImGuiInputTextFlags_Password;   // [3.7 X-MASTER] a server password
  ImGui::BeginDisabled(c.modal);
  if (focus_now && !c.modal && !st.prewarm) ImGui::SetKeyboardFocusHere();
  char label[64];
  std::snprintf(label, sizeof label, "##field_%s", field_id);
  const std::string hint_s(hint);
  // [AND-KB] on a phone the Back key (Esc, host_loop.cpp maps Android's back to it) closes the field first and keeps what was typed;
  // only the next Back is a back. ImGui's own Esc would revert the text, so the field is let go of before it can see the key.
  if (ui_mobile_state().enabled && fd.active && !c.modal && !st.prewarm && ImGui::GetActiveID() == ImGui::GetID(label) &&
      ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
    ImGui::ClearActiveID();
    st.esc_closed_field = true;
  }
  res.submitted = ImGui::InputTextWithHint(label, hint_s.c_str(), fd.buf.data(), fd.buf.size(), flags, field_callback, &cb) && !st.prewarm;
  field_max_chars()[ImGui::GetItemID()] = max_chars;   // [v3.1 CILA2-SW] for the host keyboards (text_field_max_chars)
  res.active = ImGui::IsItemActive();
  res.deactivated = ImGui::IsItemDeactivated();
  if (res.active && !st.prewarm) {   // [AND-KB] the field the keyboard belongs to: ui.cpp's text-input step and the lift over the keyboard read it
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();   // where it really is (a scrolled list moves it)
    st.field_now = UiState::ActiveField{true, field_id, a.x, a.y, b.x, b.y, r.y0, r.y1};
  }
  note_focus(field_id);
  note_item(field_id, !c.modal);
  if (!c.modal) {   // [W5-CILAUI] a field is a pad target too (nav_frame_end, nav_link): the focus a link asked for
    nav_add(ImGui::GetItemID(), field_id);
    if (st.nav_target != 0 && ImGui::GetItemID() == st.nav_target && ImGui::GetFrameCount() > st.nav_target_frame && !st.prewarm) {
      take_nav_focus(st.nav_target);   // [DPAD-1]
      st.nav_target = 0;
    }
  }
  const bool focused = !res.active && ImGui::IsItemFocused() && nav_cursor_visible();
  ImGui::EndDisabled();
  ImGui::PopStyleColor(6);
  ImGui::PopStyleVar(2);
  ImGui::PopFont();
  fd.active = res.active;
  res.text = fd.buf.data();
  if (res.text != before) res.changed = true;
  if (st.prewarm) res.changed = false;
  const bool hot = res.active || highlight;
  p.rect_stroke(r, 14, hot ? 3.0f : 2.0f, hot ? col::kFocusPurple : col::kOutlineBlue);
  if (focused) focus_ring(c, r, 14);
  return res;
}

Rect chip(const Ctx& c, ImVec2 center, std::string_view text, ImU32 fg, ImU32 bg, std::optional<Icon> icon, float max_w) {
  const Painter& p = c.p;
  const float iw = icon ? 18.0f : 0.0f;
  float size = 13.5f;   // [3.7 T-CILASON 8] T2-2: "Out of the game" was wider than its seat card on a phone held sideways
  while (max_w > 0 && size > 9.0f && p.measure(Face::Bold, size, text).x + 20 + iw > max_w) size -= 0.5f;
  const float tw = p.measure(Face::Bold, size, text).x;
  const Rect r = Rect::center_size(center, tw + 20 + iw, 26);
  p.rect_filled(r, 13, bg);
  if (icon) paint_icon(p, ImVec2(r.x0 + 17, r.cy()), *icon, 14, fg);
  p.text(ImVec2(r.x0 + 10 + iw, r.cy()), Align::LeftCenter, Face::Bold, size, fg, text);
  return r;
}

// RV2-P9: a listen-only device (the Switch without a headset microphone) sends nothing, so it shows no open microphone.
// V3R-2: but a capture that is open or asked to open (mic_live) sends the next sound it hears, so it shows the mark even
// while can_talk is false (the Switch's jack looked empty, or 2 s of exact zeros).
bool open_mic_shown(const UiVoice& v) {
  return v.available && v.enabled && v.in_room && (v.can_talk || v.mic_live) && (v.always_on || v.gesture > 0.0f);
}

const char* open_mic_session_note(const Ctx& c, const UiVoice& v) {
  return v.always_on ? c.T("Şimdilik hep açık; sonraki açılışta bas-konuş.", "Always on for now; push-to-talk at the next start.")
                     : c.T("Şimdilik bas-konuş; sonraki açılışta hep açık.", "Push-to-talk for now; always on at the next start.");
}

namespace {

const char* open_mic_text(const Ctx& c) {
  return c.in.voice.always_on ? c.T("Mikrofon açık", "Mic open") : c.T("Hep açık…", "Always on…");
}

// the two short lines of the narrow strips' chip: the pill's text split at its first space
std::pair<std::string, std::string> open_mic_lines(const Ctx& c) {
  const std::string t = open_mic_text(c);
  const size_t sp = t.find(' ');
  if (sp == std::string::npos) return {t, std::string()};
  return {t.substr(0, sp), t.substr(sp + 1)};
}

constexpr float kTwoLineSize = 12.5f;

}  // namespace

float open_mic_pill_width(const Ctx& c) {
  if (!open_mic_shown(c.in.voice)) return 0.0f;
  return c.p.measure(Face::Black, 13.5f, open_mic_text(c)).x + 46;
}

float open_mic_anchor(const Ctx& c, float x, float cy, float max_w) {
  const float w = open_mic_pill_width(c);
  if (w <= 0.0f || w > max_w) return 0.0f;
  UiState& st = state();
  st.open_mic_anchored = true;
  st.open_mic_at = ImVec2(x, cy);
  st.open_mic_base = c.p.base;
  return w;
}

Rect open_mic_two_line_size(const Ctx& c) {
  const auto [a, b] = open_mic_lines(c);
  const float tw = std::max(c.p.measure(Face::Black, kTwoLineSize, a).x, c.p.measure(Face::Black, kTwoLineSize, b).x);
  return Rect{0, 0, std::max(56.0f, tw + 20), 64};
}

Rect paint_open_mic(const Ctx& c, float x, float cy, bool two_lines) {
  const UiVoice& v = c.in.voice;
  const Painter& p = c.p;
  Rect r;
  float rad;
  if (two_lines) {
    const Rect sz = open_mic_two_line_size(c);
    r = Rect::xywh(x - sz.w() / 2, cy - sz.h(), sz.w(), sz.h());
    rad = 16;
  } else {
    r = Rect::xywh(x, cy - 14, open_mic_pill_width(c), 28);
    rad = 14;
  }
  const bool sending = v.always_on && v.talking;
  p.rect_filled(r, rad, sending ? rgb(22, 101, 52) : col::kChipGreenBg);
  if (v.gesture > 0.0f) {   // the hold that toggles it: fills left to right in 0.5 s
    const float g = std::clamp(v.gesture, 0.0f, 1.0f);
    p.rect_filled(Rect{r.x0, r.y0, std::max(r.x0 + 2 * rad, r.x0 + r.w() * g), r.y1}, rad, with_alpha(col::kAccent, 0.45f));
  }
  const ImU32 mark = v.always_on ? col::kGreen : col::kAccent;
  p.rect_stroke(r, rad, 2, mark);
  if (two_lines) {
    const auto [a, b] = open_mic_lines(c);
    paint_icon(p, ImVec2(r.cx(), r.y0 + 15), Icon::Mic, 16, mark);
    p.text(ImVec2(r.cx(), r.y0 + 33), Align::CenterCenter, Face::Black, kTwoLineSize, col::kText, a);
    p.text(ImVec2(r.cx(), r.y0 + 49), Align::CenterCenter, Face::Black, kTwoLineSize, col::kText, b);
  } else {
    paint_icon(p, ImVec2(r.x0 + 18, r.cy()), Icon::Mic, 16, mark);
    p.text(ImVec2(r.x0 + 32, r.cy()), Align::LeftCenter, Face::Black, 13.5f, col::kText, open_mic_text(c));
  }
  return r;
}

void panel(const Ctx& c, const Rect& r, float radius) {
  c.p.rect_filled(r.translate(0, 8), radius, col::kPanelShadow);
  c.p.rect_filled(r, radius, col::kPanel);
  c.p.rect_stroke(r, radius, 2, col::kPanelBorder);
}

// ── the problem card ──

namespace {
constexpr float kPad = 22.0f;

struct CardLayout {
  float title_h, act_h, det_h, h;
  float title_size;   // [3.7 X-ODA H-245]
  bool det_visible, has_row, has_fix, has_recheck, has_main;   // [SEY-9] has_main: the yellow main button
  float row_h;
};

// [3.5 SURUM-BILDIRIM] a refusal because of another version (UiProblem::version_refusal) while an internet server announced a newer
// release than this app: the card's action gets the "Yeni sürüm var: 3.6 · <download line>" sentence (text only; the server's line was
// cleaned by app/ with app/latest_text.h). Height and drawing both go through here, so they always agree.
const UiProblem& with_update_hint(const Ctx& c, const UiProblem& pr, UiProblem* tmp) {
  const UiUpdate& u = c.in.update;
  if (!pr.version_refusal || !u.known) return pr;
  const std::string own = c.in.identity.build.empty() ? build_stamp_number() : c.in.identity.build;
  if (!update_is_newer(u.build, own)) return pr;
  *tmp = pr;
  const std::string tail = u.download.empty() ? std::string() : " \xC2\xB7 " + u.download;
  tmp->action.tr += " Yeni sürüm var: " + u.version + tail;
  tmp->action.en += " New version available: " + u.version + tail;
  return *tmp;
}

// [3.7 X-ODA H-245/H-246] the title's size and the height it reserves. A word wider than the title's column (the return card beside the
// seats of a small phone held sideways) was broken inside: the size steps down until the longest word fits. A progress card's title
// carries a percent: its height is the one of the longest percent ("100"), so "Vazgeç" does not move at 10 %.
void card_title(const Ctx& c, float width, const UiProblem& pr, float* size, float* height) {
  std::string t = c.T(pr.title);
  if (pr.progress >= 0) {
    const size_t end = t.find_last_of("0123456789");
    if (end != std::string::npos) {
      size_t from = end;
      while (from > 0 && t[from - 1] >= '0' && t[from - 1] <= '9') --from;
      t.replace(from, end - from + 1, "100");
    }
  }
  float longest = 0.0f;
  for (size_t at = 0; at < t.size();) {
    const size_t sp = std::min(t.find(' ', at), t.size());
    longest = std::max(longest, c.p.measure(Face::Display, 24, std::string_view(t).substr(at, sp - at)).x);
    at = sp + 1;
  }
  *size = longest > width ? std::max(16.0f, std::floor(24.0f * width / longest * 2.0f) / 2.0f) : 24.0f;
  *height = c.p.block_height(t, Face::Display, *size, width);
}

CardLayout layout_card(const Ctx& c, float w, const UiProblem& pr) {
  CardLayout L{};
  const float tw = w - 2 * kPad;
  card_title(c, tw - 70 - 30, pr, &L.title_size, &L.title_h);
  L.act_h = pr.action.empty() ? 0.0f : c.p.block_height(c.T(pr.action), Face::Bold, 16, tw);   // [3.6 A-ODA-EKRAN] a card with no explanation line has no empty line
  const bool has_detail = !pr.detail.empty();
  L.det_visible = has_detail && (pr.detail_always_visible || state().problem_detail_open);
  std::string det = pr.detail;
  if (pr.code == ProblemCode::BuildMismatch && (!pr.own_identity.empty() || !pr.room_identity.empty())) {
    det = std::string(c.T("Bu uygulama: ", "This app: ")) + pr.own_identity +
          (pr.room_identity.empty() ? std::string() : std::string(c.T("  ·  Oda: ", "  ·  Room: ")) + pr.room_identity) +
          (pr.detail.empty() ? std::string() : "\n" + pr.detail);
    L.det_visible = true;
  }
  L.det_h = c.p.block_height(det, Face::Mono, 13, tw - 28, 18);
  L.has_fix = pr.fix != FixKind::None;
  L.has_recheck = !pr.recheck_label.empty();   // track D: the BIOS cards' "Tekrar kontrol et"
  L.has_main = !pr.main_label.empty();   // [SEY-9]
  L.has_row = L.has_fix || L.has_recheck || L.has_main || (has_detail && !pr.detail_always_visible && pr.code != ProblemCode::BuildMismatch);
  L.row_h = (L.has_fix || L.has_recheck || L.has_main) ? 56.0f : 32.0f;
  if (c.f.mobile_small()) {   // [MUI-1] the buttons stack, every one a 48+ pt target
    const bool det_btn = has_detail && !pr.detail_always_visible && pr.code != ProblemCode::BuildMismatch;
    const int nb = (L.has_fix ? 1 : 0) + (L.has_recheck ? 1 : 0) + (L.has_main ? 1 : 0);
    L.row_h = float(nb) * 64.0f + (det_btn ? 48.0f : 0.0f) - (nb > 0 && !det_btn ? 8.0f : 0.0f);
  }
  float h = kPad + std::max(L.title_h, 52.0f) + 14 + L.act_h;
  if (pr.progress >= 0) h += 22;   // [SEY-9] the catch-up bar
  if (!pr.steps.empty()) h += 14 + 30;
  if (L.has_row) h += 18 + L.row_h;
  if (L.det_visible) h += 16 + L.det_h + 22;
  L.h = h + kPad;
  return L;
}

std::string detail_text(const Ctx& c, const UiProblem& pr) {
  if (pr.code == ProblemCode::BuildMismatch && (!pr.own_identity.empty() || !pr.room_identity.empty())) {
    return std::string(c.T("Bu uygulama: ", "This app: ")) + pr.own_identity +
           (pr.room_identity.empty() ? std::string() : std::string(c.T("  ·  Oda: ", "  ·  Room: ")) + pr.room_identity) +
           (pr.detail.empty() ? std::string() : "\n" + pr.detail);
  }
  return pr.detail;
}
}  // namespace

float problem_card_height(const Ctx& c, float w, const UiProblem& pr_in) {
  UiProblem tmp;
  return layout_card(c, w, with_update_hint(c, pr_in, &tmp)).h;
}

float problem_card(Ctx& c, ImVec2 tl, float w, const UiProblem& pr_in, bool default_focus) {
  UiProblem tmp;
  const UiProblem& pr = with_update_hint(c, pr_in, &tmp);   // [3.5 SURUM-BILDIRIM]
  const Painter& p = c.p;
  const CardLayout L = layout_card(c, w, pr);
  const float tw = w - 2 * kPad;
  const Rect rect = Rect::xywh(tl.x, tl.y, w, L.h);
  // [SEY-9] a notice card (the spectator's waiting / catch-up / question cards) is blue with an eye, not a red error
  p.rect_filled(rect, 18, pr.notice ? rgb(24, 34, 78) : col::kErrorBg);
  p.rect_stroke(rect, 18, 2, pr.notice ? col::kHoverBlue : col::kErrorBorder);
  const Rect badge = Rect::xywh(rect.x0 + kPad, rect.y0 + kPad, 52, 52);
  p.rect_filled(badge, 14, pr.notice ? rgb(40, 84, 190) : col::kRed);
  const bool bios = pr.code == ProblemCode::BiosMissing || pr.code == ProblemCode::BiosInvalid;
  paint_icon(p, badge.center(), pr.notice ? Icon::Eye : pr.code == ProblemCode::InternetDown ? Icon::Globe : (bios ? Icon::Lock : Icon::Shield), 26, col::kText);
  const float ty = std::max(badge.cy() - L.title_h * 0.5f, rect.y0 + kPad);
  p.text_block(ImVec2(badge.x1 + 18, ty), c.T(pr.title), Face::Display, L.title_size, col::kText, tw - 70 - 30);
  float y = rect.y0 + kPad + std::max(L.title_h, 52.0f) + 14;
  p.text_block(ImVec2(rect.x0 + kPad, y), c.T(pr.action), Face::Bold, 16, col::kText, tw);
  y += L.act_h;
  if (pr.progress >= 0) {   // [SEY-9] the catch-up bar
    const Rect bar = Rect::xywh(rect.x0 + kPad, y + 10, tw, 8);
    p.rect_filled(bar, 4, rgb(12, 18, 48));
    const float f = std::clamp(pr.progress, 0.0f, 1.0f);
    if (f > 0.01f) p.rect_filled(Rect::xywh(bar.x0, bar.y0, std::max(8.0f, bar.w() * f), bar.h()), 4, col::kHoverBlue);
    y += 22;
  }
  if (!pr.steps.empty()) {
    y += 14;
    float x = rect.x0 + kPad;
    for (size_t k = 0; k < pr.steps.size(); ++k) {
      const std::string& st = c.T(pr.steps[k]);
      const float cw = p.measure(Face::Black, 14, st).x + 24;
      if (x + cw > rect.x1 - kPad) break;
      const Rect cr = Rect::xywh(x, y, cw, 30);
      p.rect_filled(cr, 8, rgb(28, 12, 20));
      p.text(ImVec2(cr.x0 + 12, cr.cy()), Align::LeftCenter, Face::Black, 14, col::kText, st);
      x = cr.x1 + 8;
      if (k + 1 < pr.steps.size()) {
        paint_icon(p, ImVec2(x + 6, cr.cy()), Icon::Chevron, 12, rgb(240, 214, 220));
        x += 20;
      }
    }
    y += 30;
  }
  ImGui::PushID("problem");
  const bool mob = c.f.mobile_small();   // [MUI-1]
  // [3.7 LK-N1] a card whose title or text wraps is tall: the cross (top right) is no pad stop from its buttons by the position rule
  // (it lands on the item above the card, and D-12 wants Up to reach the header). So the pad's Right from the LAST button of the row
  // goes to the cross (Left comes back, the opposite-key rule). A one-line card keeps the plain rule; the phone's stacked buttons too.
  const bool tall = !c.f.mobile_small() && (L.act_h > 30.0f || L.title_h > 40.0f);
  const bool det_btn = !pr.detail.empty() && !pr.detail_always_visible && pr.code != ProblemCode::BuildMismatch;
  const int last_btn = det_btn ? 3 : (L.has_recheck ? 2 : (L.has_fix ? 1 : 0));   // 0 main, 1 fix, 2 recheck, 3 detail
  auto right_to_cross = [&](int which) { if (tall && which == last_btn) nav_link(ImGuiDir_Right, "close"); };
  const Rect close = mob ? Rect::xywh(rect.x1 - 52, rect.y0 + 2, 48, 48) : Rect::center_size(ImVec2(rect.x1 - 26, rect.y0 + 26), 34, 34);
  const Hit ch = hit(c, close, "close", true, default_focus && !L.has_row);
  paint_icon(p, close.center(), Icon::Close, 18, (ch.hovered || ch.focused) ? col::kText : col::kMuted);
  if (ch.focused) focus_ring(c, close, 10);
  if (ch.clicked) c.emit(UiActionKind::ProblemDismiss);
  if (L.has_row) {
    y += 18;
    float x = rect.x0 + kPad;
    float my = y;   // [MUI-1] the next stacked row
    if (L.has_main) {   // [SEY-9] the yellow main button
      const std::string& lab = c.T(pr.main_label);
      const float bw = mob ? tw : p.measure(Face::Black, 21, lab).x + 60;
      if (button(c, mob ? Rect::xywh(x, my, bw, 56) : Rect::xywh(x, y, bw, 56), "main", Btn::Yellow, std::nullopt, lab, mob ? 19.0f : 21.0f, default_focus).clicked) {
        c.emit(UiActionKind::SpectateNow);
      }
      right_to_cross(0);
      x += bw + 24;
      my += 64;
    }
    if (L.has_fix) {
      const std::string& lab = c.T(pr.fix_label);
      const float bw = mob ? tw : p.measure(Face::Black, 21, lab).x + 80;
      if (button(c, mob ? Rect::xywh(x, my, bw, 56) : Rect::xywh(x, y, bw, 56), "fix", Btn::Yellow, Icon::External, lab, mob ? 19.0f : 21.0f, default_focus).clicked) {
        c.emit(UiActionKind::ProblemFix, int(pr.fix));
      }
      right_to_cross(1);
      x += bw + 24;
      my += 64;
    }
    if (L.has_recheck) {
      const std::string& lab = c.T(pr.recheck_label);
      const float bw = mob ? tw : p.measure(Face::Black, 19, lab).x + 70;
      const bool spect_btn = pr.recheck_emit >= 3;   // [SEY-9] no retry mark on the spectator's buttons
      if (button(c, mob ? Rect::xywh(rect.x0 + kPad, my, bw, 56) : Rect::xywh(x, y, bw, 56), "recheck", Btn::Outline,
                 spect_btn ? std::nullopt : std::optional<Icon>(Icon::Retry), lab, 19, default_focus && !L.has_fix && !L.has_main)
              .clicked) {
        c.emit(pr.recheck_emit == 1   ? UiActionKind::RejoinMatch
               : pr.recheck_emit == 2 ? UiActionKind::RejoinGiveUp
               : pr.recheck_emit == 3 ? UiActionKind::SpectateNext
               : pr.recheck_emit == 4 ? UiActionKind::SpectateStop
                                      : UiActionKind::BiosRecheck);
      }
      right_to_cross(2);
      x += bw + 24;
      my += 64;
    }
    if (!pr.detail.empty() && !pr.detail_always_visible && pr.code != ProblemCode::BuildMismatch) {
      const Rect dr = mob ? Rect::xywh(rect.x0 + kPad, my, 140, 48) : Rect::xywh(x, y + (L.row_h - 32) * 0.5f, 120, 32);
      const Hit dh = hit(c, dr, "detail", true, default_focus && !L.has_fix);
      paint_icon(p, ImVec2(dr.x0 + 8, dr.cy()), state().problem_detail_open ? Icon::ChevronUp : Icon::Chevron, 14, col::kMuted);
      p.text(ImVec2(dr.x0 + 22, dr.cy()), Align::LeftCenter, Face::Bold, 15, rgb(240, 214, 220), c.T("Ayrıntı", "Details"));
      if (dh.focused) focus_ring(c, dr, 8);
      if (dh.clicked) state().problem_detail_open = !state().problem_detail_open;
      right_to_cross(3);
    }
    y += L.row_h;
  }
  if (L.det_visible) {
    y += 16;
    const Rect dr = Rect::xywh(rect.x0 + kPad, y, tw, L.det_h + 22);
    p.rect_filled(dr, 10, rgb(36, 14, 24));
    p.rect_stroke(dr, 10, 1, rgb(90, 40, 56));
    p.text_block(ImVec2(dr.x0 + 14, dr.y0 + 11), detail_text(c, pr), Face::Mono, 13, col::kText, tw - 28, false, 18);
  }
  ImGui::PopID();
  return L.h;
}

// One chat line: the author in its seat colour, then the message wrapped after it (the first line is shorter by the
// author's width). Returns the height; draws only when `draw`.
float chat_line(const Painter& p, ImVec2 pos, const std::string& who, const std::string& msg, ImU32 who_col, float width, bool draw, float size,
                float lh) {
  const float ww = p.measure(Face::Black, size, who).x + 5;
  const float spx = size * face(Face::Bold).k * p.S;
  const char* s = msg.c_str();
  const char* end = s + msg.size();
  const char* e1 = face(Face::Bold).font->CalcWordWrapPosition(spx, s, end, std::max(10.0f, width - ww) * p.S);
  if (e1 == s && ww > width * 0.5f) e1 = s;  // a long author: the message starts on the next line
  if (draw) {
    p.text(pos, Align::LeftTop, Face::Black, size, who_col, who);
    p.text(ImVec2(pos.x + ww, pos.y), Align::LeftTop, Face::Bold, size, rgb(230, 234, 247), std::string_view(s, size_t(e1 - s)));
  }
  const char* rest = e1;
  while (rest < end && *rest == ' ') ++rest;
  float h = lh;
  if (rest < end) {
    const std::string_view tail(rest, size_t(end - rest));
    h += draw ? p.text_block(ImVec2(pos.x, pos.y + lh), tail, Face::Bold, size, rgb(230, 234, 247), width, false, lh)
              : p.block_height(tail, Face::Bold, size, width, lh);
  }
  return h;
}

bool back_pressed() {
  if (state().prewarm) return false;
  const ImGuiIO& io = ImGui::GetIO();
  if (io.WantTextInput) return false;
  const bool back = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
  if (back) state().sfx_back = true;   // [B1] ui.cpp turns it into the back sound (not in a match's own screen)
  return back;
}

}  // namespace blt2::ui
