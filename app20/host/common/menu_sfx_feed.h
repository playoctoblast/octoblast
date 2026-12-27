// app20/host/common/menu_sfx_feed.h -- [3.6 UC-ANA-PROGRAM] the menu sounds of one frame into the mixer (B1, sfx/menu_sfx.h).
//
// Every host that plays the menu sounds does the same after a frame's UI actions are applied: the player's settings to the
// mixer ("Menü sesleri", the candidate set, the game volume with "Ses" off = silence), then the frame's events
// (ui::take_menu_sfx). Which device carries the sounds (the host's own small device or the game's callback in a session),
// when it opens and how it retries is the platform's (host_loop.cpp sfx_*, main_switch.cpp sfx_play). The PS4 feeds
// nothing yet: it has no menu sound device outside sessions and the sounds were never heard on a console (UC-ANA-PROGRAM
// report, "accidental differences": kept off until a sound check on the console).
// Header only (std + sfx/ + session/audio_gain.h + ui/ui_input.h).
#pragma once

#include <cstdint>

#include "app/app_api.h"
#include "session/audio_gain.h"
#include "sfx/menu_sfx.h"
#include "ui/ui_input.h"

namespace blt2::host::common {

// `muted`: the host's own mute (BLT2_AUDIO_MUTE=1 on the desktop): nothing is enabled. `now_ms`: sfx::MenuSfx::now_ms().
inline void menu_sfx_feed(sfx::MenuSfx& m, const app::Settings& s, bool muted, const UiSfxEvent* ev, int n, uint32_t now_ms) {
  m.set_enabled(s.menu_sounds && !muted);
  m.set_set(s.menu_sound_set);
  m.set_gain_q15(s.sound ? session::volume_to_q15(s.volume) : 0u);   // the game volume; "Ses" off = silence
  for (int i = 0; i < n; ++i) {
    m.trigger(ev[i] == UiSfxEvent::Focus ? sfx::MenuSfxKind::Focus
              : ev[i] == UiSfxEvent::Confirm ? sfx::MenuSfxKind::Confirm : sfx::MenuSfxKind::Back, now_ms);
  }
}

}  // namespace blt2::host::common
