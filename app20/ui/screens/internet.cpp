// app20/ui/screens/internet.cpp -- İnternetten Oyna: the room list, the first-run address form with Kaydet, the
// "Adresi değiştir" form and the unreachable card (canvas Internet.dc.html, InternetHazirDegil.dc.html; screens.rs
// s_internet, address_form). No address ships in the source: the player types it once. Owner: track B.
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/room_list.h"   // [3.6 I-EKRAN]
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

void address_form(Ctx& c, const Rect& area, bool cancel) {
  const Painter& p = c.p;
  const UiInternet& net = c.in.internet;
  const float w = std::min(area.w() - 40, 520.0f);
  const float cx = area.cx();
  const ImVec2 lock_c(cx, area.y0 + std::clamp(area.h() * 0.24f, 70.0f, 150.0f));
  p.circle_filled(lock_c, 50, rgb(38, 30, 92));
  p.circle_stroke(lock_c, 50, 3, col::kFocusPurple);
  paint_icon(p, lock_c, Icon::Lock, 40, rgb(212, 190, 255));
  const float ty = lock_c.y + 82;
  p.text(ImVec2(cx, ty), Align::CenterCenter, Face::Display, 28, col::kText, c.T("Sunucu adresini gir", "Enter the server address"));
  const char* txt = c.T(
      "Adresi sunucuyu açan arkadaşından al. Bir kez yaz, Kaydet'e bas; sonra hep o kullanılır. Sunucu değişirse yenisini Ayarlar > Gelişmiş'e yazarsın.",
      "Get the address from the friend who runs the server. Type it once and press Save; it is used from then on. If the server changes, type the new one under Settings > Advanced.");
  const float gh = p.text_block(ImVec2(cx, ty + 22), txt, Face::Bold, 16.5f, col::kSoft, w, true);
  const float fy = ty + 22 + gh + 22;
  const float save_w = 128;
  const float fw = w - save_w - 12;
  const float fx = cx - w / 2;
  const FieldResult fr = text_field(c, Rect::xywh(fx, fy, fw, 58), "server", c.in.settings.server_address,
                                    c.T("Arkadaşından aldığın adres", "The address from your friend"), 19, 0, true);
  bool save = fr.submitted;
  if (button(c, Rect::xywh(fx + fw + 12, fy, save_w, 58), "inet_save_btn", Btn::Yellow, std::nullopt, c.T("Kaydet", "Save"), 22, true).clicked) save = true;
  if (save) {
    c.emit(UiActionKind::SaveServerAddress, 0, -1, fr.text);
    if (!fr.text.empty()) state().inet_edit = false;  // the app answers with address_rejected when it refused it
  }
  const float ly = fy + 58 + 26;
  if (net.address_rejected) {
    p.text_block(ImVec2(cx, ly - 10),
                 c.T("Bu adres geçersiz. Örnekler: 203.0.113.7, 203.0.113.7:26700, oyun.ornek.net",
                     "This address is not valid. Examples: 203.0.113.7, 203.0.113.7:26700, game.example.net"),
                 Face::Bold, 15, col::kRedText, w + 40, true);
  } else {
    const char* link = c.T("Aynı evdeyseniz LAN'da Oyna", "Same home? Play on LAN");
    const float lw = p.measure(Face::Black, 16, link).x;
    const Rect lr = Rect::center_size(ImVec2(cx, ly), lw + 8, 26);
    const Hit h = hit(c, lr, "to_lan_link");
    p.text(lr.center(), Align::CenterCenter, Face::Black, 16, h.hovered ? col::kAccentHover : col::kAccent, link);
    if (h.focused) focus_ring(c, lr, 8);
    if (h.clicked) c.emit(nav_action(AppState::Lan));
  }
  if (cancel) {
    if (button(c, Rect::xywh(cx - 70, ly + 26, 140, 44), "inet_cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 16).clicked) {
      set_field_text("server", c.in.settings.server_address);
      state().inet_edit = false;
    }
  }
  if (c.in.servers.available) {   // [3.7 X-MASTER] or pick one from a server list
    const char* pick = c.T("Sunucu listesinden seç", "Pick from a server list");
    const float bw = p.measure(Face::Black, 16, pick).x + 58;
    if (button(c, Rect::xywh(cx - bw / 2, ly + (cancel ? 82.0f : 30.0f), bw, 44), "servers_open", Btn::Nav, Icon::Globe, pick, 16).clicked)
      c.emit(nav_action(AppState::Servers));
  }
}

}  // namespace

