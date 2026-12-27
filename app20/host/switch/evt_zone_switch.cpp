// app20/host/switch/evt_zone_switch.cpp -- the libnx half of evt_zone_switch.h (the NRO only; the desk tests use the std-only header).
#include "evt_zone_switch.h"

#include <cstdio>
#include <cstring>

#include <switch.h>

namespace blt2::switch_host::evtzone {

app::evt::OffsetFn device_zone() {
  return app::evt::cached_zone(raw_from([](uint64_t ts, NxInfo* out) -> bool {
    TimeCalendarTime ct;
    TimeCalendarAdditionalInfo ai;
    std::memset(&ct, 0, sizeof ct);
    std::memset(&ai, 0, sizeof ai);
    if (R_FAILED(timeToCalendarTimeWithMyRule(ts, &ct, &ai))) return false;
    out->offset = ai.offset;
    out->dst = ai.DST;
    return true;
  }));
}

std::string device_zone_log_line(int64_t now_unix) {
  TimeLocationName name;
  std::memset(&name, 0, sizeof name);
  const bool have_name = R_SUCCEEDED(timeGetDeviceLocationName(&name));
  name.name[sizeof name.name - 1] = '\0';
  TimeCalendarTime ct;
  TimeCalendarAdditionalInfo ai;
  std::memset(&ct, 0, sizeof ct);
  std::memset(&ai, 0, sizeof ai);
  const Result rc = timeToCalendarTimeWithMyRule(static_cast<u64>(now_unix < 0 ? 0 : now_unix), &ct, &ai);
  char b[160];
  if (R_FAILED(rc)) {
    std::snprintf(b, sizeof b, "[blt2][switch] evt zone: time service failed (rc 0x%x): times read UTC and say so", unsigned(rc));
  } else {
    std::snprintf(b, sizeof b, "[blt2][switch] evt zone: '%s' offset %+d s, summer time %u (the calendar shows this device's own time)",
                  have_name ? name.name : "?", int(ai.offset), unsigned(ai.DST));
  }
  return b;
}

}  // namespace blt2::switch_host::evtzone
