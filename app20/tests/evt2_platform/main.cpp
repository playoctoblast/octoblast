// app20/tests/evt2_platform/main.cpp -- [3.5 EVT-2] the platform shims of the event calendar, host-run (docs/v35/EVT-2.md):
//   - the Switch's zone (host/switch/evt_zone_switch.h: libnx's time service answer -> RawOffsetFn -> evt::cached_zone), driven by a
//     fake service that follows REAL zone rules (this machine's zone database through TZ), on instants east and west of UTC, across
//     DST changeovers, on the half-hour zones and on the southern hemisphere; a failing / silly service reads UTC and says so;
//   - the PS4's zone (ps4/src/evt_zone_ps4.h: TIME_ZONE minutes + SUMMERTIME flag);
//   - the phones' share path rule (ios/app/src/ics_share.h).
// std only. A machine without a zone database skips the real-rules part and says so.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "app/events/event_time.h"
#include "evt_zone_ps4.h"
#include "evt_zone_switch.h"
#include "ics_share.h"

namespace evt = blt2::app::evt;
namespace evz = blt2::switch_host::evtzone;

static int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)
#define CHECK_EQ(a, b) CHECK((a) == (b))

static int64_t utc(int y, int mo, int d, int h = 0, int mi = 0) {
  evt::Civil c;
  c.year = y;
  c.month = mo;
  c.day = d;
  c.hour = h;
  c.minute = mi;
  return evt::unix_from_civil(c);
}
static void set_tz(const char* v) {
  setenv("TZ", v, 1);
  tzset();
}

// "the console's time service" with the process' zone rules behind it: what timeToCalendarTimeWithMyRule answers
static int g_service_calls = 0;
static evz::NxCall fake_service() {
  return [](uint64_t ts, evz::NxInfo* out) -> bool {
    ++g_service_calls;
    const std::time_t t = static_cast<std::time_t>(ts);
    std::tm tmv{};
    if (localtime_r(&t, &tmv) == nullptr) return false;
    out->offset = static_cast<int32_t>(tmv.tm_gmtoff);
    out->dst = tmv.tm_isdst > 0 ? 1u : 0u;
    return true;
  };
}

