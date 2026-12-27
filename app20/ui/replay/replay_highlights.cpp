// app20/ui/replay/replay_highlights.cpp -- [3.6 G-ONE-CIKAN-2] «Öne çıkan anlar»: the card of the replay's highlight list
// (docs/v36/G-ONE-CIKAN-2.md). Opened by the playback bar's button (all three placements) or Tab; drawn in the modal window
// over the replay (ui.cpp), on every layout (desktop, the phone's portrait and landscape). One row per moment, best first:
// "Tur k · m:ss", the kinds ("Çoklu öldürme + Tekme kombosu", or "Konuşma" for a talk peak alone), the seats' names as the
// replay shows them (the roster), a microphone when talk marks it. A row is a button (pad, keyboard, touch): it plays from
// there (UiActionKind::ReplayHighlight) and closes the card. [3.7 P-ANALIZ] since 3.7 every row is an event (no talk-only rows); a
// star before the time when two or more players talked at once around it (app/replay/analysis.h), and "Konuşanlar: …" after the
// seats' names (who talked, apart from who took part). B / Esc / Tab / "Kapat" close it. The moments' names and the
// 3.7 strings are approved (rulings 425, 426).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "ui/overlay/overlay.h"   // [3.7 P-CILA2] seat_is_cpu
#include "ui/replay/replay_ui.h"
#include "ui/screens/common.h"
#include "ui/widgets.h"

