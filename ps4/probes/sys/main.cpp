// ps4/probes/sys: PS4-2i part A (docs/v31/w1_PS42I.md; plan bomberman-lt2/docs/release/V31_PS4_PLAN.md PS4-2 items 3-7,
// 9 and 10; PLAN §8.1 ruling 134). The console probe WITHOUT any executable-memory item: this program never maps,
// allocates or re-protects memory as executable (the one direct-memory mapping below is CPU read/write + GPU
// read/write, checked at compile time to carry no execute bit).
//
// Steps (crash-safe as probe_hello: each step logs "begin" and records itself in probe_sys.state before it runs; a step
// that was still running when the previous launch died is skipped from then on; delete probe_sys.skip to retry):
//   info      build, app info, Neo mode, CPU/TSC frequency, hardware_concurrency, sysconf with the toolchain's (Linux)
//             and the FreeBSD numbers, page size, hw.ncpu
//   affinity  the thread's affinity mask (scePthreadGetaffinity), then per core 0..7 (own sub-steps): pin, where the
//             thread runs, the clock with a dependent-add chain; inheritance of the mask by a new thread; setting the
//             mask of another thread
//   clocks    clock_getres and the smallest step of steady_clock (shimmed), raw ids 0/4/11/12, ProcessTime and TSC;
//             the cost of one call of each
//   sleep     sceKernelUsleep, usleep, nanosleep, sceKernelNanosleep, sleep_for, select(no fds), poll(no fds) for
//             0 / 100 us / 500 us / 1 / 2 / 5 / 10 ms, 30 calls each: actual min/p50/p90/max
//   runtime   call_once, condition_variable wait_for, timed_mutex, thread_local destructors, exception_ptr across
//             threads, std::async, aligned new, posix_memalign, a 16 MiB-stack thread, setenv, localtime/strftime,
//             directory_iterator
//   rt-once   pthread_once from 8 threads, in a guarded box (the header's pthread_once_t is a 4-byte int, libkernel's
//             FreeBSD one a 16-byte struct: how many bytes it really writes)
//   file      write + rename over an existing file under /data (and remove-then-rename), fsync, 1 MB write time
//   wcmem     8 MB write bandwidth to write-combined (WC_GARLIC) direct memory: memset, 32-bit stores, memcpy, SSE2
//             streaming stores; the same on write-back direct memory and on malloc memory; one 1 MB read of WC
//   net-*     sceNetInit/sceNetCtl info; UDP bind, nonblocking (fcntl O_NONBLOCK, MSG_DONTWAIT with the header's and
//             the FreeBSD value, SOCK_NONBLOCK both values), SO_REUSEADDR/PORT; broadcast to 255.255.255.255 and the
//             subnet (own loopback + the Mac's ack); multicast with the header's and the FreeBSD option numbers; UDP and
//             TCP round trips with the Mac (ps4/tools/probe_echo.py); poll/select with a socket; getaddrinfo numeric,
//             localhost and an optional DNS name (probe_net.cfg)
//   entropy   std::random_device (compared with every earlier launch in /data/octoblast_test/entropy_seen.txt),
//             /dev/urandom, sysctl kern.arandom; then getentropy and getrandom in their own steps, LAST (the toolchain's
//             musl may issue Linux syscall numbers there: a trap only costs that step)
// Log: /data/octoblast_test/probe_sys.log and klog. One say() costs ~7-10 ms on the console (PS4-1e), so no timed
// loop logs: results are collected first and printed afterwards. The app closes itself (LoadExec "exit").
// Config (optional): /data/octoblast_test/probe_net.cfg, KEY=VALUE lines: mac=<IPv4 of the Mac running
// probe_echo.py> (default 192.0.2.83), port=<TCP echo port, UDP = port+1, console's own = port+2> (default 27650),
// dns=<a host name to resolve> (default none: only localhost is resolved by name).
//
// Host build (desk check of the net steps against probe_echo.py on 127.0.0.1):
//   probe_sys --root DIR --mac 127.0.0.1 --loopback-only   (no broadcast or multicast datagram leaves the machine)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#if defined(__ORBIS__)
#include <orbis/NetCtl.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(__x86_64__)
#include <emmintrin.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <new>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#if defined(__ORBIS__)
// the toolchain header declares these as `void f()`: own prototypes under the real symbol names
extern "C" int ps_setaff(OrbisPthread thread, uint64_t mask) __asm__("scePthreadSetaffinity");
extern "C" int ps_getaff(OrbisPthread thread, uint64_t* mask) __asm__("scePthreadGetaffinity");
extern "C" int sceNetInit();
extern "C" int __real_clock_gettime(clockid_t, struct timespec*);   // libkernel's own (ps4/src/clock_shim.c)
extern "C" int __real_clock_getres(clockid_t, struct timespec*);
extern "C" ssize_t getrandom(void* buf, size_t len, unsigned flags);
extern "C" int getentropy(void* buf, size_t len);
// libkernel's FreeBSD sysctl (the toolchain ships no <sys/sysctl.h>)
extern "C" int sysctlbyname(const char* name, void* oldp, size_t* oldlenp, const void* newp, size_t newlen);
extern "C" int sysctl(const int* name, unsigned namelen, void* oldp, size_t* oldlenp, const void* newp, size_t newlen);
#define PROBE_BUILD "01.06 (PS4-2i)"
#else
#define PROBE_BUILD "01.06 (PS4-2i, host)"
#endif

namespace {

std::string g_dir = "/data/octoblast_test";
std::FILE* g_log = nullptr;

void say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char* fmt, ...) {
  char buf[1400];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
#if defined(__ORBIS__)
  sceKernelDebugOutText(0, buf);
  sceKernelDebugOutText(0, "\n");
#else
  std::fprintf(stdout, "%s\n", buf);
#endif
  if (g_log) {
    std::fputs(buf, g_log);
    std::fputc('\n', g_log);
    std::fflush(g_log);
  }
}

// ── time: the TSC on the PS4 (proven in PS4-1e: sceKernelReadTsc / sceKernelGetTscFrequency), steady_clock elsewhere ──
#if defined(__ORBIS__)
uint64_t g_tsc_hz = 1593994522ull;
uint64_t now_ns() {
  const unsigned __int128 t = (unsigned __int128)sceKernelReadTsc() * 1000000000u;
  return (uint64_t)(t / g_tsc_hz);
}
#else
uint64_t now_ns() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
#endif
double now_us() { return double(now_ns()) / 1000.0; }

std::string path(const std::string& leaf) { return g_dir + "/" + leaf; }
std::string slurp(const std::string& p) {
  std::string r;
  if (std::FILE* f = std::fopen(p.c_str(), "rb")) {
    char b[4096];
    size_t n;
    while ((n = std::fread(b, 1, sizeof b, f)) > 0) r.append(b, n);
    std::fclose(f);
  }
  return r;
}
void spit(const std::string& p, const std::string& v, const char* mode) {
  if (std::FILE* f = std::fopen(p.c_str(), mode)) {
    std::fputs(v.c_str(), f);
    std::fflush(f);
    std::fclose(f);
  }
}
std::string trim(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
  size_t a = 0;
  while (a < s.size() && s[a] == ' ') ++a;
  return s.substr(a);
}
std::string hexs(const uint8_t* d, size_t n) {
  std::string s;
  char b[3];
  for (size_t i = 0; i < n; ++i) {
    std::snprintf(b, sizeof b, "%02x", d[i]);
    s += b;
  }
  return s;
}

