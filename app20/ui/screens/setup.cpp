// app20/ui/screens/setup.cpp -- [v3-pub] "Kurulum", the first run of a v3 build (PLAN 8.1 rulings 48 and 57; ACIK_ISLER
// V3-PUB). [E-FREEBIOS] ruling 283: one row (the game file) with its state, the chosen path and what is wrong; a short
// guide (the game from the player's own card, never a download; no BIOS needed); "Devam" once the file is right.
//   desktop  "Dosya seç" per row (UiActionKind::SetupPick: the host's file dialog) and a drop anywhere on the window;
//   Switch   the fixed SD paths, "Tekrar kontrol et" (SetupRecheck) and "Devam", pad first.
//   Android  "Dosya seç" opens the system's document picker (android/, AND-7); the guide adds that deleting the app deletes the save.
// Wide windows: the rows on the left, the guide on the right; narrow ones: one scrolling column.
//
// TURKISH TEXT: every Turkish string in this file is NEW (a proposal for the owner, listed in docs/V3_PUB_SETUP.md; the
// v3 app polish changes in docs/V3_APP_POLISH.md). Texts marked [E-FREEBIOS] are PROPOSALS of docs/v36/E-FREEBIOS.md.
#include <array>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

struct RowInfo {
  const char* title;
  const char* what;
};

// the rows of UiSetup::files ([E-FREEBIOS] the game file only)
constexpr int kRows = int(std::tuple_size<decltype(UiSetup::files)>::value);

RowInfo row_info(const Ctx& c, int) {
  // [v3 app polish] the region and the game code only, never the game's name (PLAN 8.1 ruling 57's risk list: no
  // Nintendo or Konami names in the public build). The game code tells the card; the SHA-1 checks (app/setup.cpp)
  // are unchanged. Polish 1 had the name here.
  return {c.T("Oyun dosyası (ROM)", "Game file (ROM)"),
          c.T("Avrupa sürümü \xC2\xB7 oyun kodu YB2P", "European version \xC2\xB7 game code YB2P")};
}

// A path cut at the FRONT ("…/DS/bios/bios9.bin"): the file name is what tells the rows apart. Whole UTF-8 characters.
std::string fit_tail(const Painter& p, const std::string& s, Face f, float size, float max_w) {
  if (p.measure(f, size, s).x <= max_w) return s;
  const std::string ell = "\xE2\x80\xA6";
  size_t lo = 0, hi = s.size();   // binary search on the cut position (character starts only)
  auto start_at = [&](size_t i) {
    while (i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) ++i;
    return i;
  };
  while (lo < hi) {
    const size_t mid = start_at((lo + hi) / 2);
    if (mid >= hi) break;
    if (p.measure(f, size, ell + s.substr(mid)).x <= max_w) hi = mid;
    else lo = mid + 1;
  }
  const size_t cut = start_at(hi);
  return cut >= s.size() ? ell : ell + s.substr(cut);
}

// [3.5 PS4-KURULUMYOL] The PS4 has no SD card: its fixed places are FTP-copied files in /data/octoblast/ (the row paths come
// from the host's display_path). app/ gives a missing fixed-path row the Switch's sentence; the PS4 board says its own here, in ui/.
UiText ps4_missing() {
  return UiText("Dosya yok: PS4'te bu adla bu yolda olmalı.", "Not there: it must be on the PS4 under this name and path.");
}
UiText row_problem(const Ctx& c, const UiSetup& s, const UiSetupFile& f) {
  if (is_ps4(c.in.platform) && s.fixed_paths && f.state == SetupFileState::Missing && !f.problem.empty()) return ps4_missing();
  return f.problem;
}
// the line under the title: where the file goes
const char* fixed_sub(const Ctx& c) {
  if (is_ps4(c.in.platform))   // [3.5 PS4-KURULUMYOL]
    return c.T("Oyunu açmak için kendi oyun dosyanı FTP ile PS4'e kopyala.", "Copy your own game file to the PS4 over FTP to start the game.");
  return c.T("Oyunu açmak için kendi oyun dosyanı SD karta koy.", "Put your own game file on the SD card to start the game.");
}

