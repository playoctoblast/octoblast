// app20/ui/screens/party.cpp -- Parti Modu, formerly Bu Bilgisayarda Oyna (canvas Parti.dc.html + NotAkis; screens.rs s_party). Owner: track B.
#include <cstdio>
#include <string>
#include <vector>

#include "imgui_internal.h"
#include "ui/guest_name.h"   // [3.7 T-CILA4]
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

// [v22-party] the pad / keyboard focus goes to item `id` of this board on the next frame (widgets.cpp hit)
void focus_next(const char* id) {
  state().nav_target = ImGui::GetID(id);
  state().nav_target_frame = ImGui::GetFrameCount();
}

std::string device_line(const Ctx& c, int i, const UiPartySlot& s, Icon* icon) {
  char buf[64];
  if (i == 0 && c.in.platform.mobile()) {   // [MUI-1] the phone's / tablet's P1: the touch buttons (approved line 3), or the pad that took over
    // [PARTY-MOB] P1 is the pad exactly when the controller rule says so (Otomatik with a pad that is no guest's, Kapalı; ruling 450: a tablet as a phone)
    if (c.in.input.pads_connected > 0 &&
        ui_pad_plays_p1_for(c.in.settings.touch_mode, c.in.input.pads_connected, c.in.input.touch_p1, MatchKind::Party)) {
      *icon = Icon::Gamepad;
      if (s.pad_number > 1) {   // [3.7 Q-TABLETKOL] an earlier pad is a guest's
        std::snprintf(buf, sizeof buf, c.T("%d. kontrolcü", "Pad %d"), s.pad_number);
        return buf;
      }
      return c.T("1. kontrolcü", "1st pad");
    }
    *icon = Icon::Gamepad;
    return c.T("Dokunmatik", "Touch");
  }
  // [W5-CILAUI] SWP-4: a Switch has no keyboard; the app still reports P1 as keyboard (+ pad) there (app_state.cpp), so the card
  // names the 1st pad
  const DeviceKind device = (pad_only(c.in.platform) && (s.device == DeviceKind::KeyboardAndPad || s.device == DeviceKind::Keyboard))
                                ? DeviceKind::None
                                : s.device;
  switch (device) {
    case DeviceKind::KeyboardAndPad:
      *icon = Icon::Keyboard;
      if (s.pad_number > 0) std::snprintf(buf, sizeof buf, c.T("Klavye + %d. kontrolcü", "Keyboard + pad %d"), s.pad_number);
      else std::snprintf(buf, sizeof buf, "%s", c.T("Klavye + 1. kontrolcü", "Keyboard + 1st pad"));
      return buf;
    case DeviceKind::Keyboard:
      *icon = Icon::Keyboard;
      return c.T("Klavye", "Keyboard");
    case DeviceKind::Pad:
      *icon = Icon::Gamepad;
      std::snprintf(buf, sizeof buf, c.T("%d. kontrolcü", "Pad %d"), s.pad_number > 0 ? s.pad_number : i + 1);
      return buf;
    case DeviceKind::None:
      break;
  }
  const bool keys = i == 0 && !pad_only(c.in.platform);   // [W5-CILAUI] SWP-4: a Switch has no keyboard
  *icon = keys ? Icon::Keyboard : Icon::Gamepad;
  if (keys) return c.T("Klavye + 1. kontrolcü", "Keyboard + 1st pad");
  std::snprintf(buf, sizeof buf, c.T("%d. kontrolcü", "Pad %d"), i + 1);
  return buf;
}

// [3.5 YEREL-AD] a local guest's name can be changed here: any guest card, a way to type on this platform, no match under way
bool guest_rename_ok(const Ctx& c, int i) { return i > 0 && c.in.platform.text_entry && !c.in.party.start_busy && !c.in.guest_entry.open; }

