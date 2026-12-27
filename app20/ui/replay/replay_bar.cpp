// app20/ui/replay/replay_bar.cpp -- the playback bar of a replay (task H). The DS picture stays as in a match, the players
// panel stays on the left (overlay::draw_players, from match.ram / match.roster as in a room), the bar takes the right
// side. A window whose side areas are too small for panels gets the narrow strips and a bar pill over the bottom of the
// DS picture (nothing is played by the user during a replay). Owner: task H. New Turkish strings are proposals.
#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>

#include "ui/overlay/overlay.h"
#include "ui/replay/replay_ui.h"
#include "ui/screens/mobile.h"
#include "ui/widgets.h"

namespace blt2::ui::replay {

namespace {

void emit(std::vector<ReplayAction>& out, ReplayActionKind k, int value = 0) {
  if (state().prewarm) return;
  ReplayAction a;
  a.kind = k;
  a.value = value;
  out.push_back(std::move(a));
}

std::string clock(uint32_t ms) {
  const uint32_t s = ms / 1000;
  char b[24];
  if (s >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", s / 3600, (s / 60) % 60, s % 60);
  else std::snprintf(b, sizeof b, "%u:%02u", s / 60, s % 60);
  return b;
}

int speed_index(int speed) { return speed >= 4 ? 2 : speed >= 2 ? 1 : 0; }

// the red "TEKRAR" pill with a play triangle; returns its rect
Rect replay_pill(const Ctx& c, ImVec2 left_center, float size) {
  const Painter& p = c.p;
  const char* t = c.T("TEKRAR", "REPLAY");
  const float w = p.measure(Face::Display, size, t).x + 46;
  const Rect r = Rect::xywh(left_center.x, left_center.y - size * 0.8f, w, size * 1.6f);
  p.rect_filled(r, r.h() / 2, col::kRed);
  paint_icon(p, ImVec2(r.x0 + 18, r.cy()), Icon::Play, size * 0.75f, col::kText);
  p.text(ImVec2(r.x0 + 32, r.cy()), Align::LeftCenter, Face::Display, size, col::kText, t);
  return r;
}

std::string round_text(const Ctx& c, const UiReplayPlayer& pl) {
  char b[48];
  if (pl.rounds > 0) std::snprintf(b, sizeof b, c.T("Tur %d/%d", "Round %d/%d"), std::max(1, pl.round), pl.rounds);
  else std::snprintf(b, sizeof b, c.T("Tur %d", "Round %d"), std::max(1, pl.round));
  return b;
}

void progress(const Painter& p, const Rect& r, const UiReplayPlayer& pl) {
  p.rect_filled(r, r.h() / 2, col::kField);
  const float k = pl.total_ms > 0 ? std::clamp(float(pl.t_ms) / float(pl.total_ms), 0.0f, 1.0f) : 0.0f;
  if (k > 0) p.rect_filled(Rect{r.x0, r.y0, r.x0 + std::max(r.h(), r.w() * k), r.y1}, r.h() / 2, col::kAccent);
}

// [3.6 I-EKRAN] The bar's content, shared by its three placements (the side panel, the strip over the DS picture, the phone
// panel / band): which buttons are live, their labels, the round, the clock, the status line, the speed cell; and the actions.
// The placements only place and size them. A control added here shows on all three.
struct BarView {
  bool live = false;             // not seeking, not over
  bool can_next = false;         // "Sonraki tur"
  bool can_prev = false;         // [DURUM-TEKRAR] "Önceki tur" (drawn only then: a file without a round before shows as before)
  bool last_round = false;       // the "Son tur" chip
  bool hl = false;               // [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» (a list exists: every room / Party file and server replay)
  const char* hl_text = "";
  bool clip = false;             // [3.7 P-KLIP] «Paylaş»: a short clip of the moment (drawn where the host can encode one)
  bool clip_live = false;        // not while fast-forwarding (the moment is not settled)
  const char* clip_text = "";
  const char* pause = "";        // Durdur / Devam
  std::optional<Icon> pause_icon;
  const char* next = "";
  const char* next_short = "";   // "Tur" (the phone band)
  const char* prev = "";         // [DURUM-TEKRAR]
  const char* prev_short = "";   // "Önceki" (the phone band)
  const char* exit = "";
  std::string round;             // "Tur 2/5"
  std::string clock;             // "1:12 / 4:30"
  std::string speed;             // "2×" when faster than 1×
  std::string status;            // "İleri sarılıyor…" / "Tekrar bitti" / "Tur 2/5  1:12 / 4:30"
  std::string strip;             // the strip's short line: "İleri sarılıyor…" / "Tur 2/5  1:12"
  int speed_sel = 0;
  bool seeking = false, ended = false;
  std::string seeking_text;      // [3.7 P-CILA4] "İleri sarılıyor…", with its percent when the end of the run is known
  const char* ended_text = "";
};
BarView bar_view(const Ctx& c, const UiReplayPlayer& pl) {
  BarView v;
  v.live = !pl.seeking && !pl.ended;
  v.can_next = pl.can_next_round && !pl.seeking;
  v.can_prev = pl.can_prev_round && !pl.seeking;
  v.last_round = pl.rounds > 0 && !pl.can_next_round && !pl.seeking;
  v.pause = pl.paused ? c.T("Devam", "Resume") : c.T("Durdur", "Pause");
  if (pl.paused) v.pause_icon = Icon::Play;
  v.next = c.T("Sonraki tur", "Next round");
  v.next_short = c.T("Tur", "Round");
  v.prev = c.T("Önceki tur", "Previous round");   // [DURUM-TEKRAR] new strings (owner's approval asked)
  v.prev_short = c.T("Önceki", "Previous");
  v.exit = c.T("Çık", "Exit");
  v.hl = pl.hl_state != 0;
  v.hl_text = c.T("Öne çıkan anlar", "Highlights");
  v.clip = pl.can_clip;   // [3.7 P-KLIP] owner's word «Paylaş» (5 Dec 2026); EN: ruling 426
  v.clip_live = pl.can_clip && !pl.seeking;
  v.clip_text = c.T("Paylaş", "Share");
  v.round = round_text(c, pl);
  v.clock = clock(pl.t_ms) + " / " + clock(pl.total_ms);
  if (pl.speed > 1 && !pl.seeking) {
    char sb[16];
    std::snprintf(sb, sizeof sb, "%d\xC3\x97", pl.speed);
    v.speed = sb;
  }
  v.seeking = pl.seeking;
  v.ended = pl.ended;
  v.seeking_text = c.T("İleri sarılıyor…", "Fast-forwarding…");
  if (pl.seeking && pl.seek_pct >= 0) v.seeking_text += " " + std::to_string(std::min(pl.seek_pct, 100)) + "%";
  v.ended_text = c.T("Tekrar bitti", "Replay over");
  v.status = pl.seeking ? v.seeking_text : pl.ended ? std::string(v.ended_text) : v.round + "  " + v.clock;
  v.strip = pl.seeking ? v.seeking_text : v.round + "  " + clock(pl.t_ms);
  v.speed_sel = speed_index(pl.speed);
  return v;
}
void bar_pause(std::vector<ReplayAction>& out, const BarView& v) {
  if (v.live) emit(out, ReplayActionKind::TogglePause);
}
void bar_next(std::vector<ReplayAction>& out, const BarView& v) {
  if (v.can_next) emit(out, ReplayActionKind::NextRound);
}
void bar_prev(std::vector<ReplayAction>& out, const BarView& v) {
  if (v.can_prev) emit(out, ReplayActionKind::PrevRound);
}
void bar_exit(std::vector<ReplayAction>& out) { emit(out, ReplayActionKind::Exit); }
void bar_hl(std::vector<ReplayAction>& out, const BarView& v) {   // [3.6 G-ONE-CIKAN-2]
  if (v.hl) emit(out, ReplayActionKind::HighlightsOpen);
}
void bar_clip(Ctx& c, const UiReplayPlayer& pl, std::vector<ReplayAction>& out, const BarView& v) {   // [3.7 P-KLIP]
  if (v.clip_live) clip_open(c, pl, out);   // [3.7 P-ANLAR] its settings window first (that one sends the clip)
}
// the speed cell (1× 2× 4×)
void bar_speed(Ctx& c, const Rect& r, const BarView& v, std::vector<ReplayAction>& out) {
  const int seg = segmented(c, r, "rp_speed", {"1\xC3\x97", "2\xC3\x97", "4\xC3\x97"}, v.speed_sel, v.live);
  if (seg >= 0 && v.live) emit(out, ReplayActionKind::SetSpeed, seg == 0 ? 1 : seg == 1 ? 2 : 4);
}

// [3.7 P-KLIP] the side panel's stack with «Paylaş» as a row of its own still fits (with the T-CILA1 K-5 badge offset when it applies)
bool clip_row_fits(const Ctx& c, const Rect& r, const BarView& v) {
  const float bh0 = c.f.compact ? 50.0f : 56.0f;
  const float need = 20 + 48 + 56 + 40 + 26 + 26 + 40 + (bh0 + 12) + (46 + 12) + bh0 + (v.can_prev ? bh0 + 12 : 0.0f) + (v.hl ? bh0 + 12 : 0.0f) +
                     (bh0 + 12) + 12 + bh0 + 18;
  return need + (c.in.settings.fps_counter_on ? 34.0f : 0.0f) <= r.h();
}

// the bar as a panel in the right side area
void bar_panel(Ctx& c, const Rect& r, const UiReplayPlayer& pl, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const BarView v = bar_view(c, pl);
  panel(c, r);
  const float x = r.x0 + 18, w = r.w() - 36;
  // [3.7 T-CILA7 T3-CIK] a short side panel (the 960x540 desktop minimum, 800x600 before ruling 361) whose stack does not fit: the
  // header lines and the buttons close up (tight), and if that is still too tall «Önceki tur» and «Sonraki tur» share one row
  // (pair). Çık then stays inside the panel. Every panel that already fitted is drawn exactly as before.
  const float bh0 = c.f.compact ? 50.0f : 56.0f;
  const float need0 = 20 + 48 + 56 + 40 + 26 + 26 + 40 + (bh0 + 12) + (46 + 12) + bh0 + (v.can_prev ? bh0 + 12 : 0.0f) + (v.hl ? bh0 + 12 : 0.0f) + 12 + bh0 + 18 +
                      (v.clip && clip_row_fits(c, r, v) ? bh0 + 12 : 0.0f);   // [3.7 P-KLIP]
  // the stack ends with Çık and an 18-point margin; the old layout let Çık eat into that margin (it moves down, never under the stack),
  // so a panel is tight only when Çık would come closer than 8 points to the panel's bottom edge (or past it)
  const bool tight = need0 - 10 > r.h();
  // tight sizes: header 20/48/56/40/26/26/40 -> 14/40/48/34/26/22/30, buttons 50 -> 42 with 8-point gaps, speed 46 -> 40, bottom 18 -> 12
  const float tbh = 42, tgap = 8;
  const float need_tight = 14 + 40 + 48 + 34 + 26 + 22 + 30 + (tbh + tgap) + (40 + tgap) + tbh + (v.can_prev ? tbh + tgap : 0.0f) + (v.hl ? tbh + tgap : 0.0f) +
                           tgap + tbh + 12;
  const bool pair = tight && v.can_prev && need_tight > r.h();
  float y = r.y0 + (tight ? 14 : 20);
  // [3.7 T-CILA1 K-5] a narrow side panel (a 4:3 window) with the FPS counter on: the counter's badge sits in the panel's top-right corner
  // (overlay/fps.cpp) and touched the TEKRAR pill. The whole stack then starts 34 points lower, under the badge, when the window has
  // the height for it (the Çık button keeps its place at the bottom)
  float pill_size = 21.0f;
  {
    const float need = need0;
    const float text_w = p.measure(Face::Display, 21, c.T("TEKRAR", "REPLAY")).x;
    const float pill_w = text_w + 46;
    const float badge_w = p.measure(Face::Black, 14, "100,0 FPS").x + 26;   // the widest the badge gets
    const bool clash = c.in.settings.fps_counter_on && x + pill_w + 4 > r.x1 - 12 - badge_w;
    if (clash && need + 34 <= r.h()) y += 34;
    else if (clash && text_w > 0.0f) {
      // [T-CILA3 K-5] too short for the 34 points: the pill gets smaller (down to the 13 of the narrow bar) until it ends left of the
      // badge; the stack keeps its place
      pill_size = std::clamp((r.x1 - 12 - badge_w - 4 - x - 46) / text_w * 21.0f, 13.0f, 21.0f);
    }
  }
  replay_pill(c, ImVec2(x, y + 16), pill_size);
  y += tight ? 40 : 48;
  p.text(ImVec2(x, y + 10), Align::LeftCenter, Face::Black, 18, col::kText,
         p.fit(pl.room_name.empty() ? std::string(c.T("Adsız oda", "Unnamed room")) : pl.room_name, Face::Black, 18, w));
  if (!pl.when.empty()) p.text(ImVec2(x, y + (tight ? 31 : 34)), Align::LeftCenter, Face::Bold, 14.5f, col::kMuted, p.fit(pl.when, Face::Bold, 14.5f, w));
  y += tight ? 48 : 56;
  const Rect rt = p.text(ImVec2(x, y + 14), Align::LeftCenter, Face::Display, 26, col::kText, v.round);
  if (v.last_round) {
    chip(c, ImVec2(rt.x1 + 12 + (p.measure(Face::Bold, 13.5f, c.T("Son tur", "Last round")).x + 20) / 2, y + 14), c.T("Son tur", "Last round"),
         col::kYellow, col::kChipYellowBg, std::nullopt);
  }
  y += tight ? 34 : 40;
  p.text(ImVec2(x, y + 10), Align::LeftCenter, Face::Black, 16, col::kSoft, v.clock);
  if (!v.speed.empty()) p.text(ImVec2(x + w, y + 10), Align::RightCenter, Face::Black, 16, col::kAccent, v.speed);
  y += 26;
  progress(p, Rect::xywh(x, y, w, 10), pl);
  y += tight ? 22 : 26;
  if (v.seeking) {
    paint_spinner(p, ImVec2(x + 9, y + 12), 8, c.time(), col::kAccent);
    p.text(ImVec2(x + 26, y + 12), Align::LeftCenter, Face::Bold, 16, col::kSoft, p.fit(v.seeking_text, Face::Bold, 16, w - 26));
  } else if (v.ended) {
    paint_icon(p, ImVec2(x + 9, y + 12), Icon::Check, 16, col::kGreen);
    p.text(ImVec2(x + 26, y + 12), Align::LeftCenter, Face::Bold, 16, col::kSoft, v.ended_text);
  }
  y += tight ? 30 : 40;
  // controls
  const float bh = tight ? tbh : bh0, gap = tight ? tgap : 12.0f;
  if (button(c, Rect::xywh(x, y, w, bh), "rp_pause", v.live ? Btn::Yellow : Btn::Off, v.pause_icon, v.pause, 21, v.live).clicked) bar_pause(out, v);
  y += bh + gap;
  bar_speed(c, Rect::xywh(x, y, w, tight ? 40.0f : 46.0f), v, out);
  y += (tight ? 40.0f : 46.0f) + gap;
  if (pair) {   // [T-CILA7 T3-CIK] «Önceki tur» on the left, «Sonraki tur» on the right, the labels without their icons
    // the row is shared by the labels' widths ("Previous round" is longer than "Next round"), each half at least a third of it
    const float lp = p.measure(heavy_face(17), 17, v.prev).x, ln = p.measure(heavy_face(17), 17, v.next).x;
    const float hw = std::clamp((w - gap) * lp / std::max(1.0f, lp + ln), (w - gap) / 3, (w - gap) * 2 / 3);
    if (button(c, Rect::xywh(x, y, hw, bh), "rp_prev", Btn::Nav, std::nullopt, v.prev, 17).clicked) bar_prev(out, v);
    if (button(c, Rect::xywh(x + hw + gap, y, w - gap - hw, bh), "rp_next", v.can_next ? Btn::Nav : Btn::Off, std::nullopt, v.next, 17,
               !v.live && v.can_next).clicked)
      bar_next(out, v);
  } else {
    if (button(c, Rect::xywh(x, y, w, bh), "rp_next", v.can_next ? Btn::Nav : Btn::Off, Icon::Chevron, v.next, 19, !v.live && v.can_next).clicked)
      bar_next(out, v);
    if (v.can_prev) {   // [DURUM-TEKRAR]
      y += bh + gap;
      if (button(c, Rect::xywh(x, y, w, bh), "rp_prev", Btn::Nav, Icon::Back, v.prev, 19).clicked) bar_prev(out, v);
    }
  }
  // [3.7 P-KLIP] «Paylaş»: a row of its own where the panel has the height for it; else an icon at the end of «Öne çıkan anlar»'s
  // row (as on a phone), or, with no such row, half of Çık's row
  const bool clip_row = v.clip && clip_row_fits(c, r, v);
  const bool clip_in_hl = v.clip && !clip_row && v.hl;
  if (v.hl) {   // [3.6 G-ONE-CIKAN-2]
    y += bh + gap;
    const float hw = clip_in_hl ? w - bh - gap : w;
    if (button(c, Rect::xywh(x, y, hw, bh), "rp_hl", Btn::Nav, Icon::Tag, v.hl_text, 19).clicked) bar_hl(out, v);
    if (clip_in_hl && button(c, Rect::xywh(x + w - bh, y, bh, bh), "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, "", 19).clicked)
      bar_clip(c, pl, out, v);
  }
  if (clip_row) {
    y += bh + gap;
    if (button(c, Rect::xywh(x, y, w, bh), "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, v.clip_text, 19).clicked) bar_clip(c, pl, out, v);
  }
  // Çık sits at the bottom of the panel
  const float ey = std::max(y + bh + gap, r.y1 - (tight ? 12.0f : 18.0f) - bh);
  if (v.clip && !clip_row && !clip_in_hl) {
    const float hw = (w - gap) / 2;
    if (button(c, Rect::xywh(x, ey, hw, bh), "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, v.clip_text, 17).clicked) bar_clip(c, pl, out, v);
    if (button(c, Rect::xywh(x + hw + gap, ey, hw, bh), "rp_exit", Btn::Nav, Icon::Exit, v.exit, 17, !v.live && !v.can_next).clicked) bar_exit(out);
    return;
  }
  if (button(c, Rect::xywh(x, ey, w, bh), "rp_exit", Btn::Nav, Icon::Exit, v.exit, 19, !v.live && !v.can_next).clicked) bar_exit(out);
}

// the bar as a pill over the bottom of the DS picture (windows without side room)
void bar_strip(Ctx& c, const Rect& ds, const UiReplayPlayer& pl, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const BarView v = bar_view(c, pl);
  const float h = 56, w = std::min(ds.w() - 16, 520.0f);
  const Rect r = Rect::xywh(ds.cx() - w / 2, ds.y1 - h - 10, w, h);
  p.rect_filled(r, 18, rgba(11, 16, 48, 225));
  p.rect_stroke(r, 18, 2, col::kPanelBorder);
  float x = r.x0 + 8;
  const float by = r.y0 + 8, bh = h - 16;
  if (button(c, Rect::xywh(x, by, bh, bh), "rp_pause", v.live ? Btn::Yellow : Btn::Off, Icon::Play, "", 18, v.live).clicked) bar_pause(out, v);
  x += bh + 8;
  const float sw = std::min(150.0f, w * 0.3f);
  bar_speed(c, Rect::xywh(x, by, sw, bh), v, out);
  x += sw + 8;
  if (button(c, Rect::xywh(x, by, bh, bh), "rp_next", v.can_next ? Btn::Nav : Btn::Off, Icon::Chevron, "", 18).clicked) bar_next(out, v);
  x += bh + 8;
  if (v.can_prev) {   // [DURUM-TEKRAR]
    if (button(c, Rect::xywh(x, by, bh, bh), "rp_prev", Btn::Nav, Icon::Back, "", 18).clicked) bar_prev(out, v);
    x += bh + 8;
  }
  if (v.hl) {   // [3.6 G-ONE-CIKAN-2]
    if (button(c, Rect::xywh(x, by, bh, bh), "rp_hl", Btn::Nav, Icon::Tag, "", 18).clicked) bar_hl(out, v);
    x += bh + 8;
  }
  if (v.clip) {   // [3.7 P-KLIP]
    if (button(c, Rect::xywh(x, by, bh, bh), "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, "", 18).clicked) bar_clip(c, pl, out, v);
    x += bh + 8;
  }
  const Rect exit_r = Rect::xywh(r.x1 - 8 - bh, by, bh, bh);
  if (button(c, exit_r, "rp_exit", Btn::Nav, Icon::Exit, "", 18).clicked) bar_exit(out);
  const float tw = exit_r.x0 - 8 - x;
  if (tw > 40) {
    p.text(ImVec2(x, r.cy() - 7), Align::LeftCenter, Face::Black, 14, col::kText, p.fit(v.strip, Face::Black, 14, tw));
    progress(p, Rect::xywh(x, r.cy() + 9, tw, 6), pl);
  }
}


// [MUI-1] the playback bar on the mobile layouts: portrait = a panel in the area the touch controller would take (a replay has no
// input), landscape = a stack in the right band. 48 pt controls everywhere.
void bar_mobile(Ctx& c, const overlay::Layout& L, const UiReplayPlayer& pl, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const BarView v = bar_view(c, pl);
  if (c.f.portrait()) {
    Rect r = L.touch;
    if (r.w() <= 0) r = Rect{0, c.f.h - 150.0f, c.f.w, c.f.h};
    r = Rect{r.x0 + 6, r.y0 + 8, r.x1 - 6, r.y1 - 10};
    p.rect_filled(r, 18, rgba(11, 16, 48, 225));
    p.rect_stroke(r, 18, 2, col::kPanelBorder);
    const float by = r.y1 - 10 - 48;
    const float bw = 48, g = 6;
    // [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar»: a labelled row between the progress line (ends at y0 + 50) and the speed cell
    // (by - 5) where the panel has room (412x915 and taller), else an icon in the header's right corner (360x800): the status
    // text and the progress line end before it, the row of buttons stays as it was
    const float hy = by - 6 - 48;
    const bool hl_row = v.hl && hy >= r.y0 + 52;
    const bool hl_corner = v.hl && !hl_row;
    // [3.7 P-KLIP] «Paylaş» goes where «Öne çıkan anlar» goes: the labelled row (as an icon at its right end when both are there), or
    // an icon in the header's corner (left of «Öne çıkan anlar»'s)
    const bool clip_row = v.clip && hy >= r.y0 + 52;
    const bool clip_corner = v.clip && !clip_row;
    const int corner_icons = (hl_corner ? 1 : 0) + (clip_corner ? 1 : 0);
    const float hdr_x1 = corner_icons > 0 ? r.x1 - 8 - corner_icons * (bw + 6) : r.x1;
    replay_pill(c, ImVec2(r.x0 + 12, r.y0 + 20), 13);
    p.text(ImVec2(hdr_x1 - 14, r.y0 + 20), Align::RightCenter, Face::Black, 14.5f, col::kText,
           p.fit(v.status, Face::Black, 14.5f, hdr_x1 - r.x0 - 130));
    progress(p, Rect::xywh(r.x0 + 14, r.y0 + 42, hdr_x1 - r.x0 - 28, 8), pl);
    if (hl_corner && button(c, Rect::xywh(r.x1 - 8 - bw, r.y0 + 4, bw, 48), "rp_hl", Btn::Nav, Icon::Tag, "", 18).clicked) bar_hl(out, v);
    if (clip_corner && button(c, Rect::xywh(r.x1 - 8 - bw - (hl_corner ? bw + 6 : 0.0f), r.y0 + 4, bw, 48), "rp_clip",
                              v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, "", 18).clicked)
      bar_clip(c, pl, out, v);
    const float hl_x1 = clip_row && hl_row ? r.x1 - 8 - bw - 6 : r.x1 - 8;
    if (hl_row && button(c, Rect{r.x0 + 8, hy, hl_x1, hy + 48}, "rp_hl", Btn::Nav, Icon::Tag, v.hl_text, 16).clicked) bar_hl(out, v);
    if (clip_row && hl_row && button(c, Rect::xywh(r.x1 - 8 - bw, hy, bw, 48), "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, "", 18).clicked)
      bar_clip(c, pl, out, v);
    if (clip_row && !hl_row && button(c, Rect{r.x0 + 8, hy, r.x1 - 8, hy + 48}, "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send,
                                      v.clip_text, 16).clicked)
      bar_clip(c, pl, out, v);
    float x = r.x0 + 8;
    if (button(c, Rect::xywh(x, by, bw, 48), "rp_pause", v.live ? Btn::Yellow : Btn::Off, Icon::Play, "", 18, v.live).clicked) bar_pause(out, v);
    x += bw + g;
    const float ex = r.x1 - 8 - bw;
    const float nx = ex - g - bw;
    const float px = v.can_prev ? nx - g - bw : nx;   // [DURUM-TEKRAR] "Önceki tur" before "Sonraki tur"
    if (px - g - x >= 3 * 48) {
      bar_speed(c, Rect::xywh(x, by - 5, px - g - x, 58), v, out);
    } else {
      // [G-ONE-CIKAN-2] a narrow phone (360 dp) with «Önceki tur»: three segments would be under 48 dp; one button cycles 1× 2× 4×
      static const char* const kSpeeds[3] = {"1\xC3\x97", "2\xC3\x97", "4\xC3\x97"};
      const int sel = v.speed_sel < 0 || v.speed_sel > 2 ? 0 : v.speed_sel;
      if (button(c, Rect::xywh(x, by, px - g - x, 48), "rp_speed", v.live ? Btn::Nav : Btn::Off, std::nullopt, kSpeeds[sel], 16).clicked && v.live)
        emit(out, ReplayActionKind::SetSpeed, sel == 0 ? 2 : sel == 1 ? 4 : 1);
    }
    if (v.can_prev && button(c, Rect::xywh(px, by, bw, 48), "rp_prev", Btn::Nav, Icon::Back, "", 18).clicked) bar_prev(out, v);
    if (button(c, Rect::xywh(nx, by, bw, 48), "rp_next", v.can_next ? Btn::Nav : Btn::Off, Icon::Chevron, "", 18).clicked) bar_next(out, v);
    if (button(c, Rect::xywh(ex, by, bw, 48), "rp_exit", Btn::Nav, Icon::Exit, "", 18, !v.live && !v.can_next).clicked) bar_exit(out);
    return;
  }
  // landscape: the right band, top to bottom
  const float bx0 = L.ds.x1 + 12, bx1 = c.f.w - 12;
  const float w = bx1 - bx0;
  float y = 10;
  replay_pill(c, ImVec2(bx0, y + 14), 14);
  y += 40;
  p.text(ImVec2(bx0, y + 8), Align::LeftCenter, Face::Black, 14, col::kText, p.fit(v.status, Face::Black, 14, w));
  y += 22;
  progress(p, Rect::xywh(bx0, y, w, 8), pl);
  y += 20;
  const float hw = (w - 8) / 2;
  if (button(c, Rect::xywh(bx0, y, hw, 48), "rp_pause", v.live ? Btn::Yellow : Btn::Off, v.pause_icon, v.pause, 16, v.live).clicked) bar_pause(out, v);
  if (button(c, Rect::xywh(bx0 + hw + 8, y, hw, 48), "rp_next", v.can_next ? Btn::Nav : Btn::Off, Icon::Chevron, v.next_short, 16).clicked) bar_next(out, v);
  y += 56;
  // [DURUM-TEKRAR] «Önceki tur»; [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar» shares its row (an icon beside it), or has the row alone
  if (v.can_prev) {
    const float pw = v.hl ? w - 8 - 56 : w;
    if (button(c, Rect::xywh(bx0, y, pw, 48), "rp_prev", Btn::Nav, Icon::Back, v.prev_short, 16).clicked) bar_prev(out, v);
    if (v.hl && button(c, Rect::xywh(bx0 + pw + 8, y, 56, 48), "rp_hl", Btn::Nav, Icon::Tag, "", 18).clicked) bar_hl(out, v);
    y += 56;
  } else if (v.hl) {
    if (button(c, Rect::xywh(bx0, y, w, 48), "rp_hl", Btn::Nav, Icon::Tag, v.hl_text, 16).clicked) bar_hl(out, v);
    y += 56;
  }
  bar_speed(c, Rect::xywh(bx0, y, w, 58), v, out);
  y += 66;
  if (v.clip) {   // [3.7 P-KLIP] «Paylaş» shares Çık's row (the band has no height for another one at 360 points)
    const float cw = (w - 8) / 2;
    if (button(c, Rect::xywh(bx0, y, cw, 48), "rp_clip", v.clip_live ? Btn::Nav : Btn::Off, Icon::Send, v.clip_text, 16).clicked) bar_clip(c, pl, out, v);
    if (button(c, Rect::xywh(bx0 + cw + 8, y, cw, 48), "rp_exit", Btn::Nav, Icon::Exit, v.exit, 16, !v.live && !v.can_next).clicked) bar_exit(out);
    return;
  }
  if (button(c, Rect::xywh(bx0, y, w, 48), "rp_exit", Btn::Nav, Icon::Exit, v.exit, 17, !v.live && !v.can_next).clicked) bar_exit(out);
}

}  // namespace

void draw_replay_bar(Ctx& c, const UiReplayPlayer& pl, std::vector<ReplayAction>& out) {
  const overlay::Layout L0 = overlay::layout_for(c);
  if (c.f.mobile_small()) {   // [MUI-1] Adlar + the players' dots in the strip (no menu: a replay has none), the bar in the controller's area
    overlay::draw_mobile_strip(c, L0, false);
    overlay::draw_name_tags(c, L0);
    bar_mobile(c, L0, pl, out);
    if (!state().matris_menu && !state().hl_menu && !state().clip_menu && back_pressed()) emit(out, ReplayActionKind::Exit);   // [3.5 OLUM-MATRIS] B / Esc closes the card first
    return;
  }
  const float side = std::min(L0.ds.x0, c.f.w - L0.ds.x1);
  if (side >= 170) {
    // panels on both sides; between 170 and 250 points (a 4:3 window) they are narrower than in a match
    overlay::Layout L = L0;
    const float margin = side >= 250 ? 20.0f : 12.0f;
    const float pw = std::min(side - 2 * margin, 360.0f);
    L.wide = true;
    L.left = Rect{L.ds.x0 - margin - pw, margin, L.ds.x0 - margin, c.f.h - margin};
    L.right = Rect{L.ds.x1 + margin, margin, L.ds.x1 + margin + pw, c.f.h - margin};
    overlay::draw_players(c, L);
    overlay::draw_name_tags(c, L);
    bar_panel(c, L.right, pl, out);
    // [3.6 J-CILA-UI] UIK-3 / OLM-3: between 170 and 250 points (a 4:3 window: 960x720, 800x600) the match layout is not wide, so
    // draw_replay_match (ui.cpp) draws no "Kim kimi?" pill; these narrower panels have the same foot for it as the wide ones
    if (!L0.wide) overlay::draw_matris_chip(c, Rect{L.left.x0 + 16, L.left.y1 - 16 - 34, L.left.x1 - 16, L.left.y1 - 16});
  } else {
    overlay::draw_narrow(c, L0);
    overlay::draw_name_tags(c, L0);
    bar_strip(c, L0.ds, pl, out);
  }
  if (!state().matris_menu && !state().hl_menu && !state().clip_menu && back_pressed()) emit(out, ReplayActionKind::Exit);   // [3.5 OLUM-MATRIS] B / Esc closes the card first
}

}  // namespace blt2::ui::replay
