/* ps4/src/ps4_threads.c -- PS4-8 round 2: two pthread wraps of the real app (docs/v35/PS4-8.md section 0b).
 *
 *  pthread_cond_timedwait   THE 0102 ABORT. The toolchain's headers and libkernel use FreeBSD errno numbers (ETIMEDOUT 60),
 *                           but the prebuilt libc++.a was compiled with Linux numbers: condition_variable.cpp.o
 *                           __do_timed_wait() accepts only 0 and 0x6e (110, Linux ETIMEDOUT) and throws system_error for
 *                           anything else. libkernel returns 60 on a timeout, so EVERY std::condition_variable wait_for /
 *                           wait_until that timed out threw inside a noexcept function -> std::terminate -> abort(): on the
 *                           console blt2::app::InternetPoller::loop() (lobby_client.cpp) died 1.9 s after Ana ekran
 *                           ("condition_variable timed_wait failed: Operation timed out", app20.log). LanDiscoveryImpl,
 *                           VoiceShell, the lobby session thread and melonDS Platform::Semaphore_TryWait use the same call.
 *                           The wrap maps 60 -> 110 and nothing else. It is the only libc++ errno literal that differs
 *                           (objdump scan of libc++.a / libc++abi.a, round 2). Callers compiled against the toolchain headers
 *                           would expect 60, so ps4/tools/build_app.sh fails the build when anything but libc++'s
 *                           __libcpp_condvar_timedwait calls the wrap (SDL's own cond code is not linked).
 *  pthread_create           thread names for crash reports: the kernel's report of the 0102 abort had an EMPTY thread name
 *                           (std::thread never names its threads; SDL names its own). Every thread the program creates now
 *                           starts in a trampoline that names itself "oct<n>@<start routine>" with pthread_set_name_np (SDL
 *                           uses the same call on itself; console-proven by PS4-5). <start routine> is the absolute address
 *                           as the kernel backtrace prints it (eboot text at 0x400000: subtract it, then llvm-symbolizer on
 *                           the ELF; for a std::thread it is the __thread_proxy<...> of that lambda). SDL renames its threads
 *                           afterwards. ps4_thread_name_self() gives the name back to the fatal-error hooks of main_ps4.cpp.
 *
 * Link only into blt2_app20_ps4 with --wrap=pthread_cond_timedwait --wrap=pthread_create (ps4/cmake/ps4_app.cmake); no new
 * import (pthread_set_name_np, pthread_self, pthread_create, pthread_cond_timedwait are already libkernel imports).
 * Host unit test: ps4/tests/threads_wrap_test.cpp (-DBLT2_PS4_HOST_TEST). */
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PS4_FBSD_ETIMEDOUT 60    /* libkernel's (and the toolchain header's) ETIMEDOUT */
#define PS4_LINUX_ETIMEDOUT 110  /* what the prebuilt libc++.a compares with (cmpl $0x6e in __do_timed_wait) */

#ifdef BLT2_PS4_HOST_TEST
#define PS4_SET_NAME(n) ((void)(n))
#else
extern int pthread_set_name_np(pthread_t, const char*);
#define PS4_SET_NAME(n) pthread_set_name_np(pthread_self(), (n))
#endif

extern int __real_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t);
extern int __real_pthread_create(pthread_t* th, const pthread_attr_t* a, void* (*fn)(void*), void* arg);

int __wrap_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t) {
    const int r = __real_pthread_cond_timedwait(c, m, t);
    return r == PS4_FBSD_ETIMEDOUT ? PS4_LINUX_ETIMEDOUT : r;
}

/* ---- thread names ---------------------------------------------------------------------------------------------------- */
#define PS4_TN_SLOTS 128
struct ps4_tn_slot {
    _Atomic uintptr_t self;   /* the thread's pthread_self(), 0 = empty; written after the name */
    char name[16];
};
static struct ps4_tn_slot g_tn[PS4_TN_SLOTS];
static atomic_uint g_tn_next;