std::string g_skip;
int g_steps = 0, g_skipped = 0;
// watchdog: a step that runs longer than 120 s is reported and the app leaves by itself; the state file still names
// that step, so the next launch skips it (the walk always ends without the owner)
std::atomic<uint64_t> g_step_t0{0};
std::atomic<const char*> g_step_name{""};
void* watchdog_main(void*);
void sleep_us(unsigned us);
template <class F>
void step(const char* name, F fn) {
  ++g_steps;
  if (g_skip.find(std::string("[") + name + "]") != std::string::npos) {
    ++g_skipped;
    say("step %s: SKIPPED (it crashed the previous launch)", name);
    return;
  }
  spit(path("probe_sys.state"), std::string("running ") + name + "\n", "w");
  say("step %s: begin", name);
  g_step_name = name;
  g_step_t0 = now_ns();
  fn();
  g_step_t0 = 0;
  say("step %s: ok", name);
  spit(path("probe_sys.state"), "idle\n", "w");
}
void* watchdog_main(void*) {
  for (;;) {
    sleep_us(2000000);
    const uint64_t t0 = g_step_t0.load();
    if (t0 && now_ns() - t0 > 120ull * 1000000000ull) {
      say("[wd] STUCK: step %s has run for more than 120 s: leaving (the next launch skips it)", g_step_name.load());
#if defined(__ORBIS__)
      sceSystemServiceLoadExec("exit", nullptr);
      for (;;) sceKernelSleep(1);
#else
      std::_Exit(3);
#endif
    }
  }
  return nullptr;
}

struct Dist {
  std::vector<double> v;
  void add(double x) { v.push_back(x); }
  double pct(double p) const {
    if (v.empty()) return 0;
    std::vector<double> s = v;
    std::sort(s.begin(), s.end());
    return s[std::min(s.size() - 1, size_t(p * double(s.size() - 1) + 0.5))];
  }
  double mn() const { return v.empty() ? 0 : *std::min_element(v.begin(), v.end()); }
  double mx() const { return v.empty() ? 0 : *std::max_element(v.begin(), v.end()); }
  double mean() const {
    double s = 0;
    for (double x : v) s += x;
    return v.empty() ? 0 : s / double(v.size());
  }
  std::string text(const char* unit) const {
    char b[200];
    std::snprintf(b, sizeof b, "n %zu min %.1f p50 %.1f p90 %.1f max %.1f mean %.1f %s", v.size(), mn(), pct(0.5), pct(0.9), mx(),
                  mean(), unit);
    return b;
  }
};

// dependent-add chain: 16 dependent adds per iteration = 16 core cycles (1-cycle add latency)
double add_chain_mhz(uint64_t iters) {
  uint64_t x = 0, n = iters;
  const uint64_t t0 = now_ns();
#if defined(__x86_64__)
  asm volatile("1:\n\t"
               "add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\t"
               "add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\t"
               "add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\t"
               "add $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\tadd $1, %0\n\t"
               "dec %1\n\tjnz 1b\n\t"
               : "+r"(x), "+r"(n) : : "cc");
#elif defined(__aarch64__)
  asm volatile("1:\n\t"
               "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
               "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
               "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
               "add %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\tadd %0, %0, #1\n\t"
               "subs %1, %1, #1\n\tb.ne 1b\n\t"
               : "+r"(x), "+r"(n) : : "cc");
#endif
  const uint64_t dt = now_ns() - t0;
  (void)x;
  return dt ? double(iters * 16) * 1000.0 / double(dt) : 0.0;
}

int cur_cpu() {
#if defined(__ORBIS__)
  return sceKernelGetCurrentCpu();
#else
  return -1;
#endif
}
void sleep_us(unsigned us) {
#if defined(__ORBIS__)
  sceKernelUsleep(us);
#else
  usleep(us);
#endif
}

// ── network configuration ──
std::string g_mac = "192.0.2.83";
int g_port = 27650;
std::string g_dns;
std::string g_own_ip, g_netmask;
bool g_loopback_only = false;   // host desk test: no broadcast/multicast datagram leaves this machine

void read_net_cfg() {
  std::string s = slurp(path("probe_net.cfg"));
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find('\n', p);
    if (e == std::string::npos) e = s.size();
    std::string line = trim(s.substr(p, e - p));
    p = e + 1;
    if (line.empty() || line[0] == '#') continue;
    size_t eq = line.find('=');
    if (eq == std::string::npos) continue;
    std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
    if (k == "mac") g_mac = v;
    else if (k == "port") g_port = std::atoi(v.c_str());
    else if (k == "dns") g_dns = v;
  }
}

sockaddr_in sa_of(const std::string& ip, int port) {
  sockaddr_in a{};
#if defined(__ORBIS__) || defined(__APPLE__)
  a.sin_len = sizeof a;
#endif
  a.sin_family = AF_INET;
  a.sin_port = htons(uint16_t(port));
  inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
  return a;
}
std::string ip_of(const sockaddr_in& a) {
  char b[64];
  inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
  return std::string(b) + ":" + std::to_string(ntohs(a.sin_port));
}
// FreeBSD (= libkernel) numbers next to the toolchain header's; on the host (macOS) the header already is BSD
constexpr int kBsdMsgDontwait = 0x80;
[[maybe_unused]] constexpr int kBsdIpMulticastIf = 9, kBsdIpMulticastTtl = 10, kBsdIpMulticastLoop = 11, kBsdIpAddMembership = 12,
              kBsdIpDropMembership = 13;
[[maybe_unused]] constexpr int kBsdSockNonblock = 0x20000000;

int udp_socket(int port, std::string& note) {
  int s = socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) {
    note = "socket errno " + std::to_string(errno);
    return -1;
  }
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a = sa_of(g_loopback_only ? "127.0.0.1" : "0.0.0.0", port);
  if (bind(s, (sockaddr*)&a, sizeof a) != 0) {
    note = "bind :" + std::to_string(port) + " errno " + std::to_string(errno);
    close(s);
    return -1;
  }
  int fl = fcntl(s, F_GETFL, 0);
  fcntl(s, F_SETFL, fl | O_NONBLOCK);
  return s;
}
// wait up to ms for one datagram; returns its length or -1
int recv_wait(int s, char* buf, int cap, int ms, sockaddr_in* from) {
  const uint64_t end = now_ns() + uint64_t(ms) * 1000000ull;
  for (;;) {
    socklen_t fl = sizeof *from;
    int n = (int)recvfrom(s, buf, size_t(cap), 0, (sockaddr*)from, &fl);
    if (n >= 0) return n;
    if (now_ns() >= end) return -1;
    pollfd pf{s, POLLIN, 0};
    poll(&pf, 1, 5);
  }
}

// ── runtime helpers ──
std::atomic<int> g_once_calls{0};
// pthread_once_t is a 4-byte int in the toolchain's musl header; libkernel's FreeBSD pthread_once (which the link
// resolves, -lkernel comes first) uses a 16-byte struct {int state; pthread_mutex_t mutex;}. The object therefore sits
// in a box: bytes 4..31 zero (= FreeBSD's PTHREAD_ONCE_INIT, NULL mutex), bytes 32..63 a 0xA5 guard. After the test
// the box shows how many bytes pthread_once really used and whether it wrote past 32.
alignas(64) unsigned char g_oncebox[64];
static_assert(sizeof(pthread_once_t) <= 32, "the once object must fit the box's zero part");
void once_fn() { g_once_calls.fetch_add(1); }
std::atomic<int> g_tl_dtors{0};
struct TlDtor {
  int v = 5;
  ~TlDtor() { g_tl_dtors.fetch_add(1); }
};
thread_local TlDtor tl_dtor;

