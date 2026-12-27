// app20/host/common/local_pace.h -- [3.7 X-AKIS] which clock paces a session without a room (single player, Parti Modu, a 1x
// replay, watching, a returned player) on this platform (docs/v37/X-AKIS.md).
//
//   clock  evenly spaced frames, the sound queue trims the period by at most 0.2 % (docs/v35/MAC-60SLOW.md)
//   sound  the next frame starts when the device took a block: frames come in pairs where the block is longer than a frame
//
// The session reads BLT2_SP_PACE=timer|audio at every start; unset it takes the clock on macOS only (session/emu_session.cpp, whose
// bytes are part of the replays' simulation identity). So the platforms that joined in 3.7 say it here, once, at the program's
// start and before any thread; a value somebody set stays (BLT2_SP_PACE=audio is the way back). Switch and PS4: the sound, as before.
#pragma once

#include <cstdlib>
#include <cstring>

namespace blt2::host::common {

#if defined(_WIN32) || defined(__ANDROID__) || defined(__APPLE__)
constexpr bool kLocalClock = true;
#else
constexpr bool kLocalClock = false;
#endif

inline bool local_pace_is_clock() {
  const char* v = std::getenv("BLT2_SP_PACE");
  return v == nullptr || *v == '\0' ? kLocalClock : std::strcmp(v, "timer") == 0;
}

inline void choose_local_pace() {
  const char* v = std::getenv("BLT2_SP_PACE");
  if (!kLocalClock || (v != nullptr && *v != '\0')) return;
#if defined(_WIN32)
  _putenv_s("BLT2_SP_PACE", "timer");
#else
  setenv("BLT2_SP_PACE", "timer", 1);
#endif
}

}  // namespace blt2::host::common