struct ps4_tramp {
    void* (*fn)(void*);
    void* arg;
    unsigned slot;
    char name[16];
};

static uintptr_t ps4_self_key(void) {
    pthread_t s = pthread_self();
    uintptr_t k = 0;
    memcpy(&k, &s, sizeof s < sizeof k ? sizeof s : sizeof k);
    return k;
}

static void* ps4_thread_tramp(void* p) {
    struct ps4_tramp t = *(struct ps4_tramp*)p;
    free(p);
    PS4_SET_NAME(t.name);
    struct ps4_tn_slot* s = &g_tn[t.slot];
    atomic_store_explicit(&s->self, 0, memory_order_relaxed);
    memcpy(s->name, t.name, sizeof s->name);
    const uintptr_t me = ps4_self_key();
    atomic_store_explicit(&s->self, me, memory_order_release);
    void* r = t.fn(t.arg);
    /* pthread_t values are reused after a join: forget this thread (unless the ring already gave the slot away) */
    uintptr_t want = me;
    atomic_compare_exchange_strong_explicit(&s->self, &want, 0, memory_order_acq_rel, memory_order_relaxed);
    return r;
}

int __wrap_pthread_create(pthread_t* th, const pthread_attr_t* a, void* (*fn)(void*), void* arg) {
    struct ps4_tramp* t = (struct ps4_tramp*)malloc(sizeof *t);
    if (!t) return __real_pthread_create(th, a, fn, arg);   /* no name rather than no thread */
    const unsigned n = atomic_fetch_add_explicit(&g_tn_next, 1u, memory_order_relaxed) + 1u;
    t->fn = fn;
    t->arg = arg;
    t->slot = (n - 1u) % PS4_TN_SLOTS;
    snprintf(t->name, sizeof t->name, "oct%u@%lx", n, (unsigned long)(uintptr_t)fn);
    const int r = __real_pthread_create(th, a, ps4_thread_tramp, t);
    if (r != 0) free(t);
    return r;
}

/* ---- pthread_mutexattr_t: PS4-8 round 4 (the 0104 "no sound": SDL ran the CAPTURE thread on the output device) ----------
 * The toolchain's <pthread.h> takes musl's  typedef struct { unsigned __attr; } pthread_mutexattr_t;  (4 bytes), but
 * libkernel's pthread_mutexattr_init is FreeBSD's: it allocates an attribute object and stores its 8-byte POINTER in *attr.
 * Every caller with the attribute on its stack lost the 4 bytes after it. In SDL_CreateMutex (SDL_sysmutex.c: attr at
 * rbp-0x14) those are the low half of the caller's SAVED rbx (rbp-0x10), so every SDL_CreateMutex returned with the low 32
 * bits of the caller's rbx replaced by the high half of a libkernel heap pointer (non-zero). open_audio_device keeps
 * `iscapture` in ebx across its SDL_CreateMutex(device->mixer_lock): the output device (device->iscapture = 0, stored before
 * that call) then got SDL_CaptureAudio as its thread (cmovne on ebx after the call), whose first CaptureFromDevice (SDL's
 * default: -1) called SDL_OpenedAudioDeviceDisconnected: 0104's "caller 0x803627" = SDL_CaptureAudio+0x207, "after 0 grains".
 * The same return handed SDL_CreateRenderer a damaged window pointer in rbx (SDL_GetWindowFlags/SDL_SetWindowData on it).
 * libc++'s __libcpp_recursive_mutex_init has the same 4-byte attribute (by luck next to padding).
 * The fix keeps musl's 4-byte layout in the caller's memory and never lets libkernel write into it: the attribute calls only
 * record the type there, and pthread_mutex_init builds a real libkernel attribute in its OWN frame (with slack), creates the
 * mutex and destroys the attribute (FreeBSD copies the attribute into the mutex). The type value passes through unchanged
 * (the toolchain header already uses FreeBSD's numbers: ERRORCHECK 1, RECURSIVE 2, NORMAL 3). ps4/tools/build_app.sh fails
 * the build when anything but these wraps calls the libkernel attribute functions. */
