/* ps4/src/ps4_stdio_lock.c -- [3.5 PS4-COKME-1] locks for the console's stdio (the 03.58 first-start SIGBUS).
 *
 * THE CRASH. 03.58, first start after the install: SIGBUS on the main thread at frame 0, addr 0xc8ac9b = 0x400000 + 0x88ac9b,
 * the "ret" at the end of musl's vfprintf in that ELF. A SIGBUS whose address is an instruction is a general protection fault
 * (FreeBSD reports T_PROTFLT as SIGBUS with ksi_addr = rip); on a "ret" it means the return address on the stack was not a
 * canonical address: vfprintf's own frame had been overwritten (text bytes are not canonical addresses).
 *
 * WHY. The toolchain's libc is musl, but the program's threads come from libkernel (pthread_create is a libkernel import), so
 * musl never learns that the process is threaded: libc.threaded stays 0, stdin/stdout/stderr keep their static lock = -1
 * ("no locking") and every FILE that fopen/fdopen creates gets lock = -1 too (fdopen: `if (!libc.threaded) f->lock = -1`).
 * Every stdio call of the program therefore runs WITHOUT a lock on every FILE (checked in the 03.58 ELF: __stderr_FILE.lock is
 * -1 in .data and nothing writes __libc+4). stderr is unbuffered: musl's vfprintf then lends the FILE an 80-byte buffer ON ITS
 * OWN STACK (f->buf = internal_buf, f->wend = its end) for the call. Two threads printing to stderr at once mix the pointers of
 * two stacks in one FILE: a write bounded by the other thread's wend runs past the 80 bytes into the writer's own frame, up to its
 * return address -> the "ret" faults. At start-up the main thread prints (e.g. "[sonan] on: ..." at the first board layout) while
 * the voice threads, the microphone probe and SDL print too; app20.log of both 03.58 runs shows the interleaved, garbled lines.
 * The host log (g_hostlog, buffered) had the same unlocked race between the main thread and the probe thread (heap buffer).
 *
 * THE FIX. The program's references to the stdio functions that write to, flush, open, close or re-buffer a FILE go through
 * these wraps (--wrap list in ps4/cmake/ps4_app.cmake, ps4_use_stdio_lock()). A wrap holds a lock for the whole call:
 *   * a stripe lock chosen by the FILE's address (16 stripes: two different files rarely wait for each other), RECURSIVE (a real
 *     function may call another wrapped one on the same FILE: fclose -> fflush, puts -> fputs);
 *   * the LIST lock for the calls that add a FILE to or remove one from musl's open-file list, or walk it: fopen, fdopen,
 *     fclose, fflush(NULL). Order: list first, then stripes in ascending order (fflush(NULL) takes all of them); a call
 *     that holds a stripe never asks for the list, so the order cannot invert.
 * The locks are libkernel mutexes that start zeroed (the static initializer libc++'s std::mutex uses all over the program) plus
 * an owner / depth pair for the recursion. Nothing else changes: the real musl functions do the work, under the lock.
 * Reading calls (fread, fgets, fscanf, fseek, ftell) are not wrapped: every FILE that is read belongs to one thread. Only names
 * the program references are wrapped: freopen, perror and putc are not used, and a wrap would make the link take Sony's
 * libSceLibcInternal function as a NEW import (the import audit of build_app.sh refuses it; libc.a does not give them here).
 *
 * Host unit test: ps4/tests/stdio_lock_test.cpp (-DBLT2_PS4_HOST_TEST: the __real_* functions are the test's own models, among
 * them a model of musl's unlocked unbuffered stream that overflows a stack buffer under ASan when the lock is off). */
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include "ps4_stdio_lock.h"

#define PS4_STDIO_STRIPES 16

struct ps4_rlock {
    pthread_mutex_t m;          /* static initializer (zero on the console: libkernel initialises it on first use, as std::mutex) */
    _Atomic uintptr_t owner;    /* the holder's pthread_self(), 0 = free */
    unsigned depth;             /* only the holder reads or writes it */
};

#define PS4_RLOCK_INIT { PTHREAD_MUTEX_INITIALIZER, 0, 0 }   /* all zero bytes with the toolchain's (musl) header */
static struct ps4_rlock g_stripe[PS4_STDIO_STRIPES] = {[0 ... PS4_STDIO_STRIPES - 1] = PS4_RLOCK_INIT};
static struct ps4_rlock g_list = PS4_RLOCK_INIT;
static atomic_ulong g_waits;    /* calls that found their lock held by another thread (ps4_stdio_lock_waits) */

static uintptr_t ps4_stdio_self(void) {
    pthread_t s = pthread_self();
    uintptr_t k = 0;
    memcpy(&k, &s, sizeof s < sizeof k ? sizeof s : sizeof k);
    return k ? k : (uintptr_t)1;
}

static void rl_lock(struct ps4_rlock* l) {
    const uintptr_t me = ps4_stdio_self();
    if (atomic_load_explicit(&l->owner, memory_order_relaxed) == me) {   /* only this thread can have stored its own id */
        ++l->depth;
        return;
    }
    if (pthread_mutex_trylock(&l->m) != 0) {
        atomic_fetch_add_explicit(&g_waits, 1ul, memory_order_relaxed);
        pthread_mutex_lock(&l->m);
    }
    atomic_store_explicit(&l->owner, me, memory_order_relaxed);
    l->depth = 1;
}

