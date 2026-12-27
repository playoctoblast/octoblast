// app20/ui/screens/private_room.cpp -- [3.5 SEC-8] (docs/v35/SEC-8.md, ruling 166) the two cards of private rooms:
//   * the CODE card: opened by the app when a join names a private room (or when the server refused the code). Every platform draws it
//     the same: a text field (desktop keyboard, the Switch's system keyboard, a phone's soft keyboard; a typed or pasted "abc-def" works)
//     where UiPlatform::text_entry, else a row of six symbol cells with "up" / "down" buttons the pad edits (the PS4, which has no text-entry
//     path). "Katıl" sends JoinCodeSubmit(code), "Vazgeç" (or B / Esc) JoinCodeCancel. The server's answer shows as a line on the card.
//   * the KICK question: the host's "At" on a seat asks "Oyuncu odadan atılsın mı?" first (UI-local, like the quit card: nothing reaches the
//     app before "At"); "Vazgeç" has the default focus and B / Esc closes it like Vazgeç.
// The texts were approved by the owner on 27 Nov 2026 (TEXT-35; the list is in docs/v35/SEC-8.md and TEXT-35_ONAY.md).
#include <algorithm>
#include <array>

#include "imgui_internal.h"
#include "ui/screens/common.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

constexpr const char kSymbols[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // the servers' alphabet (no 0, 1, I, O)
constexpr int kNSym = 32;
constexpr int kCells = 6;

struct CodeMemo {
  bool was_open = false;
  uint32_t serial = 0;
  int first_frame = 0;
  std::array<int, kCells> cell{};
};
CodeMemo& memo() {
  static CodeMemo m;
  return m;
}

std::string cells_text(const CodeMemo& m) {
  std::string s;
  for (int i = 0; i < kCells; ++i) s.push_back(kSymbols[((m.cell[size_t(i)] % kNSym) + kNSym) % kNSym]);
  return s;
}

void draw_code_card(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const UiJoinCode& jc = c.in.join_code;
  CodeMemo& mm = memo();
  const bool first = !mm.was_open || mm.serial != jc.open_serial;
  if (!st.prewarm) {
    if (first) {
      mm.first_frame = ImGui::GetFrameCount();
      mm.cell.fill(0);
      mm.serial = jc.open_serial;
      if (c.in.platform.text_entry) set_field_text("join_code", "");
    }
    mm.was_open = true;
  }
  const bool typed = c.in.platform.text_entry;
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(typed ? 520.0f : 600.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const char* title = c.T("Oda kodu", "Room code");
  const char* sub = typed ? c.T("Bu oda özel. Odayı kuran kişiden kodu iste ve buraya yaz.", "This room is private. Ask the person who made it for the code and type it here.")
                          : c.T("Bu oda özel. Odayı kuran kişiden kodu iste; harf ve rakamları yukarı ve aşağı tuşlarıyla seç.",
                                "This room is private. Ask the person who made it for the code; pick the letters and digits with up and down.");
  const char* err = jc.error == 1 ? c.T("Kod yanlış. Tekrar dene.", "Wrong code. Try again.")
                    : jc.error == 2 ? c.T("Çok fazla yanlış kod. Biraz bekle.", "Too many wrong codes. Wait a moment.")
                                    : nullptr;
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float sub_h = p.block_height(sub, Face::Bold, 16, inner, 21);
  const float fh = c.f.mobile_small() ? 56.0f : 52.0f;
  const float bh = c.f.mobile_small() ? 56.0f : (c.f.compact ? 50.0f : 56.0f);
  const float cell_w = std::min(64.0f, (inner - 5 * 10) / float(kCells));
  const float picker_h = 48.0f + 56.0f + 48.0f + 20.0f;   // up, symbol, down
  const float body_h = typed ? fh : picker_h;
  const float err_h = err != nullptr ? 30.0f : 0.0f;
  const float h = 30 + title_h + 8 + sub_h + 18 + body_h + 10 + err_h + 14 + bh + 30;
  const float kb = c.in.window.kb_inset_px / c.p.S;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2 - (kb > 1.0f ? 40.0f : 0.0f)), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kFocus);
  float y = r.y0 + 30;
  paint_icon(p, ImVec2(r.x1 - 44, r.y0 + 46), Icon::Lock, 24, col::kSoft);
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner - 40);
  y += title_h + 8;
  p.text_block(ImVec2(r.x0 + 30, y), sub, Face::Bold, 16, col::kSoft, inner, false, 21);
  y += sub_h + 18;

  ImGui::PushID("join_code_card");
  std::string typed_text;
  bool field_submitted = false, field_active = false;
  if (typed) {
    if (first && !st.prewarm) {   // a pad starts on the field (the Switch's keyboard opens on its press)
      st.nav_target = ImGui::GetID("##field_join_code");
      st.nav_target_frame = ImGui::GetFrameCount();
    }
    const bool focus_now = first && !pad_only(c.in.platform);   // [3.5 PS4-12]   // a keyboard / soft keyboard types at once
    const FieldResult fr = text_field(c, Rect::xywh(r.x0 + 30, y, inner, fh), "join_code", "", "ABC-DEF", 20, 12, false, focus_now);
    typed_text = fr.text;
    field_submitted = fr.submitted;
    field_active = fr.active;
  } else {
    const float total = cell_w * float(kCells) + 10.0f * float(kCells - 1);
    const float x0 = r.cx() - total / 2;
    for (int i = 0; i < kCells; ++i) {
      const float cx = x0 + float(i) * (cell_w + 10);
      char idu[16], idd[16];
      std::snprintf(idu, sizeof idu, "up_%d", i);
      std::snprintf(idd, sizeof idd, "down_%d", i);
      if (button(c, Rect::xywh(cx, y, cell_w, 48), idu, Btn::Nav, Icon::ChevronUp, "", 18, first && i == 0).clicked && !jc.busy) mm.cell[size_t(i)] = (mm.cell[size_t(i)] + 1) % kNSym;
      const Rect sr = Rect::xywh(cx, y + 52, cell_w, 56);
      p.rect_filled(sr, 12, col::kField);
      p.rect_stroke(sr, 12, 2, col::kPanelBorder);
      const char sym[2] = {kSymbols[((mm.cell[size_t(i)] % kNSym) + kNSym) % kNSym], '\0'};
      p.text(ImVec2(sr.cx(), sr.cy()), Align::CenterCenter, Face::Display, 30, col::kText, sym);
      if (button(c, Rect::xywh(cx, y + 112, cell_w, 48), idd, Btn::Nav, Icon::ChevronDown, "", 18).clicked && !jc.busy) mm.cell[size_t(i)] = (mm.cell[size_t(i)] + kNSym - 1) % kNSym;
    }
  }
  y += body_h + 10;
  if (err != nullptr) {
    paint_icon(p, ImVec2(r.x0 + 40, y + 12), Icon::Shield, 16, col::kRedText);
    p.text(ImVec2(r.x0 + 56, y + 12), Align::LeftCenter, Face::Bold, 15.5f, col::kRedText, p.fit(err, Face::Bold, 15.5f, inner - 28));
    y += err_h;
  }
  y += 14;
  const float gap = 16, bw = (inner - gap) / 2;
  const bool cancel = button(c, Rect::xywh(r.x0 + 30, y, bw, bh), "cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 20).clicked;
  const bool ok = button(c, Rect::xywh(r.x0 + 30 + gap + bw, y, bw, bh), "ok", jc.busy ? Btn::Off : Btn::Yellow, Icon::Check,
                         jc.busy ? c.T("Bağlanılıyor…", "Connecting…") : c.T("Katıl", "Join"), 20, false, !jc.busy).clicked;
  ImGui::PopID();
  if (st.prewarm) return;
  const bool back = !field_active && !first && back_pressed();
  if (!jc.busy && (ok || field_submitted)) {
    const std::string code = typed ? typed_text : cells_text(mm);
    if (!code.empty()) c.emit(UiActionKind::JoinCodeSubmit, 0, -1, code);
  } else if (cancel || back) {
    c.emit(UiActionKind::JoinCodeCancel);
    mm.was_open = false;
  }
}

