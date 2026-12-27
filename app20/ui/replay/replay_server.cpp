// app20/ui/replay/replay_server.cpp -- [B5-2] the "Sunucu" tab of Tekrarlar (docs/v35/B5-2.md): the internet server's stored matches.
// The tab pills (a segmented control: pad / touch / mouse like the others), the rows (date, players, length, size, Oynat), the
// loading / empty / unavailable / failed cards and the download progress and error cards. The texts are approved by the owner
// (23 Nov 2026, B5-FMT2 decision 4: docs/v35/B5-2.md section "Texts", with the `old` heading "Sunucu güncel değil."). No game
// image is ever drawn.
#include <algorithm>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

#include "imgui_internal.h"
#include "ui/replay/replay_ui.h"
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/widgets.h"

namespace blt2::ui::replay {

namespace {

// [3.7 P-ANALIZ] the list being drawn offers «Analiz» (UiSrvReplays::can_analyse)
bool can_analyse_now = false;
void emit_s(std::vector<ReplayAction>& out, ReplayActionKind k, const std::string& path = {}, int value = 0) {
  if (state().prewarm) return;
  ReplayAction a;
  a.kind = k;
  a.path = path;
  a.value = value;
  out.push_back(std::move(a));
}

// [3.7 P-CILA2 H-429] the pad's way into and out of the tab's cards. A card's buttons sit centred far below the pills (1280x720:
// about 230 points down and 300 to the left of them), outside the natural navigation's reach downwards (widgets.cpp pick_target: three
// item heights), and "up" from them fell back to the top bar: on the desktop, Switch and PS4 layouts the pills and "Geri" could not
// reach «Yenile» (the owner on the PS4, 16 Dec 2026). Now: down from either pill (and from "Geri" where the pills are not between)
// goes to the card's first button, up from a card button goes to the Sunucu pill; the opposite key still goes back where it came from.
ImGuiID pill_id(int cell) {
  char sid[8];
  std::snprintf(sid, sizeof sid, "seg%d", cell);
  ImGui::PushID("rp_srv_tabs");
  const ImGuiID id = ImGui::GetID(sid);
  ImGui::PopID();
  return id;
}
void card_ways_in(const Ctx& c, const char* first) {
  if (state().prewarm) return;
  for (int i = 0; i < 2; ++i) cell_nav("rp_srv_tabs", i, ImGuiDir_Down, first);
  if (screens::mobile_layout(c)) return;   // the phones: the pills lie between "Geri" and the card (the natural move reaches them)
  if (ImGui::GetFocusID() != ImGui::GetID("back")) return;
  if (ImGui::IsKeyPressed(ImGuiKey_DownArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown)) {
    state().nav_target = ImGui::GetID(first);
    state().nav_target_frame = ImGui::GetFrameCount();
  }
}
// [3.7 P-CILA2 H-429] what the tab shows (rows, a card with a button, the loading card) and the content item that last had the focus:
// when the view changes under a focused content item (Yenile pressed -> loading -> the list, an empty / failed answer, a download
// ends or is cancelled, a card is closed), the new view's default item takes the focus instead of a vanished one (a pad press would
// otherwise start from the vanished item's place). The loading card has no button: the focus waits there for the answer.
// A row's button that a card replaced (Oynat -> the download card) gets the focus back when the rows return with it.
enum class SrvView { None, Rows, Loading, Card };
SrvView g_view = SrvView::None;
ImGuiID g_content_focus = 0;
bool g_content_is_row = false;
ImGuiID g_row_back = 0;   // the row button to focus again when the rows come back
void view_shown(SrvView v, const void* which) {
  static const void* g_which = nullptr;   // which card (the same view kind can be another card)
  if (state().prewarm) return;
  if (v == g_view && which == g_which) return;
  const bool stale = g_content_focus != 0 && ImGui::GetFocusID() == g_content_focus;
  if (g_view == SrvView::Rows && stale && g_content_is_row) g_row_back = g_content_focus;
  if (v != SrvView::Loading && stale) {
    state().want_default_focus = true;   // the new view's default item (row 0, the card's first button) ...
    if (v == SrvView::Rows && g_row_back != 0) {   // ... or the row that was left, when it is still there (drawn after row 0)
      state().nav_target = g_row_back;
      state().nav_target_frame = ImGui::GetFrameCount() - 1;
    }
  }
  if (v == SrvView::Rows) g_row_back = 0;
  g_view = v;
  g_which = which;
}
void note_focus(bool row = false) {
  if (state().prewarm || !ImGui::IsItemFocused()) return;
  g_content_focus = ImGui::GetItemID();
  g_content_is_row = row;
}

std::string dur_s(uint32_t ms) {
  const uint32_t s = (ms + 500) / 1000;
  char b[24];
  if (s >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", s / 3600, (s / 60) % 60, s % 60);
  else std::snprintf(b, sizeof b, "%u:%02u", s / 60, s % 60);
  return b;
}

// "52 KB" / "1,2 MB" (a comma in Turkish)
std::string size_s(const Ctx& c, uint64_t bytes) {
  char b[32];
  if (bytes < 1000000) {
    std::snprintf(b, sizeof b, "%u KB", unsigned(std::max<uint64_t>(1, (bytes + 500) / 1000)));
    return b;
  }
  std::snprintf(b, sizeof b, "%.1f MB", double(bytes) / 1e6);
  std::string s = b;
  if (c.lang == Lang::Tr) {
    const size_t i = s.find('.');
    if (i != std::string::npos) s[i] = ',';
  }
  return s;
}

struct Say {
  const char* head;
  const char* body;
};

// what a problem code says (cards of the list and of a failed download)
Say say_of(const Ctx& c, const std::string& code) {
  if (code == "off")
    return {c.T("Bu sunucuda tekrar kaydı yok.", "This server keeps no replays."),
            c.T("Sunucu oyunları saklamıyor. Saklayan bir sunucuya bağlanınca burada görünür.",
                "The server does not store games. They show up here on a server that does.")};
  if (code == "old")
    return {c.T("Sunucu güncel değil.", "The server is not up to date."),   // [B5-FMT2] owner, 23 Nov 2026
            c.T("Sunucu daha eski bir sürüm; sunucu tekrarları onu güncelleyince burada görünür.",
                "The server runs an older version; its replays show up here once it is updated.")};
  if (code == "net")
    return {c.T("Sunucuya ulaşılamadı.", "Could not reach the server."),
            c.T("İnternet bağlantını kontrol edip tekrar dene. İndirme kaldığı yerden devam eder.",
                "Check your connection and try again. A download continues where it stopped.")};
  if (code == "busy")
    return {c.T("Sunucu şu an meşgul.", "The server is busy right now."), c.T("Birkaç dakika sonra tekrar dene.", "Try again in a few minutes.")};
  if (code == "notfound")
    return {c.T("Bu oyun sunucudan silinmiş.", "This game was deleted from the server."), c.T("Listeden kaldırıldı.", "It was taken off the list.")};
  if (code == "disk")
    return {c.T("Dosya diske yazılamadı.", "The file could not be written to the disk."),
            c.T("Yer açıp tekrar dene.", "Free some space and try again.")};
  return {c.T("Dosya okunamadı.", "The file could not be read."),
          c.T("Sunucudan gelen dosya bozuk ya da değişmiş. Tekrar dene ile baştan indirilir.", "The file from the server is damaged or changed. Try again downloads it anew.")};
}

float card_k(const Ctx& c) { return c.f.mob == Mob::PhoneL ? 0.6f : 1.0f; }

// a centred card: an icon, a head, a body and up to two buttons (the first one focused)
void status_card(Ctx& c, const Rect& area, Icon icon, bool bad, const char* head, const char* body, const char* b1, const char* id1,
                 ReplayActionKind k1, const char* b2, const char* id2, ReplayActionKind k2, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const float k = card_k(c);
  const float w = std::min(area.w() - 40.0f, 620.0f);
  const float cx = area.cx();
  float y = area.y0 + (k < 1.0f ? 8.0f : std::max(24.0f, area.h() * 0.10f));
  const ImVec2 cc(cx, y + 40 * k);
  p.circle_filled(cc, 38 * k, col::kRow);
  p.dashed_rrect(Rect::center_size(cc, 76 * k, 76 * k), 38 * k, bad ? col::kErrorBorder : col::kDash, 2);
  paint_icon(p, cc, icon, 30 * k, bad ? col::kErrorText : col::kHoverBlue);
  y += 96 * k;
  if (!state().prewarm) {   // ui_host checks: what the card says
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(head);
    if (body && *body) BLT2_TEST_TEXT(body);   // [3.7 P-CILA2] its body too (a wrapped body is several drawn lines)
  }
  y += p.text_block(ImVec2(cx, y), head, Face::Display, k < 1.0f ? 22.0f : 26.0f, bad ? col::kErrorText : col::kText, w, true) + 8;
  if (body && *body) y += p.text_block(ImVec2(cx, y), body, Face::Bold, 16, col::kMuted, std::min(520.0f, w), true) + 14;
  const float bh = 54, bw = std::min(210.0f, (w - 12) / (b2 ? 2.0f : 1.0f));
  const float tot = b2 ? 2 * bw + 12 : bw;
  if (b1) {
    const bool hit1 = button(c, Rect::xywh(cx - tot / 2, y, bw, bh), id1, Btn::Yellow, std::nullopt, b1, 19, true).clicked;
    nav_link(ImGuiDir_Up, pill_id(1));   // [3.7 P-CILA2 H-429]
    note_focus();
    if (hit1) emit_s(out, k1);
  }
  if (b2) {
    const bool hit2 = button(c, Rect::xywh(cx - tot / 2 + bw + 12, y, bw, bh), id2, Btn::Nav, std::nullopt, b2, 19).clicked;
    nav_link(ImGuiDir_Up, pill_id(1));
    note_focus();
    if (hit2) emit_s(out, k2);
  }
  if (b1) card_ways_in(c, id1);
}

void loading_card(Ctx& c, const Rect& area) {
  const Painter& p = c.p;
  const float k = card_k(c);
  const ImVec2 cc(area.cx(), area.y0 + (k < 1.0f ? 50.0f : std::max(90.0f, area.h() * 0.28f)));
  paint_spinner(p, cc, 24 * k, ImGui::GetTime(), col::kHoverBlue);
  const char* head = c.T("Sunucudaki oyunlar alınıyor…", "Getting the games on the server…");
  if (!state().prewarm) {
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(head);
  }
  p.text(ImVec2(cc.x, cc.y + 56 * k), Align::CenterCenter, Face::Display, k < 1.0f ? 20.0f : 24.0f, col::kText, head);
}

void download_card(Ctx& c, const Rect& area, const UiSrvReplays& s, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const float k = card_k(c);
  const float w = std::min(area.w() - 40.0f, 700.0f);
  const float cx = area.cx();
  float y = area.y0 + (k < 1.0f ? 6.0f : std::max(24.0f, area.h() * 0.10f));
  const char* head = c.T("Oyun indiriliyor", "Downloading the game");
  if (!state().prewarm) {
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(head);
  }
  p.text(ImVec2(cx, y + 20), Align::CenterCenter, Face::Display, k < 1.0f ? 24.0f : 32.0f, col::kText, head);
  y += 52 * k;
  p.text(ImVec2(cx, y), Align::CenterCenter, Face::Bold, 17, col::kSoft, p.fit(s.dl_title, Face::Bold, 17, w));
  y += 44 * k;
  const Rect track = Rect::xywh(cx - w / 2, y, w, 18);
  p.rect_filled(track, 9, col::kRow);
  p.rect_stroke(track, 9, 2, col::kPanelBorder);
  const float f = s.dl_total > 0 ? std::min(1.0f, float(double(s.dl_got) / double(s.dl_total))) : 0.0f;
  if (f > 0.01f) p.rect_filled(Rect::xywh(track.x0, track.y0, std::max(18.0f, track.w() * f), track.h()), 9, col::kYellow);
  y += 40 * k;
  char b[160];
  std::snprintf(b, sizeof b, "%d%%  \xC2\xB7  %s / %s", int(f * 100.0f), size_s(c, s.dl_got).c_str(), size_s(c, s.dl_total).c_str());
  p.text(ImVec2(cx, y), Align::CenterCenter, Face::Black, 19, col::kText, b);
  y += 34 * k;
  p.text_block(ImVec2(cx, y),
               s.dl_waiting ? c.T("Sunucu meşgul, birazdan tekrar denenecek.", "The server is busy; trying again in a moment.")
               : s.dl_keep  ? c.T("İndirme bitince bu cihaza kaydedilir.", "It is kept on this device when the download is done.")   // [3.7 P-ANLAR]
                            : c.T("İndirme bitince oyun kendiliğinden başlar.", "The game starts by itself when the download is done."),
               Face::Bold, 16, s.dl_waiting ? col::kYellow : col::kMuted, w, true);
  y += 60 * k;
  const bool cancel = button(c, Rect::xywh(cx - 110, y, 220, 56), "rp_srv_cancel", Btn::Danger, Icon::Close, c.T("Vazgeç", "Cancel"), 20, true).clicked;
  nav_link(ImGuiDir_Up, pill_id(1));   // [3.7 P-CILA2 H-429]
  note_focus();
  card_ways_in(c, "rp_srv_cancel");
  if (cancel) emit_s(out, ReplayActionKind::ServerCancel);
}

void error_card(Ctx& c, const Rect& area, const UiSrvReplays& s, std::vector<ReplayAction>& out) {
  const Say say = say_of(c, s.dl_error);
  const bool again = s.dl_error != "notfound" && s.dl_error != "off";
  status_card(c, area, Icon::Close, true, c.T("Oyun indirilemedi.", "The game could not be downloaded."), say.body,
              again ? c.T("Tekrar dene", "Try again") : c.T("Kapat", "Close"), again ? "rp_srv_retry" : "rp_srv_close",
              again ? ReplayActionKind::ServerRetry : ReplayActionKind::ServerClose, again ? c.T("Kapat", "Close") : nullptr, "rp_srv_close",
              ReplayActionKind::ServerClose, out);
  (void)say.head;
}

// [3.6 I-EKRAN] One server game's content, shared by the desktop row (row_desktop) and the phone card (draw_server_rows_mobile):
// the date, the players (dots, names, how many), the length, the size or "İndirildi", the button and its focus. The layouts
// only place and size them; the action is the same. A field added here shows on both.
struct SrvRowView {
  std::string when;
  std::vector<int> slots;   // the players' dots (at most 8)
  std::string names;
  std::string count;        // "4 oyuncu"
  std::string where;        // [3.7 P-YEREL] "Sunucu", or for a match a player sent in "LAN · Ayşe"
  std::string dur, size;
  const char* size_label;   // "İndirildi" / "Boyut"
  bool cached;
  const char* label_long;   // "Oynat" / "İndir ve oynat"
  const char* label_short;  // "Oynat" / "İndir, oynat"
  std::optional<Icon> icon;
  char id[40];
  bool focus;
  // [3.7 P-ANALIZ] «Analiz» on a downloaded row (ana: the button; analysed: the mark instead)
  bool ana = false, analysed = false;
  char id_ana[40];
  bool ozet = false;   // [3.7 P-OZET] the column's button is «Maç özeti» (an analysed replay with moments; its mark says «Özet hazır»)
  // [3.7 P-ANLAR] «Kaydet» (keep: the button; kept: the Kalıcı mark instead)
  bool keep = false, kept = false;
  char id_keep[40];
};
SrvRowView srv_row_view(const Ctx& c, const UiSrvEntry& e, int idx, bool focus_this) {
  SrvRowView v;
  v.when = e.when;
  for (size_t i = 0; i < std::min<size_t>(e.players.size(), 8); ++i) v.slots.push_back(e.players[i].slot);
  for (size_t i = 0; i < e.players.size(); ++i) v.names += (i ? ", " : "") + e.players[i].name;
  char pc[48];
  std::snprintf(pc, sizeof pc, c.T("%d oyuncu", e.players.size() == 1 ? "%d player" : "%d players"), int(e.players.size()));   // [3.7 T-CILA6] English singular for 1
  v.count = pc;
  v.where = e.src.empty() ? c.T("Sunucu", "Server") : e.src == "party" ? c.T("Parti", "Party") : "LAN";   // [3.7 P-YEREL]
  if (!e.src.empty() && !e.by.empty()) v.where += "  \xC2\xB7  " + e.by;
  v.dur = dur_s(e.duration_ms);
  v.size = size_s(c, e.size_bytes);
  v.cached = e.cached;
  v.size_label = e.cached ? c.T("İndirildi", "Saved") : c.T("Boyut", "Size");
  v.label_long = e.cached ? c.T("Oynat", "Play") : c.T("İndir ve oynat", "Download, play");
  v.label_short = e.cached ? c.T("Oynat", "Play") : c.T("İndir, oynat", "Get, play");
  if (e.cached) v.icon = Icon::Play;
  std::snprintf(v.id, sizeof v.id, "rp_srv_play_%d", idx);
  v.focus = focus_this;
  std::snprintf(v.id_ana, sizeof v.id_ana, "rp_srv_ana_%d", idx);
  v.analysed = e.cached && e.analysed;
  v.ana = can_analyse_now && e.cached && !e.analysed;
  v.ozet = can_analyse_now && v.analysed && e.ozet > 0;   // [3.7 P-OZET]
  std::snprintf(v.id_keep, sizeof v.id_keep, "rp_srv_keep_%d", idx);
  v.kept = e.kept;
  v.keep = !e.kept;
  return v;
}
void srv_open(std::vector<ReplayAction>& out, const UiSrvEntry& e) { emit_s(out, ReplayActionKind::ServerOpen, e.id); }
void srv_analyse(std::vector<ReplayAction>& out, const UiSrvEntry& e) { emit_s(out, ReplayActionKind::Analyse, e.id, 1); }   // [3.7 P-ANALIZ]
void srv_keep(std::vector<ReplayAction>& out, const UiSrvEntry& e) { emit_s(out, ReplayActionKind::ServerKeep, e.id); }   // [3.7 P-ANLAR]
void srv_summary(const SrvRowView& v, const UiSrvEntry& e) {   // [3.7 P-OZET] its window first
  summary_dialog_open(e.id, true, v.when + (v.names.empty() ? std::string() : "  \xC2\xB7  " + v.names), e.ozet, e.ozet_stars, e.ozet_ms);
}
// [3.7 P-OZET] the row's mark: «Özet hazır» (the desktop adds its stars), «Öne çıkan an yok», «Analiz edildi», else the size's label
const char* srv_mark(const Ctx& c, const SrvRowView& v, const UiSrvEntry& e) {
  if (e.ozet_auto) return c.T("Analiz ediliyor", "Analysing");   // [3.7 Q-TELEFON3] as a device row's badge
  if (!v.analysed) return v.size_label;
  if (e.ozet > 0) return c.T("Özet hazır", "Summary ready");
  if (e.ozet == 0) return c.T("Öne çıkan an yok", "No highlights");
  return c.T("Analiz edildi", "Analysed");
}
// ui_host checks: what the row says of its summary (once: the board's texts are not cleared every frame)
void srv_mark_said(const std::string& shown) {
#if BLT2_UI_TEST_HOOKS
  std::vector<std::string>& tv = state().bahis_texts;
  const std::string k = "srv:mark:" + shown;
  if (std::find(tv.begin(), tv.end(), k) == tv.end()) tv.push_back(k);
#else
  (void)shown;
#endif
}
float srv_dots(const Painter& p, float x, float y, const std::vector<int>& slots) {
  for (const int s : slots) {
    p.circle_filled(ImVec2(x + 5, y), 5, player_col(s));
    x += 13;
  }
  return x;
}

// one row of the list (desktop): date and players on the left, length and size, Oynat
void row_desktop(Ctx& c, const Rect& rect, const UiSrvEntry& e, int idx, bool focus_this, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const SrvRowView v = srv_row_view(c, e, idx, focus_this);
  p.rect_filled(rect, 18, col::kRow);
  p.rect_stroke(rect, 18, 2, col::kPanelBorder);
  const float cy = rect.cy();
  const bool nar = c.f.narrow;
  const float bw = nar ? 150.0f : 190.0f, bh = 52, dur_w = nar ? 66.0f : 90.0f, size_w = nar ? 70.0f : 96.0f;
  const float x_btn = rect.x1 - 14 - bw;
  const float aw = can_analyse_now ? (nar ? 96.0f : 124.0f) : 0.0f;   // [3.7 P-ANALIZ] its column (every row: the columns line up)
  const float x_ana = x_btn - 12 - aw;
  const float kw = nar ? 88.0f : 116.0f;   // [3.7 P-ANLAR] «Kaydet» / Kalıcı
  const float x_keep = (aw > 0 ? x_ana : x_btn) - 12 - kw;
  float x = rect.x0 + 20;
  const float date_w = nar ? 128.0f : 150.0f;
  // [3.7 P-CILA4] (CILA3-3) 800x600: the names and the player count ran into «Süre»: there the length stands over the size, without their labels
  const float x_size = x_keep - 12 - size_w;
  const bool tight = nar && x_size - dur_w - 14 - (x + date_w) < 110;
  const float x_dur = tight ? x_size : x_size - dur_w;
  const float x_date = x;
  x += date_w;
  const float room_w = std::max(60.0f, x_dur - x - 14);
  const float px = srv_dots(p, x, cy - 8, v.slots);
  if (room_w - (px - x) - 6 > 24)   // [3.7 P-CILA4] eight dots leave no room for a name: no lone "…" under the length
    p.text(ImVec2(px + 6, cy - 8), Align::LeftCenter, Face::Black, 17, col::kText, p.fit(v.names, Face::Black, 17, room_w - (px - x) - 6));
  // [3.7 P-OZET] «Özet hazır · N» (the star after it) / «Öne çıkan an yok»: after the player count, where both fit; else in the count's
  // place or under the size, whichever has more room (a narrow window). «Analiz edildi» / the size's label stay under the size
  const float fs = nar ? 13.5f : 14.5f;
  const bool oz_mark = e.ozet_auto || (v.analysed && (e.ozet >= 0 || tight));
  int oz_at = 0;   // 0: after the count, 1: in the count's place, 2: under the size, 3: a third line under the date ([3.7 P-CILA3], a narrow window)
  if (oz_mark) {
    std::string t = srv_mark(c, v, e);
    bool stars = e.ozet > 0 && e.ozet_stars > 0;
    if (stars) t += " \xC2\xB7 " + std::to_string(e.ozet_stars);
    const float sw = stars ? 16.0f : 0.0f;
    const float tw = p.measure(Face::Bold, fs, t).x + sw;
    const float cw = p.measure(Face::Bold, fs, v.count).x + 8;
    const float dot = p.measure(Face::Bold, fs, "\xC2\xB7  ").x;
    const float names_room = (x_dur - 14) - x, size_room = tight ? 0.0f : (x_keep - 12) - x_size;
    oz_at = cw + dot + tw <= names_room ? 0 : names_room >= size_room ? 1 : 2;
    if (tw > std::max(names_room, size_room)) {
      oz_at = 3;
      if (tw > date_w - 6) t = srv_mark(c, v, e), stars = false;   // EN: without the count, as on a phone
    }
    const float x0 = oz_at == 0 ? x + cw + dot : oz_at == 1 ? x : oz_at == 2 ? x_size : x_date;
    const float yy = oz_at == 3 ? cy + 23 : oz_at == 2 ? cy + 14 : cy + 15;
    const std::string shown = p.fit(t, Face::Bold, fs, (oz_at == 3 ? date_w - 6 : oz_at == 2 ? size_room : (x_dur - 14) - x0) - (stars ? sw : 0.0f));
    if (oz_at == 0) p.text(ImVec2(x + cw, yy), Align::LeftCenter, Face::Bold, fs, col::kMuted, "\xC2\xB7");
    p.text(ImVec2(x0, yy), Align::LeftCenter, Face::Bold, fs, e.ozet_auto ? col::kAccent : e.ozet != 0 ? col::kGreen : col::kMuted, shown);
    if (stars && shown == t) star_icon(p, ImVec2(x0 + tw - sw + 10, yy), 6.5f, col::kYellow);
    srv_mark_said(shown);
  }
  p.text(ImVec2(x_date, oz_at == 3 ? cy - 20 : cy - 11), Align::LeftCenter, Face::Black, nar ? 18.0f : 20.0f, col::kText, p.fit(v.when, Face::Black, nar ? 18.0f : 20.0f, date_w - 6));
  p.text(ImVec2(x_date, oz_at == 3 ? cy + 3 : cy + 14), Align::LeftCenter, Face::Bold, nar ? 13.5f : 14.5f, col::kMuted, p.fit(v.where, Face::Bold, nar ? 13.5f : 14.5f, date_w - 6));
  if (oz_at != 1) p.text(ImVec2(x, cy + 15), Align::LeftCenter, Face::Bold, fs, col::kMuted, v.count);
  p.text(ImVec2(x_dur, cy - 11), Align::LeftCenter, Face::Black, 20, col::kText, v.dur);
  if (tight) {
    p.text(ImVec2(x_size, cy + 14), Align::LeftCenter, Face::Bold, fs, col::kMuted, v.size);
  } else {
    p.text(ImVec2(x_dur, cy + 14), Align::LeftCenter, Face::Bold, fs, col::kMuted, c.T("Süre", "Length"));
    p.text(ImVec2(x_size, cy - 11), Align::LeftCenter, Face::Black, 20, col::kText, v.size);
  }
  if (oz_at != 2 && !tight)
    p.text(ImVec2(x_size, cy + 14), Align::LeftCenter, Face::Bold, fs, v.analysed && !oz_mark ? col::kGreen : col::kMuted,
           v.analysed && !oz_mark ? c.T("Analiz edildi", "Analysed") : v.size_label);   // [3.7 P-ANALIZ] the mark
  if (v.ana && button(c, Rect::xywh(x_ana, cy - bh / 2, aw, bh), v.id_ana, Btn::Nav, std::nullopt, c.T("Analiz", "Analyse"), 17.0f).clicked)
    srv_analyse(out, e);
  if (v.ana) note_focus(true);   // [3.7 P-CILA2 H-429]
  if (v.ozet && button(c, Rect::xywh(x_ana, cy - bh / 2, aw, bh), v.id_ana, Btn::Nav, std::nullopt, c.T("Maç özeti", "Summary"), 17.0f).clicked)
    srv_summary(v, e);   // [3.7 P-OZET]
  if (v.ozet) note_focus(true);
  if (v.keep && button(c, Rect::xywh(x_keep, cy - bh / 2, kw, bh), v.id_keep, Btn::Nav, std::nullopt, c.T("Kaydet", "Keep"), 17.0f).clicked)
    srv_keep(out, e);   // [3.7 P-ANLAR]
  if (v.keep) note_focus(true);
  if (v.kept) {
    const char* const t = c.T("Kalıcı", "Kept");
    const float tw = p.measure(Face::Bold, 14.5f, t).x + 20;
    paint_icon(p, ImVec2(x_keep + (kw - tw) / 2 + 7, cy), Icon::Lock, 14, col::kYellow);
    p.text(ImVec2(x_keep + (kw - tw) / 2 + 20, cy), Align::LeftCenter, Face::Bold, 14.5f, col::kYellow, t);
  }
  if (button(c, Rect::xywh(x_btn, cy - bh / 2, bw, bh), v.id, Btn::Yellow, v.icon, nar ? v.label_short : v.label_long, nar ? 18.0f : 19.0f, v.focus).clicked)
    srv_open(out, e);
  note_focus(true);
}

}  // namespace

// ───────────────────────────── the tab pills ─────────────────────────────
void draw_server_tabs(Ctx& c, const UiSrvReplays& s, const Rect& r, std::vector<ReplayAction>& out) {
  const std::vector<std::string_view> labels{c.T("Bu cihazda", "On this device"), c.T("Sunucu", "Server")};
  const int hit = segmented(c, r, "rp_srv_tabs", labels, s.tab ? 1 : 0);
  if (hit >= 0 && hit != (s.tab ? 1 : 0)) emit_s(out, ReplayActionKind::ServerTab, {}, hit);
}

// ───────────────────────────── the tab's content ─────────────────────────────
// the rows are drawn by `rows_fn` of the layout (desktop: panel rows; phone: cards): this function decides WHAT to show.
// Returns true when it drew a card (no rows).
bool draw_server_cards(Ctx& c, const UiSrvReplays& s, const Rect& area, std::vector<ReplayAction>& out) {
  static const char kErr = 0, kDl = 0, kUnav = 0, kFail = 0, kEmpty = 0, kOther = 0;   // [3.7 P-CILA2 H-429] which card (view_shown)
  if (!s.dl_error.empty()) {
    view_shown(SrvView::Card, &kErr);
    error_card(c, area, s, out);
    return true;
  }
  if (s.dl_active) {
    view_shown(SrvView::Card, &kDl);
    download_card(c, area, s, out);
    return true;
  }
  switch (s.state) {
    case UiSrvState::Idle:
    case UiSrvState::Loading:
      view_shown(SrvView::Loading, nullptr);
      loading_card(c, area);
      return true;
    case UiSrvState::Unavailable: {
      view_shown(SrvView::Card, &kUnav);
      const Say say = say_of(c, s.problem);
      status_card(c, area, Icon::WifiOff, false, say.head, say.body, c.T("Yenile", "Refresh"), "rp_srv_refresh", ReplayActionKind::ServerRefresh,
                  nullptr, nullptr, ReplayActionKind::None, out);
      return true;
    }
    case UiSrvState::Failed: {
      view_shown(SrvView::Card, &kFail);
      const Say say = say_of(c, s.problem);
      status_card(c, area, Icon::WifiOff, true, say.head, say.body, c.T("Yenile", "Refresh"), "rp_srv_refresh", ReplayActionKind::ServerRefresh,
                  nullptr, nullptr, ReplayActionKind::None, out);
      return true;
    }
    case UiSrvState::Ready:
      if (s.entries.empty() && s.hidden > 0) {   // [3.7 P-CILA2 H-428] the server has matches, all of another version (texts: ruling 429)
        view_shown(SrvView::Card, &kOther);
        char body[200];
        if (c.lang == Lang::En && s.hidden == 1)
          std::snprintf(body, sizeof body, "%s", "The server has 1 game played with another version; this version cannot open it.");
        else
          std::snprintf(body, sizeof body, c.T("Sunucuda başka bir sürümle oynanmış %d oyun var; bu sürüm onları açamıyor.",
                                               "The server has %d games played with another version; this version cannot open them."),
                        s.hidden);
        status_card(c, area, Icon::Globe, false, c.T("Bu sürümle açılan oyun yok", "No games this version can open"), body,
                    c.T("Yenile", "Refresh"), "rp_srv_refresh", ReplayActionKind::ServerRefresh, nullptr, nullptr, ReplayActionKind::None, out);
        return true;
      }
      if (s.entries.empty()) {
        view_shown(SrvView::Card, &kEmpty);
        status_card(c, area, Icon::Globe, false, c.T("Sunucuda henüz kayıtlı oyun yok", "No games on the server yet"),
                    c.T("Bu uygulamayla internetten oynanan oyunlar bitince burada görünür.",
                        "Internet games played with this app show up here when they end."),
                    c.T("Yenile", "Refresh"), "rp_srv_refresh", ReplayActionKind::ServerRefresh, nullptr, nullptr, ReplayActionKind::None, out);
        return true;
      }
      return false;
  }
  return false;
}

// [3.7 P-CILA2 H-428] the line over a list that leaves some matches out (texts: ruling 429): "" when it leaves none out
std::string server_hidden_note(const Ctx& c, const UiSrvReplays& s) {
  if (s.hidden <= 0 || s.entries.empty() || s.state != UiSrvState::Ready || s.dl_active || !s.dl_error.empty()) return {};
  char b[160];
  if (c.lang == Lang::En && s.hidden == 1) return "1 game of another version is not shown";
  std::snprintf(b, sizeof b, c.T("Başka sürümden %d oyun gösterilmiyor", "%d games of another version are not shown"), s.hidden);
  return b;
}

void draw_server_rows_desktop(Ctx& c, const UiSrvReplays& s, const Rect& area, std::vector<ReplayAction>& out) {
  view_shown(SrvView::Rows, nullptr);   // [3.7 P-CILA2 H-429]
  const float row_h = 84, gap = 10;
  can_analyse_now = s.can_analyse;   // [3.7 P-ANALIZ]
  const float total = float(s.entries.size()) * (row_h + gap);
  const bool scrolled = total > area.h() + 1;
  screens::scroll_area(c, area, "replay_srv_rows", total, [&](Ctx& cc) {
    for (size_t i = 0; i < s.entries.size(); ++i) {
      const Rect rr = Rect::xywh(area.x0, area.y0 + float(i) * (row_h + gap), area.w() - (scrolled ? 14.0f : 0.0f), row_h);
      const bool want = state().want_default_focus;
      row_desktop(cc, rr, s.entries[i], int(i), i == 0, out);
      if (want && !state().want_default_focus && scrolled && ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_ChildWindow) ImGui::SetScrollHereY(0.5f);
    }
  });
}

void draw_server_rows_mobile(Ctx& c, const UiSrvReplays& s, const Rect& area, std::vector<ReplayAction>& out) {
  view_shown(SrvView::Rows, nullptr);   // [3.7 P-CILA2 H-429]
  std::vector<screens::MRow> rows;
  for (size_t i = 0; i < s.entries.size(); ++i) {
    const UiSrvEntry& e = s.entries[i];
    screens::MRow r;
    r.h = 12 + 24 + 22 + 22 + 10 + 48 + 12;
    r.gap_after = 10;
    can_analyse_now = s.can_analyse;
    r.draw = [&out, &e, i, ca = s.can_analyse](Ctx& cc, const Rect& rc) {
      can_analyse_now = ca;
      const Painter& pp = cc.p;
      const SrvRowView v = srv_row_view(cc, e, int(i), i == 0);
      pp.rect_filled(rc, 18, col::kRow);
      pp.rect_stroke(rc, 18, 2, col::kPanelBorder);
      pp.text(ImVec2(rc.x0 + 16, rc.y0 + 24), Align::LeftCenter, Face::Black, 17, col::kText, pp.fit(v.when, Face::Black, 17, rc.w() - 32));
      const auto line = [&](bool size) {
        std::string s = v.dur + (size ? "  \xC2\xB7  " + v.size : std::string()) + "  \xC2\xB7  " + v.count;
        if (v.cached) s += "  \xC2\xB7  " + std::string(srv_mark(cc, v, e));   // [3.7 P-ANALIZ] [3.7 P-OZET]
        return s;
      };
      std::string meta = line(true);
      std::string rest;
      if (v.kept) rest += "  \xC2\xB7  " + std::string(cc.T("Kalıcı", "Kept"));   // [3.7 P-ANLAR]
      if (!e.src.empty()) rest += "  \xC2\xB7  " + v.where;   // [3.7 P-YEREL]
      // [3.7 P-CILA4] (OZET-MOBSRV) the summary's stars, "Özet hazır · 2 ★" as on the desktop, where the line has room; on a narrow phone in the
      // place of the file's size
      std::string counted = meta + " \xC2\xB7 " + std::to_string(e.ozet_stars);
      float cw = pp.measure(Face::Bold, 14, counted).x;
      if (cw + 16 + pp.measure(Face::Bold, 14, rest).x > rc.w() - 32) {
        counted = line(false) + " \xC2\xB7 " + std::to_string(e.ozet_stars);
        cw = pp.measure(Face::Bold, 14, counted).x;
      }
      if (v.analysed && e.ozet > 0 && e.ozet_stars > 0 && cw + 16 + pp.measure(Face::Bold, 14, rest).x <= rc.w() - 32) {
        pp.text(ImVec2(rc.x0 + 16, rc.y0 + 50), Align::LeftCenter, Face::Bold, 14, col::kMuted, counted);
        star_icon(pp, ImVec2(rc.x0 + 16 + cw + 9, rc.y0 + 50), 6.5f, col::kYellow);
        if (!rest.empty()) pp.text(ImVec2(rc.x0 + 16 + cw + 16, rc.y0 + 50), Align::LeftCenter, Face::Bold, 14, col::kMuted, rest);
        srv_mark_said(counted);
      } else {
        meta += rest;
        pp.text(ImVec2(rc.x0 + 16, rc.y0 + 50), Align::LeftCenter, Face::Bold, 14, col::kMuted, pp.fit(meta, Face::Bold, 14, rc.w() - 32));
        srv_mark_said(pp.fit(meta, Face::Bold, 14, rc.w() - 32));
      }
      const float px = srv_dots(pp, rc.x0 + 16, rc.y0 + 74, v.slots);
      pp.text(ImVec2(px + 6, rc.y0 + 74), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, pp.fit(v.names, Face::Bold, 13.5f, rc.x1 - 14 - px - 6));
      // [3.7 P-ANALIZ] «Analiz» on a downloaded card, [3.7 P-ANLAR] «Kaydet» until it is kept, beside Oynat
      const float bw = rc.w() >= 420 ? 120.0f : 92.0f, by = rc.y1 - 12 - 48;
      float bx = rc.x1 - 14;
      if (v.ana || v.ozet) bx -= bw + 8;   // [3.7 P-OZET] «Maç özeti» in the same place
      const float x_ana = bx + 8;
      if (v.keep) bx -= bw + 8;
      const float x_keep = bx + 8;
      if (button(cc, Rect::xywh(rc.x0 + 14, by, bx - rc.x0 - 14, 48), v.id, Btn::Yellow, v.icon, v.keep && rc.w() < 420 ? v.label_short : v.label_long, 18, v.focus).clicked)
        srv_open(out, e);
      note_focus(true);   // [3.7 P-CILA2 H-429]
      if (v.keep && button(cc, Rect::xywh(x_keep, by, bw, 48), v.id_keep, Btn::Nav, std::nullopt, cc.T("Kaydet", "Keep"), 16).clicked) srv_keep(out, e);
      if (v.keep) note_focus(true);
      if (v.ana && button(cc, Rect::xywh(x_ana, by, bw, 48), v.id_ana, Btn::Nav, std::nullopt, cc.T("Analiz", "Analyse"), 16).clicked) srv_analyse(out, e);
      if (v.ana) note_focus(true);
      if (v.ozet && button(cc, Rect::xywh(x_ana, by, bw, 48), v.id_ana, Btn::Nav, std::nullopt, cc.T("Maç özeti", "Summary"), 16).clicked) srv_summary(v, e);
      if (v.ozet) note_focus(true);   // [3.7 P-OZET]
    };
    rows.push_back(r);
  }
  screens::mobile_rows(c, area, "m_replays_srv", rows);
}

// B / Esc on the tab: closes the error card, cancels a running download; false = nothing of the tab's to close (the board goes back)
bool server_back(const UiSrvReplays& s, std::vector<ReplayAction>& out) {
  if (!s.dl_error.empty()) {
    emit_s(out, ReplayActionKind::ServerClose);
    return true;
  }
  if (s.dl_active) {
    emit_s(out, ReplayActionKind::ServerCancel);
    return true;
  }
  return false;
}

}  // namespace blt2::ui::replay
