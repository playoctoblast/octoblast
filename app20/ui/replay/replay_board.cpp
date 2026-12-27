// app20/ui/replay/replay_board.cpp -- "Tekrarlar" (task H): the replay list in the canvas look of LAN'da Oyna's room rows.
// Owner: task H. New Turkish strings here are proposals (docs/V22_REPLAY.md 7).
#include <algorithm>
#include <cstdio>
#include <cstring>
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

// the board's own state: which row asks "Silinsin mi?", and where the focus goes next
struct BoardState {
  std::string confirm_path;
  std::string refocus_path;      // after the confirm closes: that row's Sil button
  bool focus_cancel = false;     // the confirm just opened: focus Vazgeç
  bool want_focus_next = false;  // raise UiState::want_default_focus at the start of the next frame, before the rows
                                 // (raised mid-frame, ui.cpp's "no default item: the back pill" would take it first)
  bool entered = false;          // the focus request of UiReplayList::focus_path is used once per entry
  uint8_t last_clip_share = 0;   // [3.7 P-GALERI]
  UiExportState last_export = UiExportState::None;   // [h265] the export card's state last frame (focus follows its changes)
  UiAnalysisState last_analysis = UiAnalysisState::None;   // [3.7 P-ANALIZ] the same for the «Analiz» card
  // [REPLAY-IDX] the broken-replay card ("Bu tekrar bozuk, oynatılamıyor." / "Silinsin mi?" [Sil] [Kalsın]): the row asked
  std::string broken_path;
  std::string refocus_play_path;   // after "Kalsın": that row's Oynat button
  bool card_text = false;          // the card put its text into UiState::bahis_texts (the ui_host checks): taken out when it closes
  // [3.5 VIDEO-CERCEVE] the "Videoya çevir" dialog (filter + frame, İptal / Başla): the row asked, and the choice being made
  std::string video_path;
  VideoChoice video;   // [3.5 VIDEO-SES] its sound sliders: 100 / 100 at EVERY opening (not remembered, not the Ayarlar values)
  std::string refocus_video_path;  // after İptal: that row's "Videoya çevir"
  // [3.7 P-OZET] the «Maç özeti» window (either tab): the row asked (a device path, a kept server replay's, or a Sunucu row's id), its line and
  // the choice being made (the same window and choices as «Video oluştur»)
  std::string ozet_target;
  bool ozet_id = false;
  std::string ozet_what;
  int ozet_moments = 0, ozet_stars = 0;
  uint32_t ozet_ms = 0;
  VideoChoice ozet;
};
BoardState& bs() {
  static BoardState s;
  return s;
}
// [3.7 P-YEREL] this frame's list has a "Sunucuya gönder" button on some row: the rows get its column
bool share_col = false;
// [3.7 P-ANALIZ] this frame's list offers «Analiz» (UiReplayList::can_analyse): the rows get its column
bool ana_col = false;
// [3.5 VIDEO-CERCEVE] the dialog's start values of this frame (UiReplayList::video_filter / video_framed)
DisplayFilter video_start_filter = DisplayFilter::Xbrz;
bool video_start_framed = true;
bool video_start_high = false;   // [3.7 P-VIDEO2]
int video_start_high_ok = 3;
std::array<int, 4> video_start_cost{};   // [3.7 P-TELEFON]
uint64_t video_start_max_bytes = 0;
bool ozet_start_spiker = true;     // [3.7 Z-FILM]
bool ozet_start_captions = true;   // [3.7 P-OZET] UiReplayList::video_captions / ozet_high_ok
int ozet_start_high_ok = 3;

void emit(std::vector<ReplayAction>& out, ReplayActionKind k, const std::string& path = {}, int value = 0) {
  if (state().prewarm) return;
  ReplayAction a;
  a.kind = k;
  a.path = path;
  a.value = value;
  out.push_back(std::move(a));
}

std::string dur_text(uint32_t ms) {
  const uint32_t s = (ms + 500) / 1000;
  char b[24];
  if (s >= 3600) std::snprintf(b, sizeof b, "%u:%02u:%02u", s / 3600, (s / 60) % 60, s % 60);
  else std::snprintf(b, sizeof b, "%u:%02u", s / 60, s % 60);
  return b;
}

const char* kind_text(const Ctx& c, const std::string& k) {
  if (k == "internet") return c.T("İnternet", "Online");
  if (k == "party" || k == "single") return c.T("Bu cihazda", "On this device");   // [v22-polish-3] the "cihaz" wording (Bu Cihazda, Bu cihazdan)
  if (k == "server") return c.T("Sunucu", "Server");   // [3.7 P-ANLAR] a server replay kept on this device
  return "LAN";
}

// [REPLAY-SP] the row's name: the room's, else (no room: Party, single player) the mode, from strings the app already has
// ("Tek oyunculu" of the match panel); the old "Adsız oda" stays for a room without a name
std::string name_text(const Ctx& c, const std::string& room_name, const std::string& kind) {
  if (!room_name.empty()) return room_name;
  if (kind == "single") return c.T("Tek oyunculu", "Single player");
  if (kind == "server") return c.T("Sunucu tekrarı", "Server replay");   // [3.7 P-ANLAR] (approved: ruling 426)
  return c.T("Adsız oda", "Unnamed room");
}
// [3.7 P-OZET] the line of a row in a window over the list: "21 Eki 23:40  ·  Oda"
std::string row_what(const Ctx& c, const UiReplayEntry& e) {
  std::string what = e.when;
  const std::string room = name_text(c, e.room_name, e.room_kind);
  if (!room.empty()) what += (what.empty() ? "" : "  \xC2\xB7  ") + room;
  return what;
}

struct Cols {
  float date, dur, chips, play, keep, del, gap;
  float size_main, size_sub;
  float vid = 0;   // [h265] "Videoya çevir" (0 = no such button: the host cannot encode HEVC)
  float shr = 0;   // [3.7 P-YEREL] "Sunucuya gönder" (0 = no row of this list has it)
  float ana = 0;   // [3.7 P-ANALIZ] «Analiz» (0 = the host does not run it)
  bool tall = false;   // [T-CILA3 KI-10] the buttons go to the row's second line (kTallRowH): the info line keeps its width
};
// [T-CILA3 KI-10] the row heights of the one-line and the two-line (tall) layout
constexpr float kRowH = 84.0f, kTallRowH = 132.0f;
Cols cols_for(const Ctx& c, bool can_export = false, float row_w = 0.0f) {
  Cols k = c.f.narrow ? Cols{128, 70, 122, 108, 146, 72, 10, 18, 13.5f} : Cols{150, 92, 176, 124, 186, 92, 12, 20, 14.5f};
  if (can_export) k.vid = c.f.narrow ? 96.0f : 150.0f;
  if (share_col) k.shr = c.f.narrow ? 96.0f : 150.0f;
  if (ana_col) k.ana = c.f.narrow ? 96.0f : 124.0f;
  if (row_w <= 0.0f) return k;
  // [W5-CILAUI] H1: with "Videoya çevir" the room column was squeezed to ~60-70 points at 1280x720 and 960 px ("Ayşe'n…", the
  // "Oda ve oyuncular" head over "Süre"). When the room column would get less than kMinRoom, every other column gives back
  // part of its slack (down to its own minimum) in proportion, so the room column gets what it needs; rows without that
  // button, and wide windows, are unchanged.
  const bool nar = c.f.narrow;
  const float kMinRoom = nar ? 120.0f : 190.0f;
  const auto room = [&](const Cols& q) {
    return row_w - 20 - q.date - 14 -
           (14 + q.del + q.gap + (q.vid > 0 ? q.vid + q.gap : 0.0f) + (q.shr > 0 ? q.shr + q.gap : 0.0f) + (q.ana > 0 ? q.ana + q.gap : 0.0f) + q.keep + q.gap + q.play + 16 + q.chips + q.dur);
  };
  float* const col[9] = {&k.date, &k.dur, &k.chips, &k.play, &k.keep, &k.del, &k.vid, &k.shr, &k.ana};
  const float lo_wide[9] = {132, 78, 150, 108, 150, 76, 126, 126, 96}, lo_narrow[9] = {124, 60, 104, 104, 132, 64, 80, 80, 80};
  const float* lo = nar ? lo_narrow : lo_wide;
  const auto skip = [&](int i) { return (i == 6 && k.vid <= 0) || (i == 7 && k.shr <= 0) || (i == 8 && k.ana <= 0); };
  const float need = kMinRoom - room(k);
  if (need <= 0.0f) return k;
  float slack = 0.0f;
  for (int i = 0; i < 9; ++i) {
    if (skip(i)) continue;
    slack += std::max(0.0f, *col[i] - lo[i]);
  }
  // [3.7 P-ANALIZ] «Analiz» beside "Videoya çevir": when the squeeze cannot give the room column its minimum the row takes the
  // two-line layout too (as with "Sunucuya gönder")
  if (k.shr > 0.0f || (k.ana > 0.0f && slack < need)) {
    // [T-CILA3 KI-10] with the "Sunucuya gönder" column the squeeze alone left the room column 60-80 points at 1280x720 and 960 px
    // ("Ayşe'n…", "Oda ve oyuncular" over "Süre", the name over the length, "Gönderildi" clipped): the row gets a second line for
    // its buttons instead. The info columns keep their widths (the room column gets the rest of the row); the buttons get the
    // wide widths and give back slack (down to their minimums) only when the row is narrower than they are; a label is the long
    // one when it fits its button (row()). A list without that column is unchanged (the one-line layout and its squeeze below).
    Cols t = k;
    t.tall = true;
    t.play = 124, t.keep = 186, t.del = 92;   // the wide buttons (long labels) while the row is wide enough
    if (t.shr > 0) t.shr = 150;
    if (t.vid > 0) t.vid = 150;
    if (t.ana > 0) t.ana = 124;
    float* const btn[6] = {&t.play, &t.keep, &t.del, &t.vid, &t.shr, &t.ana};
    const float blo_wide[6] = {108, 150, 76, 126, 126, 96}, blo_narrow[6] = {104, 132, 64, 80, 80, 80};
    const float* blo = nar ? blo_narrow : blo_wide;
    float total = 0.0f, bslack = 0.0f;
    for (int i = 0; i < 6; ++i) {
      if (*btn[i] <= 0.0f) continue;
      total += *btn[i] + t.gap;
      bslack += std::max(0.0f, *btn[i] - blo[i]);
    }
    const float over = total - t.gap - (row_w - 20 - 14);
    if (over > 0.0f && bslack > 0.0f) {
      const float take = std::min(1.0f, over / bslack);
      for (int i = 0; i < 6; ++i)
        if (*btn[i] > 0.0f) *btn[i] -= std::max(0.0f, *btn[i] - blo[i]) * take;
    }
    return t;
  }
  if (slack <= 0.0f) return k;
  const float take = std::min(1.0f, need / slack);
  for (int i = 0; i < 9; ++i) {
    if (skip(i)) continue;
    *col[i] -= std::max(0.0f, *col[i] - lo[i]) * take;
  }
  return k;
}

// [3.7 X-ODA H-176] badge()'s width, without drawing it
float badge_w(const Painter& p, const char* text, int stars = -1) {
  const std::string t = stars > 0 ? std::string(text) + " \xC2\xB7 " + std::to_string(stars) : std::string(text);
  return p.measure(Face::Black, 12.5f, t).x + 18 + (stars > 0 ? 15.0f : 0.0f);
}

// a small badge; returns its width
float badge(const Painter& p, ImVec2 left_center, const char* text, ImU32 fg, ImU32 bg, int stars = -1) {
  // [3.7 P-OZET] «Özet hazır · 3★»: the count, then the list's own star (the fonts have no ★)
  const std::string t = stars > 0 ? std::string(text) + " \xC2\xB7 " + std::to_string(stars) : std::string(text);
  const float sw = stars > 0 ? 15.0f : 0.0f;
  const float w = p.measure(Face::Black, 12.5f, t).x + 18 + sw;
  const Rect r = Rect::xywh(left_center.x, left_center.y - 11, w, 22);
  p.rect_filled(r, 11, bg);
  p.text(ImVec2(r.x0 + 9, r.cy()), Align::LeftCenter, Face::Black, 12.5f, fg, t);
  if (stars > 0) star_icon(p, ImVec2(r.x1 - 9 - 6, r.cy()), 6.5f, col::kYellow);
#if BLT2_UI_TEST_HOOKS
  {   // (once: the board's texts are not cleared every frame)
    std::vector<std::string>& v = state().bahis_texts;
    const std::string k = std::string("rp:badge:") + t + (stars > 0 ? "*" : "");
    if (std::find(v.begin(), v.end(), k) == v.end()) v.push_back(k);
  }
#endif
  return w;
}

