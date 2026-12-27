// app20/host/switch/tests/test_kbd_open.cpp -- [3.7 X-KONSOL H-024] kbd_open.h on real Dear ImGui text fields: a text that turns into a
// field when the finger lifts (the room's name), a field touched itself, the confirm button, a cancel, the chat after "send". Beside it the
// rule of 3.6 (a press at most two frames old), which never opened the keyboard for the first of these: the cause of H-024.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "imgui.h"
#include "imgui_internal.h"
#include "kbd_open.h"
#include "swkbd_bridge.h"

using blt2::switch_host::KbdHold;
using blt2::switch_host::KbdOpen;

namespace {

#define CHECK(c, msg)                                                             \
  do {                                                                            \
    if (!(c)) {                                                                   \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);        \
      std::exit(1);                                                               \
    }                                                                             \
  } while (0)

// one screen: the room's name (a label that becomes a field on a click, ui/screens/common.cpp) and the chat field with "send"
struct Screen {
  bool edit = false, focused_once = false;
  bool chat_refocus = false;   // a desktop's chat keeps the focus after Enter; a console's must not
  char name[64] = "Oda", chat[64] = "";
  std::string sent, stored;
  ImVec2 label{100, 100}, chat_pos{100, 300};
  ImVec2 at(ImVec2 p) const { return ImVec2(p.x + 20, p.y + 8); }
  void draw() {
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(1280, 720));
    ImGui::Begin("s", nullptr, ImGuiWindowFlags_NoDecoration);
    ImGui::SetCursorScreenPos(label);
    ImGui::SetNextItemWidth(200);
    if (edit) {
      if (!focused_once) ImGui::SetKeyboardFocusHere();
      focused_once = true;
      const bool sub = ImGui::InputText("##name", name, sizeof name, ImGuiInputTextFlags_EnterReturnsTrue);
      if (sub || ImGui::IsItemDeactivated()) {
        stored = name;
        edit = focused_once = false;
      }
    } else if (ImGui::InvisibleButton("label", ImVec2(200, 20))) {
      edit = true;
    }
    ImGui::SetCursorScreenPos(chat_pos);
    ImGui::SetNextItemWidth(200);
    if (ImGui::InputText("##chat", chat, sizeof chat, ImGuiInputTextFlags_EnterReturnsTrue)) {
      sent = chat;
      chat[0] = 0;
      if (chat_refocus) ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::End();
  }
};

struct Rig {
  Screen s;
  KbdOpen kbd;
  KbdHold hold;
  int opened = 0, opened_36 = 0;
  int age = 999;             // the rule of 3.6: frames since the last finger down / confirm press
  unsigned prev_36 = 0;
  bool pad_down = false;
  Rig() {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    unsigned char* px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    io.Fonts->SetTexID((ImTextureID)(intptr_t)1);
  }
  ~Rig() { ImGui::DestroyContext(); }
  unsigned kb_field = 0;     // the field whose (inline) keyboard is up
  bool let_go = true;        // false: the rule before 3.7 T-CILASON 5 (XK-R3)
  void frame() {
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1280, 720);
    io.DeltaTime = 1.0f / 60.0f;
    hold.frame(pad_down);
    io.AddKeyEvent(ImGuiKey_GamepadFaceDown, pad_down && !hold.on());
    ImGui::NewFrame();
    s.draw();
    ImGui::Render();
    ImGuiID id = ImGui::GetActiveID();
    if (kbd.again(id)) {   // as main_switch.cpp detect_swkbd_activation
      ImGui::ClearActiveID();
      id = 0;
    }
    const unsigned field = id && ImGui::GetInputTextState(id) ? id : 0;
    if (kbd.step(field)) ++opened, kb_field = field;
    if (field && field != prev_36) {
      if (age <= 2) ++opened_36;   // (3.6 let the field go otherwise)
      prev_36 = field;
    } else if (!field) {
      prev_36 = 0;
    }
    if (age < 999) ++age;
  }
  void frames(int n) { while (n-- > 0) frame(); }
  void finger(ImVec2 p, bool down) {
    ImGuiIO& io = ImGui::GetIO();
    if (down && kb_field) {   // as main_switch.cpp: a touch beside the inline keyboard closes it and then reaches the boards
      if (let_go) {
        kbd.closed_by_touch(kb_field);
        if (ImGui::GetActiveID() == kb_field) ImGui::ClearActiveID();
      }
      kb_field = 0;
    }
    if (!down) kbd.finger_up();
    io.AddMousePosEvent(p.x, p.y);
    io.AddMouseButtonEvent(0, down);
    if (down) age = 0;
  }
  void tap(ImVec2 p, int held) {
    finger(p, true);
    frames(held);
    finger(p, false);
    frames(4);
  }
  void close(bool ok, const char* text) {
    blt2::sw_probe::swkbd_feed_result(ImGui::GetIO(), ok, text);
    hold.closed();
  }
};