// run fn on a helper thread for at most cap_ms and return what it wrote into its string; "HUNG (> N ms)" when it did
// not finish (the thread is then detached; it only touches its own shared string, never the caller's stack)
std::string bounded(int cap_ms, std::function<void(std::string&)> fn) {
  struct St {
    std::atomic<bool> done{false};
    std::string out;
  };
  auto st = std::make_shared<St>();
  std::thread t([fn, st] {
    fn(st->out);
    st->done.store(true);
  });
  const uint64_t end = now_ns() + uint64_t(cap_ms) * 1000000ull;
  while (!st->done.load() && now_ns() < end) sleep_us(2000);
  if (st->done.load()) {
    t.join();
    return st->out;
  }
  t.detach();
  return "HUNG (> " + std::to_string(cap_ms) + " ms)";
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--root" && i + 1 < argc) g_dir = argv[++i];
    else if (a == "--mac" && i + 1 < argc) g_mac = argv[++i];
    else if (a == "--loopback-only") g_loopback_only = true;
  }
  setvbuf(stdout, nullptr, _IONBF, 0);
  std::error_code ec;
  std::filesystem::create_directories(g_dir, ec);
#if defined(__ORBIS__)
  if (uint64_t f = sceKernelGetTscFrequency()) g_tsc_hz = f;