// ---- the kick question

void draw_kick_card(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const int slot = st.kick_slot;
  const UiMember& m = c.in.room.members[size_t(std::clamp(slot, 0, kMaxPlayers - 1))];
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(560.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const std::string nm = m.present ? m.name : std::string("?");
  const std::string title = c.lang == Lang::En ? "Kick " + nm + " from the room?" : nm + " odadan atılsın mı?";
  const char* line = c.T("Oyuncu odadan atılır. Oyun sürüyorsa oyun diğerleri için sürer, karakteri yerinde durur.",
                         "They are kicked from the room. If a game is running it goes on for the others and their character stays where it is.");
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float line_h = p.block_height(line, Face::Bold, 17, inner, 23);
  const float bh = c.f.compact ? 50.0f : 56.0f;
  const float h = 30 + title_h + 14 + line_h + 28 + bh + 30;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kErrorBorder);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner);
  y += title_h + 14;
  p.text_block(ImVec2(r.x0 + 30, y), line, Face::Bold, 17, col::kSoft, inner, false, 23);
  y += line_h + 28;
  const float gap = 16, bw = (inner - gap) / 2;
  ImGui::PushID("kick_confirm");
  const bool cancel = button(c, Rect::xywh(r.x0 + 30, y, bw, bh), "cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 20, true).clicked;
  const bool kick = button(c, Rect::xywh(r.x0 + 30 + bw + gap, y, bw, bh), "kick", Btn::Danger, Icon::Exit, c.T("At", "Kick"), 20).clicked;
  ImGui::PopID();
  if (st.prewarm) return;
  if (kick) {
    c.emit(UiActionKind::KickSeat, 0, slot);
    st.kick_slot = -1;
    if (st.owner_card == 4) st.owner_card = 0;   // [3.5 ODA-AT] the room screen's kick list closes with the kick (Vazgeç goes back to it)
    st.want_default_focus = true;
  } else if (cancel || back_pressed()) {
    st.kick_slot = -1;
    st.want_default_focus = true;
  }
}

