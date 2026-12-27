/* ps4/src/thread_place.h -- PS4-2i: place the threads a library creates (the melonDS soft-2D workers, std::thread inside
 * the core) on chosen CPU cores without editing that library. Link the executable with --wrap=pthread_create
 * (ps4_use_thread_place() in ps4/CMakeLists.txt): every pthread_create of the program then goes through
 * __wrap_pthread_create. While armed with N affinity masks, the next N threads start in a trampoline that first sets
 * their own affinity (scePthreadSetaffinity on themselves), records the result, then runs the real start routine.
 * Disarmed (the default) the wrapper only forwards to the real pthread_create. Arm, create and disarm on one thread. */
#ifndef BLT2_PS4_THREAD_PLACE_H
#define BLT2_PS4_THREAD_PLACE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define PS4TP_MAX 8
void ps4tp_arm(const uint64_t* masks, int n);   /* the next n created threads get masks[0..n-1] */
int ps4tp_disarm(void);                          /* returns how many threads were placed since ps4tp_arm */
/* the record of placed thread i (0..): 0 while that thread has not run its trampoline yet, else 1 */
int ps4tp_record(int i, uint64_t* want, uint64_t* got, int* rc_set, int* rc_get, int* cpu);
#ifdef __cplusplus
}
#endif
#endif
