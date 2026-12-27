// app20/ui/screens/controls_view.cpp -- [3.6 I-EKRAN] the content of Kontroller (controls_view.h), shared by both layouts.
#include "ui/screens/controls_view.h"

#include <algorithm>
#include <cstdio>

#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

const char* ds_name(const std::string& t) {
  if (t == "UP") return "\xE2\x86\x91";
  if (t == "DOWN") return "\xE2\x86\x93";
  if (t == "LEFT") return "\xE2\x86\x90";
  if (t == "RIGHT") return "\xE2\x86\x92";
  return t.c_str();
}

const char* dir_word(const Ctx& c, const std::string& t) {
  if (t == "UP") return c.T("Yukarı", "Up");
  if (t == "DOWN") return c.T("Aşağı", "Down");
  if (t == "LEFT") return c.T("Sol", "Left");
  if (t == "RIGHT") return c.T("Sağ", "Right");
  return nullptr;
}

}  // namespace

ControlsView controls_view(const Ctx& c) {
  const UiControls& ct = c.in.controls;
  const UiParty& party = c.in.party;
  ControlsView v;
  v.player = std::clamp(ct.player, 0, 7);
  int joined_n = 0;
  for (const UiPartySlot& s : party.slots) joined_n += s.joined ? 1 : 0;
  joined_n = std::max(joined_n, std::max(1, party.count));
  // [3.5 PS4-12] [CILA2-UI] K3: a device without a keyboard (Switch, PS4, phone, tablet): P1 is the 1st pad's page, no keyboard toggle
  const bool no_kb = pad_only(c.in.platform) || !c.in.platform.has_keyboard;
  for (int i = 0; i < 8; ++i) {
    ControlsPlayer& pl = v.players[size_t(i)];
    pl.joined = i == 0 || party.slots[size_t(i)].joined || i < joined_n;
    char name[64], sub[64];
    if (i == 0) std::snprintf(name, sizeof name, "P1 \xC2\xB7 %s", own_name(c.in).c_str());
    else if (pl.joined) {
      const std::string& pn = party.slots[size_t(i)].name;
      if (!pn.empty()) std::snprintf(name, sizeof name, "P%d \xC2\xB7 %s", i + 1, pn.c_str());
      else std::snprintf(name, sizeof name, c.T("P%d \xC2\xB7 Oyuncu %d", "P%d \xC2\xB7 Player %d"), i + 1, i + 1);
    } else std::snprintf(name, sizeof name, "P%d", i + 1);
    if (i == 0) std::snprintf(sub, sizeof sub, "%s", no_kb ? c.T("1. kontrolcü", "1st pad") : c.T("Klavye + 1. kontrolcü", "Keyboard + 1st pad"));
    else if (pl.joined) std::snprintf(sub, sizeof sub, c.T("%d. kontrolcü", "Pad %d"), party.slots[size_t(i)].pad_number > 0 ? party.slots[size_t(i)].pad_number : i + 1);
    else std::snprintf(sub, sizeof sub, "%s", c.T("Kontrolcü takılı değil", "No pad"));
    pl.name = name;
    pl.sub = sub;
  }
  const int i = v.player;
  v.kb_view = i == 0 && !no_kb && !(ct.show_p1_pad || state().p1_pad_view);
  char head[96];
  if (i == 0) std::snprintf(head, sizeof head, "P1 \xC2\xB7 %s", v.kb_view ? c.T("Klavye", "Keyboard") : c.T("1. kontrolcü", "1st pad"));
  else std::snprintf(head, sizeof head, c.T("P%d \xC2\xB7 %d. kontrolcü", "P%d \xC2\xB7 pad %d"), i + 1, i + 1);
  v.head = head;
  v.pad_name_row = !v.kb_view;
  v.pad_name = ct.player_pad_name.empty() ? std::string(c.T("Kontrolcü takılı değil", "No pad connected")) : ct.player_pad_name;
  v.other_row = !(no_kb && i == 0);   // [CILA2-UI] K3: no "Klavyeyi ayarla" without a keyboard
  v.other = i == 0 ? (v.kb_view ? c.T("Kontrolcüyü ayarla", "Set up the pad") : c.T("Klavyeyi ayarla", "Set up keyboard")) : c.T("Başka kontrolcü seç", "Pick another pad");
  v.other_enabled = i == 0 || ct.pads.size() > 1;
  const UiListening& ls = ct.listening;
  if (!v.kb_view) {
    v.movement_row = true;
    v.movement = {c.T("Yön tuşları", "D-pad"), c.T("Sol çubuk", "Left stick"), c.T("İkisi", "Both")};
    v.movement_sel = ct.movement == Movement::DPad ? 0 : ct.movement == Movement::LStick ? 1 : 2;
    if (is_ps4(c.in.platform)) {   // [3.5 PS4-12] the PS4's note: its own buttons, the right stick + R2 touch the lower screen
      v.note_glyphs = true;
      v.note = c.T("Sarı harf, oyundaki DS tuşudur. Kontrolcündeki simge farklı olabilir; her satırda kontrolcünün kendi tuşu yazar. Alt ekrana sağ çubukla işaret edip {R2} ile dokunabilirsin.",
                   "The yellow letter is the DS button in the game. Your pad's symbol may differ; every row names the pad's own button. Point at the lower screen with the right stick and touch it with {R2}.");
    } else if (c.in.platform.is_switch) {
      v.note = c.T("Sarı harf, oyundaki DS tuşudur. Kontrolcündeki harf farklı olabilir; her satırda kontrolcünün kendi tuş adı yazar. Alt ekrana kontrolcüdeki imleçle ya da parmağınla dokunabilirsin.",
                   "The yellow letter is the DS button in the game. Your pad may print another letter; every row names the pad's own button. You can touch the lower screen with the controller's cursor or your finger.");
    } else if (c.in.platform.has_touch) {
      v.note = c.T("Sarı harf, oyundaki DS tuşudur. Kontrolcündeki harf farklı olabilir; her satırda kontrolcünün kendi tuş adı yazar. Alt ekrana parmağınla dokunabilirsin.",
                   "The yellow letter is the DS button in the game. Your pad may print another letter; every row names the pad's own button. You can touch the lower screen with your finger.");
    } else {
      v.note = c.T("Sarı harf, oyundaki DS tuşudur. Kontrolcündeki harf farklı olabilir; her satırda kontrolcünün kendi tuş adı yazar. Alt ekrana fareyle dokunulur.",
                   "The yellow letter is the DS button in the game. Your pad may print another letter; every row names the pad's own button. Touch the lower screen with the mouse.");
    }
  }
  const auto add = [&](const std::string& target, const std::string& line1, const std::string& line2, bool is_pad, const char* badge = nullptr) {
    ControlsBinding b;
    b.target = target;
    b.badge = badge != nullptr ? badge : ds_name(target);
    b.line1 = line1;
    b.is_pad = is_pad;
    b.listening = ls.active && ls.is_pad == is_pad && ls.target == target;
    b.line2 = b.listening ? std::string(is_pad ? c.T("Kontrolcüde bir tuşa bas…", "Press a button on the pad…") : c.T("Klavyede bir tuşa bas…", "Press a key…")) : line2;
    b.button = b.listening ? c.T("İptal", "Cancel") : c.T("Değiştir", "Change");
    char id[48];
    std::snprintf(id, sizeof id, "bind_%d_%s_%d", i, target.c_str(), is_pad ? 1 : 0);
    b.id = id;
    v.bindings.push_back(std::move(b));
  };
  if (v.kb_view) {
    for (const UiKeyRow& r : ct.keyboard_rows) {
      const char* dir = dir_word(c, r.action);
      char l2[64];
      if (dir != nullptr) std::snprintf(l2, sizeof l2, "DS %s", dir);
      else std::snprintf(l2, sizeof l2, "%s %s", c.T("DS tuşu", "DS button"), r.action.c_str());
      add(r.action, r.key_label.empty() ? r.key : r.key_label, l2, false);
    }
    // [3.6 D-SAHIP-CEVAP DAR-2] the app's own key (not a DS key): hides and shows the Son An board in a match; the game never sees it
    add(ct.sonan_key.action, ct.sonan_key.key_label.empty() ? ct.sonan_key.key : ct.sonan_key.key_label, c.T("Panoyu gizle / göster", "Hide / show the board"), false,
        c.T("Son An", "Moment"));
  } else {
    // [3.5 PS4-12] the PS4's names; [3.7 Y-MOBIL] H-407: a PlayStation pad pressed on a Mac, Windows or Android too (the rows name the pad's buttons)
    const bool ps_rows = is_ps4(c.in.platform) || c.in.input.pad_ps != 0;
    for (const UiPadRow& r : ct.pad_rows) add(r.ds_button, c.T(r.label), ps_rows ? ps_pad_button_hint(c.in, r.sdl_name, r.hint) : r.hint, true);
    if (i == 0)   // [3.6 D-SAHIP-CEVAP DAR-2] the same app key on P1's pad (device-wide; a party's other pads have none)
      add(ct.sonan_pad.ds_button, c.T(ct.sonan_pad.label), c.T("Panoyu gizle / göster", "Hide / show the board"), true, c.T("Son An", "Moment"));
  }
  v.no_pad = !v.kb_view && ct.pads.empty() && ls.active && ls.is_pad;
  v.no_pad_text = c.T("Kontrolcü takılı değil: önce bir kontrolcü tak.", "No pad connected: plug one in first.");
  return v;
}

