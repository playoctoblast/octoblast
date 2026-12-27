// app20/ui/overlay/leave_guard.cpp -- [v22-s1] V22-BGUARD (PLAN 8.1 ruling 50 "2"; ACIK_ISLER V22-BGUARD): the card the
// session raises when the local B would leave the room on the game's waiting screen (a client's "Join ... Please
// wait.", the host's "Recruiting"). "Odadan çıkmak istediğine emin misin?" with "Hayır" (default focus) and "Evet";
// Esc / B closes it like "Hayır", once the input that raised it has been released. The answer goes out as
// UiActionKind::LeaveGuardAnswer (1 = Evet: the session lets one B through to the game; 0 = Hayır: the B is dropped).
// Same look as the quit card (screens/quit.cpp). While it is up the host routes keys and pads to the UI and the game
// sees released keys. Owner: track B (written with track A).
#include "ui/overlay/overlay.h"
#include "ui/widgets.h"

namespace blt2::ui::overlay {

bool leave_guard_open(const Ctx& c) { return c.in.state == AppState::Match && c.in.match.leave_guard.asking; }

namespace {

// [v22-polish-1] V-2: the keyboard's DS A / DS B keys (Kontroller's P1 rows, default Z / X) answer the card too: B is
// "Hayır", A presses the focused button. Letters and digits only (other bindings keep Enter / Esc).
ImGuiKey ds_key(const Ctx& c, const char* action, char fallback) {
  char k = fallback;
  for (const UiKeyRow& r : c.in.controls.keyboard_rows) {
    if (r.action != action) continue;
    k = r.key.size() == 1 ? r.key[0] : '\0';
    break;
  }
  if (k >= 'a' && k <= 'z') k = char(k - 'a' + 'A');
  if (k >= 'A' && k <= 'Z') return ImGuiKey(ImGuiKey_A + (k - 'A'));
  if (k >= '0' && k <= '9') return ImGuiKey(ImGuiKey_0 + (k - '0'));
  return ImGuiKey_None;
}
bool key_down(ImGuiKey k) { return k != ImGuiKey_None && ImGui::IsKeyDown(k); }
bool key_pressed(ImGuiKey k) { return k != ImGuiKey_None && ImGui::IsKeyPressed(k, false); }

}  // namespace

void draw_leave_guard(Ctx& c) {
  const Painter& p = c.p;
  UiState& st = state();
  if (!st.leave_guard_open) {
    st.leave_guard_open = true;
    st.leave_guard_armed = false;
  }
  // the B that raised the card (a pad's B is ImGui's Cancel, its A is Activate) may still be held: answer nothing until
  // every activate / cancel input is up, so the card never closes itself on the press that opened it
  const ImGuiKey kb_a = ds_key(c, "A", 'Z'), kb_b = ds_key(c, "B", 'X');
  if (!st.leave_guard_armed) {
    const bool held = ImGui::IsKeyDown(ImGuiKey_GamepadFaceRight) || ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown) ||
                      ImGui::IsKeyDown(ImGuiKey_Escape) || ImGui::IsKeyDown(ImGuiKey_Enter) || ImGui::IsKeyDown(ImGuiKey_KeypadEnter) ||
                      ImGui::IsKeyDown(ImGuiKey_Space) || ImGui::IsMouseDown(ImGuiMouseButton_Left) || key_down(kb_a) || key_down(kb_b);
    if (!held) st.leave_guard_armed = true;
  }
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(560.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const char* title = c.T("Odadan çıkmak istediğine emin misin?", "Are you sure you want to leave the room?");
  const char* line = c.in.match.leave_guard.host ? c.T("Oda herkes için kapanır.", "The room closes for everyone.") : nullptr;
  const float title_h = p.block_height(title, Face::Display, 28, inner);
  const float line_h = line != nullptr ? p.block_height(line, Face::Bold, 17, inner, 23) : 0.0f;
  const float bh = c.f.compact ? 50.0f : 56.0f;
  const float h = 30 + title_h + (line != nullptr ? 14 + line_h : 0.0f) + 28 + bh + 30;
  const Rect r = Rect::xywh(c.f.w / 2 - w / 2, std::max(10.0f, c.f.h / 2 - h / 2), w, h);
  p.rect_filled(r.translate(0, 10), 26, col::kBg);
  p.rect_filled(r, 26, col::kPanelSolid);
  p.rect_stroke(r, 26, 3, col::kErrorBorder);
  float y = r.y0 + 30;
  p.text_block(ImVec2(r.x0 + 30, y), title, Face::Display, 28, col::kText, inner);
  y += title_h;
  if (line != nullptr) {
    y += 14;
    p.text_block(ImVec2(r.x0 + 30, y), line, Face::Bold, 17, col::kSoft, inner, false, 23);
    y += line_h;
  }
  y += 28;
  const float gap = 16, bw = (inner - gap) / 2;
  ImGui::PushID("leave_guard");
  const bool no = button(c, Rect::xywh(r.x0 + 30, y, bw, bh), "no", Btn::Nav, std::nullopt, c.T("Hayır", "No"), 20, true).clicked;
  const Hit yes_hit = button(c, Rect::xywh(r.x0 + 30 + bw + gap, y, bw, bh), "yes", Btn::Danger, Icon::Exit, c.T("Evet", "Yes"), 20);
  ImGui::PopID();
  if (!st.leave_guard_armed) {
    nav_suppress_frame();   // [DPAD-1] REV-CILAUI-2: the focus stays on "Hayır" until the card is armed (a nudge of the D-pad with B still held moved it to "Evet")
    return;
  }
  const bool key_a = key_pressed(kb_a), key_b = key_pressed(kb_b);
  if (yes_hit.clicked || (key_a && !key_b && yes_hit.focused)) c.emit(UiActionKind::LeaveGuardAnswer, 1);
  else if (no || back_pressed() || key_a || key_b) c.emit(UiActionKind::LeaveGuardAnswer, 0);
}

}  // namespace blt2::ui::overlay