#endif
  std::string st = slurp(path("probe_sys.state"));
  g_skip = slurp(path("probe_sys.skip"));
  if (st.rfind("running ", 0) == 0) {
    std::string bad = trim(st.substr(8));
    if (!bad.empty() && g_skip.find("[" + bad + "]") == std::string::npos) {
      g_skip += "[" + bad + "]\n";
      spit(path("probe_sys.skip"), g_skip, "w");
    }
  }
  g_log = std::fopen(path("probe_sys.log").c_str(), "a");
  read_net_cfg();
  {
    pthread_t wd;
    if (pthread_create(&wd, nullptr, watchdog_main, nullptr) == 0) pthread_detach(wd);
  }
  say("==== probe_sys: start (build %s; log %s; state was '%s'; skip list '%s'; mac %s port %d dns '%s')", PROBE_BUILD,
      g_log ? "open" : "NOT open", st.empty() ? "none" : trim(st).c_str(), trim(g_skip).c_str(), g_mac.c_str(), g_port,
      g_dns.c_str());

  // ───────────────────────────── 3. CPU ─────────────────────────────
  step("info", [] {
#if defined(__ORBIS__)
    OrbisAppInfo ai{};
    int32_t r = sceKernelGetAppInfo(getpid(), &ai);
    say("appinfo: ret 0x%x AppType %d TitleId %.10s", (unsigned)r, (int)ai.AppType, ai.TitleId);
    say("sceKernelIsNeoMode %d, sceKernelGetCpuFrequency %d Hz, TSC %llu Hz, current cpu %d", (int)sceKernelIsNeoMode(),
        (int)sceKernelGetCpuFrequency(), (unsigned long long)g_tsc_hz, cur_cpu());
    // the toolchain's <unistd.h> has the Linux _SC_ numbers; libkernel's sysconf is FreeBSD's (PS4-1: hardware_concurrency
    // printed 200112): both sets
    say("sysconf toolchain numbers: _SC_NPROCESSORS_CONF(%d) = %ld, _SC_NPROCESSORS_ONLN(%d) = %ld, _SC_PAGESIZE(%d) = %ld",
        (int)_SC_NPROCESSORS_CONF, sysconf(_SC_NPROCESSORS_CONF), (int)_SC_NPROCESSORS_ONLN, sysconf(_SC_NPROCESSORS_ONLN),
        (int)_SC_PAGESIZE, sysconf(_SC_PAGESIZE));
    say("sysconf FreeBSD numbers: NPROCESSORS_CONF(57) = %ld, NPROCESSORS_ONLN(58) = %ld, PAGESIZE(47) = %ld, "
        "getpagesize() = %d", sysconf(57), sysconf(58), sysconf(47), getpagesize());
    int ncpu = -1;
    size_t len = sizeof ncpu;
    int rs = sysctlbyname("hw.ncpu", &ncpu, &len, nullptr, 0);
    say("sysctlbyname hw.ncpu -> %d (errno %d) value %d", rs, rs ? errno : 0, ncpu);
#else
    say("host: current cpu n/a");
#endif
    say("std::thread::hardware_concurrency() = %u", std::thread::hardware_concurrency());
  });

  uint64_t mask0 = 0;
  step("affinity", [&] {
#if defined(__ORBIS__)
    int rg = ps_getaff(scePthreadSelf(), &mask0);
    say("scePthreadGetaffinity(self) -> 0x%x mask 0x%llx; scePthreadSelf %p pthread_self %p; on cpu %d", (unsigned)rg,
        (unsigned long long)mask0, (void*)scePthreadSelf(), (void*)pthread_self(), cur_cpu());
#else
    say("host: no affinity API used");
#endif
  });
  // per core: pin, where it runs, the clock (each core its own crash-safe step)
  for (int c = 0; c < 8; ++c) {
    char nm[32];
    std::snprintf(nm, sizeof nm, "aff-core%d", c);
    step(nm, [&, c] {
#if defined(__ORBIS__)
      // only cores of the process's own mask: pinning to a core it may not use could park the thread for good
      const uint64_t allowed = mask0 ? mask0 : 0x3Full;
      if (!(allowed & (1ull << c))) {
        say("core %d: not in the affinity mask 0x%llx: not tried", c, (unsigned long long)allowed);
        return;
      }
      int rs = ps_setaff(scePthreadSelf(), 1ull << c);
      sleep_us(500);
      uint64_t got = 0;
      int rg = ps_getaff(scePthreadSelf(), &got);
      int cpu1 = cur_cpu();
      double mhz[3];
      for (double& m : mhz) m = add_chain_mhz(2000000);
      int cpu2 = cur_cpu();
      say("core %d: set rc 0x%x, get rc 0x%x mask 0x%llx, on cpu %d before / %d after; add-chain clock %.0f %.0f %.0f MHz", c,
          (unsigned)rs, (unsigned)rg, (unsigned long long)got, cpu1, cpu2, mhz[0], mhz[1], mhz[2]);
      if (mask0) ps_setaff(scePthreadSelf(), mask0);   // back to the whole mask between cores
#else
      (void)c;
      if (c == 0) say("host: add-chain clock %.0f MHz (no pinning)", add_chain_mhz(2000000));
#endif
    });
  }
  step("aff-inherit", [&] {
#if defined(__ORBIS__)
    // a new thread created while the creator is pinned: does it inherit the mask? (the soft-2D workers are created so)
    // two cores of the process's own mask (never a core it may not use)
    const uint64_t allowed = mask0 ? mask0 : 0x3Full;
    std::vector<int> cs;
    for (int c = 1; c < 8; ++c)
      if (allowed & (1ull << c)) cs.push_back(c);
    if (allowed & 1ull) cs.push_back(0);
    const int ca = cs.size() > 0 ? cs[0] : 0, cb = cs.size() > 1 ? cs[1] : ca;
    int rs = ps_setaff(scePthreadSelf(), 1ull << ca);
    sleep_us(500);
    uint64_t tm = 0;
    int tcpu = -1, trg = -1;
    std::thread t([&] {
      sleep_us(500);
      trg = ps_getaff(scePthreadSelf(), &tm);
      tcpu = cur_cpu();
    });
    t.join();
    say("inheritance: creator pinned to core %d (rc 0x%x): new thread's mask 0x%llx (rc 0x%x), runs on cpu %d", ca, (unsigned)rs,
        (unsigned long long)tm, (unsigned)trg, tcpu);
    if (mask0) ps_setaff(scePthreadSelf(), mask0);
    // set another thread's mask from outside
    std::atomic<bool> go{false};
    std::atomic<int> where{-1};
    std::atomic<pthread_t> other{pthread_t()};
    std::thread t2([&] {
      other = pthread_self();
      while (!go.load()) sleep_us(200);
      sleep_us(1000);
      where = cur_cpu();
    });
    while (!other.load()) sleep_us(100);
    int ro = ps_setaff((OrbisPthread)other.load(), 1ull << cb);
    go = true;
    t2.join();
    say("set from outside: scePthreadSetaffinity(other, core %d) rc 0x%x, the other thread then ran on cpu %d", cb, (unsigned)ro,
        where.load());
    if (mask0) ps_setaff(scePthreadSelf(), mask0);
    sleep_us(500);
    uint64_t back = 0;
    ps_getaff(scePthreadSelf(), &back);
    say("restored mask 0x%llx (now 0x%llx, cpu %d)", (unsigned long long)mask0, (unsigned long long)back, cur_cpu());
#endif
  });

  // ───────────────────────────── 4. clocks, sleeps ─────────────────────────────
  step("clocks", [] {
    using namespace std::chrono;
    timespec r{};
    int rr = clock_getres(CLOCK_MONOTONIC, &r);
    say("clock_getres(CLOCK_MONOTONIC = %d, shimmed) -> %d: %ld ns", (int)CLOCK_MONOTONIC, rr, (long)r.tv_nsec);
#if defined(__ORBIS__)
    for (int id : {0, 4, 11, 12}) {
      timespec q{};
      int x = __real_clock_getres((clockid_t)id, &q);
      say("raw clock_getres(id %d) -> %d: %ld ns", id, x, (long)q.tv_nsec);
    }
#endif
    // smallest step and cost per call, collected first, printed after
    auto smallest = [](const std::function<uint64_t()>& f) {
      uint64_t best = ~0ull, prev = f();
      for (int i = 0; i < 6;) {
        uint64_t n = f();
        if (n != prev) {
          best = std::min(best, n - prev);
          prev = n;
          ++i;
        }
      }
      return best;
    };
    auto cost = [](const std::function<void()>& f) {
      const uint64_t t0 = now_ns();
      for (int i = 0; i < 20000; ++i) f();
      return double(now_ns() - t0) / 20000.0;
    };
    uint64_t s_steady = smallest([] { return (uint64_t)duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count(); });
    double c_steady = cost([] { (void)steady_clock::now(); });
#if defined(__ORBIS__)
    uint64_t s_pt = smallest([] { return (uint64_t)sceKernelGetProcessTime(); });
    uint64_t s_tsc = smallest([] { return (uint64_t)sceKernelReadTsc(); });
    double c_pt = cost([] { (void)sceKernelGetProcessTime(); });
    double c_tsc = cost([] { (void)sceKernelReadTsc(); });
    double c_raw4 = cost([] {
      timespec q{};
      __real_clock_gettime((clockid_t)4, &q);
    });
    say("smallest step: steady_clock (shim) %llu ns, sceKernelGetProcessTime %llu us, TSC %llu ticks", (unsigned long long)s_steady,
        (unsigned long long)s_pt, (unsigned long long)s_tsc);
    say("cost per call: steady_clock %.0f ns, raw clock_gettime(4) %.0f ns, sceKernelGetProcessTime %.0f ns, sceKernelReadTsc %.0f ns",
        c_steady, c_raw4, c_pt, c_tsc);
#else
    say("smallest step: steady_clock %llu ns; cost per call %.0f ns", (unsigned long long)s_steady, c_steady);
#endif
  });

  step("sleep", [] {
    struct Prim {
      const char* name;
      std::function<void(unsigned)> fn;
    };
    std::vector<Prim> prims = {
#if defined(__ORBIS__)
        {"sceKernelUsleep", [](unsigned us) { sceKernelUsleep(us); }},
        {"sceKernelNanosleep", [](unsigned us) {
           OrbisKernelTimespec ts{0, long(us) * 1000};
           sceKernelNanosleep(&ts, nullptr);
         }},
#endif
        {"usleep", [](unsigned us) { usleep(us); }},
        {"nanosleep", [](unsigned us) {
           timespec ts{0, long(us) * 1000};
           nanosleep(&ts, nullptr);
         }},
        {"sleep_for", [](unsigned us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); }},
        {"select", [](unsigned us) {
           timeval tv{0, (suseconds_t)us};
           select(0, nullptr, nullptr, nullptr, &tv);
         }},
        {"poll", [](unsigned us) { poll(nullptr, 0, int(us / 1000)); }},
    };
    const unsigned req[] = {0, 100, 500, 1000, 2000, 5000, 10000};
    std::vector<std::string> out;
    for (const auto& p : prims) {
      for (unsigned r : req) {
        if (std::string(p.name) == "poll" && r % 1000) continue;   // poll takes whole ms
        Dist d;
        for (int i = 0; i < 30; ++i) {
          const uint64_t t0 = now_ns();
          p.fn(r);
          d.add(double(now_ns() - t0) / 1000.0);
        }
        char b[300];
        std::snprintf(b, sizeof b, "%-18s req %5u us: actual %s", p.name, r, d.text("us").c_str());
        out.push_back(b);
      }
    }
    for (const auto& l : out) say("%s", l.c_str());
  });

  // ───────────────────────────── 7. runtime ─────────────────────────────
  step("runtime", [] {
    {
      std::once_flag of;
      std::atomic<int> n{0};
      std::vector<std::thread> ts;
      for (int i = 0; i < 8; ++i) ts.emplace_back([&] { std::call_once(of, [&] { n.fetch_add(1); }); });
      for (auto& t : ts) t.join();
      say("std::call_once from 8 threads: %d (want 1)", n.load());
    }
    {
      std::string r = bounded(3000, [](std::string& o) {
        std::mutex m;
        std::condition_variable cv;
        std::unique_lock<std::mutex> l(m);
        const uint64_t t0 = now_ns();
        cv.wait_for(l, std::chrono::milliseconds(50));
        char b[64];
        std::snprintf(b, sizeof b, "returned after %.2f ms", double(now_ns() - t0) / 1e6);
        o = b;
      });
      say("condition_variable::wait_for(50 ms): %s", r.c_str());
    }
    {
      std::string r = bounded(3000, [](std::string& o) {
        auto tm = std::make_shared<std::timed_mutex>();
        tm->lock();
        bool got = true;
        double waited = -1;
        std::thread t([&] {
          const uint64_t t0 = now_ns();
          got = tm->try_lock_for(std::chrono::milliseconds(30));
          waited = double(now_ns() - t0) / 1e6;
        });
        t.join();
        tm->unlock();
        char b[96];
        std::snprintf(b, sizeof b, "got %d (want 0), waited %.2f ms", (int)got, waited);
        o = b;
      });
      say("timed_mutex::try_lock_for(30 ms) on a held mutex: %s", r.c_str());
    }
    {
      g_tl_dtors = 0;
      std::thread t([] { tl_dtor.v = 6; });
      t.join();
      say("thread_local with a destructor (__cxa_thread_atexit_impl shim): destructor ran %d time(s) (want 1)", g_tl_dtors.load());
    }
    {
      std::exception_ptr ep;
      std::thread t([&] {
        try {
          throw std::runtime_error("from a thread");
        } catch (...) {
          ep = std::current_exception();
        }
      });
      t.join();
      std::string what = "none";
      try {
        if (ep) std::rethrow_exception(ep);
      } catch (const std::exception& e) {
        what = e.what();
      }
      say("exception_ptr across threads: '%s'", what.c_str());
    }
    {
      auto f = std::async(std::launch::async, [] { return 41 + 1; });
      say("std::async: %d", f.get());
    }
    {
      struct alignas(64) A64 {
        char c[64];
      };
      struct alignas(4096) A4K {
        char c[4096];
      };
      A64* a = new A64;
      A4K* b = new A4K;
      void* pm = nullptr;
      int rp = posix_memalign(&pm, 65536, 1 << 20);
      void* al = ::aligned_alloc(4096, 1 << 16);
      say("aligned new 64: %p (%s), 4096: %p (%s); posix_memalign(64 KiB) rc %d %p (%s); aligned_alloc(4096) %p (%s)", (void*)a,
          ((uintptr_t)a % 64) ? "MISALIGNED" : "ok", (void*)b, ((uintptr_t)b % 4096) ? "MISALIGNED" : "ok", rp, pm,
          ((uintptr_t)pm % 65536) ? "MISALIGNED" : "ok", al, ((uintptr_t)al % 4096) ? "MISALIGNED" : "ok");
      delete a;
      delete b;
      std::free(pm);
      std::free(al);
    }
    {
      pthread_attr_t at;
      pthread_attr_init(&at);
      int rs = pthread_attr_setstacksize(&at, 16u << 20);
      pthread_t t;
      static std::atomic<int> deep{0};
      int rc = pthread_create(
          &t, &at,
          [](void*) -> void* {
            volatile char big[8 << 20];   // 8 MiB of the 16 MiB stack
            for (size_t i = 0; i < sizeof big; i += 4096) big[i] = char(i);
            deep = big[4096] + 1;
            return nullptr;
          },
          nullptr);
      if (rc == 0) pthread_join(t, nullptr);
      pthread_attr_destroy(&at);
      say("16 MiB-stack thread: setstacksize rc %d, create rc %d, touched 8 MiB of stack: %s", rs, rc, deep.load() ? "ok" : "no");
    }
    {
      int rs = setenv("BLT2_PROBE_ENV", "on", 1);
      const char* g = getenv("BLT2_PROBE_ENV");
      const std::string got = g ? g : "(null)";   // copied: unsetenv may free the storage
      unsetenv("BLT2_PROBE_ENV");
      say("setenv/getenv/unsetenv: rc %d, read '%s' (want 'on'), after unset %s", rs, got.c_str(),
          getenv("BLT2_PROBE_ENV") ? "still set" : "gone");
    }
    {
      std::time_t t = std::time(nullptr);
      char b1[64], b2[64];
      std::strftime(b1, sizeof b1, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
      std::strftime(b2, sizeof b2, "%Y-%m-%d %H:%M:%S", std::gmtime(&t));
      auto sys = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
      say("time(): %lld local '%s' utc '%s'; system_clock - time() = %lld s", (long long)t, b1, b2, (long long)(sys - t));
    }
    {
      int n = 0;
      std::error_code e;
      for (const auto& de : std::filesystem::directory_iterator(g_dir, e)) {
        (void)de;
        ++n;
      }
      say("directory_iterator(%s): %d entries, ec %d", g_dir.c_str(), n, e ? e.value() : 0);
    }
  });

  // pthread_once in its own step: the header/libkernel size mismatch could crash it
  step("rt-once", [] {
    {
      std::memset(g_oncebox, 0, 32);
      std::memset(g_oncebox + 32, 0xA5, 32);   // box bytes 32..63: the guard
      const pthread_once_t init_once = PTHREAD_ONCE_INIT;
      std::memcpy(g_oncebox, &init_once, sizeof init_once);
      pthread_once_t* once = reinterpret_cast<pthread_once_t*>(g_oncebox);
      std::vector<std::thread> ts;
      for (int i = 0; i < 8; ++i) ts.emplace_back([once] { pthread_once(once, once_fn); });
      for (auto& t : ts) t.join();
      const unsigned char* b = g_oncebox;
      int used = 0, guard_hit = 0;
      for (int i = int(sizeof(pthread_once_t)); i < 32; ++i)
        if (b[i]) used = i + 1;
      for (int i = 32; i < 64; ++i)
        if (b[i] != 0xA5) ++guard_hit;
      say("pthread_once from 8 threads: init ran %d time(s) (want 1); sizeof(pthread_once_t) %zu; bytes written beyond it: up "
          "to offset %d (0 = none); guard bytes 32..63 changed: %d; box 0..31 = %s", g_once_calls.load(), sizeof(pthread_once_t),
          used, guard_hit, hexs(b, 32).c_str());
    }
  });

  // ───────────────────────────── 9. file write + rename ─────────────────────────────
  step("file", [] {
    const std::string a = path("probe_sys_file.dat"), tmp = a + ".tmp";
    spit(a, "old content\n", "w");
    spit(tmp, "new content\n", "w");
    errno = 0;
    int r = std::rename(tmp.c_str(), a.c_str());
    int e = errno;
    say("rename(.tmp onto an EXISTING file) -> %d errno %d; file now '%s'; .tmp %s", r, e, trim(slurp(a)).c_str(),
        slurp(tmp).empty() ? "gone" : "still there");
    spit(tmp, "third content\n", "w");
    int rm = std::remove(a.c_str());
    int r2 = std::rename(tmp.c_str(), a.c_str());
    say("remove + rename -> %d / %d; file now '%s'", rm, r2, trim(slurp(a)).c_str());
    // fsync and 1 MB write time (saves, settings)
    std::vector<char> mb(1 << 20, 'x');
    int fd = open(tmp.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    const uint64_t t0 = now_ns();
    ssize_t w = fd >= 0 ? write(fd, mb.data(), mb.size()) : -1;
    const uint64_t t1 = now_ns();
    int fs = fd >= 0 ? fsync(fd) : -1;
    const uint64_t t2 = now_ns();
    if (fd >= 0) close(fd);
    say("1 MB write %zd bytes in %.2f ms, fsync rc %d in %.2f ms", w, double(t1 - t0) / 1e6, fs, double(t2 - t1) / 1e6);
    std::remove(tmp.c_str());
    std::remove(a.c_str());
  });

  // ───────────────────────────── 10. write-combined memory bandwidth ─────────────────────────────
  step("wcmem", [] {
    constexpr size_t kFrame = 1920 * 1080 * 4;   // one 1080p ARGB frame: 8,294,400 bytes
    constexpr size_t kMap = 8u << 20;            // 8 MiB mapping
    auto bench = [&](uint8_t* dst, const char* what, bool read_once) {
      std::vector<std::string> out;
      std::vector<uint8_t> src(kFrame, 0x5a);
      auto rate = [&](const char* how, const std::function<void()>& f) {
        f();   // warm (page tables)
        Dist d;
        for (int i = 0; i < 8; ++i) {
          const uint64_t t0 = now_ns();
          f();
          d.add(double(now_ns() - t0) / 1e6);
        }
        char b[240];
        std::snprintf(b, sizeof b, "%s %-22s: %.2f ms per 1080p frame (p50), %.0f MB/s; %s", what, how, d.pct(0.5),
                      double(kFrame) / 1e6 / (d.pct(0.5) / 1000.0), d.text("ms").c_str());
        out.push_back(b);
      };
      rate("memset", [&] { std::memset(dst, 0x11, kFrame); });
      rate("32-bit stores", [&] {
        volatile uint32_t* p = (volatile uint32_t*)dst;
        for (size_t i = 0; i < kFrame / 4; ++i) p[i] = uint32_t(i);
      });
      rate("memcpy from WB", [&] { std::memcpy(dst, src.data(), kFrame); });
#if defined(__x86_64__)
      rate("SSE2 stream stores", [&] {
        const __m128i v = _mm_set1_epi32(0x22334455);
        __m128i* p = (__m128i*)dst;
        for (size_t i = 0; i < kFrame / 16; ++i) _mm_stream_si128(p + i, v);
        _mm_sfence();
      });
#endif
      if (read_once) {
        const uint64_t t0 = now_ns();
        volatile uint64_t s = 0;
        const volatile uint64_t* q = (const volatile uint64_t*)dst;
        for (size_t i = 0; i < (1u << 20) / 8; ++i) s = s + q[i];
        char b[160];
        std::snprintf(b, sizeof b, "%s read 1 MB once: %.2f ms (never read WC in a present path)", what, double(now_ns() - t0) / 1e6);
        out.push_back(b);
      }
      for (const auto& l : out) say("%s", l.c_str());
    };
#if defined(__ORBIS__)
    // CPU read/write + GPU read/write; never ORBIS_KERNEL_PROT_CPU_EXEC (ruling 134: no executable memory here)
    constexpr int kProt = ORBIS_KERNEL_PROT_CPU_RW | ORBIS_KERNEL_PROT_GPU_RW;
    static_assert((kProt & ORBIS_KERNEL_PROT_CPU_EXEC) == 0, "no execute permission in this probe");
    for (int type : {ORBIS_KERNEL_WC_GARLIC, ORBIS_KERNEL_WB_ONION}) {
      const char* tn = type == ORBIS_KERNEL_WC_GARLIC ? "WC_GARLIC" : "WB_ONION";
      off_t phys = 0;
      int ra = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), kMap, 2u << 20, type, &phys);
      void* addr = nullptr;
      int rm = ra == 0 ? sceKernelMapDirectMemory(&addr, kMap, kProt, 0, phys, 2u << 20) : -1;
      say("%s: sceKernelAllocateDirectMemory(8 MiB) -> 0x%x phys 0x%llx; sceKernelMapDirectMemory(prot 0x%x) -> 0x%x at %p", tn,
          (unsigned)ra, (unsigned long long)phys, kProt, (unsigned)rm, addr);
      if (ra == 0 && rm == 0 && addr) bench((uint8_t*)addr, tn, type == ORBIS_KERNEL_WC_GARLIC);
      if (rm == 0 && addr) say("%s: munmap -> 0x%x", tn, (unsigned)sceKernelMunmap(addr, kMap));
      if (ra == 0) say("%s: release -> 0x%x", tn, (unsigned)sceKernelReleaseDirectMemory(phys, kMap));
    }
#endif
    std::vector<uint8_t> heap(kMap);
    bench(heap.data(), "malloc", false);
  });

  // ───────────────────────────── 5. network ─────────────────────────────
  step("net-init", [] {
#if defined(__ORBIS__)
    int rn = sceNetInit();
    int rc = sceNetCtlInit();
    OrbisNetCtlInfo ip{}, nm{}, gw{}, dns{};
    int r1 = sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_IP_ADDRESS, &ip);
    int r2 = sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_NETMASK, &nm);
    int r3 = sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_DEFAULT_ROUTE, &gw);
    int r4 = sceNetCtlGetInfo(ORBIS_NET_CTL_INFO_PRIMARY_DNS, &dns);
    if (r1 == 0) g_own_ip = ip.ip_address;
    if (r2 == 0) g_netmask = nm.netmask;
    say("sceNetInit -> 0x%x, sceNetCtlInit -> 0x%x; ip '%s' (0x%x) netmask '%s' (0x%x) gateway '%s' (0x%x) dns '%s' (0x%x)",
        (unsigned)rn, (unsigned)rc, r1 == 0 ? ip.ip_address : "-", (unsigned)r1, r2 == 0 ? nm.netmask : "-", (unsigned)r2,
        r3 == 0 ? gw.default_route : "-", (unsigned)r3, r4 == 0 ? dns.primary_dns : "-", (unsigned)r4);