// ---- [3.5 ODA-YETKI] the owner card (rulings 213, 214; texts PROPOSED in docs/v35/ODA-YETKI.md)
// UiState::owner_card: 1 = the owner's choices (the room screen's "Yönet" on the owner's own seat): one button per player the room can be
// handed to (outside a game), "Odayı kapat", "Vazgeç"; 2 = "{isim} oda sahibi olsun mu?" (owner_pick = the lobby slot); 3 = "Oda kapansın
// mı?" (also straight from the Tab menu's "Odayı kapat" in a game). The question steps have "Vazgeç" as the default focus; B / Esc goes
// one step back (to the choices when they opened it, else closes the card). Nothing reaches the app before "Devret" / "Kapat"; an owner
// alone in the room closes it without the question (nobody else is removed).
// [3.5 ODA-AT] ruling 253: 4 = "Oyuncu at" (the choices' "Oyuncu at" button, or "Yönet" itself of a room host without the owner powers, a
// LAN room): one button per seat the host may kick ("<n>. <isim>", n = the seat badge's number), "Vazgeç"; a pick asks the kick question.

namespace {
// [3.5 UI-KUCUK] ui_host test hook: the card's lines leave the test text list when it closes (compiled out with BLT2_UI_TEST_HOOKS 0)
void owner_card_texts_forget() {
#if BLT2_UI_TEST_HOOKS
  auto& v = state().bahis_texts;
  v.erase(std::remove_if(v.begin(), v.end(), [](const std::string& t) { return t.rfind("ownercard:", 0) == 0; }), v.end());
#endif
}
int others_in_room(const Ctx& c) {
  int n = 0;
  for (const UiMember& m : c.in.room.members) n += (m.present && !m.is_me && m.owner_slot != c.in.room.my_slot) ? 1 : 0;
  return n;
}
}  // namespace

}  // namespace

