// app20/ui/screens/guest_entry.cpp -- [3.5 YEREL-AD] the name sheet of a local guest ("Adı değiştir"): the guests of this device (P2..P8) type their
// own name instead of "Oyuncu N". One card over the Parti board and over the room screen, the same on every platform:
//   * opened by the pencil on the guest's card (mouse, touch, keyboard, the P1 pad's focus) or by the guest's OWN pad (its Y, the app opens it:
//     UiGuestEntry::by_pad); the guest's pad then confirms with A / Start and cancels with B (the app reads those pad presses); on a console
//     its confirm button opens the system keyboard for the field ([3.7 X-KONSOL H-031] type_serial), whose OK is the sheet's Tamam;
//   * the typing is the platform's own text entry through the same text_field the settings' name uses (desktop keyboard, the Switch's system
//     keyboard, a phone's soft keyboard); the PS4 has no such path (UiPlatform::text_entry): the pencil is not drawn there;
//   * the field takes at most 10 characters (player 1's rule); an empty name = "Oyuncu N" again.
// UI-local while open: nothing reaches the app before Tamam (GuestNameCommit) or Vazgeç (GuestNameCancel).
#include "imgui_internal.h"
#include "ui/guest_name.h"   // [3.7 T-CILA4]
#include "ui/screens/common.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

namespace {

struct EntryMemo {
  bool was_open = false;
  uint32_t confirm_seen = 0;
  uint32_t type_seen = 0;   // [3.7 X-KONSOL H-031]
  int first_frame = 0;
};
EntryMemo& memo() {
  static EntryMemo m;
  return m;
}

void draw_card(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  const UiGuestEntry& ge = c.in.guest_entry;
  EntryMemo& mm = memo();
  const bool first = !mm.was_open;
  if (!st.prewarm) {
    if (first) {
      mm.confirm_seen = ge.confirm_serial;
      mm.type_seen = ge.type_serial;
      mm.first_frame = ImGui::GetFrameCount();
    }
    mm.was_open = true;
  }
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(520.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const char* title = c.T("Adı değiştir", "Change name");
  char sub[48];
  std::snprintf(sub, sizeof sub, "P%d", ge.seat + 1);
  char def_tr[32];
  std::snprintf(def_tr, sizeof def_tr, "Oyuncu %d", ge.seat + 1);   // what an empty name becomes (the servers' own default is Turkish too)
  const std::string def_s = guest_name_shown(c, def_tr);   // [3.7 T-CILA4] ruling 317: drawn "Player N" in English
  const char* def = def_s.c_str();
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float fh = c.f.mobile_small() ? 56.0f : 52.0f;
  const float bh = c.f.mobile_small() ? 56.0f : (c.f.compact ? 50.0f : 56.0f);
  const float h = 30 + title_h + 6 + 22 + 18 + fh + 24 + bh + 30;
  const float kb = c.in.window.kb_inset_px / c.p.S;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2 - (kb > 1.0f ? 40.0f : 0.0f)), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kFocus);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner);
  y += title_h + 6;
  p.text(ImVec2(r.x0 + 30, y + 11), Align::LeftCenter, Face::Black, 16, col::kSoft, sub);
  y += 22 + 18;

  ImGui::PushID("guest_entry");
  if (first && !st.prewarm) {   // a pad starts on the field (the Switch's keyboard opens on its press)
    st.nav_target = ImGui::GetID("##field_guest_name");
    st.nav_target_frame = ImGui::GetFrameCount();
  }
  const bool pad_types = !st.prewarm && ge.type_serial != mm.type_seen;   // [3.7 X-KONSOL H-031] the guest's own pad opens the console's keyboard
  if (pad_types) mm.type_seen = ge.type_serial;
  const bool focus_now = pad_types || (first && !pad_only(c.in.platform));   // [3.5 PS4-12]   // a keyboard / soft keyboard types at once; the Switch's opens on a press
  const FieldResult fr = text_field(c, Rect::xywh(r.x0 + 30, y, inner, fh), "guest_name", ge.current, def, 19, 10, false, focus_now);
  y += fh + 24;
  const float gap = 16, bw = (inner - gap) / 2;
  const bool cancel = button(c, Rect::xywh(r.x0 + 30, y, bw, bh), "cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 20).clicked;
  const bool ok = button(c, Rect::xywh(r.x0 + 30 + gap + bw, y, bw, bh), "ok", Btn::Yellow, Icon::Check, c.T("Tamam", "OK"), 20).clicked;
  ImGui::PopID();
  if (st.prewarm) return;
  const bool pad_ok = ge.confirm_serial != mm.confirm_seen;   // the guest's own pad confirmed
  const bool back = !fr.active && !first && back_pressed();
  if (ok || fr.submitted || pad_ok) {
    c.emit(UiActionKind::GuestNameCommit, 0, -1, fr.text);
    mm.was_open = false;
  } else if (cancel || back) {
    c.emit(UiActionKind::GuestNameCancel);
    mm.was_open = false;
  }
}

}  // namespace

void draw_guest_entry(Ctx& c) { card_layer(c, [](Ctx& cc) { draw_card(cc); }); }

void guest_entry_closed_by_screen() {
  if (!state().prewarm) memo().was_open = false;
}

}  // namespace blt2::ui::screens
