// app20/ui/replay/replay_frame.cpp -- standalone frame entry points of the replay screens (task H) with ui::draw's frame
// contract, until ui.cpp dispatches AppState::Replays / MatchKind::Replay itself (docs/V22_REPLAY.md "Wiring note").
// Owner: task H.
#include "imgui.h"
#include "imgui_internal.h"
#include "ui/replay/replay_ui.h"
#include "ui/screens/common.h"
#include "ui/widgets.h"

namespace blt2::ui::replay {

namespace {

constexpr ImGuiWindowFlags kFullFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing |
                                        ImGuiWindowFlags_NoBringToFrontOnFocus;

Ctx make_ctx(const UiFrameInput& in, std::vector<UiAction>& sink) {
  Ctx c(in, sink);
  c.lang = in.settings.language;
  c.f = frame_for(in.window.fb_w, in.window.fb_h, ui_dpi(in.window));
  c.p.S = c.f.px;
  if (in.platform.mobile()) c.f.mob = mobile_class(in.window.fb_w, in.window.fb_h, ui_dpi(in.window));   // [MUI-1]
  return c;
}

void begin_board() {
  ImGui::SetNextWindowPos(ImVec2(0, 0));
  ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
  ImGui::Begin("##board", nullptr, kFullFlags);
}

}  // namespace

void draw_replays_frame(const UiFrameInput& in, const UiReplayList& list, std::vector<ReplayAction>& out) {
  std::vector<UiAction> sink;   // the header's name pill / Ayarlar: not replay actions
  Ctx c = make_ctx(in, sink);
  screens::background(c);
  begin_board();
  c.p.dl = ImGui::GetWindowDrawList();
  draw_replays(c, list, out);
  if (state().want_default_focus && !state().prewarm) {
    // as ui.cpp does for boards without a default item (the empty list): the back pill
    ImGui::SetFocusID(ImGui::GetID("back"), ImGui::GetCurrentWindow());
    ImGui::SetNavCursorVisible(true);
    state().want_default_focus = false;
  }
  ImGui::End();
}

void draw_replay_bar_frame(const UiFrameInput& in, const UiReplayPlayer& pl, std::vector<ReplayAction>& out) {
  std::vector<UiAction> sink;
  Ctx c = make_ctx(in, sink);
  screens::background_sides(c, in.match.ds_rect.w > 0 ? in.match.ds_rect : default_ds_rect(in.window.fb_w, in.window.fb_h));
  begin_board();
  c.p.dl = ImGui::GetWindowDrawList();
  draw_replay_bar(c, pl, out);
  ImGui::End();
}

}  // namespace blt2::ui::replay
