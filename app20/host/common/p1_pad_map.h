// app20/host/common/p1_pad_map.h -- [3.7 T-CILASON 1] the buttons player 1 chose on Kontroller, in a session that reads his pad with its own fixed
// table: single player and a room entered alone (internet or LAN, host or member). The session's table (session/sdl_io.h
// sdl_controller_bit_by_position) is not touched, it is part of the simulation's identity: the HOST turns a press of the chosen button into the
// button that table reads as the same DS key. With the default bindings every button turns into itself.
//
// Exactly once. A session with an input config (Parti Modu, a room with guests, a return to a match, a taken seat) maps the pads itself
// (session/party.cpp), so do the Switch's sessions (BLT2_P1_PAD_MAP, session/switch/sdl_io_switch.cpp); wanted() is false for the first group and
// host/switch does not use this file. The touch controller is never mapped (the host leaves its events out).
//
// The host's own buttons come first: whatever the router keeps (L3, R3, the menu hold, "Hep açık") is decided on the PHYSICAL button, before this.
// A DS key bound to a trigger works too (the session itself ignores the trigger axes), with the thresholds of session/party.cpp.
// Not possible here: movement "dpad" ("yalnız yön tuşları"): the session polls the left stick itself. Movement "lstick" is kept (the D-pad is left out).
#pragma once

#include <SDL.h>

#include <cstdint>
#include <map>
#include <string>
#include <utility>

#include "app/app_api.h"
#include "session/session_api.h"

namespace blt2::host {

class P1PadMap {
 public:
  // a session whose P1 pad goes through the session's fixed table
  static bool wanted(const session::SessionConfig& c) {
    const bool kind = c.kind == session::SessionKind::Single || c.kind == session::SessionKind::RoomHost || c.kind == session::SessionKind::RoomClient;
    return kind && c.room_party_players == 0 && c.party_players == 0 && c.input_config_path.empty();
  }

  void begin(bool on) {
    on_ = on;
    down_.clear();
  }
  bool on() const { return on_; }

  // true: a trigger that is (nearly) up. The router keeps axis events for the match itself; this one must reach pass() in the menu too, or a DS key
  // held by the trigger when the menu opened stays down.
  bool trigger_up(const SDL_Event& e) const { return on_ && trigger(e) >= 0 && e.caxis.value < kUp; }

  // one event for the session: `send` gets what the session should see instead (nothing, itself, or one event per DS key)
  template <class Send>
  void pass(const SDL_Event& e, const app::PadBindings& map, Send&& send) {
    if (!on_) {
      send(e);
      return;
    }
    if (e.type == SDL_CONTROLLERBUTTONDOWN || e.type == SDL_CONTROLLERBUTTONUP) {
      const char* n = SDL_GameControllerGetStringForButton(SDL_GameControllerButton(e.cbutton.button));
      press(e.cbutton.which, e.cbutton.button, e.type == SDL_CONTROLLERBUTTONDOWN, keys_of(map, n != nullptr ? n : ""), send);
      return;
    }
    if (const int t = trigger(e); t >= 0) {
      const int source = SDL_CONTROLLER_BUTTON_MAX + t;
      if (e.caxis.value > kDown) press(e.caxis.which, source, true, keys_of(map, t == 0 ? "lefttrigger" : "righttrigger"), send);
      else if (e.caxis.value < kUp) press(e.caxis.which, source, false, 0, send);
      return;
    }
    if (e.type == SDL_CONTROLLERDEVICEREMOVED)
      for (auto it = down_.begin(); it != down_.end();) it = it->first.first == e.cdevice.which ? down_.erase(it) : std::next(it);
    send(e);
  }

  // the DS keys (bit = the place in kKeys) this SDL button name presses
  static uint16_t keys_of(const app::PadBindings& map, const std::string& sdl) {
    if (sdl.empty()) return 0;
    uint16_t m = 0;
    for (int i = 0; i < 8; ++i)
      if (map.get(kKeys[i].name) == sdl) m |= uint16_t(1u << i);
    if (map.movement != "lstick")
      for (int i = 8; i < 12; ++i)
        if (sdl == kKeys[i].name) m |= uint16_t(1u << i);
    return m;
  }

 private:
  struct Key {
    const char* name;                 // the DS key (the D-pad: its SDL name)
    SDL_GameControllerButton button;  // the button the session's table reads as that key
  };
  static constexpr Key kKeys[12] = {
      {"A", SDL_CONTROLLER_BUTTON_B},         {"B", SDL_CONTROLLER_BUTTON_A},
      {"X", SDL_CONTROLLER_BUTTON_Y},         {"Y", SDL_CONTROLLER_BUTTON_X},
      {"L", SDL_CONTROLLER_BUTTON_LEFTSHOULDER}, {"R", SDL_CONTROLLER_BUTTON_RIGHTSHOULDER},
      {"START", SDL_CONTROLLER_BUTTON_START}, {"SELECT", SDL_CONTROLLER_BUTTON_BACK},
      {"dpup", SDL_CONTROLLER_BUTTON_DPAD_UP},     {"dpdown", SDL_CONTROLLER_BUTTON_DPAD_DOWN},
      {"dpleft", SDL_CONTROLLER_BUTTON_DPAD_LEFT}, {"dpright", SDL_CONTROLLER_BUTTON_DPAD_RIGHT}};
  static constexpr int kDown = 16384, kUp = 11468;   // 0.5 and 0.35 (session/party.cpp)

  static int trigger(const SDL_Event& e) {
    if (e.type != SDL_CONTROLLERAXISMOTION) return -1;
    return e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERLEFT ? 0 : e.caxis.axis == SDL_CONTROLLER_AXIS_TRIGGERRIGHT ? 1 : -1;
  }

  template <class Send>
  void press(SDL_JoystickID pad, int source, bool down, uint16_t keys, Send&& send) {
    const std::pair<SDL_JoystickID, int> k{pad, source};
    const auto it = down_.find(k);
    if (down == (it != down_.end())) return;   // a trigger's repeats; a release of a press this session never saw
    // a release lets go of what the press took, also when the player changed the binding in between (Kontroller opens from the Tab menu)
    if (!down) keys = it->second, down_.erase(it);
    uint16_t others = 0;
    for (const auto& [ks, m] : down_)
      if (ks.first == pad) others |= m;
    if (down) down_[k] = keys;
    for (int i = 0; i < 12; ++i) {
      if (!(keys & (1u << i)) || (others & (1u << i))) continue;
      SDL_Event o{};
      o.type = down ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
      o.cbutton.timestamp = SDL_GetTicks();
      o.cbutton.which = pad;
      o.cbutton.button = Uint8(kKeys[i].button);
      o.cbutton.state = down ? SDL_PRESSED : SDL_RELEASED;
      send(o);
    }
  }

  bool on_ = false;
  std::map<std::pair<SDL_JoystickID, int>, uint16_t> down_;   // (pad, button or trigger) -> the DS keys its press holds
};

}  // namespace blt2::host
