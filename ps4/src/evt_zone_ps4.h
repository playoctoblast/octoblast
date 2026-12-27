// ps4/src/evt_zone_ps4.h -- [3.5 EVT-2] the PS4's time zone for the event calendar (docs/v35/EVT-2.md; EVT-UI KI-2).
//
// The toolchain's libc has no zone data, so `evt::system_offset` reads UTC on the console. The system service has the zone the player
// set in the console's settings as two parameters (sceSystemServiceParamGetInt): ORBIS_SYSTEM_SERVICE_PARAM_ID_TIME_ZONE (4) and
// ORBIS_SYSTEM_SERVICE_PARAM_ID_SUMMERTIME (5). The console keeps no rule table for the game: the zone is one number, the summer-time
// switch is another, so the offset is the same at every instant (a changeover day in the middle of an event week is read wrongly until
// the player moves the console's switch: the calendar's 90-day window makes that a real, small gap, see the report).
//
// Meaning used here (the SDK's own parameter text, UNPROVEN on a console, see docs/v35/EVT-2.md device tour):
//   TIME_ZONE   minutes east of UTC of the zone's STANDARD time (Stockholm +60, Istanbul +180, New York -300)
//   SUMMERTIME  0 or 1: one hour more
// The parameters are read through sceKernelDlsym from the loaded libSceSystemService (the load_net method: no new import, so the
// import audit and the 0101-style unresolved-import trap are not touched); a missing function or a failing call leaves AppConfig::evt_zone
// empty, and the screens read UTC and say so, as before.
#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>

#include "app/events/event_time.h"

namespace blt2::ps4evt {

// The result of the two parameter calls (0 = success, like the SDK's return code) -> the zone and a log line.
// `tz_rc` != 0: no zone (nullptr function, "UTC with the note"). `summer_rc` != 0: the flag counts as 0.
inline bool zone_from_params(int32_t tz_rc, int32_t tz_minutes, int32_t summer_rc, int32_t summer, app::evt::OffsetFn* out, std::string* line) {
  char b[200];
  if (tz_rc != 0) {
    std::snprintf(b, sizeof b, "[blt2][ps4] evt zone: TIME_ZONE call failed (0x%x): times read UTC and say so", unsigned(tz_rc));
    if (line) *line = b;
    return false;
  }
  const bool sm = summer_rc == 0 && summer == 1;
  int sec = 0;
  if (!app::evt::minutes_zone_seconds(tz_minutes, sm, &sec)) {
    std::snprintf(b, sizeof b, "[blt2][ps4] evt zone: TIME_ZONE %d minutes is not a zone: times read UTC and say so", int(tz_minutes));
    if (line) *line = b;
    return false;
  }
  std::snprintf(b, sizeof b, "[blt2][ps4] evt zone: TIME_ZONE %d min, SUMMERTIME %d (rc 0x%x) -> offset %+d s", int(tz_minutes), int(summer),
                unsigned(summer_rc), sec);
  if (line) *line = b;
  if (out) *out = app::evt::fixed_minutes_zone(tz_minutes, sm);
  return true;
}

// The zone that follows the console's setting while the app runs: every call (through evt::cached_zone: one read per minute) asks the two
// parameters again, so a player who changes the zone or flips the summer-time switch in the console's settings and comes back sees the new
// hour. `get(id, &value)` = sceSystemServiceParamGetInt (true = the SDK's return code was 0).
using ParamGet = std::function<bool(int32_t id, int32_t* value)>;
inline app::evt::RawOffsetFn raw_from_get(ParamGet get) {
  return [get = std::move(get)](int64_t, int* seconds_east) -> bool {
    int32_t tz = 0, sm = 0;
    if (!get || seconds_east == nullptr || !get(4 /* TIME_ZONE */, &tz)) return false;
    const bool summer = get(5 /* SUMMERTIME */, &sm) && sm == 1;
    return app::evt::minutes_zone_seconds(tz, summer, seconds_east);
  };
}

}  // namespace blt2::ps4evt