// [3.6 I-EKRAN] One replay's content, shared by the desktop row (row) and the phone card (draw_replays_mobile): the date,
// where it was played, the room, the players, the length, the rounds, the Otomatik / Kalıcı chip, the badges, the buttons
// (Oynat, Kaydet, Videoya çevir, Sil), the inline "Silinsin mi?" and which of them takes the focus. The layouts only place
// and size them; the actions below are the same for both. A field or a button added here shows on both.
struct RowBadge {
  const char* text;
  ImU32 fg, bg;
  bool partial;   // "Yarım": the desktop row drops it when the chip column is full
  int stars = -1;   // [3.7 P-OZET] > 0: " · N" and the list's star after the text
};
struct ReplayRowView {
  char id_play[32], id_keep[32], id_video[32], id_del[32], id_yes[32], id_no[32], id_share[32], id_ana[32];
  bool confirm = false, compatible = false, playable = false, broken = false;
  std::string when;
  const char* kind = "";
  std::string name;
  std::vector<int> slots;      // the players' dots (at most 8)
  std::string names;
  bool has_dur = false;
  std::string dur;             // "3:12", "—" when unknown
  std::string rounds;          // "5 tur", empty when unknown
  const char* chip = "";
  ImU32 chip_fg = 0, chip_bg = 0;
  Icon chip_icon = Icon::Clock;
  std::vector<RowBadge> badges;
  Btn play_kind = Btn::Off;
  const char* play = "";
  bool play_focus = false;
  const char* keep = "";
  std::optional<Icon> keep_icon;
  bool keep_focus = false;
  bool video = false;          // "Videoya çevir" (a host that encodes it; phones too: ruling 419)
  Btn video_kind = Btn::Off;
  const char* video_long = "";
  const char* video_short = "";
  bool video_focus = false;
  // [3.7 P-YEREL] "Sunucuya gönder" (share: the row has the button; share_ok: it can be pressed)
  bool share = false, share_ok = false;
  bool keep_shown = true;   // [3.7 P-ANLAR] Kaydet / Kalıcıdan çıkar
  std::string share_long, share_short;
  // [3.7 P-ANALIZ] «Analiz» (ana: the row has the button: a multiplayer, compatible replay not analysed yet; analysed: its mark)
  bool ana = false, analysed = false;
  const char* ana_label = "";
  bool ozet = false;           // [3.7 P-OZET] the column's button is «Maç özeti» (an analysed replay with moments)
  const char* del = "";
  bool del_focus = false;
  const char* ask = "";        // "Silinsin mi?"
  const char* no = "";
  bool focus_cancel = false;
  bool refocus = false, refocus_play = false, refocus_video = false;
};
ReplayRowView row_view(const Ctx& c, const UiReplayEntry& e, int idx, bool focus_this, bool can_play, bool can_export) {
  const BoardState& b = bs();
  ReplayRowView v;
  std::snprintf(v.id_play, sizeof v.id_play, "rp_play_%d", idx);
  std::snprintf(v.id_keep, sizeof v.id_keep, "rp_keep_%d", idx);
  std::snprintf(v.id_video, sizeof v.id_video, "rp_video_%d", idx);
  std::snprintf(v.id_del, sizeof v.id_del, "rp_del_%d", idx);
  std::snprintf(v.id_yes, sizeof v.id_yes, "rp_del_yes_%d", idx);
  std::snprintf(v.id_no, sizeof v.id_no, "rp_del_no_%d", idx);
  std::snprintf(v.id_share, sizeof v.id_share, "rp_share_%d", idx);
  std::snprintf(v.id_ana, sizeof v.id_ana, "rp_ana_%d", idx);
  v.confirm = b.confirm_path == e.path;
  v.compatible = e.compat == UiReplayCompat::Ok;
  v.playable = v.compatible && can_play;   // [v22-replay wire] a build without playback greys every Oynat
  v.broken = e.compat == UiReplayCompat::Damaged;   // [REPLAY-IDX] its Oynat opens the card that asks whether to delete it
  v.when = e.when;
  v.kind = kind_text(c, e.room_kind);
  v.name = name_text(c, e.room_name, e.room_kind);
  for (size_t i = 0; i < std::min<size_t>(e.players.size(), 8); ++i) v.slots.push_back(e.players[i].slot);
  for (size_t i = 0; i < e.players.size(); ++i) v.names += (i ? ", " : "") + e.players[i].name;
  v.has_dur = e.duration_ms > 0;
  v.dur = v.has_dur ? dur_text(e.duration_ms) : std::string("\xE2\x80\x94");
  if (e.rounds > 0) {
    char tb[32];
    // [3.7 T-CILA6] T-CILA5-PLURAL-REPLAY: the English count takes the singular for 1 ("1 round"); Turkish has one form
    std::snprintf(tb, sizeof tb, c.T("%d tur", e.rounds == 1 ? "%d round" : "%d rounds"), int(e.rounds));
    v.rounds = tb;
  }
  v.chip = e.pinned ? c.T("Kalıcı", "Kept") : c.T("Otomatik", "Automatic");
  v.chip_fg = e.pinned ? col::kYellow : col::kSoft;
  v.chip_bg = e.pinned ? col::kChipYellowBg : col::kChipBlueBg;
  v.chip_icon = e.pinned ? Icon::Lock : Icon::Clock;
  if (e.compat == UiReplayCompat::OtherVersion) v.badges.push_back({c.T("Uyumsuz sürüm", "Other version"), col::kRedText, col::kChipRedBg, false});
  if (e.compat == UiReplayCompat::OtherBios) v.badges.push_back({c.T("Farklı BIOS", "Other BIOS"), rgb(255, 170, 110), rgb(66, 36, 18), false});
  if (e.compat == UiReplayCompat::Damaged) v.badges.push_back({c.T("Bozuk", "Damaged"), col::kRedText, col::kChipRedBg, false});
  if (e.partial && e.compat != UiReplayCompat::Damaged) v.badges.push_back({c.T("Yarım", "Partial"), col::kYellow, col::kChipYellowBg, true});
  v.refocus_video = b.refocus_video_path == e.path;
  v.refocus = b.refocus_path == e.path || v.refocus_video;   // [3.5 VIDEO-CERCEVE] after İptal: "Videoya çevir"
  v.refocus_play = v.broken && b.refocus_play_path == e.path;
  v.play_kind = v.playable ? Btn::Yellow : (v.broken ? Btn::Nav : Btn::Off);
  v.play = c.T("Oynat", "Play");
  v.play_focus = (focus_this && v.playable && !v.refocus) || v.refocus_play;
  v.keep = e.pinned ? c.T("Kalıcıdan çıkar", "Unkeep") : c.T("Kaydet", "Keep");
  if (!e.pinned) v.keep_icon = Icon::Lock;
  v.keep_shown = !e.server;   // [3.7 P-ANLAR] a kept server replay is always Kalıcı: it goes with Sil
  v.keep_focus = v.keep_shown && focus_this && !v.playable && !v.refocus && !v.refocus_play;
  v.video = can_export && c.in.platform.can_export_video;   // app_state.cpp ANDs them too
  v.video_kind = v.playable ? Btn::Nav : Btn::Off;
  v.video_long = c.T("Videoya çevir", "Make video");
  v.video_short = c.T("Video", "Video");
  v.video_focus = v.refocus_video;
  if (e.share != UiShareState::None) {   // [3.7 P-YEREL] (new strings: docs/v37/P-YEREL.md, owner approval pending)
    v.share = true;
    v.share_ok = e.share == UiShareState::Ready || e.share == UiShareState::Failed;
    if (e.share == UiShareState::Sending) {
      char pb[24];
      std::snprintf(pb, sizeof pb, "%d%%", int(std::min(1.0f, std::max(0.0f, e.share_progress)) * 100.0f));
      v.share_long = v.share_short = pb;
    } else if (e.share == UiShareState::Done) {
      v.share_long = v.share_short = e.share_note == "exists" ? c.T("Sunucuda", "On the server") : c.T("Gönderildi", "Sent");
    } else if (e.share == UiShareState::Failed) {
      v.share_long = c.T("Tekrar gönder", "Send again");
      v.share_short = c.T("Tekrar", "Again");
    } else {
      v.share_long = c.T("Sunucuya gönder", "Send to server");
      v.share_short = c.T("Gönder", "Send");
    }
    const std::string& n = e.share_note;
    const char* why = nullptr;
    if (e.share == UiShareState::Off) {
      if (n == "off") why = c.T("Sunucu almıyor", "Server does not take it");
      else if (n == "noserver") why = c.T("Sunucu yok", "No server");
      else if (n == "net") why = c.T("Sunucuya ulaşılamadı", "Server not reachable");
    } else if (e.share == UiShareState::Failed) {
      if (n == "net") why = c.T("Sunucuya ulaşılamadı", "Server not reachable");
      else if (n == "limit" || n == "busy") why = c.T("Biraz sonra dene", "Try again later");
      else if (n == "off") why = c.T("Sunucu almıyor", "Server does not take it");
      else why = c.T("Gönderilemedi", "Not sent");
    }
    if (why) v.badges.push_back({why, col::kYellow, col::kChipYellowBg, false});
  }
  if (ana_col) {   // [3.7 P-ANALIZ] (strings: docs/v37/P-ANALIZ.md, ruling 426)
    v.analysed = e.analysed;
    v.ana = !e.analysed && v.playable && e.room_kind != "single" && !e.ozet_auto;
    v.ana_label = c.T("Analiz", "Analyse");
    // [3.7 P-OZET] (strings: docs/v37/P-OZET.md, ruling 426) an analysed replay with moments: «Maç özeti» in the same column
    v.ozet = v.analysed && e.ozet > 0 && v.playable;
    if (v.ozet) v.ana = true, v.ana_label = c.T("Maç özeti", "Summary");
    if (e.ozet_auto) v.badges.push_back({c.T("Analiz ediliyor", "Analysing"), col::kAccent, col::kChipBlueBg, false});
    else if (v.analysed && e.ozet > 0) v.badges.push_back({c.T("Özet hazır", "Summary ready"), col::kGreen, rgb(22, 58, 40), false, e.ozet_stars});
    else if (v.analysed && e.ozet == 0) v.badges.push_back({c.T("Öne çıkan an yok", "No highlights"), col::kMuted, rgb(38, 42, 66), false});
    else if (v.analysed) v.badges.push_back({c.T("Analiz edildi", "Analysed"), col::kGreen, rgb(22, 58, 40), false});
  }
  v.del = c.T("Sil", "Delete");
  v.del_focus = v.refocus && !v.refocus_video;
  v.ask = c.T("Silinsin mi?", "Delete it?");
  v.no = c.T("Vazgeç", "Cancel");
  v.focus_cancel = b.focus_cancel;
  return v;
}
// the row's actions (both layouts)
void row_play(std::vector<ReplayAction>& out, const UiReplayEntry& e, const ReplayRowView& v) {
  if (v.playable) emit(out, ReplayActionKind::Play, e.path);
  else if (v.broken) {
    bs().broken_path = e.path;
    bs().want_focus_next = true;
  }
}
void row_keep(std::vector<ReplayAction>& out, const UiReplayEntry& e) { emit(out, e.pinned ? ReplayActionKind::Unpin : ReplayActionKind::Pin, e.path); }
void row_video(const UiReplayEntry& e, const ReplayRowView& v) {   // [h265] only with a compatible, playable replay (it plays it headless)
  if (!v.playable) return;
  BoardState& b = bs();   // [3.5 VIDEO-CERCEVE] the dialog first (the last choice); its Başla sends the export
  b.video_path = e.path;
  b.video = VideoChoice{};   // [3.5 VIDEO-SES] the sound: 100 / 100
  b.video.filter = video_start_filter;
  b.video.framed = video_start_framed;
  b.video.high = video_start_high;   // [3.7 P-VIDEO2]
  b.want_focus_next = true;
}
void row_ask_delete(const UiReplayEntry& e) {
  bs().confirm_path = e.path;
  bs().focus_cancel = true;
  bs().want_focus_next = true;
}
void row_delete(std::vector<ReplayAction>& out, const UiReplayEntry& e) {
  emit(out, ReplayActionKind::Delete, e.path);
  bs().confirm_path.clear();
}
void row_keep_it(const UiReplayEntry& e) {   // Vazgeç
  bs().confirm_path.clear();
  bs().refocus_path = e.path;
  bs().want_focus_next = true;
}
// after the row's buttons: a focus request that was taken is done
void row_end(const ReplayRowView& v) {
  BoardState& b = bs();
  if (state().want_default_focus) return;
  if (v.confirm) {
    if (v.focus_cancel) b.focus_cancel = false;
    return;
  }
  if (v.refocus_play) b.refocus_play_path.clear();
  if (v.refocus) b.refocus_path.clear();
  if (v.refocus_video) b.refocus_video_path.clear();
}
// the players' dots (the white player gets a ring); returns the x after them
float player_dots(const Painter& p, float x, float y, const std::vector<int>& slots) {
  for (const int s : slots) {
    p.circle_filled(ImVec2(x + 5, y), 5, player_col(s));
    if (s == 1) p.circle_stroke(ImVec2(x + 5, y), 4.5f, 1.5f, col::kFaint);
    x += 13;
  }
  return x;
}

void row(Ctx& c, const Rect& rect, const UiReplayEntry& e, int idx, bool focus_this, bool can_play, bool can_export,
         std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const Cols k = cols_for(c, can_export, rect.w());
  const ReplayRowView v = row_view(c, e, idx, focus_this, can_play, can_export);
  p.rect_filled(rect, 18, v.confirm ? rgb(52, 26, 44) : col::kRow);
  p.rect_stroke(rect, 18, 2, v.confirm ? col::kErrorBorder : col::kPanelBorder);
  const float cy = k.tall ? rect.y0 + 38 : rect.cy();   // [T-CILA3 KI-10] tall: the info line on top, the buttons under it
  const auto dim = [&](ImU32 x) { return v.compatible ? x : fade(x, 0.75f); };
  // tarih + kind
  float x = rect.x0 + 20;
  p.text(ImVec2(x, cy - 11), Align::LeftCenter, Face::Black, k.size_main, dim(col::kText), p.fit(v.when, Face::Black, k.size_main, k.date - 6));
  p.text(ImVec2(x, cy + 14), Align::LeftCenter, Face::Bold, k.size_sub, col::kMuted, v.kind);
  x += k.date;
  // the right side, from the right edge: buttons, chips, süre
  const float bh = k.tall ? 48.0f : 52.0f;
  const float by = k.tall ? rect.y1 - 12 - bh : cy - bh / 2;
  const float x_del = rect.x1 - 14 - k.del;
  const float x_vid = x_del - k.gap - k.vid;   // [h265] only when k.vid > 0
  const float x_shr = (k.vid > 0 ? x_vid : x_del) - k.gap - k.shr;   // [3.7 P-YEREL] only when k.shr > 0
  const float x_ana = (k.shr > 0 ? x_shr : k.vid > 0 ? x_vid : x_del) - k.gap - k.ana;   // [3.7 P-ANALIZ] only when k.ana > 0
  const float x_keep = (k.ana > 0 ? x_ana : k.shr > 0 ? x_shr : k.vid > 0 ? x_vid : x_del) - k.gap - k.keep;
  const float x_play = x_keep - k.gap - k.play;
  const float x_chips = (k.tall ? rect.x1 - 14 : x_play - 16) - k.chips;   // [T-CILA3 KI-10] tall: the info line spans the row
  const float x_dur = x_chips - k.dur;
  // oda + oyuncular
  const float room_w = std::max(60.0f, x_dur - x - 14);
  p.text(ImVec2(x, cy - 11), Align::LeftCenter, Face::Black, k.size_main + 1, dim(col::kText), p.fit(v.name, Face::Black, k.size_main + 1, room_w));
  {
    const float py = cy + 14;
    const float px = player_dots(p, x, py, v.slots);
    p.text(ImVec2(px + 6, py), Align::LeftCenter, Face::Bold, k.size_sub, col::kMuted, p.fit(v.names, Face::Bold, k.size_sub, room_w - (px - x) - 6));
  }
  // süre + tur
  p.text(ImVec2(x_dur, cy - 11), Align::LeftCenter, Face::Black, k.size_main, dim(col::kText), v.dur);
  if (!v.rounds.empty()) p.text(ImVec2(x_dur, cy + 14), Align::LeftCenter, Face::Bold, k.size_sub, col::kMuted, v.rounds);
  // Otomatik / Kalıcı chip, then the badges under it
  {
    const float tw = p.measure(Face::Bold, 13.5f, v.chip).x + 20 + 18;
    chip(c, ImVec2(x_chips + tw / 2, cy - 13), v.chip, v.chip_fg, v.chip_bg, v.chip_icon);
    // [3.7 X-ODA H-176] the badges stay in their column (three of them ran over the buttons, or off a two-line row's card): each
    // goes under the chip, else beside it; one that fits neither is left out, "Yarım" first (it is placed last)
    float bx = x_chips, tx = x_chips + tw + 6;
    const float bcy = cy + 16, right = x_chips + k.chips;
    for (const bool partial : {false, true}) {
      for (const RowBadge& bd : v.badges) {
        if (bd.partial != partial) continue;
        const float w = badge_w(p, bd.text, bd.stars);
        if (bx + w <= right) bx += badge(p, ImVec2(bx, bcy), bd.text, bd.fg, bd.bg, bd.stars) + 6;
        else if (tx + w <= right) tx += badge(p, ImVec2(tx, cy - 13), bd.text, bd.fg, bd.bg, bd.stars) + 6;
        else if (bx == x_chips) bx += badge(p, ImVec2(bx, bcy), bd.text, bd.fg, bd.bg, bd.stars) + 6;   // alone too wide: as before
      }
    }
  }
  if (v.confirm) {
    // inline confirm over the three buttons: "Silinsin mi?"  [Sil] [Vazgeç]
    const Rect area{x_play, by, rect.x1 - 14, by + bh};
    const float cw = std::min(150.0f, (area.w() - 20) * 0.34f);
    const Rect r_del = Rect::xywh(area.x1 - 2 * cw - k.gap, by, cw, bh);
    const Rect r_cancel = Rect::xywh(area.x1 - cw, by, cw, bh);
    p.text(ImVec2(area.x0, cy), Align::LeftCenter, Face::Black, 17, col::kErrorText, p.fit(v.ask, Face::Black, 17, r_del.x0 - area.x0 - 8));
    if (button(c, r_del, v.id_yes, Btn::Danger, Icon::Close, v.del, 19).clicked) row_delete(out, e);
    if (button(c, r_cancel, v.id_no, Btn::Nav, std::nullopt, v.no, 19, v.focus_cancel).clicked) row_keep_it(e);
    row_end(v);
    return;
  }
  if (button(c, Rect::xywh(x_play, by, k.play, bh), v.id_play, v.play_kind, Icon::Play, v.play, c.f.narrow ? 19.0f : 21.0f, v.play_focus).clicked)
    row_play(out, e, v);
  if (v.keep_shown && button(c, Rect::xywh(x_keep, by, k.keep, bh), v.id_keep, Btn::Nav, v.keep_icon, v.keep, 17, v.keep_focus).clicked) row_keep(out, e);
  // [T-CILA3 KI-10] tall rows: the long label when it fits its button (the one-line row keeps the narrow rule)
  // (the button shrinks a label to 75 % before it cuts it: the long one is taken while it needs at most 85 %)
  const auto long_fits = [&](const std::string& s, float w) { return p.measure(Face::Black, 17.0f, s).x * 0.85f + 20.0f <= w; };
  const bool vid_long = k.tall ? long_fits(v.video_long, k.vid) : !c.f.narrow;
  const bool shr_long = k.tall ? long_fits(v.share_long, k.shr) : !c.f.narrow;
  if (v.video && k.vid > 0 &&
      button(c, Rect::xywh(x_vid, by, k.vid, bh), v.id_video, v.video_kind, std::nullopt, vid_long ? v.video_long : v.video_short, 17.0f, v.video_focus)
          .clicked)
    row_video(e, v);
  if (v.share && k.shr > 0 &&
      button(c, Rect::xywh(x_shr, by, k.shr, bh), v.id_share, v.share_ok ? Btn::Nav : Btn::Off, std::nullopt,
             shr_long ? v.share_long : v.share_short, 17.0f)
          .clicked &&
      v.share_ok)
    emit(out, ReplayActionKind::Share, e.path);
  if (v.ana && k.ana > 0 && button(c, Rect::xywh(x_ana, by, k.ana, bh), v.id_ana, Btn::Nav, std::nullopt, v.ana_label, 17.0f).clicked) {
    if (v.ozet) summary_dialog_open(e.path, false, row_what(c, e), e.ozet, e.ozet_stars, e.ozet_ms);   // [3.7 P-OZET]
    else emit(out, ReplayActionKind::Analyse, e.path, 0);   // [3.7 P-ANALIZ]
  }
  if (button(c, Rect::xywh(x_del, by, k.del, bh), v.id_del, Btn::Danger, std::nullopt, v.del, 17, v.del_focus).clicked) row_ask_delete(e);
  row_end(v);
}

