// ps4/tests/threads_wrap_test.cpp -- host unit test of ps4/src/ps4_threads.c (PS4-8 rounds 2 and 4).
//   cc -std=c11 -DBLT2_PS4_HOST_TEST -c ps4/src/ps4_threads.c -o t.o && c++ -std=c++17 ps4/tests/threads_wrap_test.cpp t.o -o t && ./t
// The __real_ functions are fakes: the timed wait returns the queued code, pthread_create is the host's.
#undef NDEBUG
#include <pthread.h>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
int __wrap_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t);
int __wrap_pthread_create(pthread_t* th, const pthread_attr_t* a, void* (*fn)(void*), void* arg);
int ps4_thread_name_self(char* out, size_t n);
int __real_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t);
int __real_pthread_create(pthread_t* th, const pthread_attr_t* a, void* (*fn)(void*), void* arg);
int __wrap_pthread_mutexattr_init(void* a);
int __wrap_pthread_mutexattr_settype(void* a, int type);
int __wrap_pthread_mutexattr_destroy(void* a);
int __wrap_pthread_mutex_init(void* m, const void* a);
}

/* round 4: fake libkernel attribute functions with FreeBSD's layout: *attr is an 8-byte pointer to an attribute object */
struct FakeAttr { int type; };
static FakeAttr g_attr_obj;
static int g_attr_live, g_seen_type = -1, g_mutex_inits;
static const void* g_seen_attr = (const void*)1;
extern "C" int __real_pthread_mutexattr_init(void* a) {
    FakeAttr* o = &g_attr_obj;
    o->type = 1;   /* FreeBSD's default: ERRORCHECK */
    memcpy(a, &o, sizeof o);   /* the 8-byte store that broke the 4-byte musl attribute */
    ++g_attr_live;
    return 0;
}
extern "C" int __real_pthread_mutexattr_settype(void* a, int type) {
    FakeAttr* o; memcpy(&o, a, sizeof o);
    if (o != &g_attr_obj) return 22;
    o->type = type;
    return 0;
}
extern "C" int __real_pthread_mutexattr_destroy(void* a) {
    FakeAttr* o; memcpy(&o, a, sizeof o);
    if (o != &g_attr_obj) return 22;
    memset(a, 0, sizeof o);
    --g_attr_live;
    return 0;
}
extern "C" int __real_pthread_mutex_init(void* m, const void* a) {
    (void)m;
    ++g_mutex_inits;
    g_seen_attr = a;
    if (a) { FakeAttr* o; memcpy(&o, a, sizeof o); g_seen_type = o == &g_attr_obj ? o->type : -2; }
    else g_seen_type = 0;
    return 0;
}
constexpr unsigned PS4_TN_SLOTS = 128;   // ps4_threads.c

static int g_fake_rc;
extern "C" int __real_pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t) {
    (void)c; (void)m; (void)t;
    return g_fake_rc;
}
extern "C" int __real_pthread_create(pthread_t* th, const pthread_attr_t* a, void* (*fn)(void*), void* arg) {
    return pthread_create(th, a, fn, arg);
}

extern "C" void* worker(void* arg) {
    char* out = (char*)arg;
    const int found = ps4_thread_name_self(out, 32);
    return (void*)(intptr_t)found;
}

int main(void) {
    /* the timed wait: FreeBSD ETIMEDOUT becomes libc++'s Linux ETIMEDOUT; everything else passes unchanged */
    const int in[] = {0, 60, 110, 22, 1, 4};
    const int want[] = {0, 110, 110, 22, 1, 4};
    for (unsigned i = 0; i < sizeof in / sizeof in[0]; ++i) {
        g_fake_rc = in[i];
        assert(__wrap_pthread_cond_timedwait(nullptr, nullptr, nullptr) == want[i]);
    }
    /* names: the first thread is oct1@<worker>, the second oct2@<worker>; the main thread is not in the table */
    char exp[32], got[32];
    for (unsigned n = 1; n <= 2; ++n) {
        pthread_t th;
        memset(got, 0, sizeof got);
        assert(__wrap_pthread_create(&th, nullptr, worker, got) == 0);
        void* found = nullptr;
        assert(pthread_join(th, &found) == 0);
        assert((intptr_t)found == 1);
        snprintf(exp, sizeof exp, "oct%u@%lx", n, (unsigned long)(uintptr_t)worker);
        exp[15] = 0;   /* the table keeps 15 characters, as the kernel's name */
        if (strcmp(got, exp) != 0) { printf("got %s want %s\n", got, exp); return 1; }
    }
    assert(ps4_thread_name_self(got, sizeof got) == 0 && strcmp(got, "main or unnamed") == 0);
    /* more threads than slots: the ring reuses slots and the newest thread still finds its own name */
    for (unsigned n = 3; n <= 3 + PS4_TN_SLOTS; ++n) {
        pthread_t th;
        assert(__wrap_pthread_create(&th, nullptr, worker, got) == 0);
        void* found = nullptr;
        assert(pthread_join(th, &found) == 0 && (intptr_t)found == 1);
    }
    /* round 4: the caller's 4-byte musl attribute (SDL_CreateMutex: attr right below the saved rbx) is never overrun */
    struct Frame { uint32_t attr; uint32_t saved_rbx_low; } fr{0xdeadbeefu, 0x00000000u};   /* iscapture = 0 */
    static_assert(sizeof(Frame) == 8, "layout");
    char mtx[64];
    assert(__wrap_pthread_mutexattr_init(&fr.attr) == 0);
    assert(fr.saved_rbx_low == 0);
    assert(__wrap_pthread_mutexattr_settype(&fr.attr, 2) == 0);   /* RECURSIVE (FreeBSD numbering, passed through) */
    assert(fr.saved_rbx_low == 0);
    assert(__wrap_pthread_mutex_init(mtx, &fr.attr) == 0);
    assert(fr.saved_rbx_low == 0 && g_mutex_inits == 1 && g_seen_type == 2 && g_attr_live == 0);
    assert(__wrap_pthread_mutexattr_destroy(&fr.attr) == 0 && fr.saved_rbx_low == 0);
    /* no type set: libkernel's default type; a NULL attribute passes through as NULL */
    assert(__wrap_pthread_mutexattr_init(&fr.attr) == 0);
    assert(__wrap_pthread_mutex_init(mtx, &fr.attr) == 0 && g_seen_type == 1 && g_attr_live == 0);
    assert(__wrap_pthread_mutex_init(mtx, nullptr) == 0 && g_seen_attr == nullptr && g_seen_type == 0);
    /* misuse: an attribute these wraps did not initialise, a bad type */
    uint32_t junk = 0x12345678u;
    assert(__wrap_pthread_mutexattr_settype(&junk, 2) == 22 && __wrap_pthread_mutex_init(mtx, &junk) == 22);
    assert(__wrap_pthread_mutexattr_settype(&fr.attr, 0) == 22 && fr.saved_rbx_low == 0);
    assert(g_mutex_inits == 3);
    printf("threads_wrap_test: OK\n");
    return 0;
}
