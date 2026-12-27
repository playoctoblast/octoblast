/* ps4/src/libc_once.c -- PS4-6, K5 of docs/v31/w1_PS42I.md: pthread_once with the toolchain's own 4-byte pthread_once_t.
 *
 * The toolchain's <pthread.h> (musl-derived) has `typedef int pthread_once_t`, PTHREAD_ONCE_INIT 0. The link line puts
 * libkernel first, so every pthread_once() of the program (libc++abi's exception globals, std::call_once users, ps4/src/
 * cxa_thread_atexit.cpp) resolved to libkernel's FreeBSD function, whose control object is a 16-byte struct: up to 12
 * bytes after the caller's 4-byte flag could be written. The console probe (probe_sys rt-once, FW 9.00) saw no write
 * beyond the first 4 bytes, so no damage is known; this wrapper removes the question: it only ever touches the 4 bytes
 * the caller owns (0 = not started, 1 = running, 2 = done), with C11 atomics, and never calls libkernel.
 *
 * Link with --wrap=pthread_once (ps4_use_libc_shims() in ps4/cmake/ps4_app.cmake). Without the link option this file
 * is inert. Host unit test: ps4/tests/libc_wraps_test.cpp (-DBLT2_PS4_HOST_TEST -D__wrap_pthread_once=ps4_test_once). */
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>

#ifdef BLT2_PS4_HOST_TEST   /* a host libc's pthread_once_t is a struct: the test passes a plain int, which is what the toolchain has */
typedef int ps4_once_t;
#else
typedef pthread_once_t ps4_once_t;
#endif

int __wrap_pthread_once(ps4_once_t* ctl, void (*init)(void)) {
    _Static_assert(sizeof(ps4_once_t) == sizeof(int) && sizeof(atomic_int) == sizeof(int), "4-byte once control");
    atomic_int* s = (atomic_int*)ctl;
    if (atomic_load_explicit(s, memory_order_acquire) == 2) return 0;
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(s, &expected, 1, memory_order_acq_rel, memory_order_acquire)) {
        init();
        atomic_store_explicit(s, 2, memory_order_release);
        return 0;
    }
    /* another thread is running init(): wait until it is done (the standard's pthread_once blocks as well) */
    while (atomic_load_explicit(s, memory_order_acquire) != 2) sched_yield();
    return 0;
}
