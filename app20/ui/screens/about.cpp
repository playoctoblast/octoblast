// app20/ui/screens/about.cpp -- Hakkında (over Gelişmiş) and the log overlay (Günlüğü göster; screens.rs logs_overlay).
// [3.7 V-LISANS] Hakkında has two tabs: "Uygulama" (version, identity, source address) and "Lisanslar", the list of everything inside
// this program; a row opens the component's notice and full licence text. The list is ui/licences/licence_data.cpp, generated from
// tools/licences/components.json, the same list that makes the packages' LICENSES folder. Owner: track B.
#include <algorithm>
#include <cstdio>
#include <cstring>

#include "ui/licences/licence_data.h"
#include "ui/screens/build_label.h"   // [KUCUK-TEMIZLIK 3] the build number beside the version
#include "ui/screens/common.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

// st.about_page: 0 = Uygulama, 1 = the licence list, 2 + i = the text of kComponents[i]
constexpr int kPageList = 1, kPageText = 2;

// is the component inside this program? (voice chat's two libraries only where voice is built in)
bool shown(const Ctx& c, const licences::Component& k, unsigned product) {
  if ((k.products & product) == 0) return false;
  if (!c.in.voice.available && (std::strcmp(k.id, "opus") == 0 || std::strcmp(k.id, "speexdsp") == 0)) return false;
  return true;
}

// The open licence text as wrapped lines, laid out once: the GPL is 670 lines and the Rust crates' texts are thousands, too long to
// wrap again in every frame. Only the lines inside the pane are drawn.
struct TextLayout {
  int page = -1;
  float width = 0, scale = 0;
  bool en = false;
  std::string head;                      // name, licence, copyright, source
  std::vector<std::string_view> lines;   // into head and the static texts
};

const TextLayout& text_layout(const Ctx& c, int page, float size, float width) {
  static TextLayout t;
  const bool en = c.lang == Lang::En;
  if (t.page == page && t.width == width && t.scale == c.p.S && t.en == en) return t;
  t.page = page, t.width = width, t.scale = c.p.S, t.en = en;
  const licences::Component& k = licences::kComponents[page - kPageText];
  t.head = std::string(k.title) + "\n" + c.T("Lisans", "Licence") + ": " + k.licence + "\n";   // wording: ruling 418
  if (k.by[0] != 0) t.head += std::string("Copyright (C) ") + k.by + "\n";
  t.head += std::string(c.T("Kaynak", "Source")) + ": " + k.url + "\n";   // wording: ruling 418
  t.lines = c.p.wrapped(t.head, Face::Mono, size, width);
  for (const char* body : k.text) {
    if (!body || body[0] == 0) continue;
    const auto more = c.p.wrapped(body, Face::Mono, size, width);
    t.lines.insert(t.lines.end(), more.begin(), more.end());
    t.lines.push_back(std::string_view());
  }
  return t;
}

Rect overlay_frame(Ctx& c) {
  c.p.rect_filled(c.full(), 0, rgba(5, 8, 24, 190));
  const Rect cr = content_rect(c);
  // [3.6 J-CILA-UI] a phone keeps 12 points at the sides, not 40: the tabs were "Uy… Bal… Nu… Luc…" and the title "Hakkın…" at 360 dp
  const float side = c.f.mobile_small() ? 12.0f : 40.0f;
  const Rect r{cr.x0 + side, (c.f.compact ? 40.0f : 80.0f), cr.x1 - side, c.f.h - (c.f.compact ? 30.0f : 60.0f)};
  panel(c, r);
  return r;
}

}  // namespace

