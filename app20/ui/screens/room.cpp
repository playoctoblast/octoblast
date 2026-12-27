// app20/ui/screens/room.cpp -- Oda: host / joiner, states A-D, the narrow layout and the chat column (canvas
// OdaKurucu, OdaKatilan, OdaDurumlar, OdaDar, NotOda; screens.rs s_room). AppState::Booting draws the same room with
// "Açılıyor…" while the session boots (U3_PLAN 2). Owner: track B.
#include <algorithm>
#include <cstdio>

#include "imgui_internal.h"

#include "ui/guest_name.h"   // [3.7 T-CILA4]
#include "ui/lcap_hint.h"
#include "ui/screens/common.h"
#include "ui/screens/mobile.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

// [3.5 ODA-AT] ruling 253: a seat the room's host may kick (the "Oyuncu at" list of the owner card): another real player, never this device's
// own seat or a local guest of a device (the server refuses those), not while the room moves.
bool room_kick_target(const Ctx& c, const UiMember& m) {
  return c.in.room.can_kick && m.present && !m.is_me && !m.is_host && m.owner_slot < 0 && !c.in.room.rehome.active;
}
bool room_kick_any(const Ctx& c) {
  for (const UiMember& m : c.in.room.members)
    if (room_kick_target(c, m)) return true;
  return false;
}

namespace {

// [3.5 DONUS-DUGME] ruling 269: this device's own game ended while the room's game goes on (see out_bar)
bool room_out(const Ctx& c) { return c.in.room.out_of_game && c.in.state != AppState::Booting; }

// [3.6 A-ODA-EKRAN] H-001 DONUS-KART-SIKISMA: "Oyuna dön" was pressed and the room screen is still up (Room, then Booting) while the spectator view of the running game
// boots and fast-replays it ("Oyuna dönülüyor… %" with "Vazgeç", the app's progress card). The card used to be drawn inside the Oyuncular board
// and pushed the seat tiles down. It now takes its own place: the chat column / the chat's row, never the seats or the bar (see returning_card).
bool room_returning(const Ctx& c) {
  if ((c.in.state != AppState::Room && c.in.state != AppState::Booting) || !c.in.problem || c.in.room.rehome.active) return false;
  if (c.in.room.left_out && c.in.problem->notice) return true;   // [3.7 X-GIRIS] a member takes a seat in its room's running match: the same place
  return c.in.match.spect.catching_up && !c.in.match.spect.active;
}
// the card in `area`: when the explanation line does not fit the room it gives way (the title, the progress and "Vazgeç" stay)
float returning_card_h(const Ctx& c, float w, float max_h) {
  UiProblem pr = *c.in.problem;
  float h = problem_card_height(c, w, pr);
  if (h > max_h) {
    pr.action = UiText();
    h = problem_card_height(c, w, pr);
  }
  return h;
}
void returning_card(Ctx& c, const Rect& area) {
  UiProblem pr = *c.in.problem;
  if (problem_card_height(c, area.w(), pr) > area.h()) pr.action = UiText();
  problem_card(c, ImVec2(area.x0, area.y0), area.w(), pr, true);
}

bool lang_is_en(const Ctx& c) { return c.lang == Lang::En; }

// [3.5 ODA-YETKI] the owner's own seat opens the owner card ("Yönet": hand the room over, close it) in an internet room whose server takes it.
// [3.5 ODA-AT] ruling 253: also every room host with another player it may kick ("Oyuncu at" lives in this card now, not on the seats).
// CO-8: the button takes the place of the own seat's state chip ("Kurucu"; the crown still marks the host), so the portrait never covers it.
bool can_manage_seat(const Ctx& c, const UiMember& m) {
  return (c.in.room.can_close || room_kick_any(c)) && m.present && m.is_me && m.is_host && !c.in.room.rehome.active && c.in.state == AppState::Room;
}
void open_owner_card(const Ctx& c) {
  state().owner_card = c.in.room.can_close ? 1 : 4;   // [3.5 ODA-AT] without the owner powers the card is the kick list
  state().owner_card_back = 0;
  state().owner_card_leave = false;
  state().owner_pick = -1;
  state().want_default_focus = true;
}

// ───────────── [3.6 I-EKRAN] the content of the room screen, shared by draw_room (desktop) and draw_room_mobile ─────────────
// The seats' state chip, this device's guest buttons, the seat microphone, the start bar's texts and enabled flags, the delay ceiling
// and its advice, the chat toggle and the Tekrarlar entry. The two layouts only place and size them.

struct SeatState {
  std::string text;
  ImU32 fg = 0, bg = 0;
  std::optional<Icon> icon;
};
SeatState seat_state(const Ctx& c, const UiMember& m, bool in_game) {
  SeatState s;
  if (in_game && (m.outside || (m.is_me && room_out(c)))) {   // [3.5 DONUS-DUGME] (text approved 6 Dec 2026) this seat is out of the running game (it can still return)
    s.text = c.T("Oyun dışı", "Out of the game"), s.fg = col::kRedText, s.bg = col::kChipRedBg;
  } else if (in_game) {
    switch (m.conn) {
      case MemberConn::Connected: s.text = c.T("Oyunda", "Playing"), s.fg = col::kGreen, s.bg = col::kChipGreenBg; break;
      case MemberConn::Slow: s.text = c.T("Oyunda · yavaş", "Playing · slow"), s.fg = col::kAccent, s.bg = col::kChipYellowBg; break;
      case MemberConn::Gone:   // [3.5 VI-1]
        s.text = m.left ? c.T("Odadan çıktı", "Left the room") : c.T("Bağlantı koptu", "Disconnected");
        s.fg = col::kRedText, s.bg = col::kChipRedBg;
        break;
      default: s.text = c.T("Açılıyor…", "Starting…"), s.fg = col::kSoft, s.bg = col::kChipBlueBg; break;
    }
  } else if (m.is_host) {
    s.text = c.T("Kurucu", "Host"), s.fg = col::kAccentTop, s.bg = col::kChipYellowBg;
  } else if (m.owner_slot >= 0 && !m.ready) {   // [v22-party] a local player of another seat's device (ready mirrors it)
    s.text = c.T("Aynı cihaz", "Same device"), s.fg = col::kSoft, s.bg = col::kChipBlueBg, s.icon = Icon::Gamepad;
  } else if (m.ready) {
    s.text = c.T("Hazır", "Ready"), s.fg = col::kGreen, s.bg = col::kChipGreenBg, s.icon = Icon::Check;
  } else {
    s.text = c.T("Bekliyor", "Waiting"), s.fg = col::kSoft, s.bg = col::kChipBlueBg, s.icon = Icon::Clock;
  }
  return s;
}
// [v3.1 B11] a local player of this device: the X takes it out again; [3.5 YEREL-AD] the pencil beside it names it
bool seat_can_remove(const Ctx& c, const UiMember& m, bool in_game) {
  return m.owner_slot >= 0 && m.owner_slot == c.in.room.my_slot && !m.is_me && !in_game && !c.in.room.local_edit_busy;
}
bool seat_can_rename(const Ctx& c) { return c.in.platform.text_entry && !c.in.guest_entry.open; }
void seat_remove(Ctx& c, int i) { c.emit(UiActionKind::PartyRemove, 0, i); }   // index = the lobby slot (the Room screen)
void seat_rename(Ctx& c, int i) { c.emit(UiActionKind::GuestNameOpen, 1, i); }
// [v3-voice] the seat's microphone. [v3-voice2] ruling 77: one microphone per device: a party's players show their device's mark and
// their button mutes the whole device (voice_slot_of); this device's seats are never buttons, and stay dim green while "Hep açık" is on.
struct SeatMic {
  bool shown = false;
  int vslot = 0;
  bool mine = false, speaking = false, muted = false;
  ImU32 icol = 0;
};
SeatMic seat_mic(const Ctx& c, const UiMember& m, int i) {
  SeatMic s;
  const UiVoice& vo = c.in.voice;
  if (!(vo.available && vo.enabled)) return s;
  s.shown = true;
  s.vslot = voice_slot_of(m, i);
  const UiMember& owner = c.in.room.members[size_t(s.vslot)];
  s.mine = m.is_me || (s.vslot != i && owner.present && owner.is_me);
  const UiVoiceSeat& vs = vo.seats[size_t(s.vslot)];
  s.speaking = s.mine ? vo.talking : vs.speaking;
  s.muted = vs.muted;
  s.icol = s.speaking ? col::kGreen : (!s.mine && vs.muted ? col::kRedText : (vs.has_voice || s.mine ? col::kSoft : col::kFaint));
  return s;
}
void seat_mute(Ctx& c, const SeatMic& s) { c.emit(UiActionKind::VoiceMuteSeat, s.muted ? 0 : 1, s.vslot); }
// [v3.1 B11] the first free seat while an unused pad can join by a button press
const char* seat_add_hint(const Ctx& c) { return c.T("Bir tuşa bas", "Press a button on your pad"); }

// [3.5 SEC-8] a private room: the code (host only, with "Kopyala" where the platform has a clipboard) or a one-line note. Returns the
// strip's height (0 = a public room). "ABC-DEF" is how the 6 symbols read; the copy sends them without the dash.
float room_code_strip(Ctx& c, ImVec2 tl, float w, bool phone) {
  const UiRoom& room = c.in.room;
  if (!room.is_private || room.rehome.active) return 0;
  const Painter& p = c.p;
  const float h = phone ? 60.0f : 46.0f;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r, 14, col::kChipBlueBg);
  p.rect_stroke(r, 14, 2, col::kPanelBorder);
  paint_icon(p, ImVec2(r.x0 + 24, r.cy()), Icon::Lock, 19, col::kAccent);
  if (room.join_code.empty()) {   // a guest: it typed the code to come in; only the host's screen shows it
    p.text(ImVec2(r.x0 + 46, r.cy()), Align::LeftCenter, Face::Bold, 15, col::kText,
           p.fit(c.T("Özel oda: kodu oda sahibi paylaşır.", "Private room: the host shares the code."), Face::Bold, 15, w - 62));
    return h;
  }
  std::string shown = room.join_code;
  if (shown.size() == 6) shown = shown.substr(0, 3) + "-" + shown.substr(3);
  const std::string lbl = c.T("Oda kodu", "Room code");
  const float cw = c.in.platform.clipboard ? (phone ? 118.0f : 126.0f) : 0.0f;
  const Rect lr = p.text(ImVec2(r.x0 + 46, r.cy()), Align::LeftCenter, Face::Bold, 15, col::kMuted, p.fit(lbl, Face::Bold, 15, w - 62 - cw - 150));
  p.text(ImVec2(lr.x1 + 14, r.cy()), Align::LeftCenter, Face::Display, phone ? 26.0f : 28.0f, col::kText, shown);
  if (c.in.platform.clipboard) {
    const float bh = phone ? 48.0f : 38.0f;   // a phone's 48 dp target
    if (button(c, Rect::xywh(r.x1 - cw - 6, r.cy() - bh / 2, cw, bh), "copy_code", Btn::Nav, Icon::Copy, c.T("Kopyala", "Copy"), 15).clicked)
      c.emit(UiActionKind::CopyText, 0, -1, room.join_code);
  }
  return h;
}

