// app20/ui/screens/servers.cpp -- [3.7 X-MASTER] "Sunucular": the server list a master gives (docs/v37/X-MASTER.md) and a server's password.
// One layout for every window, the Liderlik / Etkinlikler model (leaders.cpp): a column of rows that scrolls (the "Liste adresi" field with
// Yenile, the state line, the password panel when one is open, the servers sorted by ping), so the same code fits a wide desktop window,
// the 640x400 one and a portrait phone. Every control is a hit() item (mouse, keyboard, touch and the pad reach it the same way); rows
// and buttons are at least 48 high on a phone (kMinTouch). The app has cleaned every text and measured every ping; nothing here talks to
// a server. A server of another protocol is greyed and cannot be picked; a password server shows a lock; the password is typed into a
// field drawn as dots and goes to the app once (it keeps only the derived key, app/master/master_wire.h).
#include <algorithm>
#include <cstdio>

#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"
#include "ui/widgets.h"

namespace blt2::ui::screens {

namespace {

const char* note_text(const Ctx& c, const std::string& code, bool cached) {
  if (code == "nomaster") return c.T("Önce internet sunucusunun adresini ya da bir liste adresi gir.", "Enter the internet server's address or a list address first.");
  if (code == "limit") return c.T("Çok fazla istek; biraz sonra tekrar dene.", "Too many requests; try again shortly.");
  if (code == "old") return c.T("Bu adres bir sunucu listesi değil.", "This address is not a server list.");
  if (code == "picked") return c.T("Sunucu seçildi.", "Server selected.");
  if (code == "bad") return c.T("Liste okunamadı.", "The list could not be read.");
  if (cached) return c.T("Liste sunucusuna ulaşılamadı; son alınan liste gösteriliyor.", "The list server cannot be reached; showing the last list.");
  return c.T("Liste sunucusuna ulaşılamadı.", "The list server cannot be reached.");
}

MRow text_row(Ctx& c, const std::string& text, ImU32 colr, float size, float W) {
  MRow r;
  const float h = c.p.block_height(text, Face::Bold, size, W - 8);
  r.h = h + 8;
  r.gap_after = 8;
  r.draw = [=](Ctx& cc, const Rect& rc) { cc.p.text_block(ImVec2(rc.x0 + 4, rc.y0 + 4), text, Face::Bold, size, colr, W - 8, false); };
  return r;
}

std::string ping_text(float ms) {
  if (ms < 0) return "—";
  char b[24];
  std::snprintf(b, sizeof b, "%d ms", int(ms + 0.5f));
  return b;
}

// one server: lock, name, version / players / rooms, ping (64 high: two lines)
MRow server_row(Ctx& c, const UiServerRow& r, float /*W*/, bool busy) {
  MRow m;
  m.h = 64;
  m.gap_after = 6;
  const std::string who = c.T("oyuncu", "players");
  const std::string rooms_w = c.T("oda", "rooms");
  const std::string other = c.T("Farklı sürüm", "Other version");
  const std::string cur = c.T("Seçili", "Selected");
  m.draw = [r, busy, who, rooms_w, other, cur](Ctx& cc, const Rect& rc) {
    const Painter& p = cc.p;
    const std::string id = "srv_" + r.addr;   // "srv_203.0.113.7:26700": the item's name (tests seek it)
    const bool can = r.compatible && !busy;
    const Hit h = hit(cc, rc, id.c_str(), can);
    p.rect_filled(rc, 14, h.hovered && can ? col::kRowHover : col::kRow);
    if (r.current) p.rect_stroke(rc, 14, 2, col::kYellow);
    const ImU32 main = r.compatible ? col::kText : col::kFaint;
    const ImU32 sub = r.compatible ? col::kMuted : col::kFaint;
    float x = rc.x0 + 14;
    if (r.password) {
      paint_icon(p, ImVec2(x + 10, rc.cy()), Icon::Lock, 20, r.compatible ? (r.remembered ? col::kGreen : col::kYellow) : col::kFaint);
      x += 30;
    }
    const std::string ping = ping_text(r.ping_ms);
    const float pw = std::max(70.0f, p.measure(Face::Black, 17, ping).x + 16);
    const float right = rc.x1 - pw - 8;
    std::string tag = !r.compatible ? other : r.current ? cur : std::string();
    float tag_w = 0;
    if (!tag.empty()) {
      tag_w = p.measure(Face::Bold, 12, tag).x + 14;
      const Rect tr = Rect::xywh(right - tag_w - 4, rc.y0 + 10, tag_w, 20);
      p.rect_filled(tr, 10, col::kPanelSolid);
      p.text(tr.center(), Align::CenterCenter, Face::Bold, 12, r.compatible ? col::kYellow : col::kSoft, tag);
      tag_w += 8;
    }
    p.text(ImVec2(x, rc.y0 + 20), Align::LeftCenter, Face::Black, 17, main, p.fit(r.name, Face::Black, 17, right - x - tag_w - 4));
    const std::string line = std::to_string(r.players) + " " + who + "  ·  " + std::to_string(r.rooms) + " " + rooms_w + "  ·  " + r.version;
    p.text(ImVec2(x, rc.y0 + 44), Align::LeftCenter, Face::Bold, 13.5f, sub, p.fit(line, Face::Bold, 13.5f, right - x - 4));
    p.text(ImVec2(rc.x1 - 12, rc.cy()), Align::RightCenter, Face::Black, 17, r.compatible ? rtt_color(r.ping_ms) : col::kFaint, ping);
    if (h.focused) focus_ring(cc, rc, 14);
    if (h.clicked && can) cc.emit(UiActionKind::ServerPick, 0, -1, r.addr);
  };
  return m;
}

// the password panel: who it is for, the field (dots), "Şifreyi hatırla", Bağlan / Vazgeç, the last answer's note
MRow password_row(Ctx& c, float W) {
  const UiServers& s = c.in.servers;
  const bool mob = c.in.platform.mobile();
  const float bh = mob ? kMinTouch : 48.0f;
  const std::string head = s.pw_name.empty() ? std::string(c.T("Bu sunucu şifreli.", "This server has a password."))
                                             : s.pw_name + c.T(" şifreli.", " has a password.");
  const std::string sub = c.T("Şifreyi sunucuyu açan arkadaşından al.", "Get the password from the friend who runs the server.");
  std::string note;
  if (s.pw_note == "wrong") note = c.T("Şifre yanlış.", "Wrong password.");
  else if (s.pw_note == "rate") note = c.T("Çok fazla yanlış şifre; biraz sonra tekrar dene.", "Too many wrong passwords; try again shortly.");
  else if (s.pw_note == "bad") note = c.T("Şifre 1–64 bayt olmalı.", "The password must be 1–64 bytes.");
  const float hh = c.p.block_height(head, Face::Display, 19, W - 32);
  const float sh = c.p.block_height(sub, Face::Bold, 14.5f, W - 32);
  const float nh = note.empty() ? 0.0f : c.p.block_height(note, Face::Bold, 15, W - 32) + 8;
  MRow m;
  m.h = 14 + hh + 6 + sh + 12 + 58 + 10 + bh + 12 + bh + 12 + nh + 6;
  m.gap_after = 14;
  m.draw = [head, sub, note, hh, sh, bh, W](Ctx& cc, const Rect& rc) {
    const Painter& p = cc.p;
    UiState& st = state();
    p.rect_filled(rc, 18, col::kPanelSolid);
    p.rect_stroke(rc, 18, 2, col::kFocusPurple);
    float y = rc.y0 + 14;
    paint_icon(p, ImVec2(rc.x0 + 28, y + hh / 2), Icon::Lock, 22, col::kYellow);
    p.text_block(ImVec2(rc.x0 + 48, y), head, Face::Display, 19, col::kText, W - 64);
    y += hh + 6;
    p.text_block(ImVec2(rc.x0 + 16, y), sub, Face::Bold, 14.5f, col::kSoft, W - 32);
    y += sh + 12;
    const FieldResult fr = text_field(cc, Rect::xywh(rc.x0 + 16, y, rc.w() - 32, 58), "server_pw", std::string(),
                                      cc.T("Sunucu şifresi", "Server password"), 19, 64, true, false, false, true);
    y += 58 + 10;
    const char* rem = cc.T("Şifreyi hatırla", "Remember the password");
    if (checkbox(cc, Rect::xywh(rc.x0 + 16, y, std::min(rc.w() - 32, p.measure(Face::Black, 15, rem).x + 48), bh), "srv_pw_remember",
                 !st.srv_pw_forget, rem))
      st.srv_pw_forget = !st.srv_pw_forget;
    y += bh + 12;
    const float gap = 12, bw = std::min(220.0f, (rc.w() - 32 - gap) / 2);
    bool go = fr.submitted;
    if (button(cc, Rect::xywh(rc.x0 + 16, y, bw, bh), "srv_pw_ok", Btn::Yellow, std::nullopt, cc.T("Bağlan", "Connect"), 18).clicked) go = true;
    if (go && !fr.text.empty()) {
      cc.emit(UiActionKind::ServerPassword, st.srv_pw_forget ? 0 : 1, -1, fr.text);
      set_field_text("server_pw", std::string());
    }
    if (button(cc, Rect::xywh(rc.x0 + 16 + bw + gap, y, bw, bh), "srv_pw_cancel", Btn::Nav, std::nullopt, cc.T("Vazgeç", "Cancel"), 18).clicked) {
      set_field_text("server_pw", std::string());
      cc.emit(UiActionKind::ServerPasswordCancel);
    }
    y += bh + 12;
    if (!note.empty()) p.text_block(ImVec2(rc.x0 + 16, y), note, Face::Bold, 15, col::kRedText, W - 32);
  };
  return m;
}

}  // namespace

float servers_button(Ctx& c, const Rect& r, bool icon_only) {
  if (!c.in.servers.available) return 0.0f;
  const char* text = c.T("Sunucular", "Servers");
  const float w = icon_only ? r.h() : std::min(r.w(), c.p.measure(Face::Black, 16, text).x + 58);
  const Rect b = Rect::xywh(r.x1 - w, r.y0, w, r.h());
  bool clicked = false;
  if (icon_only) clicked = icon_button(c, b, "servers_open", Icon::Globe).clicked;
  else clicked = button(c, b, "servers_open", Btn::Nav, Icon::Globe, text, 16).clicked;
  if (clicked) c.emit(nav_action(AppState::Servers));
  return w;
}

void draw_servers(Ctx& c) {
  const UiServers& sd = c.in.servers;
  const bool mob = mobile_layout(c);
  Title t;
  t.back = c.T("Geri", "Back");
  t.title = c.T("Sunucular", "Servers");
  t.icon = TitleIcon{Icon::Globe, rgb(181, 123, 255), rgb(106, 43, 214)};
  Rect body, col;
  if (mob) {
    const MobileChrome ch = mobile_chrome(c, t);
    if (ch.back) c.emit(UiActionKind::Back);
    body = ch.body;
    col = body;
  } else {
    const Chrome ch = chrome(c, t, true, true);
    if (ch.back) c.emit(UiActionKind::Back);
    body = ch.body;
    const float w = std::min(body.w(), 900.0f);
    col = Rect{body.cx() - w / 2, body.y0, body.cx() + w / 2, body.y1};
  }
  const float W = col.w() - 12;
  const float bh = c.in.platform.mobile() ? kMinTouch : 48.0f;
  std::vector<MRow> rows;
  if (!sd.pw_addr.empty()) rows.push_back(password_row(c, W));
  {   // "Liste adresi" and Yenile (the field shows the default when nothing was typed)
    MRow r;
    r.h = 22 + 52;
    r.gap_after = 8;
    r.draw = [bh](Ctx& cc, const Rect& rc) {
      const UiServers& s = cc.in.servers;
      cc.p.text(ImVec2(rc.x0 + 4, rc.y0 + 10), Align::LeftCenter, Face::Bold, 14, col::kMuted, cc.T("Liste adresi", "List address"));
      const float rb = std::min(160.0f, rc.w() * 0.34f);
      const Rect fr_r = Rect::xywh(rc.x0, rc.y0 + 22, rc.w() - rb - 12, 52);
      const FieldResult fr = text_field(cc, fr_r, "master_addr", s.master_typed, s.master.empty() ? cc.T("Liste sunucusunun adresi", "The list server's address") : s.master,
                                        17, 80);
      if (fr.submitted) cc.emit(UiActionKind::MasterAddress, 0, -1, fr.text);
      const bool busy = s.busy;
      if (button(cc, Rect::xywh(rc.x1 - rb, rc.y0 + 22 + (52 - bh) / 2, rb, bh), "servers_refresh", busy ? Btn::Off : Btn::Nav, Icon::Retry,
                 cc.T("Yenile", "Refresh"), 17, false, !busy).clicked &&
          !busy) {
        if (fr.text != s.master_typed) cc.emit(UiActionKind::MasterAddress, 0, -1, fr.text);
        else cc.emit(UiActionKind::ServersRefresh);
      }
    };
    rows.push_back(r);
  }
  rows.push_back(text_row(c, c.T("Yalnız listelenmek isteyen sunucular görünür. Adresi bilinen sunucuya İnternetten Oyna'dan yine bağlanılır.",
                                 "Only servers that chose to be listed show up. A server whose address you know is still reached from Play Online."),
                          col::kMuted, 14, W));
  const bool failed = sd.state == UiServersState::Failed;
  if (!sd.note.empty() || failed) {
    const std::string text = note_text(c, sd.note, sd.cached);
    rows.push_back(text_row(c, text, sd.note == "picked" ? col::kGreen : (sd.cached ? col::kSoft : col::kRedText), 15.5f, W));
  }
  if (sd.rows.empty()) {
    MRow r;
    r.h = 120;
    r.gap_after = 8;
    const bool loading = sd.state == UiServersState::Loading || (sd.state == UiServersState::Idle && !sd.master.empty());
    r.draw = [loading, failed](Ctx& cc, const Rect& rc) {
      const Painter& p = cc.p;
      const ImVec2 c0(rc.cx(), rc.y0 + 36);
      p.circle_filled(c0, 30, col::kRow);
      if (loading) paint_spinner(p, c0, 18, ImGui::GetTime(), col::kHoverBlue);
      else paint_icon(p, c0, Icon::Globe, 28, rgb(181, 123, 255));
      const char* head = loading  ? cc.T("Sunucu listesi alınıyor…", "Getting the server list…")
                         : failed ? cc.T("Liste alınamadı.", "No list.")
                                  : cc.T("Listelenen sunucu yok.", "No listed servers.");
      p.text(ImVec2(rc.cx(), rc.y0 + 92), Align::CenterCenter, Face::Display, 21, col::kText, p.fit(head, Face::Display, 21, rc.w() - 8));
    };
    rows.push_back(r);
  } else {
    for (const UiServerRow& r : sd.rows) rows.push_back(server_row(c, r, W, sd.busy && sd.pw_addr.empty()));
  }
  if (!c.modal && back_pressed()) {   // B / Esc: the open password panel closes first, then the board
    if (!sd.pw_addr.empty()) {
      set_field_text("server_pw", std::string());
      c.emit(UiActionKind::ServerPasswordCancel);
    } else {
      c.emit(UiActionKind::Back);
    }
  }
  mobile_rows(c, Rect{col.x0, body.y0, col.x1, body.y1}, "m_servers", rows);
}

}  // namespace blt2::ui::screens
