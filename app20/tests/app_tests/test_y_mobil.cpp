// app20/tests/app_tests/test_y_mobil.cpp -- [3.7 Y-MOBIL] the SDL-free decisions of the phone / pad-icon parity job:
//   * host/common/input_kind.h: SDL_GameControllerGetType -> UiInputInfo::pad_ps (PS3 / PS4 / PS5 only), and which key presses count as a
//     hardware keyboard on a phone (letters, digits, Enter, Esc, arrows, F keys, modifiers; never the back key, the volume keys, or anything
//     while the on-screen keyboard is up);
//   * ui/pad_hint.h: the PlayStation glyphs follow the pad in hand on a Mac, Windows or Android (only while a pad was used last), the PS4 keeps
//     its own table; the chips of the "−" button (SHARE / CREATE / SELECT) and of start (OPTIONS / START).
#include <string>

#include "host/common/input_kind.h"
#include "test_main.h"
#include "ui/pad_hint.h"

using namespace blt2;

TEST(y_mobil_pad_ps_of_sdl_type) {
  // SDL_GameControllerType: 0 unknown, 1 Xbox 360, 2 Xbox One, 3 PS3, 4 PS4, 5 Switch Pro, 6 virtual, 7 PS5, 8.. Luna, Stadia, Shield, Joy-Cons
  CHECK_EQ(int(host::pad_ps_of_sdl_type(3)), 3);
  CHECK_EQ(int(host::pad_ps_of_sdl_type(4)), 4);
  CHECK_EQ(int(host::pad_ps_of_sdl_type(7)), 5);
  for (int t : {0, 1, 2, 5, 6, 8, 9, 10, 11, 12, 13, -1, 99}) CHECK_EQ(int(host::pad_ps_of_sdl_type(t)), 0);
}

TEST(y_mobil_hardware_keyboard_key) {
  // SDL scancodes (USB HID usage ids): A = 4, Z = 29, 1 = 30, Enter = 40, Esc = 41, Backspace = 42, Tab = 43, Space = 44, F1 = 58, Right = 79,
  // Up = 82, KP_PERIOD = 99, LCTRL = 224, RGUI = 231
  for (int sc : {4, 29, 30, 40, 41, 42, 43, 44, 58, 79, 82, 99, 224, 231}) {
    CHECK(host::hardware_keyboard_key(sc, false));
    CHECK(!host::hardware_keyboard_key(sc, true));   // the on-screen keyboard's own keys never count
  }
  // AC_BACK (Android's back key) = 270, VOLUMEUP = 128, VOLUMEDOWN = 129, MUTE = 127, MENU = 118, AUDIOPLAY = 261, unknown = 0
  for (int sc : {270, 128, 129, 127, 118, 261, 0, 100, 232}) CHECK(!host::hardware_keyboard_key(sc, false));
}

TEST(y_mobil_ps_pad_glyphs) {
  UiFrameInput in;
  in.platform.kind = PlatformKind::Mac;
  in.input.last_device = InputDevice::Pad;
  // an Xbox pad (or no pad type): the SDL names stay
  CHECK(!ui::ps_pad(in));
  CHECK(!ui::ps_glyphs(in));
  // a DualShock 4 on the Mac
  in.input.pad_ps = 4;
  CHECK(ui::ps_pad(in));
  CHECK(ui::ps_glyphs(in));
  CHECK_EQ(std::string(ui::ps_select_chip(in)), std::string("{SHARE}"));
  CHECK_EQ(ui::ps_pad_button_hint(in, "a", "A"), std::string("\xE2\x9C\x95"));      // cross confirms (SDL's own layout)
  CHECK_EQ(ui::ps_pad_button_hint(in, "b", "B"), std::string("\xE2\x97\x8B"));      // circle
  CHECK_EQ(ui::ps_pad_button_hint(in, "leftshoulder", "LB"), std::string("{L1}"));
  CHECK_EQ(ui::ps_pad_button_hint(in, "righttrigger", "RT"), std::string("{R2}"));
  CHECK_EQ(ui::ps_pad_button_hint(in, "start", "Start"), std::string("{OPTIONS}"));
  CHECK_EQ(ui::ps_pad_button_hint(in, "back", "Back"), std::string("{SHARE}"));
  CHECK_EQ(ui::ps_pad_button_hint(in, "dpup", "D-pad up"), std::string("D-pad up"));   // no PS name: the row's own words
  // a DualSense: CREATE; a DualShock 3: SELECT and START
  in.input.pad_ps = 5;
  CHECK_EQ(ui::ps_pad_button_hint(in, "back", "Back"), std::string("{CREATE}"));
  in.input.pad_ps = 3;
  CHECK_EQ(ui::ps_pad_button_hint(in, "back", "Back"), std::string("{SELECT}"));
  CHECK_EQ(ui::ps_pad_button_hint(in, "start", "Start"), std::string("{START}"));
  // the keyboard or the mouse used last: the hints are not the pad's (no glyphs), even with the PS pad still connected
  in.input.pad_ps = 4;
  in.input.last_device = InputDevice::Keyboard;
  CHECK(!ui::ps_pad(in));
  in.input.last_device = InputDevice::Touch;
  CHECK(!ui::ps_pad(in));
  // Android and Windows the same as the Mac
  in.input.last_device = InputDevice::Pad;
  in.platform.kind = PlatformKind::Android;
  CHECK(ui::ps_pad(in));
  in.platform.kind = PlatformKind::Windows;
  CHECK(ui::ps_pad(in));
  // the PS4 app: its own table (OPTIONS = start, the touch-pad click = back), never the desktop one
  in.platform.kind = PlatformKind::Ps4;
  in.input.pad_ps = 0;
  CHECK(!ui::ps_pad(in));
  CHECK(ui::ps_glyphs(in));
  CHECK_EQ(ui::ps_pad_button_hint(in, "back", "Back"), std::string("{PAD}"));
  CHECK_EQ(std::string(ui::ps_select_chip(in)), std::string("{PAD}"));
}
