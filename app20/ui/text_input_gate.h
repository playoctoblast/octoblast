// app20/ui/text_input_gate.h -- [AND-KB] when a text field opens the soft keyboard starts, when it closes it stops (header only, no ImGui, no SDL).
//
// Why a gate of our own: ImGui's SDL backend calls SDL_StartTextInput() on Android every time the field's input position changes, and
// SDL_StartTextInput() shows the keyboard again each time. The system Back key (or the keyboard's own "hide" key) hides the keyboard, the
// field stays focused, the chat lifts down over the freed space, the position changes, the backend starts text input again: the keyboard
// "came back at once" (MUI-2 known issue 1). The backend's Android start/stop is gone (third_party/imgui/backends/imgui_impl_sdl2.cpp);
// the UI decides, once per field, through a sink that the platform registers:
//   * Android (android/src/android_main.cpp): start = SDL_StartTextInput() + the field's rectangle, stop = SDL_StopTextInput();
//   * desktop, Switch (own inline keyboard): no sink, nothing changes;
//   * ui_host: a recorder (the tests).
//
// The gate's rule, once per frame (update): `want` = a text field is being edited this frame, `inset_px` = the soft keyboard's height
// (UiWindow::kb_inset_px, 0 = none), `dt_s` = the frame time.
//   want turns true        -> Start (the keyboard comes up; "seen" is false until the system reports a height > 0);
//   want turns false       -> Stop;
//   keyboard seen, then 0 for kGoneAfterS -> CloseField: the keyboard was hidden by the system (Back, the IME's hide key, a rotation
//                            that the IME did not survive). The field is deactivated like the keyboard (the text stays), Stop is
//                            sent, and the next Back is the app's own back. The delay covers a rotation, where the inset drops
//                            to 0 for a moment before the new keyboard height arrives.
// A hardware keyboard shows no soft keyboard: the height is never > 0 there, so nothing is ever closed by this rule.
#pragma once

#include <functional>
#include <utility>

namespace blt2::ui {

struct TextInputSink {
  std::function<void(int x, int y, int w, int h)> start;   // the field's rectangle in framebuffer pixels
  std::function<void()> stop;
  std::function<void(int x, int y, int w, int h)> rect;    // the field moved while the keyboard is up
};

inline TextInputSink& text_input_sink() {
  static TextInputSink s;
  return s;
}
inline void set_text_input_sink(TextInputSink s) { text_input_sink() = std::move(s); }

class TextInputGate {
 public:
  enum class Act { None, Start, Stop, CloseField };
  static constexpr float kGoneAfterS = 0.35f;

  Act update(bool want, int inset_px, float dt_s) {
    if (want && !active_) {
      active_ = true;
      seen_ = false;
      gone_s_ = 0;
      return Act::Start;
    }
    if (!want && active_) {
      active_ = false;
      return Act::Stop;
    }
    if (!active_) return Act::None;
    if (inset_px > 0) {
      seen_ = true;
      gone_s_ = 0;
    } else if (seen_) {
      gone_s_ += dt_s;
      if (gone_s_ >= kGoneAfterS) {
        active_ = false;
        return Act::CloseField;
      }
    }
    return Act::None;
  }
  bool active() const { return active_; }
  bool keyboard_seen() const { return seen_; }
  void reset() { *this = TextInputGate(); }

 private:
  bool active_ = false;
  bool seen_ = false;
  float gone_s_ = 0;
};

}  // namespace blt2::ui
