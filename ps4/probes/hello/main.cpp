// ps4/probes/hello: PS4-1 smoke test for the OpenOrbis toolchain. It exercises the C/C++ runtime features the shared
// code needs (exceptions, std::thread, thread_local, std::filesystem, <random>, <chrono>, C++20 language features) and
// writes every line to /data/octoblast_test/probe_hello.log and to klog. It never reads or writes anything else.
// The data folder is the TEST folder; the live folder (/data/octoblast) is never touched.
// Crash-safe (PS4-1b): every step logs "begin" BEFORE it runs and records itself in probe_hello.state; if the previous
// launch died inside a step (state still says "running <step>"), that step is added to probe_hello.skip and skipped
// from then on (delete the .state/.skip files on the console to retry everything), so one failing step hides nothing.
// PS4-1c: the console run showed "steady_clock around usleep(20000): 0 us" and "thread_local main=0" (initialiser 7). The
// clocks step now measures every clock against every sleep call and walks the FreeBSD clock ids; the tls step probes
// thread_local initialisation (constant, array, dynamic) in the main and in a new thread; a sysinfo step prints the memory
// numbers and a malloc capacity test. Linked with --wrap=clock_gettime (ps4/src/clock_shim.c): steady_clock below is the
// SHIMMED clock, "raw id N" lines call libkernel's clock_gettime directly.
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <compare>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>

static const char* kDir = "/data/octoblast_test";
static std::FILE* g_log = nullptr;

static void say(const char* fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  sceKernelDebugOutText(0, buf);
  sceKernelDebugOutText(0, "\n");
  if (g_log) {
    std::fputs(buf, g_log);
    std::fputc('\n', g_log);
    std::fflush(g_log);
  }
}

thread_local int tl_value = 7;
thread_local int tl_arr[4] = {1, 2, 3, 4};
thread_local int tl_zero;
struct TlDyn {
  int v;
  TlDyn() : v(42) {}
};
thread_local TlDyn tl_dyn;

extern "C" int __real_clock_gettime(clockid_t, struct timespec*);   // libkernel's own (see ps4/src/clock_shim.c)

struct Pt {
  int x, y;
  auto operator<=>(const Pt&) const = default;   // C++20 defaulted three-way comparison
};

static std::string path(const char* leaf) { return std::string(kDir) + "/" + leaf; }

static std::string slurp(const char* leaf) {
  std::string r;
  if (std::FILE* f = std::fopen(path(leaf).c_str(), "r")) {
    char b[256];
    size_t n;
    while ((n = std::fread(b, 1, sizeof b, f)) > 0) r.append(b, n);
    std::fclose(f);
  }
  return r;
}

static void spit(const char* leaf, const std::string& v, const char* mode) {
  if (std::FILE* f = std::fopen(path(leaf).c_str(), mode)) {
    std::fputs(v.c_str(), f);
    std::fflush(f);
    std::fclose(f);
  }
}

static std::string g_skip;