void empty_state(Ctx& c, const Rect& area, const UiReplayList& list) {
  const Painter& p = c.p;
  const ImVec2 cc(area.cx(), area.y0 + std::max(70.0f, area.h() * 0.32f));
  p.circle_filled(cc, 44, col::kRow);
  p.dashed_rrect(Rect::center_size(cc, 88, 88), 44, col::kDash, 2);
  paint_icon(p, cc, Icon::Play, 36, col::kHoverBlue);
  p.text(ImVec2(cc.x, cc.y + 72), Align::CenterCenter, Face::Display, 26, col::kText, c.T("Henüz kayıtlı oyun yok", "No recorded games yet"));
  char b[256];
  std::snprintf(b, sizeof b,
                c.T("Odada oynadığın oyunlar burada görünür. Son %d oyun kendiliğinden saklanır; Kaydet'e bastığın kalıcı olur.",
                    "Games you play in a room show up here. The last %d are kept by themselves; the ones you Keep stay for good."),
                std::max(1, list.keep_auto));
  p.text_block(ImVec2(cc.x, cc.y + 94), b, Face::Bold, 16, col::kMuted, std::min(480.0f, area.w() - 40), true);
}

// [3.7 P-CILA R-2] a clip's file name centred at `c` (its first line's centre) and never cut: Black 19, smaller down to 15 when that fits,
// else two lines at 15 broken after the '-' or '_' nearest the middle (a hard break when there is none); returns the extra height
// over one line. A name that still overflows two lines (longer than any the app makes: the replay's stem is at most 120 characters,
// app/replay/clip_window.cpp) gets "…" on its second line.
float clip_name(const Painter& p, ImVec2 c, const std::string& s, float w) {
  for (float fs = 19.0f; fs >= 15.0f; fs -= 1.0f) {
    if (p.measure(Face::Black, fs, s).x <= w) {
      p.text(c, Align::CenterCenter, Face::Black, fs, col::kText, s);
      return 0;
    }
  }
  const float fs = 15.0f;
  size_t cut = 0;   // the last byte of line 1 (exclusive): the longest head that fits, moved back to a '-' / '_' when one is near
  for (size_t i = 1; i < s.size(); ++i) {
    if ((static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) continue;   // never inside a UTF-8 sequence
    if (p.measure(Face::Black, fs, std::string_view(s).substr(0, i)).x > w) break;
    cut = i;
  }
  if (cut == 0) cut = s.size();
  for (size_t i = cut; i > cut / 2 && i < s.size(); --i) {
    if (s[i - 1] == '-' || s[i - 1] == '_') {
      cut = i;
      break;
    }
  }
  const std::string a = s.substr(0, cut), b = s.substr(cut);
  p.text(c, Align::CenterCenter, Face::Black, fs, col::kText, a);
  if (b.empty()) return 0;
  p.text(ImVec2(c.x, c.y + 22), Align::CenterCenter, Face::Black, fs, col::kText, p.fit(b, Face::Black, fs, w));
  return 22;
}

// [h265] "Videoya çevir": the card that takes the rows' place while an export runs / has just finished or failed.
// Running: title, the replay, a progress bar, "%d%%  ·  %.0f× hız  ·  ~%d sn kaldı", İptal. Done: where the file is, Tamam.
// Failed: the approved fixed text (ruling 148, H4; the encoder's own message, x.error, is English and goes to the log:
// app_state.cpp on_video_export), Tamam. Back / B = İptal while it runs, Tamam afterwards.
void export_card(Ctx& c, const Rect& area, const UiReplayExport& x, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const float w = std::min(area.w() - 40.0f, 760.0f);
  const float cx = area.cx();
  const float k = c.f.mob == Mob::PhoneL ? 0.6f : 1.0f;   // [MUI-1] a phone's landscape frame is 360 pt high
  float y = area.y0 + (k < 1.0f ? 6.0f : std::max(30.0f, area.h() * 0.12f));
  const Rect box = Rect::xywh(cx - w / 2, y, w, 0);
  // [3.7 P-KLIP] a clip's card (the replay player's «Paylaş»): its own texts (docs/v37/P-KLIP.md, ruling 426) and buttons
  const bool klip = x.clip && !x.moments;   // [3.7 P-VIDEO1] a video of marked moments: the clip card's buttons, the video's words
  const char* head = klip ? (x.state == UiExportState::Running  ? c.T("Klip hazırlanıyor", "Making the clip")
                               : x.state == UiExportState::Done   ? c.T("Klip hazır", "Clip ready")
                                                                  : c.T("Klip yapılamadı", "The clip could not be made"))
                     : x.state == UiExportState::Running  ? c.T("Video hazırlanıyor", "Making the video")
                     : x.state == UiExportState::Done   ? c.T("Video hazır", "Video ready")
                                                        : c.T("Video yapılamadı", "The video could not be made");
  float head_fs = k < 1.0f ? 24.0f : 32.0f;
  if (x.clip || x.phone) {   // [3.7 P-CILA R-2] a head wider than the card (EN "The clip could not be made" on a 360-dp phone) gets smaller, not clipped
    const float hw = p.measure(Face::Display, head_fs, head).x;
    if (hw > w) head_fs = std::max(18.0f, head_fs * w / hw - 0.5f);
  }
  const bool own = x.clip || x.phone;   // [3.7 P-TELEFON] the whole replay on a phone: the clip card's name line and buttons, the video's words
  p.text(ImVec2(cx, y + 20), Align::CenterCenter, Face::Display, head_fs, x.state == UiExportState::Failed ? col::kErrorText : col::kText, head);
  if (own && !state().prewarm) {   // [3.7 P-KLIP] ui_host check_p_klip.sh: what the card says (no bahis_update on this screen)
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(head);
  }
  y += 52 * k;
  // [3.7 P-CILA R-2] a title wider than the card (a phone in portrait) takes two lines instead of "…"
  if (own && p.measure(Face::Bold, 17, x.title).x > w) {
    const float th = p.block_height(x.title, Face::Bold, 17, w);
    p.text_block(ImVec2(cx, y - 11), x.title, Face::Bold, 17, col::kSoft, w, true);
    y += std::max(0.0f, th - 22.0f);
  } else {
    p.text(ImVec2(cx, y), Align::CenterCenter, Face::Bold, 17, col::kSoft, p.fit(x.title, Face::Bold, 17, w));
  }
  y += 44 * k;
  if (x.state != UiExportState::Failed) {
    const Rect track = Rect::xywh(box.x0, y, w, 18);
    p.rect_filled(track, 9, col::kRow);
    p.rect_stroke(track, 9, 2, col::kPanelBorder);
    const float f = x.state == UiExportState::Done ? 1.0f : std::min(1.0f, std::max(0.0f, x.fraction));
    if (f > 0.01f) p.rect_filled(Rect::xywh(track.x0, track.y0, std::max(18.0f, track.w() * f), track.h()), 9,
                                 x.state == UiExportState::Done ? col::kGreen : col::kYellow);
    y += 40 * k;
  }
  char b[200];
  if (x.state == UiExportState::Running) {
    const int pct = int(std::min(1.0f, std::max(0.0f, x.fraction)) * 100.0f);
    if (x.phone && x.eta_s > 0) {   // [3.7 P-TELEFON] slower than the match: how long it still takes, in minutes
      if (x.eta_s >= 90) std::snprintf(b, sizeof b, c.T("%d%%  ·  yaklaşık %u dk kaldı", "%d%%  ·  about %u min left"), pct, (x.eta_s + 30) / 60);
      else std::snprintf(b, sizeof b, c.T("%d%%  ·  yaklaşık %u sn kaldı", "%d%%  ·  about %u s left"), pct, x.eta_s);
    } else if (x.speed_x > 0.05f && x.eta_s > 0 && !x.phone) {
      char sp[16];   // [3.7 P-GALERI, TEL-6] slower than the match: one decimal ("0,4×"), was "0×"
      std::snprintf(sp, sizeof sp, x.speed_x < 0.95f ? "%.1f" : "%.0f", double(x.speed_x));
      if (char* const dot = std::strchr(sp, '.'); dot != nullptr) *dot = c.T(",", ".")[0];
      std::snprintf(b, sizeof b, c.T("%d%%  ·  %s× hız  ·  yaklaşık %u sn kaldı", "%d%%  ·  %sx speed  ·  about %u s left"), pct, sp, x.eta_s);
    } else {
      std::snprintf(b, sizeof b, "%d%%", pct);
    }
    p.text(ImVec2(cx, y), Align::CenterCenter, Face::Black, 19, col::kText, b);
    y += 34 * k;
    if (own && !state().prewarm) BLT2_TEST_TEXT(b);
    float said = 0;   // its line comes out of the room above the button, not out of the button's place
    if (x.spiker) {   // [3.7 Z-FILM] (PROPOSAL) the film may stand still for a while: this is why
      const char* const wait = c.T("Spiker yazıyor… Film onu en çok 1,5 dakika bekler.", "The commentator is writing… The film waits 1.5 minutes at most.");
      p.text_block(ImVec2(cx, y - 6), wait, Face::Bold, 16, col::kYellow, w, true);
      if (!state().prewarm) BLT2_TEST_TEXT(wait);
      said = (p.block_height(wait, Face::Bold, 16, w) + 6) * (k < 1.0f ? 0.9f : 1.0f);
      y += said;
    }
    const char* const body = klip ? c.T("Tekrar hızlıca oynatılıp klibe yazılıyor.", "The replay is played fast and written to the clip.")
                                : x.phone ? c.T("Tekrar oynatılıp videoya yazılıyor. Bitene kadar uygulama açık ve önde kalmalı.",   // ruling 434
                                                "The replay is played and written to the video. Keep the app open and in front until it is done.")
                                       : c.T("Tekrar hızlıca oynatılıp videoya yazılıyor. Bitene kadar uygulamayı kapatma.",
                                             "The replay is played fast and written to the video. Do not close the app until it is done.");
    p.text_block(ImVec2(cx, y), body, Face::Bold, 16, col::kMuted, w, true);
    y += said > 0 ? std::max(p.block_height(body, Face::Bold, 16, w) + 14 * k, 70 * k - said) : 70 * k;
  } else if (x.state == UiExportState::Done) {
    if (own) {   // [3.7 P-CILA R-2] the clip's file name (no spaces) whole: a smaller size, then two lines broken at a '-' / '_'
      y += clip_name(p, ImVec2(cx, y), x.file_name, w);
    } else {
      p.text(ImVec2(cx, y), Align::CenterCenter, Face::Black, 19, col::kText, p.fit(x.file_name, Face::Black, 19, w));
    }
    y += 30 * k;
    if (!x.folder.empty() && x.clip_share != 2) {   // [3.7 P-KLIP] a phone's clip folder is the app's own: not shown
      p.text(ImVec2(cx, y), Align::CenterCenter, Face::Bold, 16, col::kMuted,
             p.fit(std::string(c.T("Klasör: ", "Folder: ")) + x.folder, Face::Bold, 16, w));
      y += 30 * k;
    }
    if (!x.place.empty()) {   // [3.7 P-GALERI] a phone's: where the video is
      if (!state().prewarm) BLT2_TEST_TEXT(x.place);
      p.text_block(ImVec2(cx, y - 8), x.place, Face::Bold, 16, col::kSoft, w, true);
      y += p.block_height(x.place, Face::Bold, 16, w) + 8 * k;
    }
    y += 30 * k;
  } else {
    const char* const failed = !x.refused.empty() ? x.refused.c_str()   // [3.7 P-GALERI]
                               : klip ? c.T("Klip yazılamadı. Ayrıntı günlükte.", "The clip could not be written. Details are in the log.")   // [3.7 P-KLIP]
                                      : c.T("Video yazılamadı. Ayrıntı günlükte.", "The video could not be written. Details are in the log.");   // [CILA3] ruling 148
    if (!state().prewarm) {   // ui_host check: what the card says (this screen runs no bahis_update, which clears the list)
      if (!own) state().bahis_texts.clear();   // [3.7 P-KLIP] a clip card keeps its head (pushed above)
      BLT2_TEST_TEXT(failed);
    }
    p.text_block(ImVec2(cx, y), failed, Face::Bold, 16, col::kErrorText, w, true);
    y += 80 * k;
  }
  const float bw = 220, bh = 56;
  const Rect br = Rect::xywh(cx - bw / 2, y, bw, bh);
  if (own && x.state != UiExportState::Running) {   // [3.7 P-KLIP] «Paylaş» / «Klasörü aç» (Done), «Tekrara dön», Tamam
    // [3.7 P-CILA R-2] each label whole: one row of equal buttons (at least 220 wide, wider for a long label such as "Back to the
    // replay") when it fits the card; else the first button on a row of its own and the other two under it; else one per row
    // (a phone in portrait). Was: one row of at most 220-wide buttons, which cut «Paylaş», «Tekrara dön» on a phone.
    struct ClipBtn {
      const char* id;
      Btn kind;
      std::optional<Icon> icon;
      const char* label;
      bool focus;
      ReplayActionKind act;
    };
    std::vector<ClipBtn> bs;
    if (x.clip_share != 0) {
      const bool phone = x.clip_share == 2;
      bs.push_back({"rp_clip_share", Btn::Yellow, phone ? Icon::Send : Icon::Folder, phone ? c.T("Paylaş", "Share") : c.T("Klasörü aç", "Open folder"),
                    true, ReplayActionKind::ClipShare});
    }
    if (x.clip_resume)
      bs.push_back({"rp_clip_resume", Btn::Nav, Icon::Back, c.T("Tekrara dön", "Back to the replay"), x.clip_share == 0, ReplayActionKind::ClipResume});
    const bool close_first = x.clip_share == 0 && !x.clip_resume;
    bs.push_back({"rp_export_close", close_first ? Btn::Yellow : Btn::Nav, std::nullopt, c.T("Tamam", "OK"), close_first, ReplayActionKind::ExportClose});
    const float gap = 14, fs = 20;
    // a label at its full size, the icon and the button's own margins (widgets.cpp button: 20) plus a little air
    const auto need = [&](const ClipBtn& b) { return p.measure(heavy_face(fs), fs, b.label).x + (b.icon ? fs * 0.9f + 10 : 0.0f) + 32; };
    const auto widest = [&](size_t from, size_t to) {
      float m = 0;
      for (size_t i = from; i < to; ++i) m = std::max(m, need(bs[i]));
      return m;
    };
    const auto row_w = [&](size_t from, size_t to, float cw) { return cw * float(to - from) + gap * float(to - from - 1); };
    std::vector<std::pair<size_t, size_t>> rows;   // [from, to) of bs per row
    const size_t n = bs.size();
    const float cw_all = std::max(220.0f, widest(0, n));
    if (row_w(0, n, cw_all) <= w) {
      rows.push_back({0, n});
    } else if (n == 3 && row_w(1, 3, std::max(160.0f, widest(1, 3))) <= w) {
      rows.push_back({0, 1});
      rows.push_back({1, 3});
    } else {
      for (size_t i = 0; i < n; ++i) rows.push_back({i, i + 1});
    }
    for (const auto& r : rows) {
      const bool single = r.second - r.first == 1;
      const float cw = rows.size() == 1 ? cw_all
                       : single         ? std::min(w, std::max(260.0f, widest(0, n)))
                                        : std::min((w - gap) / 2, std::max(160.0f, widest(1, 3)));
      float bx = cx - row_w(r.first, r.second, cw) / 2;
      for (size_t i = r.first; i < r.second; ++i) {
        const ClipBtn& b = bs[i];
        if (button(c, Rect::xywh(bx, y, cw, bh), b.id, b.kind, b.icon, b.label, fs, b.focus).clicked) emit(out, b.act);
        bx += cw + gap;
      }
      y += bh + 12;
    }
    return;
  }
  if (x.state == UiExportState::Running) {
    if (button(c, br, "rp_export_cancel", Btn::Danger, Icon::Close, c.T("İptal", "Cancel"), 20, true).clicked) {
      emit(out, ReplayActionKind::ExportCancel);
    }
  } else {
    if (button(c, br, "rp_export_close", Btn::Yellow, std::nullopt, c.T("Tamam", "OK"), 20, true).clicked) {
      emit(out, ReplayActionKind::ExportClose);
    }
  }
}

// [REPLAY-IDX] the broken-replay card (owner-approved text, 22 Nov 2026): it takes the rows' place, as the export card does.
// "Kalsın" has the focus; B / Esc / the back pill = "Kalsın"; "Sil" deletes the file (ReplayActionKind::Delete: the app also
// drops its round index). English: proposals (docs/v35/REPLAY-IDX.md §8).
void broken_card(Ctx& c, const Rect& area, const UiReplayEntry& e, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  BoardState& b = bs();
  const float w = std::min(area.w() - 40.0f, 760.0f);
  const float cx = area.cx();
  const float k = c.f.mob == Mob::PhoneL ? 0.6f : 1.0f;   // a phone's landscape frame is 360 pt high (as the export card)
  float y = area.y0 + (k < 1.0f ? 6.0f : std::max(30.0f, area.h() * 0.12f));
  if (screens::mobile_layout(c)) {   // the phone layouts have no board panel under the rows: the card brings its own
    const float hgt = 60 * k + (k < 1.0f ? 40.0f : 64.0f) + 46 * k + 40 * k + 56 + 16;
    const Rect bg = Rect::xywh(cx - w / 2 - 10, y - 6, w + 20, hgt);
    p.rect_filled(bg, 18, col::kPanel);
    p.rect_stroke(bg, 18, 2, col::kErrorBorder);
  }
  paint_icon(p, ImVec2(cx, y + 22), Icon::Close, k < 1.0f ? 28.0f : 40.0f, col::kErrorText);
  y += 60 * k;
  const char* const head = c.T("Bu tekrar bozuk, oynatılamıyor.", "This replay is damaged and cannot be played.");
  if (!state().prewarm) {   // ui_host / replay_ui checks: what the card says
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(head);
    b.card_text = true;
  }
  p.text_block(ImVec2(cx, y), head, Face::Display, k < 1.0f ? 22.0f : 28.0f, col::kErrorText, w, true);
  y += (k < 1.0f ? 40.0f : 64.0f);
  std::string what = e.when;
  const std::string room = name_text(c, e.room_name, e.room_kind);
  if (!room.empty()) what += (what.empty() ? "" : "  \xC2\xB7  ") + room;
  p.text(ImVec2(cx, y), Align::CenterCenter, Face::Bold, 17, col::kSoft, p.fit(what, Face::Bold, 17, w));
  y += 46 * k;
  p.text(ImVec2(cx, y), Align::CenterCenter, Face::Black, 22, col::kText, c.T("Silinsin mi?", "Delete it?"));
  y += 40 * k;
  const float bw = std::min(200.0f, (w - 20) / 2), bh = 56;
  const Rect r_del = Rect::xywh(cx - bw - 10, y, bw, bh), r_keep = Rect::xywh(cx + 10, y, bw, bh);
  if (button(c, r_del, "rp_broken_del", Btn::Danger, Icon::Close, c.T("Sil", "Delete"), 20).clicked) {
    emit(out, ReplayActionKind::Delete, e.path);
    b.broken_path.clear();
    b.want_focus_next = true;
  }
  if (button(c, r_keep, "rp_broken_keep", Btn::Nav, std::nullopt, c.T("Kalsın", "Leave it"), 20, true).clicked) {
    b.refocus_play_path = b.broken_path;
    b.broken_path.clear();
    b.want_focus_next = true;
  }
}

// the entry the broken card is open for (nullptr: none, or it is gone from the list meanwhile: the card closes)
const UiReplayEntry* broken_entry(const UiReplayList& list) {
  BoardState& b = bs();
  if (b.card_text && b.broken_path.empty() && b.video_path.empty() && !state().prewarm) {   // the card closed: its text is no longer on the screen
    state().bahis_texts.clear();
    b.card_text = false;
  }
  if (b.broken_path.empty()) return nullptr;
  for (const UiReplayEntry& e : list.entries)
    if (e.path == b.broken_path && e.compat == UiReplayCompat::Damaged) return &e;
  b.broken_path.clear();
  return nullptr;
}
void broken_card_close() {   // "Kalsın" by B / Esc / the back pill
  BoardState& b = bs();
  b.refocus_play_path = b.broken_path;
  b.broken_path.clear();
  b.want_focus_next = true;
}

// [3.5 VIDEO-CERCEVE] "Videoya çevir": the dialog (rulings 204 / 207, the approved mockup) that takes the rows' place, as the
// broken card does: "Görüntü filtresi" (Filtresiz = the app's Standart, xBRZ, CRT, HQx: the names of Ayarlar > Ekran), "Çerçeve"
// (Yok = the bare picture, as before / Çerçeveli = A1), İptal / Başla (Başla has the focus). B / Esc / the back pill = İptal.
// Pad, keyboard, mouse and touch: the segmented controls and the buttons are the app's own widgets. New strings: proposals
// (docs/v35/VIDEO-CERCEVE.md).
const UiReplayEntry* video_entry(const UiReplayList& list) {
  BoardState& b = bs();
  if (b.video_path.empty()) return nullptr;
  for (const UiReplayEntry& e : list.entries)
    if (e.path == b.video_path && e.compat == UiReplayCompat::Ok && list.can_export && list.can_play) return &e;
  b.video_path.clear();   // gone meanwhile (deleted, or the host lost the encoder)
  return nullptr;
}
void video_dialog_close() {   // İptal (the button, B / Esc, the back pill): back to that row's "Videoya çevir"
  BoardState& b = bs();
  b.refocus_video_path = b.video_path;
  b.video_path.clear();
  b.want_focus_next = true;
  if (b.card_text && !state().prewarm) {   // its title is no longer on the screen
    state().bahis_texts.clear();
    b.card_text = false;
  }
}
void summary_dialog_close() {   // [3.7 P-OZET] İptal, B / Esc, the back pill
  BoardState& b = bs();
  b.ozet_target.clear();
  b.want_focus_next = true;
  if (b.card_text && !state().prewarm) {
    state().bahis_texts.clear();
    b.card_text = false;
  }
}
// [3.7 P-OZET] the «Maç özeti» window over the rows (either tab): the same window as «Video oluştur» (filter, frame, Yazılar, quality,
// music, effects; the remembered choice), its Başla sends the summary
void summary_dialog(Ctx& c, const Rect& area, std::vector<ReplayAction>& out) {
  BoardState& b = bs();
  b.ozet.high_ok = ozet_start_high_ok;
  b.ozet.whole = false;
  b.ozet.about_said = true;   // [3.7 P-TELEFON] "yaklaşık 0:43" stands in the same line
  b.ozet.seconds = b.ozet_ms / 1000.0;
  const VideoPicture pic = b.ozet.picture();
  char what[240], note[260];
  const uint32_t sec = (b.ozet_ms + 500) / 1000;
  // the moments and the length first: a long room name is what the line cuts off
  std::snprintf(what, sizeof what, c.T("%d an \xC2\xB7 yaklaşık %u:%02u  \xC2\xB7  %s", b.ozet_moments == 1 ? "%d moment \xC2\xB7 about %u:%02u  \xC2\xB7  %s" : "%d moments \xC2\xB7 about %u:%02u  \xC2\xB7  %s"),
                b.ozet_moments, sec / 60, sec % 60, b.ozet_what.c_str());
  std::snprintf(note, sizeof note,
                b.ozet.framed ? c.T("Maçın öne çıkan anları kısa bir filmde, sonunda kazanan. %d×%d olur.",   // rulings 426, 434
                                    "The match's highlights in one short film, the winner at the end. It is %d×%d.")
                              : c.T("Maçın öne çıkan anları kısa bir filmde, sonunda kazanan. Yalnız oyun görüntüsü (%d×%d).",
                                    "The match's highlights in one short film, the winner at the end. Only the game picture (%d×%d)."),
                pic.w, pic.h);
  const int r = settings_form(c, area, c.T("Maç özeti", "Match summary"), what, note, "rp_ozet_cancel", "rp_ozet_go", b.ozet);
  if (!state().prewarm) b.card_text = true;
  if (r == 1) {
    summary_dialog_close();
  } else if (r == 2) {
    emit(out, b.ozet_id ? ReplayActionKind::ServerSummary : ReplayActionKind::Summary, b.ozet_target, b.ozet.value());
    summary_dialog_close();
  }
}
}  // namespace