// [3.5 UI-KUCUK] ruling 222: "Odadan çık" of the device that serves a LAN / local-play room closes the room for everyone (ruling 210). With
// other players in it the same close question comes first (title, line and buttons as ODA-YETKI's; "Kapat" emits LeaveRoom, which the app
// turns into the leave that closes the room). Alone in the room, or when leaving closes nothing (a member, an internet room): no question.
void leave_room_asked(Ctx& c) {
  UiState& st = state();
  if (!c.in.room.leave_closes || others_in_room(c) == 0) {
    c.emit(UiActionKind::LeaveRoom);
    return;
  }
  if (st.prewarm) return;
  st.owner_card = 3;
  st.owner_card_back = 0;
  st.owner_card_leave = true;
  st.want_default_focus = true;
}

void owner_card_close_asked(Ctx& c, bool from_choices) {
  UiState& st = state();
  st.owner_card_leave = false;
  if (others_in_room(c) == 0) {   // nobody else to remove: no question
    c.emit(UiActionKind::CloseRoom);
    st.owner_card = 0;
    st.want_default_focus = true;
    return;
  }
  st.owner_card = 3;
  st.owner_card_back = from_choices ? 1 : 0;
  st.want_default_focus = true;
}

namespace {

void draw_owner_card(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const UiRoom& room = c.in.room;
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(560.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const float bh = c.f.compact ? 50.0f : 56.0f;
  const bool phone = c.f.mobile_small();
  const float row_h = phone ? 52.0f : (c.f.compact ? 46.0f : 50.0f), row_gap = 8;
  std::vector<int> kicks;   // [3.5 ODA-AT]
  for (const UiMember& m : room.members)
    if (room_kick_target(c, m)) kicks.push_back(m.slot);
  if (st.owner_card == 1 && !room.can_close) st.owner_card = 4;   // the owner powers went (a server change): the kick list stays
  std::vector<int> picks;
  if (st.owner_card == 1 && room.can_transfer)
    for (const UiMember& m : room.members)
      if (m.present && m.can_own) picks.push_back(m.slot);
  if (st.owner_card == 2 && !(room.can_transfer && room.members[size_t(std::clamp(st.owner_pick, 0, kMaxPlayers - 1))].can_own)) {
    st.owner_card = 1;   // the player left (or a game started) while the question was open: back to the choices
  }
  std::string title, line;
  const std::string pick_name = room.members[size_t(std::clamp(st.owner_pick, 0, kMaxPlayers - 1))].name;
  if (st.owner_card == 1) {
    title = c.T("Oda sahibi sensin", "You own the room");
    line = room.can_transfer ? c.T("Odayı bir oyuncuya devredebilir ya da kapatabilirsin.", "You can hand the room to a player or close it.")
                             : c.T("Oyun sürerken odayı kapatabilirsin; sahipliği oyundan sonra devredersin.",
                                   "While a game runs you can close the room; you hand it over after the game.");
  } else if (st.owner_card == 4) {   // [3.5 ODA-AT] PROPOSED texts (docs/v35/ODA-AT.md)
    title = c.T("Oyuncu at", "Kick player");
    line = kicks.empty() ? c.T("Atabileceğin oyuncu yok.", "There is no player you can kick.")
                         : c.T("Odadan atmak istediğin oyuncuyu seç.", "Pick the player to kick from the room.");
  } else if (st.owner_card == 2) {
    title = c.lang == Lang::En ? "Make " + pick_name + " the room owner?" : pick_name + " oda sahibi olsun mu?";
    line = c.T("Oyunu o başlatır, oyuncuları o çıkarır. Sahipliği sana yalnız o geri verebilir.",
               "They start the game and can remove players. Only they can give the room back to you.");
  } else {
    title = c.T("Oda kapansın mı?", "Close the room?");
    line = room.phase == RoomPhase::InMatch || c.in.state == AppState::MatchMenu
               ? c.T("Oyun herkes için biter. Odadaki herkes odadan çıkar, oda listeden kalkar.",
                     "The game ends for everyone. Everyone leaves the room and it disappears from the list.")
               : c.T("Odadaki herkes odadan çıkar, oda listeden kalkar.", "Everyone leaves the room and it disappears from the list.");
  }
  {   // [3.5 UI-KUCUK] the test text list (ui_host only; commas become ';' because the pad script splits on them)
    owner_card_texts_forget();   // the room screen never clears the list: this card's earlier lines go first
    std::string tl = line;
    std::replace(tl.begin(), tl.end(), ',', ';');
    BLT2_TEST_TEXT("ownercard:" + std::to_string(st.owner_card) + (st.owner_card_leave ? ":leave" : ":owner"));
    BLT2_TEST_TEXT("ownercard:title:" + title);
    BLT2_TEST_TEXT("ownercard:line:" + tl);
  }
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float line_h = p.block_height(line, Face::Bold, 17, inner, 23);
  float list_h = 0;
  const char* label = c.T("Sahipliği devret", "Hand over the room");
  const char* none = c.T("Sahipliği verebileceğin oyuncu yok.", "There is no player you can hand the room to.");
  if (st.owner_card == 1 && room.can_transfer) list_h = 30 + (picks.empty() ? 30.0f : float(picks.size()) * (row_h + row_gap)) + 6;
  if (st.owner_card == 1 && !kicks.empty()) list_h += row_h + row_gap + 6;   // [3.5 ODA-AT] the "Oyuncu at" button
  if (st.owner_card == 4) list_h = float(kicks.size()) * (row_h + row_gap) + 6;
  const float h = 30 + title_h + 14 + line_h + 22 + list_h + bh + 30;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, std::min(h, c.f.h - 20));
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, st.owner_card == 3 ? col::kErrorBorder : col::kPanelBorder);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner);
  y += title_h + 14;
  p.text_block(ImVec2(r.x0 + 30, y), line, Face::Bold, 17, col::kSoft, inner, false, 23);
  y += line_h + 22;
  ImGui::PushID("owner_card");
  ImGui::PushID(st.owner_card);
  int picked = -1;
  if (st.owner_card == 1 && room.can_transfer) {
    p.text(ImVec2(r.x0 + 30, y + 12), Align::LeftCenter, Face::Bold, 15, col::kMuted, label);
    y += 30;
    if (picks.empty()) {
      p.text(ImVec2(r.x0 + 30, y + 12), Align::LeftCenter, Face::Bold, 15.5f, col::kSoft, p.fit(none, Face::Bold, 15.5f, inner));
      y += 30;
    }
    for (size_t i = 0; i < picks.size(); ++i) {
      const UiMember& m = room.members[size_t(picks[i])];
      char id[24];
      std::snprintf(id, sizeof id, "own_%d", m.slot);
      if (button(c, Rect::xywh(r.x0 + 30, y, inner, row_h), id, Btn::Nav, std::nullopt, p.fit(m.name, Face::Black, 18, inner - 40), 18, i == 0).clicked)
        picked = m.slot;
      y += row_h + row_gap;
    }
    y += 6;
  }
  bool to_kicks = false;   // [3.5 ODA-AT]
  int kick_pick = -1;
  if (st.owner_card == 1 && !kicks.empty()) {
    to_kicks = button(c, Rect::xywh(r.x0 + 30, y, inner, row_h), "kick_list", Btn::Nav, Icon::Exit, c.T("Oyuncu at", "Kick player"), 18,
                      !room.can_transfer || picks.empty()).clicked;
    y += row_h + row_gap + 6;
  }
  if (st.owner_card == 4) {
    for (size_t i = 0; i < kicks.size(); ++i) {
      const UiMember& m = room.members[size_t(kicks[i])];
      char id[24];
      std::snprintf(id, sizeof id, "kick_%d", m.slot);
      const std::string lbl = std::to_string(m.slot + 1) + ". " + m.name;
      if (button(c, Rect::xywh(r.x0 + 30, y, inner, row_h), id, Btn::Nav, std::nullopt, p.fit(lbl, Face::Black, 18, inner - 40), 18, i == 0).clicked)
        kick_pick = m.slot;
      y += row_h + row_gap;
    }
    y += 6;
  }
  const float gap = 16, bw = (inner - gap) / 2;
  const bool first_default = (st.owner_card != 1 && st.owner_card != 4) || (st.owner_card == 1 && picks.empty() && kicks.empty()) ||
                             (st.owner_card == 4 && kicks.empty());
  const bool cancel = button(c, Rect::xywh(r.x0 + 30, y, st.owner_card == 4 ? inner : bw, bh), "cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 20,
                             first_default).clicked;
  bool go = false;
  if (st.owner_card == 4) {
    // the list has no second button: a pick is the action
  } else if (st.owner_card == 1)
    go = button(c, Rect::xywh(r.x0 + 30 + bw + gap, y, bw, bh), "close", Btn::Danger, Icon::Exit, c.T("Odayı kapat", "Close the room"), 20).clicked;
  else if (st.owner_card == 2)
    go = button(c, Rect::xywh(r.x0 + 30 + bw + gap, y, bw, bh), "give", Btn::Yellow, Icon::Check, c.T("Devret", "Hand over"), 20).clicked;
  else
    go = button(c, Rect::xywh(r.x0 + 30 + bw + gap, y, bw, bh), "close", Btn::Danger, Icon::Exit, c.T("Kapat", "Close"), 20).clicked;
  ImGui::PopID();
  ImGui::PopID();
  if (st.prewarm) return;
  if (kick_pick >= 0) {   // [3.5 ODA-AT] the kick question lies over the list (ui.cpp); its Vazgeç comes back here
    st.kick_slot = kick_pick;
    st.want_default_focus = true;
  } else if (to_kicks) {
    owner_card_texts_forget();
    st.owner_card = 4;
    st.owner_card_back = 1;
    st.want_default_focus = true;
  } else if (picked >= 0) {
    st.owner_card = 2;
    st.owner_pick = picked;
    st.want_default_focus = true;
  } else if (go && st.owner_card == 1) {
    owner_card_close_asked(c, true);
  } else if (go && st.owner_card == 2) {
    c.emit(UiActionKind::TransferHost, 0, st.owner_pick);
    st.owner_card = 0;
    st.want_default_focus = true;
  } else if (go) {
    c.emit(st.owner_card_leave ? UiActionKind::LeaveRoom : UiActionKind::CloseRoom);   // [3.5 UI-KUCUK] a LAN host's "Odadan çık" asked
    owner_card_texts_forget();
    st.owner_card = 0;
    st.owner_card_leave = false;
    st.want_default_focus = true;
  } else if (cancel || back_pressed()) {
    owner_card_texts_forget();
    st.owner_card_leave = false;
    st.owner_card = st.owner_card == 2 ? 1 : ((st.owner_card == 3 || st.owner_card == 4) ? st.owner_card_back : 0);
    st.want_default_focus = true;
  }
}

}  // namespace

void draw_join_code(Ctx& c) { card_layer(c, [](Ctx& cc) { draw_code_card(cc); }); }

void join_code_closed_by_screen() {
  if (!state().prewarm) memo().was_open = false;
}

void draw_kick_confirm(Ctx& c) { card_layer(c, [](Ctx& cc) { draw_kick_card(cc); }); }

void draw_owner_card_layer(Ctx& c) { card_layer(c, [](Ctx& cc) { draw_owner_card(cc); }); }   // [3.5 ODA-YETKI]

}  // namespace blt2::ui::screens