void player_card(Ctx& c, const Rect& rect, int i, const UiMember& m, bool in_game, bool compact, bool add_hint = false) {
  const Painter& p = c.p;
  const ImU32 pc = kPlayer[i];
  char num[4];
  std::snprintf(num, sizeof num, "%d", i + 1);
  const ImVec2 badge_c(rect.x0 + 23, rect.y0 + 23);
  if (!m.present) {
    p.rect_filled(rect, 18, col::kSlotEmpty);
    p.dashed_rrect(rect, 18, col::kDash, 2);
    p.circle_stroke(badge_c, 14, 2, pc);
    p.text(badge_c, Align::CenterCenter, Face::Black, 15, col::kMuted, num);
    // [3.6 A-ODA-EKRAN] H-208 ODA-KOLTUK-CIP-ORTUSME: on a short card (~84 high: the 960x600 and 800x600 layouts) the pictogram's top crossed the
    // card's top edge and "Boş yer" hugged the bottom one; there the pictogram shrinks (down to 0.7) and the group is centred. Cards of 100 or
    // more are drawn exactly as before (k = 1, the pictogram 10 above the centre).
    const float k = rect.h() >= 100.0f ? 1.0f : std::clamp((rect.h() - 14.0f) / 79.5f, 0.7f, 1.0f);
    const ImVec2 cc(rect.cx(), k < 1.0f ? rect.cy() - (2.25f * k + 4.0f) : rect.cy() - 10);
    const float lbl_dy = 38.0f * k;
    const ImU32 ol = rgb(70, 86, 160);
    paint_avatar_empty(p, cc, 37 * k, ol, rgb(19, 28, 66));   // [3.7 V-IKON] the avatar as a contour, inside the old pictogram's height
    p.text(ImVec2(rect.cx(), cc.y + lbl_dy), Align::CenterCenter, Face::Bold, 15, col::kMuted, c.T("Boş yer", "Free"));
    if (add_hint && cc.y + 38 + 24 < rect.y1 - 6) {   // [v3.1 B11] the first free seat: an unused pad joins by a button press
      const char* t = seat_add_hint(c);
      const std::string fit = p.fit(t, Face::Bold, 13.5f, rect.w() - 40);
      const float tw = p.measure(Face::Bold, 13.5f, fit).x;
      const float x = rect.cx() - (tw + 22) / 2;
      paint_icon(p, ImVec2(x + 8, cc.y + 38 + 22), Icon::Gamepad, 15, col::kFocus);
      p.text(ImVec2(x + 22, cc.y + 38 + 22), Align::LeftCenter, Face::Bold, 13.5f, col::kFocus, fit);
    }
    return;
  }
  p.glow(rect, 18, with_alpha(player_border(i), 0.25f), 22);
  p.rect_filled(rect, 18, col::kRow);
  p.rect_stroke(rect, 18, 3, player_border(i));
  p.circle_filled(badge_c, 15, pc);
  if (i == 1) p.circle_stroke(badge_c, 14, 2, rgb(201, 207, 224));
  p.text(badge_c, Align::CenterCenter, Face::Black, 16, i == 1 ? col::kText : col::kBg, num);
  // [3.5 ODA-AT] ruling 253: no "At" on the seats any more (the owner's "Yönet" card and the Tab menu's "Oyuncu at" list instead)
  // [v3.1 B11] a local player of this device (added from this screen or from Parti Modu): the X takes it out again
  if (seat_can_remove(c, m, in_game)) {
    char rid[24];
    std::snprintf(rid, sizeof rid, "local_rm_%d", i);
    if (icon_button(c, Rect::center_size(ImVec2(rect.x1 - 28, rect.y0 + 26), c.f.mobile_small() ? 48.0f : 36.0f, c.f.mobile_small() ? 48.0f : 36.0f), rid, Icon::Close).clicked) {
      seat_remove(c, i);
    }
    if (seat_can_rename(c)) {   // [3.5 YEREL-AD] the pencil beside the X: this guest's name
      char nid[24];
      std::snprintf(nid, sizeof nid, "local_name_%d", i);
      const float bs = c.f.mobile_small() ? 48.0f : 36.0f;
      if (icon_button(c, Rect::center_size(ImVec2(rect.x1 - 28 - bs - 4, rect.y0 + 26), bs, bs), nid, Icon::Pencil).clicked) seat_rename(c, i);
    }
  }
  // [v3-voice] under the badge: the microphone of the seat. Another real player's is a button (mute / unmute on this
  // device); the own one shows "talking". Green while the seat's voice arrives, struck through when muted.
  // [v3-voice2] ruling 77: one microphone per device: a party's players show their device's mark and their button mutes
  // the whole device (voice_slot_of); this device's seats are never buttons, and stay dim green while "Hep açık" is on.
  const UiVoice& vo = c.in.voice;
  if (const SeatMic sm = seat_mic(c, m, i); sm.shown) {
    const bool mine = sm.mine, speaking = sm.speaking;
    const ImVec2 mc(badge_c.x, badge_c.y + 38);
    const ImU32 icol = sm.icol;
    if (!mine) {
      char id[24];
      std::snprintf(id, sizeof id, "voice_mute_%d", i);
      const Rect br = Rect::center_size(mc, c.f.mobile_small() ? 48.0f : 34.0f, c.f.mobile_small() ? 48.0f : 34.0f);   // [MUI-1] a 48 pt target on a phone
      const Hit h = hit(c, br, id);
      p.rect_filled(br, 10, h.hovered || h.focused ? col::kRowHover : with_alpha(col::kRow, 0.0f));
      paint_icon(p, mc, sm.muted ? Icon::MicOff : Icon::Mic, 20, icol);
      if (h.focused) focus_ring(c, br, 10);
      if (h.clicked) seat_mute(c, sm);
    } else if (!vo.can_talk) {   // [v3-switch-voice] this device only listens (the Switch without a microphone)
      paint_icon(p, mc, Icon::MicOff, 20, col::kFaint);
    } else {
      paint_icon(p, mc, Icon::Mic, 20, vo.always_on && !speaking ? with_alpha(col::kGreen, 0.6f) : icol);
    }
  }
  const SeatState ss = seat_state(c, m, in_game);   // [3.6 I-EKRAN]
  float portrait = compact ? 44.0f : std::clamp(rect.h() * 0.3f, 40.0f, 64.0f);
  // [W5-CILAUI] LCAP-4 / RV-2: the one-row delay-ceiling strip of the 960 px layout takes 56 points from the seats and the
  // cards (~99 high) no longer held portrait, name and state chip (the name sat on the chip, the chip hung under the card).
  // A card too short for the roomy rhythm gets a tighter one: the portrait shrinks to what is left (down to nothing), the
  // name and the chip follow it closely. Cards that fit (every other layout) are exactly as before.
  const bool short_card = rect.h() < 84.0f + 1.12f * portrait;
  if (short_card) portrait = std::clamp(rect.h() - 65.0f, 0.0f, portrait);
  const bool show_portrait = portrait >= 20.0f;
  const ImVec2 pcen(rect.cx(), short_card ? rect.y0 + 8 + portrait * 0.5f : rect.y0 + 14 + portrait * 0.62f + 6);
  if (show_portrait) {
    p.glow(Rect::center_size(pcen, portrait, portrait), portrait / 2, with_alpha(pc, 0.35f), 24);
    paint_avatar(p, pcen, portrait, i);
  }
  const float ny = short_card ? (show_portrait ? pcen.y + portrait * 0.5f + 12 : rect.y0 + 26) : pcen.y + portrait * 0.5f + 18;
  const char* you = m.is_me ? c.T("(sen)", "(you)") : "";
  // [3.5 YEREL-AD] a short card (no portrait) puts the name on the row of this device's guest buttons (pencil, X): the name then starts
  // after the seat badge and stops short of the buttons instead of running under them
  bool you_shown = m.is_me;
  const bool guest_row = short_card && seat_can_remove(c, m, in_game) && seat_can_rename(c);
  float name_w = guest_row ? rect.w() - 46 - 84 : short_card ? rect.w() - 46.0f - (m.is_me ? 36.0f : 0.0f) : rect.w() - 30.0f - (m.is_me ? 44.0f : 0.0f);   // [3.6 A-ODA-EKRAN] short card: after the badge (40), a 6 margin
  if (c.f.mobile_small() && short_card && !guest_row) {   // [3.7 Q-IOS5] KOLTUK-AD: the own seat read "…": under a portrait the row is the name's
    const float row = show_portrait ? rect.w() - 16.0f : rect.w() - 46.0f;   // alone, and "(sen)" goes where the two do not fit
    const float want = p.measure(Face::Black, 19, guest_name_shown(c, m.name)).x;
    you_shown = m.is_me && want + 5.0f + p.measure(Face::Bold, 14, you).x <= row;
    name_w = you_shown ? want + 1.0f : row;
  }
  const std::string name = p.fit(guest_name_shown(c, m.name), Face::Black, 19, name_w);
  const float nw = p.measure(Face::Black, 19, name).x;
  const float yw = you_shown ? p.measure(Face::Bold, 14, you).x : 0.0f;
  const float gap = you_shown ? 5.0f : 0.0f;
  // [3.6 A-ODA-EKRAN] a short card's name shares its row with the seat badge: a long own name ("Bomber2 (sen)", 800x600) started under it; it now starts after the badge
  const float nx = guest_row ? rect.x0 + 46 : short_card && !(c.f.mobile_small() && show_portrait) ? std::max(rect.cx() - (nw + gap + yw) / 2, rect.x0 + 40.0f) : rect.cx() - (nw + gap + yw) / 2;
  p.text(ImVec2(nx, ny), Align::LeftCenter, Face::Black, 19, col::kText, name);
  if (you_shown) p.text(ImVec2(nx + nw + gap, ny + 1), Align::LeftCenter, Face::Bold, 14, rgb(154, 166, 209), you);
  const float chip_y = short_card ? ny + 26 : ny + 27;
  // [3.7 X-ODA H-248] a desktop card with no room for the portrait: the own name shares the crown's row, so the crown goes beside the chip
  // [3.7 Q-IOS5] a phone held sideways, a card with no room for the portrait: its name stands on the badge's row, where the crown would cover it
  // (the chip says "Kurucu"): no crown there
  const bool tiny = c.f.mobile_small() && rect.h() < 85.0f + 1.12f * 20.0f;
  if (m.is_host && !tiny) paint_crown(p, ImVec2(rect.x1 - 26, m.is_me && short_card && !show_portrait && !c.f.mobile_small() ? chip_y : rect.y0 + 24), col::kAccent);
  if (can_manage_seat(c, m)) {   // [3.5 ODA-AT] CO-8: "Yönet" where the own seat's state chip was (below the portrait and the name)
    const char* lbl = c.T("Yönet", "Manage");
    if (c.f.mobile_small() && compact) {   // a phone held sideways: the whole seat is the 48 pt target, the chip is the hint
      const Hit mh = hit(c, rect, "owner_manage");
      chip(c, ImVec2(rect.cx(), chip_y), lbl, mh.hovered || mh.focused ? col::kText : col::kAccentTop, mh.hovered || mh.focused ? col::kRowHover : col::kChipYellowBg,
           Icon::Chevron);
      if (mh.focused) focus_ring(c, rect, 18);
      if (mh.clicked) open_owner_card(c);
    } else {
      const float bh = short_card ? 26.0f : 30.0f;
      const float bw = std::min(rect.w() - 24, p.measure(Face::Bold, 15, lbl).x + 40);
      if (button(c, Rect::center_size(ImVec2(rect.cx(), chip_y), bw, bh), "owner_manage", Btn::Nav, std::nullopt, lbl, 15).clicked) open_owner_card(c);
    }
  } else {
    chip(c, ImVec2(rect.cx(), chip_y), ss.text, ss.fg, ss.bg, ss.icon, rect.w() - 8);
  }
  // the device line on the own card only (the lobby carries no input kind for the others yet; NotOda)
  if (m.is_me && chip_y + 30 < rect.y1 - 8) {
    const bool pad = c.in.input.pads_connected > 0 || pad_only(c.in.platform);   // [3.5 PS4-12] a PS4 has no keyboard line
    const char* t = pad ? c.T("Kontrolcü", "Pad") : c.T("Klavye", "Keyboard");
    const float tw = p.measure(Face::Bold, 14, t).x;
    const float x = rect.cx() - (tw + 22) / 2;
    const float yy = std::max(rect.y1 - 20, chip_y + 26);
    paint_icon(p, ImVec2(x + 8, yy), pad ? Icon::Gamepad : Icon::Keyboard, 15, col::kMuted);
    p.text(ImVec2(x + 22, yy), Align::LeftCenter, Face::Bold, 14, col::kMuted, t);
  }
  if (m.owner_slot >= 0 && chip_y + 30 < rect.y1 - 8) {   // [v22-party] whose device it plays on
    const UiRoom& room = c.in.room;
    const int os = std::clamp(m.owner_slot, 0, kMaxPlayers - 1);
    std::string t;
    if (os == room.my_slot) {
      t = c.T("Bu cihazdan", "From this device");
    } else {
      const std::string owner = guest_name_shown(c, room.members[size_t(os)].name);   // [3.7 T-CILA4] ruling 317
      t = lang_is_en(c) ? "Same device as " + owner : owner + " ile aynı cihazda";
    }
    t = p.fit(t, Face::Bold, 14, rect.w() - 40);
    const float tw = p.measure(Face::Bold, 14, t).x;
    const float x = rect.cx() - (tw + 22) / 2;
    // [v3.1 B11HINT] this device's own local guest, while the X is there too: the pad's minus (back) takes it out. A second
    // line under the device line (which moves up by one line); any card too short for it (the 800x600 layout) keeps the
    // device line alone.
    const bool rm_hint = os == room.my_slot && !m.is_me && !in_game && !room.local_edit_busy && chip_y + 52 <= rect.y1 - 6;
    const float yy = rm_hint ? rect.y1 - 38 : std::max(rect.y1 - 20, chip_y + 26);
    paint_icon(p, ImVec2(x + 8, yy), Icon::Gamepad, 15, col::kMuted);
    p.text(ImVec2(x + 22, yy), Align::LeftCenter, Face::Bold, 14, col::kMuted, t);
    if (rm_hint) {
      const std::string chip = select_name(c.in, c.lang);
      if (chip != "\xE2\x88\x92") {   // [3.5 PS4-12] {PAD}; [3.7 Y-MOBIL] a PlayStation pad's SHARE / CREATE / SELECT; [3.7 Q-KOL] an Xbox pad's VIEW / BACK
        paint_hint_centered(p, ImVec2(rect.cx(), yy + 19), Face::Bold, 13.5f, col::kFocus, c.lang == Lang::En ? chip + ": remove" : chip + ": çıkar", rect.w() - 40);
      } else {
        const std::string hint = p.fit(c.T("− çıkar", "− remove"), Face::Bold, 13.5f, rect.w() - 40);
        p.text(ImVec2(rect.cx(), yy + 19), Align::CenterCenter, Face::Bold, 13.5f, col::kFocus, hint);
      }
    }
    return;
  }
  if (m.rtt_ms > 0 && !compact && chip_y + 30 < rect.y1 - 8 && !m.is_me) {
    char ms[24];
    std::snprintf(ms, sizeof ms, "%d ms", m.rtt_ms);
    const float yy = std::max(rect.y1 - 20, chip_y + 26);
    p.circle_filled(ImVec2(rect.cx() - p.measure(Face::Bold, 13, ms).x / 2 - 10, yy), 4, rtt_color(float(m.rtt_ms)));
    p.text(ImVec2(rect.cx() + 2, yy), Align::CenterCenter, Face::Bold, 13, col::kMuted, ms);
  }
}

void info_panel(Ctx& c, const Rect& rect, const std::string& title, const std::string& sub, std::optional<ImU32> dot, bool spin, ImU32 border) {
  const Painter& p = c.p;
  p.rect_filled(rect, 22, col::kPanel);
  p.rect_stroke(rect, 22, 2, border);
  float x = rect.x0 + 22;
  if (dot) {
    p.circle_filled(ImVec2(x + 10, rect.cy()), 13, with_alpha(*dot, 0.25f));
    p.circle_filled(ImVec2(x + 10, rect.cy()), 8, *dot);
    x += 34;
  }
  if (spin) {
    paint_spinner(p, ImVec2(x + 13, rect.cy()), 12, c.time(), col::kAccent);
    x += 40;
  }
  const float tw = rect.x1 - x - 16;
  // title + sub centred as a block; a sub that does not fit in two lines (compact bar) is cut to one
  float sub_h = p.block_height(sub, Face::Bold, 15, tw, 19);
  const bool one_line = 24 + sub_h > rect.h() - 10;
  if (one_line) sub_h = 19;
  const float top = rect.cy() - (24 + sub_h) / 2;
  p.text(ImVec2(x, top + 11), Align::LeftCenter, Face::Black, 18, col::kText, p.fit(title, Face::Black, 18, tw));
  if (one_line) p.text(ImVec2(x, top + 24), Align::LeftTop, Face::Bold, 15, col::kMuted, p.fit(sub, Face::Bold, 15, tw));
  else p.text_block(ImVec2(x, top + 24), sub, Face::Bold, 15, col::kMuted, tw, false, 19);
}

// [3.6 A-ODA-EKRAN] H-001: a window too short for the card even without its explanation line (the PS4's 960x540): the bar's own status panel
// (spinner, the progress title, the line) with "Vazgeç" beside it, in the row where the bar and the chat stand
void returning_strip(Ctx& c, const Rect& area) {
  const UiProblem& pr = *c.in.problem;
  const float bw = std::min(area.w() * 0.34f, 220.0f);
  info_panel(c, Rect{area.x0, area.y0, area.x1 - bw - 14, area.y1}, c.T(pr.title), c.T(pr.action), std::nullopt, true, col::kPanelBorder);
  const Rect br = Rect::center_size(ImVec2(area.x1 - bw / 2, area.cy()), bw, std::min(56.0f, area.h()));
  if (button(c, br, "recheck", Btn::Outline, Icon::Retry, c.T(pr.recheck_label), 19, true).clicked) c.emit(UiActionKind::RejoinGiveUp);
}

void ready_toggle(Ctx& c, const Rect& rect, bool ready, bool default_focus) {
  const Painter& p = c.p;
  const Hit h = hit(c, rect, "ready", true, default_focus);
  p.rect_filled(rect, 18, ready ? col::kChipYellowBg : (h.hovered ? col::kRowHover : col::kPanelSolid));
  p.rect_stroke(rect, 18, 3, col::kAccent);
  const Rect bx = Rect::xywh(rect.x0 + 16, rect.cy() - 17, 34, 34);
  if (ready) {
    p.rect_filled(bx, 9, col::kAccent);
    paint_icon(p, bx.center(), Icon::Check, 20, col::kOnAccent);
  } else {
    p.rect_stroke(bx, 9, 3, col::kAccent);
  }
  const char* t1 = ready ? c.T("Hazırsın", "Ready") : c.T("Hazırım", "I'm ready");
  const char* t2 = ready ? c.T("Geri al", "Undo") : c.T("Herkes görür", "Everyone sees it");
  p.text(ImVec2(bx.x1 + 14, rect.cy() - 9), Align::LeftCenter, Face::Black, 18, ready ? col::kAccentTop : col::kText, t1);
  p.text(ImVec2(bx.x1 + 14, rect.cy() + 12), Align::LeftCenter, Face::Bold, 13.5f, col::kSoft, t2);
  if (h.focused) focus_ring(c, rect, 18);
  if (h.clicked) c.emit(UiActionKind::SetReady, ready ? 0 : 1);
}

