// app20/tests/evt2_platform/win_seam.cpp -- [3.5 EVT-2] EVT-UI KI-10 as far as this Mac can take it: the Windows branch of
// evt::system_offset (event_time.cpp compiled with BLT2_EVT_FORCE_WIN_LOCALTIME) runs against `localtime_s` defined HERE with the CRT's
// contract (tm* first, time_t* second, errno_t result, a negative time fails with EINVAL, the zone from the process' TZ). The glue is
// real (argument order, return convention, the "zone unknown" fallback); the zone rules are this machine's libc rules (the same
// Europe/Stockholm, Europe/Istanbul, ... database), which is what Windows' own database would also say for these dates. A real Windows
// run (VM) stays a device-round step: the CRT reads the Windows zone setting, not TZ.
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include "app/events/event_time.h"

namespace evt = blt2::app::evt;

static int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)
#define CHECK_EQ(a, b) CHECK((a) == (b))

static int g_calls = 0;
static bool g_force_fail = false;
static const std::tm* g_last_out = nullptr;

int localtime_s(std::tm* out, const std::time_t* t) {   // the CRT's contract (errno_t)
  ++g_calls;
  g_last_out = out;
  if (out == nullptr || t == nullptr) return EINVAL;
  if (g_force_fail || *t < 0) return EINVAL;
  return localtime_r(t, out) != nullptr ? 0 : EINVAL;
}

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

int main() {
  bool k = false;
  const int64_t winter = utc(2026, 11, 27, 20, 0), summer = utc(2026, 7, 10, 17, 0);
  set_tz("Europe/Stockholm");
  if (evt::system_offset(winter, &k) != 3600) {
    std::printf("evt2_win_seam: SKIP (no zone database on this machine)\n");
    return 0;
  }
  // the Windows branch was really taken
  CHECK(g_calls >= 1);
  CHECK(k);
  CHECK_EQ(evt::system_offset(summer, &k), 7200);
  CHECK_EQ(evt::system_offset(utc(2026, 3, 29, 0, 59), &k), 3600);   // the DST edge
  CHECK_EQ(evt::system_offset(utc(2026, 3, 29, 1, 0), &k), 7200);
  CHECK_EQ(evt::system_offset(utc(2026, 10, 25, 0, 59), &k), 7200);
  CHECK_EQ(evt::system_offset(utc(2026, 10, 25, 1, 0), &k), 3600);
  CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cuma 27 Kas 21:00"));
  // an event typed on the skipped hour moves forward; one on the repeated hour takes the first
  CHECK_EQ(evt::unix_from_local(evt::system_offset, 2026, 3, 29, 2, 30), utc(2026, 3, 29, 1, 30));
  CHECK_EQ(evt::unix_from_local(evt::system_offset, 2026, 10, 25, 2, 30), utc(2026, 10, 25, 0, 30));
  CHECK_EQ(evt::local_midnight(evt::system_offset, utc(2026, 3, 29, 12), 1) - evt::local_midnight(evt::system_offset, utc(2026, 3, 29, 12), 0),
           int64_t(23 * 3600));
  struct Z { const char* tz; int64_t at; int want; } zones[] = {
      {"Europe/Istanbul", winter, 3 * 3600},       {"Europe/Istanbul", summer, 3 * 3600},      // east of Stockholm, no summer time
      {"America/New_York", winter, -5 * 3600},     {"America/New_York", summer, -4 * 3600},    // west of UTC
      {"America/New_York", utc(2026, 3, 8, 6, 59), -5 * 3600}, {"America/New_York", utc(2026, 3, 8, 7, 0), -4 * 3600},   // the US edge
      {"Asia/Kolkata", winter, 5 * 3600 + 1800},   {"Asia/Kathmandu", winter, 5 * 3600 + 2700},   // half and three-quarter hours
      {"Pacific/Auckland", winter, 13 * 3600},     {"Pacific/Auckland", summer, 12 * 3600},       // southern summer time
      {"UTC", winter, 0},
  };
  for (const Z& z : zones) {
    set_tz(z.tz);
    bool kk = false;
    const int off = evt::system_offset(z.at, &kk);
    if (off != z.want) std::fprintf(stderr, "zone %s at %lld: %d, wanted %d\n", z.tz, (long long)z.at, off, z.want);
    CHECK_EQ(off, z.want);
    CHECK_EQ(kk, z.want != 0);   // known = not UTC; UTC reads "UTC" either way
  }
  set_tz("Asia/Kolkata");
  CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cumartesi 28 Kas 01:30"));
  // no zone data (an unknown name): UTC, said so
  set_tz("Nonexistent/Zone");
  CHECK_EQ(evt::system_offset(winter, &k), 0);
  CHECK(!k);
  CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cuma 27 Kas 20:00 UTC"));
  // the CRT call fails (localtime_s != 0): the old behaviour, UTC with its note, no crash
  set_tz("Europe/Stockholm");
  g_force_fail = true;
  CHECK_EQ(evt::system_offset(winter, &k), 0);
  CHECK(!k);
  CHECK_EQ(evt::when_text(winter, evt::system_offset, false), std::string("Cuma 27 Kas 20:00 UTC"));
  g_force_fail = false;
  // a time just before 1970 passes the guard and the CRT refuses it: UTC, no crash
  CHECK_EQ(evt::system_offset(-100, &k), 0);
  CHECK(!k);
  CHECK(g_last_out != nullptr);
  std::printf("evt2_win_seam: %s (%d localtime_s calls)\n", g_fail ? "FAIL" : "OK", g_calls);
  return g_fail ? 1 : 0;
}