void controls_pick(Ctx& c, const ControlsView& v, int player) {
  if (player != v.player) c.emit(UiActionKind::ControlsSelectPlayer, 0, player);
}
void controls_defaults(Ctx& c, const ControlsView& v) { c.emit(UiActionKind::ControlsResetDefaults, 0, v.player); }
void controls_other(Ctx& c, const ControlsView& v) {
  if (!v.other_enabled) return;
  if (v.player == 0) {
    c.emit(UiActionKind::ControlsShowP1Pad, v.kb_view ? 1 : 0);
    state().p1_pad_view = v.kb_view;
  } else {
    c.emit(UiActionKind::ControlsCyclePad, 0, v.player);
  }
}
void controls_movement(Ctx& c, const ControlsView& v, int k) {
  if (k >= 0 && k != v.movement_sel) c.emit(UiActionKind::ControlsSetMovement, int(k == 0 ? Movement::DPad : k == 1 ? Movement::LStick : Movement::Both), v.player);
}
void controls_bind(Ctx& c, const ControlsView& v, const ControlsBinding& b) {
  if (b.listening) c.emit(UiActionKind::ControlsCancelListen, 0, v.player);
  else c.emit(UiActionKind::ControlsBeginListen, b.is_pad ? 1 : 0, v.player, b.target);
}

}  // namespace blt2::ui::screens
