// app20/ui/screens/leaders.cpp -- [3.7 W-LIDER] "Liderlik Tablosu": the internet server's leaderboard (rulings 328-331; docs/v37/W-LIDER.md).
// [3.7 X-LIDERLIK, rulings 441 / 442] The approved shape: kills and deaths at first sight. One layout for every window, the Etkinlikler
// model (events.cpp): a column of rows that scrolls: the "İstatistiklere gir" switch and Yenile, the table, this device's own rows,
// "İstatistiklerimi sıfırla" with its question. Narrow (a portrait phone): Galibiyet, Patlatma, Ölüm, P/Ö; wide: also Oran, Seri, Oyun;
// always the same columns, the sorted one yellow. A click / tap / A on a column's title sorts by it. A row opens (click / A) to all of
// its 18 numbers. Every control is a hit() item: mouse, keyboard, touch and the pad reach it the same way.
// The app has already cleaned every text; nothing here talks to the server.
#include <algorithm>
#include <cstdio>

#include "imgui_internal.h"   // ScrollToRectEx
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"
#include "ui/stats_result.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

// every number of a row, in the order an open row shows them (kStatsSorts without "")
const char* const kAllKeys[] = {"wins", "rate", "games", "rounds", "kills", "deaths", "kd", "self", "kick",
                                 "throw", "combo", "streak", "grave", "items", "bombs", "goals", "steals", "kahin"};
constexpr int kAllCount = int(sizeof(kAllKeys) / sizeof(kAllKeys[0]));

const char* col_label(const Ctx& c, const std::string& k) {
  if (k == "games") return c.T("Oyun", "Games");
  if (k == "wins" || k.empty()) return c.T("Galibiyet", "Wins");
  if (k == "rate") return c.T("Oran", "Win rate");
  if (k == "rounds") return c.T("Tur", "Rounds won");
  if (k == "kills") return c.T("Patlatma", "Kills");
  if (k == "deaths") return c.T("Ölüm", "Deaths");
  if (k == "kd") return c.T("P/Ö", "K/D");
  if (k == "self") return c.T("Kendini", "Self-kills");
  if (k == "kick") return c.T("Tekme", "Kick kills");
  if (k == "throw") return c.T("Fırlatma", "Throw kills");
  if (k == "combo") return c.T("Kombo", "Combo kills");
  if (k == "streak") return c.T("Seri", "Best streak");
  if (k == "grave") return c.T("Mezardan", "Grave kills");
  if (k == "items") return c.T("Eşya", "Items");
  if (k == "bombs") return c.T("Bomba", "Bombs set");
  if (k == "goals") return c.T("Gol", "Key goals");
  if (k == "steals") return c.T("Çalma", "Key steals");
  if (k == "kahin") return c.T("Kumarbaz", "Gambler points");
  return "?";
}

int col_index(const std::string& k) {
  for (int i = 0; i < kStatsCols; ++i)
    if (k == kStatsColNames[i]) return i;
  return -1;
}

std::string value_text(const UiStatsRow& r, const std::string& k) {
  char b[32];
  if (k == "rate") {
    const uint64_t g = r.v[0], w = r.v[1];
    std::snprintf(b, sizeof b, "%d%%", g == 0 ? 0 : int((w * 100 + g / 2) / g));
    return b;
  }
  if (k == "kd") {
    const uint64_t kl = r.v[3], d = r.v[4];
    std::snprintf(b, sizeof b, "%.2f", d == 0 ? double(kl) : double(kl) / double(d));
    return b;
  }
  const int i = col_index(k.empty() ? "wins" : k);
  return i < 0 ? std::string("-") : std::to_string(r.v[size_t(i)]);
}

// what a refusal or a failure says
const char* note_text(const Ctx& c, const std::string& code) {
  if (code == "reset") return c.T("İstatistiklerin silindi.", "Your statistics were deleted.");
  if (code == "limit") return c.T("Çok fazla istek; biraz sonra tekrar dene.", "Too many requests; try again shortly.");
  if (code == "busy") return c.T("Sunucu meşgul; biraz sonra tekrar dene.", "Server busy; try again shortly.");
  if (code == "net") return c.T("Sunucuya ulaşılamadı.", "Could not reach the server.");
  return c.T("Geçersiz istatistik isteği.", "Invalid statistics request.");
}

std::string row_key(const UiStatsRow& r, bool own) { return (own ? "m:" : "t:") + std::to_string(r.rank) + ":" + r.name + ":" + r.device + (r.guest ? ":g" : ""); }

