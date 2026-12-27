/* ps4/src/clock_map.h -- clock id translation for the OpenOrbis toolchain (PS4-1c).
 *
 * Found by the probe_hello "clocks" step on the console (FW 9.00): std::chrono::steady_clock around usleep(20000) read
 * 0 us. The toolchain's musl <time.h> uses the LINUX clock ids (CLOCK_MONOTONIC = 1), libc.a / libc++.a call
 * clock_gettime() of libkernel, which is the FreeBSD one: id 1 there is CLOCK_VIRTUAL (user CPU time of the process),
 * which does not advance while the thread sleeps. FreeBSD ids: REALTIME 0, VIRTUAL 1, PROF 2, MONOTONIC 4, UPTIME 5,
 * UPTIME_PRECISE 7, UPTIME_FAST 8, REALTIME_PRECISE 9, REALTIME_FAST 10, MONOTONIC_PRECISE 11, MONOTONIC_FAST 12,
 * SECOND 13, THREAD_CPUTIME_ID 14, PROCESS_CPUTIME_ID 15. The mapping below turns every Linux id of <time.h> into its
 * FreeBSD equivalent. REALTIME (0) is the same in both. Pure function, unit tested on the host
 * (ps4/tests/clock_map_test.cpp). Used by ps4/src/clock_shim.c through the linker option --wrap=clock_gettime / clock_getres.
 */
#ifndef BLT2_PS4_CLOCK_MAP_H
#define BLT2_PS4_CLOCK_MAP_H

static inline int ps4_map_clock_id(int linux_id) {
  switch (linux_id) {
    case 0: return 0;     /* CLOCK_REALTIME */
    case 1: return 4;     /* CLOCK_MONOTONIC -> FreeBSD CLOCK_MONOTONIC */
    case 2: return 15;    /* CLOCK_PROCESS_CPUTIME_ID -> FreeBSD CLOCK_PROCESS_CPUTIME_ID */
    case 3: return 14;    /* CLOCK_THREAD_CPUTIME_ID -> FreeBSD CLOCK_THREAD_CPUTIME_ID */
    case 4: return 4;     /* CLOCK_MONOTONIC_RAW -> FreeBSD CLOCK_MONOTONIC */
    case 5: return 10;    /* CLOCK_REALTIME_COARSE -> CLOCK_REALTIME_FAST */
    case 6: return 12;    /* CLOCK_MONOTONIC_COARSE -> CLOCK_MONOTONIC_FAST */
    case 7: return 5;     /* CLOCK_BOOTTIME -> CLOCK_UPTIME */
    default: return linux_id;   /* anything else is passed through unchanged (a FreeBSD id given directly) */
  }
}

#endif