// ─────────── [3.6 I-EKRAN] the content of Parti Modu, shared by draw_party (desktop) and draw_party_mobile ───────────
// The players' cards (name, device line, Tuşlar / X / pencil), the join card, the info lines, the room choice and BAŞLAT. The two
// layouts only place and size them. `mob` = the phone / tablet-portrait board: its approved lines (rulings 173, 175) differ.
struct PartySlotView {
  std::string badge;          // P1..P8
  bool joined = false;
  bool join_card = false;     // the next free card: "Bir tuşa bas"
  std::string name;
  std::string device;         // "Klavye + 1. kontrolcü", "2. kontrolcü", "Dokunmatik"
  Icon device_icon = Icon::Gamepad;
  std::string device_name;    // the pad's own name
  bool can_remove = false;    // the X (every guest)
  bool can_rename = false;    // [3.5 YEREL-AD] the pencil
  std::string join_sub;       // "3. oyuncu olarak katıl"
};
struct PartyView {
  int n = 1;                  // players on this device
  bool online = false;        // [v22-party] "Odaya katıl / Oda kur" takes them all into a room
  bool join_only = false;     // a device that can host neither room kind
  bool busy = false;
  std::vector<PartySlotView> slots;
  std::string join_text;      // "Bir tuşa bas"
  bool join_nav = true;       // [3.7 Q-TELEFON2, REV-TK-3] «Dokunmatikle oyna» is a finger's: pressed with the controller it gave that controller away
  std::string pads_warn;      // the pads cannot be read (red, on the join card)
  std::string t1, t2;         // the info lines
  std::string room_label;     // Odaya katıl / Oda kur
  std::string hint;           // the full board's header line (who plays P1)
  bool hint_merge = false;    // [v3.1 SWPARTY] C3b: the Switch's handheld-merge warning (yellow)
  Icon hint_icon = Icon::Keyboard;
};
PartyView party_view(const Ctx& c, bool mob) {
  const UiParty& party = c.in.party;
  const bool phone = mob && c.f.phone();
  PartyView v;
  int n = 0;
  for (const UiPartySlot& s : party.slots) n += s.joined ? 1 : 0;
  n = std::max(n, std::max(1, party.count));
  if (phone) n = 1;   // ruling 175: a phone plays one local player
  v.n = n;
  v.online = (phone || n >= 2) && c.in.platform.online_party;
  v.join_only = !c.in.platform.can_host_lan && !c.in.platform.can_host_internet;
  v.busy = party.start_busy;
  for (int i = 0; i < 8; ++i) {
    const UiPartySlot& s = party.slots[size_t(i)];
    PartySlotView sv;
    char badge[8];
    std::snprintf(badge, sizeof badge, "P%d", i + 1);
    sv.badge = badge;
    sv.joined = i == 0 || s.joined;
    sv.join_card = !sv.joined && i == n && party.join != PartyJoin::None;
    if (sv.joined) {
      sv.name = s.name;
      if (i == 0 && sv.name.empty()) sv.name = own_name(c.in);
      // [3.7 T-CILA4] ruling 317: a guest's "Oyuncu N" reads "Player N" in English; [3.7 T-CILA5] P317-SLOT0: slot 0 (P1) too, like
      // the room's seat cards
      sv.name = guest_name_shown(c, sv.name);
      if (sv.name.empty()) {
        char nb[32];
        std::snprintf(nb, sizeof nb, c.T("Oyuncu %d", "Player %d"), i + 1);
        sv.name = nb;
      }
      sv.device = device_line(c, i, s, &sv.device_icon);
      if (i > 0) sv.device_name = s.device_name;
      sv.can_remove = i > 0;
      sv.can_rename = guest_rename_ok(c, i);
    }
    char sub[48];
    std::snprintf(sub, sizeof sub, c.T("%d. oyuncu olarak katıl", "Join as player %d"), i + 1);
    sv.join_sub = sub;
    if (party.join == PartyJoin::Touch) {   // [3.7 Q-TABLETKOL] what the tap does (text: ruling 461)
      std::snprintf(sub, sizeof sub, c.T("Sen P1, kontrolcü P%d olur", "You are P1, the pad is P%d"), i + 1);
      sv.join_sub = sub;
    }
    v.slots.push_back(std::move(sv));
  }
  v.join_nav = party.join != PartyJoin::Touch;
  v.join_text = party.join == PartyJoin::Touch ? c.T("Dokunmatikle oyna", "Play by touch")   // [3.7 Q-TABLETKOL] text: ruling 461
                                               : c.T("Bir tuşa bas", "Press a button on your pad");
  if (!party.pads_ok)
    v.pads_warn = pad_only(c.in.platform) || c.in.platform.mobile() ? c.T("Kontrolcüler okunamıyor.", "Pads cannot be read.")
                                                                      : c.T("Kontrolcüler okunamıyor. Fareyle de ekleyebilirsin.", "Pads cannot be read. You can add with the mouse too.");
  const bool pick = state().party_room_pick && v.online;
  const bool android = c.in.platform.mobile();
  // [3.7 Q-TABLETKOL] a tablet's line: who plays P1 and how the others join (ruling 450). The texts are approved (ruling 461 and before)
  const char* const tablet_line =
      n > 1 ? (ui_pad_plays_p1_for(c.in.settings.touch_mode, c.in.input.pads_connected, c.in.input.touch_p1, MatchKind::Party)
                   ? c.T("1. kontrolcü P1'i oynatır.", "The 1st pad plays P1.")
                   : c.T("Dokunmatik tuşlar P1'i oynatır. Her kontrolcü yeni bir oyuncu olarak katılır.", "The touch buttons play P1. Each pad joins as a new player."))
      : c.in.settings.touch_mode == TouchMode::Always
          ? c.T("Arkadaşların Bluetooth kontrolcü bağlayıp bir tuşa basarak katılır.", "Friends join by connecting a Bluetooth pad and pressing a button.")
          : c.T("İlk kontrolcü P1'i oynatır, sonrakiler bir tuşa basınca katılır.", "The first pad plays P1, the next ones join with a button press.");
  if (pick) {
    char b[96];
    std::snprintf(b, sizeof b, c.T("%d kişi aynı odaya girer.", "%d players join one room."), n);
    v.t1 = b;
    v.t2 = v.join_only ? c.T("Bir odaya katılın. Dokunmatik ekranı yalnız P1 kullanır.", "Join a room. Only P1 uses the touch screen.")
                       : c.T("Oda kur ya da birine katıl. Dokunmatik ekranı yalnız P1 kullanır.", "Create or join a room. Only P1 uses the touch screen.");
  } else if (n <= 1) {
    v.t1 = c.T("Tek başına oynamak için BAŞLAT'a bas.", "Press START to play on your own.");
    if (!mob) v.t2 = c.T("Oyun eski Tek Oyunculu ile aynı açılır: aynı oyun, aynı kayıt.", "The game opens as the old Single Player: same game, same save.");
    else if (!phone) v.t2 = tablet_line;
  } else {
    char b[96];
    std::snprintf(b, sizeof b, c.T("%d kişi hazır. Oyun çok oyunculu açılır.", "%d players ready. The game opens in multiplayer."), n);
    v.t1 = b;
    v.t2 = mob && android && !phone ? tablet_line
                                    : c.T("Harita ve kuralları oyunun içinde birlikte seçersiniz.", "You choose the stage and rules together in the game.");
  }
  v.room_label = v.join_only ? c.T("Odaya katıl", "Join a room") : c.T("Odaya katıl / Oda kur", "Join / create a room");
  // [v3.1 SWPARTY] C3b (V3_SWPARTY_PLAN §4; console K0-4): on the Switch with the Joy-Cons on the console AND a controller
  // on No1, both drive P1 (SDL's pad 0 reads No1 | Handheld): the hint says so instead (text approved by the owner, 6 Dec 2026)
  v.hint_merge = c.in.platform.is_switch && c.in.input.handheld_merge;
  v.hint = v.hint_merge ? c.T("El modunda ikinci kumanda P1'e karışır. Konsolu yuvaya takın ya da Joy-Con'ları çıkarın.",
                              "In handheld mode a second controller mixes into P1. Dock the console or detach the Joy-Cons.")
           : android ? tablet_line   // [MUI-1] a tablet's landscape board
           : pad_only(c.in.platform)   // [W5-CILAUI] SWP-4: no keyboard on a Switch (the approved line without it)
               ? c.T("1. kontrolcü P1'i oynatır.", "The 1st pad plays P1.")
               : c.T("Klavye ve 1. kontrolcü P1'i oynatır.", "The keyboard and the 1st pad play P1.");
  v.hint_icon = v.hint_merge ? Icon::Info : (pad_only(c.in.platform) || android) ? Icon::Gamepad : Icon::Keyboard;
  return v;
}
// the actions (both layouts)
void party_keys(Ctx& c, int i) { c.emit(nav_action(AppState::Controls, i)); }
void party_remove(Ctx& c, int i) { c.emit(UiActionKind::PartyRemove, 0, i); }
void party_rename(Ctx& c, int i) { c.emit(UiActionKind::GuestNameOpen, 0, i); }
void party_start(Ctx& c, const PartyView& v) {
  if (!v.busy) c.emit(v.n <= 1 ? UiActionKind::StartSingle : UiActionKind::PartyStart, v.n);
}
void party_open_pick(Ctx& c, const PartyView& v) {
  if (v.busy) return;
  state().party_room_pick = true;
  focus_next("party_room_lan");
  (void)c;
}
void party_to_room(Ctx& c, const PartyView& v, int internet) {
  if (v.busy) return;
  c.emit(UiActionKind::PartyToRoom, internet);
  state().party_room_pick = false;
}
void party_close_pick() {
  state().party_room_pick = false;
  focus_next("party_room");
}

}  // namespace