typedef struct { unsigned attr; } ps4_musl_mutexattr;   /* the caller's 4 bytes (the toolchain's pthread_mutexattr_t) */
#ifndef BLT2_PS4_HOST_TEST
_Static_assert(sizeof(pthread_mutexattr_t) == sizeof(ps4_musl_mutexattr), "toolchain pthread_mutexattr_t is not musl's 4 bytes");
#endif
#define PS4_MA_MAGIC 0x4d410000u   /* "MA" in the high half: an attribute these wraps initialised */
#define PS4_MA_TYPE_SET 0x8000u
#define PS4_EINVAL 22               /* the same number in FreeBSD and Linux */

extern int __real_pthread_mutexattr_init(void* a);
extern int __real_pthread_mutexattr_settype(void* a, int type);
extern int __real_pthread_mutexattr_destroy(void* a);
extern int __real_pthread_mutex_init(void* m, const void* a);

int __wrap_pthread_mutexattr_init(void* a) {
    ps4_musl_mutexattr* x = (ps4_musl_mutexattr*)a;
    if (!x) return PS4_EINVAL;
    x->attr = PS4_MA_MAGIC;   /* 4 bytes, as the caller allocated */
    return 0;
}

int __wrap_pthread_mutexattr_settype(void* a, int type) {
    ps4_musl_mutexattr* x = (ps4_musl_mutexattr*)a;
    if (!x || (x->attr & 0xffff0000u) != PS4_MA_MAGIC) return PS4_EINVAL;
    if (type < 1 || type > 0x7f) return PS4_EINVAL;   /* libkernel judges the value itself in pthread_mutex_init */
    x->attr = PS4_MA_MAGIC | PS4_MA_TYPE_SET | (unsigned)type;
    return 0;
}

int __wrap_pthread_mutexattr_destroy(void* a) {
    ps4_musl_mutexattr* x = (ps4_musl_mutexattr*)a;
    if (!x || (x->attr & 0xffff0000u) != PS4_MA_MAGIC) return PS4_EINVAL;
    x->attr = 0;
    return 0;
}

int __wrap_pthread_mutex_init(void* m, const void* a) {
    const ps4_musl_mutexattr* x = (const ps4_musl_mutexattr*)a;
    if (!x) return __real_pthread_mutex_init(m, NULL);
    if ((x->attr & 0xffff0000u) != PS4_MA_MAGIC) return PS4_EINVAL;
    void* real_attr[4] = {0, 0, 0, 0};   /* libkernel writes one pointer; slack for any larger layout */
    int r = __real_pthread_mutexattr_init(real_attr);
    if (r != 0) return r;
    if (x->attr & PS4_MA_TYPE_SET) r = __real_pthread_mutexattr_settype(real_attr, (int)(x->attr & 0x7fu));
    if (r == 0) r = __real_pthread_mutex_init(m, real_attr);
    (void)__real_pthread_mutexattr_destroy(real_attr);
    return r;
}

/* the calling thread's name from the table: 1 = found, 0 = not created through the wrap (the main thread "eboot.bin") */
int ps4_thread_name_self(char* out, size_t n) {
    if (!out || n == 0) return 0;
    const uintptr_t k = ps4_self_key();
    const unsigned last = atomic_load_explicit(&g_tn_next, memory_order_relaxed);
    for (unsigned j = 0; j < PS4_TN_SLOTS; ++j) {   /* newest first: a reused pthread_t finds its own, latest name */
        const unsigned i = (last + 2u * PS4_TN_SLOTS - 1u - j) % PS4_TN_SLOTS;
        if (atomic_load_explicit(&g_tn[i].self, memory_order_acquire) != k) continue;
        char tmp[sizeof g_tn[i].name];
        memcpy(tmp, g_tn[i].name, sizeof tmp);
        tmp[sizeof tmp - 1] = 0;
        snprintf(out, n, "%s", tmp);
        return 1;
    }
    snprintf(out, n, "main or unnamed");
    return 0;
}
