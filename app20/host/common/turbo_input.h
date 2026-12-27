// app20/host/common/turbo_input.h -- [3.6 TURBO-BOMBA, TURBO-AYAR] the turbo bomb on the hosts (desktop, Switch, PS4): the once-a-frame
// hand-over of the app's value to the session. Header only, like session_control.h (no build file changes on any platform).
//
// The app decides whether the turbo may act (AppMachine::bomb_turbo_in_force: the player's Ayarlar "Turbo bomba" AND the room's "Turbo
// bomba"; single player: the setting alone; a local Party / replay / no match: off). Since TURBO-AYAR (ruling
// 292) there is no separate turbo key: the session itself sees whether the bomb key (the DS A button) is held, from the same keyboard,
// pad and touch input the game gets (session_api.h bomb_turbo_allow), so the hosts only hand the value over.
#pragma once

#include "app/app_api.h"
#include "session/session_api.h"

namespace blt2::host::common {

// Once a frame (any state): the turbo in force (DS frames up / down, 0 = off) to the session. Returns it (test / log evidence).
inline int bomb_turbo_frame(const app::AppMachine& app) {
  const int half = app.bomb_turbo_in_force();
  session::bomb_turbo_allow(half);
  return half;
}

}  // namespace blt2::host::common