// [3.6 I-EKRAN] The board's content, shared by the desktop board (draw_setup) and the phone / tablet-portrait one
// (draw_setup_mobile): the line under the title, the row (title, what, where, the problem, the chip, "Dosya seç"),
// the note, the drop line, the guide's paragraphs (guide()) and the foot (Devam, Tekrar kontrol et, why). The layouts
// only place and size them. A row or a paragraph added here shows on both.
struct SetupRowView {
  const char* title = "";
  const char* what = "";
  bool none = true;            // no path yet: "Henüz seçilmedi"
  std::string where;
  std::string problem;         // red, wrapped
  SetupFileState state = SetupFileState::Missing;
  ImU32 dcol = 0;              // the state disc
  const char* word = "";       // the chip: Hazır / Hatalı / Eksik
  ImU32 fg = 0, bg = 0;
  char number[4] = {};         // the disc's number when not Ok / Wrong
  char pick_id[16] = {};       // setup_pick<i>
  Btn pick_kind = Btn::Yellow;
  bool focus = false;          // the board's default item
};
struct SetupView {
  std::string sub;
  bool pick = false;           // "Dosya seç" per row
  int first_bad = -1;
  std::array<SetupRowView, kRows> rows;
  std::string note;            // what the last pick or drop did
  bool note_bad = false;
  bool drop = false;           // the drop line (a window that takes dropped files)
  const char* drop_text = "";
  bool ready = false;
  bool go_focus = false;
  const char* go = "";
  const char* again = "";
  bool again_focus = false;
  const char* why = nullptr;   // under the foot until ready
};
SetupView setup_view(const Ctx& c) {
  const UiSetup& s = c.in.setup;
  SetupView v;
  v.sub = s.fixed_paths ? fixed_sub(c) : c.T("Oyunu açmak için kendi oyun dosyanı göster.", "Point to your own game file to start the game.");
  v.pick = s.can_pick && !s.fixed_paths;
  for (int i = 0; i < kRows; ++i) {
    if (s.files[size_t(i)].state != SetupFileState::Ok) {
      v.first_bad = i;
      break;
    }
  }
  for (int i = 0; i < kRows; ++i) {
    const UiSetupFile& f = s.files[size_t(i)];
    SetupRowView& r = v.rows[size_t(i)];
    const RowInfo info = row_info(c, i);
    r.title = info.title;
    r.what = info.what;
    r.none = f.path_display.empty();
    r.where = r.none ? std::string(c.T("Henüz seçilmedi", "Not chosen yet")) : f.path_display;
    if (!f.problem.empty()) r.problem = c.T(row_problem(c, s, f));
    r.state = f.state;
    const bool ok = f.state == SetupFileState::Ok, wrong = f.state == SetupFileState::Wrong;
    r.dcol = ok ? col::kGreen : wrong ? col::kRed : col::kYellow;
    r.word = ok ? c.T("Hazır", "Ready") : wrong ? c.T("Hatalı", "Wrong") : c.T("Eksik", "Missing");
    r.fg = ok ? col::kGreen : wrong ? col::kRedText : col::kYellow;
    r.bg = ok ? col::kChipGreenBg : wrong ? col::kChipRedBg : col::kChipYellowBg;
    std::snprintf(r.number, sizeof r.number, "%d", i + 1);
    std::snprintf(r.pick_id, sizeof r.pick_id, "setup_pick%d", i);
    r.pick_kind = ok ? Btn::Nav : Btn::Yellow;
    r.focus = v.pick && i == v.first_bad;
  }
  if (!s.note.empty()) v.note = c.T(s.note);
  v.note_bad = s.note_bad;
  v.drop = s.can_drop && !s.fixed_paths;
  v.drop_text = c.T("Oyun dosyasını buraya da sürükleyip bırakabilirsin.", "You can also drop the game file here.");
  v.ready = s.ready;
  v.go_focus = s.ready && (s.fixed_paths || !v.pick || v.first_bad < 0);
  v.go = c.T("Devam", "Continue");
  v.again = c.T("Tekrar kontrol et", "Check again");
  v.again_focus = (s.fixed_paths && !s.ready) || (!v.pick && !s.ready);   // the Switch / PS4: Tekrar kontrol et until ready
  if (!s.ready) v.why = c.T("Oyun dosyası doğru olunca \"Devam\" açılır.", "\"Continue\" opens once the game file is right.");
  return v;
}
// the actions
void setup_pick(Ctx& c, int i) { c.emit(UiActionKind::SetupPick, i); }
void setup_go(Ctx& c, const SetupView& v) {
  if (v.ready) c.emit(UiActionKind::SetupContinue);
}
void setup_again(Ctx& c) { c.emit(UiActionKind::SetupRecheck); }
// the state disc
void setup_disc(const Painter& p, const SetupRowView& r, ImVec2 dc, float rad, float check, float cross, float num) {
  p.circle_filled(dc, rad, with_alpha(r.dcol, 0.18f));
  p.circle_stroke(dc, rad, 2.5f, r.dcol);
  if (r.state == SetupFileState::Ok) paint_icon(p, dc, Icon::Check, check, r.dcol);
  else if (r.state == SetupFileState::Wrong) paint_icon(p, dc, Icon::Close, cross, r.dcol);
  else p.text(dc, Align::CenterCenter, Face::Black, num, r.dcol, r.number);
}