static void rl_unlock(struct ps4_rlock* l) {
    if (--l->depth == 0) {
        atomic_store_explicit(&l->owner, 0, memory_order_relaxed);
        pthread_mutex_unlock(&l->m);
    }
}

static struct ps4_rlock* stripe_of(const void* f) {
    const uintptr_t a = (uintptr_t)f;
    return &g_stripe[((a >> 4) ^ (a >> 9) ^ (a >> 14)) % PS4_STDIO_STRIPES];
}

static void lock_all(void) {
    rl_lock(&g_list);
    for (int i = 0; i < PS4_STDIO_STRIPES; ++i) rl_lock(&g_stripe[i]);
}

static void unlock_all(void) {
    for (int i = PS4_STDIO_STRIPES - 1; i >= 0; --i) rl_unlock(&g_stripe[i]);
    rl_unlock(&g_list);
}

unsigned long ps4_stdio_lock_waits(void) { return atomic_load_explicit(&g_waits, memory_order_relaxed); }
unsigned ps4_stdio_lock_stripe_index(const void* f) { return (unsigned)(stripe_of(f) - g_stripe); }

/* ---- the real functions (musl's, through --wrap) ---------------------------------------------------------------------- */
extern int __real_vfprintf(FILE* f, const char* fmt, va_list ap);
extern int __real_fputs(const char* s, FILE* f);
extern int __real_puts(const char* s);
extern int __real_fputc(int c, FILE* f);
extern int __real_putchar(int c);
extern size_t __real_fwrite(const void* p, size_t sz, size_t n, FILE* f);
extern int __real_fflush(FILE* f);
extern wint_t __real_fputwc(wchar_t c, FILE* f);
extern int __real_vfwprintf(FILE* f, const wchar_t* fmt, va_list ap);
extern FILE* __real_fopen(const char* path, const char* mode);
extern FILE* __real_fdopen(int fd, const char* mode);
extern int __real_fclose(FILE* f);
extern int __real_setvbuf(FILE* f, char* buf, int mode, size_t size);

/* ---- the wraps ---------------------------------------------------------------------------------------------------------- */
int __wrap_vfprintf(FILE* f, const char* fmt, va_list ap) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_vfprintf(f, fmt, ap);
    rl_unlock(l);
    return r;
}

int __wrap_fprintf(FILE* f, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = __wrap_vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

int __wrap_vprintf(const char* fmt, va_list ap) { return __wrap_vfprintf(stdout, fmt, ap); }

int __wrap_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    const int r = __wrap_vfprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}

int __wrap_fputs(const char* s, FILE* f) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_fputs(s, f);
    rl_unlock(l);
    return r;
}

int __wrap_puts(const char* s) {
    struct ps4_rlock* l = stripe_of(stdout);
    rl_lock(l);
    const int r = __real_puts(s);
    rl_unlock(l);
    return r;
}

int __wrap_fputc(int c, FILE* f) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_fputc(c, f);
    rl_unlock(l);
    return r;
}

int __wrap_putchar(int c) {
    struct ps4_rlock* l = stripe_of(stdout);
    rl_lock(l);
    const int r = __real_putchar(c);
    rl_unlock(l);
    return r;
}

size_t __wrap_fwrite(const void* p, size_t sz, size_t n, FILE* f) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const size_t r = __real_fwrite(p, sz, n, f);
    rl_unlock(l);
    return r;
}

int __wrap_fflush(FILE* f) {
    if (!f) {   /* every open FILE: the list and every stripe */
        lock_all();
        const int r = __real_fflush(f);
        unlock_all();
        return r;
    }
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_fflush(f);
    rl_unlock(l);
    return r;
}

wint_t __wrap_fputwc(wchar_t c, FILE* f) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const wint_t r = __real_fputwc(c, f);
    rl_unlock(l);
    return r;
}

int __wrap_vfwprintf(FILE* f, const wchar_t* fmt, va_list ap) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_vfwprintf(f, fmt, ap);
    rl_unlock(l);
    return r;
}

FILE* __wrap_fopen(const char* path, const char* mode) {
    rl_lock(&g_list);
    FILE* r = __real_fopen(path, mode);
    rl_unlock(&g_list);
    return r;
}

FILE* __wrap_fdopen(int fd, const char* mode) {
    rl_lock(&g_list);
    FILE* r = __real_fdopen(fd, mode);
    rl_unlock(&g_list);
    return r;
}

int __wrap_fclose(FILE* f) {
    rl_lock(&g_list);
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_fclose(f);
    rl_unlock(l);
    rl_unlock(&g_list);
    return r;
}

int __wrap_setvbuf(FILE* f, char* buf, int mode, size_t size) {
    struct ps4_rlock* l = stripe_of(f);
    rl_lock(l);
    const int r = __real_setvbuf(f, buf, mode, size);
    rl_unlock(l);
    return r;
}
