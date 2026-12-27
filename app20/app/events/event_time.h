// app20/app/events/event_time.h -- [3.5 EVT-UI] time, text and calendar-file helpers of the event calendar (ruling 164).
//
// Pure functions: std only (the one libc call is localtime_r / localtime_s behind `system_offset`), no UI, no platform API, so every
// client builds them (Mac, Windows, Windows 7, Switch, PS4, Android, iOS). The server speaks UTC seconds only; every device shows
// the time in its OWN zone (two players can be hours apart). The zone is a function (`OffsetFn`), so tests inject any rule
// (a DST edge, a device without zone data) without touching the process' time zone.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "app/events/event_wire.h"

namespace blt2::app::evt {

// ---- calendar arithmetic (proleptic Gregorian, UTC; no zones, no libc) ----
struct Civil {
  int year = 1970, month = 1, day = 1;   // month 1..12
  int hour = 0, minute = 0, second = 0;
  int weekday = 4;                        // 0 = Sunday ... 6 = Saturday
};
int64_t days_from_civil(int y, int m, int d);          // days since 1970-01-01
Civil civil_from_unix(int64_t t);                      // the broken-down UTC time of `t` (any int64 in +-10^12 s)
int64_t unix_from_civil(const Civil& c);               // inverse; hour/minute/second may overflow (they are added as seconds)

// ---- the device's zone ----
// Seconds EAST of UTC at the instant `unix`; `*known` (may be null) is false when the zone could not be read (no zone data: the
// time is then UTC and the screens say so).
using OffsetFn = std::function<int(int64_t unix_s, bool* known)>;
// The process' zone (TZ, the OS setting): localtime_r / localtime_s; "known" = false when the answer is UTC with no zone name.
int system_offset(int64_t unix_s, bool* known);
// A fixed zone for tests and for the calendar file ("UTC").
OffsetFn fixed_offset(int seconds_east, bool known = true);

// [3.5 EVT-2] Zones the host reads from its own system service (libc has no zone data on the Switch and the PS4).
// `RawOffsetFn`: one platform call that can fail (false = failed); `*seconds_east` is the offset at that instant, DST included.
using RawOffsetFn = std::function<bool(int64_t unix_s, int* seconds_east)>;
// The Switch way: the platform call (libnx timeToCalendarTimeWithMyRule, one IPC per call) behind a small cache keyed by 15-minute
// bucket, so a screen that converts a dozen times per frame calls the service once per quarter hour. A failed call, or an offset
// outside +-24 h, reads as "no zone data" (UTC, `*known` = false, the screens say so) and is remembered for the bucket, so a broken
// service is asked once per quarter hour, not once per frame. `*known` is false also for offset 0 (UTC itself: the note is true then),
// like `system_offset`. An answer is kept for 60 s at most (`now_ms`: a monotonic clock in milliseconds, default steady_clock; tests inject
// one), so a player who changes the console's zone and comes back to the running app sees the new hour within a minute. Thread-safe; the
// returned function shares one cache between its copies.
OffsetFn cached_zone(RawOffsetFn raw, std::function<int64_t()> now_ms = {});
// The PS4 way: no rules, two system parameters: the zone's base offset in minutes east of UTC and the summer-time flag (+1 h).
// Out-of-range values (|base| > 14 h) give "no zone data". The offset is the same at every instant.
OffsetFn fixed_minutes_zone(int base_minutes_east, bool summer_time);
// The offset in seconds a base + summer pair stands for, or false when the pair is not a real zone.
bool minutes_zone_seconds(int base_minutes_east, bool summer_time, int* seconds_east);

// The Unix time of a LOCAL wall-clock time. A time that does not exist (the hour skipped when the clocks go forward) moves
// forward by the gap; a time that exists twice (the clocks go back) takes the first (earlier) one. Never throws.
int64_t unix_from_local(const OffsetFn& zone, int y, int mo, int d, int h, int mi);
// The Unix time of 00:00 local of the civil day that contains `unix_s` plus `day_offset` days (DST-safe: one local calendar day is
// not 86400 s on a changeover day).
int64_t local_midnight(const OffsetFn& zone, int64_t unix_s, int day_offset);

// ---- text ----
// "Cuma 28 Kas 21:00" / "Fri 28 Nov 21:00"; a device with no zone data gets " UTC" appended (so nobody reads a UTC time as local).
std::string when_text(int64_t start_unix, const OffsetFn& zone, bool english);
// "2 gün 3 saat sonra" / "in 2 days 3 hours"; "45 dk sonra"; "az sonra" (under a minute); "Başladı" (the start has passed).
std::string until_text(int64_t start_unix, int64_t now_unix, bool english);
// The label of a day in the day picker ("Bugün 24 Kas" is NOT used: weekday, day, month: "Per 27 Kas"), local.
std::string day_text(int64_t day_midnight_unix, const OffsetFn& zone, bool english);
// "HH:MM" of minutes since local midnight.
std::string clock_text(int minutes);
// The weekday / month names (index 0 = Sunday / January); short = three letters.
const char* weekday_name(int wd, bool english, bool short_form);
const char* month_name(int m1, bool english);

// ---- list order and the answers ----
// Soonest first, then by id; one entry per id (the first wins). Used on top of the server's own order (defensive: the list is
// hostile data).
void order_events(std::vector<Event>* v);
enum class Mine : uint8_t { None, Yes, No, Maybe /* EVT-BELKI */ };
Mine my_answer(const Event& e);
// Nearest event that has not ended: start >= now - slack (an event is "on" for `on_secs` after its start). nullptr when none.
const Event* nearest_event(const std::vector<Event>& v, int64_t now_unix, int64_t on_secs);

// ---- the reminder (the app's own card at the start time; the server sends nothing) ----
// Due when the event has started but not longer than `window_secs` ago and this device did not answer "no"; the caller keeps the
// set of ids already shown, so a card is shown once per event and run.
bool reminder_due(int64_t start_unix, int64_t now_unix, Mine mine, bool already_shown, int64_t window_secs = 600);

// ---- calendar files and links ----
constexpr int64_t kIcsLengthSecs = 2 * 3600;   // the event has no end on the server: two hours
// A VCALENDAR (RFC 5545, UTC times, CRLF lines folded at 75 octets, text escaped) with one VEVENT and a 10-minute alarm. `now_unix`
// is the DTSTAMP. Never contains a control character other than the CRLF.
std::string ics_text(const Event& e, int64_t now_unix);
// "octoblast-<first 8 hex of the id>.ics": the file name for the app's own folder.
std::string ics_file_name(const std::string& id);
// A Google Calendar "add event" link (percent-encoded UTF-8): what a phone's clipboard carries. ASCII only.
std::string calendar_link(const Event& e);

}  // namespace blt2::app::evt