// [v3 T2] ruling 69 F2: the room changed hands -- the new owner, or the match that ended because its host left. A strip
// above the seats (like the inline problem card); returns its height (0 = none).
float room_notice(Ctx& c, ImVec2 tl, float w) {
  const UiRoom::Notice& n = c.in.room.notice;
  if (n.kind == UiRoom::NoticeKind::None) return 0;
  const Painter& p = c.p;
  std::string text;
  if (n.kind == UiRoom::NoticeKind::OwnerChanged) {
    text = n.me ? c.T("Oda sahibi artık sensin. Yeni oyunu sen başlatırsın.", "You own the room now. You start the next game.")
                : (lang_is_en(c) ? "The room owner is now " + guest_name_en(n.name) + ". They start the next game."
                                 : "Oda sahibi artık " + n.name + ". Yeni oyunu o başlatır.");
  } else if (n.kind == UiRoom::NoticeKind::MatchDropped) {   // [LDN-KART] LK-8 (approved 6 Dec 2026)
    text = c.T("Oyundan düştün.", "You dropped from the game.");
  } else if (n.me) {
    text = c.T("Oyun bitti: host ayrıldı. Yeni oyunu sen başlatırsın.", "Game over: the host left. You start the next game.");
  } else if (n.name.empty()) {
    text = c.T("Oyun bitti: host ayrıldı.", "Game over: the host left.");
  } else {
    text = lang_is_en(c) ? "Game over: the host left. " + guest_name_en(n.name) + " starts the next game."
                         : "Oyun bitti: host ayrıldı. Yeni oyunu " + n.name + " başlatır.";
  }
  const bool over = n.kind != UiRoom::NoticeKind::OwnerChanged;
  // [3.6 J-CILA-UI] a notice that does not fit one line wraps to two (the strip grows 46 -> 66) instead of ending in "…" on a phone
  // ("Oda sahibi artık sensin. Yeni oyunu sen başl…")
  const float tw = w - 66;
  const bool two = p.measure(Face::Bold, 16, text).x > tw && p.block_height(text, Face::Bold, 16, tw, 20) <= 40.5f;
  const float h = two ? 66.0f : 46.0f;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r, 14, over ? col::kChipYellowBg : col::kChipBlueBg);
  p.rect_stroke(r, 14, 2, over ? col::kAccent : col::kPanelBorder);
  paint_crown(p, ImVec2(r.x0 + 26, r.cy()), over ? col::kAccent : col::kAccentTop);
  if (two) p.text_block(ImVec2(r.x0 + 50, r.cy() - 20), text, Face::Bold, 16, col::kText, tw, false, 20);
  else p.text(ImVec2(r.x0 + 50, r.cy()), Align::LeftCenter, Face::Bold, 16, col::kText, p.fit(text, Face::Bold, 16, tw));
  return h;
}

int member_count(const UiRoom& room);
// [3.6 I-EKRAN] the start bar's content (desktop wide, desktop narrow, phone): which control, its texts and enabled flag
struct RoomBarView {
  enum class Kind { Out, Booting, Host, Guest } kind = Kind::Guest;
  std::string boot_title, boot_sub, boot_sub_short;   // the booting card (the short line where the card has one row of room)
  bool go_enabled = false;                            // OYUNA BAŞLA can be pressed
  std::string go_label;                               // OYUNA BAŞLA / AÇILIYOR…
  std::string title, sub;                             // the card beside the control (host / guest)
  std::string line;                                   // the one paragraph under the control (the narrow window)
  bool me_ready = false;
};
RoomBarView room_bar_view(const Ctx& c) {
  const UiRoom& room = c.in.room;
  RoomBarView v;
  if (room_out(c)) {   // [3.5 DONUS-DUGME]
    v.kind = RoomBarView::Kind::Out;
    return v;
  }
  if (c.in.state == AppState::Booting || room.phase == RoomPhase::InMatch) {
    v.kind = RoomBarView::Kind::Booting;
    v.boot_title = c.in.boot.phase.empty() ? std::string(c.T("Açılıyor…", "Starting…")) : c.T(c.in.boot.phase);
    v.boot_sub = c.T("Oyun bu pencerede açılıyor; bitince buraya dönersin.", "The game opens in this window; you return here when it ends.");
    v.boot_sub_short = c.T("Oyun bu pencerede açılıyor.", "The game opens in this window.");
    return v;
  }
  std::string host_name = room.host_name;
  for (const UiMember& m : room.members) {
    if (m.present && m.is_host && host_name.empty()) host_name = m.name;
  }
  const int n = member_count(room);
  if (room.i_am_host) {
    v.kind = RoomBarView::Kind::Host;
    const bool starting = room.phase == RoomPhase::Starting;
    const bool enough = room.start_enabled && n >= 2;
    v.go_enabled = enough && !starting;
    v.go_label = starting ? c.T("AÇILIYOR…", "STARTING…") : c.T("OYUNA BAŞLA", "START GAME");
    if (n >= 2) {
      v.title = c.T("Herkes gelince oyunu başlat.", "Start the game when everyone is here.");
      v.sub = c.T("Oyun herkeste aynı anda açılır. Harita ve kuralları oyunun içinde birlikte seçersiniz.",
                  "The game opens for everyone at once. You choose the stage and rules together in the game.");
    } else {
      v.title = c.T("Arkadaşlarını bekle · en az 2 kişi", "Wait for your friends · at least 2");
      v.sub = c.T("Odan listede görünüyor. Biri katılınca düğme açılır.", "Your room is in the list. The button opens when someone joins.");
    }
    v.line = enough ? c.T("Oyun herkeste aynı anda açılır. Harita ve kuralları oyunun içinde seçersiniz.",
                          "The game opens for everyone at once. You choose stage and rules in the game.")
                    : c.T("Arkadaşlarını bekle · en az 2 kişi. Biri katılınca düğme açılır.",
                          "Wait for friends · at least 2. The button opens when someone joins.");
  } else {
    v.kind = RoomBarView::Kind::Guest;
    v.me_ready = room.members[size_t(std::clamp(room.my_slot, 0, 7))].ready;
    v.title = c.T("Odayı kuranın başlatması bekleniyor…", "Waiting for the host to start…");
    v.sub = host_name + " " + c.T("başlatınca oyun sende kendiliğinden açılır.", "starts it and the game opens for you by itself.");
    v.line = std::string(c.T("Odayı kuranın başlatması bekleniyor.", "Waiting for the host to start.")) + " " + host_name + " " +
             c.T("başlatınca oyun sende kendiliğinden açılır.", "starts it and the game opens for you by itself.");
  }
  return v;
}
void room_start(Ctx& c, const RoomBarView& v) {
  if (v.go_enabled) c.emit(UiActionKind::StartMatch);
}

// [3.6 I-EKRAN] the delay ceiling and its advice ([v3.1 LCAP + B10], rulings 93, 101), for both layouts
struct LcapView {
  bool shown = false;
  std::string label;            // Gecikme tavanı
  int l_max = 0, hi = 0;
  bool can_edit = false;
  std::string fixed;            // "83 ms" (a member who cannot change it)
  std::string server_max;       // "Sunucu en çok N ms izin veriyor" (the owner, when the server caps it)
  std::string live;             // the live recommendation from the members' round trips
  bool raise = false;           // [3.6 C-ISTEK] ... and the owner's ceiling is below it: drawn bright (the text says so)
  bool adv = false;             // the server sent a summary of the last match
  std::string last;             // its text
  // [3.7 X-ODA H-242] where room for one line only: the live advice wins (the "raise the ceiling" hint was lost whenever a last match
  // existed); the last match's line then goes on its own line under it, so both can be read
  const std::string& first() const { return live.empty() ? last : live; }
  const std::string& second() const {
    static const std::string none;
    return adv && !live.empty() ? last : none;
  }
};
LcapView lcap_view(const Ctx& c) {
  const UiRoom::Lcap& lc = c.in.room.lcap;
  LcapView v;
  if (!lc.present || c.in.room.rehome.active) return v;
  v.shown = true;
  v.label = c.T("Gecikme tavanı", "Delay ceiling");
  v.l_max = lc.l_max;
  v.hi = std::clamp(lc.bound, kUiLcapMin, kUiLcapMax);
  v.can_edit = lc.can_edit;
  char ms[24];
  std::snprintf(ms, sizeof ms, "%d ms", lcap_shown_ms(lc.l_max));
  v.fixed = ms;
  if (lc.can_edit && v.hi < 9) {
    char b[80];
    std::snprintf(b, sizeof b, c.T("Sunucu en çok %d ms izin veriyor", "The server allows at most %d ms"), lcap_shown_ms(v.hi));
    v.server_max = b;
  }
  if (!lc.live_text.empty()) v.live = c.T(lc.live_text);
  if (lc.can_edit) {   // [3.6 C-ISTEK, H-141] only the owner can raise it: his line carries his ceiling when it is below the advice
    const UiText hint = ui_lcap_raise_text(lc.live_l, lc.l_max, lc.bound);
    if (!hint.empty()) {
      v.live = c.T(hint);
      v.raise = true;
    }
  }
  v.adv = lc.last.present;
  if (v.adv) v.last = c.T(lc.last.text);
  return v;
}

// [3.6 C-PAY-ODA] the room's "Yetişme payı" row of the ceiling strip (both layouts): the label, then the owner's five cells (outside a
// match) or the choice as text (a member, or during a match); "Oyuncu" = every member its own Gelişmiş value
constexpr float kCushRowH = 44.0f;      // one line: the label, then the cells (or the choice as text)
constexpr float kCushRowHT = 62.0f;     // one line on a touch screen (the mobile room: phones and tablets): 48 dp cells
constexpr float kCushRowH2 = 92.0f;     // two lines where one cannot hold the label and the five cells whole (48 dp cells)
// `touch`: the mobile room (phones, tablets): every cell at least 48 dp wide and tall
static float room_cush_need(const Ctx& c, bool touch) {
  const float need = room_cush_cells_need(c);
  if (!touch) return need;
  return std::max(need, 10.0f + 5 * kMinTouch + std::max(0.0f, c.p.measure(Face::Bold, 15.5f, room_cush_value(c, -1)).x + 14.0f - kMinTouch));
}
static bool room_cush_one_line(const Ctx& c, float w, float label_size, bool touch) {
  if (!c.in.room.lcap.can_edit) return true;
  return c.p.measure(Face::Bold, label_size, room_cush_label(c)).x + 12.0f + room_cush_need(c, touch) <= w;
}
float room_cush_row_h(const Ctx& c, float w, float label_size, bool touch) {
  if (!room_cush_one_line(c, w, label_size, touch)) return kCushRowH2;
  return touch && c.in.room.lcap.can_edit ? kCushRowHT : kCushRowH;
}
// `r`: the row (room_cush_row_h(c, r.w(), label_size, touch) - 4 high)
void room_cush_strip_row(Ctx& c, const Rect& r, float label_size, bool touch) {
  const Painter& p = c.p;
  const UiRoom::Lcap& lc = c.in.room.lcap;
  if (!room_cush_one_line(c, r.w(), label_size, touch)) {   // the label above, the cells across the whole row
    p.text(ImVec2(r.x0, r.y0 + 12), Align::LeftCenter, Face::Bold, label_size, col::kMuted,
           p.fit(room_cush_label(c), Face::Bold, label_size, r.w()));
    room_cush_cells(c, Rect::xywh(r.x0, r.y1 - 60, r.w(), 58), "room", lc.cush, 1, true);
    return;
  }
  const float need = room_cush_need(c, touch);
  // [3.7 X-KONSOL H-268] the cells take what the label leaves, never more: "Catch-up margin" read "Catch-up ma…" in the narrow strip
  const float label_room = r.w() - p.measure(Face::Bold, label_size, room_cush_label(c)).x - 13.0f;
  const float cells_w = std::max(need, std::min({r.w() * 0.62f, c.f.narrow ? 250.0f : 290.0f, label_room}));
  const Rect lr = p.text(ImVec2(r.x0, r.cy()), Align::LeftCenter, Face::Bold, label_size, col::kMuted,
                         p.fit(room_cush_label(c), Face::Bold, label_size, r.w() - (lc.can_edit ? cells_w + 12 : 80.0f)));
  if (lc.can_edit) {
    const float ch = touch ? 58.0f : 36.0f;
    room_cush_cells(c, Rect::xywh(lr.x1 + 12, r.cy() - ch / 2, std::min(cells_w, r.x1 - lr.x1 - 12), ch), "room", lc.cush, 1, touch);
  } else {
    p.text(ImVec2(lr.x1 + 12, r.cy()), Align::LeftCenter, Face::Black, 17, col::kText, room_cush_value(c, lc.cush));
  }
}

// [3.6 TURBO-BOMBA] the room's "Turbo bomba" row under "Yetişme payı" (both layouts): the owner's switch outside a match, else the
// choice as text
static float room_turbo_row_h(bool touch) { return touch ? 52.0f : 42.0f; }
// `r`: the row (room_turbo_row_h(touch) - 4 high)
static void room_turbo_strip_row(Ctx& c, const Rect& r, float label_size) {
  const Painter& p = c.p;
  const UiRoom::Lcap& lc = c.in.room.lcap;
  if (lc.can_edit) {
    turbo_toggle(c, Rect{r.x0 - 10, r.y0, r.x1, r.y1}, "room", lc.turbo != 0, 1);
    return;
  }
  const Rect lr = p.text(ImVec2(r.x0, r.cy()), Align::LeftCenter, Face::Bold, label_size, col::kMuted, p.fit(turbo_label(c), Face::Bold, label_size, r.w() - 90));
  p.text(ImVec2(lr.x1 + 12, r.cy()), Align::LeftCenter, Face::Black, 17, lc.turbo != 0 ? col::kText : col::kSoft, turbo_value(c, lc.turbo != 0));
}

// the chat toggle's label: "Sohbet" and the unread count
std::string chat_toggle_label(const Ctx& c) {
  const size_t unread = c.in.room.chat.size() > state().chat_seen ? c.in.room.chat.size() - state().chat_seen : 0;
  std::string lbl = c.T("Sohbet", "Chat");
  if (unread > 0) lbl += "  " + std::to_string(unread);
  return lbl;
}
const char* weak_text(const Ctx& c) { return c.T("Bağlantı zayıf, yeniden deneniyor…", "Weak connection, retrying…"); }