void draw_about(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const Rect r = overlay_frame(c);
  const unsigned product = st.about_product ? st.about_product : licences::this_product();
  if (st.about_page < 0 || st.about_page >= kPageText + licences::kComponentCount) st.about_page = 0;
  const bool text_open = st.about_page >= kPageText;
  p.text(ImVec2(r.x0 + kPad, r.y0 + 32), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Hakkında", "About"));
  const bool back = back_pressed();
  if (button(c, Rect::xywh(r.x1 - kPad - 110, r.y0 + 12, 110, 42), "about_close", Btn::Yellow, std::nullopt, c.T("Kapat", "Close"), 16, !text_open).clicked ||
      (back && !text_open)) {
    st.show_about = false;
  }
  const Rect tabs_r = Rect::xywh(r.x0 + kPad, r.y0 + 66, r.w() - 2 * kPad, 46);   // the full width: a pad goes down from "Kapat" onto it
  const int k = segmented(c, tabs_r, "about_tabs", {c.T("Uygulama", "App"), c.T("Lisanslar", "Licences")}, st.about_page == 0 ? 0 : 1);   // wording: ruling 418
  if (k >= 0) st.about_page = k;
  float top = tabs_r.y1 + 16;
  if (text_open && st.about_page >= kPageText) {   // the way back to the list, and what is open
    const Rect br = Rect::xywh(r.x0 + kPad, top, 104, 42);
    const licences::Component& comp = licences::kComponents[st.about_page - kPageText];
    if (button(c, br, "about_back", Btn::Nav, std::nullopt, c.T("Geri", "Back"), 15, true).clicked || back) {   // the pad stands here when a text opens
      st.about_return = st.about_page;   // the list keeps its place and the pad stands on the row it opened
      st.about_page = kPageList;
      st.want_default_focus = true;
    }
    p.text(ImVec2(br.x1 + 14, br.cy()), Align::LeftCenter, Face::Black, 16, col::kText, p.fit(comp.title, Face::Black, 16, r.x1 - kPad - br.x1 - 14));
    top = br.y1 + 12;
  }
  const Rect tr{r.x0 + kPad, top, r.x1 - kPad, r.y1 - kPad};
  p.rect_filled(tr, 12, rgb(8, 11, 30));
  const Rect inner = tr.shrink(14);
  const float w = inner.w() - 14;
  bool pane_focus = false;

  if (st.about_page == 0) {
    const UiIdentity& id = c.in.identity;
    const std::string text =
        id.app_title + "\n" +
        // [v3 polish 1] the public channel says what it is right under its name
        (id.public_brand ? std::string(c.T("Resmi değildir: bağımsız bir hayran projesi.", "Unofficial fan project.")) + "\n" : std::string()) +
        std::string(c.T("Sürüm", "Version")) + " " + build_label_text(c) + build_marks(c) + "\n" +
        std::string(c.T("Ağ kimliği", "Network identity")) + ": " + (id.long_id.empty() ? id.short_id : id.long_id) + "\n\n" +
        // [3.7 V-LISANS] the four sentences below: approved by the owner (ruling 418)
        c.T("Özgür yazılımdır: GNU GPL, sürüm 3. Kaynak kod: ", "Free software: GNU GPL, version 3. Source code: ") + licences::kSourceUrl + "\n\n" +
        c.T("İçindeki yazı tipleri ve yazılımlar \"Lisanslar\" sekmesinde, kendi lisans metinleriyle listelenir.",
            "The fonts and software inside it are listed under \"Licences\", each with its licence text.") + "\n\n" +
        c.T("Arka plan resmi Gemini ile, uygulama ikonu ChatGPT ile yapıldı.", "The background picture was made with Gemini, the app icon with ChatGPT.") + "\n\n" +
        c.T("Oyunun kendisi (ROM) uygulamayla gelmez.", "The game itself (the ROM) does not come with the app.");
    const float h = p.block_height(text, Face::Bold, 15, w, 21);
    scroll_area(c, inner, "about_text0", h + 8, [&](Ctx& cc) {
      cc.p.text_block(inner.min(), text, Face::Bold, 15, col::kSoft, w, false, 21);
      // [DPAD-1] D-10: pad and keyboard users scroll with Up / Down while the pane has the focus (a ring around the pane)
      pane_focus = scroll_stop(cc, inner, "about_text", 63) && nav_cursor_visible();
    });
  } else if (st.about_page == kPageList) {
    // the list: one row per component; a row opens its text
    struct Row { int i; float y, h, title_h; };
    std::vector<Row> rows;
    float y = 0;
    for (int i = 0; i < licences::kComponentCount; ++i) {
      const licences::Component& comp = licences::kComponents[i];
      if (!shown(c, comp, product)) continue;
      const float th = p.block_height(comp.title, Face::Black, 15, w - 24, 20), lh = p.block_height(comp.licence, Face::Bold, 13, w - 24, 17);
      rows.push_back(Row{i, y, th + lh + 16, th});
      y += rows.back().h + 6;
    }
    const int came_from = st.about_return;
    st.about_return = 0;
    scroll_area(c, inner, "about_list", y, [&](Ctx& cc) {
      if (came_from) ImGui::SetScrollY(st.about_scroll);   // back from a text: the list stands where it was
      else st.about_scroll = ImGui::GetScrollY();
      for (const Row& row : rows) {
        const licences::Component& comp = licences::kComponents[row.i];
        const Rect rr = Rect::xywh(inner.x0, inner.y0 + row.y, w, row.h);
        char rid[64];
        std::snprintf(rid, sizeof rid, "about_c_%s", comp.id);
        const Hit h = hit(cc, rr, rid, true, came_from == kPageText + row.i);
        cc.p.rect_filled(rr, 10, h.hovered ? rgb(26, 34, 78) : rgb(16, 22, 54));
        cc.p.text_block(ImVec2(rr.x0 + 12, rr.y0 + 8), comp.title, Face::Black, 15, col::kText, w - 24, false, 20);
        cc.p.text_block(ImVec2(rr.x0 + 12, rr.y0 + 8 + row.title_h), comp.licence, Face::Bold, 13, col::kMuted, w - 24, false, 17);
        if (h.focused) focus_ring(cc, rr.shrink(1), 10);
        if (h.clicked) {
          st.about_page = kPageText + row.i;
          st.want_default_focus = true;
        }
      }
    });
  } else {
    const float size = 13, lh = 17;
    const TextLayout& t = text_layout(c, st.about_page, size, w);
    char sid[32];
    std::snprintf(sid, sizeof sid, "about_text%d", st.about_page);
    const float h = float(t.lines.size()) * lh;
    scroll_area(c, inner, sid, h + 8, [&](Ctx& cc) {
      const float sy = h + 8 > inner.h() + 1 ? ImGui::GetScrollY() / cc.p.S : 0.0f;   // no child window when the text fits
      const int n = int(t.lines.size());
      const int first = std::clamp(int(sy / lh) - 1, 0, n), last = std::clamp(int((sy + inner.h()) / lh) + 2, 0, n);
      for (int i = first; i < last; ++i) {
        cc.p.text(ImVec2(inner.x0, inner.y0 + float(i) * lh), Align::LeftTop, Face::Mono, size, rgb(205, 214, 240), t.lines[size_t(i)]);
      }
      pane_focus = scroll_stop(cc, inner, "about_text", lh * 3.0f) && nav_cursor_visible();
    });
  }
  if (pane_focus) focus_ring(c, inner.expand(-1.0f), 10);
}

// [3.6 H-GUNLUK-YUKLE] the one line under the log overlay's title: the privacy note while idle, then the progress or the result.
std::string log_upload_line(const Ctx& c, const UiLogUpload& u, ImU32* color) {
  *color = col::kMuted;
  char b[160];
  switch (u.state) {
    case UiLogUpState::Packing:
      return c.T("Günlük hazırlanıyor\xE2\x80\xA6", "Preparing the log\xE2\x80\xA6");
    case UiLogUpState::Sending:
      std::snprintf(b, sizeof b, c.T("Gönderiliyor\xE2\x80\xA6 %d%%", "Sending\xE2\x80\xA6 %d%%"), int(u.progress * 100.0f + 0.5f));
      return b;
    case UiLogUpState::Done:
      *color = col::kGreen;
      std::snprintf(b, sizeof b, c.T("Gönderildi (%llu KB). Kod: %s", "Sent (%llu KB). Code: %s"), (unsigned long long)((u.bytes + 1023) / 1024),
                    u.id.c_str());
      return b;
    case UiLogUpState::Failed: {
      *color = col::kRedText;
      const std::string& n = u.note;
      if (n == "off") return c.T("Bu sunucu günlük kabul etmiyor.", "This server does not take logs.");
      if (n == "old") return c.T("Bu sunucu henüz günlük kabul etmiyor (eski sürüm).", "This server does not take logs yet (older version).");
      if (n == "limit") return c.T("Çok fazla gönderildi; biraz sonra tekrar dene.", "Too many sent; try again in a while.");
      if (n == "busy") return c.T("Sunucu meşgul; biraz sonra tekrar dene.", "The server is busy; try again shortly.");
      if (n == "full") return c.T("Sunucunun günlük alanı dolu.", "The server's log space is full.");
      if (n == "too_big") return c.T("Günlük çok büyük.", "The log is too large.");
      if (n == "net") return c.T("Sunucuya ulaşılamadı.", "Could not reach the server.");
      if (n == "empty") return c.T("Gönderilecek günlük yok.", "There is no log to send.");
      if (n == "noserver") return c.T("Önce sunucu adresini gir (Gelişmiş).", "Set the server address first (Advanced).");
      return c.T("Günlük gönderilemedi.", "The log could not be sent.");
    }
    default:
      return c.T("Sunucuya gönderirken kişisel yollar, adlar ve adresler silinir.", "Personal paths, names and addresses are removed before it is sent.");
  }
}

void draw_log(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const Rect r = overlay_frame(c);
  const UiLogUpload& lu = c.in.advanced.log_upload;
  const bool can_folder = c.in.platform.can_open_folder;
  // right to left: Kapat, Klasörü aç (desktop), Sunucuya gönder
  const float send_w = 200, send_x = r.x1 - kPad - 110 - 10 - (can_folder ? 160 + 10 : 0) - send_w;
  p.text(ImVec2(r.x0 + kPad, r.y0 + 32), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Günlük", "Log"));
  p.text(ImVec2(r.x0 + kPad + 90, r.y0 + 33), Align::LeftCenter, Face::Bold, 13, col::kMuted,
         p.fit(c.in.identity.logs_dir_display, Face::Bold, 13, send_x - (r.x0 + kPad + 90) - 12));
  if (can_folder &&
      button(c, Rect::xywh(r.x1 - kPad - 170 - 120, r.y0 + 12, 160, 42), "log_folder", Btn::Nav, std::nullopt, c.T("Klasörü aç", "Open folder"), 14.5f).clicked) {
    c.emit(UiActionKind::OpenFolder, 0);
  }
  if (lu.available) {   // [3.6 H-GUNLUK-YUKLE]
    const bool running = lu.state == UiLogUpState::Packing || lu.state == UiLogUpState::Sending;
    if (button(c, Rect::xywh(send_x, r.y0 + 12, send_w, 42), "log_send", Btn::Nav, std::nullopt, c.T("Sunucuya gönder", "Send to server"), 14.5f, false,
               !running)
            .clicked) {
      c.emit(UiActionKind::LogUpload, 0);
    }
  }
  if (button(c, Rect::xywh(r.x1 - kPad - 110, r.y0 + 12, 110, 42), "log_close", Btn::Yellow, std::nullopt, c.T("Kapat", "Close"), 16, true).clicked ||
      back_pressed()) {
    st.show_logs = false;
  }
  const float list_top = lu.available ? 92.0f : 66.0f;
  if (lu.available) {
    ImU32 col_line = col::kMuted;
    const std::string line = log_upload_line(c, lu, &col_line);
    p.text(ImVec2(r.x0 + kPad, r.y0 + 74), Align::LeftCenter, Face::Bold, 13, col_line, p.fit(line, Face::Bold, 13, r.w() - 2 * kPad));
    if (lu.state == UiLogUpState::Sending) {   // a thin bar under the line
      const Rect bar{r.x0 + kPad, r.y0 + 86, r.x1 - kPad, r.y0 + 89};
      p.rect_filled(bar, 1.5f, rgb(8, 11, 30));
      p.rect_filled(Rect{bar.x0, bar.y0, bar.x0 + bar.w() * std::min(1.0f, std::max(0.0f, lu.progress)), bar.y1}, 1.5f, col::kGreen);
    }
  }
  const Rect lr{r.x0 + kPad, r.y0 + list_top, r.x1 - kPad, r.y1 - kPad};
  p.rect_filled(lr, 12, rgb(8, 11, 30));
  const Rect inner = lr.shrink(10);
  const auto& lines = c.in.advanced.log_lines;
  const float lh = 16;
  scroll_area(c, inner, "log_lines", float(lines.size()) * lh, [&](Ctx& cc) {
    // only the visible lines are laid out (250 lines; cheap either way)
    for (size_t i = 0; i < lines.size(); ++i) {
      cc.p.text(ImVec2(inner.x0, inner.y0 + float(i) * lh), Align::LeftTop, Face::Mono, 12, rgb(170, 205, 180),
                cc.p.fit(lines[i], Face::Mono, 12, inner.w() - 16));
    }
  }, true);
}

}  // namespace blt2::ui::screens