namespace blt2::ui::replay {

namespace {

// [3.7 P-CILA2 H-442 4] a computer bomber is "CPU", as the side panel beside the list says it (overlay.h seat_is_cpu: the game reads one
// at that seat in a battle and nobody of the room holds it), not "P6"
std::string seat_names(const Ctx& c, uint8_t seats) {
  std::string s;
  for (int a = 0; a < kMaxPlayers; ++a) {
    if (!((seats >> a) & 1u)) continue;
    // [3.7 P-CILA4] (K-4) also before the battle: with the recorded match's seat map, a seat that took part and nobody of the room held
    const UiMatch& m = c.in.match;
    const bool nobody = (m.seats.from_server || m.spect.replay) && !m.roster[size_t(a)].present;
    std::string n = nobody || overlay::seat_is_cpu(c, a) ? std::string("CPU") : m.roster[size_t(a)].name;
    if (n.empty()) {
      char b[8];
      std::snprintf(b, sizeof b, "P%d", a + 1);
      n = b;
    }
    s += (s.empty() ? "" : ", ") + n;
  }
  return s;
}

}  // namespace

void star_icon(const Painter& p, ImVec2 c, float r, ImU32 col) {   // [3.7 P-ANALIZ] five points, inner radius 0.45 r
  // drawn as the centre pentagon plus five point triangles (Painter::convex takes convex shapes only)
  ImVec2 outer[5], inner[5];
  for (int i = 0; i < 5; ++i) {
    const float a = -1.5707963f + float(i) * 1.2566371f;
    const float b = a + 0.6283185f;
    outer[i] = ImVec2(c.x + r * std::cos(a), c.y + r * std::sin(a));
    inner[i] = ImVec2(c.x + 0.45f * r * std::cos(b), c.y + 0.45f * r * std::sin(b));
  }
  p.convex({inner[0], inner[1], inner[2], inner[3], inner[4]}, col);
  for (int i = 0; i < 5; ++i) p.convex({inner[(i + 4) % 5], outer[i], inner[i]}, col);
}

std::string highlight_label(const Ctx& c, const UiHighlight& h) { return moment_label(c.lang, h); }   // [3.7 P-VIDEO1] ui_input.h

std::string highlight_when(const Ctx& c, const UiHighlight& h) {
  char t[16];
  std::snprintf(t, sizeof t, "%u:%02u", h.at_s / 60, h.at_s % 60);
  char b[64];
  if (h.round > 0) std::snprintf(b, sizeof b, c.T("Tur %d \xC2\xB7 %s", "Round %d \xC2\xB7 %s"), h.round, t);
  else std::snprintf(b, sizeof b, "%s", t);
  return b;
}

// [3.7 P-VIDEO1] "5 an işaretli · 1:12": how many rows are marked and how long their video is. [3.7 P-CILA2 H-442 5] "yaklaşık": the length
// is counted in the recording's sets, and a slowed game takes a set only every second frame (the video has every frame: 56.9 s shown,
// 63.6 s made in the owner's trial); the file size beside it (video_size_text) comes from the same length: [3.7 P-TELEFON] «yaklaşık» once in
// the line, VideoChoice::about_said (ruling 429)
static std::string marked_text(const Ctx& c, const UiReplayPlayer& pl) {
  if (pl.marked <= 0) return c.T("İşaretli an yok", "No moment marked");
  char b[96];
  const uint32_t s = (pl.marked_ms + 500) / 1000;
  std::snprintf(b, sizeof b,
                c.T("%d an işaretli \xC2\xB7 yaklaşık %u:%02u",
                    pl.marked == 1 ? "%d moment marked \xC2\xB7 about %u:%02u" : "%d moments marked \xC2\xB7 about %u:%02u"),
                pl.marked, s / 60, s % 60);
  return b;
}

// [3.7 P-ANLAR] «Paylaş»: the settings window over the replay
namespace {
struct ClipDlg {
  VideoChoice choice;
  bool paused_here = false;   // the window paused the replay: İptal lets it go on
  bool moments = false;       // [3.7 P-VIDEO1] opened by «Video oluştur»: the marked moments, not this one
  bool summary = false;       // [3.7 P-OZET] opened by «Maç özeti»: the summary of the whole replay
};
ClipDlg& clip_dlg() {
  static ClipDlg d;
  return d;
}
void clip_close(Ctx& c, bool resume) {
  ClipDlg& d = clip_dlg();
  if (state().prewarm) return;
  if (resume && d.paused_here && c.in.replay.player.paused) c.emit(UiActionKind::ReplayTogglePause);
  d.paused_here = false;
  state().clip_menu = false;
  if (resume && (d.moments || d.summary)) state().hl_menu = true;   // [3.7 P-VIDEO1] İptal: back to the list, the marks as they were
  state().want_default_focus = true;
}
// [3.7 P-VIDEO2] the clip's length: 10 s before the moment, as far as the replay goes back, to 5 s after it (app/replay/clip_window.h)
double clip_seconds(const UiReplayPlayer& pl) {
  const double t = pl.t_ms / 1000.0, all = pl.total_ms / 1000.0;
  return std::min(t, 10.0) + (all > t ? std::min(all - t, 5.0) : 5.0);
}
void draw_clip_window(Ctx& c) {
  const UiReplayPlayer& pl = c.in.replay.player;
  ClipDlg& d = clip_dlg();
  c.p.rect_filled(c.full(), 0, rgba(5, 8, 24, 170));
  const Frame& f = c.f;
  const float m = f.mobile_small() ? 8.0f : 0.0f;
  const Rect area{m, m, f.w - m, f.h - m};
  d.choice.high_ok = pl.video_high_ok;   // [3.7 P-VIDEO2]
  d.choice.seconds = d.summary ? pl.ozet_ms / 1000.0 : d.moments ? pl.marked_ms / 1000.0 : clip_seconds(pl);
  d.choice.about_said = d.summary || d.moments;   // [3.7 P-TELEFON] their line says "yaklaşık 0:47" already
  const VideoPicture pic = d.choice.picture();
  char px[24], note[240];
  std::snprintf(px, sizeof px, "%d×%d", pic.w, pic.h);
  if (d.summary) {   // [3.7 P-OZET] (strings: docs/v37/P-OZET.md, ruling 426)
    std::snprintf(note, sizeof note,
                  d.choice.framed ? c.T("Maçın öne çıkan anları kısa bir filmde, sonunda kazanan. %s olur.",   // rulings 426, 434
                                        "The match's highlights in one short film, the winner at the end. It is %s.")
                                  : c.T("Maçın öne çıkan anları kısa bir filmde, sonunda kazanan. Yalnız oyun görüntüsü (%s).",
                                        "The match's highlights in one short film, the winner at the end. Only the game picture (%s)."),
                  px);
    char what[96];
    const uint32_t s = (pl.ozet_ms + 500) / 1000;
    std::snprintf(what, sizeof what, c.T("%d an \xC2\xB7 yaklaşık %u:%02u", pl.ozet == 1 ? "%d moment \xC2\xB7 about %u:%02u" : "%d moments \xC2\xB7 about %u:%02u"),
                  pl.ozet, s / 60, s % 60);
    const int r = settings_form(c, area, c.T("Maç özeti", "Match summary"), what, note, "hl_ozet_cancel", "hl_ozet_go", d.choice);
    if (r == 2) {
      c.emit(UiActionKind::ReplaySummary, d.choice.value(), 2);
      clip_close(c, false);
    } else if (r == 1 || back_pressed() || pl.ozet <= 0) {
      clip_close(c, true);
    }
    return;
  }
  if (d.moments) {   // [3.7 P-VIDEO1]
    std::snprintf(note, sizeof note,
                  d.choice.framed ? c.T("İşaretlediğin anlar tek videoda. %s olur: iki ekran ortada, oyuncular yanlarda.",
                                        "The moments you marked in one video. It is %s: both screens in the middle, the players at the sides.")
                                  : c.T("İşaretlediğin anlar tek videoda. Yalnız oyun görüntüsü yazılır (%s).",
                                        "The moments you marked in one video. Only the game picture is written (%s)."),
                  px);
    const int r = settings_form(c, area, c.T("Video oluştur", "Make a video"), marked_text(c, pl), note, "hl_video_cancel", "hl_video_go", d.choice);
    if (r == 2) {
      c.emit(UiActionKind::ReplayMarkVideo, d.choice.value());
      clip_close(c, false);
    } else if (r == 1 || back_pressed() || !pl.can_mark || pl.marked == 0) {
      clip_close(c, true);
    }
    return;
  }
  char t[64];
  const uint32_t s = pl.t_ms / 1000;
  std::snprintf(t, sizeof t, c.T("Tur %d \xC2\xB7 %u:%02u", "Round %d \xC2\xB7 %u:%02u"), std::max(1, pl.round), s / 60, s % 60);
  std::snprintf(note, sizeof note,
                d.choice.framed ? c.T("Bu anın kısa videosu. %s olur: iki ekran ortada, oyuncular ve tur bilgisi yanlarda.",
                                      "A short video of this moment. It is %s: both screens in the middle, the players and the round at the sides.")
                                : c.T("Bu anın kısa videosu. Yalnız oyun görüntüsü yazılır (%s).", "A short video of this moment. Only the game picture is written (%s)."),
                px);
  const int r = settings_form(c, area, c.T("Paylaş", "Share"), t, note, "rp_clip_cancel", "rp_clip_go", d.choice);
  if (r == 2) {
    c.emit(UiActionKind::ReplayClip, d.choice.value());
    clip_close(c, false);
  } else if (r == 1 || back_pressed() || !pl.can_clip || pl.seeking) {
    clip_close(c, true);
  }
}
}  // namespace

// [3.7 P-VIDEO1] the list's «Video oluştur»: the same window; the replay waits while the choice is made
static void moments_open(Ctx& c, const UiReplayPlayer& pl) {
  UiState& st = state();
  if (st.prewarm) return;
  ClipDlg& d = clip_dlg();
  d.choice = VideoChoice{};
  d.choice.filter = pl.video_filter;
  d.choice.framed = pl.video_framed;
  d.choice.high = pl.video_high;   // [3.7 P-VIDEO2]
  d.choice.captions = pl.video_captions;
  d.choice.ask_captions = true;
  d.choice.spiker = pl.video_spiker;   // [3.7 Z-FILM]
  d.choice.ask_spiker = true;
  d.moments = true;
  d.summary = false;
  d.paused_here = !pl.paused && !pl.ended;
  if (d.paused_here) c.emit(UiActionKind::ReplayTogglePause);
  st.hl_menu = false;
  st.clip_menu = true;
  st.want_default_focus = true;
}

// [3.7 P-OZET] «Maç özeti»: the same window again
static void summary_open(Ctx& c, const UiReplayPlayer& pl) {
  moments_open(c, pl);
  if (state().prewarm) return;
  clip_dlg().moments = false;
  clip_dlg().summary = true;
}

void clip_open(Ctx& c, const UiReplayPlayer& pl, std::vector<ReplayAction>& out) {
  (void)c;
  UiState& st = state();
  if (st.prewarm) return;
  ClipDlg& d = clip_dlg();
  d.choice = VideoChoice{};
  d.moments = false;
  d.summary = false;   // [3.7 P-OZET]
  d.choice.filter = pl.video_filter;
  d.choice.framed = pl.video_framed;
  d.choice.high = pl.video_high;   // [3.7 P-VIDEO2]
  d.paused_here = !pl.paused && !pl.ended;   // the moment stays on the screen while the choice is made
  if (d.paused_here) {
    ReplayAction a;
    a.kind = ReplayActionKind::TogglePause;
    out.push_back(std::move(a));
  }
  st.hl_menu = false;
  st.clip_menu = true;
  st.want_default_focus = true;
}

bool highlights_open(const Ctx& c) {
  UiState& st = state();
  const bool replay = c.in.state == AppState::Match && c.in.match.kind == MatchKind::Replay;
  if (!replay && !st.prewarm) st.clip_menu = false;
  return replay && (st.hl_menu || st.clip_menu);
}

void highlights_toggle(bool open) {
  UiState& st = state();
  if (st.prewarm) return;
  st.hl_menu = open;
  st.want_default_focus = true;
}

void draw_highlights_card(Ctx& c) {
  if (state().clip_menu) {   // [3.7 P-ANLAR]
    draw_clip_window(c);
    return;
  }
  const Painter& p = c.p;
  const UiReplayPlayer& pl = c.in.replay.player;
  const Frame& f = c.f;
  p.rect_filled(c.full(), 0, rgba(5, 8, 24, 170));
  Rect cr;
  float pad = 22;
  if (f.mobile_small() && f.portrait()) {
    const float w = std::min(f.w, 560.0f);
    cr = Rect::xywh(f.w / 2 - w / 2, 24, w, f.h - 24);
    pad = 14;
  } else if (f.mobile_small()) {
    cr = Rect{8, 6, f.w - 8, f.h - 6};
    pad = 12;
  } else {
    const float w = std::min(f.w - 40, 720.0f), h = std::min(f.h - 30, 640.0f);
    cr = Rect::xywh(f.w / 2 - w / 2, f.h / 2 - h / 2, w, h);
    pad = f.compact ? 16 : 22;
  }
  p.rect_filled(cr.translate(0, 8), 24, col::kBg);
  p.rect_filled(cr, 24, col::kPanelSolid);
  p.rect_stroke(cr, 24, 3, col::kPanelBorder);
  // [3.7 P-VIDEO1] the marks: how many and how long, «★ İşaretle» / «Temizle» (beside the title on a phone held sideways, else a line of
  // their own; an upright phone: the text over the buttons), a box at every row's end and «Video oluştur» in the footer
  const bool side = f.mobile_small() && !f.portrait(), touch = f.mobile_small();
  const bool marks = pl.can_mark && !pl.highlights.empty();
  const float tool_bh = touch ? 48.0f : 38.0f;
  // the header: the title, "Liste oluşturuluyor…" while the list grows with the playback
  const float hy = cr.y0 + pad + (marks && side ? tool_bh / 2 : 16.0f);
  const float title_size = cr.w() < 460 ? 21.0f : 26.0f;
  const char* title = c.T("Öne çıkan anlar", "Highlights");
  const bool building = pl.hl_state == 1;
  const char* building_text = c.T("Liste oluşturuluyor…", "Building the list…");
  float tx1 = cr.x1 - pad;
  if (building) {
    const float bw = std::min(p.measure(Face::Bold, 14, building_text).x + 34, cr.w() * 0.45f);
    const Rect pill = Rect::xywh(cr.x1 - pad - bw, hy - 15, bw, 30);
    p.rect_filled(pill, 15, rgba(11, 16, 48, 220));
    p.rect_stroke(pill, 15, 1.5f, col::kPanelBorder);
    paint_spinner(p, ImVec2(pill.x0 + 15, pill.cy()), 6, c.time(), col::kAccent);
    p.text(ImVec2(pill.x0 + 26, pill.cy()), Align::LeftCenter, Face::Bold, 14, col::kSoft, p.fit(building_text, Face::Bold, 14, bw - 32));
    tx1 = pill.x0 - 10;
    BLT2_TEST_TEXT("hl:building");
  }
  p.text(ImVec2(cr.x0 + pad, hy), Align::LeftCenter, Face::Display, title_size, col::kText, p.fit(title, Face::Display, title_size, tx1 - cr.x0 - pad));
  float tools_h = 0;
  if (marks) {
    const std::string n = marked_text(c, pl);
    const char* l_star = c.T("İşaretle", "Mark");
    const char* l_clear = c.T("Temizle", "Clear");
    const bool own_line = !side && cr.w() < 460;   // an upright phone
    const float sw = p.measure(Face::Black, 15, l_star).x + 62, kw = p.measure(Face::Black, 15, l_clear).x + 36;
    const float ty = side ? hy - tool_bh / 2 : hy + 26 + (own_line ? 24.0f : 0.0f);
    Rect rk = Rect::xywh(cr.x1 - pad - kw, ty, kw, tool_bh), rs = Rect::xywh(rk.x0 - 8 - sw, ty, sw, tool_bh);
    if (own_line) {   // the two buttons share the line
      const float w2 = (cr.w() - 2 * pad - 8) / 2;
      rs = Rect::xywh(cr.x0 + pad, ty, w2, tool_bh);
      rk = Rect::xywh(rs.x1 + 8, ty, w2, tool_bh);
    }
    bool stars = false;
    for (const UiHighlight& h : pl.highlights) stars = stars || (h.star && !h.marked);
    if (button(c, rs, "hl_mark_stars", stars ? Btn::Nav : Btn::Off, std::nullopt, "", 15).clicked) c.emit(UiActionKind::ReplayMarkStars);
    {   // "★ İşaretle": the list's own star, then the word
      const float tw = p.measure(Face::Black, 15, l_star).x, x = rs.cx() - (tw + 26) / 2;
      star_icon(p, ImVec2(x + 9, rs.cy()), 9, stars ? col::kYellow : col::kMuted);
      p.text(ImVec2(x + 26, rs.cy()), Align::LeftCenter, Face::Black, 15, stars ? col::kText : col::kMuted, l_star);
    }
    if (button(c, rk, "hl_mark_clear", pl.marked > 0 ? Btn::Nav : Btn::Off, std::nullopt, l_clear, 15).clicked) c.emit(UiActionKind::ReplayMarkClear);
    const ImU32 nc = pl.marked > 0 ? col::kYellow : col::kMuted;
    if (side) {
      const float nx = cr.x0 + pad + p.measure(Face::Display, title_size, title).x + 18;
      p.text(ImVec2(nx, hy), Align::LeftCenter, Face::Black, 15, nc, p.fit(n, Face::Black, 15, rs.x0 - 10 - nx));
    } else {
      p.text(ImVec2(cr.x0 + pad, own_line ? hy + 34 : rk.cy()), Align::LeftCenter, Face::Black, 15, nc,
             p.fit(n, Face::Black, 15, (own_line ? cr.x1 - pad : rs.x0 - 10) - cr.x0 - pad));
      tools_h = tool_bh + 4 + (own_line ? 24.0f : 0.0f);
    }
    BLT2_TEST_TEXT("hl:marked:" + std::to_string(pl.marked) + ":" + n);
  }
  // the footer: Kapat
  const float footer_h = touch || f.mob != Mob::None ? 48.0f : 46.0f;   // [3.7 P-CILA4] (TEL-7) a tablet held sideways too
  const float fy = cr.y1 - pad - footer_h;
  const char* close = c.T("Kapat", "Close");
  const float cw = std::max(120.0f, p.measure(Face::Black, 16, close).x + 60);
  bool closed = false;
  if (button(c, Rect::xywh(cr.x1 - pad - cw, fy, cw, footer_h), "hl_close", Btn::Nav, Icon::Close, close, 16, pl.highlights.empty()).clicked) closed = true;
  ImGuiID video_id = 0;   // the pad's short way: right of any mark (a list may hold 100 rows)
  float mw = 0;
  if (marks) {   // [3.7 P-VIDEO1] «Video oluştur»
    const char* make = c.T("Video oluştur", "Make a video");
    mw = std::min(cr.w() - 2 * pad - cw - 10, std::max(200.0f, p.measure(Face::Black, 16, make).x + 70));
    if (button(c, Rect::xywh(cr.x1 - pad - cw - 10 - mw, fy, mw, footer_h), "hl_video", pl.marked > 0 ? Btn::Yellow : Btn::Off, Icon::Play, make, 16).clicked)
      moments_open(c, pl);
    if (pl.marked > 0) video_id = ImGui::GetID("hl_video");
  }
  // [3.7 P-OZET] «Maç özeti» (an analysed replay with moments): left of «Video oluştur», or a footer line of its own over it when the card is
  // too narrow for three buttons
  float fy_list = fy;
  if (pl.ozet > 0) {
    const char* oz = c.T("Maç özeti", "Match summary");
    const float ow = std::max(160.0f, p.measure(Face::Black, 16, oz).x + 70);
    const float left = cr.w() - 2 * pad - cw - 10 - (mw > 0 ? mw + 10 : 0.0f);
    Rect ro = Rect::xywh(cr.x1 - pad - cw - 10 - (mw > 0 ? mw + 10 : 0.0f) - ow, fy, ow, footer_h);
    if (left < ow) {
      fy_list = fy - footer_h - 8;
      ro = Rect::xywh(cr.x0 + pad, fy_list, cr.w() - 2 * pad, footer_h);
    }
    if (button(c, ro, "hl_ozet", Btn::Nav, Icon::Play, oz, 16).clicked) summary_open(c, pl);
    BLT2_TEST_TEXT(std::string("hl:ozet:") + std::to_string(pl.ozet) + ":" + std::to_string(pl.ozet_stars) + (left < ow ? ":own_line" : ":footer"));
  }
  // [3.7 P-CILA4] (PA-6) «Analiz» while the list still grows: the playback ends and the analysis runs in Tekrarlar, its card's «Oynat» comes back
  float ana_w = 0;
  if (building && pl.can_analyse) {
    const char* const an = c.T("Analiz", "Analyse");
    ana_w = std::max(110.0f, p.measure(Face::Black, 16, an).x + 44);
    if (button(c, Rect::xywh(cr.x1 - pad - cw - 10 - ana_w, fy, ana_w, footer_h), "hl_analyse", Btn::Nav, std::nullopt, an, 16).clicked) {
      c.emit(UiActionKind::ReplayAnalyse, 2);
      closed = true;
    }
    BLT2_TEST_TEXT("hl:button:analyse");
  }
  if (!marks && building && pl.can_clip && !pl.highlights.empty()) {   // the marks need the whole list
    const char* const first = c.T("Anlardan video yapmak için önce bu tekrarı analiz et.", "To make a video of moments, analyse this replay first.");
    float w = cr.w() - 2 * pad - cw - 14 - (ana_w > 0 ? ana_w + 10 : 0.0f), y = fy + 5;
    if (p.measure(Face::Bold, 14, first).x > 1.8f * w) {   // [3.7 P-CILA4] no room for its two lines beside «Analiz» (an upright phone): over the buttons
      w = cr.w() - 2 * pad;
      fy_list = fy - (p.measure(Face::Bold, 14, first).x > 0.97f * w ? 36.0f : 18.0f) - 8;
      y = fy_list;
    }
    p.text_block(ImVec2(cr.x0 + pad, y), first, Face::Bold, 14, col::kMuted, w, false, 18);
    if (y < fy) BLT2_TEST_TEXT("hl:first:over");
    BLT2_TEST_TEXT("hl:analyse_first");
  }
  // the rows
  const Rect list{cr.x0 + pad, marks && side ? hy + tool_bh / 2 + 8 : hy + 30 + tools_h, cr.x1 - pad, fy_list - 12};
  const bool narrow = list.w() < 460;   // a phone held upright: the label gets a line of its own
  const float rh = narrow ? 86.0f : (f.mobile_small() ? 64.0f : 70.0f), gap = 8;
  if (pl.highlights.empty()) {
    const char* empty = building ? building_text : c.T("Öne çıkan an yok", "No highlights");
    p.text(list.center(), Align::CenterCenter, Face::Bold, 17, col::kMuted, p.fit(empty, Face::Bold, 17, list.w() - 20));
    BLT2_TEST_TEXT(std::string("hl:empty:") + (building ? "building" : "none"));
  } else {
    const float content = float(pl.highlights.size()) * (rh + gap);
    int picked = -1;
    screens::scroll_area(c, list, "hl_rows", content, [&](Ctx& cc) {
      const Painter& q = cc.p;
      for (size_t i = 0; i < pl.highlights.size(); ++i) {
        const UiHighlight& h = pl.highlights[i];
        const Rect r = Rect::xywh(list.x0, list.y0 + float(i) * (rh + gap), list.w() - (content > list.h() ? 12.0f : 0.0f), rh);
        char id[32];
        std::snprintf(id, sizeof id, "hl_row_%zu", i);
        const bool cur = int(i) == pl.hl_current;
        // [3.7 P-VIDEO1] the row's end is its mark (the whole height, 56 wide): a button of its own, the rest still plays from there
        const float mark_w = marks ? 56.0f : 0.0f;
        const Hit hb = hit(cc, Rect{r.x0, r.y0, r.x1 - mark_w, r.y1}, id, true, i == 0);
        const bool lit = hb.hovered || hb.focused;
        q.rect_filled(r, 16, lit ? mix(col::kRow, IM_COL32_WHITE, 0.08f) : col::kRow);
        q.rect_stroke(r, 16, lit ? 3.0f : 1.5f, lit ? col::kFocus : (cur ? col::kAccent : col::kPanelBorder));
        const std::string when = highlight_when(cc, h);
        const float sx = h.star ? 22.0f : 0.0f;   // [3.7 P-ANALIZ] the star before the time
        if (h.star) star_icon(q, ImVec2(r.x0 + 16 + 8, r.y0 + 22), 9, col::kYellow);
        const float ww = std::min(q.measure(Face::Black, 15, when).x + 8, r.w() * 0.36f) + sx;
        q.text(ImVec2(r.x0 + 16 + sx, r.y0 + 22), Align::LeftCenter, Face::Black, 15, cur ? col::kAccent : col::kSoft, q.fit(when, Face::Black, 15, ww - sx));
        if (marks) {
          char mid[32];
          std::snprintf(mid, sizeof mid, "hl_mark_%zu", i);
          const Rect mr{r.x1 - mark_w, r.y0, r.x1, r.y1};
          const Hit hm = hit(cc, mr, mid);
          nav_link(ImGuiDir_Right, video_id);
          const Rect box = Rect::center_size(mr.center(), 30, 30);
          const bool mlit = hm.hovered || hm.focused;
          q.rect_filled(box, 9, h.marked ? col::kYellow : col::kPanelSolid);
          q.rect_stroke(box, 9, mlit ? 3.0f : 2.0f, mlit ? col::kFocus : (h.marked ? col::kYellow : col::kSoft));
          if (h.marked) paint_icon(q, box.center(), Icon::Check, 18, col::kPanelSolid);
          if (hm.clicked) cc.emit(UiActionKind::ReplayMark, int(i));
        }
        float lx1 = r.x1 - 14 - mark_w;
        if (h.talk) {
          paint_icon(q, ImVec2(r.x1 - 24 - mark_w, r.cy()), Icon::Mic, 18, col::kAccent);
          lx1 = r.x1 - 44 - mark_w;
        }
        const std::string label = highlight_label(cc, h);
        const float lx0 = narrow ? r.x0 + 16 : r.x0 + 16 + ww + 10, ly = narrow ? r.y0 + 45 : r.y0 + 22;
        q.text(ImVec2(lx0, ly), Align::LeftCenter, Face::Black, 16, col::kText, q.fit(label, Face::Black, 16, std::max(20.0f, lx1 - lx0)));
        const std::string names = seat_names(cc, h.seats);
        std::string line = names;
        if (h.talkers != 0) {   // [3.7 P-ANALIZ] who talked (apart from who took part)
          line += (line.empty() ? "" : "  \xC2\xB7  ") + std::string(cc.T("Konuşanlar: ", "Talking: ")) + seat_names(cc, h.talkers);
        }
        if (!line.empty())
          q.text(ImVec2(r.x0 + 16, r.y1 - 18), Align::LeftCenter, Face::Bold, 14, col::kMuted, q.fit(line, Face::Bold, 14, lx1 - r.x0 - 16));
        BLT2_TEST_TEXT("hl:row:" + std::to_string(i) + ":" + when + ":" + label + ":" + names + (h.talk ? ":talk" : "") + (h.star ? ":star" : "") + (h.marked ? ":marked" : ""));
        if (hb.clicked) picked = int(i);
      }
    });
    if (picked >= 0) {
      c.emit(UiActionKind::ReplayHighlight, picked);
      closed = true;
    }
  }
  if (closed || back_pressed() || (!state().prewarm && ImGui::IsKeyPressed(ImGuiKey_Tab, false))) highlights_toggle(false);
  BLT2_TEST_TEXT("hl:card:" + std::to_string(pl.highlights.size()) + ":" + std::to_string(pl.hl_state));
}

}  // namespace blt2::ui::replay