// ─────────────────────────────── [MUI-1] the mobile Party board (rulings 173, 175) ───────────────────────────────
// PHONE: one local player (touch or one pad): one big P1 card, "Odaya katıl / Oda kur" and BAŞLAT; no join card, no slots.
// TABLET portrait: 2 x 4 horizontal slot cards (P1 touch, further players with Bluetooth pads), the bar in two rows.
// (Tablet landscape keeps the desktop board.) The product flag stays off (PARTY-MOB); the board renders with a forced flag.
static void draw_party_mobile(Ctx& c) {
  const Painter& p = c.p;
  const bool phone = c.f.phone();
  const bool land = c.f.mob == Mob::PhoneL;
  Title t;
  t.back = c.T("Ana menü", "Main menu");
  t.title = c.T("Parti Modu", "Party Mode");
  const MobileChrome ch = mobile_chrome(c, t);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const PartyView v = party_view(c, true);   // [3.6 I-EKRAN] the content; this board only places it
  const bool online = v.online;
  bool& pick = state().party_room_pick;
  if (!online) pick = false;
  const bool busy = v.busy;
  const std::string& t1 = v.t1;
  const std::string& t2 = v.t2;
  const float W = land ? std::min(360.0f, body.w() * 0.45f) : body.w();
  const float ctrl_h = c.f.mob == Mob::TabletP ? 72.0f : 64.0f;
  // ── the buttons (bottom; right column in landscape)
  Rect btn_area;
  if (land) btn_area = Rect{body.x1 - std::min(330.0f, body.w() * 0.42f), body.y0, body.x1, body.y1};
  else btn_area = Rect{body.x0, body.y1 - (pick ? 2 * ctrl_h + 12 + 12 + kMinTouch + 4 : online ? 2 * ctrl_h + 12 : ctrl_h), body.x1, body.y1};
  float by = land ? btn_area.y1 : btn_area.y0;
  auto place = [&](float h) {
    if (land) {
      by -= h;
      const Rect r{btn_area.x0, by, btn_area.x1, by + h};
      by -= 12;
      return r;
    }
    const Rect r{btn_area.x0, by, btn_area.x1, by + h};
    by += h + 12;
    return r;
  };
  if (pick) {
    const Rect lan = place(ctrl_h);
    if (button(c, lan, "party_room_lan", busy ? Btn::Off : Btn::Yellow, Icon::Wifi, c.T("LAN'da Oyna", "Play on LAN"), 22, true).clicked) party_to_room(c, v, 0);
    const Rect inet = place(ctrl_h);
    if (button(c, inet, "party_room_inet", busy ? Btn::Off : Btn::Yellow, Icon::Globe, c.T("İnternetten Oyna", "Play Online"), 22).clicked) party_to_room(c, v, 1);
    const Rect bk = place(kMinTouch + 4);
    if (button(c, bk, "party_room_back", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 18).clicked) party_close_pick();
  } else {
    Rect room_r, go_r;
    if (land) {
      go_r = place(ctrl_h);
      if (online) room_r = place(ctrl_h);
    } else {
      if (online) room_r = place(ctrl_h);
      go_r = place(ctrl_h);
    }
    if (online && button(c, room_r, "party_room", busy ? Btn::Off : Btn::Outline, Icon::Globe, v.room_label, 18).clicked) party_open_pick(c, v);
    if (button(c, go_r, "party_go", busy ? Btn::Off : Btn::Go, Icon::Play, c.T("BAŞLAT", "START"), 30, true).clicked) party_start(c, v);
  }
  // [3.7 T-CILASON 8] T2-R2: "Odadan çıktın." and the like over the buttons, as in the room, never on BAŞLAT. (Sideways the buttons are in the right
  // column and the bottom's middle is free.)
  if (!land) state().toast_row = Rect{body.x0, btn_area.y0 - 38, body.x1, btn_area.y0 - 8};
  // ── the cards
  const float info_h = std::max(24.0f, p.block_height(t1, Face::Black, 17, W - 4, 22)) + (t2.empty() ? 0.0f : p.block_height(t2, Face::Bold, 14, W - 4, 19) + 4);
  const float cards_bottom = (land ? body.y1 : btn_area.y0 - 14) - info_h - 12;
  auto draw_info = [&](float y) {
    const float h1 = p.text_block(ImVec2(body.x0 + 2, y), t1, Face::Black, 17, col::kText, W - 4, false, 22);
    if (!t2.empty()) p.text_block(ImVec2(body.x0 + 2, y + h1 + 4), t2, Face::Bold, 14, col::kMuted, W - 4, false, 19);
  };
  const int cols = (phone || land) ? 1 : 2;
  const int shown = phone ? 1 : 8;
  const float gap = 10;
  const float cw = phone ? (land ? W : body.w()) : (body.w() - gap) / 2;
  const int rows_n = (shown + cols - 1) / cols;
  float card_h = phone ? (land ? std::max(120.0f, body.h() - info_h - 24) : 164.0f) : 88.0f;
  if (!phone) card_h = std::clamp((cards_bottom - body.y0 - gap * float(rows_n - 1)) / float(rows_n), 64.0f, 96.0f);
  for (int i = 0; i < shown; ++i) {
    const Rect rect = Rect::xywh(body.x0 + float(i % cols) * (cw + gap), body.y0 + float(i / cols) * (card_h + gap), cw, card_h);
    const ImU32 pc = kPlayer[i];
    const PartySlotView& sv = v.slots[size_t(i)];
    const char* badge = sv.badge.c_str();
    if (sv.joined) {
      p.rect_filled(rect, 18, col::kRow);
      p.rect_stroke(rect, 18, 3, player_border(i));
      const std::string& name = sv.name;
      const Icon di = sv.device_icon;
      const std::string& dtext = sv.device;
      char kid[16], rid[16];
      std::snprintf(kid, sizeof kid, "party_keys%d", i);
      std::snprintf(rid, sizeof rid, "party_rm%d", i);
      if (phone) {
        // the big P1 card: badge, avatar, name and device line on the left, "Tuşlar" on the right
        const float bw = p.measure(Face::Black, 14, badge).x + 22;
        const Rect br = Rect::xywh(rect.x0 + 14, rect.y0 + 14, bw, 26);
        p.rect_filled(br, 13, pc);
        p.text(ImVec2(br.x0 + 11, br.cy()), Align::LeftCenter, Face::Black, 14, i == 1 ? col::kText : col::kBg, badge);
        const ImVec2 bc(rect.x0 + 64, rect.cy() + 10);
        p.glow(Rect::center_size(bc, 70, 70), 35, with_alpha(pc, 0.3f), 22);
        paint_avatar(p, bc, 70, i);
        const float tx = rect.x0 + 120;
        p.text(ImVec2(tx, rect.cy() - 6), Align::LeftCenter, Face::Black, 22, col::kText, p.fit(name, Face::Black, 22, rect.x1 - tx - 14));
        paint_icon(p, ImVec2(tx + 8, rect.cy() + 20), di, 16, col::kMuted);
        p.text(ImVec2(tx + 24, rect.cy() + 20), Align::LeftCenter, Face::Bold, 14, col::kMuted, p.fit(dtext, Face::Bold, 14, rect.x1 - tx - 40));
        if (button(c, Rect::xywh(rect.x1 - 14 - 110, rect.y0 + 10, 110, kMinTouch), kid, Btn::Nav, std::nullopt, c.T("Tuşlar", "Buttons"), 15).clicked) party_keys(c, i);
      } else {
        const float bs = 44;
        const ImVec2 bc(rect.x0 + 14 + bs / 2, rect.cy());
        paint_avatar(p, bc, bs, i);
        const float bw = p.measure(Face::Black, 12.5f, badge).x + 14;
        p.rect_filled(Rect::xywh(rect.x0 + 6, rect.y0 + 6, bw, 20), 10, pc);
        p.text(ImVec2(rect.x0 + 13, rect.y0 + 16), Align::LeftCenter, Face::Black, 12.5f, i == 1 ? col::kText : col::kBg, badge);
        const float tx = rect.x0 + 14 + bs + 10;
        const bool ren = sv.can_rename;   // [3.5 YEREL-AD] the pencil sits left of "Tuşlar"
        const float kw = sv.can_remove ? 72.0f : 84.0f;   // [3.7 T-CILASON 8] TK-6: a guest's card has two more buttons; its "Tuşlar" leaves the device line room
        const float rx = rect.x1 - 8 - (sv.can_remove ? 48.0f + 4 : 0.0f) - (ren ? 48.0f + 4 : 0.0f) - kw;
        p.text(ImVec2(tx, rect.cy() - 11), Align::LeftCenter, Face::Black, 17, col::kText, p.fit(name, Face::Black, 17, rx - tx - 4));
        paint_icon(p, ImVec2(tx + 7, rect.cy() + 13), di, 14, col::kMuted);
        float ds = 12.5f;
        while (ds > 11.0f && p.measure(Face::Bold, ds, dtext).x > rx - tx - 24) ds -= 0.5f;
        p.text(ImVec2(tx + 21, rect.cy() + 13), Align::LeftCenter, Face::Bold, ds, col::kMuted, p.fit(dtext, Face::Bold, ds, rx - tx - 24));
        if (button(c, Rect::xywh(rx, rect.cy() - 24, kw, kMinTouch), kid, Btn::Nav, std::nullopt, c.T("Tuşlar", "Buttons"), 14).clicked) party_keys(c, i);
        if (ren) {
          char nid[24];
          std::snprintf(nid, sizeof nid, "party_name%d", i);
          if (icon_button(c, Rect::xywh(rx + kw + 4, rect.cy() - 24, 48, 48), nid, Icon::Pencil).clicked) party_rename(c, i);
        }
        if (sv.can_remove && button(c, Rect::xywh(rect.x1 - 8 - 48, rect.cy() - 24, 48, kMinTouch), rid, Btn::Nav, Icon::Close, "", 16).clicked) party_remove(c, i);
      }
    } else if (sv.join_card) {
      const Hit h = hit(c, rect, "party_join", true, false, v.join_nav);
      p.rect_filled(rect, 18, rgba(20, 26, 50, 200));
      p.dashed_rrect(rect, 18, col::kFocus, 3);
      p.circle_filled(ImVec2(rect.x0 + 40, rect.cy()), 24, col::kFocus);
      paint_icon(p, ImVec2(rect.x0 + 40, rect.cy()), Icon::Gamepad, 24, col::kOnAccent);
      p.text(ImVec2(rect.x0 + 76, rect.cy() - 10), Align::LeftCenter, Face::Black, 16, col::kFocus, p.fit(v.join_text, Face::Black, 16, rect.w() - 86));
      // [3.6 I-EKRAN] pads that cannot be read: the desktop card's red line, in the sub line's place
      const bool warn = !v.pads_warn.empty();
      p.text(ImVec2(rect.x0 + 76, rect.cy() + 14), Align::LeftCenter, Face::Bold, 13, warn ? col::kRedText : col::kSoft, p.fit(warn ? v.pads_warn : sv.join_sub, Face::Bold, 13, rect.w() - 86));
      if (h.focused) focus_ring(c, rect, 18);
      if (h.clicked) c.emit(UiActionKind::PartyAdd);
    } else {
      p.rect_filled(rect, 18, col::kSlotEmpty);
      p.dashed_rrect(rect, 18, col::kDash, 2);
      p.circle_stroke(ImVec2(rect.x0 + 28, rect.cy()), 14, 2, pc);
      p.text(ImVec2(rect.x0 + 28, rect.cy()), Align::CenterCenter, Face::Black, 13, col::kMuted, sv.badge.c_str() + 1);
      p.text(ImVec2(rect.cx() + 14, rect.cy()), Align::CenterCenter, Face::Bold, 15, col::kMuted, c.T("Boş", "Empty"));
    }
  }
  const float cards_end = body.y0 + float(rows_n) * card_h + float(rows_n - 1) * gap;
  draw_info(land ? cards_end + 14 : cards_end + 14);
}