float row_height(const Ctx& c, const SetupRowView& r, float text_w) {
  float h = 92;
  if (!r.problem.empty()) h += c.p.block_height(r.problem, Face::Bold, 14, text_w, 19) + 6;
  return h;
}

// draw_row's text width for a row `w` wide (the problem text wraps at text_w + 90)
float row_text_w(const SetupView& v, float w) {
  const bool pick = v.pick;
  return w - 78 - kPad - (pick ? 150.0f + 16 : 0.0f) - 96;
}

// One row (desktop); returns its height.
float draw_row(Ctx& c, const SetupView& v, int i, const Rect& r) {
  const Painter& p = c.p;
  const SetupRowView& rv = v.rows[size_t(i)];
  const bool pick = v.pick;
  const float bw = pick ? 150.0f : 0.0f;
  const float tx = r.x0 + 78;
  const float text_w = row_text_w(v, r.w());
  const float h = row_height(c, rv, text_w + 90);
  const Rect pr = Rect::xywh(r.x0, r.y0, r.w(), h);
  panel(c, pr, 18);
  setup_disc(p, rv, ImVec2(pr.x0 + 40, pr.y0 + 46), 22, 22, 20, 20);
  // title, what it is, where it is
  p.text(ImVec2(tx, pr.y0 + 26), Align::LeftCenter, Face::Display, 22, col::kText, rv.title);
  p.text(ImVec2(tx, pr.y0 + 50), Align::LeftCenter, Face::Bold, 14.5f, col::kMuted, p.fit(rv.what, Face::Bold, 14.5f, text_w + 90));
  p.text(ImVec2(tx, pr.y0 + 73), Align::LeftCenter, rv.none ? Face::Bold : Face::Mono, 13.5f, rv.none ? col::kFaint : col::kSoft,
         rv.none ? rv.where : fit_tail(p, rv.where, Face::Mono, 13.5f, text_w + 90));
  if (!rv.problem.empty()) p.text_block(ImVec2(tx, pr.y0 + 88), rv.problem, Face::Bold, 14, col::kRedText, text_w + 90, false, 19);
  // the chip and the button
  const float chip_cx = pr.x1 - kPad - (pick ? bw + 16 : 0.0f) - 44;
  chip(c, ImVec2(chip_cx, pr.y0 + 46), rv.word, rv.fg, rv.bg, std::nullopt);
  if (pick && button(c, Rect::xywh(pr.x1 - kPad - bw, pr.y0 + 24, bw, 44), rv.pick_id, rv.pick_kind, Icon::Folder, c.T("Dosya seç", "Choose file"), 15.5f,
                     rv.focus).clicked)
    setup_pick(c, i);
  return h;
}