// The table's columns for this width. A column is as wide as the draft's (59 / 74) while the player's name keeps its room, else as wide as
// its title needs (never under 48: the title is a touch target); the wide set only where all seven fit.
constexpr float kRankW = 34.0f;
constexpr float kNameX = kRankW + 6.0f;
constexpr float kRightPad = 8.0f;
struct TCol {
  std::string key, label;
  float w = 0;
};
struct Table {
  std::vector<TCol> cols;
  float label_size = 13.0f;
  float cols_w = 0;
};
Table table_for(const Ctx& c, float W) {
  for (const bool wide : {true, false}) {
    if (wide && W < 560.0f) continue;
    Table t;
    t.label_size = wide ? 13.0f : 12.5f;
    for (const char* k : {"wins", "kills", "deaths", "kd", "rate", "streak", "games"}) {
      if (!wide && t.cols.size() == 4) break;
      TCol col;
      col.key = k;
      col.label = !wide && col.key == "wins" ? c.T("Galib.", "Wins") : col_label(c, col.key);
      col.w = std::max(48.0f, c.p.measure(Face::Bold, t.label_size, col.label).x + 6.0f);
      t.cols_w += col.w;
      t.cols.push_back(col);
    }
    const float room = W - kNameX - kRightPad - (wide ? 110.0f : 72.0f) - t.cols_w;   // what the columns may still take
    if (wide && room < 0) continue;
    float want = 0;
    for (const TCol& col : t.cols) want += std::max(0.0f, (wide ? 74.0f : 59.0f) - col.w);
    const float share = want > 0 ? std::clamp(room / want, 0.0f, 1.0f) : 0.0f;
    t.cols_w = 0;
    for (TCol& col : t.cols) {
      col.w += std::max(0.0f, (wide ? 74.0f : 59.0f) - col.w) * share;
      t.cols_w += col.w;
    }
    return t;
  }
  return Table{};   // not reached: the narrow set always returns
}
// the column the table is sorted by: the key itself, or "wins" for the default order and for a key that has no column here (an older
// app's bombs, items ...; Oran after a phone was turned to portrait)
std::string sorted_col(const Table& t, const std::string& sort) {
  for (const TCol& col : t.cols)
    if (col.key == sort) return sort;
  return "wins";
}
// a number of the table: as in the open row, only a K/D of 1000 and more loses its two decimals; smaller type until the column holds it
void draw_cell(const Painter& p, const UiStatsRow& r, const TCol& col, ImVec2 at, ImU32 colr) {
  std::string v = value_text(r, col.key);
  if (col.key == "kd" && v.size() > 6) v.resize(v.size() - 3);
  float size = 16.0f;
  while (size > 9.0f && p.measure(Face::Black, size, v).x > col.w - 3.0f) size -= 0.5f;
  p.text(at, Align::CenterCenter, Face::Black, size, colr, p.fit(v, Face::Black, size, col.w));
}

// brings a rectangle of the list into view (a row that opened, the question that opened at the end of the list); nothing in a list that
// does not scroll
void show_rect(const Ctx& c, const Rect& r) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  if ((w->Flags & ImGuiWindowFlags_ChildWindow) != 0)
    ImGui::ScrollToRectEx(w, ImRect(c.p.px(r.x0, r.y0), c.p.px(r.x1, r.y1 + 8)), ImGuiScrollFlags_KeepVisibleEdgeY);
}

MRow text_row(Ctx& c, const std::string& text, ImU32 colr, float size, float W) {
  MRow r;
  const float h = c.p.block_height(text, Face::Bold, size, W - 8);
  r.h = h + 8;
  r.gap_after = 8;
  r.draw = [=](Ctx& cc, const Rect& rc) { cc.p.text_block(ImVec2(rc.x0 + 4, rc.y0 + 4), text, Face::Bold, size, colr, W - 8, false); };
  return r;
}