void summary_dialog_open(const std::string& target, bool server_id, const std::string& what, int moments, int stars, uint32_t ms) {   // [3.7 P-OZET]
  if (state().prewarm) return;
  BoardState& b = bs();
  b.ozet_target = target;
  b.ozet_id = server_id;
  b.ozet_what = what;
  b.ozet_moments = moments;
  b.ozet_stars = stars;
  b.ozet_ms = ms;
  b.ozet = VideoChoice{};   // the sound: 100 / 100, as every window
  b.ozet.filter = video_start_filter;
  b.ozet.framed = video_start_framed;
  b.ozet.high = video_start_high;
  b.ozet.captions = ozet_start_captions;
  b.ozet.ask_captions = true;
  b.ozet.spiker = ozet_start_spiker;   // [3.7 Z-FILM]
  b.ozet.ask_spiker = true;
  b.want_focus_next = true;
}
// [3.7 P-VIDEO2] "yaklaşık 19 MB" / "yaklaşık 1,2 GB": from the bit rates the job encodes with
std::string video_size_text(const Ctx& c, const VideoChoice& b) {
  if (b.seconds <= 0) return "";
  const double mb = video_file_mb(b.picture(), b.whole, b.seconds);
  char n[48];
  if (mb >= 1000) {
    const int t = int(mb / 100 + 0.5);
    std::snprintf(n, sizeof n, b.about_said ? c.T("%d,%d GB", "%d.%d GB") : c.T("yaklaşık %d,%d GB", "about %d.%d GB"), t / 10, t % 10);
  } else {
    std::snprintf(n, sizeof n, b.about_said ? "%d MB" : c.T("yaklaşık %d MB", "about %d MB"), std::max(1, int(mb + 0.5)));
  }
  return n;
}
// the line beside / under the title: what the video is of, then its size, which is never the part that is cut off
static void form_what(Ctx& c, const std::string& what, const VideoChoice& b, float x, float y, float size, float x1) {
  const Painter& p = c.p;
  const std::string mb = video_size_text(c, b);
  const std::string tail = mb.empty() ? mb : "  \xC2\xB7  " + mb;
  const float tw = tail.empty() ? 0.0f : p.measure(Face::Black, size, tail).x;
  const Rect r = p.text(ImVec2(x, y), Align::LeftCenter, Face::Bold, size, col::kSoft, p.fit(what, Face::Bold, size, std::max(0.0f, x1 - x - tw)));
  if (!tail.empty()) p.text(ImVec2(r.x1, y), Align::LeftCenter, Face::Black, size, col::kSoft, tail);
  if (!state().prewarm && !mb.empty()) BLT2_TEST_TEXT("video:size:" + mb);
}
// «Kalite»: Yüksek is greyed where the encoder does not take the picture it would be (the note says so: form_note)
static void form_quality(Ctx& c, const Rect& r, VideoChoice& b) {
  const bool ok = (b.high_ok & (b.framed ? 1 : 2)) != 0;
  const int k = segmented(c, r, "video_quality", {"Normal", c.T("Yüksek", "High")}, b.high_now() ? 1 : 0, true, ok ? 0u : 2u);
  if (k >= 0) b.high = k == 1;
}
static std::string form_note(const Ctx& c, const std::string& note, const VideoChoice& b) {
  if ((b.high_ok & (b.framed ? 1 : 2)) != 0) return note;
  return std::string(c.T("Bu cihaz bu ayarla yüksek kalite yapamıyor.", "This device cannot do high quality with this setting.")) + " " + note;
}
// [3.7 P-TELEFON] what to know before a phone makes a whole replay's video, over the note
static void form_before(Ctx& c, ImVec2 at, const VideoChoice& b, float size, float w, float line) {
  c.p.text_block(at, b.before, Face::Black, size, col::kYellow, w, false, line);
  if (!state().prewarm) BLT2_TEST_TEXT("video:before:" + b.before);
}
// [3.7 Z-FILM] «Spiker» and the sentence under it (ruling 457): it says where the names go, so it is never cut
static const char* spiker_label(const Ctx& c) { return c.T("Spiker", "Commentator"); }
static const char* spiker_says(const Ctx& c) {
  return c.T("Spiker: Oyuncu adları ve maçtaki olaylar, şakaları yazması için Claude'a (Anthropic) gönderilir.",
             "Commentator: player names and match events are sent to Claude (Anthropic) to write the jokes.");
}
static void form_spiker(Ctx& c, const Rect& r, VideoChoice& b) {
  const int k = segmented(c, r, "video_spiker", {c.T("Kapalı", "Off"), c.T("Açık", "On")}, b.spiker ? 1 : 0);
  if (k >= 0) b.spiker = k == 1;
}
static void form_spiker_says(Ctx& c, ImVec2 at, float size, float w, float line) {
  c.p.text_block(at, spiker_says(c), Face::Bold, size, col::kSoft, w, false, line);
  if (!state().prewarm) BLT2_TEST_TEXT(std::string("video:spiker:") + spiker_says(c));
}
static const DisplayFilter kFormFilters[4] = {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx};
// [3.7 P-ANLAR] a phone held sideways (360 points high): the picture on the left, the sound on the right, 48-point controls
static int settings_form_columns(Ctx& c, const Rect& area, const char* title, const std::string& what, const char* note, const char* id_cancel,
                                 const char* id_go, VideoChoice& b) {
  const Painter& p = c.p;
  const float pad = 12, g = 8, lab = 22, ctl = 48, seg = 58;   // [3.7 P-VIDEO1] a choice strip's cells are 10 lower than the strip: 48 for the finger
  const float w = std::min(area.w(), 900.0f), inner = w - 2 * pad, col_w = (inner - 20) / 2;
  const float bef_h = b.before.empty() ? 0.0f : p.block_height(b.before, Face::Black, 13.5f, inner - 2 * 148 - 16, 17) + 3;   // [3.7 P-TELEFON]
  const float note_h = bef_h + p.block_height(note, Face::Bold, 13.5f, inner - 2 * 148 - 16, 17);
  const float says_h = b.ask_spiker ? p.block_height(spiker_says(c), Face::Bold, 13.5f, inner, 17) + 4 : 0.0f;   // [3.7 Z-FILM]
  const float bot = std::max(ctl, note_h);
  const float h = pad + 30 + g + 2 * (lab + seg) + g + says_h + 10 + bot + pad;
  const Rect box = Rect::xywh(area.cx() - w / 2, area.y0 + std::max(0.0f, (area.h() - h) / 2), w, h);
  p.rect_filled(box, 18, col::kPanelSolid);
  p.rect_stroke(box, 18, 2, col::kPanelBorder);
  if (!state().prewarm) {
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(title);
  }
  const float x1 = box.x0 + pad, x2 = x1 + col_w + 20;
  float y = box.y0 + pad;
  const Rect tr = p.text(ImVec2(x1, y + 15), Align::LeftCenter, Face::Display, 24, col::kText, title);
  form_what(c, what, b, tr.x1 + 14, y + 16, 15, box.x1 - pad);
  y += 30 + g;
  const auto label = [&](float x, float yy, const char* t) { p.text(ImVec2(x, yy + lab / 2 - 2), Align::LeftCenter, Face::Black, 14.5f, col::kSoft, t); };
  const float y2 = y + lab + seg + g;
  label(x1, y, c.T("Görüntü filtresi", "Display filter"));
  int fsel = 0;
  for (int i = 0; i < 4; ++i)
    if (kFormFilters[i] == b.filter) fsel = i;
  const int fk = segmented(c, Rect::xywh(x1, y + lab, col_w, seg), "video_filter", {c.T("Filtresiz", "No filter"), "xBRZ", "CRT", "HQx"}, fsel);
  if (fk >= 0 && fk < 4) b.filter = kFormFilters[fk];
  label(x1, y2, c.T("Çerçeve", "Frame"));
  const float cap_w = b.ask_captions ? col_w * 0.42f : 0.0f, fr_w = col_w - cap_w - (b.ask_captions ? 10.0f : 0.0f);   // [3.7 P-VIDEO1] «Yazılar» beside the frame
  const int rk = segmented(c, Rect::xywh(x1, y2 + lab, fr_w, seg), "video_frame", {c.T("Yok", "None"), c.T("Çerçeveli", "Framed")}, b.framed ? 1 : 0);
  if (rk >= 0) b.framed = rk == 1;
  if (b.ask_captions) {
    label(x1 + fr_w + 10, y2, c.T("Yazılar", "Captions"));
    const int ck = segmented(c, Rect::xywh(x1 + fr_w + 10, y2 + lab, cap_w, seg), "video_captions", {c.T("Kapalı", "Off"), c.T("Açık", "On")}, b.captions ? 1 : 0);
    if (ck >= 0) b.captions = ck == 1;
  }
  const float mix_w = (col_w - 12) / 2;   // [3.7 P-VIDEO2] the two sliders share the line over «Kalite»
  label(x2, y, c.T("Müzik", "Music"));
  const int mv = slider(c, Rect::xywh(x2, y + lab + (seg - ctl) / 2, mix_w, ctl), "video_music", b.music);
  if (mv >= 0) b.music = mv;
  label(x2 + mix_w + 12, y, c.T("Efektler", "Effects"));
  const int ev = slider(c, Rect::xywh(x2 + mix_w + 12, y + lab + (seg - ctl) / 2, mix_w, ctl), "video_effects", b.effects);
  if (ev >= 0) b.effects = ev;
  label(x2, y2, c.T("Kalite", "Quality"));
  const float spk_w = b.ask_spiker ? col_w * 0.42f : 0.0f, qu_w = col_w - spk_w - (b.ask_spiker ? 10.0f : 0.0f);   // [3.7 Z-FILM] «Spiker» beside «Kalite»
  form_quality(c, Rect::xywh(x2, y2 + lab, qu_w, seg), b);
  if (b.ask_spiker) {
    label(x2 + qu_w + 10, y2, spiker_label(c));
    form_spiker(c, Rect::xywh(x2 + qu_w + 10, y2 + lab, spk_w, seg), b);
    form_spiker_says(c, ImVec2(x1, y2 + lab + seg + 4), 13.5f, inner, 17);
  }
  y = y2 + lab + seg + says_h + 10;
  const float ny = y + std::max(0.0f, (bot - note_h) / 2);
  if (!b.before.empty()) form_before(c, ImVec2(x1, ny), b, 13.5f, inner - 2 * 148 - 16, 17);
  p.text_block(ImVec2(x1, ny + bef_h), note, Face::Bold, 13.5f, col::kFaint, inner - 2 * 148 - 16, false, 17);
  const Rect r_go = Rect::xywh(box.x1 - pad - 144, y, 144, ctl), r_cancel = Rect::xywh(r_go.x0 - 8 - 144, y, 144, ctl);
  if (button(c, r_cancel, id_cancel, Btn::Nav, std::nullopt, c.T("İptal", "Cancel"), 17).clicked) return 1;
  if (button(c, r_go, id_go, Btn::Yellow, std::nullopt, c.T("Başla", "Start"), 17, true).clicked) return 2;
  return 0;
}
// [3.7 P-ANLAR] the window itself is shared by «Videoya çevir» and the replay player's «Paylaş» (a clip of the moment): the caller gives
// the title, the line under it, the note and where the choice lives. Returns 1 = İptal, 2 = Başla, 0 = still open.
int settings_form(Ctx& c, const Rect& area, const char* title, const std::string& what, const char* base_note, const char* id_cancel, const char* id_go,
                  VideoChoice& b) {
  const Painter& p = c.p;
  const std::string whole_note = form_note(c, base_note, b);   // [3.7 P-VIDEO2]
  const char* const note = whole_note.c_str();
  const bool touch = c.f.mobile_small();   // [3.7 P-ANLAR] every control 48 points high; a phone held sideways: two columns
  const bool columns = touch && !c.f.portrait();
  const float w = touch ? std::min(area.w(), columns ? 900.0f : 640.0f) : std::min(area.w() - 40.0f, 640.0f);
  const float cx = area.cx();
  const float x0 = cx - w / 2;
  const char* const l_filter = c.T("Görüntü filtresi", "Display filter");
  const char* const l_frame = c.T("Çerçeve", "Frame");
  // the full layout (labels over the controls), or, where the board is short (a 960x540 window), a compact one: the labels left
  // of the controls, the replay's name beside the title, the note on one line, smaller buttons
  const bool finger = touch || c.f.mob != Mob::None;   // [3.7 P-CILA4] (TEL-7) also a tablet held sideways
  float pad = 24, seg_h = finger ? 58.0f : 48.0f, btn_h = 56;   // [3.7 P-VIDEO1] 58: the cells inside are 48 for the finger
  float inner_w = w - 2 * pad;
  float bef_h = b.before.empty() ? 0.0f : p.block_height(b.before, Face::Black, 14.5f, inner_w, 19) + 4;   // [3.7 P-TELEFON]
  float note_h = bef_h + p.block_height(note, Face::Bold, 14.5f, inner_w, 19);
  float mix_h = finger ? 48.0f : 44.0f;   // [3.5 VIDEO-SES] the two one-line sound rows (label left, the Ayarlar slider right)
  const char* const l_music = c.T("Müzik", "Music");
  const char* const l_effects = c.T("Efektler", "Effects");
  const char* const l_cap = c.T("Yazılar", "Captions");   // [3.7 P-VIDEO1] one line, as the sound rows
  const float cap_h = b.ask_captions ? seg_h + 14.0f : 0.0f;
  const char* const l_quality = c.T("Kalite", "Quality");   // [3.7 P-VIDEO2] a line of its own, as «Yazılar»
  const char* const l_spk = spiker_label(c);   // [3.7 Z-FILM] a line of its own, its sentence right under it
  float says_h = b.ask_spiker ? p.block_height(spiker_says(c), Face::Bold, 14.0f, inner_w, 18) : 0.0f;
  const float spk_h = b.ask_spiker ? seg_h + 4 + says_h + 14.0f : 0.0f;
  const float full_h = pad + 34 + 30 + 34 + seg_h + 22 + 34 + seg_h + 16 + seg_h + 14 + cap_h + spk_h + mix_h + 8 + mix_h + 14 + note_h + 20 + btn_h + pad;
  // [3.7 P-CILA4] (TEL-7) a tablet held sideways, where the labels do not fit over the controls: two columns too
  if (columns || (c.f.mob == Mob::TabletL && full_h > area.h() - 16.0f)) return settings_form_columns(c, area, title, what, note, id_cancel, id_go, b);
  const bool compact = full_h > area.h() - (touch ? 0.0f : 16.0f);
  // [3.5 VIDEO-SES] the compact layout got two rows taller: where even that does not fit (a 960x540 window) a denser one
  float g = 8, gn = 10, head = 32;   // the compact layout's row gap, the gap around the note, the title line
  bool dense = false;
  // [3.7 Z-FILM] compact: «Yazılar» and «Spiker» share a line where it is wide enough, and so do «Çerçeve» and «Kalite» in the densest one
  bool pair = false, pair_fr = false, no_note = false, over = false;
  if (compact) {
    pair = b.ask_spiker && b.ask_captions && w >= 520;
    const float compact_h = 16 + 32 + 8 + 40 + 8 + 40 + 48 + (b.ask_captions ? 48 : 0) + (b.ask_spiker ? (pair ? 0 : 48) + 38 : 0) + 8 + 36 + 8 + 36 + 10 + 19 + 10 + 48 + 16;
    dense = compact_h > area.h() - 16;
  }
  float label_w = 0;
  float mix_label_w = 0;
  if (compact) {
    pad = 16, seg_h = 40, btn_h = 48, mix_h = 36;
    if (dense) pad = 12, seg_h = 32, btn_h = 40, mix_h = 30, g = 5, gn = 6, head = 28;
    if (dense && area.h() < 300) seg_h = 29, mix_h = 28, g = 4, gn = 5;   // [3.7 P-VIDEO2] the board of a 960x540 window, with «Kalite»
    inner_w = w - 2 * pad;
    note_h = dense ? 17 : 19;
    if (b.ask_spiker) {
      over = finger && !dense;
      if (over) seg_h = 58, mix_h = 48;   // a small upright phone: closer together, the controls stay a finger's, the four filters take the whole line
      if (dense && area.h() < 300 && (b.high_ok & (b.framed ? 1 : 2)) != 0) no_note = true, note_h = 0, gn = 4;   // the lowest window: its line goes, the sentence stays
      pair_fr = dense && pair;
      says_h = p.block_height(spiker_says(c), Face::Bold, 13.0f, inner_w, 16);
    }
    if (bef_h > 0) bef_h = p.block_height(b.before, Face::Black, 14.5f, inner_w, 19) + 2, note_h += bef_h;
    label_w = std::max({p.measure(Face::Black, 15, l_filter).x, p.measure(Face::Black, 15, l_frame).x, p.measure(Face::Black, 15, l_quality).x}) + 16;
    mix_label_w = label_w;   // the sliders line up with the segmented controls
  }
  if (!compact) mix_label_w = std::max({p.measure(Face::Black, 15, l_music).x, p.measure(Face::Black, 15, l_effects).x, p.measure(Face::Black, 15, l_quality).x, b.ask_captions ? p.measure(Face::Black, 15, l_cap).x : 0.0f, b.ask_spiker ? p.measure(Face::Black, 15, l_spk).x : 0.0f}) + 24;
  const float h = compact ? pad + head + g + (over ? 22.0f : 0.0f) + seg_h + g + seg_h + (pair_fr ? 0.0f : g + seg_h) + (b.ask_captions ? g + seg_h : 0.0f) + (b.ask_spiker ? (pair ? 0.0f : g + seg_h) + 3 + says_h : 0.0f) + g + mix_h +
                                g + mix_h + gn + note_h + gn + btn_h + pad : full_h;
  const float y = c.modal  ? area.cy() - h / 2
                  : compact ? area.y0 + std::max(0.0f, std::min(12.0f, area.h() - h)) : area.y0 + std::max(12.0f, std::min(40.0f, area.h() * 0.06f));
  const Rect box = Rect::xywh(x0, y, w, h);
  p.rect_filled(box, 18, col::kPanelSolid);
  p.rect_stroke(box, 18, 2, col::kPanelBorder);
  if (!state().prewarm) {   // ui_host checks: the dialog is on the screen
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(title);
  }
  float yy = y + pad;
  const float lx = x0 + pad;
  const Rect tr = p.text(ImVec2(lx, yy + 15), Align::LeftCenter, Face::Display, 26, col::kText, title);
  if (compact) {
    form_what(c, what, b, tr.x1 + 14, yy + 16, 15, x0 + w - pad);
    yy += head + g;
  } else {
    yy += 34;
    form_what(c, what, b, lx, yy + 10, 16, lx + inner_w);
    yy += 30;
  }
  const DisplayFilter kinds[4] = {DisplayFilter::Standard, DisplayFilter::Xbrz, DisplayFilter::Crt, DisplayFilter::Hqx};
  const std::vector<std::string_view> fnames = {c.T("Filtresiz", "No filter"), "xBRZ", "CRT", "HQx"};
  const std::vector<std::string_view> rnames = {c.T("Yok", "None"), c.T("Çerçeveli", "Framed")};
  int fsel = 0;
  for (int i = 0; i < 4; ++i)
    if (kinds[i] == b.filter) fsel = i;
  // Görüntü filtresi
  if (over) p.text(ImVec2(lx, yy + 9), Align::LeftCenter, Face::Black, 15, col::kSoft, l_filter), yy += 22;
  else if (compact) p.text(ImVec2(lx, yy + seg_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_filter);
  else p.text(ImVec2(lx, yy + 14), Align::LeftCenter, Face::Black, 15, col::kSoft, l_filter), yy += 34;
  const int fk = segmented(c, Rect::xywh(lx + (over ? 0.0f : label_w), yy, inner_w - (over ? 0.0f : label_w), seg_h), "video_filter", fnames, fsel);
  if (fk >= 0 && fk < 4) b.filter = kinds[fk];
  yy += seg_h + (compact ? g : 22);
  // Çerçeve
  if (compact) p.text(ImVec2(lx, yy + seg_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_frame);
  else p.text(ImVec2(lx, yy + 14), Align::LeftCenter, Face::Black, 15, col::kSoft, l_frame), yy += 34;
  // [3.7 Z-FILM] two choices on one line: the second one's label starts at `half`
  const float half = lx + inner_w / 2 + 8, half_label = std::max(p.measure(Face::Black, 15, l_quality).x, p.measure(Face::Black, 15, l_spk).x) + 10;
  const int rk = segmented(c, Rect::xywh(lx + label_w, yy, (pair_fr ? half - 16 : lx + inner_w) - lx - label_w, seg_h), "video_frame", rnames, b.framed ? 1 : 0);
  if (rk >= 0) b.framed = rk == 1;
  if (!pair_fr) yy += seg_h + (compact ? g : 16);
  // [3.7 P-VIDEO2] Kalite
  p.text(ImVec2(pair_fr ? half : lx, yy + seg_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_quality);
  form_quality(c, pair_fr ? Rect::xywh(half + half_label, yy, lx + inner_w - half - half_label, seg_h) : Rect::xywh(lx + mix_label_w, yy, inner_w - mix_label_w, seg_h), b);
  yy += seg_h + (compact ? g : 14);
  if (b.ask_captions) {   // [3.7 P-VIDEO1] Yazılar
    const float ch = seg_h;
    p.text(ImVec2(lx, yy + ch / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_cap);
    const int ck = segmented(c, Rect::xywh(lx + mix_label_w, yy, (pair ? half - 16 : lx + inner_w) - lx - mix_label_w, ch), "video_captions", {c.T("Kapalı", "Off"), c.T("Açık", "On")}, b.captions ? 1 : 0);
    if (ck >= 0) b.captions = ck == 1;
    if (!pair) yy += ch + (compact ? g : 14);
  }
  if (b.ask_spiker) {   // [3.7 Z-FILM]
    p.text(ImVec2(pair ? half : lx, yy + seg_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_spk);
    form_spiker(c, pair ? Rect::xywh(half + half_label, yy, lx + inner_w - half - half_label, seg_h) : Rect::xywh(lx + mix_label_w, yy, inner_w - mix_label_w, seg_h), b);
    yy += seg_h + (compact ? 3 : 4);
    form_spiker_says(c, ImVec2(lx, yy), compact ? 13.0f : 14.0f, inner_w, compact ? 16.0f : 18.0f);
    yy += says_h + (compact ? g : 14);
  }
  // [3.5 VIDEO-SES] Müzik / Efektler: this video's sound only (100 / 100 at every opening); the slider is Ayarlar's widget
  p.text(ImVec2(lx, yy + mix_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_music);
  const int mv = slider(c, Rect::xywh(lx + mix_label_w, yy, inner_w - mix_label_w, mix_h), "video_music", b.music);
  if (mv >= 0) b.music = mv;
  yy += mix_h + (compact ? g : 8);
  p.text(ImVec2(lx, yy + mix_h / 2), Align::LeftCenter, Face::Black, 15, col::kSoft, l_effects);
  const int ev = slider(c, Rect::xywh(lx + mix_label_w, yy, inner_w - mix_label_w, mix_h), "video_effects", b.effects);
  if (ev >= 0) b.effects = ev;
  yy += mix_h + (compact ? gn : 14);
  if (bef_h > 0) form_before(c, ImVec2(lx, yy), b, 14.5f, inner_w, 19);
  if (no_note) {
  } else if (compact) p.text(ImVec2(lx, yy + bef_h + (note_h - bef_h) / 2), Align::LeftCenter, Face::Bold, 14.5f, col::kFaint, p.fit(note, Face::Bold, 14.5f, inner_w));
  else p.text_block(ImVec2(lx, yy + bef_h), note, Face::Bold, 14.5f, col::kFaint, inner_w, false, 19);
  yy += note_h + (compact ? gn : 20);
  // İptal / Başla, right-aligned as in the mockup
  const float bw = std::min(180.0f, (inner_w - 12) / 2);
  const Rect r_go = Rect::xywh(x0 + w - pad - bw, yy, bw, btn_h), r_cancel = Rect::xywh(r_go.x0 - 12 - bw, yy, bw, btn_h);
  if (button(c, r_cancel, id_cancel, Btn::Nav, std::nullopt, c.T("İptal", "Cancel"), compact ? 18.0f : 20.0f).clicked) return 1;
  if (button(c, r_go, id_go, Btn::Yellow, std::nullopt, c.T("Başla", "Start"), compact ? 18.0f : 20.0f, true).clicked) return 2;
  return 0;
}
namespace {
// [3.7 P-TELEFON] a phone or tablet (ruling 419): how long it takes and that the app must stay in front (texts: ruling 434)
std::string before_text(const Ctx& c, const VideoChoice& b) {
  const int cost = video_start_cost[video_cost_index(b.framed, b.high_now())];
  if (cost <= 0) return "";
  const int s = std::max(1, int(b.seconds * cost / 1000.0 + 0.5));
  char t[200];
  if (s < 90) std::snprintf(t, sizeof t, c.T("Yaklaşık %d sn sürer. Bitene kadar uygulama açık ve önde kalmalı.", "Takes about %d s. Keep the app open and in front until it is done."), (s + 9) / 10 * 10);
  else std::snprintf(t, sizeof t, c.T("Yaklaşık %d dk sürer. Bitene kadar uygulama açık ve önde kalmalı.", "Takes about %d min. Keep the app open and in front until it is done."), (s + 59) / 60);
  return t;
}
void video_dialog(Ctx& c, const Rect& area, const UiReplayEntry& e, std::vector<ReplayAction>& out) {
  BoardState& b = bs();
  std::string what = e.when;
  const std::string room = name_text(c, e.room_name, e.room_kind);
  if (!room.empty()) what += (what.empty() ? "" : "  \xC2\xB7  ") + room;
  b.video.high_ok = video_start_high_ok;   // [3.7 P-VIDEO2]
  b.video.whole = true;
  b.video.seconds = (e.video_ms > 0 ? e.video_ms : e.duration_ms) / 1000.0;   // [3.7 P-CILA3]
  b.video.max_bytes = video_start_max_bytes;   // [3.7 P-TELEFON]
  b.video.before = before_text(c, b.video);
  const VideoPicture pic = b.video.picture();
  char note[200];
  std::snprintf(note, sizeof note,
                b.video.framed ? c.T("Video %d×%d olur: iki ekran ortada, oyuncular ve tur bilgisi yanlarda.",
                                     "The video is %d×%d: both screens in the middle, the players and the round at the sides.")
                               : c.T("Yalnız oyun görüntüsü yazılır (%d×%d).", "Only the game picture is written (%d×%d)."),
                pic.w, pic.h);
  const int r = settings_form(c, area, c.T("Videoya çevir", "Make video"), what, note, "rp_video_cancel", "rp_video_go", b.video);
  if (!state().prewarm) b.card_text = true;
  if (r == 1) {
    video_dialog_close();
  } else if (r == 2) {
    emit(out, ReplayActionKind::Export, e.path, b.video.value());
    b.refocus_video_path.clear();
    b.video_path.clear();
    b.want_focus_next = true;
    if (!state().prewarm) {
      state().bahis_texts.clear();
      b.card_text = false;
    }
  }
}

// [3.6 I-EKRAN] the board's frame, shared by both layouts: the start (the confirm of a row that went away, the export card's
// changes, the focus request), the info line, what is open over the rows, the back pill and B / Esc.
struct BoardFrame {
  bool srv_tab = false;                       // [B5-2] the "Sunucu" tab
  bool exporting = false;                     // [h265]
  bool analysing = false;                     // [3.7 P-ANALIZ] the «Analiz» card is up (both tabs)
  const UiReplayEntry* vdlg = nullptr;        // [3.5 VIDEO-CERCEVE]
  bool sdlg = false;                          // [3.7 P-OZET] the «Maç özeti» window
  const UiReplayEntry* broken = nullptr;      // [REPLAY-IDX]
  std::string info;                           // "Son 5 oyun otomatik saklanır" / "Oyun kaydı kapalı · …"
  size_t focus_row = 0;                       // the row that takes the focus when the board opens: the one asked for, else the first
};
BoardFrame board_begin(const Ctx& c, const UiReplayList& list) {
  BoardState& b = bs();
  if (!b.confirm_path.empty()) {
    bool found = false;
    for (const UiReplayEntry& e : list.entries) found = found || e.path == b.confirm_path;
    if (!found) b.confirm_path.clear();   // deleted (or gone) meanwhile
  }
  if (list.export_job.state != b.last_export && !state().prewarm) {   // [h265] the card appeared / changed / went away
    if (list.export_job.state == UiExportState::None) b.entered = false;   // the rows are back: focus the row just exported
    b.last_export = list.export_job.state;
    b.confirm_path.clear();
    b.want_focus_next = true;
  }
  if (list.export_job.clip_share != b.last_clip_share && !state().prewarm) {   // [3.7 P-GALERI] «Paylaş» goes once the video is in Photos
    b.last_clip_share = list.export_job.clip_share;
    b.want_focus_next = true;
  }
  if (list.analysis.state != b.last_analysis && !state().prewarm) {   // [3.7 P-ANALIZ] as the export card
    if (list.analysis.state == UiAnalysisState::None) b.entered = false;
    b.last_analysis = list.analysis.state;
    b.confirm_path.clear();
    b.want_focus_next = true;
  }
  if (b.want_focus_next && !state().prewarm) {
    state().want_default_focus = true;
    b.want_focus_next = false;
  }
  BoardFrame f;
  f.srv_tab = list.server.available && list.server.tab;
  f.exporting = list.export_job.state != UiExportState::None;
  f.analysing = list.analysis.state != UiAnalysisState::None;   // [3.7 P-ANALIZ]
  ana_col = list.can_analyse;
  video_start_filter = list.video_filter;   // [3.5 VIDEO-CERCEVE]
  video_start_framed = list.video_framed;
  video_start_high = list.video_high;   // [3.7 P-VIDEO2]
  video_start_high_ok = list.video_high_ok;
  video_start_cost = list.video_cost;   // [3.7 P-TELEFON]
  video_start_max_bytes = list.video_max_bytes;
  ozet_start_spiker = list.video_spiker;       // [3.7 Z-FILM]
  ozet_start_captions = list.video_captions;   // [3.7 P-OZET]
  ozet_start_high_ok = list.ozet_high_ok;
  share_col = false;   // [3.7 P-YEREL]
  for (const UiReplayEntry& e : list.entries) share_col = share_col || e.share != UiShareState::None;
  f.vdlg = f.exporting ? nullptr : video_entry(list);
  if (f.exporting) b.video_path.clear();
  if (f.exporting || f.analysing) b.ozet_target.clear();   // [3.7 P-OZET]
  f.sdlg = !b.ozet_target.empty();
  f.broken = f.exporting ? nullptr : broken_entry(list);
  char info[160];
  if (list.recording_on) std::snprintf(info, sizeof info, c.T("Son %d oyun otomatik saklanır", "The last %d games are kept automatically"), std::max(1, list.keep_auto));
  else std::snprintf(info, sizeof info, "%s", c.T("Oyun kaydı kapalı · Ayarlar'dan açılır", "Game recording is off · turn it on in Settings"));
  f.info = info;
  if (!b.entered) {
    for (size_t i = 0; i < list.entries.size(); ++i)
      if (!list.focus_path.empty() && list.entries[i].path == list.focus_path) f.focus_row = i;
  }
  return f;
}
// the back pill: closes what is open over the rows, else leaves the board
void board_back_pill(const UiReplayList& list, const BoardFrame& f, std::vector<ReplayAction>& out) {
  if (f.analysing) {   // [3.7 P-ANALIZ] while it runs the board is left (the job goes on in the background); afterwards = Tamam
    emit(out, list.analysis.state == UiAnalysisState::Running ? ReplayActionKind::Back : ReplayActionKind::AnalyseClose);
    return;
  }
  if (f.sdlg) summary_dialog_close();   // [3.7 P-OZET]
  else if (f.vdlg) video_dialog_close();
  else if (f.broken) broken_card_close();
  else if (!f.exporting) emit(out, ReplayActionKind::Back);
  else emit(out, list.export_job.state == UiExportState::Running ? ReplayActionKind::ExportCancel : ReplayActionKind::ExportClose);
}
// the end of the frame: B / Esc
void board_end(const Ctx& c, const UiReplayList& list, const BoardFrame& f, std::vector<ReplayAction>& out) {
  BoardState& b = bs();
  b.entered = true;
  if (c.modal || !back_pressed()) return;
  if (f.analysing) {   // [3.7 P-ANALIZ] B while it runs leaves the board (the job goes on: İptal stops it), afterwards = Tamam
    emit(out, list.analysis.state == UiAnalysisState::Running ? ReplayActionKind::Back : ReplayActionKind::AnalyseClose);
  } else if (f.sdlg) {   // [3.7 P-OZET] B = İptal
    summary_dialog_close();
  } else if (f.srv_tab) {   // [B5-2] B closes the tab's card / cancels the download, else leaves the board
    if (!server_back(list.server, out)) emit(out, ReplayActionKind::Back);
  } else if (f.exporting) {   // [h265] B = İptal while it runs, Tamam afterwards
    emit(out, list.export_job.state == UiExportState::Running ? ReplayActionKind::ExportCancel : ReplayActionKind::ExportClose);
  } else if (f.vdlg) {   // [3.5 VIDEO-CERCEVE] B = İptal
    video_dialog_close();
  } else if (f.broken) {   // [REPLAY-IDX] B = Kalsın
    broken_card_close();
  } else if (!b.confirm_path.empty()) {
    b.refocus_path = b.confirm_path;
    b.confirm_path.clear();
    b.want_focus_next = true;
  } else {
    emit(out, ReplayActionKind::Back);
  }
}

}  // namespace

void reset_state() { bs() = BoardState(); }

// [3.7 P-ANALIZ] the «Analiz» card (texts: docs/v37/P-ANALIZ.md, ruling 426). Running: the replay, a
// progress bar, "%d%%  ·  Tur x / y", what happens, İptal (B / the back pill leave the board: the job goes on). Done: how many moments
// and how many starred, «Oynat» (the replay with its complete list), Tamam. Failed: a fixed text (the job's own message goes to the
// log), Tamam.
void analysis_card(Ctx& c, const Rect& area, const UiReplayAnalysis& x, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const float w = std::min(area.w() - 40.0f, 760.0f);
  const float cx = area.cx();
  const float k = c.f.mob == Mob::PhoneL ? 0.6f : 1.0f;   // a phone's landscape frame is 360 pt high (as the export card)
  float y = area.y0 + (k < 1.0f ? 6.0f : std::max(30.0f, area.h() * 0.12f));
  if (screens::mobile_layout(c)) {   // the phone layouts have no board panel under the rows: the card brings its own
    const Rect bg{area.x0, area.y0, area.x1, std::min(area.y1, area.y0 + 420.0f)};
    p.rect_filled(bg, 18, col::kRow);
    p.rect_stroke(bg, 18, 2, col::kPanelBorder);
  }
  const char* head = x.state == UiAnalysisState::Running ? c.T("Analiz ediliyor", "Analysing")
                     : x.state == UiAnalysisState::Done  ? c.T("Analiz bitti", "Analysis done")
                                                         : c.T("Analiz yapılamadı", "The analysis failed");
  float head_fs = k < 1.0f ? 24.0f : 32.0f;
  {
    const float hw = p.measure(Face::Display, head_fs, head).x;
    if (hw > w) head_fs = std::max(18.0f, head_fs * w / hw - 0.5f);
  }
  p.text(ImVec2(cx, y + 20), Align::CenterCenter, Face::Display, head_fs, x.state == UiAnalysisState::Failed ? col::kErrorText : col::kText, head);
  if (!state().prewarm) {   // ui_host check: what the card says (this screen runs no bahis_update, which clears the list)
    state().bahis_texts.clear();
    BLT2_TEST_TEXT(head);
  }
  y += 52 * k;
  if (p.measure(Face::Bold, 17, x.title).x > w) {   // a title wider than the card (a phone in portrait) takes two lines
    const float th = p.block_height(x.title, Face::Bold, 17, w);
    p.text_block(ImVec2(cx, y - 11), x.title, Face::Bold, 17, col::kSoft, w, true);
    y += std::max(0.0f, th - 22.0f);
  } else {
    p.text(ImVec2(cx, y), Align::CenterCenter, Face::Bold, 17, col::kSoft, p.fit(x.title, Face::Bold, 17, w));
  }
  y += 44 * k;
  if (x.state != UiAnalysisState::Failed) {
    const Rect track = Rect::xywh(cx - w / 2, y, w, 18);
    p.rect_filled(track, 9, col::kRow);
    p.rect_stroke(track, 9, 2, col::kPanelBorder);
    const float f = x.state == UiAnalysisState::Done ? 1.0f : std::min(1.0f, std::max(0.0f, x.fraction));
    if (f > 0.01f) p.rect_filled(Rect::xywh(track.x0, track.y0, std::max(18.0f, track.w() * f), track.h()), 9,
                                 x.state == UiAnalysisState::Done ? col::kGreen : col::kYellow);
    y += 40 * k;
  }
  char b[200];
  const float bw = 220, bh = 56;
  if (x.state == UiAnalysisState::Running) {
    const int pct = int(std::min(1.0f, std::max(0.0f, x.fraction)) * 100.0f);
    if (x.round > 0 && x.rounds > 0) std::snprintf(b, sizeof b, c.T("%d%%  ·  Tur %d / %d", "%d%%  ·  Round %d of %d"), pct, x.round, std::max(x.round, x.rounds));
    else if (x.round > 0) std::snprintf(b, sizeof b, c.T("%d%%  ·  Tur %d", "%d%%  ·  Round %d"), pct, x.round);
    else std::snprintf(b, sizeof b, "%d%%", pct);
    p.text(ImVec2(cx, y), Align::CenterCenter, Face::Black, 19, col::kText, b);
    if (!state().prewarm) BLT2_TEST_TEXT(b);
    y += 34 * k;
    p.text_block(ImVec2(cx, y), c.T("Tekrar arka planda en hızlı şekilde baştan sona oynatılıyor. Bu arada uygulamayı kullanabilirsin.",
                                    "The replay is played from start to end in the background, as fast as it goes. You can use the app meanwhile."),
                 Face::Bold, 16, col::kMuted, w, true);
    y += 70 * k;
    if (button(c, Rect::xywh(cx - bw / 2, y, bw, bh), "rp_ana_cancel", Btn::Danger, Icon::Close, c.T("İptal", "Cancel"), 20, true).clicked)
      emit(out, ReplayActionKind::AnalyseCancel);
    return;
  }
  if (x.state == UiAnalysisState::Done) {
    std::snprintf(b, sizeof b, c.T("%d öne çıkan an  ·  %d yıldızlı", "%d highlights  ·  %d starred"), x.moments, x.stars);
    const float tw = p.measure(Face::Black, 19, b).x;
    p.text(ImVec2(cx + 14, y), Align::CenterCenter, Face::Black, 19, col::kText, b);
    star_icon(p, ImVec2(cx - tw / 2 - 6, y), 11, col::kYellow);
    if (!state().prewarm) BLT2_TEST_TEXT(b);
    y += 34 * k;
    p.text_block(ImVec2(cx, y), c.T("Yıldız: birden çok kişinin aynı anda konuştuğu anlar. Oynat'a basınca listenin tamamı açılır.",
                                    "Star: moments when more than one player talked at once. Press Play to open the whole list."),
                 Face::Bold, 16, col::kMuted, w, true);
    y += 70 * k;
    const float gap = 14, dw = std::min(bw, (w - gap) / 2);   // a phone in portrait is narrower than two full buttons
    const Rect r_play = Rect::xywh(cx - dw - gap / 2, y, dw, bh), r_ok = Rect::xywh(cx + gap / 2, y, dw, bh);
    if (button(c, r_play, "rp_ana_play", Btn::Yellow, Icon::Play, c.T("Oynat", "Play"), 20, true).clicked) {
      emit(out, ReplayActionKind::AnalyseClose);
      if (x.server) emit(out, ReplayActionKind::ServerOpen, x.path);
      else emit(out, ReplayActionKind::Play, x.path);
    }
    if (button(c, r_ok, "rp_ana_close", Btn::Nav, std::nullopt, c.T("Tamam", "OK"), 20).clicked) emit(out, ReplayActionKind::AnalyseClose);
    return;
  }
  const char* failed = c.T("Tekrar analiz edilemedi. Ayrıntı günlükte.", "The replay could not be analysed. Details are in the log.");
  if (!state().prewarm) BLT2_TEST_TEXT(failed);
  p.text_block(ImVec2(cx, y), failed, Face::Bold, 16, col::kErrorText, w, true);
  y += 80 * k;
  if (button(c, Rect::xywh(cx - bw / 2, y, bw, bh), "rp_ana_close", Btn::Yellow, std::nullopt, c.T("Tamam", "OK"), 20, true).clicked)
    emit(out, ReplayActionKind::AnalyseClose);
}


// ─────────────────────────── [MUI-1] Tekrarlar on the mobile layouts (one card per replay) ───────────────────────────
static void draw_replays_mobile(Ctx& c, const UiReplayList& list, std::vector<ReplayAction>& out) {
  const Painter& p = c.p;
  const BoardFrame f = board_begin(c, list);
  screens::Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Tekrarlar", "Replays");
  const screens::MobileChrome ch = screens::mobile_chrome(c, t);
  if (ch.back) board_back_pill(list, f, out);
  Rect body = ch.body;
  const float W = body.w() - 12;
  const UiSrvReplays& srv = list.server;   // [B5-2] the "Sunucu" tab
  float top = body.y0;
  if (srv.available) {   // [B5-2] the two pills over everything
    draw_server_tabs(c, srv, Rect::xywh(body.x0, top, std::min(body.w(), 420.0f), 64.0f), out);   // >= 48 dp after the layout scale: the touch target rule
    top += 74.0f;
  }
  const std::string hn = f.srv_tab && !f.analysing ? server_hidden_note(c, srv) : std::string();   // [3.7 P-CILA2 H-428] the same place on the Sunucu tab
  const float ih = f.srv_tab ? (hn.empty() ? 0.0f : p.block_height(hn, Face::Bold, 14.5f, W - 26, 19)) : p.block_height(f.info, Face::Bold, 14.5f, W - 26, 19);
  if (!f.srv_tab) {
    paint_icon(p, ImVec2(body.x0 + 10, top + 9), list.recording_on ? Icon::Info : Icon::Shield, 16, list.recording_on ? col::kSoft : col::kRedText);
    p.text_block(ImVec2(body.x0 + 26, top), f.info, Face::Bold, 14.5f, list.recording_on ? col::kSoft : col::kRedText, W - 26, false, 19);
  } else if (!hn.empty()) {
    paint_icon(p, ImVec2(body.x0 + 10, top + 9), Icon::Info, 16, col::kSoft);
    p.text_block(ImVec2(body.x0 + 26, top), hn, Face::Bold, 14.5f, col::kSoft, W - 26, false, 19);
  }
  const Rect area{body.x0, top + ih + (f.srv_tab && hn.empty() ? 0.0f : 10.0f), body.x1, body.y1};
  if (f.analysing) {   // [3.7 P-ANALIZ]
    analysis_card(c, area, list.analysis, out);
  } else if (f.sdlg && !f.exporting) {   // [3.7 P-OZET] over the whole screen, as the replay's own video windows (every control 48 dp)
    c.p.rect_filled(c.full(), 0, rgba(5, 8, 24, 170));
    summary_dialog(c, Rect{8.0f, 8.0f, c.f.w - 8.0f, c.f.h - 8.0f}, out);
  } else if (f.srv_tab) {
    if (!draw_server_cards(c, srv, area, out)) draw_server_rows_mobile(c, srv, area, out);
  } else if (f.exporting) {
    export_card(c, area, list.export_job, out);
  } else if (f.vdlg) {   // [3.7 P-TELEFON] over the whole screen, as «Maç özeti»
    c.p.rect_filled(c.full(), 0, rgba(5, 8, 24, 170));
    video_dialog(c, Rect{8.0f, 8.0f, c.f.w - 8.0f, c.f.h - 8.0f}, *f.vdlg, out);
  } else if (f.broken) {   // [REPLAY-IDX]
    broken_card(c, area, *f.broken, out);
  } else if (list.entries.empty()) {
    empty_state(c, area, list);
  } else {
    std::vector<screens::MRow> rows;
    for (size_t i = 0; i < list.entries.size(); ++i) {
      const UiReplayEntry& e = list.entries[i];
      screens::MRow r;
      r.h = 12 + 24 + 22 + 22 + 10 + 48 + 12;
      // [3.7 P-ANALIZ] «Analiz» takes a line of its own over the buttons (the phone's row is full); a multiplayer, compatible replay only
      // [3.7 P-OZET] «Maç özeti» takes the same line once the replay is analysed (and has moments)
      const bool ana_line = list.can_analyse && e.room_kind != "single" && e.compat == UiReplayCompat::Ok && list.can_play &&
                            ((!e.analysed && !e.ozet_auto) || e.ozet > 0);
      // [3.7 P-TELEFON] "Videoya çevir" stands on that line too, beside it or alone
      const bool vid_line = list.can_export && list.can_play && e.compat == UiReplayCompat::Ok && c.in.platform.can_export_video;
      if (ana_line || vid_line) r.h += 48 + 8;
      r.gap_after = 10;
      const bool focus_this = i == f.focus_row && bs().refocus_play_path.empty();   // [REPLAY-IDX] after "Kalsın": that row's Oynat
      r.draw = [&list, &out, &e, i, focus_this](Ctx& cc, const Rect& rc) {
        const Painter& pp = cc.p;
        const ReplayRowView v = row_view(cc, e, int(i), focus_this, list.can_play, list.can_export);
        pp.rect_filled(rc, 18, v.confirm ? rgb(52, 26, 44) : col::kRow);
        pp.rect_stroke(rc, 18, 2, v.confirm ? col::kErrorBorder : col::kPanelBorder);
        const auto dim = [&](ImU32 x) { return v.compatible ? x : fade(x, 0.75f); };
        const float cw = pp.measure(Face::Bold, 13.5f, v.chip).x + 20 + 18;
        chip(cc, ImVec2(rc.x1 - 14 - cw / 2, rc.y0 + 24), v.chip, v.chip_fg, v.chip_bg, v.chip_icon);
        pp.text(ImVec2(rc.x0 + 16, rc.y0 + 24), Align::LeftCenter, Face::Black, 17, dim(col::kText), pp.fit(v.when, Face::Black, 17, rc.w() - 32 - cw - 8));
        std::string meta = v.name + "  \xC2\xB7  " + v.kind;
        if (v.has_dur) meta += "  \xC2\xB7  " + v.dur;
        if (!v.rounds.empty()) meta += "  \xC2\xB7  " + v.rounds;
        pp.text(ImVec2(rc.x0 + 16, rc.y0 + 50), Align::LeftCenter, Face::Bold, 14, col::kMuted, pp.fit(meta, Face::Bold, 14, rc.w() - 32));
        const float py = rc.y0 + 74;
        float bx = player_dots(pp, rc.x0 + 16, py, v.slots) + 6;
        for (const RowBadge& bd : v.badges) bx += badge(pp, ImVec2(bx, py), bd.text, bd.fg, bd.bg, bd.stars) + 6;
        pp.text(ImVec2(bx, py), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, pp.fit(v.names, Face::Bold, 13.5f, rc.x1 - 14 - bx));
        const float by = rc.y1 - 12 - 48;
        if (v.confirm) {
          const float bw = (rc.w() - 28 - 10) / 2 * 0.62f;
          pp.text(ImVec2(rc.x0 + 16, by + 24), Align::LeftCenter, Face::Black, 16, col::kErrorText, v.ask);
          const Rect r_cancel = Rect::xywh(rc.x1 - 14 - bw, by, bw, 48), r_del = Rect::xywh(r_cancel.x0 - 10 - bw, by, bw, 48);
          if (button(cc, r_del, v.id_yes, Btn::Danger, std::nullopt, v.del, 17).clicked) row_delete(out, e);
          if (button(cc, r_cancel, v.id_no, Btn::Nav, std::nullopt, v.no, 17, v.focus_cancel).clicked) row_keep_it(e);
          row_end(v);
          return;
        }
        const float x0 = rc.x0 + 14, x1 = rc.x1 - 14;
        const float g = 8;
        const float lw = std::min((x1 - x0 - g) / 2, 200.0f);
        if (v.video && v.playable && button(cc, Rect::xywh(v.ana ? x0 + lw + g : x0, by - 48 - 8, v.ana ? lw : std::min(x1 - x0, 200.0f), 48), v.id_video, v.video_kind,
                                            std::nullopt, v.video_long, 16, v.video_focus).clicked)
          row_video(e, v);
        if (v.ana && button(cc, Rect::xywh(x0, by - 48 - 8, v.video ? lw : std::min(x1 - x0, 200.0f), 48), v.id_ana, Btn::Nav, std::nullopt, v.ana_label, 16).clicked) {
          if (v.ozet) summary_dialog_open(e.path, false, row_what(cc, e), e.ozet, e.ozet_stars, e.ozet_ms);   // [3.7 P-OZET]
          else emit(out, ReplayActionKind::Analyse, e.path, 0);   // [3.7 P-ANALIZ]
        }
        const float vid_w = v.share ? 96.0f + g : 0.0f;   // [3.7 P-YEREL] "Gönder" ([3.7 P-TELEFON] "Videoya çevir" is on the line above)
        // [3.6 J-CILA-UI] "Kalıcıdan çıkar" and "Delete" were cut at 124 / 72 points on a phone: the two buttons take what their labels
        // need while "Oynat" keeps at least 96 points (else the old widths)
        float del_w = 72, keep_w = 124;
        {
          const float kw = std::max(124.0f, pp.measure(heavy_face(14.5f), 14.5f, v.keep).x + (v.keep_icon ? 14.5f * 0.9f + 10 : 0.0f) + 24);
          const float dw = std::max(72.0f, pp.measure(heavy_face(16), 16, v.del).x + 24);
          if (x1 - x0 - dw - kw - 2 * g - vid_w >= 96.0f) del_w = dw, keep_w = kw;
          if (!v.keep_shown) keep_w = -g, del_w = dw;   // [3.7 P-ANLAR] no such button: Oynat takes its place
        }
        if (button(cc, Rect::xywh(x0, by, x1 - x0 - del_w - keep_w - 2 * g - vid_w, 48), v.id_play, v.play_kind, Icon::Play, v.play, 18, v.play_focus).clicked)
          row_play(out, e, v);
        if (v.keep_shown && button(cc, Rect::xywh(x1 - del_w - g - keep_w - vid_w, by, keep_w, 48), v.id_keep, Btn::Nav, v.keep_icon, v.keep, 14.5f, v.keep_focus).clicked)
          row_keep(out, e);
        if (v.share && button(cc, Rect::xywh(x1 - del_w - g - 96.0f, by, 96.0f, 48), v.id_share, v.share_ok ? Btn::Nav : Btn::Off, std::nullopt,
                              v.share_short, 14.5f).clicked && v.share_ok)
          emit(out, ReplayActionKind::Share, e.path);
        if (button(cc, Rect::xywh(x1 - del_w, by, del_w, 48), v.id_del, Btn::Danger, std::nullopt, v.del, 16, v.del_focus).clicked) row_ask_delete(e);
        row_end(v);
      };
      rows.push_back(r);
    }
    screens::mobile_rows(c, area, "m_replays", rows);
  }
  board_end(c, list, f, out);
}

void draw_replays(Ctx& c, const UiReplayList& list, std::vector<ReplayAction>& out) {
  if (screens::mobile_layout(c)) {   // [MUI-1]
    draw_replays_mobile(c, list, out);
    return;
  }
  const Painter& p = c.p;
  const BoardFrame f = board_begin(c, list);
  screens::Title t;
  t.back = c.in.back_to == AppState::Home ? c.T("Ana menü", "Main menu") : c.T("Geri", "Back");   // [v22-replay wire] from the room
  t.icon = screens::TitleIcon{Icon::Play, rgb(255, 160, 64), rgb(229, 72, 77)};
  t.title = c.T("Tekrarlar", "Replays");
  // [CILA2-UI] W1-H-SUBTITLE: at 960 points this long subtitle runs over the background's bright moon (kSoft on near-white, about
  // 1.1:1); the board draws it itself in a thin ink ring with a drop (the title has the drop). chrome() gets a blank one, which keeps its layout.
  const std::string sub = f.srv_tab   // [B5-2]
                              ? std::string(c.T("Sunucuda saklanan internet oyunları. Birini seç, indirilip oynatılır.",
                                                "Internet games kept on the server. Pick one: it is downloaded and played."))
                              : std::string(c.T("Son oyunların kendiliğinden saklanır. Kaydet'e bastığın tekrar kalıcı olur.",
                                                "Your last games are kept by themselves. A replay you Keep stays for good."));
  t.sub = " ";
  const screens::Chrome ch = screens::chrome(c, t, true, true);
  {
    const float sx = ch.back_rect.x1 + 16 + 52 + 16 + 1;   // chrome(): the back pill, a gap, the icon tile, a gap (+1 as chrome draws it)
    const float sy = ch.back_rect.cy() + 20;
    const std::string s = p.fit(sub, Face::Bold, 16, content_rect(c).x1 - (sx - 1) - 10);
    for (const ImVec2 d : {ImVec2(-1, 0), ImVec2(1, 0), ImVec2(0, -1), ImVec2(0, 1), ImVec2(0, 2)}) {   // a thin ink ring and the drop
      p.text(ImVec2(sx + d.x, sy + d.y), Align::LeftCenter, Face::Bold, 16, col::kInk, s);
    }
    p.text(ImVec2(sx, sy), Align::LeftCenter, Face::Bold, 16, col::kSoft, s);
  }
  if (ch.back) board_back_pill(list, f, out);
  const Rect body = ch.body;
  const Rect pr{body.x0, body.y0, body.x1, body.y1 - 8};
  panel(c, pr);
  const Rect inner = pr.shrink2(20, 18);
  const UiSrvReplays& srv = list.server;   // [B5-2] the "Sunucu" tab (srv.available only with the spectator switch on)
  const bool srv_tab = f.srv_tab;
  const Rect tr = p.text(ImVec2(inner.x0, inner.y0 + 20), Align::LeftCenter, Face::Display, 26, col::kText,
                         srv_tab ? c.T("Sunucudaki oyunlar", "Games on the server") : c.T("Kayıtlı oyunlar", "Recorded games"));
  if (srv_tab ? !srv.entries.empty() : !list.entries.empty()) {
    p.text(ImVec2(tr.x1 + 10, inner.y0 + 20), Align::LeftCenter, Face::Display, 26, col::kSoft,
           std::to_string(srv_tab ? srv.entries.size() : list.entries.size()));
  }
  if (srv.available) draw_server_tabs(c, srv, Rect::xywh(inner.x1 - 330.0f, inner.y0 + 2, 330.0f, 40.0f), out);
  if (!srv_tab) {
    const float tabs_w = srv.available ? 346.0f : 0.0f;   // [B5-2] the pills take the right end
    const float maxw = srv.available ? std::max(120.0f, inner.w() - (tr.x1 - inner.x0) - 80.0f - tabs_w) : inner.w() * 0.5f;
    const std::string s = p.fit(f.info, Face::Bold, 15, maxw - 26);
    const float w = p.measure(Face::Bold, 15, s).x;
    paint_icon(p, ImVec2(inner.x1 - tabs_w - w - 14, inner.y0 + 20), list.recording_on ? Icon::Info : Icon::Shield, 16,
               list.recording_on ? col::kSoft : col::kRedText);
    p.text(ImVec2(inner.x1 - tabs_w, inner.y0 + 20), Align::RightCenter, Face::Bold, 15, list.recording_on ? col::kSoft : col::kRedText, s);
  }
  // [3.7 P-CILA2 H-428] the Sunucu tab's "N games of another version are not shown": beside the title where it fits whole (as the device
  // tab's line), else a line over the rows
  const std::string hn = srv_tab && !f.analysing ? server_hidden_note(c, srv) : std::string();
  float hn_line = 0.0f;
  if (!hn.empty()) {
    const float tabs_w = 346.0f;
    const float maxw = std::max(120.0f, inner.w() - (tr.x1 - inner.x0) - 80.0f - tabs_w);
    const float w = p.measure(Face::Bold, 15, hn).x;
    if (w <= maxw - 26) {
      paint_icon(p, ImVec2(inner.x1 - tabs_w - w - 14, inner.y0 + 20), Icon::Info, 16, col::kSoft);
      p.text(ImVec2(inner.x1 - tabs_w, inner.y0 + 20), Align::RightCenter, Face::Bold, 15, col::kSoft, hn);
    } else {
      hn_line = 28.0f;
      paint_icon(p, ImVec2(inner.x0 + 8, inner.y0 + 64), Icon::Info, 16, col::kSoft);
      p.text(ImVec2(inner.x0 + 24, inner.y0 + 64), Align::LeftCenter, Face::Bold, 15, col::kSoft, p.fit(hn, Face::Bold, 15, inner.w() - 30));
    }
  }
  const float list_top = inner.y0 + 50;
  if (f.analysing) {   // [3.7 P-ANALIZ]
    analysis_card(c, Rect{inner.x0, list_top, inner.x1, inner.y1}, list.analysis, out);
  } else if (f.sdlg) {   // [3.7 P-OZET]
    summary_dialog(c, Rect{inner.x0, list_top, inner.x1, inner.y1}, out);
  } else if (srv_tab) {   // [B5-2]
    const Rect area{inner.x0, list_top, inner.x1, inner.y1};
    if (!draw_server_cards(c, srv, area, out)) draw_server_rows_desktop(c, srv, Rect{area.x0, area.y0 + 4 + hn_line, area.x1, area.y1}, out);
  } else if (f.exporting) {   // [h265]
    export_card(c, Rect{inner.x0, list_top, inner.x1, inner.y1}, list.export_job, out);
  } else if (f.vdlg) {   // [3.5 VIDEO-CERCEVE]
    video_dialog(c, Rect{inner.x0, list_top, inner.x1, inner.y1}, *f.vdlg, out);
  } else if (f.broken) {   // [REPLAY-IDX]
    broken_card(c, Rect{inner.x0, list_top, inner.x1, inner.y1}, *f.broken, out);
  } else if (list.entries.empty()) {
    empty_state(c, Rect{inner.x0, list_top, inner.x1, inner.y1}, list);
  } else {
    // column heads
    const float gap = 10;
    const Rect area{inner.x0, list_top + 26, inner.x1, inner.y1};
    // [T-CILA3 KI-10] the row height follows the layout (tall: two lines); the scroll bar's 14 points can make a list tall
    float row_h = cols_for(c, list.can_export, area.w()).tall ? kTallRowH : kRowH;
    float total = float(list.entries.size()) * (row_h + gap);
    const bool scrolled = total > area.h() + 1;
    const Cols k = cols_for(c, list.can_export, area.w() - (scrolled ? 14.0f : 0.0f));   // [W5-CILAUI] H1: the row's own width
    if (k.tall && row_h != kTallRowH) {
      row_h = kTallRowH;
      total = float(list.entries.size()) * (row_h + gap);
    }
    const float hy = list_top + 10;
    const auto head = [&](float x, const char* s) { p.text(ImVec2(x, hy), Align::LeftCenter, Face::Black, 13, col::kFaint, s); };
    head(inner.x0 + 20, c.T("Tarih", "Date"));
    head(inner.x0 + 20 + k.date, c.T("Oda ve oyuncular", "Room and players"));
    {
      const float x_dur = k.tall ? area.x1 - (scrolled ? 14.0f : 0.0f) - 14 - k.chips - k.dur   // [T-CILA3 KI-10]
                                 : area.x1 - (scrolled ? 14.0f : 0.0f) - 14 - k.del - k.gap - k.keep - k.gap - k.play - 16 - k.chips - k.dur -
                                       (k.vid > 0 ? k.vid + k.gap : 0.0f) - (k.shr > 0 ? k.shr + k.gap : 0.0f) - (k.ana > 0 ? k.ana + k.gap : 0.0f);
      head(x_dur, c.T("Süre", "Length"));
    }
    screens::scroll_area(c, area, "replay_rows", total, [&](Ctx& cc) {
      for (size_t i = 0; i < list.entries.size(); ++i) {
        const Rect rr = Rect::xywh(area.x0, area.y0 + float(i) * (row_h + gap), area.w() - (scrolled ? 14.0f : 0.0f), row_h);
        const bool want = state().want_default_focus;
        // [REPLAY-IDX] after "Kalsın" the focus goes back to that row's Oynat, not to the entry row
        row(cc, rr, list.entries[i], int(i), i == f.focus_row && bs().refocus_play_path.empty(), list.can_play, list.can_export, out);
        // the default focus was taken by this row (entry, or after the confirm): bring it into view
        if (want && !state().want_default_focus && scrolled && ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_ChildWindow) {
          ImGui::SetScrollHereY(0.5f);
        }
      }
    });
  }
  board_end(c, list, f, out);
}

}  // namespace blt2::ui::replay