void the_rooms_name_opens_the_keyboard_on_a_tap() {
  Rig r;
  r.frames(3);
  r.tap(r.s.at(r.s.label), 6);   // a finger stays down ~100 ms
  CHECK(r.s.edit, "the label turned into a field");
  CHECK(r.opened == 1, "the keyboard opens once");
  CHECK(r.opened_36 == 0, "the rule of 3.6 did not open it (H-024)");
  r.frames(30);
  CHECK(r.opened == 1, "it does not open twice while the field stays active");
  r.close(true, "Yeni ad");
  r.frames(10);
  CHECK(!r.s.edit && r.s.stored == "Yeni ad" && r.opened == 1, "the typed name is taken, no second keyboard");
}

void a_cancel_does_not_open_it_again_and_a_new_tap_does() {
  Rig r;
  r.frames(3);
  r.tap(r.s.at(r.s.label), 6);
  CHECK(r.opened == 1, "open");
  r.pad_down = true;   // B closed the keyboard and is still down when the boards get the pads back
  r.close(false, "");
  r.frames(20);
  CHECK(!r.s.edit && r.s.stored == "Oda" && r.opened == 1, "a cancel keeps the name and the keyboard stays closed");
  r.pad_down = false;
  r.frames(3);
  CHECK(r.opened == 1, "nor when the button is let go");
  r.tap(r.s.at(r.s.label), 6);
  CHECK(r.opened == 2, "the next tap opens it");
}

void a_field_touched_itself_opens_once() {
  Rig r;
  r.frames(3);
  r.tap(r.s.at(r.s.chat_pos), 12);
  CHECK(r.opened == 1 && r.opened_36 == 1, "a tap on a field worked before and works");
  r.close(true, "selam");
  r.frames(10);
  CHECK(r.s.sent == "selam" && r.opened == 1, "the chat is sent; the keyboard stays closed");
}

void the_pads_way_is_as_it_was() {
  Rig r;
  r.frames(3);
  ImGui::SetWindowFocus("s");
  ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadDpadDown, true);
  r.frame();
  ImGui::GetIO().AddKeyEvent(ImGuiKey_GamepadDpadDown, false);
  r.frames(3);
  r.pad_down = true;
  r.age = 0;
  r.frames(3);
  r.pad_down = false;
  r.frames(3);
  CHECK(r.opened == 1 && r.opened_36 == 1, "one press on a focused text opens one keyboard");
  r.pad_down = true;   // the confirm button that pressed the keyboard's OK is still down
  r.close(true, "x");
  r.frames(15);
  CHECK(r.opened == 1, "that press does not open the field again");
  r.pad_down = false;
  r.frames(3);
  r.pad_down = true;
  r.frames(3);
  CHECK(r.opened == 2, "a new press does");
}

void a_field_that_keeps_the_focus_after_send_would_open_again() {   // why room.cpp's chat gives it up on a console
  Rig r;
  r.s.chat_refocus = true;
  r.frames(3);
  r.tap(r.s.at(r.s.chat_pos), 3);
  r.close(true, "selam");
  r.frames(10);
  CHECK(r.opened == 2, "the desktop's habit on a console");
}

// [3.7 T-CILASON 5] XK-R3: the keyboard is up, the same field is touched again: it closes, and the next touch opens it
void the_same_field_touched_again_opens_with_the_next_touch() {
  for (const int held : {0, 1, 6}) {   // 0: the finger is down and up inside one frame's events
    for (const bool name : {false, true}) {
      Rig r;
      const ImVec2 at = r.s.at(name ? r.s.label : r.s.chat_pos);
      r.frames(3);
      r.tap(at, 6);
      CHECK(r.opened == 1 && r.kb_field != 0, "open");
      r.tap(at, held);
      r.frames(5);
      CHECK(r.opened == 1 && r.kb_field == 0, "a touch on the field itself closes the keyboard");
      CHECK(ImGui::GetActiveID() == 0 && !r.s.edit, "and lets the field go");
      r.tap(at, 6);
      CHECK(r.opened == 2 && r.kb_field != 0, "the next touch opens it");
    }
  }
  Rig old;   // as it was: the field stays active without a keyboard, no touch opens one
  old.let_go = false;
  old.frames(3);
  for (int i = 0; i < 5; ++i) old.tap(old.s.at(old.s.chat_pos), 6);
  CHECK(old.opened == 1 && ImGui::GetActiveID() != 0, "XK-R3 as it was");
}

// a touch on another field closes the keyboard and opens that field's
void another_field_opens_at_once() {
  Rig r;
  r.frames(3);
  r.tap(r.s.at(r.s.label), 6);
  const unsigned first = r.kb_field;
  r.tap(r.s.at(r.s.chat_pos), 6);
  CHECK(r.opened == 2 && r.kb_field != 0 && r.kb_field != first, "the other field's keyboard");
}

}  // namespace

int main() {
  the_rooms_name_opens_the_keyboard_on_a_tap();
  a_cancel_does_not_open_it_again_and_a_new_tap_does();
  a_field_touched_itself_opens_once();
  the_pads_way_is_as_it_was();
  a_field_that_keeps_the_focus_after_send_would_open_again();
  the_same_field_touched_again_opens_with_the_next_touch();
  another_field_opens_at_once();
  std::printf("test_kbd_open: all checks passed.\n");
  return 0;
}