// the device under a player's name, and "Misafir" for a guest on it
std::string device_text(const Ctx& c, const UiStatsRow& r) {
  return r.guest ? r.device + (r.device.empty() ? "" : "  ·  ") + c.T("Misafir", "Guest") : r.device;
}
// how the closed row draws the name and that line in the width the columns leave
float name_width(const Table& t, float W) { return W - kRightPad - t.cols_w - kNameX - 4; }
float name_size(const Painter& p, const std::string& name, float nw) {   // a name that would be cut is drawn a little smaller first
  float ns = 16.0f;
  while (ns > 13.0f && p.measure(Face::Black, ns, name).x > nw) ns -= 0.5f;
  return ns;
}
// [3.7 T-CILASON 7] XL-2: the open row says in full what its closed line had to cut: the name, the device and "Misafir" (empty: nothing was cut)
std::string cut_text(const Ctx& c, const UiStatsRow& r, const Table& t, float W) {
  const float nw = name_width(t, W);
  const std::string dev = device_text(c, r);
  const bool name = c.p.measure(Face::Black, name_size(c.p, r.name, nw), r.name).x > nw, device = c.p.measure(Face::Bold, 12, dev).x > nw;
  if (!name && !device) return {};
  return name && device ? r.name + "\n" + dev : name ? r.name : dev;   // each on its own line
}
constexpr float kCutSize = 13.5f, kCutLh = 18.0f;
float cut_height(const Ctx& c, const std::string& text, float W) { return text.empty() ? 0.0f : c.p.block_height(text, Face::Bold, kCutSize, W - 28, kCutLh) + 6; }

// the open row's numbers: two or three columns of "label  value"
float detail_height(float W) {
  const int per = W < 420.0f ? 2 : 3;
  const int lines = (kAllCount + per - 1) / per;
  return float(lines) * 24.0f + 10.0f;
}
void draw_detail(Ctx& c, const Rect& rc, const UiStatsRow& r, const std::string& cut, float cut_h) {
  const Painter& p = c.p;
  if (!cut.empty()) p.text_block(ImVec2(rc.x0 + 8, rc.y0 + 2), cut, Face::Bold, kCutSize, col::kSoft, rc.w() - 16, false, kCutLh);
  const int per = rc.w() < 420.0f ? 2 : 3;
  const float cw = rc.w() / float(per);
  for (int i = 0; i < kAllCount; ++i) {
    const float x = rc.x0 + float(i % per) * cw, y = rc.y0 + cut_h + 4 + float(i / per) * 24.0f;
    const std::string v = value_text(r, kAllKeys[i]);
    const float vw = p.measure(Face::Black, 14, v).x;
    p.text(ImVec2(x + 8, y + 11), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, p.fit(col_label(c, kAllKeys[i]), Face::Bold, 13.5f, cw - vw - 24));
    p.text(ImVec2(x + cw - 10, y + 11), Align::RightCenter, Face::Black, 14, col::kText, v);
  }
}

// The pad's focus follows what a press changed: the question's Vazgeç, the button again after it, the row that opened or closed. By name,
// looked up while the item draws in the next frame: a list that starts to scroll moves into its own window, where the item has another id.
void focus_next(const std::string& name) {
  if (nav_cursor_visible()) state().lb_focus = name;
}
void focus_if_asked(const std::string& name, const char* id) {   // right before the item's hit()
  UiState& st = state();
  if (st.prewarm || st.lb_focus != name) return;
  st.lb_focus.clear();
  st.nav_target = ImGui::GetID(id);
  st.nav_target_frame = ImGui::GetFrameCount() - 1;
}

