// ps4/src/ps4_menu_sfx.h -- [3.7 Y-PS4IZLE] the PS4's menu sounds outside a session: when the host may open its own small SDL device
// (sfx/menu_sfx_sdl.h) and with which grain. Header only, std only (ps4/tests/menu_sfx_policy_test.cpp checks it on this Mac).
//
// The port budget. The console does not give a closed sceAudioOut port back to the process and refuses the 9th MAIN open of a run
// (3.5 PS4-SES-PORT, console 2 Dec 2026), so the patched SDL driver keeps ONE port for the process and hands it to the next device
// that asks the same grain and format (ps4/src/sdl_ps4_portkeep.c: ps4pk_acquire, REUSE). The game's device asks 1024 frames of
// S16 stereo (session/sdl_io.cpp); the menu device asks exactly that, so a run with menu sounds still opens one SDL port: the menu
// device takes the kept port in the lobby, closes before the session (start_session), the game device takes it again, and back.
// The PS4 driver allows one SDL output device at a time (OnlyHasDefaultOutputDevice): the two are never open together.
//
// When there is no own device (the events are still fed and counted; in a session the game's callback carries them anyway):
//   * Measurement: the TEST-only unattended measurement (ps4_auto.h) is running: its audio meter and grain counters stay the game's;
//   * PortReopen:  the TEST word "portreopen" (hint SDL_PS4_AUDIO_KEEPPORT=0: the 03.61 open / close per device for the comparison)
//                  is set: every menu open would cost one of the 8 ports;
//   * DeskTwin:    the Mac desk twin under a gate's automation port (BLT2_APP_DEBUG_PORT), as the desktop host: no device unless
//                  BLT2_MENU_SFX=1.
#pragma once

namespace blt2::ps4sfx {

// the menu device's grain = the game device's (session/sdl_io.cpp want.samples): the same (len, format) key of the kept port
constexpr int kDeviceSamples = 1024;

enum class Off { Unset, None, Measurement, PortReopen, DeskTwin };

// console: the eboot (false = the Mac desk twin); measuring: ps4_auto is active; keepport_hint: SDL_GetHint("SDL_PS4_AUDIO_KEEPPORT");
// debug_port / force: the environment's BLT2_APP_DEBUG_PORT / BLT2_MENU_SFX (null = unset)
inline Off device_policy(bool console, bool measuring, const char* keepport_hint, const char* debug_port, const char* force) {
  if (measuring) return Off::Measurement;
  if (keepport_hint != nullptr && keepport_hint[0] == '0') return Off::PortReopen;
  const bool forced = force != nullptr && force[0] == '1';
  if (!console && debug_port != nullptr && debug_port[0] != '\0' && !forced) return Off::DeskTwin;
  return Off::None;
}

inline const char* policy_word(Off o) {
  switch (o) {
    case Off::None: return "device";
    case Off::Measurement: return "off_measurement";
    case Off::PortReopen: return "off_portreopen";
    case Off::DeskTwin: return "off_desk_twin";
    case Off::Unset: break;
  }
  return "unset";
}

inline const char* policy_text(Off o) {
  switch (o) {
    case Off::None: return "ON (own output device outside a session, opened on the first sound; the game's callback in a session)";
    case Off::Measurement: return "no own device (the unattended measurement runs; in a session the game's callback still plays them)";
    case Off::PortReopen: return "no own device (TEST word portreopen: every open would cost a console port; in a session the game's callback)";
    case Off::DeskTwin: return "no own device (desk twin under an automation port; BLT2_MENU_SFX=1 opens one); events are counted";
    case Off::Unset: break;
  }
  return "unset";
}

}  // namespace blt2::ps4sfx
