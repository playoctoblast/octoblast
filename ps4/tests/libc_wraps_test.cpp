// Host unit test of ps4/src/libc_once.c and libc_sys.c (PS4-6): the pthread_once wrap, the sysconf number mapping and the entropy wraps.
// Build (this Mac, any clang; the three renames make the wraps ordinary functions):
//   R="-DBLT2_PS4_HOST_TEST -D__wrap_pthread_once=t_pthread_once -D__wrap_sysconf=t_sysconf -D__wrap_getentropy=t_getentropy -D__wrap_getrandom=t_getrandom"
//   clang $R -c ps4/src/libc_once.c -o once.o && clang $R -c ps4/src/libc_sys.c -o sys.o
//   clang++ -std=c++17 ps4/tests/libc_wraps_test.cpp once.o sys.o -o libc_wraps_test && ./libc_wraps_test
// The test supplies fake sysctlbyname / __real_sysconf, so no console symbol is needed.
#include <pthread.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <chrono>
#include <atomic>
#include <vector>
#include <thread>
#include <unistd.h>

extern "C" {
int t_pthread_once(int*, void (*)(void));
long t_sysconf(int);
int t_getentropy(void*, size_t);
ssize_t t_getrandom(void*, size_t, unsigned);

// fakes the wraps call: the toolchain's FreeBSD sysconf and sysctlbyname
static int g_sysctl_fail = 0;
static int g_sysctl_calls = 0;
long __real_sysconf(int name) { return 1000 + name; }   // 1000 + the number it was asked: shows the mapping
int sysctlbyname(const char* name, void* oldp, size_t* oldlenp, const void*, size_t) {
    g_sysctl_calls++;
    if (g_sysctl_fail || std::strcmp(name, "kern.arandom") != 0) { errno = ENOENT; return -1; }
    size_t n = *oldlenp > 256 ? 256 : *oldlenp;   // like the kernel: at most 256 bytes per call
    for (size_t i = 0; i < n; i++) static_cast<uint8_t*>(oldp)[i] = static_cast<uint8_t>(0xA5 ^ (g_sysctl_calls * 7 + i));
    *oldlenp = n;
    return 0;
}
}

static int g_runs;
static void slow_init() { std::this_thread::sleep_for(std::chrono::milliseconds(30)); g_runs++; }
static int fails = 0;
#define CHECK(c, msg) do { if (!(c)) { std::printf("FAIL: %s\n", msg); fails++; } } while (0)

int main() {
    // pthread_once: 16 threads, one init, all callers return only after it finished, a later call does not run it again
    static int once = 0;   // PTHREAD_ONCE_INIT
    std::atomic<int> done_before_init{0};
    std::vector<std::thread> th;
    for (int i = 0; i < 16; i++) th.emplace_back([&] { t_pthread_once(&once, slow_init); if (g_runs != 1) done_before_init++; });
    for (auto& t : th) t.join();
    CHECK(g_runs == 1, "init ran exactly once");
    CHECK(done_before_init == 0, "no caller returned before init finished");
    CHECK(once == 2, "control word is done (2)");
    t_pthread_once(&once, slow_init);
    CHECK(g_runs == 1, "a later call does not rerun");
    // only the caller's 4 bytes are written
    struct { int c; unsigned char guard[28]; } box;
    std::memset(&box, 0xEE, sizeof box); box.c = 0;
    t_pthread_once(&box.c, [] {});
    bool guard_ok = true;
    for (unsigned char b : box.guard) guard_ok = guard_ok && b == 0xEE;
    CHECK(guard_ok && box.c == 2, "nothing beyond the 4-byte control is touched");

    // sysconf: the Linux numbers of the toolchain header map to FreeBSD's 57/58/47, others pass through
    CHECK(t_sysconf(83) == 1057, "_SC_NPROCESSORS_CONF -> 57");
    CHECK(t_sysconf(84) == 1058, "_SC_NPROCESSORS_ONLN -> 58");
    CHECK(t_sysconf(30) == 1047, "_SC_PAGESIZE -> 47");
    CHECK(t_sysconf(5) == 1005, "other names pass through");

    // entropy
    unsigned char b[600] = {};
    CHECK(t_getentropy(b, 16) == 0, "getentropy(16)");
    CHECK(t_getentropy(b, 256) == 0, "getentropy(256)");
    errno = 0; CHECK(t_getentropy(b, 257) == -1 && errno == EIO, "getentropy(257) fails with EIO");
    CHECK(t_getentropy(b, 0) == 0, "getentropy(0)");
    g_sysctl_calls = 0;
    std::memset(b, 0, sizeof b);
    CHECK(t_getrandom(b, 600, 0) == 600, "getrandom(600) returns 600");
    CHECK(g_sysctl_calls == 3, "600 bytes need 3 sysctl calls (256 + 256 + 88)");
    int nz = 0; for (unsigned char c : b) nz += c != 0;
    CHECK(nz > 500, "the 600 bytes are filled");
    // sysctl refused: /dev/urandom is the fallback
    g_sysctl_fail = 1;
    std::memset(b, 0, 64);
    CHECK(t_getentropy(b, 32) == 0, "getentropy falls back to /dev/urandom");
    nz = 0; for (int i = 0; i < 32; i++) nz += b[i] != 0;
    CHECK(nz > 16, "fallback bytes are filled");
    std::printf("libc_wraps_test: %s\n", fails ? "FAIL" : "OK");
    return fails ? 1 : 0;
}