#endif
    // the own address as the kernel sees it: a connected UDP socket towards the Mac
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in m = sa_of(g_mac, g_port + 1);
    int rcon = s >= 0 ? connect(s, (sockaddr*)&m, sizeof m) : -1;
    sockaddr_in me{};
    socklen_t ml = sizeof me;
    int rg = s >= 0 ? getsockname(s, (sockaddr*)&me, &ml) : -1;
    if (s >= 0) close(s);
    say("route to the Mac %s: connect rc %d, getsockname rc %d -> %s", g_mac.c_str(), rcon, rg, rg == 0 ? ip_of(me).c_str() : "-");
    if (g_own_ip.empty() && rg == 0) {
      char b[64];
      inet_ntop(AF_INET, &me.sin_addr, b, sizeof b);
      g_own_ip = b;
    }
  });

  step("net-udp", [] {
    std::vector<std::string> out;
    char b[300];
    std::string note;
    int s = udp_socket(g_port + 2, note);
    std::snprintf(b, sizeof b, "UDP socket bound to :%d: %s", g_port + 2, s >= 0 ? "ok" : note.c_str());
    out.push_back(b);
    if (s >= 0) {
      sockaddr_in me{};
      socklen_t ml = sizeof me;
      getsockname(s, (sockaddr*)&me, &ml);
      char buf[256];
      sockaddr_in from{};
      socklen_t fl = sizeof from;
      uint64_t t0 = now_ns();
      ssize_t n = recvfrom(s, buf, sizeof buf, 0, (sockaddr*)&from, &fl);
      int e = errno;
      std::snprintf(b, sizeof b, "fcntl O_NONBLOCK (=%d): recvfrom on an empty socket -> %zd errno %d (EAGAIN = %d) in %.0f us; local %s",
                    (int)O_NONBLOCK, n, e, (int)EAGAIN, double(now_ns() - t0) / 1000.0, ip_of(me).c_str());
      out.push_back(b);
      close(s);
    }
    // MSG_DONTWAIT on a BLOCKING socket, capped by SO_RCVTIMEO 300 ms: a value the kernel ignores blocks for 300 ms
    for (int fl : {int(MSG_DONTWAIT), kBsdMsgDontwait}) {
      int t = socket(AF_INET, SOCK_DGRAM, 0);
      sockaddr_in a = sa_of(g_loopback_only ? "127.0.0.1" : "0.0.0.0", 0);
      bind(t, (sockaddr*)&a, sizeof a);
      timeval tv{0, 300000};
      int ro = setsockopt(t, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      char buf[64];
      uint64_t t0 = now_ns();
      ssize_t n = recv(t, buf, sizeof buf, fl);
      int e = errno;
      std::snprintf(b, sizeof b, "recv(flags 0x%x %s) on a blocking socket (SO_RCVTIMEO rc %d): %zd errno %d after %.1f ms (~0 = honoured, ~300 = ignored)",
                    fl, fl == int(MSG_DONTWAIT) ? "= header MSG_DONTWAIT" : "= FreeBSD MSG_DONTWAIT", ro, n, e,
                    double(now_ns() - t0) / 1e6);
      out.push_back(b);
      close(t);
    }
    // SOCK_NONBLOCK in the socket type: the header's (Linux) value and FreeBSD's
#if defined(__ORBIS__)
    for (int fl : {int(SOCK_NONBLOCK), kBsdSockNonblock}) {
      errno = 0;
      int t = socket(AF_INET, SOCK_DGRAM | fl, 0);
      int e = errno;
      int nb = t >= 0 ? (fcntl(t, F_GETFL, 0) & O_NONBLOCK) : -1;
      std::snprintf(b, sizeof b, "socket(SOCK_DGRAM | 0x%x) -> %d errno %d, O_NONBLOCK set: %d", fl, t, e, nb);
      out.push_back(b);
      if (t >= 0) close(t);
    }
#endif
    {
      int t = socket(AF_INET, SOCK_DGRAM, 0);
      int one = 1;
      int r1 = setsockopt(t, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
      int r2 = setsockopt(t, SOL_SOCKET, SO_REUSEPORT, &one, sizeof one);
      int r3 = setsockopt(t, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
      int rb = 0, rbl = 0;
      socklen_t bl = sizeof rb;
      rbl = getsockopt(t, SOL_SOCKET, SO_RCVBUF, &rb, &bl);
      std::snprintf(b, sizeof b, "setsockopt SO_REUSEADDR(0x%x) %d, SO_REUSEPORT(0x%x) %d, SO_BROADCAST(0x%x) %d; SO_RCVBUF get %d = %d",
                    (int)SO_REUSEADDR, r1, (int)SO_REUSEPORT, r2, (int)SO_BROADCAST, r3, rbl, rb);
      out.push_back(b);
      close(t);
    }
    for (const auto& l : out) say("%s", l.c_str());
  });

  step("net-bcast", [] {
    if (g_loopback_only) {
      say("broadcast: not run (--loopback-only)");
      return;
    }
    std::vector<std::string> out;
    char b[300];
    std::string n1, n2;
    int lis = udp_socket(g_port + 1, n1);   // receives our own broadcasts (if the stack loops them back)
    int snd = udp_socket(g_port + 2, n2);   // sends; receives the Mac's acks
    if (lis < 0 || snd < 0) {
      say("broadcast: sockets failed: %s / %s", n1.c_str(), n2.c_str());
      if (lis >= 0) close(lis);
      if (snd >= 0) close(snd);
      return;
    }
    int one = 1;
    int rb = setsockopt(snd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    std::string sub = "-";
    if (!g_own_ip.empty()) {
      in_addr ip{}, nm{};
      inet_pton(AF_INET, g_own_ip.c_str(), &ip);
      if (g_netmask.empty() || inet_pton(AF_INET, g_netmask.c_str(), &nm) != 1) inet_pton(AF_INET, "255.255.255.0", &nm);
      in_addr bc{};
      bc.s_addr = (ip.s_addr & nm.s_addr) | ~nm.s_addr;
      char t[64];
      inet_ntop(AF_INET, &bc, t, sizeof t);
      sub = t;
    }
    std::snprintf(b, sizeof b, "broadcast: SO_BROADCAST rc %d; own ip %s; subnet broadcast %s", rb, g_own_ip.c_str(), sub.c_str());
    out.push_back(b);
    for (const std::string& dst : {std::string("255.255.255.255"), sub}) {
      if (dst == "-") continue;
      char msg[96];
      std::snprintf(msg, sizeof msg, "OCTP BCAST %s %llu", dst.c_str(), (unsigned long long)now_ns());
      sockaddr_in a = sa_of(dst, g_port + 1);
      ssize_t w = sendto(snd, msg, std::strlen(msg), 0, (sockaddr*)&a, sizeof a);
      int e = errno;
      char buf[256];
      sockaddr_in from{};
      int nl = recv_wait(lis, buf, sizeof buf - 1, 300, &from);
      std::string own = nl > 0 ? "own loopback received from " + ip_of(from) : "own loopback: none in 300 ms";
      int na = recv_wait(snd, buf, sizeof buf - 1, 600, &from);
      if (na > 0) buf[na] = 0;
      std::snprintf(b, sizeof b, "sendto %s:%d -> %zd errno %d; %s; Mac ack: %s", dst.c_str(), g_port + 1, w, w < 0 ? e : 0,
                    own.c_str(), na > 0 ? (std::string("'") + buf + "' from " + ip_of(from)).c_str() : "none in 600 ms");
      out.push_back(b);
    }
    close(lis);
    close(snd);
    for (const auto& l : out) say("%s", l.c_str());
  });

  step("net-mcast", [] {
    if (g_loopback_only) {
      say("multicast: not run (--loopback-only)");
      return;
    }
    std::vector<std::string> out;
    char b[300];
    const char* grp = "239.255.42.99";
    struct Opt {
      const char* name;
      int add, loop, ttl;
    };
    std::vector<Opt> opts = {{"header", IP_ADD_MEMBERSHIP, IP_MULTICAST_LOOP, IP_MULTICAST_TTL}};
#if defined(__ORBIS__)
    opts.push_back({"FreeBSD", kBsdIpAddMembership, kBsdIpMulticastLoop, kBsdIpMulticastTtl});
#endif
    for (const auto& o : opts) {
      std::string n1, n2;
      int lis = udp_socket(g_port + 1, n1);
      int snd = udp_socket(g_port + 2, n2);
      if (lis < 0 || snd < 0) {
        out.push_back(std::string("multicast: sockets failed: ") + n1 + " / " + n2);
        if (lis >= 0) close(lis);
        if (snd >= 0) close(snd);
        continue;
      }
      ip_mreq mr{};
      inet_pton(AF_INET, grp, &mr.imr_multiaddr);
      mr.imr_interface.s_addr = htonl(INADDR_ANY);
      errno = 0;
      int ra = setsockopt(lis, IPPROTO_IP, o.add, &mr, sizeof mr);
      int ea = errno;
      unsigned char loop = 1, ttl = 1;
      int rl = setsockopt(snd, IPPROTO_IP, o.loop, &loop, sizeof loop);
      int rt = setsockopt(snd, IPPROTO_IP, o.ttl, &ttl, sizeof ttl);
      char msg[96];
      std::snprintf(msg, sizeof msg, "OCTP MCAST %s %llu", o.name, (unsigned long long)now_ns());
      sockaddr_in a = sa_of(grp, g_port + 1);
      ssize_t w = sendto(snd, msg, std::strlen(msg), 0, (sockaddr*)&a, sizeof a);
      int ew = errno;
      char buf[256];
      sockaddr_in from{};
      int nl = recv_wait(lis, buf, sizeof buf - 1, 300, &from);
      int na = recv_wait(snd, buf, sizeof buf - 1, 600, &from);
      if (na > 0) buf[na] = 0;
      std::snprintf(b, sizeof b, "multicast %s numbers (add %d loop %d ttl %d): join rc %d errno %d, loop rc %d, ttl rc %d, sendto %s -> %zd errno %d; "
                    "own loopback %s; Mac ack %s", o.name, o.add, o.loop, o.ttl, ra, ra ? ea : 0, rl, rt, grp, w, w < 0 ? ew : 0,
                    nl > 0 ? "received" : "none", na > 0 ? (std::string("'") + buf + "'").c_str() : "none");
      out.push_back(b);
      if (ra == 0) setsockopt(lis, IPPROTO_IP, o.add == IP_ADD_MEMBERSHIP ? IP_DROP_MEMBERSHIP : kBsdIpDropMembership, &mr, sizeof mr);
      close(lis);
      close(snd);
    }
    (void)kBsdIpMulticastIf;
    for (const auto& l : out) say("%s", l.c_str());
  });

  step("net-mac-udp", [] {
    std::string note;
    int s = udp_socket(g_port + 2, note);
    if (s < 0) {
      say("UDP with the Mac: %s", note.c_str());
      return;
    }
    sockaddr_in m = sa_of(g_mac, g_port + 1);
    Dist rtt;
    int lost = 0;
    for (int i = 0; i < 20; ++i) {
      char msg[64];
      std::snprintf(msg, sizeof msg, "OCTP UDP %d %llu", i, (unsigned long long)now_ns());
      const uint64_t t0 = now_ns();
      sendto(s, msg, std::strlen(msg), 0, (sockaddr*)&m, sizeof m);
      char buf[256];
      sockaddr_in from{};
      int n = recv_wait(s, buf, sizeof buf, 500, &from);
      if (n == int(std::strlen(msg)) && !std::memcmp(buf, msg, size_t(n))) rtt.add(double(now_ns() - t0) / 1000.0);
      else ++lost;
    }
    close(s);
    say("UDP echo with the Mac %s:%d: 20 sent, %d lost/late; round trip %s", g_mac.c_str(), g_port + 1, lost, rtt.text("us").c_str());
  });

  step("net-mac-tcp", [] {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
      say("TCP: socket errno %d", errno);
      return;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    sockaddr_in m = sa_of(g_mac, g_port);
    const uint64_t t0 = now_ns();
    int rc = connect(s, (sockaddr*)&m, sizeof m);
    int e = errno;
    int soerr = -1;
    if (rc != 0 && e == EINPROGRESS) {
      pollfd pf{s, POLLOUT, 0};
      int pr = poll(&pf, 1, 2000);
      socklen_t sl = sizeof soerr;
      if (pr > 0) getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &sl);
      rc = (pr > 0 && soerr == 0) ? 0 : -1;
    } else if (rc == 0) {
      soerr = 0;
    }
    say("TCP connect to %s:%d (nonblocking + poll 2 s): %s, errno %d, SO_ERROR %d, in %.1f ms", g_mac.c_str(), g_port,
        rc == 0 ? "connected" : "FAILED", e, soerr, double(now_ns() - t0) / 1e6);
    if (rc == 0) {
      int one = 1;
      int rn = setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
      Dist rtt;
      int bad = 0;
      for (int i = 0; i < 20; ++i) {
        char msg[64];
        std::snprintf(msg, sizeof msg, "OCTP TCP %d\n", i);
        const uint64_t t1 = now_ns();
        send(s, msg, std::strlen(msg), 0);
        std::string got;
        const uint64_t end = t1 + 1000000000ull;
        while (got.find('\n') == std::string::npos && now_ns() < end) {
          char buf[128];
          ssize_t n = recv(s, buf, sizeof buf, 0);
          if (n > 0) got.append(buf, size_t(n));
          else {
            pollfd pf{s, POLLIN, 0};
            poll(&pf, 1, 10);
          }
        }
        if (got == msg) rtt.add(double(now_ns() - t1) / 1000.0);
        else ++bad;
      }
      say("TCP_NODELAY rc %d; 20 line echoes: %d bad/late; round trip %s", rn, bad, rtt.text("us").c_str());
    }
    close(s);
  });

  step("net-poll", [] {
    std::string note;
    int s = udp_socket(g_port + 2, note);
    if (s < 0) {
      say("poll/select: %s", note.c_str());
      return;
    }
    Dist dp, ds;
    for (int i = 0; i < 20; ++i) {
      pollfd pf{s, POLLIN, 0};
      uint64_t t0 = now_ns();
      poll(&pf, 1, 5);
      dp.add(double(now_ns() - t0) / 1000.0);
      fd_set rs;
      FD_ZERO(&rs);
      FD_SET(s, &rs);
      timeval tv{0, 5000};
      t0 = now_ns();
      select(s + 1, &rs, nullptr, nullptr, &tv);
      ds.add(double(now_ns() - t0) / 1000.0);
    }
    close(s);
    say("poll(udp socket, 5 ms) on an idle socket: %s", dp.text("us").c_str());
    say("select(udp socket, 5 ms) on an idle socket: %s", ds.text("us").c_str());
  });

  step("net-dns", [] {
    std::vector<std::pair<std::string, bool>> names = {{"127.0.0.1", true}, {g_mac, true}, {"localhost", false}};
    if (!g_dns.empty()) names.push_back({g_dns, false});
    for (const auto& nm : names) {
      const std::string host = nm.first;
      const bool numeric = nm.second;
      std::string res = bounded(12000, [host, numeric](std::string& o) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (numeric) hints.ai_flags = AI_NUMERICHOST;
        addrinfo* ai = nullptr;
        const uint64_t t0 = now_ns();
        int r = getaddrinfo(host.c_str(), "26700", &hints, &ai);
        const double ms = double(now_ns() - t0) / 1e6;
        std::string s = "rc " + std::to_string(r) + (r ? std::string(" (") + gai_strerror(r) + ")" : std::string());
        for (addrinfo* p = ai; p; p = p->ai_next)
          if (p->ai_family == AF_INET) s += " " + ip_of(*(sockaddr_in*)p->ai_addr);
        if (ai) freeaddrinfo(ai);
        char b[48];
        std::snprintf(b, sizeof b, " in %.1f ms", ms);
        o = s + b;
      });
      say("getaddrinfo('%s'%s): %s", host.c_str(), numeric ? ", AI_NUMERICHOST" : "", res.c_str());
    }
    std::string hb = bounded(12000, [](std::string& o) {
      hostent* h = gethostbyname("localhost");
      o = h && h->h_addr_list[0] ? std::string(inet_ntoa(*(in_addr*)h->h_addr_list[0]))
                                 : "null (h_errno " + std::to_string(h_errno) + ")";
    });
    say("gethostbyname('localhost'): %s", hb.c_str());
  });

  // ───────────────────────────── 6. entropy ─────────────────────────────
  const std::string hist_path = path("entropy_seen.txt");
  auto history_check = [&](const std::string& src, const std::string& val) {
    const std::string hist = slurp(hist_path);
    const bool rep = hist.find(src + "=" + val) != std::string::npos;
    std::time_t t = std::time(nullptr);
    spit(hist_path, "probe_sys " + std::to_string((long long)t) + " " + src + "=" + val + "\n", "a");
    return rep ? "REPEATS an earlier launch" : "differs from every earlier launch";
  };
  step("entropy", [&] {
    std::random_device rd;
    unsigned a = rd(), b = rd();
    char v[32];
    std::snprintf(v, sizeof v, "%08x%08x", a, b);
    say("std::random_device: %s (%s in entropy_seen.txt)", v, history_check("random_device", v));
    uint8_t u[16] = {};
    int fd = open("/dev/urandom", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, u, sizeof u) : -1;
    if (fd >= 0) close(fd);
    say("/dev/urandom: open %d read %zd -> %s (%s)", fd, n, n == 16 ? hexs(u, 16).c_str() : "-",
        n == 16 ? history_check("urandom", hexs(u, 16)) : "-");
#if defined(__ORBIS__) || defined(__APPLE__)
    uint8_t k[16] = {};
    size_t kl = sizeof k;
    errno = 0;
    int r1 = sysctlbyname("kern.arandom", k, &kl, nullptr, 0);
    int e1 = errno;
    say("sysctlbyname kern.arandom -> %d errno %d len %zu: %s (%s)", r1, r1 ? e1 : 0, kl, r1 == 0 ? hexs(k, kl).c_str() : "-",
        r1 == 0 ? history_check("arandom_byname", hexs(k, kl)) : "-");
#endif
#if defined(__ORBIS__)
    int mib[2] = {1 /* CTL_KERN */, 37 /* KERN_ARND */};
    uint8_t k2[16] = {};
    size_t k2l = sizeof k2;
    errno = 0;
    int r2 = sysctl(mib, 2, k2, &k2l, nullptr, 0);
    int e2 = errno;
    say("sysctl {CTL_KERN, KERN_ARND} -> %d errno %d len %zu: %s", r2, r2 ? e2 : 0, k2l, r2 == 0 ? hexs(k2, k2l).c_str() : "-");
#endif
  });
#if defined(__ORBIS__)
  step("entropy-getentropy", [&] {   // may trap (Linux syscall number in musl): own step, near the end
    uint8_t g[16] = {};
    errno = 0;
    int r = getentropy(g, sizeof g);
    int e = errno;
    say("getentropy(16) -> %d errno %d: %s", r, r ? e : 0, r == 0 ? hexs(g, 16).c_str() : "-");
  });
  step("entropy-getrandom", [&] {    // same, last
    uint8_t g[16] = {};
    errno = 0;
    ssize_t r = getrandom(g, sizeof g, 0);
    int e = errno;
    say("getrandom(16, 0) -> %zd errno %d: %s", r, r < 0 ? e : 0, r == 16 ? hexs(g, 16).c_str() : "-");
  });
#endif

  say("probe_sys: done (%d steps, %d skipped); ending through sceSystemServiceLoadExec(\"exit\")", g_steps, g_skipped);
  spit(path("probe_sys.state"), "done\n", "w");
  if (g_log) std::fclose(g_log);
  std::fflush(nullptr);
#if defined(__ORBIS__)
  sceSystemServiceLoadExec("exit", nullptr);
  for (;;) sceKernelSleep(1);
#else
  std::_Exit(0);   // DNS helper threads may still run
#endif
}
