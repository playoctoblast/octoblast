// app20/host/switch/swkbd_inline.cpp -- see swkbd_inline.h (Switch B2).
#include "swkbd_inline.h"

#include <cstdio>

namespace blt2::switch_host {

namespace {

InlineKeyboard* g_kbd = nullptr;   // libnx's inline callbacks carry no user pointer

void cb_finished_init() {
  if (g_kbd) g_kbd->on_init();
}
void cb_cancel() {
  if (g_kbd) g_kbd->on_cancel();
}
void cb_changed(const char* s, SwkbdChangedStringArg*) {
  if (g_kbd) g_kbd->on_changed(s);
}
void cb_enter(const char* s, SwkbdDecidedEnterArg*) {
  if (g_kbd) g_kbd->on_enter(s);
}

// characters (code points) of a UTF-8 string: the cursor position swkbd counts in
s32 utf8_chars(const std::string& s) {
  s32 n = 0;
  for (unsigned char ch : s) n += (ch & 0xC0) != 0x80 ? 1 : 0;
  return n;
}

}  // namespace

InlineKeyboard::~InlineKeyboard() { close(); }

void InlineKeyboard::fail(const char* what, Result rc) {
  char buf[96];
  std::snprintf(buf, sizeof buf, "%s rc=0x%x", what, unsigned(rc));
  std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard unavailable: %s (full-screen keyboard from now on)\n", buf);
  give_up(buf);
}

void InlineKeyboard::give_up(const char* why) {
  if (!failed_) failure_ = why ? why : "?";
  failed_ = true;
  close();
}

bool InlineKeyboard::show(const std::string& text, int max_chars, bool numpad, double now_s) {
  if (failed_) return false;
  if (!started_) {
    Result rc = swkbdInlineCreate(&kbd_);
    if (R_FAILED(rc)) {
      fail("swkbdInlineCreate", rc);
      return false;
    }
    created_ = true;
    g_kbd = this;
    rc = swkbdInlineLaunchForLibraryApplet(&kbd_, SwkbdInlineMode_AppletDisplay, 0);
    if (R_FAILED(rc)) {
      fail("swkbdInlineLaunchForLibraryApplet", rc);
      return false;
    }
    // libnx: set after the launch
    swkbdInlineSetFinishedInitializeCallback(&kbd_, cb_finished_init);
    swkbdInlineSetDecidedCancelCallback(&kbd_, cb_cancel);
    swkbdInlineSetChangedStringCallback(&kbd_, cb_changed);
    swkbdInlineSetDecidedEnterCallback(&kbd_, cb_enter);
    started_ = true;
    initialized_ = false;
    std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard applet launched (AppletDisplay)\n");
  }
  swkbdInlineMakeAppearArg(&pending_arg_, numpad ? SwkbdType_NumPad : SwkbdType_Normal);
  swkbdInlineAppearArgSetStringLenMax(&pending_arg_, max_chars > 0 ? max_chars : 1);
  swkbdInlineSetInputText(&kbd_, text.c_str());
  swkbdInlineSetCursorPos(&kbd_, utf8_chars(text));
  text_ = text;
  outcome_ = Outcome::None;
  outcome_text_.clear();
  pending_appear_ = true;
  want_visible_ = true;
  show_at_s_ = now_s;
  return true;
}

void InlineKeyboard::hide() {
  pending_appear_ = false;
  if (started_ && want_visible_) swkbdInlineDisappear(&kbd_);
  want_visible_ = false;
}

void InlineKeyboard::close() {
  pending_appear_ = false;
  want_visible_ = false;
  if (created_) {
    swkbdInlineClose(&kbd_);   // tells a running applet to exit and waits for it
    std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard applet closed\n");
  }
  created_ = false;
  started_ = false;
  initialized_ = false;
  state_ = SwkbdState_Inactive;
  if (g_kbd == this) g_kbd = nullptr;
}

void InlineKeyboard::update(double now_s) {
  (void)now_s;
  if (!started_) return;
  SwkbdState st = state_;
  const Result rc = swkbdInlineUpdate(&kbd_, &st);
  if (R_FAILED(rc)) {
    fail("swkbdInlineUpdate", rc);
    return;
  }
  const SwkbdState before = state_;
  state_ = st;
  if (st != SwkbdState_Inactive) initialized_ = true;
  if (before != st) std::fprintf(stderr, "[blt2][switch][kbd] inline state %d -> %d\n", int(before), int(st));
  if (pending_appear_ && initialized_) {
    swkbdInlineAppear(&kbd_, &pending_arg_);   // sent to the applet by the next swkbdInlineUpdate
    pending_appear_ = false;
  }
  if (initialized_ && st == SwkbdState_Inactive) {   // the applet is gone (the system closed it): start it again next time
    std::fprintf(stderr, "[blt2][switch][kbd] inline keyboard applet exited\n");
    close();
    return;
  }
  // the applet hid itself after OK / cancel
  if (want_visible_ && !pending_appear_ && before == SwkbdState_Disappearing && st == SwkbdState_Initialized) want_visible_ = false;
}

bool InlineKeyboard::visible() const {
  return want_visible_ || state_ == SwkbdState_Appearing || state_ == SwkbdState_Shown;
}

double InlineKeyboard::waiting_s(double now_s) const {
  if (!want_visible_ || state_ == SwkbdState_Shown) return 0.0;
  return now_s - show_at_s_;
}

int InlineKeyboard::height_px() {
  if (started_ && initialized_) {
    const s32 h = swkbdInlineGetMaxHeight(&kbd_);
    if (h > 40 && h < 720) return int(h);
  }
  return 400;   // estimate: the keytop of the 1280x720 inline keyboard
}

bool InlineKeyboard::touch_on_keyboard(int x, int y) {
  if (!started_ || !visible()) return false;
  return swkbdInlineIsUsedTouchPointByKeyboard(&kbd_, s32(x), s32(y));
}

void InlineKeyboard::on_enter(const char* s) {
  outcome_ = Outcome::Entered;
  outcome_text_ = s ? s : "";
  text_ = outcome_text_;
  want_visible_ = false;
}

void InlineKeyboard::on_cancel() {
  outcome_ = Outcome::Cancelled;
  outcome_text_.clear();
  want_visible_ = false;
}

InlineKeyboard::Outcome InlineKeyboard::take_outcome(std::string* text) {
  const Outcome o = outcome_;
  if (text) *text = outcome_text_;
  outcome_ = Outcome::None;
  outcome_text_.clear();
  return o;
}

}  // namespace blt2::switch_host
