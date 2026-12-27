// ios/app/src/pad_kinds.h -- [3.7 Q-KOL] H-474: the game controllers as the GameController framework describes them to SDL's MFi driver
// (SDL_mfijoystick.m reads productCategory, vendorName and the element names; nothing else picks the mapping). TEST material: the TEST app's `gcpad`
// verb (ios_fake_pads.mm) and ios/tests/q_kol_pads_test.mm build fake GCControllers from it. The categories are the strings SDL compares with; the
// element names are the framework's own constants and the names SDL looks for. NO list was read from a real controller: which elements a real
// pad has beyond these can only be seen in the log of a device ("[ios] pads: connected", ios_pads.mm).
// The owner's two pads (Razer Kishi, 8BitDo): which category iOS gives them is NOT known here either, so each has a row per category it may come
// with. An 8BitDo copies another maker's pad, by the mode it was switched on in. Its name here is its own, so that only the category decides; under
// the copied pad's own name it is that pad's row (switch_pro, ds4, xbox). What is printed on the buttons never reaches the app.
#pragma once

namespace octo_ios {

struct PadKind {
  const char* id;
  const char* vendor_name;
  const char* category;
  const char* extra;   // the elements besides kPadCommon, separated by '|'
  int sdl_type;        // SDL_GameControllerType SDL 2.32 gives it (0 unknown, 2 Xbox One, 4 PS4, 5 Switch Pro, 7 PS5, 13 Joy-Con pair)
  int ps, family;      // host/common/input_kind.h PadWords
};

// every kind: the diamond, the shoulders and triggers, the D-pad, the two sticks, the menu button
inline constexpr const char* kPadCommon =
    "Button A|Button B|Button X|Button Y|Left Shoulder|Right Shoulder|Left Trigger|Right Trigger|Button Menu|"
    "Direction Pad X Axis|Direction Pad Y Axis|Direction Pad Up|Direction Pad Down|Direction Pad Left|Direction Pad Right|"
    "Left Thumbstick X Axis|Left Thumbstick Y Axis|Left Thumbstick Up|Left Thumbstick Down|Left Thumbstick Left|Left Thumbstick Right|"
    "Right Thumbstick X Axis|Right Thumbstick Y Axis|Right Thumbstick Up|Right Thumbstick Down|Right Thumbstick Left|Right Thumbstick Right";

#define OCTO_PAD_FULL "Left Thumbstick Button|Right Thumbstick Button|Button Options|Button Home"
inline constexpr PadKind kPadKinds[] = {
    {"backbone", "Backbone One", "MFi", OCTO_PAD_FULL "|Button Share", 0, 0, 0},
    {"backbone_ps", "Backbone One PlayStation Edition", "DualSense", OCTO_PAD_FULL "|Button Share", 7, 5, 0},
    {"ds4", "DUALSHOCK 4 Wireless Controller", "DualShock 4", OCTO_PAD_FULL "|Touchpad Button|Touchpad 1 X Axis|Touchpad 1 Y Axis|Touchpad 2 X Axis|Touchpad 2 Y Axis", 4, 4, 0},
    {"dualsense", "DualSense Wireless Controller", "DualSense", OCTO_PAD_FULL "|Touchpad Button|Touchpad 1 X Axis|Touchpad 1 Y Axis|Touchpad 2 X Axis|Touchpad 2 Y Axis", 7, 5, 0},
    {"xbox", "Xbox Wireless Controller", "Xbox One", OCTO_PAD_FULL "|Button Share", 2, 0, 1},
    {"switch_pro", "Pro Controller", "Switch Pro Controller", OCTO_PAD_FULL "|Button Share", 5, 0, 2},
    {"joycon_pair", "Joy-Con (L/R)", "Nintendo Switch Joy-Con (L/R)", OCTO_PAD_FULL, 13, 0, 2},
    {"mfi", "MFi Gamepad", "MFi", "", 0, 0, 0},
    {"kishi", "Razer Kishi", "MFi", OCTO_PAD_FULL, 0, 0, 0},
    {"kishi_xbox", "Razer Kishi", "Xbox One", OCTO_PAD_FULL "|Button Share", 2, 0, 1},
    {"8bitdo_switch", "8BitDo", "Switch Pro Controller", OCTO_PAD_FULL "|Button Share", 5, 0, 2},
    {"8bitdo_ds4", "8BitDo", "DualShock 4", OCTO_PAD_FULL "|Touchpad Button|Touchpad 1 X Axis|Touchpad 1 Y Axis|Touchpad 2 X Axis|Touchpad 2 Y Axis", 4, 4, 0},
    {"8bitdo_xbox", "8BitDo", "Xbox One", OCTO_PAD_FULL, 2, 0, 1},
    {"8bitdo_mfi", "8BitDo", "MFi", OCTO_PAD_FULL, 0, 0, 0},
};
#undef OCTO_PAD_FULL

}  // namespace octo_ios