// The guide panel's text (desktop or Switch); `draw` false = measure only. Returns the height.
// [3.5 PS4-ARAYUZ] owner, 1 Dec 2026: the "firmware.bin gerekmez ..." bullet is gone on every platform (nobody needs to know it).
// [E-FREEBIOS] ruling 283: no BIOS to dump; the title and the bullets are about the game file (PROPOSAL texts).
float guide(Ctx& c, const UiSetup& s, ImVec2 tl, float w, bool draw) {
  const Painter& p = c.p;
  const float tw = w - 2 * kPad;
  float y = tl.y + kPad;
  const char* title = c.T("Oyunu kendi kartından çıkar", "Dump the game from your own card");
  if (draw) {
    paint_icon(p, ImVec2(tl.x + kPad + 12, y + 14), Icon::Info, 22, col::kAccent);
    p.text(ImVec2(tl.x + kPad + 32, y + 14), Align::LeftCenter, Face::Display, 21, col::kText, p.fit(title, Face::Display, 21, tw - 32));
  }
  y += 40;
  const char* paras_desktop[] = {
      c.T("Oyun dosyası kendi oyun kartından çıkarılmış olmalı; yalnızca Avrupa sürümü (YB2P) çalışır. Bu uygulama oyun dağıtmaz ve indirme yeri göstermez.",
          "The game file must come from your own game card; only the European version (YB2P) works. This app does not hand out the game or point to downloads."),
      c.T("BIOS dosyası gerekmez: uygulama kendi BIOS'uyla gelir.", "No BIOS file is needed: the app comes with its own BIOS."),
  };
  const char* para_switch = c.T("Dosyayı bilgisayarda SD karta, soldaki yola ve adla kopyala; sonra kartı Switch'e takıp \"Tekrar kontrol et\"e bas.",
                                "On a computer, copy the file to the SD card under the path and name on the left; then put the card back and press \"Check again\".");
  const char* para_drop = c.T("Dosyayı bu pencereye sürükleyebilirsin. Seçtiğin yer hatırlanır.",
                              "You can drag the file onto this window. The place you choose is remembered.");
  // [AND-7] the phone keeps the picked files and the save in the app's own folder: deleting the app deletes them too
  const char* para_android = c.T("Uygulamayı silmek kaydı da siler.", "Deleting the app also deletes your save.");
  std::vector<const char*> paras(std::begin(paras_desktop), std::end(paras_desktop));
  // [3.5 PS4-KURULUMYOL] the PS4: FTP into /data/octoblast/ (KURULUM_PS4.md step 3), not a card
  const char* para_ps4 = c.T("Dosyayı bilgisayardan FTP ile PS4'e, soldaki yola ve adla kopyala (klasör yoksa oluştur; büyük küçük harf önemli); sonra \"Tekrar kontrol et\"e bas.",
                             "From a computer, copy the file to the PS4 over FTP, to the path and name on the left (create the folder if it is missing; letter case matters); then press \"Check again\".");
  if (s.fixed_paths) paras.push_back(is_ps4(c.in.platform) ? para_ps4 : para_switch);
  else if (s.can_drop) paras.push_back(para_drop);
  if (c.in.platform.mobile()) paras.push_back(para_android);   // [IOS-OS] iOS keeps the files in the app's own folder as well
  for (const char* t : paras) {
    const float bh = p.block_height(t, Face::Bold, 15, tw - 18, 20);
    if (draw) {
      p.circle_filled(ImVec2(tl.x + kPad + 5, y + 10), 3.5f, col::kAccent);
      p.text_block(ImVec2(tl.x + kPad + 18, y), t, Face::Bold, 15, col::kMuted, tw - 18, false, 20);
    }
    y += bh + 12;
  }
  return y - tl.y + kPad - 12;
}

}  // namespace