// [v3.1 LCAP + B10] rulings 93, 101: the room's key-delay ceiling (the owner's stepper until the match starts), the
// live recommendation from the members' round trips and the server's summary of the last match, for everybody in the
// room. A strip above the seats; returns its height. An older server (no lcap): nothing, the room as in 3.0 (its fixed
// 83 ms). The narrow layout keeps one row: the stepper and the last match's line (else the live one).
float room_lcap_strip(Ctx& c, ImVec2 tl, float w) {
  const LcapView v = lcap_view(c);   // [3.6 I-EKRAN] (the callers leave it out while the room moves)
  if (!c.in.room.lcap.present) return 0;
  const Painter& p = c.p;
  const bool one_row = c.f.narrow;
  const bool adv = v.adv;
  // [3.6 C-PAY-ODA] the room's "Yetişme payı": one more row under the ceiling, or (the narrow window, where the seats have no height to
  // spare) at the right end of the ceiling's own row, the advice taking what is left
  const float cush_w = one_row ? p.measure(Face::Bold, 14.0f, room_cush_label(c)).x + 13.0f +
                                     (c.in.room.lcap.can_edit ? room_cush_cells_need(c) : 80.0f)
                               : 0.0f;
  const float cush_h = one_row ? 0.0f : room_cush_row_h(c, w - 28, 15.0f, false);
  const float turbo_h = room_turbo_row_h(false);   // [3.6 TURBO-BOMBA] one more row at the bottom of the strip (both layouts)
  // [3.7 X-ODA H-242/H-220] the narrow window: the live advice in the ceiling's row, the last match's line in the empty middle of the
  // "Turbo bomba" row (the strip is no taller: the seats have no height to give); alone it goes there too when the room left in the
  // ceiling's row would cut it. The wide layout's own row takes a second line before it is cut.
  const float x = tl.x + 14;
  const float label_w = p.measure(Face::Bold, one_row ? 14.0f : 15.0f, v.label).x;
  const float stepper_right = x + label_w + 12 + (v.can_edit ? lcap_stepper_w(c) : 70.0f) + 12;
  const float row_tw = tl.x + w - stepper_right - 14 - cush_w - 12;   // one_row: left of "Yetişme payı"
  const bool last_below = adv && (!one_row || !v.live.empty() || p.block_height(v.last, Face::Bold, 13, row_tw, 15.0f) > 2.0f * 15.0f + 1.0f);
  const bool last_two = last_below && !one_row && p.block_height(v.last, Face::Bold, 14, w - 28, 18.0f) > 18.0f + 1.0f;
  const float h0 = one_row ? 46.0f : 5 + 36 + (last_below ? 26.0f : 0.0f) + (last_two ? 18.0f : 0.0f) + 6;
  const float h = h0 + cush_h + turbo_h;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r, 14, col::kRow);
  p.rect_stroke(r, 14, 2, col::kPanelBorder);
  if (one_row) room_cush_strip_row(c, Rect::xywh(r.x1 - 14 - cush_w, r.y0 + 4, cush_w, 46.0f - 8), 14.0f, false);
  else room_cush_strip_row(c, Rect::xywh(r.x0 + 14, r.y0 + h0 - 2, w - 28, cush_h - 4), 15.0f, false);
  room_turbo_strip_row(c, Rect::xywh(r.x0 + 14, r.y1 - turbo_h, w - 28, turbo_h - 4), one_row ? 14.0f : 15.0f);   // [3.6 TURBO-BOMBA]
  const float row_cy = r.y0 + 5 + 18;
  const Rect lr = p.text(ImVec2(x, row_cy), Align::LeftCenter, Face::Bold, one_row ? 14.0f : 15.0f, col::kMuted, v.label);
  const float sx = lr.x1 + 12;
  lcap_stepper(c, Rect::xywh(sx, row_cy - 18, lcap_stepper_w(c), 36), "room", v.l_max, kUiLcapMin, v.hi, v.can_edit, 1);
  float nx = sx + (v.can_edit ? lcap_stepper_w(c) : 70.0f) + 12;
  auto last_row = [&](float top) {   // the wide layout: the last match's line across the strip, two lines at most
    if (!last_two) {
      p.text(ImVec2(x, top + 9), Align::LeftCenter, Face::Bold, 14, col::kText, p.fit(v.last, Face::Bold, 14, w - 28));
      return;
    }
    std::string two = v.last;
    if (p.block_height(two, Face::Bold, 14, w - 28, 18.0f) > 2.0f * 18.0f + 1.0f) two = p.fit(v.last, Face::Bold, 14, (w - 28) * 1.85f);
    p.text_block(ImVec2(x, top), two, Face::Bold, 14, col::kText, w - 28, false, 18.0f);
  };
  if (one_row) {
    if (last_below) {   // between "Turbo bomba" (and its value) on the left and the toggle on the right
      const float x0 = x + p.measure(Face::Bold, 14.0f, turbo_label(c)).x + (v.can_edit ? 24.0f : 80.0f);
      const float mw = r.x1 - 14 - 70 - x0;
      const float cy = r.y1 - turbo_h + (turbo_h - 4) / 2;
      if (p.measure(Face::Bold, 13.0f, v.last).x <= mw) {
        p.text(ImVec2(x0, cy), Align::LeftCenter, Face::Bold, 13, col::kText, v.last);
      } else {
        std::string two = v.last;
        if (p.block_height(two, Face::Bold, 13, mw, 15.0f) > 2.0f * 15.0f + 1.0f) two = p.fit(v.last, Face::Bold, 13, mw * 1.85f);
        p.text_block(ImVec2(x0, cy - 15), two, Face::Bold, 13, col::kText, mw, false, 15.0f);
      }
    }
    const std::string& t = v.live.empty() ? (last_below ? v.live : v.last) : v.live;
    const bool bright = v.live.empty() || v.raise;
    if (!t.empty() && nx < r.x1 - 60 - cush_w - 12) {
      const float tw = r.x1 - nx - 14 - cush_w - 12;   // [3.6 C-PAY-ODA] left of "Yetişme payı"
      // [W5-CILAUI] LCAP-4: a line that does not fit goes on two (13 points) in the same strip, so the cut-off end ("Öneri: N ms")
      // shows; only what two lines cannot hold is cut with "…"
      if (p.measure(Face::Bold, 13.5f, t).x <= tw) {
        p.text(ImVec2(nx, row_cy), Align::LeftCenter, Face::Bold, 13.5f, bright ? col::kText : col::kSoft, t);
      } else {
        const float lh2 = 15.0f;
        const float top = row_cy - lh2;   // two lines centred on the ceiling's row
        std::string two = t;
        if (p.block_height(two, Face::Bold, 13, tw, lh2) > 2.0f * lh2 + 1.0f) two = p.fit(t, Face::Bold, 13, tw * 1.85f);   // never a third line
        p.text_block(ImVec2(nx, top), two, Face::Bold, 13, bright ? col::kText : col::kSoft, tw, false, lh2);
      }
    }
    return h;
  }
  if (!v.server_max.empty()) {
    const Rect br = p.text(ImVec2(nx, row_cy), Align::LeftCenter, Face::Bold, 13, col::kFaint, p.fit(v.server_max, Face::Bold, 13, r.x1 - nx - 14));
    nx = br.x1 + 12;
  }
  if (!v.live.empty() && nx < r.x1 - 60) {
    const std::string lt = p.fit(v.live, Face::Bold, 14, r.x1 - nx - 14);
    p.text(ImVec2(r.x1 - 14, row_cy), Align::RightCenter, Face::Bold, 14, v.raise ? col::kText : col::kSoft, lt);
  }
  if (adv) last_row(r.y0 + 5 + 36 + 5);
  return h;
}

// [3.7 X-KONSOL H-268, XO-1] the same strip where the window is too short for two rows of it above two rows of seats (960x540): the ceiling,
// "Yetişme payı" and "Turbo bomba" in one row, one line of advice under them; with both, the live advice goes beside them (two lines).
// `draw` false: the height only. 0: no strip, or the window is not wide enough for the one row (the ordinary strip then)
static float room_lcap_flat(Ctx& c, ImVec2 tl, float w, bool draw) {
  const LcapView v = lcap_view(c);
  if (!v.shown) return 0;
  const Painter& p = c.p;
  const UiRoom::Lcap& lc = c.in.room.lcap;
  const float ls = 14.0f, gap = 14.0f, row = 46.0f, line = 20.0f;
  const float x0 = tl.x + 14, x1 = tl.x + w - 14;
  const float ceil_w = p.measure(Face::Bold, ls, v.label).x + 12 + (v.can_edit ? lcap_stepper_w(c) : 70.0f);
  const float cush_w = p.measure(Face::Bold, ls, room_cush_label(c)).x + 13.0f + (lc.can_edit ? room_cush_cells_need(c) : 80.0f);
  const float turbo_w = p.measure(Face::Bold, ls, turbo_label(c)).x + (lc.can_edit ? 24.0f + 54.0f : 90.0f);
  const float rest = (x1 - x0) - ceil_w - cush_w - turbo_w - 3 * gap;
  if (rest < -gap) return 0;
  std::string beside, below[2];
  int n = 0;
  if (!v.live.empty()) {
    if (v.adv && rest >= 90.0f && p.block_height(v.live, Face::Bold, 13, rest, 15.0f) <= 31.0f) beside = v.live;
    else below[n++] = v.live;
  }
  if (v.adv) below[n++] = v.last;
  const float h = row + float(n) * line + (n ? 4.0f : 0.0f);
  if (!draw) return h;
  const Rect r = Rect::xywh(tl.x, tl.y, w, h);
  p.rect_filled(r, 14, col::kRow);
  p.rect_stroke(r, 14, 2, col::kPanelBorder);
  const float cy = r.y0 + row / 2;
  const Rect lr = p.text(ImVec2(x0, cy), Align::LeftCenter, Face::Bold, ls, col::kMuted, v.label);
  lcap_stepper(c, Rect::xywh(lr.x1 + 12, cy - 18, lcap_stepper_w(c), 36), "room", v.l_max, kUiLcapMin, v.hi, v.can_edit, 1);
  const float cx = x0 + ceil_w + gap;
  room_cush_strip_row(c, Rect::xywh(cx, cy - 19, cush_w, 38), ls, false);
  if (!beside.empty()) {
    const float bh = p.block_height(beside, Face::Bold, 13, rest, 15.0f);
    p.text_block(ImVec2(cx + cush_w + gap, cy - bh / 2), beside, Face::Bold, 13, v.raise ? col::kText : col::kSoft, rest, false, 15.0f);
  }
  room_turbo_strip_row(c, Rect::xywh(x1 - turbo_w, cy - 19, turbo_w, 38), ls);
  for (int i = 0; i < n; ++i) {
    const bool bright = v.raise || below[i] == v.last;
    p.text(ImVec2(x0, r.y0 + row + (float(i) + 0.5f) * line - 2), Align::LeftCenter, Face::Bold, 13, bright ? col::kText : col::kSoft,
           p.fit(below[i], Face::Bold, 13, x1 - x0));
  }
  return h;
}
// ... and what the ordinary strip takes in the narrow window (room_lcap_strip, one_row)
static float room_lcap_narrow_h(const Ctx& c) { return c.in.room.lcap.present ? 46.0f + room_turbo_row_h(false) : 0.0f; }

// [v3 T2] ruling 69 F2 S6: the LAN server is gone and the room moves to the successor's server. Over the seats and the
// start bar: what happened, who takes the room, how long it has been; the chat column and "Odadan çık" stay usable.
// [SEY-9] who watches this room: in the lobby the spectators' names ("İzleyenler: Ali, Veli"), during a match only their number. One
// line with the eye under the players header; 0 height (nothing drawn) while nobody watches.
// [3.7 P-LANCAST] (owner ruling 354) watching this LAN room over the internet, on top of the strip: the owner's switch
// "İnternetten izlenebilsin" (off by default; with the internet watchers' count while it is on), everybody else the badge
// "Bu oda internetten izlenebilir" while the room's server says so. Returns the height it took (0: nothing to show).
// [3.7 P-CILA H-412] never in a Switch local-play (LDN) room: CreateNetwork takes the console off the Wi-Fi, so the room has no
// internet and the cast could only fail (the same predicate as room_tag's "Lokal Oyun" mark; the Switch host also clears the flags).
static float cast_strip(Ctx& c, ImVec2 tl, float w) {
  const UiRoom& room = c.in.room;
  const Painter& p = c.p;
  if (c.in.platform.can_wireless && c.in.lan.wireless) return 0;
  if (room.cast_can) {
    const float rh = mobile_layout(c) ? 52.0f : 42.0f;
    const Rect r = Rect::xywh(tl.x - 10, tl.y, w + 10, rh - 4);
    const bool on = room.cast_on;
    const Hit h = hit(c, r, "cast_room");
    if (h.hovered || h.focused) p.rect_filled(r, 12, col::kRowHover);
    const float fs = c.f.narrow ? 14.0f : 15.0f;
    const float sw = 54, sh = 30;
    paint_icon(p, ImVec2(r.x0 + 21, r.cy()), Icon::Globe, 17, on ? col::kAccent : col::kMuted);
    std::string watching;
    if (on && room.cast_watchers > 0) {
      char b[48];
      std::snprintf(b, sizeof b, c.T("İzleyen: %d", "Watching: %d"), room.cast_watchers);
      watching = b;
    }
    const float ww = watching.empty() ? 0.0f : p.measure(Face::Bold, 13.5f, watching).x + 12;
    p.text(ImVec2(r.x0 + 38, r.cy()), Align::LeftCenter, Face::Bold, fs, on ? col::kText : col::kMuted,
           p.fit(c.T("İnternetten izlenebilsin", "Allow watching over the internet"), Face::Bold, fs, r.w() - 38 - sw - 14 - ww));
    const Rect pill = Rect::xywh(r.x1 - sw - 8, r.cy() - sh / 2, sw, sh);
    if (!watching.empty()) p.text(ImVec2(pill.x0 - 10, r.cy()), Align::RightCenter, Face::Bold, 13.5f, col::kSoft, watching);
    p.rect_filled(pill, sh / 2, on ? col::kAccent : col::kField);
    p.rect_stroke(pill, sh / 2, 2, on ? col::kAccent : col::kPanelBorder);
    p.circle_filled(ImVec2(on ? pill.x1 - sh / 2 : pill.x0 + sh / 2, pill.cy()), sh / 2 - 4, on ? col::kOnAccent : col::kSoft);
    if (h.focused) focus_ring(c, r, 12);
    if (h.clicked) c.emit(UiActionKind::SetRoomCast, on ? 0 : 1);
    return rh;
  }
  if (!room.cast_badge) return 0;
  paint_icon(p, ImVec2(tl.x + 11, tl.y + 12), Icon::Globe, 17, col::kAccent);
  p.text(ImVec2(tl.x + 28, tl.y + 12), Align::LeftCenter, Face::Bold, 14.5f, col::kText,
         p.fit(c.T("Bu oda internetten izlenebilir", "This room can be watched over the internet"), Face::Bold, 14.5f, w - 28));
  return 26;
}