void draw_party(Ctx& c) {
  if (mobile_layout(c)) {   // [MUI-1]
    draw_party_mobile(c);
    return;
  }
  const Painter& p = c.p;
  Title t;
  t.back = c.T("Ana menü", "Main menu");
  t.icon = TitleIcon{Icon::Gamepad, rgb(255, 160, 64), rgb(255, 90, 54)};
  t.title = c.T("Parti Modu", "Party Mode");
  // [3.7 Q-TABLETKOL] on a tablet only while a pad waits that a press would add
  if (c.in.party.join == PartyJoin::Press) t.sub = c.T("Katılmak için kontrolcünün bir tuşuna bas.", "Press a button on your pad to join.");
  const Chrome ch = chrome(c, t, true, false);
  if (ch.back) c.emit(UiActionKind::Back);
  const Rect body = ch.body;
  const float bar_h = c.f.compact ? 72.0f : 84.0f;
  const Rect main{body.x0, body.y0, body.x1, body.y1 - bar_h - 14};
  panel(c, main);
  const PartyView v = party_view(c, false);   // [3.6 I-EKRAN] the content; this board only places it
  const int n = v.n;
  const Rect ot = p.text(ImVec2(main.x0 + 20, main.y0 + 30), Align::LeftCenter, Face::Display, 22, col::kText, c.T("Oyuncular", "Players"));
  char cnt[16];
  std::snprintf(cnt, sizeof cnt, "%d/8", n);
  p.text(ImVec2(ot.x1 + 8, main.y0 + 30), Align::LeftCenter, Face::Black, 20, col::kSoft, cnt);
  const bool merge = v.hint_merge;
  const std::string& hint = v.hint;
  const ImU32 hint_col = merge ? col::kYellow : col::kSoft;
  float hw = p.measure(Face::Bold, 15, hint).x;
  if (merge) hw = std::min(hw, main.x1 - ot.x1 - 120);   // never over "Oyuncular N/8" (cut with "…" if it must)
  p.text(ImVec2(main.x1 - 20 - hw, main.y0 + 30), Align::LeftCenter, Face::Bold, 15, hint_col,
         merge ? p.fit(hint, Face::Bold, 15, hw) : hint);
  paint_icon(p, ImVec2(main.x1 - 34 - hw, main.y0 + 30), v.hint_icon, 18, hint_col);
  const Rect grid{main.x0 + 14, main.y0 + 56, main.x1 - 14, main.y1 - 14};
  const float gap = 16;
  const float cw = (grid.w() - 3 * gap) / 4;
  const float chh = (grid.h() - gap) / 2;
  bool focus_given = false;
  for (int i = 0; i < 8; ++i) {
    const Rect rect = Rect::xywh(grid.x0 + float(i % 4) * (cw + gap), grid.y0 + float(i / 4) * (chh + gap), cw, chh);
    const ImU32 pc = kPlayer[i];
    const PartySlotView& sv = v.slots[size_t(i)];
    const char* badge = sv.badge.c_str();
    auto paint_badge = [&](bool filled) {
      const float bw = p.measure(Face::Black, 14, badge).x + 20;
      const Rect br = Rect::xywh(rect.x0 + 10, rect.y0 + 10, bw, 26);
      if (filled) {
        p.rect_filled(br, 13, pc);
        if (i == 1) p.rect_stroke(br, 13, 2, rgb(201, 207, 224));
      } else {
        p.rect_stroke(br, 13, 2, pc);
      }
      p.text(ImVec2(br.x0 + 10, br.cy()), Align::LeftCenter, Face::Black, 14, (filled && i != 1) ? col::kBg : col::kText, badge);
    };
    // [3.6 J-CILA-UI] a short card (1024x576, 960x600: ~110 high) cannot hold portrait, name, device line and "Tuşlar": "Tuşlar" covered
    // the name and the join card's text ran out of the card. There the card packs tighter: the name beside the badge, the device line
    // under it, "Tuşlar" 44 high at the bottom; the join card's disc shrinks. Cards that fit (1280x720 and up) are drawn as before.
    const float portrait0 = std::clamp(chh * 0.24f, 30.0f, 46.0f);
    const bool tight = 18 + portrait0 * 1.25f + 22 + 22 > chh - 58;   // the device line's centre below the top of "Tuşlar" (by = y1 - 58)
    if (sv.joined && tight) {
      p.rect_filled(rect, 18, col::kRow);
      p.rect_stroke(rect, 18, 3, player_border(i));
      paint_badge(true);
      const float bw0 = p.measure(Face::Black, 14, badge).x + 20;
      const float nx = rect.x0 + 10 + bw0 + 8, nr = rect.x1 - (sv.can_rename ? 50.0f : 12.0f);
      float ns = 19.0f;
      while (ns > 15.0f && p.measure(Face::Black, ns, sv.name).x > nr - nx) ns -= 0.5f;
      p.text(ImVec2(nx, rect.y0 + 23), Align::LeftCenter, Face::Black, ns, col::kText, p.fit(sv.name, Face::Black, ns, std::max(10.0f, nr - nx)));
      const float by = rect.y1 - 54;
      const float dy = (rect.y0 + 36 + by) / 2;
      // [3.7 T-CILA1 REV-1] the player's portrait (the small avatar) sits at the left of the device line, as the tall card has it above the name
      const float pw = 18.0f;
      paint_avatar(p, ImVec2(rect.x0 + 14 + pw * 0.5f, dy + 4), pw, i);
      const float dl = rect.x0 + 14 + pw + 8;   // the device line is centred in what is left of the card
      // [T-CILA3 REV-1] the pad's own name joins the device line ("2. kontrolcü · Xbox Wireless Controller", cut with "…" where it
      // ends): the short card has no room for the tall card's own line under it
      const std::string dfull = sv.device_name.empty() ? sv.device : sv.device + " \xC2\xB7 " + sv.device_name;
      const std::string dtext = p.fit(dfull, Face::Bold, 13.5f, rect.x1 - 12 - dl - 22);
      const float dw = p.measure(Face::Bold, 13.5f, dtext).x;
      const float dx = dl + (rect.x1 - 12 - dl - (dw + 22)) / 2;
      paint_icon(p, ImVec2(dx + 8, dy), sv.device_icon, 15, col::kMuted);
      p.text(ImVec2(dx + 22, dy), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, dtext);
      const float tw = !sv.can_remove ? cw - 28 : cw - 28 - 52;
      char kid[16], rid[16];
      std::snprintf(kid, sizeof kid, "party_keys%d", i);
      std::snprintf(rid, sizeof rid, "party_rm%d", i);
      if (button(c, Rect::xywh(rect.x0 + 14, by, tw, 44), kid, Btn::Nav, std::nullopt, c.T("Tuşlar", "Buttons"), 16).clicked) party_keys(c, i);
      if (sv.can_remove && button(c, Rect::xywh(rect.x1 - 14 - 44, by, 44, 44), rid, Btn::Nav, Icon::Close, "", 16).clicked) party_remove(c, i);
      if (sv.can_rename) {
        char nid[24];
        std::snprintf(nid, sizeof nid, "party_name%d", i);
        if (icon_button(c, Rect::center_size(ImVec2(rect.x1 - 28, rect.y0 + 24), 36.0f, 36.0f), nid, Icon::Pencil).clicked) party_rename(c, i);
      }
    } else if (sv.join_card && tight) {
      const Hit h = hit(c, rect, "party_join", true, false, v.join_nav);
      p.glow(rect, 18, rgba(255, 210, 63, h.hovered ? 70 : 40), 30);
      p.rect_filled(rect, 18, rgba(20, 26, 50, 200));
      p.dashed_rrect(rect, 18, col::kFocus, 3);
      paint_badge(false);
      const ImVec2 cc(rect.cx(), rect.y0 + 30);
      p.circle_filled(cc, 22, rgba(255, 210, 63, 40));
      p.circle_filled(cc, 17, col::kFocus);
      paint_icon(p, cc, Icon::Gamepad, 18, col::kOnAccent);
      float js = 17.0f;
      while (js > 14.0f && p.block_height(v.join_text, Face::Black, js, cw - 24, js * 1.2f) > js * 1.2f + 0.5f) js -= 0.5f;
      const float th = p.text_block(ImVec2(rect.cx(), cc.y + 28), v.join_text, Face::Black, js, col::kFocus, cw - 24, true, js * 1.2f);
      if (cc.y + 28 + th + 18 < rect.y1 - (v.pads_warn.empty() ? 4.0f : 24.0f))
        p.text(ImVec2(rect.cx(), cc.y + 28 + th + 10), Align::CenterCenter, Face::Bold, 13.5f, col::kSoft, p.fit(sv.join_sub, Face::Bold, 13.5f, cw - 24));
      if (!v.pads_warn.empty()) p.text(ImVec2(rect.cx(), rect.y1 - 12), Align::CenterCenter, Face::Bold, 12.5f, col::kRedText, p.fit(v.pads_warn, Face::Bold, 12.5f, cw - 24));
      if (h.focused) focus_ring(c, rect, 18);
      if (h.clicked) c.emit(UiActionKind::PartyAdd);
      focus_given = true;
    } else if (sv.joined) {
      p.rect_filled(rect, 18, col::kRow);
      p.rect_stroke(rect, 18, 3, player_border(i));
      paint_badge(true);
      const float portrait = portrait0;
      const ImVec2 pcen(rect.cx(), rect.y0 + 18 + portrait * 0.75f);
      paint_avatar(p, pcen, portrait, i);
      const std::string& name = sv.name;
      const float ny = pcen.y + portrait * 0.5f + 22;
      p.text(ImVec2(rect.cx(), ny), Align::CenterCenter, Face::Black, 19, col::kText, p.fit(name, Face::Black, 19, cw - 20));
      const Icon di = sv.device_icon;
      const std::string& dtext = sv.device;
      const float dw = p.measure(Face::Bold, 13.5f, dtext).x;
      const float dx = rect.cx() - (dw + 22) / 2;
      paint_icon(p, ImVec2(dx + 8, ny + 22), di, 15, col::kMuted);
      p.text(ImVec2(dx + 22, ny + 22), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, dtext);
      if (!sv.device_name.empty() && ny + 42 < rect.y1 - 62) {
        p.text(ImVec2(rect.cx(), ny + 42), Align::CenterCenter, Face::Bold, 12.5f, col::kFaint, p.fit(sv.device_name, Face::Bold, 12.5f, cw - 24));
      }
      const float by = rect.y1 - 58;
      const float tw = !sv.can_remove ? cw - 28 : cw - 28 - 54;
      char kid[16], rid[16];
      std::snprintf(kid, sizeof kid, "party_keys%d", i);
      std::snprintf(rid, sizeof rid, "party_rm%d", i);
      if (button(c, Rect::xywh(rect.x0 + 14, by, tw, 46), kid, Btn::Nav, std::nullopt, c.T("Tuşlar", "Buttons"), 16).clicked) party_keys(c, i);
      if (sv.can_remove && button(c, Rect::xywh(rect.x1 - 14 - 46, by, 46, 46), rid, Btn::Nav, Icon::Close, "", 16).clicked) party_remove(c, i);
      if (sv.can_rename) {   // [3.5 YEREL-AD] the pencil in the card's top-right corner (as the room card's X)
        char nid[24];
        std::snprintf(nid, sizeof nid, "party_name%d", i);
        if (icon_button(c, Rect::center_size(ImVec2(rect.x1 - 28, rect.y0 + 26), 36.0f, 36.0f), nid, Icon::Pencil).clicked) party_rename(c, i);
      }
    } else if (sv.join_card) {
      // the join card (a click joins too: mouse, touch, automation)
      const Hit h = hit(c, rect, "party_join", true, false, v.join_nav);
      p.glow(rect, 18, rgba(255, 210, 63, h.hovered ? 70 : 40), 30);
      p.rect_filled(rect, 18, rgba(20, 26, 50, 200));
      p.dashed_rrect(rect, 18, col::kFocus, 3);
      paint_badge(false);
      const ImVec2 cc(rect.cx(), rect.y0 + chh * 0.36f);
      p.circle_filled(cc, 44, rgba(255, 210, 63, 40));
      p.circle_filled(cc, 34, col::kFocus);
      paint_icon(p, cc, Icon::Gamepad, 34, col::kOnAccent);
      const float th = p.text_block(ImVec2(rect.cx(), cc.y + 50), v.join_text, Face::Black, 19, col::kFocus, cw - 24, true);
      p.text(ImVec2(rect.cx(), cc.y + 50 + th + 12), Align::CenterCenter, Face::Bold, 14.5f, col::kSoft, sv.join_sub);
      if (!v.pads_warn.empty()) p.text_block(ImVec2(rect.cx(), rect.y1 - 44), v.pads_warn, Face::Bold, 12.5f, col::kRedText, cw - 24, true);
      if (h.focused) focus_ring(c, rect, 18);
      if (h.clicked) c.emit(UiActionKind::PartyAdd);
      focus_given = true;
    } else {
      p.rect_filled(rect, 18, col::kSlotEmpty);
      p.dashed_rrect(rect, 18, col::kDash, 2);
      paint_badge(false);
      paint_icon(p, ImVec2(rect.cx(), rect.cy() - 6), Icon::Gamepad, 34, rgb(70, 86, 160));
      p.text(ImVec2(rect.cx(), rect.cy() + 26), Align::CenterCenter, Face::Bold, 15, col::kMuted, c.T("Boş", "Empty"));
    }
  }
  (void)focus_given;
  // bottom bar
  const Rect bar{body.x0, body.y1 - bar_h, body.x1, body.y1};
  const float go_w = 290;
  // [v22-party] V22 online party: with 2+ players "Odaya katıl / Oda kur" takes them all into a LAN / İnternet room
  // (V22_PARTY_NET.md 8c); it opens the LAN'da Oyna / İnternetten Oyna choice in this bar (UI-local until a choice)
  // [v3.1 SWPARTY] ruling 73 (V3_SWPARTY_PLAN C2): the Switch too when its knob is on (UiPlatform::online_party, 3.0's C1:
  // AppConfig::console_online_party); a device that can host neither room kind only joins ("Odaya katıl")
  const bool online = v.online;
  bool& pick = state().party_room_pick;
  if (!online) pick = false;
  const float room_w = online ? (c.f.narrow ? 220.0f : 300.0f) : 0.0f;
  const float pick_w = c.f.narrow ? 196.0f : 230.0f;   // [3.6 J-CILA-UI] 170 cut "LAN'da Oyna" / "İnternetten Oyna" at 960x600
  const float right_w = !online ? go_w : (pick ? 2 * pick_w + 16 + 120 : room_w + 16 + go_w);
  const Rect info{bar.x0, bar.y0, bar.x1 - right_w - 20, bar.y1};
  p.rect_filled(info, 22, col::kPanel);
  p.rect_stroke(info, 22, 2, pick ? col::kAccent : col::kPanelBorder);
  const std::string& t1 = v.t1;
  const std::string& t2 = v.t2;
  // [3.6 J-CILA-UI] PARTY-TEXTCUT: at 960x600 / 1024x576 the two lines step down (18 -> 14, 15 -> 12) before they are cut with "…"
  float s1 = 18.0f, s2 = 15.0f;
  while (s1 > 14.0f && p.measure(Face::Black, s1, t1).x > info.w() - 48) s1 -= 0.5f;
  while (s2 > 12.0f && p.measure(Face::Bold, s2, t2).x > info.w() - 48) s2 -= 0.5f;
  p.text(ImVec2(info.x0 + 24, info.cy() - 11), Align::LeftCenter, Face::Black, s1, col::kText, p.fit(t1, Face::Black, s1, info.w() - 48));
  p.text(ImVec2(info.x0 + 24, info.cy() + 14), Align::LeftCenter, Face::Bold, s2, col::kMuted, p.fit(t2, Face::Bold, s2, info.w() - 48));
  const bool busy = v.busy;
  if (pick) {
    float x = bar.x1 - right_w;
    if (button(c, Rect::xywh(x, bar.y0, pick_w, bar.h()), "party_room_lan", busy ? Btn::Off : Btn::Yellow, Icon::Wifi,
               c.T("LAN'da Oyna", "Play on LAN"), 21, true).clicked)
      party_to_room(c, v, 0);
    x += pick_w + 16;
    if (button(c, Rect::xywh(x, bar.y0, pick_w, bar.h()), "party_room_inet", busy ? Btn::Off : Btn::Yellow, Icon::Globe,
               c.T("İnternetten Oyna", "Play Online"), 21).clicked)
      party_to_room(c, v, 1);
    x += pick_w + 16;
    if (button(c, Rect::xywh(x, bar.y0, bar.x1 - x, bar.h()), "party_room_back", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 18)
            .clicked)
      party_close_pick();
    return;
  }
  if (online) {
    const Rect rr{bar.x1 - go_w - 16 - room_w, bar.y0, bar.x1 - go_w - 16, bar.y1};
    if (button(c, rr, "party_room", busy ? Btn::Off : Btn::Outline, Icon::Globe,
               v.room_label, c.f.narrow ? 16.0f : 19.0f).clicked)
      party_open_pick(c, v);
  }
  const Rect go{bar.x1 - go_w, bar.y0, bar.x1, bar.y1};
  // the board's default focus: BAŞLAT (a pad player presses A to start; d-pad up reaches the cards)
  if (button(c, go, "party_go", busy ? Btn::Off : Btn::Go, Icon::Play, c.T("BAŞLAT", "START"), 36, true).clicked) party_start(c, v);
}

}  // namespace blt2::ui::screens