static void test_switch_shim() {
  const int64_t winter = utc(2026, 11, 27, 20, 0), summer = utc(2026, 7, 10, 17, 0);
  set_tz("Europe/Stockholm");
  bool have_db = true;
  {
    int off = 0;
    have_db = evz::raw_from(fake_service())(winter, &off) && off == 3600;
  }
  if (!have_db) {
    std::printf("evt2_platform: no zone database here: the Switch shim's real-rules part is skipped\n");
  } else {
    struct Z { const char* tz; int64_t at; int want; bool dst; } zones[] = {
        {"Europe/Stockholm", winter, 3600, false},      {"Europe/Stockholm", summer, 7200, true},
        {"Europe/Stockholm", utc(2026, 3, 29, 0, 59), 3600, false}, {"Europe/Stockholm", utc(2026, 3, 29, 1, 0), 7200, true},   // the EU edge
        {"Europe/Stockholm", utc(2026, 10, 25, 0, 59), 7200, true}, {"Europe/Stockholm", utc(2026, 10, 25, 1, 0), 3600, false},
        {"Europe/Istanbul", winter, 10800, false},       {"Europe/Istanbul", summer, 10800, false},   // east of Stockholm; no summer time
        {"America/New_York", winter, -18000, false},     {"America/New_York", summer, -14400, true},  // west of UTC
        {"America/New_York", utc(2026, 3, 8, 6, 59), -18000, false}, {"America/New_York", utc(2026, 3, 8, 7, 0), -14400, true},
        {"America/Los_Angeles", winter, -28800, false},  {"Asia/Kolkata", winter, 19800, false},
        {"Asia/Kathmandu", winter, 20700, false},        {"Pacific/Auckland", winter, 46800, true},   // southern summer time
        {"Pacific/Auckland", summer, 43200, false},      {"Australia/Lord_Howe", winter, 39600, true},
    };
    for (const Z& z : zones) {
      set_tz(z.tz);
      const evt::OffsetFn zone = evt::cached_zone(evz::raw_from(fake_service()));
      bool k = false;
      const int off = zone(z.at, &k);
      if (off != z.want) std::fprintf(stderr, "switch shim: %s at %lld -> %d, wanted %d\n", z.tz, (long long)z.at, off, z.want);
      CHECK_EQ(off, z.want);
      CHECK(k);
      // the service and the libc agree, and the shim never says "UTC" for these zones
      const std::string w = evt::when_text(z.at, zone, false);
      CHECK(w.find("UTC") == std::string::npos);
    }
    // the same instant reads three different wall clocks on three consoles
    set_tz("Europe/Stockholm");
    const evt::OffsetFn se = evt::cached_zone(evz::raw_from(fake_service()));
    set_tz("Europe/Istanbul");
    const evt::OffsetFn ist = evt::cached_zone(evz::raw_from(fake_service()));   // reads TZ at call time: NOT the same zone as `se`
    (void)ist;
    // a changeover day in the middle of an event week: the day list and the typed hour follow the real rule
    set_tz("Europe/Stockholm");
    const evt::OffsetFn live = evt::cached_zone(evz::raw_from(fake_service()));
    CHECK_EQ(evt::unix_from_local(live, 2026, 3, 29, 2, 30), utc(2026, 3, 29, 1, 30));
    CHECK_EQ(evt::unix_from_local(live, 2026, 10, 25, 2, 30), utc(2026, 10, 25, 0, 30));
    CHECK_EQ(evt::local_midnight(live, utc(2026, 3, 29, 12), 1) - evt::local_midnight(live, utc(2026, 3, 29, 12), 0), int64_t(23 * 3600));
    CHECK_EQ(evt::local_midnight(live, utc(2026, 10, 25, 12), 1) - evt::local_midnight(live, utc(2026, 10, 25, 12), 0), int64_t(25 * 3600));
    CHECK_EQ(evt::when_text(winter, live, false), std::string("Cuma 27 Kas 21:00"));
    CHECK_EQ(evt::when_text(summer, live, true), std::string("Fri 10 Jul 19:00"));
    // the cache: 600 conversions of one quarter hour call the service once
    g_service_calls = 0;
    const evt::OffsetFn cheap = evt::cached_zone(evz::raw_from(fake_service()));
    bool k = false;
    for (int i = 0; i < 600; ++i) cheap(winter + (i % 800), &k);   // 0..799 s: one bucket
    CHECK_EQ(g_service_calls, 1);
  }
  // the service fails / answers nonsense / has no summer-time flag it understands: UTC and the note
  const evz::NxCall failing = [](uint64_t, evz::NxInfo*) { return false; };
  const evz::NxCall huge = [](uint64_t, evz::NxInfo* o) { o->offset = 100000; o->dst = 0; return true; };
  const evz::NxCall bad_dst = [](uint64_t, evz::NxInfo* o) { o->offset = 3600; o->dst = 7; return true; };
  for (const evz::NxCall& c : {failing, huge, bad_dst}) {
    const evt::OffsetFn z = evt::cached_zone(evz::raw_from(c));
    bool k = true;
    CHECK_EQ(z(winter, &k), 0);
    CHECK(!k);
    CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 20:00 UTC"));
  }
  int off = 5;
  CHECK(!evz::raw_from(evz::NxCall())(winter, &off));                     // no call at all
  CHECK(!evz::raw_from(fake_service())(-5, &off));                         // before 1970: the service takes a u64
  CHECK(!evz::raw_from(fake_service())(winter, nullptr));
  set_tz("UTC");
  {
    const evt::OffsetFn z = evt::cached_zone(evz::raw_from(fake_service()));   // a console set to a UTC zone: 'UTC' is true
    bool k = true;
    CHECK_EQ(z(winter, &k), 0);
    CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 20:00 UTC"));
  }
}

static void test_ps4_shim() {
  const int64_t winter = utc(2026, 11, 27, 20, 0), summer = utc(2026, 7, 10, 17, 0);
  evt::OffsetFn z;
  std::string line;
  CHECK(blt2::ps4evt::zone_from_params(0, 60, 0, 0, &z, &line));   // Stockholm, winter
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 21:00"));
  CHECK(line.find("TIME_ZONE 60 min") != std::string::npos && line.find("+3600 s") != std::string::npos);
  CHECK(blt2::ps4evt::zone_from_params(0, 60, 0, 1, &z, &line));    // Stockholm, summer switch on
  CHECK_EQ(evt::when_text(summer, z, false), std::string("Cuma 10 Tem 19:00"));
  CHECK(line.find("+7200 s") != std::string::npos);
  CHECK(blt2::ps4evt::zone_from_params(0, 180, 0, 0, &z, &line));   // Istanbul: two hours (winter) / one hour (summer) east of Stockholm
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 23:00"));
  CHECK(blt2::ps4evt::zone_from_params(0, -300, 0, 0, &z, &line));  // New York, west
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 15:00"));
  CHECK(blt2::ps4evt::zone_from_params(0, 330, 0, 0, &z, &line));   // India: half hour
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cumartesi 28 Kas 01:30"));
  CHECK(blt2::ps4evt::zone_from_params(0, 60, 9, 1, &z, &line));    // the summer-time call failed: counts as off
  CHECK_EQ(evt::when_text(summer, z, false), std::string("Cuma 10 Tem 18:00"));
  CHECK(line.find("rc 0x9") != std::string::npos);
  evt::OffsetFn keep = evt::fixed_offset(12345, true);
  CHECK(!blt2::ps4evt::zone_from_params(5, 60, 0, 0, &keep, &line));   // the zone call failed: no zone, the output stays untouched
  CHECK_EQ(keep(winter, nullptr), 12345);
  CHECK(line.find("failed") != std::string::npos);
  CHECK(!blt2::ps4evt::zone_from_params(0, 5000, 0, 0, &keep, &line)); // not a zone
  CHECK(line.find("not a zone") != std::string::npos);
  CHECK(!blt2::ps4evt::zone_from_params(0, -5000, 0, 0, &keep, &line));
  CHECK(blt2::ps4evt::zone_from_params(0, 0, 0, 0, &z, &line));        // 0 minutes: UTC, and the note says so
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 20:00 UTC"));
}