float spectator_strip(Ctx& c, ImVec2 tl0, float w) {
  const UiRoom& room = c.in.room;
  const float cast_h = cast_strip(c, tl0, w);   // [3.7 P-LANCAST]
  const ImVec2 tl(tl0.x, tl0.y + cast_h);
  const int n = std::max(room.spectator_count, int(room.spectator_names.size()));
  if (n <= 0 && room.take_lines.empty()) return cast_h;
  const Painter& p = c.p;
  float h = 0;
  for (const UiText& tl_text : room.take_lines) {   // [BOT-1] who takes / took a computer player's seat
    const float y = tl.y + 12 + (n > 0 ? 26.0f : 0.0f) + h;
    paint_icon(p, ImVec2(tl.x + 11, y), Icon::Eye, 17, col::kSoft);
    p.text(ImVec2(tl.x + 28, y), Align::LeftCenter, Face::Bold, 14.5f, col::kSoft, p.fit(tl_text.get(c.lang), Face::Bold, 14.5f, w - 28));
    h += 26;
  }
  if (n <= 0) return cast_h + h;
  std::string t;
  const bool lobby = room.phase == RoomPhase::Lobby && c.in.state == AppState::Room;
  if (lobby && !room.spectator_names.empty()) {
    t = std::string(c.T("İzleyenler: ", "Watching: "));
    for (size_t i = 0; i < room.spectator_names.size(); ++i) t += (i ? ", " : "") + room.spectator_names[i];
  } else {
    char b[48];
    std::snprintf(b, sizeof b, c.T("İzleyen: %d", "Watching: %d"), n);
    t = b;
  }
  paint_icon(p, ImVec2(tl.x + 11, tl.y + 12), Icon::Eye, 17, col::kSoft);
  p.text(ImVec2(tl.x + 28, tl.y + 12), Align::LeftCenter, Face::Bold, 14.5f, col::kSoft, p.fit(t, Face::Bold, 14.5f, w - 28));
  return cast_h + 26 + h;
}

// the height the strip above takes in the desktop's window (kept beside it)
static float spectator_strip_h(const Ctx& c) {
  const UiRoom& room = c.in.room;
  const float cast_h = c.in.platform.can_wireless && c.in.lan.wireless ? 0.0f : room.cast_can ? 42.0f : room.cast_badge ? 26.0f : 0.0f;
  const bool n = room.spectator_count > 0 || !room.spectator_names.empty();
  return cast_h + 26.0f * float(room.take_lines.size() + (n ? 1 : 0));
}

void rehome_overlay(Ctx& c, const Rect& over) {
  const UiRoom::Rehome& rh = c.in.room.rehome;
  if (!rh.active) return;
  const Painter& p = c.p;
  p.rect_filled(over, 22, col::kDim);
  const float w = std::min(620.0f, over.w() - 40);
  const char* title = rh.room_moved ? c.T("Sunucu bir süre durdu", "The server stopped for a while")
                                    : c.T("Oda sunucusu kayboldu", "The room's server is gone");
  std::string line;
  // [3.6 J-CILA-UI] W11 F-2 family: "cihaz", not "bilgisayar" (the new owner can be a phone or a console). PROPOSAL, owner's wording pending
  if (rh.me) line = c.T("Oda bu cihaza taşınıyor…", "The room is moving to this device…");
  else if (rh.successor.empty()) line = c.T("Odayı alacak oyuncu aranıyor…", "Looking for a player to take the room…");
  else line = lang_is_en(c) ? "The room is moving to " + rh.successor + "…" : "Oda " + rh.successor + " oyuncusuna taşınıyor…";
  const std::string sub = c.T("Kaybolan sunucudaki oyun bitti. Oda hazır olunca yeni oyunu oda sahibi başlatır.",
                              "The game on the lost server is over. When the room is ready, its owner starts the next game.");
  // [3.6 J-CILA-UI] on a phone the card was cut and crowded ("The server stopped for…", the third line of the explanation over
  // "Attempt 2 · 24 s"): the title steps down (24 -> 18) and then wraps to two lines, the line steps down (19 -> 13), and the card
  // grows to hold the explanation. A desktop card (620 wide) is drawn exactly as before.
  const float tw = w - 100;
  float ts = 24.0f;
  while (ts > 18.0f && p.measure(Face::Display, ts, title).x > tw) ts -= 0.5f;
  const float tlh = ts * 1.2f;
  const bool title2 = p.measure(Face::Display, ts, title).x > tw;
  const float extra = title2 ? tlh : 0.0f;
  const float sub_h = p.block_height(sub, Face::Bold, 15, w - 60, 19);
  const float h = std::max(214.0f, 118.0f + extra + sub_h + 12.0f + 24.0f + 6.0f);
  const Rect card = Rect::center_size(over.center(), w, std::min(h, over.h() - 20));
  p.rect_filled(card, 24, col::kPanelSolid);
  p.rect_stroke(card, 24, 2, col::kAccent);
  paint_spinner(p, ImVec2(card.x0 + 44, card.y0 + 46), 15, c.time(), col::kAccent);
  if (title2) p.text_block(ImVec2(card.x0 + 76, card.y0 + 46 - tlh / 2), title, Face::Display, ts, col::kText, tw, false, tlh);
  else p.text(ImVec2(card.x0 + 76, card.y0 + 46), Align::LeftCenter, Face::Display, ts, col::kText, title);
  float ls = 19.0f;
  while (ls > 13.0f && p.measure(Face::Black, ls, line).x > w - 60) ls -= 0.5f;
  p.text(ImVec2(card.x0 + 30, card.y0 + 96 + extra), Align::LeftCenter, Face::Black, ls, col::kAccentTop, p.fit(line, Face::Black, ls, w - 60));
  p.text_block(ImVec2(card.x0 + 30, card.y0 + 118 + extra), sub, Face::Bold, 15, col::kSoft, w - 60, false, 19);
  char meta[96];
  const int secs = int(rh.seconds + 0.5f);
  if (lang_is_en(c)) std::snprintf(meta, sizeof meta, "Attempt %d · %d s", rh.attempt, secs);
  else std::snprintf(meta, sizeof meta, "Deneme %d · %d sn", rh.attempt, secs);
  p.text(ImVec2(card.x0 + 30, card.y1 - 24), Align::LeftCenter, Face::Bold, 14, col::kMuted, meta);
}

int member_count(const UiRoom& room) {
  int n = 0;
  for (const UiMember& m : room.members) n += m.present ? 1 : 0;
  return n;
}

// [3.5 CILA-SWNET L7-6] the room board's mark: "LAN" / "İnternet" as before, "Lokal Oyun" (the same words as the room list's badge, no
// new text) in a room of the Switch's local play. The Switch host keeps the LAN screen's selector on Kablosuz while the room is
// open (it goes back to Wi-Fi only when Ana ekran, Parti, İnternet, ... is entered, host/switch/ldn/ldn_ui.cpp resets_selector) and
// fills platform.can_wireless / lan.wireless every frame; other platforms never set them, so nothing changes there.
std::pair<Icon, std::string> room_tag(const Ctx& c, const UiRoom& room) {
  if (room.mode == RoomMode::Internet) return {Icon::Globe, std::string(c.T("İnternet", "Internet"))};
  if (c.in.platform.can_wireless && c.in.lan.wireless) return {Icon::Wifi, std::string(c.T("Lokal Oyun", "Local Play"))};
  return {Icon::Wifi, std::string("LAN")};
}

// [DPAD-1] D-01: a host whose "OYUNA BAŞLA" cannot be pressed yet (alone in the room, or already starting), or any member while the room moves
// (the bar is not drawn), has no default item on the
// button: the focus starts on "Gönder" (empty chat: A does nothing) when the chat is on screen, else on the back pill. Never on
// "Odadan çık" while the chat shows: one stray A would leave the room.
// [3.5 DONUS-DUGME] ruling 269: this device's own game ended while the room's game goes on (it left, was dropped, HOME): the bar is
// not the "opening" status then. ONE red button "Oyuna dön" where the return is possible, else a quiet status; never a card.

void out_bar(Ctx& c, const Rect& r, float size) {
  if (c.in.room.can_return) {
    if (button(c, r, "rejoin_go", Btn::Danger, Icon::Play, c.T("Oyuna dön", "Back to the game"), size, true).clicked) c.emit(UiActionKind::RejoinMatch);
  } else if (c.in.room.can_take) {   // [3.7 X-GIRIS H-125] the match started without this device: a free seat in it
    if (button(c, r, "left_out_take", Btn::Go, Icon::Play, c.T("Oyuna katıl", "Join the game"), size, true).clicked) c.emit(UiActionKind::LeftOutGo, 1);
  } else if (c.in.room.can_watch) {
    if (button(c, r, "left_out_watch", Btn::Yellow, Icon::Eye, c.T("İzle", "Watch"), size, true).clicked) c.emit(UiActionKind::LeftOutGo, 0);
  } else {
    info_panel(c, r, c.T("Oyun sürüyor", "The game is going on"), c.T("Bitince odaya dönersin.", "You come back here when it ends."), std::nullopt, false,
               col::kPanelBorder);
  }
}

bool room_start_waits(const Ctx& c) {
  const UiRoom& room = c.in.room;
  if (room_out(c)) return false;   // [3.5 DONUS-DUGME] the red button (or the quiet status) is the bar
  if (c.in.state == AppState::Booting || room.phase == RoomPhase::InMatch) return false;
  if (room.rehome.active) return true;   // the room moves to a new server: the bar (and its default item) is not drawn, host or guest
  if (!room.i_am_host) return false;
  return !(room.start_enabled && member_count(room) >= 2 && room.phase != RoomPhase::Starting);
}

void room_bar(Ctx& c, const Rect& bar, bool narrow) {
  const Painter& p = c.p;
  const RoomBarView v = room_bar_view(c);   // [3.6 I-EKRAN] the content; this function only places it
  using K = RoomBarView::Kind;
  if (v.kind == K::Out) {   // [3.5 DONUS-DUGME]
    if (narrow) out_bar(c, Rect::xywh(bar.x0, bar.y0, bar.w(), 76), 34);
    else {
      const float w = std::min(bar.w(), 460.0f);
      out_bar(c, Rect::xywh(bar.cx() - w / 2, bar.y0, w, bar.h()), 38);
    }
    return;
  }
  if (narrow) {
    const Rect go = Rect::xywh(bar.x0, bar.y0, bar.w(), std::min(76.0f, bar.h()));
    // [3.7 X-KONSOL H-268] a bar too short for the whole text under the control goes without it
    const bool note = v.line.empty() || bar.y1 - go.y1 >= 14.0f + 16.0f + p.block_height(v.line, Face::Bold, 14.5f, bar.w() - 24);
    const Rect below = Rect::xywh(bar.x0, go.y1 + 14, bar.w(), std::max(40.0f, bar.y1 - go.y1 - 14));
    if (v.kind == K::Booting) {
      info_panel(c, go, v.boot_title, v.boot_sub_short, std::nullopt, true, col::kPanelBorder);
      return;
    }
    if (v.kind == K::Host) {
      if (button(c, go, "room_go", v.go_enabled ? Btn::Go : Btn::Off, Icon::Play, v.go_label, 34, true).clicked) room_start(c, v);
    } else {
      ready_toggle(c, go, v.me_ready, true);
    }
    if (!note) return;
    p.rect_filled(below, 14, col::kPanel);
    p.text_block(ImVec2(below.x0 + 12, below.y0 + 8), v.line, Face::Bold, 14.5f, col::kSoft, below.w() - 24);
    return;
  }
  if (v.kind == K::Booting) {
    info_panel(c, bar, v.boot_title, v.boot_sub, std::nullopt, true, col::kPanelBorder);
    return;
  }
  if (v.kind == K::Host) {
    const float go_w = std::min(376.0f, bar.w() * 0.5f);
    const Rect info{bar.x0, bar.y0, bar.x1 - go_w - 20, bar.y1};
    info_panel(c, info, v.title, v.sub, std::nullopt, false, col::kPanelBorder);
    const Rect go{bar.x1 - go_w, bar.y0, bar.x1, bar.y1};
    if (button(c, go, "room_go", v.go_enabled ? Btn::Go : Btn::Off, Icon::Play, v.go_label, 38, true).clicked) room_start(c, v);
  } else {
    const float tw = 165;
    const Rect info{bar.x0, bar.y0, bar.x1 - tw - 20, bar.y1};
    info_panel(c, info, v.title, v.sub, std::nullopt, true, col::kPanelBorder);
    ready_toggle(c, Rect::xywh(bar.x1 - tw, bar.cy() - 32, tw, 64), v.me_ready, true);
  }
}

}  // namespace

// the chat column
static void chat_panel(Ctx& c, const Rect& rect, bool narrow, bool mobile = false) {
  const Painter& p = c.p;
  const UiRoom& room = c.in.room;
  UiState& st = state();
  panel(c, rect);
  const bool tight = narrow && !mobile && rect.h() < 150.0f;   // [3.7 X-KONSOL H-268] no room for the title: the newest line(s) and the field
  const Rect inner = rect.shrink(tight ? 10 : 16);
  if (!tight) paint_icon(p, ImVec2(inner.x0 + 10, inner.y0 + 22), Icon::Chat, 22, rgb(120, 170, 255));
  const Rect ht = tight ? Rect{} : p.text(ImVec2(inner.x0 + 32, inner.y0 + 22), Align::LeftCenter, Face::Display, 24, col::kText, c.T("Sohbet", "Chat"));
  if (mobile) {   // [MUI-1] a 48 pt collapse button; "son mesajlar" beside the title
    p.text(ImVec2(ht.x1 + 10, inner.y0 + 24), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, c.T("son mesajlar", "latest"));
    if (icon_button(c, Rect::xywh(inner.x1 - 48, inner.y0 - 2, 48, 48), "chat_hide", Icon::ChevronDown).clicked) st.chat_hidden = true;
  } else if (tight) {
  } else if (narrow) {
    p.text(ImVec2(ht.x1 + 10, inner.y0 + 24), Align::LeftCenter, Face::Bold, 13.5f, col::kMuted, c.T("son mesajlar", "latest"));
  } else if (icon_button(c, Rect::xywh(inner.x1 - 44, inner.y0, 44, 44), "chat_hide", Icon::Chevron).clicked) {
    st.chat_hidden = true;
  }
  st.chat_seen = room.chat.size();
  const float input_h = 48;
  const Rect log{inner.x0, inner.y0 + (mobile ? 46.0f : tight ? 0.0f : narrow ? 40.0f : 56.0f), inner.x1, inner.y1 - input_h - (tight ? 4.0f : 8.0f)};
  if (!narrow && !mobile) p.rect_filled(log, 14, col::kLogBg);
  const Rect lr = tight ? log.shrink2(12, 0) : log.shrink2(12, 10);
  // lines: measure, then draw bottom-aligned (newest at the bottom); narrow shows the last two
  const size_t first = narrow && !mobile && room.chat.size() > 2 ? room.chat.size() - 2 : 0;
  struct Line {
    const UiChatLine* l;
    std::string text;
    float h;
  };
  std::vector<Line> lines;
  float total = 0;
  const float gap = narrow ? 3.0f : 8.0f;
  for (size_t i = first; i < room.chat.size(); ++i) {
    const UiChatLine& cl = room.chat[i];
    Line ln{&cl, c.T(cl.text), 0};
    ln.h = cl.system ? p.block_height(ln.text, Face::Bold, 13.5f, lr.w() - 12, 18.0f)
                     : chat_line(p, ImVec2(0, 0), cl.author + ":", ln.text, 0, lr.w() - 12, false, 15.5f, 21.0f);
    total += ln.h + gap;
    lines.push_back(std::move(ln));
  }
  // narrow: only the newest lines that fit, no scrolling ("son mesajlar")
  while (narrow && !mobile && lines.size() > (tight ? 0u : 1u) && total - (tight ? gap : 0.0f) > lr.h()) {
    total -= lines.front().h + gap;
    lines.erase(lines.begin());
  }
  const bool fresh = room.chat_serial != st.chat_serial_seen;
  st.chat_serial_seen = room.chat_serial;
  if (!tight || !lines.empty()) scroll_area(c, lr, "chat_log", total, [&](Ctx& cc) {
    float y = total <= lr.h() ? lr.y1 - total : lr.y0;
    for (const Line& ln : lines) {
      const UiChatLine& cl = *ln.l;
      if (cl.system) {
        cc.p.text_block(ImVec2(lr.x0, y), ln.text, Face::Bold, 13.5f, rgb(154, 166, 209), lr.w() - 12, false, 18);
      } else {
        chat_line(cc.p, ImVec2(lr.x0, y), cl.author + ":", ln.text, player_text(cl.slot), lr.w() - 12, true, 15.5f, 21.0f);
      }
      y += ln.h + gap;
    }
  }, true, fresh);
  const Rect fr = Rect::xywh(inner.x0, inner.y1 - input_h, inner.w() - input_h - 10, input_h);
  // [CILA2-UI] W1-G04-CHAT127: 120 letters, the servers' chat cap (net/blt2-net lobby.rs chat_cap, app20/lansrv lobby.h chat_cap)
  const FieldResult f = text_field(c, fr, "chat", std::string(), c.T("Mesaj yaz…", "Type a message…"), 16, 120);
  const Rect sr = Rect::xywh(fr.x1 + 10, fr.y0, input_h, input_h);
  const bool send = button(c, sr, "chat_send", Btn::Yellow, Icon::Send, "", 18, room_start_waits(c)).clicked;   // [DPAD-1] D-01
  std::string msg = f.text;
  while (!msg.empty() && msg.back() == ' ') msg.pop_back();
  while (!msg.empty() && msg.front() == ' ') msg.erase(msg.begin());
  if ((send || f.submitted) && !msg.empty()) {
    c.emit(UiActionKind::SendChat, 0, -1, msg);
    set_field_text("chat", "");
    if (f.submitted && !pad_only(c.in.platform)) ImGui::SetKeyboardFocusHere(-1);   // [3.7 X-KONSOL H-024] a console's keyboard would open again
  }
}


