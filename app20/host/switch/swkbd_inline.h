// app20/host/switch/swkbd_inline.h -- Switch B2: libnx's inline software keyboard for text fields in a room
// (docs/SWITCH_PHASE_B.md 1, docs/SWITCH_B2.md). Unlike swkbdShow it does not block: the applet runs beside the app
// (SwkbdInlineMode_AppletDisplay: the applet draws itself over the app's layer), swkbdInlineUpdate() is called once per
// frame, and the text arrives through callbacks. The main loop, the lobby events (a Launch) and the network keep going.
//
// Open for the console (cannot be checked on the desk): whether the applet draws over the SDL renderer's layer, whether it
// takes the pads exclusively (the host suppresses pad and keyboard-area touch input while it is visible either way), and
// how long the first launch takes. Any failure marks it unavailable for the run; the host then uses the full-screen
// keyboard with auto-unready (switch_room_policy.h).
#pragma once

#include <switch.h>

#include <string>

namespace blt2::switch_host {

class InlineKeyboard {
 public:
  enum class Outcome : uint8_t { None, Entered, Cancelled };

  InlineKeyboard() = default;
  ~InlineKeyboard();
  InlineKeyboard(const InlineKeyboard&) = delete;
  InlineKeyboard& operator=(const InlineKeyboard&) = delete;

  bool available() const { return !failed_; }
  const std::string& failure() const { return failure_; }
  // marks it unavailable for the rest of the run (watchdog), closing the applet
  void give_up(const char* why);

  // Starts the applet (hidden) if needed and asks it to appear with `text`. False when it cannot (then unavailable).
  bool show(const std::string& text, int max_chars, bool numpad, double now_s);
  void hide();
  // Exits the applet (a session starts, the room was left, shutdown). It is started again on the next show().
  void close();
  // Once per frame while started: swkbdInlineUpdate + callbacks.
  void update(double now_s);

  bool started() const { return started_; }
  // asked to appear and not yet hidden by the applet (Appearing, Shown, or the request still pending)
  bool visible() const;
  bool shown() const { return state_ == SwkbdState_Shown; }
  // seconds since show() while it has not reached Shown (the watchdog's input); 0 once shown or hidden
  double waiting_s(double now_s) const;
  // the keyboard's height above the bottom of the 1280x720 screen (a fallback estimate before the applet reports it)
  int height_px();
  bool touch_on_keyboard(int x, int y);
  const std::string& text() const { return text_; }
  int state() const { return int(state_); }
  Outcome take_outcome(std::string* text);

  // libnx callbacks (no user pointer: one instance per process)
  void on_init() { initialized_ = true; }
  void on_changed(const char* s) { text_ = s ? s : ""; }
  void on_enter(const char* s);
  void on_cancel();

 private:
  void fail(const char* what, Result rc);

  SwkbdInline kbd_{};
  bool created_ = false;
  bool started_ = false;
  bool initialized_ = false;
  bool failed_ = false;
  bool pending_appear_ = false;
  bool want_visible_ = false;
  SwkbdAppearArg pending_arg_{};
  SwkbdState state_ = SwkbdState_Inactive;
  double show_at_s_ = 0.0;
  std::string failure_;
  std::string text_;
  std::string outcome_text_;
  Outcome outcome_ = Outcome::None;
};

}  // namespace blt2::switch_host