// one table row: rank, name over device (and "Misafir"), the columns (54 high; + its numbers when open)
constexpr float kRowH = 54.0f;
MRow table_row(const Ctx& c, const UiStatsRow& r, const Table& t, float W, bool own) {
  MRow m;
  const std::string key = row_key(r, own);
  const bool open = state().lb_open == key;
  const std::string cut = open ? cut_text(c, r, t, W) : std::string();
  const float cut_h = cut_height(c, cut, W);
  m.h = kRowH + (open ? cut_h + detail_height(W) : 0.0f);
  m.gap_after = 6;
  m.draw = [r, t, key, cut, cut_h](Ctx& cc, const Rect& rc) {
    const Painter& p = cc.p;
    UiState& st = state();
    const bool op = st.lb_open == key;
    const Rect head = Rect::xywh(rc.x0, rc.y0, rc.w(), kRowH);
    ImGui::PushID(key.c_str());
    focus_if_asked(key, "row");
    const Hit h = hit(cc, head, "row");
    ImGui::PopID();
    p.rect_filled(rc, 14, h.hovered ? col::kRowHover : col::kRow);
    if (r.mine) p.rect_stroke(rc, 14, 2, col::kYellow);
    const std::string rank = r.rank == 0 ? std::string("–") : std::to_string(r.rank);
    p.text(ImVec2(head.x0 + kRankW / 2 + 2, head.cy()), Align::CenterCenter, Face::Black, 17, r.rank >= 1 && r.rank <= 3 ? col::kYellow : col::kSoft, rank);
    float x = head.x1 - kRightPad - t.cols_w;
    const float nx = head.x0 + kNameX, nw = x - nx - 4;
    const std::string dev = device_text(cc, r);
    const float ns = name_size(p, r.name, nw);
    p.text(ImVec2(nx, dev.empty() ? head.cy() : head.cy() - 9), Align::LeftCenter, Face::Black, ns, col::kText, p.fit(r.name, Face::Black, ns, nw));
    if (!dev.empty()) p.text(ImVec2(nx, head.cy() + 11), Align::LeftCenter, Face::Bold, 12, col::kSoft, p.fit(dev, Face::Bold, 12, nw));
    const std::string sorted = sorted_col(t, cc.in.stats.sort);
    for (const TCol& tc : t.cols) {
      draw_cell(p, r, tc, ImVec2(x + tc.w / 2, head.cy()), tc.key == sorted ? col::kYellow : col::kText);
      x += tc.w;
    }
    if (op) draw_detail(cc, Rect{rc.x0 + 6, head.y1, rc.x1 - 6, rc.y1}, r, cut, cut_h);
    if (h.focused) focus_ring(cc, rc, 14);
    if (op && st.lb_show && !st.prewarm) {
      st.lb_show = false;
      show_rect(cc, rc);
    }
    if (h.clicked) {
      st.lb_open = op ? std::string() : key;
      st.lb_show = !op;
      focus_next(key);
    }
  };
  return m;
}

// the switch's width and Yenile's: the titles' "up" goes to the one above them
float switch_w(const Ctx& c, float w, float refresh) {
  return std::min(w - refresh - 12, c.p.measure(Face::Black, 15, c.T("İstatistiklere gir", "Join the statistics")).x + 48);
}
float refresh_w(float w) { return std::min(170.0f, w * 0.36f); }

// The column titles over the table: each a button that sorts by its column ("sort_kills": the item's name). The band is 34 high; the
// target also takes the gaps above (8) and below (6): 48 dp for a finger.
MRow header_row(const Table& t) {
  MRow m;
  m.h = 34;
  m.gap_after = 6;
  m.draw = [t](Ctx& cc, const Rect& rc) {
    const Painter& p = cc.p;
    p.rect_filled(rc, 12, col::kPanelSolid);
    float x = rc.x1 - kRightPad - t.cols_w;
    p.text(ImVec2(rc.x0 + kNameX, rc.cy()), Align::LeftCenter, Face::Bold, 13, col::kSoft, p.fit(cc.T("Oyuncu", "Player"), Face::Bold, 13, x - rc.x0 - kNameX - 4));
    const std::string sorted = sorted_col(t, cc.in.stats.sort);
    const float rw = refresh_w(rc.w()), mid = (rc.x0 + switch_w(cc, rc.w(), rw) + rc.x1 - rw) / 2;
    for (const TCol& tc : t.cols) {
      const bool sel = tc.key == sorted;
      const Hit h = hit(cc, Rect{x, rc.y0 - 8, x + tc.w, rc.y1 + 6}, ("sort_" + tc.key).c_str());
      nav_link(ImGuiDir_Up, x + tc.w / 2 < mid ? "lb_on" : "lb_refresh");
      const Rect cell{x + 1, rc.y0 + 3, x + tc.w - 1, rc.y1 - 3};
      if (h.hovered) p.rect_filled(cell, 9, col::kRowHover);
      p.text(ImVec2(x + tc.w / 2, rc.cy()), Align::CenterCenter, Face::Bold, t.label_size, sel ? col::kYellow : h.hovered || h.focused ? col::kText : col::kSoft,
             p.fit(tc.label, Face::Bold, t.label_size, tc.w));
      if (h.focused) focus_ring(cc, cell.expand(-3), 6);
      if (h.clicked && !sel) {
        state().lb_note_low = false;
        cc.emit(UiActionKind::StatsSort, 0, -1, tc.key == "wins" ? std::string() : tc.key);
      }
      x += tc.w;
    }
  };
  return m;
}

}  // namespace