template <class F>
static void step(const char* name, F fn) {
  if (g_skip.find(std::string("[") + name + "]") != std::string::npos) {
    say("step %s: SKIPPED (it crashed the previous launch)", name);
    return;
  }
  spit("probe_hello.state", std::string("running ") + name + "\n", "w");
  say("step %s: begin", name);
  fn();
  say("step %s: ok", name);
  spit("probe_hello.state", "idle\n", "w");
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  std::error_code ec;
  std::filesystem::create_directories(kDir, ec);
  // previous launch crashed inside a step?
  std::string st = slurp("probe_hello.state");
  g_skip = slurp("probe_hello.skip");
  if (st.rfind("running ", 0) == 0) {
    std::string bad = st.substr(8);
    while (!bad.empty() && (bad.back() == '\n' || bad.back() == '\r')) bad.pop_back();
    if (!bad.empty() && g_skip.find("[" + bad + "]") == std::string::npos) {
      g_skip += "[" + bad + "]\n";
      spit("probe_hello.skip", g_skip, "w");
    }
  }
  g_log = std::fopen(path("probe_hello.log").c_str(), "a");
  say("==== probe_hello: start (build 01.05; log %s, ec=%d; state was '%s', skip list '%s')", g_log ? "open" : "NOT open",
      ec ? ec.value() : 0, st.empty() ? "none" : st.substr(0, st.find('\n')).c_str(), g_skip.c_str());

  step("info", [] {
#if defined(__ORBIS__)
    say("macro __ORBIS__ = yes");
#else
    say("macro __ORBIS__ = no");
#endif
#if defined(__FreeBSD__)
    say("macro __FreeBSD__ = %d", (int)__FreeBSD__);
#endif
    say("__cplusplus = %ld, _LIBCPP_VERSION = %d", (long)__cplusplus, (int)_LIBCPP_VERSION);
    say("sceKernelIsNeoMode = %d", (int)sceKernelIsNeoMode());
  });

  step("exceptions", [] {
    try {
      throw std::runtime_error("exception ok");
    } catch (const std::exception& e) {
      say("exceptions: %s", e.what());
    }
  });

  step("threads", [] {
    std::atomic<int> sum{0};
    std::mutex mu;
    int guarded = 0;
    std::thread t([&] {
      tl_value = 11;
      for (int i = 0; i < 1000; ++i) {
        sum.fetch_add(1);
        std::lock_guard<std::mutex> g(mu);
        ++guarded;
      }
    });
    t.join();
    say("threads: sum=%d guarded=%d thread_local main=%d", sum.load(), guarded, tl_value);
  });

  step("filesystem", [] {
    std::string p = path("probe_hello.tmp");
    if (std::FILE* f = std::fopen(p.c_str(), "w")) {
      std::fputs("x", f);
      std::fclose(f);
    }
    std::error_code e2;
    auto sz = std::filesystem::file_size(p, e2);
    bool removed = std::filesystem::remove(p, e2);
    say("filesystem: size=%ju removed=%d ec=%d", (uintmax_t)sz, (int)removed, e2 ? e2.value() : 0);
  });

  step("random", [] {   // two draws from std::random_device (SW-MAC lesson: must differ between launches)
    std::random_device rd;
    unsigned a = rd(), b = rd();
    say("random_device: %08x %08x", a, b);
  });

  step("clocks", [] {
    using namespace std::chrono;
    say("CLOCK_MONOTONIC macro = %d (toolchain <time.h>, Linux numbering); FreeBSD/libkernel numbering: MONOTONIC = 4", (int)CLOCK_MONOTONIC);
    // 1. raw libkernel clock_gettime for every id 0..15 around a 20 ms sceKernelUsleep: which ids advance by ~20000 us?
    for (int id = 0; id <= 15; ++id) {
      timespec a{}, b{};
      int ra = __real_clock_gettime((clockid_t)id, &a);
      sceKernelUsleep(20000);
      int rb = __real_clock_gettime((clockid_t)id, &b);
      long long dus = ((long long)b.tv_sec - a.tv_sec) * 1000000LL + (b.tv_nsec - a.tv_nsec) / 1000;
      say("raw clock id %2d: ret %d/%d, delta %lld us (t=%lld.%09ld)", id, ra, rb, dus, (long long)b.tv_sec, (long)b.tv_nsec);
    }
    // 2. every sleep call measured with every clock (20 ms each)
    auto stamp = [](long long* o) {
      o[0] = duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
      o[1] = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
      timespec t{};
      __real_clock_gettime(4, &t);
      o[2] = (long long)t.tv_sec * 1000000LL + t.tv_nsec / 1000;
      __real_clock_gettime(11, &t);
      o[3] = (long long)t.tv_sec * 1000000LL + t.tv_nsec / 1000;
      timeval tv{};
      gettimeofday(&tv, nullptr);
      o[4] = (long long)tv.tv_sec * 1000000LL + tv.tv_usec;
      o[5] = (long long)sceKernelGetProcessTime();
      o[6] = (long long)sceKernelGetProcessTimeCounter();
      o[7] = (long long)sceKernelReadTsc();
    };
    say("sceKernelGetProcessTimeCounterFrequency %llu, sceKernelGetTscFrequency %llu",
        (unsigned long long)sceKernelGetProcessTimeCounterFrequency(), (unsigned long long)sceKernelGetTscFrequency());
    struct Sleeper { const char* name; void (*fn)(); };
    static const Sleeper sleepers[] = {
        {"sceKernelUsleep(20000)", [] { sceKernelUsleep(20000); }},
        {"usleep(20000)", [] { usleep(20000); }},
        {"nanosleep(20 ms)", [] { timespec ts{0, 20000000}; nanosleep(&ts, nullptr); }},
        {"sceKernelNanosleep(20 ms)", [] { OrbisKernelTimespec ts{0, 20000000}; sceKernelNanosleep(&ts, nullptr); }},
        {"this_thread::sleep_for(20 ms)", [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }},
        {"busy-wait 20 ms on sceKernelGetProcessTime", [] { uint64_t t0 = sceKernelGetProcessTime(); while (sceKernelGetProcessTime() - t0 < 20000) {} }},
    };
    for (const auto& sl : sleepers) {
      long long a[8], b[8];
      stamp(a);
      sl.fn();
      stamp(b);
      say("%s: steady(shim) %lld us, system %lld us, raw4 %lld us, raw11 %lld us, gettimeofday %lld us, ProcessTime %lld us, "
          "ProcessTimeCounter %lld ticks, Tsc %lld ticks",
          sl.name, b[0] - a[0], b[1] - a[1], b[2] - a[2], b[3] - a[3], b[4] - a[4], b[5] - a[5], b[6] - a[6], b[7] - a[7]);
    }
    // 3. resolution of the shimmed steady_clock: smallest nonzero step seen in 5 changes
    long long best = 1LL << 60;
    auto prev = steady_clock::now();
    for (int i = 0; i < 5;) {
      auto now = steady_clock::now();
      if (now != prev) {
        best = std::min<long long>(best, duration_cast<nanoseconds>(now - prev).count());
        prev = now;
        ++i;
      }
    }
    say("steady_clock (shim) resolution: smallest step %lld ns", best);
  });

  step("tls", [] {
    // thread_local initialisation: constant (7), array, zero, dynamic (42); main thread and a fresh thread
    unsigned long long fs0 = 0;
    asm volatile("movq %%fs:0, %0" : "=r"(fs0));
    say("main : tl_value=%d (init 7) tl_arr=%d,%d,%d,%d (init 1,2,3,4) tl_zero=%d tl_dyn.v=%d (init 42); &tl_value=%p fs:0=0x%llx offset=%lld",
        tl_value, tl_arr[0], tl_arr[1], tl_arr[2], tl_arr[3], tl_zero, tl_dyn.v, (void*)&tl_value, fs0,
        (long long)((unsigned long long)&tl_value - fs0));
    std::thread t([] {
      unsigned long long f = 0;
      asm volatile("movq %%fs:0, %0" : "=r"(f));
      say("thread: tl_value=%d tl_arr=%d,%d,%d,%d tl_zero=%d tl_dyn.v=%d; &tl_value=%p fs:0=0x%llx offset=%lld", tl_value,
          tl_arr[0], tl_arr[1], tl_arr[2], tl_arr[3], tl_zero, tl_dyn.v, (void*)&tl_value, f,
          (long long)((unsigned long long)&tl_value - f));
    });
    t.join();
    // the 32 bytes just below the thread pointer (variant II TLS block, where the initial image would sit)
    const unsigned char* tp = reinterpret_cast<const unsigned char*>(fs0);
    char hex[160];
    int k = 0;
    for (int i = -32; i < 0; ++i) k += std::snprintf(hex + k, sizeof hex - k, "%02x", tp[i]);
    say("main : 32 bytes below fs:0 = %s", hex);
  });

  step("cxx20", [] {
    Pt a{1, 2}, b{1, 3};
    say("C++20 <=>: %d", (int)(a < b));
  });

  step("sysinfo", [] {
    OrbisAppInfo ai{};
    int32_t r = sceKernelGetAppInfo(getpid(), &ai);
    say("appinfo: ret 0x%x AppType %d TitleId %.10s", (unsigned)r, (int)ai.AppType, ai.TitleId);
    say("cpu freq %d Hz, tsc freq %llu, hardware_concurrency %u, current cpu %d", (int)sceKernelGetCpuFrequency(),
        (unsigned long long)sceKernelGetTscFrequency(), std::thread::hardware_concurrency(), (int)sceKernelGetCurrentCpu());
    size_t flex = 0, dtotal = sceKernelGetDirectMemorySize(), dsz = 0;
    off_t dstart = 0;
    int32_t rf = sceKernelAvailableFlexibleMemorySize((size_t)&flex);
    using AvailFn = int32_t (*)(off_t, off_t, size_t, off_t*, size_t*);
    int32_t rd = reinterpret_cast<AvailFn>(sceKernelAvailableDirectMemorySize)(0, (off_t)dtotal, 0, &dstart, &dsz);
    say("mem: flexible available %llu MB (ret 0x%x), direct total %llu MB, largest free direct block %llu MB (ret 0x%x)",
        (unsigned long long)(flex >> 20), (unsigned)rf, (unsigned long long)(dtotal >> 20), (unsigned long long)(dsz >> 20),
        (unsigned)rd);
    // plain malloc capacity (touches every page): the emulator needs several hundred MB
    constexpr int kChunkMb = 32, kMaxChunks = 40;
    void* p[kMaxChunks];
    int n = 0;
    for (; n < kMaxChunks; ++n) {
      p[n] = std::malloc(size_t(kChunkMb) << 20);
      if (!p[n]) break;
      std::memset(p[n], 0x5a, size_t(kChunkMb) << 20);
    }
    say("memtest: malloc gave %d MB (test limit %d MB)", n * kChunkMb, kChunkMb * kMaxChunks);
    for (int i = 0; i < n; ++i) std::free(p[i]);
  });

  say("probe_hello: done, ending through sceSystemServiceLoadExec(\"exit\") (returning from main trapped with SIGSYS in the sdl probe)");
  spit("probe_hello.state", "done\n", "w");
  if (g_log) std::fclose(g_log);
  sceSystemServiceLoadExec("exit", nullptr);
  for (;;) sceKernelSleep(1);
}