void draw_internet(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1]
    draw_lan_internet_mobile(c, true);
    return;
  }
  const Painter& p = c.p;
  const UiInternet& net = c.in.internet;
  Title t;
  t.back = c.T("Ana menü", "Main menu");
  t.icon = TitleIcon{Icon::Globe, rgb(181, 123, 255), rgb(106, 43, 214)};
  t.title = c.T("İnternetten Oyna", "Play Online");
  t.sub = c.T("Farklı evlerdeki arkadaşlarla. Ağ ayarı gerekmez.", "With friends in other homes. No network settings needed.");
  const Chrome ch = chrome(c, t, true, true);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const float lw = c.f.narrow ? 300.0f : 360.0f;
  const Rect right{body.x0 + lw + 20, body.y0, body.x1, body.y1 - 8};
  panel(c, right);
  const Rect inner = right.shrink2(20, 18);
  const RoomListState s = room_list_state(c, true);   // [3.6 I-EKRAN] the content (room_list.h); this board only places it
  create_panel(c, body, true, s);
  if (s.address_form) {
    const float nh = inline_problem(c, ImVec2(inner.x0, inner.y0), inner.w());
    address_form(c, Rect{inner.x0, inner.y0 + (nh > 0 ? nh + 10 : 0.0f), inner.x1, inner.y1}, net.has_address);
    return;
  }
  const bool connecting = s.connecting;
  const char* title = list_title(c, true);
  const Rect tr = p.text(ImVec2(inner.x0, inner.y0 + 20), Align::LeftCenter, Face::Display, 26, col::kText, title);
  if (s.count > 0) p.text(ImVec2(tr.x1 + 10, inner.y0 + 20), Align::LeftCenter, Face::Display, 26, col::kSoft, std::to_string(s.count));
  // [3.7 W-LIDER] "Liderlik" at the title line's right end (an icon only where the title needs the room); the status moves left of it
  const float lb_w = leaders_button(c, Rect{tr.x1 + 60, inner.y0, inner.x1, inner.y0 + 40}, inner.w() < 470.0f);
  // [3.7 X-MASTER] "Sunucular" left of it (an icon only where the title needs the room)
  const float sv_right = inner.x1 - (lb_w > 0 ? lb_w + 10 : 0.0f);
  const float sv_w = servers_button(c, Rect{tr.x1 + 60, inner.y0, sv_right, inner.y0 + 40}, inner.w() < 560.0f);
  const float status_right = sv_right - (sv_w > 0 ? sv_w + 14 : (lb_w > 0 ? 4.0f : 0.0f));
  const float list_top = inner.y0 + 54;
  const float nh = inline_problem(c, ImVec2(inner.x0, list_top), inner.w());
  float y = list_top + (nh > 0 ? nh + 16 : 0.0f);
  y += party_room_banner(c, ImVec2(inner.x0, y), inner.w());   // [v22-party]
  if (connecting) {
    // only the first connection says so; later polls are silent (2.5 s)
    const ImVec2 cc(inner.cx(), (y + inner.y1) / 2 - 30);
    paint_spinner(p, cc, 18, c.time(), col::kAccent);
    p.text(ImVec2(cc.x, cc.y + 44), Align::CenterCenter, Face::Black, 20, col::kSoft, c.T("Bağlanılıyor…", "Connecting…"));
    return;
  }
  if (s.unreachable) {
    const int pw = net.password;   // [3.7 X-MASTER] the server answered: it has a password
    const char* msg = pw == 3   ? c.T("Çok fazla yanlış şifre denendi. Biraz bekle, sonra şifreyi yeniden gir.", "Too many wrong passwords. Wait a little, then enter the password again.")
                      : pw != 0 ? c.T("Bu sunucuya girmek için şifre gerekiyor. Şifreyi sunucuyu açan arkadaşından al.", "This server needs a password. Get it from the friend who runs the server.")
                                : c.T("Sunucu değişmiş olabilir. İnternet bağlantını kontrol et ya da arkadaşından yeni adresi iste.",
                                      "The server may have changed. Check your internet connection or ask your friend for the new address.");
    const float tw = inner.w() - 2 * kPad;
    const float th = p.block_height(msg, Face::Bold, 16, tw);
    const float h = kPad + 52 + 12 + th + 18 + 52 + kPad;
    const Rect card = Rect::xywh(inner.x0, y, inner.w(), h);
    p.rect_filled(card, 18, col::kErrorBg);
    p.rect_stroke(card, 18, 2, col::kErrorBorder);
    const Rect badge = Rect::xywh(card.x0 + kPad, card.y0 + kPad, 52, 52);
    p.rect_filled(badge, 14, col::kRed);
    paint_icon(p, badge.center(), pw != 0 ? Icon::Lock : Icon::Globe, 26, col::kText);
    const char* head = pw == 2   ? c.T("Şifre yanlış", "Wrong password")
                       : pw == 3 ? c.T("Çok fazla yanlış şifre", "Too many wrong passwords")
                       : pw != 0 ? c.T("Bu sunucu şifreli", "This server has a password")
                                 : c.T("İnternet sunucusuna şu an ulaşılamıyor", "The internet server cannot be reached right now");
    p.text(ImVec2(badge.x1 + 18, badge.cy()), Align::LeftCenter, Face::Display, 22, col::kText, p.fit(head, Face::Display, 22, card.w() - 2 * kPad - 72));
    const float ty = badge.y1 + 12;
    p.text_block(ImVec2(card.x0 + kPad, ty), msg, Face::Bold, 16, col::kText, tw);
    const float by = ty + th + 18;
    float bx = card.x0 + kPad;
    if (pw != 0) {   // [3.7 X-MASTER] "Şifreyi gir": the Sunucular board's password panel for this server
      const char* enter = c.T("Şifreyi gir", "Enter password");
      const float ew = p.measure(Face::Black, 19, enter).x + 70;
      if (button(c, Rect::xywh(bx, by, ew, 52), "inet_password", Btn::Yellow, Icon::Lock, enter, 19, true).clicked) {
        c.emit(UiActionKind::ServerPasswordOpen, 0, -1, std::string());
        c.emit(nav_action(AppState::Servers));
      }
      bx += ew + 16;
    }
    const char* change = c.T("Adresi değiştir", "Change address");
    const float cw = p.measure(Face::Black, 19, change).x + 50;
    if (button(c, Rect::xywh(bx, by, cw, 52), "inet_change", pw != 0 ? Btn::Nav : Btn::Yellow, std::nullopt, change, 19, pw == 0).clicked) {
      set_field_text("server", c.in.settings.server_address);
      state().inet_edit = true;
    }
    const char* to_lan = c.T("LAN'da Oyna", "Play on LAN");
    const float lw2 = p.measure(Face::Black, 19, to_lan).x + 70;
    if (pw == 0 &&
        button(c, Rect::xywh(card.x0 + kPad + cw + 16, by, lw2, 52), "inet_to_lan", Btn::Nav, Icon::Wifi, to_lan, 19).clicked) {
      c.emit(nav_action(AppState::Lan));
    }
    if (!net.detail.empty() && card.y1 + 32 < inner.y1) {
      p.text_block(ImVec2(inner.x0 + 4, card.y1 + 12), net.detail, Face::Mono, 12, col::kFaint, inner.w() - 8, false, 16);
    }
    return;
  }
  if (s.status != nullptr) {
    const char* st = s.status;
    const float gw = p.measure(Face::Bold, 15, st).x;
    const float gx = status_right - gw;
    p.text(ImVec2(gx, inner.y0 + 20), Align::LeftCenter, Face::Bold, 15, col::kSoft, st);
    paint_spinner(p, ImVec2(gx - 16, inner.y0 + 20), 7, c.time(), col::kAccent);
  }
  if (s.rooms.empty()) {
    const ListEmpty e = list_empty(c, s, 0.0);
    const ImVec2 cc(inner.cx(), (y + inner.y1) / 2 - 40);
    p.circle_filled(cc, 44, col::kRow);
    p.dashed_rrect(Rect::center_size(cc, 88, 88), 44, col::kDash, 2);
    paint_icon(p, cc, Icon::Globe, 36, rgb(181, 123, 255));
    p.text(ImVec2(cc.x, cc.y + 72), Align::CenterCenter, Face::Display, 26, col::kText, e.title);
    p.text(ImVec2(cc.x, cc.y + 104), Align::CenterCenter, Face::Bold, 16, col::kMuted, e.body);
    return;
  }
  room_rows(c, Rect{inner.x0, y, inner.x1, inner.y1}, s.rooms, s.join_busy || s.bios_lock, "inet_rows", true);
}

}  // namespace blt2::ui::screens