// ──────────────────────────────── [MUI-1] Kurulum on the mobile layouts ────────────────────────────────
// Rows scroll (the game file, the note, the guide); "Devam" and "Tekrar kontrol et" stay at the bottom.
static void draw_setup_mobile(Ctx& c, const SetupView& v) {
  const Painter& p = c.p;
  const UiSetup& s = c.in.setup;
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Kurulum", "Setup");
  const MobileChrome ch = mobile_chrome(c, t, "back", false, !s.first_run);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const bool land = c.f.mob == Mob::PhoneL;   // landscape: the files on the left, the buttons in a column on the right
  const float list_w = land ? body.w() * 0.6f - 8 : body.w();
  const float W = list_w - 12;
  const bool pick = v.pick;
  // footer: Devam, Tekrar kontrol et, the reason line
  const float go_h = 60, again_h = 48;
  const float foot_h = land ? body.h() : go_h + 10 + again_h + (v.why == nullptr ? 0.0f : 30.0f) + 8;
  const Rect foot = land ? Rect{body.x0 + list_w + 16, body.y0, body.x1, body.y1} : Rect{body.x0, body.y1 - foot_h, body.x1, body.y1};
  std::vector<MRow> rows;
  {
    MRow r;
    r.h = p.block_height(v.sub, Face::Bold, 15, W, 20);
    r.gap_after = 12;
    r.draw = [&v, W](Ctx& cc, const Rect& rc) { cc.p.text_block(ImVec2(rc.x0 + 2, rc.y0), v.sub, Face::Bold, 15, col::kSoft, W - 4, false, 20); };
    rows.push_back(r);
  }
  for (int i = 0; i < kRows; ++i) {
    const SetupRowView& rv = v.rows[size_t(i)];
    const float ph = rv.problem.empty() ? 0.0f : p.block_height(rv.problem, Face::Bold, 14, W - 32, 19) + 6;
    MRow r;
    r.h = 16 + 40 + 24 + 22 + ph + (pick ? 8 + 52.0f : 0.0f) + 14;
    r.gap_after = 12;
    r.draw = [&rv, ph, pick, i](Ctx& cc, const Rect& rc) {
      const Painter& pp = cc.p;
      panel(cc, rc, 18);
      setup_disc(pp, rv, ImVec2(rc.x0 + 36, rc.y0 + 36), 20, 20, 18, 18);
      const float cw = pp.measure(Face::Bold, 13.5f, rv.word).x + 20;
      chip(cc, ImVec2(rc.x1 - 14 - cw / 2, rc.y0 + 36), rv.word, rv.fg, rv.bg, std::nullopt);
      const float tx = rc.x0 + 70;
      pp.text(ImVec2(tx, rc.y0 + 28), Align::LeftCenter, Face::Display, 18, col::kText, pp.fit(rv.title, Face::Display, 18, rc.x1 - 14 - cw - 8 - tx));
      pp.text(ImVec2(tx, rc.y0 + 50), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, pp.fit(rv.what, Face::Bold, 13.5f, rc.x1 - 14 - tx));
      pp.text(ImVec2(rc.x0 + 16, rc.y0 + 84), Align::LeftCenter, rv.none ? Face::Bold : Face::Mono, 13, rv.none ? col::kFaint : col::kSoft,
              rv.none ? rv.where : fit_tail(pp, rv.where, Face::Mono, 13, rc.w() - 32));
      float y = rc.y0 + 98;
      if (!rv.problem.empty()) {
        pp.text_block(ImVec2(rc.x0 + 16, y), rv.problem, Face::Bold, 14, col::kRedText, rc.w() - 32, false, 19);
        y += ph;
      }
      if (pick && button(cc, Rect::xywh(rc.x0 + 14, y + 8, rc.w() - 28, 48), rv.pick_id, rv.pick_kind, Icon::Folder, cc.T("Dosya seç", "Choose file"), 16,
                         rv.focus).clicked)
        setup_pick(cc, i);
    };
    rows.push_back(r);
  }
  if (!v.note.empty()) {
    MRow r;
    r.h = p.block_height(v.note, Face::Bold, 14.5f, W - 44, 19) + 14;
    r.gap_after = 12;
    const ImU32 nc = v.note_bad ? col::kRedText : col::kGreen;
    r.draw = [&v, nc, W](Ctx& cc, const Rect& rc) {
      cc.p.rect_filled(rc, 12, rgba(11, 16, 48, 220));
      cc.p.circle_filled(ImVec2(rc.x0 + 18, rc.y0 + 17), 4.5f, nc);
      cc.p.text_block(ImVec2(rc.x0 + 32, rc.y0 + 7), v.note, Face::Bold, 14.5f, nc, W - 44, false, 19);
    };
    rows.push_back(r);
  }
  if (v.drop) {   // a phone or tablet takes no dropped files (app_state.cpp: can_drop is off there); kept so the list is one
    MRow r;
    r.h = 46;
    r.gap_after = 12;
    r.draw = [&v](Ctx& cc, const Rect& rc) {
      cc.p.rect_filled(rc, 14, rgba(11, 16, 48, 190));
      cc.p.dashed_rrect(rc, 14, col::kDash, 2);
      paint_icon(cc.p, ImVec2(rc.x0 + 26, rc.cy()), Icon::Folder, 20, col::kFaint);
      cc.p.text(ImVec2(rc.x0 + 46, rc.cy()), Align::LeftCenter, Face::Bold, 14.5f, col::kFaint, cc.p.fit(v.drop_text, Face::Bold, 14.5f, rc.w() - 60));
    };
    rows.push_back(r);
  }
  {   // the guide as one panel (the same paragraphs as the desktop one)
    MRow r;
    const float gh = guide(c, s, ImVec2(0, 0), W, false);
    r.h = gh;
    r.gap_after = 12;
    r.draw = [&s, W](Ctx& cc, const Rect& rc) {
      panel(cc, rc, 18);
      guide(cc, s, rc.min(), W, true);
    };
    rows.push_back(r);
  }
  mobile_rows(c, land ? Rect{body.x0, body.y0, body.x0 + list_w, body.y1} : Rect{body.x0, body.y0, body.x1, foot.y0 - 8}, "m_setup", rows);
  const Rect go = Rect::xywh(foot.x0, foot.y0, foot.w(), go_h);
  if (button(c, go, "setup_go", v.ready ? Btn::Go : Btn::Off, Icon::Play, v.go, 24, v.go_focus).clicked) setup_go(c, v);
  const Rect again_r = Rect::xywh(foot.x0, go.y1 + 10, foot.w(), again_h);
  if (button(c, again_r, "setup_recheck", Btn::Outline, Icon::Retry, v.again, 16, v.again_focus).clicked) setup_again(c);
  if (v.why != nullptr) {
    if (land) p.text_block(ImVec2(foot.cx(), again_r.y1 + 12), v.why, Face::Bold, 14, col::kSoft, foot.w(), true, 19);
    else p.text(ImVec2(foot.cx(), foot.y1 - 14), Align::CenterCenter, Face::Bold, 14, col::kSoft, p.fit(v.why, Face::Bold, 14, foot.w()));
  }
}