// ─────────────────────────────────── [MUI-1] mobile room (layouts A, B, C) ───────────────────────────────────

// A seat as a horizontal card (phone portrait, tablet portrait): the bomber on the left, name and state beside it.
static void player_card_h(Ctx& c, const Rect& rect, int i, const UiMember& m, bool in_game, bool big, bool add_hint = false) {
  const Painter& p = c.p;
  const ImU32 pc = kPlayer[i];
  char num[4];
  std::snprintf(num, sizeof num, "%d", i + 1);
  if (!m.present) {
    p.rect_filled(rect, 16, col::kSlotEmpty);
    p.dashed_rrect(rect, 16, col::kDash, 2);
    p.circle_stroke(ImVec2(rect.x0 + 26, rect.cy()), 14, 2, pc);
    p.text(ImVec2(rect.x0 + 26, rect.cy()), Align::CenterCenter, Face::Black, 15, col::kMuted, num);
    if (add_hint) {   // [v3.1 B11] [3.6 I-EKRAN] the first free seat: an unused pad joins by a button press (as the desktop seat)
      p.text(ImVec2(rect.cx() + 14, rect.cy() - 10), Align::CenterCenter, Face::Bold, big ? 16.0f : 15.0f, col::kMuted, c.T("Boş yer", "Free"));
      const std::string fit = p.fit(seat_add_hint(c), Face::Bold, 13.5f, rect.w() - 70);
      const float tw = p.measure(Face::Bold, 13.5f, fit).x;
      const float x = rect.cx() + 14 - (tw + 22) / 2;
      paint_icon(p, ImVec2(x + 8, rect.cy() + 12), Icon::Gamepad, 15, col::kFocus);
      p.text(ImVec2(x + 22, rect.cy() + 12), Align::LeftCenter, Face::Bold, 13.5f, col::kFocus, fit);
      return;
    }
    p.text(ImVec2(rect.cx() + 14, rect.cy()), Align::CenterCenter, Face::Bold, big ? 16.0f : 15.0f, col::kMuted, c.T("Boş yer", "Free"));
    return;
  }
  p.rect_filled(rect, 16, col::kRow);
  p.rect_stroke(rect, 16, 3, player_border(i));
  const float bs = big ? 46.0f : 38.0f;
  const ImVec2 bc(rect.x0 + 14 + bs * 0.5f + 2, rect.cy());
  p.glow(Rect::center_size(bc, bs, bs), bs / 2, with_alpha(pc, 0.30f), 18);
  paint_avatar(p, bc, bs, i);
  if (m.is_host) paint_crown(p, ImVec2(rect.x1 - 18, rect.y0 + 16), col::kAccent);
  const SeatState ss = seat_state(c, m, in_game);   // [3.6 I-EKRAN]
  std::string state_text = ss.text;
  ImU32 fg = ss.fg, bg = ss.bg;
  std::optional<Icon> icon = ss.icon;
  const float tx = bc.x + bs * 0.5f + 10;
  float right_pad = m.is_host ? 24.0f : 10.0f;
  // [3.5 ODA-AT] the owner's own seat: the whole seat opens the owner card (ODA-YETKI); CO-8: the hint is the state chip's place, so the
  // name keeps its width (the corner chip squeezed it to "A…"). No "At" on the seats any more (ruling 253).
  bool manage_hot = false;
  const bool manage = can_manage_seat(c, m);
  if (manage) {
    const Hit mh = hit(c, rect, "owner_manage");
    manage_hot = mh.hovered || mh.focused;
    if (mh.focused) focus_ring(c, rect, 16);
    if (mh.clicked) open_owner_card(c);
  }
  // this device's own local player: the X (48 pt target) takes it out again
  if (seat_can_remove(c, m, in_game)) {
    char rid[24];
    std::snprintf(rid, sizeof rid, "local_rm_%d", i);
    if (icon_button(c, Rect::xywh(rect.x1 - 48, rect.cy() - 24, 48, 48), rid, Icon::Close).clicked) seat_remove(c, i);
    right_pad = 52;
    if (seat_can_rename(c)) {   // [3.5 YEREL-AD] the pencil left of the X
      char nid[24];
      std::snprintf(nid, sizeof nid, "local_name_%d", i);
      if (icon_button(c, Rect::xywh(rect.x1 - 100, rect.cy() - 24, 48, 48), nid, Icon::Pencil).clicked) seat_rename(c, i);
      right_pad = 104;
    }
  }
  // the seat's microphone: the bomber is the 48 pt button that mutes / unmutes another real player on this device; a small mic
  // badge on its corner shows the state (this device's own seat: the badge only)
  const UiVoice& vo = c.in.voice;
  if (const SeatMic sm = seat_mic(c, m, i); sm.shown) {
    const bool mine = sm.mine, speaking = sm.speaking;
    const ImU32 icol = sm.icol;
    const ImVec2 mc(bc.x + bs * 0.38f, bc.y + bs * 0.38f);
    p.circle_filled(mc, 9, col::kBg);
    paint_icon(p, mc, mine ? (vo.can_talk ? Icon::Mic : Icon::MicOff) : (sm.muted ? Icon::MicOff : Icon::Mic), 12, mine && vo.always_on && !speaking ? with_alpha(col::kGreen, 0.6f) : icol);
    if (!mine) {
      char id[24];
      std::snprintf(id, sizeof id, "voice_mute_%d", i);
      const Rect br = Rect::center_size(bc, 48, 48);
      const Hit h = hit(c, br, id);
      if (h.focused) focus_ring(c, br, 12);
      if (h.clicked) seat_mute(c, sm);
    }
  }
  const float nw_max = rect.x1 - tx - right_pad;
  const char* you = m.is_me ? c.T("(sen)", "(you)") : "";
  float yw = m.is_me ? p.measure(Face::Bold, 13, you).x + 5 : 0.0f;
  const std::string shown = guest_name_shown(c, m.name);   // [3.7 T-CILA4] ruling 317: "Oyuncu N" reads "Player N" in English
  if (m.is_me && p.measure(Face::Black, big ? 19.0f : 17.0f, shown).x + yw > nw_max) yw = 0;   // too narrow for "(sen)": the name keeps the room
  const std::string name = p.fit(shown, Face::Black, big ? 19.0f : 17.0f, nw_max - yw);
  const Rect nr = p.text(ImVec2(tx, rect.cy() - (big ? 15.0f : 13.0f)), Align::LeftCenter, Face::Black, big ? 19.0f : 17.0f, col::kText, name);
  if (m.is_me && yw > 0) p.text(ImVec2(nr.x1 + 5, rect.cy() - (big ? 14.0f : 12.0f)), Align::LeftCenter, Face::Bold, 13, rgb(154, 166, 209), you);
  if (manage) {   // [3.5 ODA-AT] CO-8: "Yönet" in the state chip's place
    state_text = c.T("Yönet", "Manage");
    fg = manage_hot ? col::kText : col::kAccentTop;
    bg = manage_hot ? col::kRowHover : col::kChipYellowBg;
    icon = Icon::Chevron;
  }
  // [3.6 J-CILA-UI] a chip whose word and icon do not both fit drops the icon first ("◷ Bekli…" on a 360-dp phone); the word says the same
  const float chip_room = std::max(30.0f, rect.x1 - tx - right_pad - 20);
  if (icon && p.measure(Face::Bold, 13.5f, state_text).x + 18.0f > chip_room) icon.reset();
  state_text = p.fit(state_text, Face::Bold, 13.5f, chip_room - (icon ? 18.0f : 0.0f));
  const float cw = p.measure(Face::Bold, 13.5f, state_text).x + 20 + (icon ? 18.0f : 0.0f);
  chip(c, ImVec2(tx + cw / 2, rect.cy() + (big ? 17.0f : 15.0f)), state_text, fg, bg, icon);
}

// the bottom bar of the mobile room: one 64 pt control, with one line above it when the room has something to say
static float room_bar_note_h(const Ctx& c) {
  const RoomBarView::Kind k = room_bar_view(c).kind;
  return k == RoomBarView::Kind::Booting || k == RoomBarView::Kind::Out ? 0.0f : 24.0f;
}
static void room_bar_m(Ctx& c, const Rect& all, float ctrl_h) {
  const Painter& p = c.p;
  const RoomBarView v = room_bar_view(c);   // [3.6 I-EKRAN] the desktop bar's content
  using K = RoomBarView::Kind;
  const Rect go = Rect::xywh(all.x0, all.y1 - ctrl_h, all.w(), ctrl_h);
  if (v.kind == K::Out) {   // [3.5 DONUS-DUGME]
    out_bar(c, go, 30);
    return;
  }
  if (v.kind == K::Booting) {
    info_panel(c, go, v.boot_title, v.boot_sub_short, std::nullopt, true, col::kPanelBorder);
    return;
  }
  const Rect note{all.x0, all.y0, all.x1, all.y0 + 22};
  p.text(ImVec2(note.cx(), note.cy()), Align::CenterCenter, Face::Bold, 14, col::kSoft, p.fit(v.title, Face::Bold, 14, note.w()));
  if (v.kind == K::Host) {
    if (button(c, go, "room_go", v.go_enabled ? Btn::Go : Btn::Off, Icon::Play, v.go_label, 30, true).clicked) room_start(c, v);
  } else {
    ready_toggle(c, go, v.me_ready, true);
  }
}

// [3.7 Y-MOBIL] TELEFON-YATAY-ODA-AYAR (H-404): the mobile room's ceiling box (Gecikme tavanı and its advice, Yetişme payı, Turbo bomba).
// One drawing for portrait (under the seats) and phone landscape (on top of the right column; it used to have none). Height for width `w`:
// the advice line under the ceiling row: one line where it fits, else wrapped (the landscape column; ruling 278: never cut)
// [3.7 Y-CILA] Y-MOB-5: `compact` (the landscape column when the whole box does not fit above the chat button, an 800x360 phone with a
// two-line advice): the ceiling row 48 pt instead of 56 (its stepper is 48) and 6 pt less under a wrapped advice, so Turbo bomba is in
// sight without scrolling; every control keeps its 48 dp
static float room_lcap_advice_h(const Ctx& c, const std::string& advice, float w, bool compact = false) {
  if (advice.empty()) return 0.0f;
  if (c.p.measure(Face::Bold, 12.5f, advice).x <= w - 32) return 24.0f;   // one line, 12.5 if 13.5 does not fit
  return c.p.block_height(advice, Face::Bold, 13.5f, w - 32) + (compact ? 4.0f : 10.0f);
}
static float room_lcap_row_h(bool compact) { return compact ? kMinTouch : 56.0f; }
// [3.7 X-ODA H-242] the box's advice: LcapView::first() under the ceiling row, and second() under it too; in the compact box (a phone
// held sideways) second() goes after "Turbo bomba" instead, so the cells and the switch stay in sight and the box scrolls to it
static float room_lcap_advices_h(const Ctx& c, const LcapView& lv, float w, bool compact = false) {
  return room_lcap_advice_h(c, lv.first(), w, compact) + room_lcap_advice_h(c, lv.second(), w, compact);
}
static float room_lcap_box_m_h(const Ctx& c, const LcapView& lv, float w, bool compact = false) {
  if (!lv.shown) return 0.0f;
  return room_lcap_row_h(compact) + room_lcap_advices_h(c, lv, w, compact) + room_cush_row_h(c, w - 24, 15.0f, true) + room_turbo_row_h(true);
}
static void room_lcap_box_m(Ctx& c, const LcapView& lv, const Rect& all, bool compact = false) {
  const Painter& p = c.p;
  const float cush_h = room_cush_row_h(c, all.w() - 24, 15.0f, true);
  const float turbo_h = room_turbo_row_h(true);
  const Rect lr = Rect::xywh(all.x0, all.y0, all.w(), room_lcap_row_h(compact));   // the row; the advice (if any) under it in the same box
  p.rect_filled(all, 16, col::kRow);
  p.rect_stroke(all, 16, 2, col::kPanelBorder);
  const float sw = 48 * 2 + 64;
  // a narrow box (a 360-dp phone, the landscape column) gives the gauge icon's room to the label before the label is cut
  const bool gauge = p.measure(Face::Bold, 15, lv.label).x <= lr.w() - 46 - 190;
  if (gauge) paint_icon(p, ImVec2(lr.x0 + 24, lr.cy()), Icon::Gauge, 20, col::kMuted);
  const float lx = gauge ? lr.x0 + 46 : lr.x0 + 16;
  const float lw = gauge ? lr.w() - 46 - 190 : lr.w() - 16 - sw - 20;
  const size_t sp = lv.label.rfind(' ');
  if (p.measure(Face::Bold, 15, lv.label).x > lw && sp != std::string::npos) {   // the landscape column: the label on two lines, never cut
    p.text(ImVec2(lx, lr.cy() - 9), Align::LeftCenter, Face::Bold, 14, col::kText, p.fit(lv.label.substr(0, sp), Face::Bold, 14, lw));
    p.text(ImVec2(lx, lr.cy() + 9), Align::LeftCenter, Face::Bold, 14, col::kText, p.fit(lv.label.substr(sp + 1), Face::Bold, 14, lw));
  } else {
    p.text(ImVec2(lx, lr.cy()), Align::LeftCenter, Face::Bold, 15, col::kText, p.fit(lv.label, Face::Bold, 15, lw));
  }
  if (lv.can_edit) lcap_stepper(c, Rect::xywh(lr.x1 - 8 - sw, lr.cy() - 24, sw, 48), "room", lv.l_max, kUiLcapMin, lv.hi, true, 1);
  else p.text(ImVec2(lr.x1 - 18, lr.cy()), Align::RightCenter, Face::Black, 17, col::kText, lv.fixed);
  auto advice_at = [&](const std::string* advice, float ay) {
    if (advice->empty()) return;
    const ImU32 ac = advice == &lv.last || lv.raise ? col::kText : col::kSoft;
    if (p.measure(Face::Bold, 13.5f, *advice).x <= lr.w() - 32) p.text(ImVec2(lr.x0 + 16, ay + 6), Align::LeftCenter, Face::Bold, 13.5f, ac, *advice);
    else if (p.measure(Face::Bold, 12.5f, *advice).x <= lr.w() - 32) p.text(ImVec2(lr.x0 + 16, ay + 6), Align::LeftCenter, Face::Bold, 12.5f, ac, *advice);
    else p.text_block(ImVec2(lr.x0 + 16, ay - 3), *advice, Face::Bold, 13.5f, ac, lr.w() - 32);   // [3.7 Y-MOBIL] the landscape column: wrapped, whole
  };
  advice_at(&lv.first(), lr.y1);
  if (!compact) advice_at(&lv.second(), lr.y1 + room_lcap_advice_h(c, lv.first(), all.w(), compact));
  else advice_at(&lv.second(), all.y1 - room_lcap_advice_h(c, lv.second(), all.w(), compact));
  const float tail = compact ? room_lcap_advice_h(c, lv.second(), all.w(), compact) : 0.0f;
  // [3.6 C-PAY-ODA] the room's "Yetişme payı" under the ceiling (and its advice)
  room_cush_strip_row(c, Rect::xywh(lr.x0 + 16, all.y1 - tail - turbo_h - cush_h, lr.w() - 24, cush_h - 4), 15.0f, true);
  room_turbo_strip_row(c, Rect::xywh(lr.x0 + 16, all.y1 - tail - turbo_h, lr.w() - 24, turbo_h - 4), 15.0f);   // [3.6 TURBO-BOMBA]
}

