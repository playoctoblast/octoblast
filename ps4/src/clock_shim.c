/* ps4/src/clock_shim.c -- see clock_map.h. Link the PS4 executable with --wrap=clock_gettime --wrap=clock_getres so every
 * reference of libc.a / libc++.a / the shared code to clock_gettime() lands here, and libkernel's real function is reached
 * as __real_clock_gettime. Without the link option this file is inert (nothing references __wrap_*). */
#include <time.h>
#include "clock_map.h"

extern int __real_clock_gettime(clockid_t id, struct timespec* ts);
extern int __real_clock_getres(clockid_t id, struct timespec* ts);

int __wrap_clock_gettime(clockid_t id, struct timespec* ts) { return __real_clock_gettime((clockid_t)ps4_map_clock_id((int)id), ts); }
int __wrap_clock_getres(clockid_t id, struct timespec* ts) { return __real_clock_getres((clockid_t)ps4_map_clock_id((int)id), ts); }