void draw_setup(Ctx& c) {
  const SetupView v = setup_view(c);
  if (mobile_layout(c)) {   // [MUI-1]
    draw_setup_mobile(c, v);
    return;
  }
  const Painter& p = c.p;
  const Frame& f = c.f;
  const UiSetup& s = c.in.setup;
  const Rect cr = content_rect(c);
  // header: the word mark, the back pill (only when opened again from Gelişmiş), the title
  const float logo_h = f.compact ? 84.0f : 118.0f;
  const Rect logo = paint_logo(p, ImVec2(cr.x0 + (f.narrow ? 0.0f : 6.0f), 8), logo_h, c.in.identity.public_brand);
  state().header_free_x0 = logo.x1 + 14;   // [v3-voice2] RV2-P1: the header's free span (the open-microphone mark)
  state().header_free_x1 = cr.x1;
  const float ty = f.compact ? 100.0f : 136.0f;
  const float bh = f.compact ? 42.0f : 48.0f;
  float x = cr.x0;
  if (!s.first_run) {
    const char* back = c.T("Geri", "Back");
    const float bw = p.measure(Face::Black, 17, back).x + 50;
    if (button(c, Rect::xywh(cr.x0, ty, bw, bh), "back", Btn::Nav, Icon::Back, back, 17).clicked) c.emit(UiActionKind::Back);
    x += bw + 16;
  }
  const float tsize = f.compact ? 32.0f : 38.0f;
  const char* title = c.T("Kurulum", "Setup");
  p.text(ImVec2(x, ty + bh / 2 - 12 + 3), Align::LeftCenter, Face::Display, tsize, col::kInk, title);
  p.text(ImVec2(x, ty + bh / 2 - 12), Align::LeftCenter, Face::Display, tsize, col::kText, title);
  p.text(ImVec2(x + 1, ty + bh / 2 + 20), Align::LeftCenter, Face::Bold, 16, col::kSoft, p.fit(v.sub, Face::Bold, 16, cr.x1 - x - 10));
  const float th = f.compact ? 50.0f : 60.0f;
  const Rect body{cr.x0, ty + th + 18, cr.x1, f.h - 24};

  const float foot_h = 62;
  const bool wide = !f.narrow;
  const float guide_w = wide ? std::clamp(body.w() * 0.36f, 330.0f, 520.0f) : body.w();
  const float rows_w = wide ? body.w() - guide_w - 24 : body.w();

  // the rows column's height as draw_rows lays it out (the row, the note pill unless pinned, the drop zone), `w` wide
  auto note_height = [&](float w) -> float {
    return v.note.empty() ? 0.0f : c.p.block_height(v.note, Face::Bold, 14.5f, w - 44, 19) + 14;
  };
  auto rows_height = [&](float w, bool with_note) -> float {
    float h = 0;
    for (int i = 0; i < kRows; ++i) h += row_height(c, v.rows[size_t(i)], row_text_w(v, w) + 90) + 12;
    if (with_note && !v.note.empty()) h += note_height(w) + 8;
    if (v.drop) h += 56;
    return h;
  };
  // the last pick or drop: what happened. On a dark pill: the painting behind is bright at the bottom. Returns its height.
  auto draw_note = [&](Ctx& cc, float x0, float y, float w) -> float {
    const ImU32 nc = v.note_bad ? col::kRedText : col::kGreen;
    const float nh = cc.p.block_height(v.note, Face::Bold, 14.5f, w - 44, 19) + 14;
    cc.p.rect_filled(Rect::xywh(x0, y, w, nh), 12, rgba(11, 16, 48, 220));
    cc.p.circle_filled(ImVec2(x0 + 18, y + 7 + 10), 4.5f, nc);
    cc.p.text_block(ImVec2(x0 + 32, y + 7), v.note, Face::Bold, 14.5f, nc, w - 44, false, 19);
    return nh;
  };
  auto draw_rows = [&](Ctx& cc, float x0, float y0, float w, bool with_note) -> float {
    float y = y0;
    for (int i = 0; i < kRows; ++i) y += draw_row(cc, v, i, Rect::xywh(x0, y, w, 0)) + 12;
    if (with_note && !v.note.empty()) y += draw_note(cc, x0, y, w) + 8;
    if (v.drop) {
      const Rect dr = Rect::xywh(x0, y + 2, w, 46);
      cc.p.rect_filled(dr, 14, rgba(11, 16, 48, 190));
      cc.p.dashed_rrect(dr, 14, col::kDash, 2);
      paint_icon(cc.p, ImVec2(dr.x0 + 26, dr.cy()), Icon::Folder, 20, col::kFaint);
      cc.p.text(ImVec2(dr.x0 + 46, dr.cy()), Align::LeftCenter, Face::Bold, 14.5f, col::kFaint, cc.p.fit(v.drop_text, Face::Bold, 14.5f, w - 60));
      y += 56;
    }
    return y - y0;
  };

  // scroll_area keeps the screen's coordinates (its child maps r.x0/r.y0 to the child's origin, common.cpp), so content
  // inside one is drawn where it would stand without it; a scrolling column leaves kGutter for the scroll bar.
  // [v3 app polish, V2-4] When the column scrolls, the note (what the last pick or drop did) is pinned under it, above the
  // foot, instead of scrolling with the rows: at 1280x800 it stood at the bottom of the scrolled column, cut in half.
  constexpr float kGutter = 14.0f;
  const float list_h = body.h() - foot_h;
  if (wide) {
    // [round 2, F7] rows with long problem texts plus the note pill and the drop zone can be taller than the space above
    // the foot (1280x800: the drop zone ran under the "Devam açılır" pill); then the rows column scrolls on its own
    if (rows_height(rows_w, true) <= list_h - 6) {
      draw_rows(c, body.x0, body.y0, rows_w, true);
    } else {
      const float w = rows_w - kGutter;
      const float nh = note_height(w);
      const float area_h = list_h - 6 - (nh > 0 ? nh + 8 : 0.0f);
      scroll_area(c, Rect::xywh(body.x0, body.y0, rows_w, area_h), "setup_rows_scroll", rows_height(w, false),
                  [&](Ctx& sc) { draw_rows(sc, body.x0, body.y0, w, false); });
      if (nh > 0) draw_note(c, body.x0, body.y0 + area_h + 8, w);   // as wide as the rows above it
    }
    const float gh = std::min(guide(c, s, ImVec2(0, 0), guide_w, false), list_h - 8);
    const Rect gr = Rect::xywh(body.x1 - guide_w, body.y0, guide_w, gh);
    panel(c, gr);
    guide(c, s, gr.min(), guide_w, true);
  } else {
    // narrow: rows then the guide, one scrolling column. [round 2] Drawn at the screen's coordinates like every other
    // scroll_area user: round 1 drew it at (0, 0), so the first rows stood above the list, out of reach, and the column
    // was cut at the left (V3P-4)
    const float w = body.w() - kGutter;
    const float gh = guide(c, s, ImVec2(0, 0), w, false);
    const bool pin = !v.note.empty() && rows_height(w, true) + 4 + gh + 6 > list_h - 6;
    const float nh = pin ? note_height(w) : 0.0f;
    const float area_h = list_h - 6 - (pin ? nh + 8 : 0.0f);
    scroll_area(c, Rect::xywh(body.x0, body.y0, body.w(), area_h), "setup_scroll", rows_height(w, !pin) + 4 + gh + 6, [&](Ctx& sc) {
      const float rh = draw_rows(sc, body.x0, body.y0, w, !pin);
      const Rect gr = Rect::xywh(body.x0, body.y0 + rh + 4, w, gh);
      panel(sc, gr);
      guide(sc, s, gr.min(), w, true);
    });
    if (pin) draw_note(c, body.x0, body.y0 + area_h + 8, w);
  }

  // the foot: Tekrar kontrol et (always on the Switch; on the desktop once a remembered file needs it) and Devam
  const float fy = body.y1 - foot_h + 10;
  const float go_w = 220;
  const Rect go = Rect::xywh(body.x1 - go_w, fy, go_w, 52);
  if (button(c, go, "setup_go", v.ready ? Btn::Go : Btn::Off, Icon::Play, v.go, 22, v.go_focus).clicked) setup_go(c, v);
  const float aw = p.measure(Face::Bold, 16, v.again).x + 70;
  if (button(c, Rect::xywh(go.x0 - 16 - aw, fy + 4, aw, 44), "setup_recheck", Btn::Outline, Icon::Retry, v.again, 16, v.again_focus).clicked)
    setup_again(c);
  if (v.why != nullptr) {
    const std::string t = p.fit(v.why, Face::Bold, 14.5f, go.x0 - 16 - aw - 48 - body.x0);
    const float tw = p.measure(Face::Bold, 14.5f, t).x;
    p.rect_filled(Rect::xywh(body.x0, fy + 9, tw + 28, 34), 17, rgba(11, 16, 48, 220));
    p.text(ImVec2(body.x0 + 14, fy + 26), Align::LeftCenter, Face::Bold, 14.5f, col::kSoft, t);
  }
}

}  // namespace blt2::ui::screens