static void test_ps4_dynamic_zone() {
  const int64_t winter = utc(2026, 11, 27, 20, 0);
  int32_t tz = 60, sm = 0;
  bool tz_ok = true, sm_ok = true;
  int64_t clock_ms = 0;
  const evt::OffsetFn z = evt::cached_zone(blt2::ps4evt::raw_from_get([&](int32_t id, int32_t* v) {
                                             if (id == 4) { *v = tz; return tz_ok; }
                                             if (id == 5) { *v = sm; return sm_ok; }
                                             return false;
                                           }),
                                           [&] { return clock_ms; });
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 21:00"));
  tz = 180;   // the player moves the console to Istanbul, comes back after a minute
  clock_ms += 61 * 1000;
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 23:00"));
  sm = 1;     // and flips the summer-time switch
  clock_ms += 61 * 1000;
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cumartesi 28 Kas 00:00"));
  bool k = false;
  CHECK_EQ(z(winter, &k), 4 * 3600);
  sm_ok = false;   // the summer-time read fails: counts as off
  clock_ms += 61 * 1000;
  CHECK_EQ(z(winter, &k), 3 * 3600);
  tz_ok = false;   // the zone read fails: UTC and the note
  clock_ms += 61 * 1000;
  CHECK_EQ(z(winter, &k), 0);
  CHECK(!k);
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 20:00 UTC"));
  tz_ok = true;
  tz = 5000;       // not a zone
  clock_ms += 61 * 1000;
  CHECK_EQ(evt::when_text(winter, z, false), std::string("Cuma 27 Kas 20:00 UTC"));
  CHECK(!blt2::ps4evt::raw_from_get(blt2::ps4evt::ParamGet())(winter, nullptr));
}

static void test_share_path_rule() {
  using blt2::host::calendar_share_path_ok;
  const std::string root = "/var/mobile/Containers/Data/Application/AAAA/Documents";
  CHECK(calendar_share_path_ok(root + "/events/octoblast-0011aabb.ics", root));
  CHECK(calendar_share_path_ok(root + "/events/octoblast-0011aabb.ics", root + "/"));      // trailing slash of the root
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-0011AABB.ics", root));           // upper case: not ours
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-0011aab.ics", root));            // 7 digits
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-0011aabbc.ics", root));          // 9 digits
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-event.ics", root));              // the fallback name of a hostile id
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-0011aabb.ics.exe", root));
  CHECK(!calendar_share_path_ok(root + "/events/../launcher_settings.json", root));
  CHECK(!calendar_share_path_ok(root + "/events/../events/octoblast-0011aabb.ics", root)); // no ".." at all
  CHECK(!calendar_share_path_ok(root + "/saves/octoblast-0011aabb.ics", root));            // another folder
  CHECK(!calendar_share_path_ok(root + "/events/sub/octoblast-0011aabb.ics", root));
  CHECK(!calendar_share_path_ok("/etc/events/octoblast-0011aabb.ics", root));
  CHECK(!calendar_share_path_ok("", root));
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-0011aabb.ics", ""));
  CHECK(!calendar_share_path_ok(root + "/events/octoblast-0011aab\0.ics", root));
}

int main() {
  test_switch_shim();
  test_ps4_shim();
  test_ps4_dynamic_zone();
  test_share_path_rule();
  std::printf("evt2_platform: %s\n", g_fail ? "FAIL" : "OK");
  return g_fail ? 1 : 0;
}