float leaders_button(Ctx& c, const Rect& r, bool icon_only) {
  if (!c.in.stats.available) return 0.0f;
  const char* text = c.T("Liderlik", "Leaderboard");
  const float w = icon_only ? r.h() : std::min(r.w(), c.p.measure(Face::Black, 16, text).x + 58);
  const Rect b = Rect::xywh(r.x1 - w, r.y0, w, r.h());
  bool clicked = false;
  if (icon_only) clicked = icon_button(c, b, "leaders_open", Icon::Trophy).clicked;
  else clicked = button(c, b, "leaders_open", Btn::Nav, Icon::Trophy, text, 16).clicked;
  if (clicked) c.emit(nav_action(AppState::Leaders));
  return w;
}

void draw_leaders(Ctx& c) {
  const UiStats& sd = c.in.stats;
  UiState& st = state();
  const bool mob = mobile_layout(c);
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Liderlik Tablosu", "Leaderboard");
  t.icon = TitleIcon{Icon::Trophy, rgb(255, 214, 92), rgb(214, 140, 20)};
  Rect body, col;
  if (mob) {
    const MobileChrome ch = mobile_chrome(c, t);
    if (ch.back) c.emit(UiActionKind::Back);
    body = ch.body;
    col = body;
  } else {
    const Chrome ch = chrome(c, t, true, true);
    nav_link(ImGuiDir_Down, st.lb_first);   // [3.7 T-CILASON 7] XL-3: nothing stands under Geri in a wide window; Down enters the board all the same
    if (ch.back) c.emit(UiActionKind::Back);
    body = ch.body;
    const float w = std::min(body.w(), 900.0f);
    col = Rect{body.cx() - w / 2, body.y0, body.cx() + w / 2, body.y1};
  }
  const float W = col.w() - 12;
  const Table table = table_for(c, W);
  const bool has_table = sd.state != UiStatsState::Off && !sd.rows.empty();
  const std::string sorted = sorted_col(table, sd.sort);
  // a remembered order without a column here falls back to wins, once: what the table shows is always the order of its yellow column
  if (has_table && !st.prewarm) {
    if (sd.sort.empty() || sorted == sd.sort) st.lb_fell.clear();
    else if (st.lb_fell != sd.sort) {
      st.lb_fell = sd.sort;
      c.emit(UiActionKind::StatsSort);
    }
  }
  // the last answer's note, once (reset done, a refusal): under the switch, or over the reset button when that was what the player pressed
  const auto note_row = [&]() { return text_row(c, note_text(c, sd.note), sd.note == "reset" ? col::kGreen : col::kRedText, 15.5f, W); };
  std::vector<MRow> rows;
  {   // the switch and Yenile
    MRow r;
    r.h = 48;
    r.gap_after = 6;
    r.draw = [has_table, sorted](Ctx& cc, const Rect& rc) {
      const UiStats& s = cc.in.stats;
      const float rb = refresh_w(rc.w());
      state().lb_first = ImGui::GetID("lb_on");
      const bool sw = checkbox(cc, Rect::xywh(rc.x0, rc.y0, switch_w(cc, rc.w(), rb), 48), "lb_on", s.on, cc.T("İstatistiklere gir", "Join the statistics"));
      if (has_table) nav_link(ImGuiDir_Down, ("sort_" + sorted).c_str());   // no title stands under the switch of a wide window
      if (sw && !s.busy) {
        state().lb_note_low = false;
        cc.emit(UiActionKind::StatsToggle, s.on ? 0 : 1);
      }
      if (button(cc, Rect::xywh(rc.x1 - rb, rc.y0, rb, 48), "lb_refresh", Btn::Nav, Icon::Retry, cc.T("Yenile", "Refresh"), 17).clicked) {
        state().lb_note_low = false;
        cc.emit(UiActionKind::StatsRefresh);
      }
    };
    rows.push_back(r);
  }
  rows.push_back(text_row(c, c.T("Açıkken bu cihazda oynanan internet maçları sayılır.", "While on, internet matches played on this device are counted."),
                          col::kMuted, 14, W));
  if (!sd.note.empty() && !st.lb_note_low) rows.push_back(note_row());
  if (sd.state == UiStatsState::Off) {
    rows.push_back(text_row(c, c.T("Bu sunucuda liderlik tablosu yok.", "This server has no leaderboard."), col::kSoft, 18, W));
  } else {
    if (sd.rows.empty()) {
      MRow r;
      r.h = 120;
      r.gap_after = 8;
      const bool loading = sd.state == UiStatsState::Loading || sd.state == UiStatsState::Idle;
      const bool failed = sd.state == UiStatsState::Failed;
      r.draw = [loading, failed](Ctx& cc, const Rect& rc) {
        const Painter& p = cc.p;
        const ImVec2 c0(rc.cx(), rc.y0 + 36);
        p.circle_filled(c0, 30, col::kRow);
        if (loading) paint_spinner(p, c0, 18, ImGui::GetTime(), col::kHoverBlue);
        else paint_icon(p, c0, Icon::Trophy, 28, col::kHoverBlue);
        const char* head = loading ? cc.T("Liderlik tablosu alınıyor…", "Getting the leaderboard…")
                           : failed ? cc.T("Sunucuya ulaşılamadı.", "Could not reach the server.")
                                    : cc.T("Henüz kayıt yok.", "No entries yet.");
        p.text(ImVec2(rc.cx(), rc.y0 + 92), Align::CenterCenter, Face::Display, 21, col::kText, p.fit(head, Face::Display, 21, rc.w() - 8));
      };
      rows.push_back(r);
    } else {
      rows.push_back(header_row(table));
      for (const UiStatsRow& r : sd.rows) rows.push_back(table_row(c, r, table, W, false));
    }
    if (!sd.mine.empty()) {
      rows.push_back(text_row(c, c.T("Senin satırların", "Your rows"), col::kYellow, 17, W));
      for (const UiStatsRow& r : sd.mine) rows.push_back(table_row(c, r, table, W, true));
    }
  }
  if (!sd.note.empty() && st.lb_note_low) rows.push_back(note_row());
  {   // "İstatistiklerimi sıfırla" and its question
    MRow r;
    const char* q = c.T("Bu cihazın bütün istatistikleri silinsin mi? Geri alınamaz.", "Delete all statistics of this device? This cannot be undone.");
    const float qh = c.p.block_height(q, Face::Bold, 16, W - 8);
    r.h = st.lb_confirm ? qh + 12 + 50 : 50.0f;
    r.gap_after = 14;
    r.draw = [q, qh](Ctx& cc, const Rect& rc) {
      UiState& s2 = state();
      const bool busy = cc.in.stats.busy;
      if (!s2.lb_confirm) {
        const char* t2 = cc.T("İstatistiklerimi sıfırla", "Reset my statistics");
        const float bw = std::min(rc.w(), cc.p.measure(Face::Black, 17, t2).x + 60);
        if (!busy) focus_if_asked("lb_reset", "lb_reset");   // after the reset itself: once the answer is there
        if (button(cc, Rect::xywh(rc.x0, rc.y0, bw, 50), "lb_reset", busy ? Btn::Off : Btn::Danger, Icon::Close, t2, 17, false, !busy).clicked && !busy) {
          s2.lb_confirm = s2.lb_show = true;
          s2.lb_note_low = false;
          focus_next("lb_reset_no");
        }
        return;
      }
      cc.p.text_block(ImVec2(rc.x0 + 4, rc.y0), q, Face::Bold, 16, col::kText, rc.w() - 8);
      const float y = rc.y0 + qh + 12, gap = 12;
      const float bw = std::min(220.0f, (rc.w() - gap) / 2);
      if (button(cc, Rect::xywh(rc.x0, y, bw, 50), "lb_reset_yes", Btn::Danger, std::nullopt, cc.T("Sıfırla", "Reset"), 17).clicked) {
        s2.lb_confirm = false;
        s2.lb_note_low = true;
        focus_next("lb_reset");
        cc.emit(UiActionKind::StatsReset);
      }
      focus_if_asked("lb_reset_no", "lb_reset_no");
      if (button(cc, Rect::xywh(rc.x0 + bw + gap, y, bw, 50), "lb_reset_no", Btn::Nav, std::nullopt, cc.T("Vazgeç", "Cancel"), 17, true).clicked) {
        s2.lb_confirm = false;
        focus_next("lb_reset");
      }
      if (s2.lb_show && !s2.prewarm) {   // the question opens at the end of the list: all of it in view
        s2.lb_show = false;
        show_rect(cc, rc);
      }
    };
    rows.push_back(r);
  }
  if (!c.modal && back_pressed()) {   // B / Esc: the open question or row closes first, then the board
    if (st.lb_confirm) {
      st.lb_confirm = false;
      focus_next("lb_reset");
    } else if (!st.lb_open.empty()) {
      focus_next(st.lb_open);
      st.lb_open.clear();
    }
    else c.emit(UiActionKind::Back);
  }
  mobile_rows(c, Rect{col.x0, body.y0, col.x1, body.y1}, "m_leaders", rows);
}

}  // namespace blt2::ui::screens
