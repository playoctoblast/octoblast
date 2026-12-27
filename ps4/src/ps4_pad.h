// ps4/src/ps4_pad.h -- [3.5 PS4-9] the DualShock 4 as an SDL game controller: the button table and the mapping string, the stylus
// touch key. SDL-free (the host test ps4/tests/pad_test.cpp feeds the string to the host's SDL with virtual joysticks).
//
// What the console's SDL does by itself (PacBrew SDL 2.0.18, src/joystick/ps4/SDL_sysjoystick.c): it lists every pad of a login user as
// "Sony DualShock 4 V2" with 17 buttons, 6 axes and one hat, and ITS OWN game-controller mapping (PS4_JoystickGetGamepadMapping) says
//     a = b0 (cross)  b = b1 (circle)  x = b2 (square)  y = b3 (triangle)  back = b4 (OPTIONS)  start = b6 (TOUCH-PAD CLICK)
//     leftstick b7, rightstick b8, shoulders b9 / b10, d-pad b11..b14, axes 0..3 the sticks, 4 / 5 the triggers (L2 / R2 are axes).
// The console runs of PS4-8 (0103..0108) never logged "provisional mapping added": SDL had already taken that built-in mapping, so
// on the console OPTIONS was the game's Select and the touch-pad click was its Start, the other way round from every other pad
// (Switch: + = Start, - = Select and the Tab-menu hold). PS4-9 therefore always adds its own mapping before a pad is opened (its
// priority is higher than the automatic one), with the one change: OPTIONS = start, TOUCH-PAD CLICK = back (the "-" role: a hold
// opens the Tab menu in a game and the quit card on Ana ekran). The touch-pad's SURFACE is not used (owner, 17 Nov 2026).
// The DS4's SHARE button is not given to applications on the PS4; it cannot be the "-".
#pragma once

#include <string>

namespace blt2::ps4pad {

// SDL joystick button numbers of the console's driver (button_map there)
enum Button : int {
    kCross = 0, kCircle = 1, kSquare = 2, kTriangle = 3, kOptions = 4, kGuideDummy = 5, kTouchpadClick = 6, kL3 = 7, kR3 = 8,
    kL1 = 9, kR1 = 10, kUp = 11, kDown = 12, kLeft = 13, kRight = 14, kL2 = 15, kR2 = 16,
    kButtonCount = 17,
};
// SDL joystick axis numbers of the driver: the sticks are -32767..32767 (0 in the middle), the triggers -32767 (rest) .. 32767
enum Axis : int { kLX = 0, kLY = 1, kRX = 2, kRY = 3, kL2Axis = 4, kR2Axis = 5, kAxisCount = 6 };
constexpr int kHatCount = 1;

struct Row {
    const char* sdl_name;   // SDL's game-controller name of the control
    char kind;              // 'b' button or 'a' axis of the joystick
    int index;              // its number on the console's joystick
    const char* label;      // what the player calls it
};

// Every control the app uses, in the order of the mapping string. L2 / R2 are the two trigger axes; the digital b15 / b16 are not
// mapped (the same press is the axis), and b5 (the guide button) does not exist on the console.
inline constexpr Row kRows[] = {
    {"a", 'b', kCross, "cross"},
    {"b", 'b', kCircle, "circle"},
    {"x", 'b', kSquare, "square"},
    {"y", 'b', kTriangle, "triangle"},
    {"start", 'b', kOptions, "OPTIONS"},
    {"back", 'b', kTouchpadClick, "touch-pad click"},
    {"leftstick", 'b', kL3, "L3"},
    {"rightstick", 'b', kR3, "R3"},
    {"leftshoulder", 'b', kL1, "L1"},
    {"rightshoulder", 'b', kR1, "R1"},
    {"dpup", 'b', kUp, "d-pad up"},
    {"dpdown", 'b', kDown, "d-pad down"},
    {"dpleft", 'b', kLeft, "d-pad left"},
    {"dpright", 'b', kRight, "d-pad right"},
    {"leftx", 'a', kLX, "left stick x"},
    {"lefty", 'a', kLY, "left stick y"},
    {"rightx", 'a', kRX, "right stick x"},
    {"righty", 'a', kRY, "right stick y"},
    {"lefttrigger", 'a', kL2Axis, "L2"},
    {"righttrigger", 'a', kR2Axis, "R2"},
};
inline constexpr int kRowCount = int(sizeof(kRows) / sizeof(kRows[0]));

inline constexpr const char* kMappingName = "PS4 DualShock 4 (Octoblast)";

// "<guid>,<name>,a:b0,b:b1,...,righttrigger:a5," (SDL_GameControllerAddMapping's text)
inline std::string mapping_string(const char* guid) {
    std::string m = std::string(guid ? guid : "") + "," + kMappingName + ",";
    for (const Row& r : kRows) {
        m += r.sdl_name;
        m += ':';
        m += r.kind;
        m += std::to_string(r.index);
        m += ',';
    }
    return m;
}

// The stylus touch key is R2 (the Switch's is ZR). SDL gives the trigger as 0 .. 32767 (the mapping turns the driver's -32767 rest
// value into 0), above kTouchPress it counts as held; the digital b16 of the same trigger counts too, so the touch works even if the
// axis were not delivered. Returns the value docked_stylus::step() takes (its press level is 16000).
constexpr int kTouchPress = 16000;
constexpr int touch_key_value(int r2_axis, bool r2_button) { return r2_button ? 32767 : r2_axis; }
constexpr bool touch_key_held(int r2_axis, bool r2_button) { return touch_key_value(r2_axis, r2_button) > kTouchPress; }

}  // namespace blt2::ps4pad
