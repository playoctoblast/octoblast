/* ps4/tools/clock_pin.c -- PS4-6: pins the wall clock of the package tool so the same inputs give the same package bytes.
 *
 * PkgTool.Core writes today's date into the package's param.sfo (PUBTOOLINFO "c_date=YYYYMMDD") and so into the package digests;
 * nothing else in a package depends on the time (checked: with the same inputs and the same day two builds are byte-identical,
 * and the gp4 volume_ts and file mtimes do not matter). The tool takes no option for the date and overwrites a PUBTOOLINFO the
 * staged sfo carries. This tiny x86_64 dylib (built by make_app_pkg.sh with the host clang, loaded into PkgTool.Core through
 * DYLD_INSERT_LIBRARIES; PkgTool.Core is unsigned, so dyld honours it) interposes clock_gettime, gettimeofday and time: the
 * REALTIME clock reads PS4_FIXED_EPOCH (seconds), every other clock is untouched. Without PS4_FIXED_EPOCH it is inert.
 * It touches no file and nothing outside the one process it is loaded into. */
#include <stdlib.h>
#include <time.h>
#include <sys/time.h>
#include <stdint.h>
#define INTERPOSE(r, e) __attribute__((used)) static struct { const void* rep; const void* old; } _ip_##e __attribute__((section("__DATA,__interpose"))) = { (const void*)(unsigned long)&r, (const void*)(unsigned long)&e }
static time_t fixed(void) { const char* s = getenv("PS4_FIXED_EPOCH"); return s ? (time_t)strtoll(s, 0, 10) : 0; }
static int my_clock_gettime(clockid_t id, struct timespec* ts) {
    int r = clock_gettime(id, ts);
    if (r == 0 && id == CLOCK_REALTIME && getenv("PS4_FIXED_EPOCH")) { ts->tv_sec = fixed(); ts->tv_nsec = 0; }
    return r;
}
static int my_gettimeofday(struct timeval* tv, void* tz) {
    int r = gettimeofday(tv, tz);
    if (r == 0 && tv && getenv("PS4_FIXED_EPOCH")) { tv->tv_sec = fixed(); tv->tv_usec = 0; }
    return r;
}
static time_t my_time(time_t* t) { time_t v = getenv("PS4_FIXED_EPOCH") ? fixed() : time(0); if (t) *t = v; return v; }
INTERPOSE(my_clock_gettime, clock_gettime);
INTERPOSE(my_gettimeofday, gettimeofday);
INTERPOSE(my_time, time);