static void draw_room_mobile(Ctx& c) {
  const Painter& p = c.p;
  const UiRoom& room = c.in.room;
  UiState& st = state();
  const Mob mob = c.f.mob;
  const bool land = mob == Mob::PhoneL;
  const bool tablet = mob == Mob::TabletP;
  Title t;
  t.back = c.T("Odadan çık", "Leave room");
  t.title = room.name;
  t.tag = room_tag(c, room);
  if (c.in.state == AppState::Room) t.reserve = kMinTouch + 8;   // [3.7 Y-MOBIL] TELEFON-ODA-TEKRARLAR (H-406): the round button's place, below
  const MobileChrome ch = mobile_chrome(c, t, "leave_room", room_start_waits(c) && st.chat_hidden);   // [DPAD-1] D-01
  if (ch.back) leave_room_asked(c);   // [3.5 UI-KUCUK] a LAN host with players in the room is asked first
  // [v22-replay] [3.6 I-EKRAN] the matches of this room afterwards (the desktop's "Tekrarlar" pill): the same pill as the phone's Ana ekran
  // in the header's free span, where the title leaves room for it
  if (c.in.state == AppState::Room && st.header_free_x1 - st.header_free_x0 >= 140.0f + 8.0f) {
    const float rw = 140;
    const Rect rr = Rect::xywh(st.header_free_x1 - rw, ch.header.y0, rw, kMinTouch);
    const Hit h = hit(c, rr, "top_replays");
    p.rect_filled(rr, 24, (h.hovered || h.focused) ? col::kRowHover : col::kPanel);
    p.rect_stroke(rr, 24, 2, col::kPanelBorder);
    paint_icon(p, ImVec2(rr.x0 + 24, rr.cy()), Icon::Play, 17, col::kText);
    p.text(ImVec2(rr.x0 + 44, rr.cy()), Align::LeftCenter, Face::Black, 16, col::kText, p.fit(c.T("Tekrarlar", "Replays"), Face::Black, 16, rw - 52));
    if (h.focused) focus_ring(c, rr, 24);
    if (h.clicked) c.emit(nav_action(AppState::Replays));
    st.header_free_x1 = rr.x0 - 8;
  } else if (c.in.state == AppState::Room) {
    // [3.7 Y-MOBIL] TELEFON-ODA-TEKRARLAR (H-406): no room for the pill (a long room name, a 360-dp phone): the desktop's narrow form, the
    // round 48 pt button with the play icon (the title kept its place free: Title::reserve)
    const Rect rr = Rect::xywh(st.header_free_x1 - kMinTouch, ch.header.y0, kMinTouch, kMinTouch);
    if (round_button(c, rr, "top_replays", Icon::Play).clicked) c.emit(nav_action(AppState::Replays));
    BLT2_TEST_TEXT("top_replays:round");
    // [3.7 Y-CILA] REV-Y-1: a long title ends past the button's left edge (the title keeps 12 pt before the free span): an empty span,
    // never a reversed one (the open-microphone mark then takes its place under the row, as for any full header)
    st.header_free_x1 = std::max(st.header_free_x0, rr.x0 - 8);
  }
  if (back_pressed() && !c.modal && !c.in.problem) {   // B / Esc (the system back key): focus "Odadan çık" first, never leave on one stray press (a card on the room: B closes it, ui.cpp)
    ImGui::SetFocusID(ImGui::GetID("leave_room"), ImGui::GetCurrentWindow());
    ImGui::SetNavCursorVisible(true);
  }
  const bool in_game = room.phase == RoomPhase::InMatch || c.in.state == AppState::Booting;
  const Rect body = ch.body;
  const float kb = c.in.window.kb_inset_px / c.f.px;   // the soft keyboard's height in design points
  const bool returning = room_returning(c);   // [3.6 A-ODA-EKRAN] H-001: the progress card takes the chat's place, the seats stay as they are
  const bool typing = kb > 1.0f && !returning;
  // the bottom bar (OYUNA BAŞLA / Hazırım / the booting card) and the chat
  const float ctrl_h = tablet ? 72.0f : 64.0f;
  const float bar_h = ctrl_h + room_bar_note_h(c);
  auto bar_rect = [&](float x0, float x1) { return Rect::xywh(x0, body.y1 - bar_h, x1 - x0, bar_h); };
  if (typing && !land) {
    // the keyboard is up: the seats make room, the chat takes everything above the keyboard (draft sohbet-P)
    const Rect chat_r{body.x0, body.y0, body.x1, std::max(body.y0 + 120.0f, c.f.h - kb - 8)};
    chat_panel(c, chat_r, false, true);
    return;
  }
  const float gap = 10;
  float players_top = body.y0;
  float nh = 0;
  const float colw = land ? std::min(470.0f, body.w() * 0.6f) : body.w();
  if (returning) {
    nh = 0;   // [3.6 A-ODA-EKRAN] H-001: drawn below, where the chat is
  } else if (c.in.problem && !room.rehome.active) {
    nh = problem_card(c, ImVec2(body.x0, players_top), colw, *c.in.problem, true);
  } else if (!room.rehome.active) {
    nh = room_notice(c, ImVec2(body.x0, players_top), colw);
  }
  if (nh > 0) players_top += nh + gap;
  if (!room.rehome.active) {   // [3.5 SEC-8] the room code (host) / the private-room note
    const float ch_ = room_code_strip(c, ImVec2(body.x0, players_top), colw, true);
    if (ch_ > 0) players_top += ch_ + gap;
  }
  if (!room.rehome.active) {   // [SEY-9] who watches
    const float sh = spectator_strip(c, ImVec2(body.x0, players_top), colw);
    if (sh > 0) players_top += sh + 4;
  }
  if (room.weak_connection) {
    p.text(ImVec2(body.x1, body.y0 - 6), Align::RightCenter, Face::Bold, 12.5f, col::kYellow, weak_text(c));
  }
  const int n_seats = std::min(room.max_players, 8);
  const Rect bar_all = land ? bar_rect(body.x0, body.x0 + colw) : bar_rect(body.x0, body.x1);
  st.toast_row = Rect{bar_all.x0, bar_all.y1 - ctrl_h - 34.0f, bar_all.x1, bar_all.y1 - ctrl_h - 4.0f};   // [3.7 Q-IOS5] ODA-DIK: over the hint line, never over OYUNA BAŞLA
  if (land) {
    // C: the seats left (4 x 2), the start bar under them, the chat right
    const Rect grid{body.x0, players_top, body.x0 + colw, bar_all.y0 - gap};
    const float g = 8;
    const float cw = (grid.w() - 3 * g) / 4, chh = (grid.h() - g) / 2;
    bool hint_given = false;
    for (int i = 0; i < n_seats; ++i) {
      const Rect rc = Rect::xywh(grid.x0 + float(i % 4) * (cw + g), grid.y0 + float(i / 4) * (chh + g), cw, chh);
      const bool hint = room.local_add_hint && !room.members[size_t(i)].present && !hint_given;
      hint_given = hint_given || hint;
      player_card(c, rc, i, room.members[size_t(i)], in_game, true, hint);
    }
    const Rect cr{body.x0 + colw + 12, body.y0, body.x1, body.y1};
    // [3.7 Y-MOBIL] TELEFON-YATAY-ODA-AYAR (H-404): the ceiling box on top of the right column and the chat folded to its "Sohbet" button
    // under it (the portrait chat_short rule: the button opens the chat over the box, its fold button brings the box back). A box taller
    // than the column above the button scrolls (an 800x360 phone with an advice line).
    const LcapView lv = lcap_view(c);
    const bool box = lv.shown && !returning && !room.rehome.active;
    if (returning) returning_card(c, cr);   // [3.6 A-ODA-EKRAN] H-001
    else if (box && !(st.chat_open_short && !st.chat_hidden)) {
      // [3.7 Y-CILA] Y-MOB-5: a box that does not fit takes the compact form first (and the chat button 48 pt, 6 pt under the box), so
      // Turbo bomba is in sight at 800x360 with a two-line advice; only a box still too tall scrolls
      const bool compact = room_lcap_box_m_h(c, lv, cr.w()) > cr.h() - 56 - gap + 1;
      const float fold_h = compact ? kMinTouch : 56;
      const float fold_gap = compact ? 6.0f : gap;
      const Rect area{cr.x0, cr.y0, cr.x1, cr.y1 - fold_h - fold_gap};
      const float bh = room_lcap_box_m_h(c, lv, cr.w(), compact);
      if (bh <= area.h() + 1) {
        room_lcap_box_m(c, lv, Rect::xywh(cr.x0, cr.y0, cr.w(), bh), compact);
        BLT2_TEST_TEXT(compact ? "room_lcap:compact" : "room_lcap:fit");
      } else {
        // full width: the 8 pt scroll bar lies over the box's right margin (every control ends 8 pt inside it), so no cell is cut
        scroll_area(c, area, "room_lcap_scroll", bh, [&](Ctx& cc) { room_lcap_box_m(cc, lv, Rect::xywh(cr.x0, cr.y0, cr.w(), bh), compact); });
        BLT2_TEST_TEXT("room_lcap:scroll");
      }
      if (button(c, Rect::xywh(cr.x0, cr.y1 - fold_h, cr.w(), fold_h), "chat_show", Btn::Nav, Icon::Chat, chat_toggle_label(c), 17).clicked) {
        st.chat_hidden = false;
        st.chat_open_short = true;
      }
    } else if (!room.rehome.active) {
      chat_panel(c, cr, false, true);   // [3.7 T-CILA1 K-7] not under the moving-room card (its scroll area is a child window and draws over it)
      if (box && st.chat_hidden) st.chat_open_short = false;   // its fold button: back to the box
    }
  } else {
    // A, B: two columns of horizontal seats, the delay-ceiling row, the chat, the bar
    const float g = 10;
    const LcapView lv = lcap_view(c);   // [3.6 I-EKRAN] the desktop strip's content, its advice line too
    const bool lcap_on = lv.shown;
    const float cush_h = room_cush_row_h(c, body.w() - 24, 15.0f, true);   // [3.6 C-PAY-ODA] + Yetişme payı (one or two lines)
    const float turbo_h = room_turbo_row_h(true);                          // [3.6 TURBO-BOMBA] + Turbo bomba
    const float lcap_h = lcap_on ? 56.0f + room_lcap_advices_h(c, lv, body.w()) + cush_h + turbo_h : 0.0f;
    float chat_min = tablet ? 200.0f : 130.0f;
    float rows_n = float((n_seats + 1) / 2);
    float card_h = tablet ? 92.0f : 74.0f;
    const float avail = bar_all.y0 - gap - players_top;
    // [3.6 A-ODA-EKRAN] H-001: the card needs its own height (the explanation line gives way first, then the seats shrink to their smallest)
    if (returning) chat_min = returning_card_h(c, body.w(), std::max(chat_min, avail - (rows_n * 58.0f + (rows_n - 1) * g + lcap_h + 2 * gap)));
    // [3.6 C-PAY-ODA] a small phone where the seats, the ceiling box with "Yetişme payı" and a chat with at least one line (~170: title,
    // one line, the input) do not fit together: the chat folds to its "Sohbet" button and opens over the seats when tapped
    const float card_fit = std::max(58.0f, std::min(card_h, card_h - (rows_n * card_h + (rows_n - 1) * g + lcap_h + 2 * gap + chat_min - avail) / rows_n));
    const bool chat_short = !returning && lcap_on && avail - (rows_n * card_fit + (rows_n - 1) * g + lcap_h + 2 * gap) < 170.0f;
    if (chat_short && st.chat_open_short && !st.chat_hidden) {
      if (!room.rehome.active) chat_panel(c, Rect{body.x0, players_top, body.x1, bar_all.y0 - gap}, false, true);   // [3.7 T-CILA1 K-7]
      if (st.chat_hidden) st.chat_open_short = false;   // its fold button: back to the seats
      if (!room.rehome.active) room_bar_m(c, bar_all, ctrl_h);
      else rehome_overlay(c, Rect{body.x0, players_top, body.x1, bar_all.y1});
      return;
    }
    const float need = rows_n * card_h + (rows_n - 1) * g + (lcap_on ? lcap_h + gap : 0.0f) + gap + chat_min;
    if (need > avail) card_h = std::max(58.0f, card_h - (need - avail) / rows_n);
    // [3.7 Q-IOS5] ODA-DIK: with the chat folded (56 high) the box under the seats keeps its gap from the "Sohbet" button
    if (chat_short) card_h = std::clamp((avail - (rows_n - 1) * g - lcap_h - 2 * gap - 56.0f) / rows_n, 50.0f, card_h);
    const float cw = (body.w() - g) / 2;
    float y = players_top;
    bool in_game_l = in_game;
    bool hint_given = false;
    for (int i = 0; i < n_seats; ++i) {
      const Rect rc = Rect::xywh(body.x0 + float(i % 2) * (cw + g), y + float(i / 2) * (card_h + g), cw, card_h);
      const bool hint = room.local_add_hint && !room.members[size_t(i)].present && !hint_given;   // [v3.1 B11]
      hint_given = hint_given || hint;
      player_card_h(c, rc, i, room.members[size_t(i)], in_game_l, tablet, hint);
    }
    y += rows_n * card_h + (rows_n - 1) * g + gap;
    if (lcap_on) {
      room_lcap_box_m(c, lv, Rect::xywh(body.x0, y, body.w(), lcap_h));   // [3.7 Y-MOBIL] the same box as phone landscape
      y += lcap_h + gap;
    }
    const Rect chat_r{body.x0, y, body.x1, bar_all.y0 - gap};
    if (returning) {
      returning_card(c, chat_r);   // [3.6 A-ODA-EKRAN] H-001
    } else if (st.chat_hidden || chat_short) {   // [3.6 C-PAY-ODA] a small phone: always the folded button here
      const Rect hr = Rect::xywh(body.x0, bar_all.y0 - gap - 56.0f, body.w(), 56);
      if (button(c, hr, "chat_show", Btn::Nav, Icon::Chat, chat_toggle_label(c), 17).clicked) {
        st.chat_hidden = false;
        if (chat_short) st.chat_open_short = true;
      }
    } else if (!room.rehome.active) {   // [3.7 T-CILA1 K-7] the moving-room card covers this area; the chat's child window would draw over it
      chat_panel(c, chat_r, false, true);
    }
  }
  if (!room.rehome.active) room_bar_m(c, bar_all, ctrl_h);
  else rehome_overlay(c, Rect{body.x0, players_top, body.x1, bar_all.y1});
}

