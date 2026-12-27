// app20/ui/screens/quit.cpp -- task E (U3-Q1, PLAN 8.1 rulings 41/44): the visible quit. The confirmation card
// "Uygulama kapatılsın mı?" with "Vazgeç" (default focus) and "Kapat"; Esc / B closes it like Vazgeç. Opened by
// Esc / B on Ana ekran, by "Uygulamayı kapat" in the Tab menu (always) and by Ayarlar's button while a match runs
// (opened from the Tab menu). "Kapat" emits Quit, which takes the window-close path (AppMachine::quit keeps the room
// while a match runs). UI-local: nothing reaches the app before Kapat. On the Switch only over the Tab menu and Ayarlar
// (G06 fix F2: the Switch host maps Quit to the platform exit), and on Ana ekran by holding − for 0.6 s (SW-A2: the host
// sets UiInputInfo::quit_chord for one frame). Owner: track B.
//
// [W1-QUIT] SW-QUIT-CANCEL: a touch or a mouse click on the card's empty space (the dim background, the title) hides ImGui's
// navigation cursor, and while it is hidden a pad's A activates nothing; only a D-pad press brings the cursor back (the left
// stick never moves ImGui's focus). B kept working, "Vazgeç" did not. Vazgeç is the safe answer, so on this card A with the
// cursor hidden closes it like Vazgeç (the focus may be on Kapat then; closing is the harmless choice).
#include "imgui_internal.h"
#include "ui/screens/common.h"
#include "ui/screens/screens.h"

namespace blt2::ui::screens {

const char* quit_match_line(const Ctx& c) {
  if (c.in.match.kind == MatchKind::Room || (c.in.match.kind == MatchKind::Party && c.in.match.menu_runs)) {   // [3.7 X-GIRIS H-353] a returned player's seat too
    // [v3 T2] ruling 69 F2: in a host-migration room the host's bomber stands too (relay host statue)
    return c.in.room.i_am_host && !c.in.room.host_leave_keeps_match
               ? c.T("Oyun herkes için biter.", "The game ends for everyone.")
               : c.T("Oyun diğerleri için sürer, karakterin yerinde durur.",
                     "The game goes on for the others; your character stays where it is.");
  }
  return c.T("Oyunun kaydetmediği ilerleme kaybolur.", "Progress the game has not saved is lost.");
}

bool quit_offered(const UiFrameInput& in) {
  if (in.platform.kind == PlatformKind::IOS) return false;   // [3.7 Q-IOS3] an iPhone / iPad app has no quit of its own (Apple's rule): the system closes it
  return !in.platform.is_switch || in.state == AppState::MatchMenu || in.state == AppState::Settings ||
         in.state == AppState::Home;   // SW-A2: Ana ekran by the − hold (UiInputInfo::quit_chord), never by B
}

QuitCardInfo& quit_card_info() {
  static QuitCardInfo info;
  return info;
}

void quit_card_closed_by_screen() {
  QuitCardInfo& q = quit_card_info();
  if (!q.open || state().prewarm) return;
  q.open = false;
  ++q.closed;
  q.closed_by = "screen";
}

void open_quit_confirm(const Ctx& c, bool match_wording, unsigned int return_id) {
  UiState& st = state();
  if (st.prewarm || !quit_offered(c.in)) return;
  st.quit_opened_frame = ImGui::GetFrameCount();
  st.quit_confirm = true;
  st.quit_confirm_match = match_wording;
  st.quit_return_id = return_id;
  st.want_default_focus = true;   // "Vazgeç"
}

namespace {

void close_quit_confirm(const char* by) {
  UiState& st = state();
  if (!st.prewarm) {
    QuitCardInfo& q = quit_card_info();
    q.open = false;
    ++q.closed;
    q.closed_by = by;
  }
  st.quit_confirm = false;
  if (st.quit_return_id != 0) {
    st.nav_target = st.quit_return_id;   // the opener takes the focus back when it is drawn (widgets.cpp hit)
    st.nav_target_frame = ImGui::GetFrameCount();
  } else {
    st.want_default_focus = true;
  }
  st.quit_return_id = 0;
}

}  // namespace

static void draw_quit_confirm_card(Ctx& c) {
  const Painter& p = c.p;
  const UiState& st = state();
  p.rect_filled(c.full(), 0, col::kDim);
  const float w = std::min(520.0f, c.f.w - 40);
  const float inner = w - 2 * 30;
  const char* title = c.T("Uygulama kapatılsın mı?", "Quit the app?");
  const char* line = st.quit_confirm_match ? quit_match_line(c) : nullptr;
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
  // [W1-QUIT] read before the buttons are drawn: this is the cursor state ImGui's NavUpdate saw for this frame's A. Not on the
  // card's first frame (a double tap of the A that opened it must not answer by itself).
  const bool a_hidden = !nav_cursor_visible() && !st.prewarm && ImGui::GetFrameCount() > st.quit_opened_frame + 1 &&
                        ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown, false);
  ImGui::PushID("quit_confirm");
  const ImGuiID cancel_id = ImGui::GetID("cancel"), quit_id = ImGui::GetID("quit");
  const bool cancel = button(c, Rect::xywh(r.x0 + 30, y, bw, bh), "cancel", Btn::Nav, std::nullopt, c.T("Vazgeç", "Cancel"), 20, true).clicked;
  const bool quit = button(c, Rect::xywh(r.x0 + 30 + bw + gap, y, bw, bh), "quit", Btn::Danger, Icon::Exit, c.T("Kapat", "Quit"), 20).clicked;
  ImGui::PopID();
  if (!st.prewarm) {   // the host's log reads this (Switch: [blt2][switch][quitcard])
    QuitCardInfo& q = quit_card_info();
    if (!q.open) ++q.opened;
    q.open = true;
    q.nav_cursor_visible = nav_cursor_visible();
    const ImGuiID nav = ImGui::GetCurrentContext()->NavId;
    q.focus = nav == cancel_id ? 1 : nav == quit_id ? 2 : 0;
  }
  if (quit) {
    c.emit(UiActionKind::Quit);
    state().quit_confirm = false;
    state().quit_return_id = 0;
    if (!st.prewarm) {
      QuitCardInfo& q = quit_card_info();
      q.open = false;
      ++q.closed;
      q.closed_by = "kapat";
    }
  } else if (cancel || back_pressed() || a_hidden) {
    if (a_hidden && !cancel && !back_pressed()) ++quit_card_info().pad_a_hidden;
    close_quit_confirm(cancel ? "vazgec" : back_pressed() ? "back" : "pad_a_hidden");
  }
}

// [AND-FIX1] AND-QUIT: in a layer above the Tab menu's scrolling rows, so a touch reaches Vazgeç / Kapat (see card_layer)
void draw_quit_confirm(Ctx& c) { card_layer(c, [](Ctx& cc) { draw_quit_confirm_card(cc); }); }

}  // namespace blt2::ui::screens
