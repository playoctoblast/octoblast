/* ps4/src/ps4_stdio_lock.h -- [3.5 PS4-COKME-1] locks for the console's stdio (see ps4_stdio_lock.c). */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
/* calls that found their lock held by another thread since the start (for the host log; 0 means no two threads ever met) */
unsigned long ps4_stdio_lock_waits(void);
/* the stripe a FILE address uses (the test checks the spread) */
unsigned ps4_stdio_lock_stripe_index(const void* f);
#ifdef __cplusplus
}
#endif