// [3.5 DONUS-DUGME] ruling 269: outside the room screen (Ana ekran after an app restart with a kept key, the LAN / İnternet lists after the lobby
// session ended) the same ONE red button stands at the bottom of the board, centred in the content column.
void rejoin_overlay(Ctx& c) {
  if (!c.in.rejoin.offer) return;
  const char* txt = c.T("Oyuna dön", "Back to the game");
  // a desktop / console window: in the header's free span, right beside the top buttons (nothing else lives there; the board below is untouched)
  const float span = state().header_free_x1 - state().header_free_x0;
  const bool mob = mobile_layout(c);
  if (span >= (mob ? 124.0f : 190.0f)) {
    const float w = std::min(span, 260.0f);
    if (button(c, Rect::xywh(state().header_free_x1 - w, mob ? 8.0f : 16.0f, w, mob ? 48.0f : 52.0f), "rejoin_go", Btn::Danger, Icon::Play, txt, mob ? 16.0f : 19.0f).clicked)
      c.emit(UiActionKind::RejoinMatch);
    return;
  }
  // a phone or a window with no free header: the bottom of the content column
  const Rect cr = content_rect(c);
  const float h = 56.0f;
  const float w = std::min(cr.w(), 380.0f);
  const Rect r = Rect::xywh(cr.cx() - w / 2, c.f.h - 16.0f - h, w, h);
  if (button(c, r, "rejoin_go", Btn::Danger, Icon::Play, txt, 26).clicked) c.emit(UiActionKind::RejoinMatch);
}

void draw_room(Ctx& c) {
  const Painter& p = c.p;
  const UiRoom& room = c.in.room;
  UiState& st = state();
  if (!room.present) {
    if (c.in.state == AppState::Booting) {   // [3.7 X-KONSOL H-128] a game without a room (one player, Party, a replay) while its session is built
      const RoomBarView v = room_bar_view(c);
      const float w = std::min(520.0f, c.f.w - 40);
      const Rect r = Rect::xywh(c.f.w / 2 - w / 2, c.f.h / 2 - 82, w, 92);
      info_panel(c, r, v.boot_title, v.boot_sub_short, std::nullopt, true, col::kPanelBorder);
      if (button(c, Rect::xywh(c.f.w / 2 - 100, r.y1 + 16, 200, 56), "boot_cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 20).clicked)
        c.emit(UiActionKind::LeaveRoom);
      if (back_pressed() && !c.modal && !c.in.problem) {   // as in the room: B points at the way out, one more press takes it
        ImGui::SetFocusID(ImGui::GetID("boot_cancel"), ImGui::GetCurrentWindow());
        ImGui::SetNavCursorVisible(true);
      }
      return;
    }
    p.text(ImVec2(c.f.w / 2, c.f.h / 2), Align::CenterCenter, Face::Display, 28, col::kSoft, c.T("Odaya bağlanılıyor…", "Joining the room…"));
    return;
  }
  if (mobile_layout(c)) {   // [MUI-1]
    draw_room_mobile(c);
    return;
  }
  const bool narrow = c.f.narrow;
  Title t;
  t.back = c.T("Odadan çık", "Leave room");
  t.title = room.name;
  t.tag = room_tag(c, room);
  const Chrome ch = chrome(c, t, false, false, "leave_room", room_start_waits(c) && st.chat_hidden && !narrow);   // [DPAD-1] D-01
  if (ch.back) leave_room_asked(c);   // [3.5 UI-KUCUK] a LAN host with players in the room is asked first
  if (c.in.state == AppState::Room) replays_pill(c, content_rect(c).x1, 16);   // [v22-replay] the matches of this room afterwards
  // B / Esc: focus "Odadan çık" first (leaving is one more A), never leave on a single stray press
  if (back_pressed() && !c.modal && !c.in.problem) {   // [DPAD-1] D-15: with a card on the room B closes the card first (ui.cpp)
    ImGui::SetFocusID(ImGui::GetID("leave_room"), ImGui::GetCurrentWindow());
    ImGui::SetNavCursorVisible(true);
  }
  const Rect body = ch.body;
  const float chat_w = 320;
  const bool returning = room_returning(c);   // [3.6 A-ODA-EKRAN] H-001: the progress card takes the chat's place
  const bool chat_open = (!st.chat_hidden || returning) && !narrow;
  Rect players_r, bar_r, chat_r;
  bool has_chat = true;
  if (narrow) {
    // [DPAD-1] D-06: the chat box needs its own 172 points (title, two log lines, the field); at 800x600 the 62 % of the seats left it 120 and
    // the field lay over the title. The seats give way down to 230 points (two rows of cards of 70).
    float chat_min = 172.0f;
    if (returning) chat_min = std::max(chat_min, returning_card_h(c, body.w(), std::max(chat_min, body.h() - 18.0f - 230.0f)));   // [3.6 A-ODA-EKRAN] H-001
    const float seats_h = std::clamp(std::max(300.0f, body.h() * 0.62f), 230.0f, std::max(230.0f, body.h() - 18.0f - chat_min));
    players_r = Rect{body.x0, body.y0, body.x1, body.y0 + seats_h};
    const float rest_top = players_r.y1 + 18;
    bar_r = Rect{body.x0, rest_top, body.x0 + body.w() * 0.55f, body.y1};
    chat_r = Rect{bar_r.x1 + 16, rest_top, body.x1, body.y1};
  } else {
    const float left_right = chat_open ? body.x1 - chat_w - 20 : body.x1;
    const float bar_h = c.f.compact ? 72.0f : 84.0f;
    players_r = Rect{body.x0, body.y0, left_right, body.y1 - bar_h - 14};
    bar_r = Rect{body.x0, body.y1 - bar_h, left_right, body.y1};
    chat_r = Rect{left_right + 20, body.y0, body.x1, body.y1 - 8};
    has_chat = chat_open;
  }
  // [3.7 X-ODA H-228] a narrow window too short for a problem card above two rows of seats: the card takes the bottom of the window
  // (the start bar and the chat) until it is closed, as the return card does, and the seats' panel keeps just what two rows need
  bool problem_below = false;
  const float seats_need = 56.0f + 2 * 60.0f + 12.0f + 6.0f;   // header, two rows of seats, the panel's edge
  const float card_bottom = c.f.h - 8.0f;
  if (!returning && narrow && c.in.problem && players_r.h() - problem_card_height(c, players_r.w() - 28, *c.in.problem) - 12.0f < seats_need &&
      returning_card_h(c, body.w(), 0.0f) <= card_bottom - players_r.y0 - seats_need - 6.0f) {
    problem_below = true;
    players_r.y1 = players_r.y0 + seats_need;
    bar_r.y0 = chat_r.y0 = players_r.y1 + 6.0f;
    chat_r.y1 = card_bottom;
  }
  // [3.7 X-KONSOL H-268, XO-1] a window too short for two rows of seats under the ceiling's strip (up to 960x600): the second row lay under
  // the start bar and the chat's line on its field. Everything stays, in less height: the strip in one row where the width allows it, seats
  // with their name beside the picture (the tablet's), the chat without its title, no line under the start button.
  bool tight = false, flat = false;
  float tight_row = 0;
  if (narrow && !returning && !c.in.problem && room.notice.kind == UiRoom::NoticeKind::None && !room.rehome.active) {
    const float rest = (room.is_private ? 56.0f : 0.0f) + (spectator_strip_h(c) > 0 ? spectator_strip_h(c) + 4 : 0.0f);
    const float strip = room_lcap_narrow_h(c);
    if ((players_r.h() - 70.0f - (strip > 0 ? strip + 10 : 0.0f) - rest - 12.0f) / 2 < 64.0f) {
      tight = true;
      const float fixed = 44.0f + rest + 8.0f + 10.0f;   // the header, the other strips, between the rows, the panel's edge
      const float room_for = body.h() - 10.0f - 64.0f - fixed - 2 * 52.0f;   // the strip's share (64: the chat's field alone)
      const float flat_h = room_lcap_flat(c, ImVec2(players_r.x0 + 14, 0), players_r.w() - 28, false);
      flat = strip > 0 && flat_h > 0 && strip + 8 > room_for - 40.0f;   // two rows only where they leave the chat its lines
      const float sh = strip <= 0 ? 0.0f : (flat ? flat_h : strip) + 8.0f;
      const float left = body.h() - 10.0f - fixed - sh;   // two rows of seats and the bottom row
      tight_row = std::clamp((left - 96.0f) / 2, 46.0f, 60.0f);   // 96: the chat's field with one line over it
      players_r.y1 = players_r.y0 + fixed + sh + 2 * tight_row;
      bar_r.y0 = chat_r.y0 = std::min(players_r.y1 + 10.0f, body.y1 - 64.0f);
    }
  }
  const float head_cy = tight ? 24.0f : 30.0f, head_h = tight ? 44.0f : 56.0f;
  panel(c, players_r);
  const Rect ot = p.text(ImVec2(players_r.x0 + 20, players_r.y0 + head_cy), Align::LeftCenter, Face::Display, 22, col::kText, c.T("Oyuncular", "Players"));
  char cnt[16];
  std::snprintf(cnt, sizeof cnt, "%d/%d", member_count(room), room.max_players);
  const Rect ctr = p.text(ImVec2(ot.x1 + 8, players_r.y0 + head_cy), Align::LeftCenter, Face::Black, 20, col::kSoft, cnt);
  open_mic_anchor(c, ctr.x1 + 14, players_r.y0 + head_cy);   // [v3-voice2] ruling 75: the open microphone (ui::draw paints it last)
  if (room.weak_connection) {
    p.text(ImVec2(players_r.x1 - 20, players_r.y0 + head_cy), Align::RightCenter, Face::Bold, 14.5f, col::kYellow, weak_text(c));
  } else if (!chat_open && !narrow) {
    if (button(c, Rect::xywh(players_r.x1 - 20 - 146, players_r.y0 + 12, 146, 38), "chat_show", Btn::Nav, Icon::Chat, chat_toggle_label(c), 15).clicked) {
      st.chat_hidden = false;
    }
  }
  float nh = returning || problem_below ? 0.0f : inline_problem(c, ImVec2(players_r.x0 + 14, players_r.y0 + 56), players_r.w() - 28);
  if (nh <= 0 && !problem_below) nh = room_notice(c, ImVec2(players_r.x0 + 14, players_r.y0 + 56), players_r.w() - 28);   // [v3 T2]
  // [v3.1 LCAP + B10] the ceiling and the recommendation (not while the room moves: the overlay covers the seats; the
  // narrow layout shows one strip at a time, the problem / notice first)
  const ImVec2 strip_tl(players_r.x0 + 14, players_r.y0 + head_h + (nh > 0 ? nh + 12 : 0.0f));
  const float lh = room.rehome.active || (narrow && (nh > 0 || problem_below)) ? 0.0f
                   : flat ? room_lcap_flat(c, strip_tl, players_r.w() - 28, true)
                          : room_lcap_strip(c, strip_tl, players_r.w() - 28);
  float grid_top = strip_tl.y + (lh > 0 ? lh + (tight ? 8 : 10) : 0.0f);
  if (!room.rehome.active && !(narrow && (nh > 0 || problem_below))) {   // [3.5 SEC-8] the room code (host) / the private-room note
    const float ch_ = room_code_strip(c, ImVec2(players_r.x0 + 14, grid_top), players_r.w() - 28, false);
    if (ch_ > 0) grid_top += ch_ + 10;
  }
  if (!room.rehome.active) {   // [SEY-9] the spectators' strip above the seats
    const float sh = spectator_strip(c, ImVec2(players_r.x0 + 20, grid_top - 4), players_r.w() - 40);
    if (sh > 0) grid_top += sh + 4;
  }
  const Rect grid{players_r.x0 + 14, grid_top, players_r.x1 - 14, players_r.y1 - 14};
  const float gap = tight ? 8.0f : narrow ? 12.0f : 14.0f;
  const float cw = (grid.w() - 3 * gap) / 4;
  const float chh = tight ? tight_row : std::max(60.0f, (grid.h() - gap) / 2);
  const bool in_game = room.phase == RoomPhase::InMatch || c.in.state == AppState::Booting;
  bool hint_given = false;
  for (int i = 0; i < std::min(room.max_players, 8); ++i) {
    const Rect rect = Rect::xywh(grid.x0 + float(i % 4) * (cw + gap), grid.y0 + float(i / 4) * (chh + gap), cw, chh);
    const bool hint = room.local_add_hint && !room.members[size_t(i)].present && !hint_given;   // [v3.1 B11]
    hint_given = hint_given || hint;
    if (tight) player_card_h(c, rect, i, room.members[size_t(i)], in_game, false, hint);
    else player_card(c, rect, i, room.members[size_t(i)], in_game, c.f.compact || narrow, hint);
  }
  if ((returning && narrow) || problem_below) {   // [3.6 A-ODA-EKRAN] H-001: the bottom row (bar and chat) is the card's: it says what the bar's status would
    const Rect row{bar_r.x0, bar_r.y0, chat_r.x1, chat_r.y1};
    if (returning && returning_card_h(c, row.w(), 0.0f) > row.h()) returning_strip(c, row);
    else returning_card(c, row);
    return;
  }
  if (!room.rehome.active) room_bar(c, bar_r, narrow);
  if (returning) returning_card(c, chat_r);
  else if (has_chat) chat_panel(c, chat_r, narrow);
  if (room.rehome.active) rehome_overlay(c, Rect{players_r.x0, players_r.y0, players_r.x1, std::max(players_r.y1, bar_r.y1)});   // [v3 T2]
}

}  // namespace blt2::ui::screens
