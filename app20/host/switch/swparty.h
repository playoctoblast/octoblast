// app20/host/switch/swparty.h -- [v3.1 SWPARTY] PLAN 8.1 ruling 73 (bomberman-lt2/docs/release/V3_SWPARTY_PLAN.md §2.2 (d),
// §4 C2 / C3b; docs/v31/w1_SWPARTY.md): a Switch takes several local players into an online (LAN or İnternet) room, as
// the desktop online party does. The app side is 3.0's C1 (AppConfig::console_online_party, PartyMember::pad_index,
// input_config_json match_by_index); this file is the Switch host's part:
//   - the knob: CMake BLT2_SWITCH_ONLINE_PARTY (ON since PLAN 8.1 ruling 153, plan C5) and the NRO name tokens
//     "noswparty" (wins: the way back) / "swparty" (still accepted, a no-op with the ON default; hosting_knobs.h);
//   - [swparty][npad]: No1..No8 and Handheld (style set, device type, connected), polled next to the SW-A3 pad resync
//     (twice a second) and logged at the start and on every change, for console blocks K0 and G;
//   - [swparty][pump]: one SDL_PollEvent call (= one SDL_PumpEvents: SDL's controller screen
//     hidLaShowControllerSupportForSystem runs inside it) that took more than 20 ms; [v3.1 CILA2-SW] SWP-2: written by
//     main_switch.cpp only when the controllers changed across the call (the controller screen's mark), not for a HOME,
//     sleep or resume block;
//   - C3b: Handheld and No1 both connected = SDL pad 0 (mask No1 | Handheld) mixes two controllers into P1: the Parti
//     board shows a hint (UiInputInfo::handheld_merge);
//   - "only P1 drives menus" (plan SP-6): while the Parti board is open or the device carries local players into a room
//     (UiPartyRoom::active), only pad 0 (P1, the app's first pad) navigates the menus, opens / closes the Tab menu with
//     '−' and never P2..P8 (whose Geri would take the whole device out of the room); [v3.1 SWFREEZE] also in a Y1 local
//     party match (Parti Modu without a room) and its Tab menu.
// Portable (no libnx, no SDL): main_switch.cpp reads the hardware and feeds this; host tests in tests/test_swparty.cpp.
// host/switch only: no room identity input (blt2_app.cmake hashes neither host/switch nor ui/).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "hosting_knobs.h"

namespace blt2::switch_host::swparty {

// the knob: CMake default, then the NRO tokens ("noswparty" wins)
inline bool online_party_knob(bool build_default, const char* nro_path) {
  return hosting_knob(build_default, nro_path, "swparty", "noswparty");
}

// ---------------------------------------------------------------- [swparty][npad]
constexpr int kNpadCount = 9;          // No1..No8, Handheld (libnx HidNpadIdType 0..7 and 0x20)
constexpr int kNpadHandheld = 8;       // index of Handheld in NpadSnapshot::e

struct NpadEntry {
  uint32_t style = 0;      // hidGetNpadStyleSet (HidNpadStyleTag bits; 0 = nothing assigned)
  uint32_t device = 0;     // hidGetNpadDeviceType (HidDeviceTypeBits)
  bool connected = false;  // the style's state has HidNpadAttribute_IsConnected
  bool operator==(const NpadEntry& o) const { return style == o.style && device == o.device && connected == o.connected; }
  bool operator!=(const NpadEntry& o) const { return !(*this == o); }
};

struct NpadSnapshot {
  std::array<NpadEntry, kNpadCount> e{};
  bool operator==(const NpadSnapshot& o) const { return e == o.e; }
  bool operator!=(const NpadSnapshot& o) const { return !(*this == o); }
};

const char* npad_name(int i);   // "No1".."No8", "Handheld"

// C3b: SDL's pad 0 reads No1 AND Handheld (SWITCH_JoystickInit padInitializeWithMask(0x100000001)); both connected =
// a wireless controller on No1 and the Joy-Cons on the console drive the same player
bool handheld_merge(const NpadSnapshot& s);
int connected_count(const NpadSnapshot& s);

// "[swparty][npad] <why> connected=N merge=0|1 No1 style=0x.. dev=0x.. conn=1 ... Handheld ..." (No1 and Handheld always,
// No2..No8 only when something is assigned or connected), newline-terminated
std::string npad_line(const NpadSnapshot& s, const char* why);

// The poll: the first snapshot ("start") and every change ("change") give a line; otherwise nothing.
class NpadWatch {
 public:
  // true when `line` was filled
  bool update(const NpadSnapshot& s, std::string* line);
  bool seen() const { return seen_; }
  const NpadSnapshot& last() const { return last_; }
  bool merge() const { return seen_ && handheld_merge(last_); }
  int changes() const { return changes_; }

 private:
  NpadSnapshot last_{};
  bool seen_ = false;
  int changes_ = 0;
};

// ---------------------------------------------------------------- [swparty][pump]
constexpr double kPumpBlockedMs = 20.0;
inline bool pump_blocked(double ms) { return ms > kPumpBlockedMs; }
// "[swparty][pump] blocked N ms (screen=<state> session=0|1 focus=<f> total=<k>)", newline-terminated
std::string pump_line(double ms, const char* screen, bool session, const char* focus, int total);

// ---------------------------------------------------------------- only P1 drives menus (plan SP-6)
struct MenuPads {
  bool party_board = false;        // AppState::Party (the board: P2..P8 presses join, they never navigate; 2.x rule)
  bool party_room = false;         // UiPartyRoom::active: this device carries local players into / in a room
  // [v3.1 SWFREEZE] a Y1 local party match (Parti Modu without a room: MatchKind::Party in a session state) and its Tab
  // menu: the plan's SP-6 ("only pad 0 navigates and starts the hold while the party has 2+ players") here too, so P2..P8
  // cannot pause or end the whole device's match (10 Nov: P2 opened the Tab menu and chose the quit)
  // [3.5 SWFREEZE-3] decided on 15 Nov 2026: this stays. In a Parti Modu match without a room only pad 1
  // opens the Tab menu; P2..P8's '-' reaches the game as their DS Select (logged "[swparty][menu] '-' of pad id=N ignored").
  // Do not undo it without a new decision (the 3.1 freeze was the audio thread, not the pad; this is a rule of play).
  bool party_match = false;
};
// while true only pad 0 (P1) drives the menus and the '−' hold
inline bool p1_only(const MenuPads& m) { return m.party_board || m.party_room || m.party_match; }
// how many of the host's pads (pads_[0..]) feed ImGui's navigation
inline size_t nav_pads(const MenuPads& m, size_t pads) { return p1_only(m) ? (pads > 0 ? 1u : 0u) : pads; }
// may this pad's button drive a menu ('−' hold / Tab menu close, the nav buttons)
inline bool pad_drives_menus(const MenuPads& m, bool is_p1_pad) { return !p1_only(m) || is_p1_pad; }

}  // namespace blt2::switch_host::swparty
