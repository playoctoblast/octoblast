// app20/host/switch/evt_zone_switch.h -- [3.5 EVT-2] the Switch's time zone for the event calendar (docs/v35/EVT-2.md; EVT-UI KI-2).
//
// devkitA64's libc has no zone data, so `evt::system_offset` reads UTC on the console and the calendar's screens said "UTC". The system's
// own time service knows the zone the player set in the console's settings: libnx timeToCalendarTimeWithMyRule(timestamp, ...) converts
// an instant with that rule (DST included) and tells the offset in seconds east of UTC (TimeCalendarAdditionalInfo::offset). One IPC
// call per instant; evt::cached_zone keeps one answer per quarter hour, so the screens' dozens of conversions per frame cost none.
//
// Split in two so a host test can drive it: this header is std only (the call is a std::function; the real libnx call is
// evt_zone_switch.cpp, linked into the NRO only), the same rule as every other host/switch file with a desk test.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "app/events/event_time.h"

namespace blt2::switch_host::evtzone {

// The fields of libnx's TimeCalendarAdditionalInfo that matter (no libnx type in this header).
struct NxInfo {
  int32_t offset = 0;   // seconds relative to UTC at that instant (TimeCalendarAdditionalInfo::offset)
  uint32_t dst = 0;     // 0 = standard time, 1 = summer time (TimeCalendarAdditionalInfo::DST)
};
// One call of the time service: false = the service failed (no zone name loaded, service not available).
using NxCall = std::function<bool(uint64_t timestamp, NxInfo* out)>;

// libnx -> RawOffsetFn: an instant before 1970 is refused (the service takes u64), a failing call is false, an answer that is not a
// zone (|offset| > 24 h, or a summer-time flag that is neither 0 nor 1) is false. Nothing else is trusted.
inline app::evt::RawOffsetFn raw_from(NxCall call) {
  return [call = std::move(call)](int64_t unix_s, int* seconds_east) -> bool {
    if (!call || unix_s < 0 || seconds_east == nullptr) return false;
    NxInfo i;
    if (!call(static_cast<uint64_t>(unix_s), &i)) return false;
    if (i.dst > 1 || i.offset < -86400 || i.offset > 86400) return false;
    *seconds_east = i.offset;
    return true;
  };
}

// The console's zone: libnx behind raw_from and evt::cached_zone (evt_zone_switch.cpp; the NRO only).
app::evt::OffsetFn device_zone();
// One log line for the device round: the zone name the console reports and the offset now ("" when the service is not there).
std::string device_zone_log_line(int64_t now_unix);

}  // namespace blt2::switch_host::evtzone
