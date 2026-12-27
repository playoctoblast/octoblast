// Host unit test of ps4/src/cxa_thread_atexit.cpp (compiled with -DBLT2_PS4_CXA_TEST_NAME=blt2_cxa_impl):
// order (reverse), registration from inside a dtor, one list per thread.
#include <pthread.h>
#include <cstdio>
#include <cstring>
extern "C" int blt2_cxa_impl(void (*)(void*), void*, void*);
static char g_log[64]; static int g_n;
static void rec(void* p) { g_log[g_n++] = *static_cast<char*>(p); }
static char cA = 'A', cB = 'B', cC = 'C', cD = 'D';
static void chain(void* p) { rec(p); blt2_cxa_impl(rec, &cD, nullptr); }  // registers D while the list runs
static void* th(void*) {
    blt2_cxa_impl(rec, &cA, nullptr); blt2_cxa_impl(chain, &cB, nullptr); blt2_cxa_impl(rec, &cC, nullptr);
    return nullptr;
}
int main() {
    pthread_t t; pthread_create(&t, nullptr, th, nullptr); pthread_join(t, nullptr);
    // C first (newest), then B (registers D), D runs next (newest first), then A
    bool ok = std::strcmp(g_log, "CBDA") == 0;
    std::printf("order=%s %s\n", g_log, ok ? "OK" : "FAIL");
    return ok ? 0 : 1;
}
