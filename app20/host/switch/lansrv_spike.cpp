// app20/host/switch/lansrv_spike.cpp -- see lansrv_spike.h (ruling 69 F4 S0, stage 1 commit 7).
#include "lansrv_spike.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#include "app/app_api.h"   // kDiscoveryMagicV2, kNetProto, the lobby wire (parse_request, to_json_line)
#include "wm_net_crypto.h"   // the frozen crypto (read only): wmnet::LaneKey, wmnet::Ticket

namespace blt2::switch_host::lansrv_spike {

namespace {

// ---------------------------------------------------------------- clocks
int64_t tick_us() {
#if defined(__SWITCH__)
  return static_cast<int64_t>(armTicksToNs(armGetSystemTick()) / 1000u);
#else
  using namespace std::chrono;
  return duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
#endif
}

double wall_s() {
  timespec ts{};
  clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

std::string local_ip() {
#if defined(__SWITCH__)
  const long id = gethostid();   // libnx: the current IPv4 address (nifm), network byte order
  in_addr a{};
  a.s_addr = static_cast<in_addr_t>(id);
  char b[INET_ADDRSTRLEN] = {0};
  inet_ntop(AF_INET, &a, b, sizeof b);
  return b;
#else
  return "n/a (desk)";
#endif
}

struct Summary {
  size_t n = 0;
  int64_t min = 0, p50 = 0, p99 = 0, max = 0;
};
Summary summarize(std::vector<int64_t> v) {
  Summary s;
  if (v.empty()) return s;
  std::sort(v.begin(), v.end());
  s.n = v.size();
  s.min = v.front();
  s.max = v.back();
  s.p50 = v[v.size() / 2];
  s.p99 = v[std::min(v.size() - 1, (v.size() * 99) / 100)];
  return s;
}
std::string fmt_summary(const Summary& s) {
  char b[160];
  std::snprintf(b, sizeof b, "n=%zu min=%lld p50=%lld p99=%lld max=%lld us", s.n, (long long)s.min, (long long)s.p50,
                (long long)s.p99, (long long)s.max);
  return b;
}

// ---------------------------------------------------------------- sockets
int udp_bind(uint32_t ip_host_order, int port, bool broadcast, int* out_port, int* err) {
  const int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) {
    if (err) *err = errno;
    return -1;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  if (broadcast) setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<uint16_t>(port));
  a.sin_addr.s_addr = htonl(ip_host_order);
  if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    if (err) *err = errno;
    close(fd);
    return -1;
  }
  if (out_port) {
    socklen_t l = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &l);
    *out_port = ntohs(a.sin_port);
  }
  return fd;
}

int tcp_listen(uint32_t ip_host_order, int port, int* out_port, int* err) {
  const int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (fd < 0) {
    if (err) *err = errno;
    return -1;
  }
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<uint16_t>(port));
  a.sin_addr.s_addr = htonl(ip_host_order);
  if (bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(fd, 8) != 0) {
    if (err) *err = errno;
    close(fd);
    return -1;
  }
  if (out_port) {
    socklen_t l = sizeof a;
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &l);
    *out_port = ntohs(a.sin_port);
  }
  return fd;
}

void set_nonblock(int fd) {
  const int fl = fcntl(fd, F_GETFL, 0);
  if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

sockaddr_in loopback(int port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<uint16_t>(port));
  a.sin_addr.s_addr = htonl(0x7f000001u);
  return a;
}

bool wait_readable(int fd, int timeout_ms) {
  pollfd p{fd, POLLIN, 0};
  return poll(&p, 1, timeout_ms) > 0 && (p.revents & POLLIN);
}

std::string addr_str(const sockaddr_in& a) {
  char b[INET_ADDRSTRLEN] = {0};
  inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
  return std::string(b) + ":" + std::to_string(ntohs(a.sin_port));
}

std::string printable(const char* p, size_t n, size_t cap) {
  std::string s;
  for (size_t i = 0; i < n && i < cap; ++i) s += (p[i] >= 32 && p[i] < 127) ? p[i] : '.';
  return s;
}

// ---------------------------------------------------------------- state
struct Probe {
  double t = 0;           // seconds since the listener started (system tick)
  std::string src;
  size_t len = 0;
  std::string nonce;
  bool answered = false;
};
struct Gap {
  double at_s = 0;        // since the spike start (system tick)
  double tick_ms = 0, wall_ms = 0;
  std::string after;      // socket checks after the gap
};
struct State {
  std::mutex mu;
  Config cfg;
  std::vector<std::string> setup, bench;
  std::vector<std::pair<uint32_t, uint32_t>> session_tries;   // (sessions, rc)
  int sessions_ok = 0;
  std::vector<Probe> probes;
  size_t probes_total = 0;
  std::map<std::string, int> nonce_count;
  std::vector<std::string> tcp_log;
  size_t tcp_accepts = 0;
  std::vector<Gap> gaps, main_gaps;
  std::vector<std::string> applet;
  std::vector<std::string> ip_changes;
  std::string listen_line, end_line;
  std::string own_ip;     // this console's address: its own LAN screen's broadcasts are not another machine's
  int64_t t0_us = 0;
  double wall0 = 0;
};
State g;
std::atomic<bool> g_stop{false};
std::atomic<bool> g_running{false};
std::atomic<int> g_bound{0};
std::atomic<int> g_answered{0};
#if defined(__SWITCH__)
Thread g_thread;
bool g_thread_libnx = false;   // the spike runs on a libnx thread (else a std::thread)
bool g_thread_pinned = false;  // ... on core 1
#endif
std::thread g_std_thread;

double since_start_s() { return static_cast<double>(tick_us() - g.t0_us) * 1e-6; }

void add_setup(const std::string& s) {
  std::lock_guard<std::mutex> l(g.mu);
  g.setup.push_back(s);
}
void add_bench(const std::string& s) {
  std::lock_guard<std::mutex> l(g.mu);
  g.bench.push_back(s);
}

// ---------------------------------------------------------------- the file
std::string broadcast_verdict_locked() {
  // per non-loopback source: distinct nonces in arrival order; two from one source < 8 s apart = broadcast reached us
  std::map<std::string, std::vector<double>> by_src;
  std::map<std::string, std::string> last_nonce;
  for (const auto& p : g.probes) {
    const std::string ip = p.src.substr(0, p.src.find(':'));
    if (ip.rfind("127.", 0) == 0 || ip == g.own_ip) continue;
    if (last_nonce[ip] == p.nonce) continue;
    last_nonce[ip] = p.nonce;
    by_src[ip].push_back(p.t);
  }
  if (by_src.empty()) return "no probe from another machine (open LAN'da Oyna on a Mac in the same network)";
  std::string out;
  for (const auto& [ip, ts] : by_src) {
    int close_pairs = 0;
    double min_dt = 1e9;
    for (size_t i = 1; i < ts.size(); ++i) {
      const double dt = ts[i] - ts[i - 1];
      min_dt = std::min(min_dt, dt);
      if (dt < 8.0) ++close_pairs;
    }
    char b[200];
    std::snprintf(b, sizeof b, "%s%s: %zu distinct probes, min gap %.1f s -> %s", out.empty() ? "" : "; ", ip.c_str(),
                  ts.size(), ts.size() > 1 ? min_dt : 0.0,
                  close_pairs > 0 ? "BROADCAST RECEIVED (probes < 8 s apart)"
                                  : (ts.size() > 1 ? "only >= 8 s apart: unicast sweep only (no broadcast)" : "one probe: undecided"));
    out += b;
  }
  return out;
}

void write_file() {
  std::lock_guard<std::mutex> l(g.mu);
  if (g.cfg.out_path.empty()) return;
  const std::string tmp = g.cfg.out_path + ".tmp";
  FILE* f = std::fopen(tmp.c_str(), "w");
  if (!f) return;
  std::fprintf(f, "# lansrv_spike: ruling 69 F4 S0 console spike (docs/V3_T1.md); %s\n", g.cfg.build_note.c_str());
  std::fprintf(f, "# started wall %.0f, written after %.1f s (system tick)\n", g.wall0, since_start_s());
  std::fprintf(f, "[setup]\n");
  for (const auto& [n, rc] : g.session_tries) std::fprintf(f, "bsd_sessions_try: %u -> rc 0x%x%s\n", n, rc, rc == 0 ? " (ok)" : "");
  std::fprintf(f, "bsd_sessions: %d\n", g.sessions_ok);
  for (const auto& s : g.setup) std::fprintf(f, "%s\n", s.c_str());
  std::fprintf(f, "[bench]\n");
  for (const auto& s : g.bench) std::fprintf(f, "%s\n", s.c_str());
  std::fprintf(f, "[listen]\n%s\n", g.listen_line.c_str());
  std::fprintf(f, "[discovery]\nprobes_received: %zu, distinct nonces: %zu, answered: %d\n", g.probes_total, g.nonce_count.size(),
               g_answered.load());
  std::fprintf(f, "broadcast: %s\n", broadcast_verdict_locked().c_str());
  for (const auto& p : g.probes) {
    std::fprintf(f, "probe t=%.2f src=%s len=%zu nonce=%s seen=%d%s\n", p.t, p.src.c_str(), p.len, p.nonce.c_str(),
                 g.nonce_count[p.nonce], p.answered ? " answered" : "");
  }
  if (g.probes_total > g.probes.size()) std::fprintf(f, "(%zu more probes not listed)\n", g.probes_total - g.probes.size());
  std::fprintf(f, "[tcp]\naccepts: %zu\n", g.tcp_accepts);
  for (const auto& s : g.tcp_log) std::fprintf(f, "%s\n", s.c_str());
  std::fprintf(f, "[gaps] spike loop gaps >= 0.25 s (tick = the system tick, wall = the real-time clock)\n");
  for (const auto& x : g.gaps) {
    std::fprintf(f, "gap at=%.1f s tick=%.0f ms wall=%.0f ms; after: %s\n", x.at_s, x.tick_ms, x.wall_ms, x.after.c_str());
  }
  std::fprintf(f, "[main_gaps] main loop frame gaps >= 0.25 s\n");
  for (const auto& x : g.main_gaps) std::fprintf(f, "main_gap at=%.1f s tick=%.0f ms\n", x.at_s, x.tick_ms);
  std::fprintf(f, "[applet]\n");
  for (const auto& s : g.applet) std::fprintf(f, "%s\n", s.c_str());
  std::fprintf(f, "[ip]\n");
  for (const auto& s : g.ip_changes) std::fprintf(f, "%s\n", s.c_str());
  std::fprintf(f, "[end]\n%s\n", g.end_line.empty() ? "running" : g.end_line.c_str());
  std::fclose(f);
  std::remove(g.cfg.out_path.c_str());
  std::rename(tmp.c_str(), g.cfg.out_path.c_str());
}

// ---------------------------------------------------------------- bench
// SEC-3 (B2W/3): the lanes' AEAD (ChaCha20-Poly1305, Monocypher inside wm_net_crypto) per datagram, seal and open, the
// numbers the device round reads for the Switch's per-packet cost (was the HMAC-SHA256 tag of B2W/2)
void bench_hmac(int scale) {
  uint8_t key[32];
  for (int i = 0; i < 32; ++i) key[i] = static_cast<uint8_t>(i * 7 + 1);
  const wmnet::LaneKey lk(key, wmnet::DIR_C2S);
  std::vector<uint8_t> msg(1400);
  for (size_t i = 0; i < msg.size(); ++i) msg[i] = static_cast<uint8_t>(i);
  uint8_t tag[16];
  unsigned sink = 0;
  for (size_t len : {64u, 256u, 1200u}) {
    const size_t body = len - wmnet::AEAD_TAG_LEN;   // a datagram of `len` bytes: header (36, clear) | payload | tag
    const int iters = std::max(1000, 200000 / static_cast<int>(len) * 16 / scale);
    int64_t t0 = tick_us();
    for (int i = 0; i < iters; ++i) {
      lk.seal(1, static_cast<uint32_t>(i + 1), msg.data(), body, 36, tag);
      sink += tag[0];
    }
    const double us = static_cast<double>(std::max<int64_t>(1, tick_us() - t0));
    lk.seal(1, 1, msg.data(), body, 36, msg.data() + body);   // one valid sealed datagram to open
    std::vector<uint8_t> sealed(msg.begin(), msg.begin() + static_cast<long>(len)), work;
    t0 = tick_us();
    for (int i = 0; i < iters; ++i) {
      work = sealed;
      sink += lk.open(1, 1, work.data(), len, 36) ? 1u : 0u;
    }
    const double uo = static_cast<double>(std::max<int64_t>(1, tick_us() - t0));
    char b[220];
    std::snprintf(b, sizeof b, "aead_seal_%zuB: %d ops, %.0f ns/op, %.1f MB/s; open %.0f ns/op (backend %s)", len, iters,
                  us * 1000.0 / iters, static_cast<double>(len) * iters / us, uo * 1000.0 / iters, wmnet::LaneKey::backend());
    add_bench(b);
  }
  // per-session key derivation (HKDF, once per HELLO)
  wmnet::Ticket t = wmnet::Ticket::dev("spike-secret", "spike", 1);
  const int kiters = std::max(50, 2000 / scale);
  const int64_t t0 = tick_us();
  for (int i = 0; i < kiters; ++i) {
    wmnet::SessionKeys k = t.session_keys(static_cast<uint64_t>(i));
    uint8_t o[16];
    k.c2s.seal(1, 1, msg.data(), 16, 16, o);
    sink += o[0];
  }
  char b[160];
  std::snprintf(b, sizeof b, "session_keys: %d ops, %.1f us/op (sink %u)", kiters,
                static_cast<double>(tick_us() - t0) / kiters, sink & 1u);
  add_bench(b);
}

void bench_poll(int scale) {
  int err = 0;
  const int fd = udp_bind(0x7f000001u, 0, false, nullptr, &err);
  if (fd < 0) {
    add_bench("poll: socket failed errno " + std::to_string(err));
    return;
  }
  for (int t : {0, 1, 2, 5, 10, 16}) {
    if (g_stop.load()) break;
    std::vector<int64_t> v;
    const int n = std::max(10, (t == 0 ? 500 : 100) / scale);
    for (int i = 0; i < n; ++i) {
      pollfd p{fd, POLLIN, 0};
      const int64_t a = tick_us();
      poll(&p, 1, t);
      v.push_back(tick_us() - a);
    }
    add_bench("poll_timeout_" + std::to_string(t) + "ms: " + fmt_summary(summarize(v)));
  }
  close(fd);
}

void bench_udp_rtt(int scale) {
  int err = 0, eport = 0, cport = 0;
  const int echo = udp_bind(0x7f000001u, 0, false, &eport, &err);
  const int cli = udp_bind(0x7f000001u, 0, false, &cport, &err);
  if (echo < 0 || cli < 0) {
    add_bench("udp_loopback_rtt: socket failed errno " + std::to_string(err));
    if (echo >= 0) close(echo);
    if (cli >= 0) close(cli);
    return;
  }
  const int n = std::max(50, 500 / scale);
  std::atomic<bool> done{false};
  std::thread th([&] {
    char b[256];
    while (!done.load()) {
      if (!wait_readable(echo, 100)) continue;
      sockaddr_in from{};
      socklen_t fl = sizeof from;
      const ssize_t r = recvfrom(echo, b, sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &fl);
      if (r > 0) sendto(echo, b, static_cast<size_t>(r), 0, reinterpret_cast<sockaddr*>(&from), fl);
    }
  });
  const sockaddr_in to = loopback(eport);
  std::vector<int64_t> v;
  int lost = 0;
  char msg[64] = "lansrv_spike udp";
  char b[256];
  for (int i = 0; i < n; ++i) {
    const int64_t a = tick_us();
    sendto(cli, msg, sizeof msg, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
    if (wait_readable(cli, 200) && recv(cli, b, sizeof b, 0) > 0) v.push_back(tick_us() - a);
    else ++lost;
  }
  done = true;
  th.join();
  close(echo);
  close(cli);
  add_bench("udp_loopback_rtt (echo thread): " + fmt_summary(summarize(v)) + ", lost " + std::to_string(lost));
}

void bench_tcp_rtt(int scale) {
  int err = 0, lport = 0;
  const int lis = tcp_listen(0x7f000001u, 0, &lport, &err);
  if (lis < 0) {
    add_bench("tcp_loopback_rtt: listen failed errno " + std::to_string(err));
    return;
  }
  const int n = std::max(50, 500 / scale);
  std::thread th([&] {
    if (!wait_readable(lis, 2000)) return;
    const int c = accept(lis, nullptr, nullptr);
    if (c < 0) return;
    int one = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    char b[64];
    for (int i = 0; i < n; ++i) {
      size_t got = 0;
      while (got < sizeof b) {
        if (!wait_readable(c, 1000)) break;
        const ssize_t r = recv(c, b + got, sizeof b - got, 0);
        if (r <= 0) break;
        got += static_cast<size_t>(r);
      }
      if (got < sizeof b || send(c, b, sizeof b, 0) != static_cast<ssize_t>(sizeof b)) break;
    }
    close(c);
  });
  const int cli = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  const sockaddr_in to = loopback(lport);
  int64_t connect_us = -1;
  std::vector<int64_t> v;
  if (cli >= 0) {
    const int64_t c0 = tick_us();
    if (connect(cli, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0) {
      connect_us = tick_us() - c0;
      int one = 1;
      setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
      char msg[64] = "lansrv_spike tcp";
      char b[64];
      for (int i = 0; i < n; ++i) {
        const int64_t a = tick_us();
        if (send(cli, msg, sizeof msg, 0) != static_cast<ssize_t>(sizeof msg)) break;
        size_t got = 0;
        while (got < sizeof b) {
          if (!wait_readable(cli, 1000)) break;
          const ssize_t r = recv(cli, b + got, sizeof b - got, 0);
          if (r <= 0) break;
          got += static_cast<size_t>(r);
        }
        if (got < sizeof b) break;
        v.push_back(tick_us() - a);
      }
    }
    close(cli);
  }
  th.join();
  close(lis);
  add_bench("tcp_loopback_rtt (echo thread, 64 B, NODELAY): " + fmt_summary(summarize(v)) + ", connect " +
            std::to_string(connect_us) + " us");
}

// k threads, each a 300 ms poll() on its own idle socket, started together: elapsed ~300 ms while k <= the sessions
// that serve blocking calls at once, ~600 ms and more beyond that
void bench_concurrency() {
  std::string line = "bsd_concurrency (each thread one 300 ms poll):";
  for (int k : {1, 2, 3, 4, 5, 6, 8}) {
    std::vector<int> fds;
    for (int i = 0; i < k; ++i) {
      int err = 0;
      const int fd = udp_bind(0x7f000001u, 0, false, nullptr, &err);
      if (fd >= 0) fds.push_back(fd);
    }
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> ths;
    for (int fd : fds) {
      ths.emplace_back([&, fd] {
        ++ready;
        while (!go.load()) std::this_thread::yield();
        pollfd p{fd, POLLIN, 0};
        poll(&p, 1, 300);
      });
    }
    while (ready.load() < static_cast<int>(fds.size())) std::this_thread::yield();
    const int64_t a = tick_us();
    go = true;
    for (auto& t : ths) t.join();
    const int64_t ms = (tick_us() - a) / 1000;
    for (int fd : fds) close(fd);
    line += " k=" + std::to_string(k) + ":" + std::to_string(ms) + "ms";
  }
  add_bench(line);
}

// ---------------------------------------------------------------- listener
struct Listener {
  int udp = -1, tcp = -1, port = 0;
  std::string open(uint32_t ip, int want_port) {
    int e1 = 0, e2 = 0, p1 = 0, p2 = 0;
    udp = udp_bind(ip, want_port, true, &p1, &e1);
    const int tport = want_port != 0 ? want_port : p1;
    tcp = udp >= 0 ? tcp_listen(ip, tport, &p2, &e2) : -1;
    if (udp >= 0) set_nonblock(udp);
    if (tcp >= 0) set_nonblock(tcp);
    port = p1;
    char b[200];
    const char* host = ip == 0 ? "0.0.0.0" : "127.0.0.1";
    std::snprintf(b, sizeof b, "udp %s:%d %s (errno %d), tcp %s:%d %s (errno %d)", host, udp >= 0 ? p1 : want_port,
                  udp >= 0 ? "bound" : "FAILED", e1, host, tcp >= 0 ? p2 : tport, tcp >= 0 ? "listening" : "FAILED", e2);
    return b;
  }
  void close_all() {
    if (udp >= 0) close(udp);
    if (tcp >= 0) close(tcp);
    udp = tcp = -1;
  }
};

void answer_probe(int udp, const char* buf, ssize_t n, const sockaddr_in& from, socklen_t fl, int port) {
  const std::string text(buf, static_cast<size_t>(n));
  const std::string magic = app::kDiscoveryMagicV2;
  Probe p;
  p.t = since_start_s();
  p.src = addr_str(from);
  p.len = static_cast<size_t>(n);
  if (text.rfind(magic, 0) == 0) {
    p.nonce = text.size() > magic.size() + 1 ? text.substr(magic.size() + 1, 32) : std::string();
    // net.rs / lan_discovery.cpp reply: {"v":2,"nonce":..,"lobby":p,"relay":p,"proto":n}
    char r[200];
    std::snprintf(r, sizeof r, "{\"v\":2,\"nonce\":\"%s\",\"lobby\":%d,\"relay\":%d,\"proto\":%d}",
                  printable(p.nonce.data(), p.nonce.size(), 32).c_str(), port, port, app::kNetProto);
    if (sendto(udp, r, std::strlen(r), 0, reinterpret_cast<const sockaddr*>(&from), fl) > 0) {
      p.answered = true;
      ++g_answered;
    }
  } else {
    p.nonce = "(not a probe: " + printable(buf, static_cast<size_t>(n), 24) + ")";
  }
  std::lock_guard<std::mutex> l(g.mu);
  ++g.probes_total;
  ++g.nonce_count[p.nonce];
  if (g.probes.size() < 300) g.probes.push_back(p);
}

void serve_tcp_client(int c, const sockaddr_in& from) {
  const double t = since_start_s();
  std::string line;
  char b[512];
  const int64_t deadline = tick_us() + 1500000;
  while (tick_us() < deadline && line.find('\n') == std::string::npos && line.size() < 4096) {
    if (!wait_readable(c, 100)) continue;
    const ssize_t r = recv(c, b, sizeof b, 0);
    if (r <= 0) break;
    line.append(b, static_cast<size_t>(r));
  }
  const std::string req = line.substr(0, line.find('\n'));
  std::string reply;
  app::ClientRequest cr;
  std::string perr;
  if (app::parse_request(req, cr, &perr) && cr.kind == app::ClientRequest::Kind::ListRooms) {
    app::ServerResponse sr;
    sr.kind = app::ServerResponse::Kind::RoomList;   // a server with no rooms
    reply = app::to_json_line(sr) + "\n";
  } else {
    app::ServerResponse sr;
    sr.kind = app::ServerResponse::Kind::Error;
    sr.message = "lansrv_spike: test listener, no rooms";
    reply = app::to_json_line(sr) + "\n";
  }
  const ssize_t sent = send(c, reply.data(), reply.size(), 0);
  close(c);
  char out[300];
  std::snprintf(out, sizeof out, "accept t=%.2f src=%s request=\"%s\" reply=%s", t, addr_str(from).c_str(),
                printable(req.data(), req.size(), 80).c_str(), sent == static_cast<ssize_t>(reply.size()) ? "sent" : "FAILED");
  std::lock_guard<std::mutex> l(g.mu);
  ++g.tcp_accepts;
  if (g.tcp_log.size() < 100) g.tcp_log.push_back(out);
}

// after a gap: do the listening sockets still work over loopback? (a datagram to the UDP port, a connect to the TCP port)
std::string check_after_gap(Listener& L) {
  std::string out;
  if (L.udp >= 0) {
    int err = 0;
    const int s = udp_bind(0x7f000001u, 0, false, nullptr, &err);
    const sockaddr_in to = loopback(L.port);
    const char m[] = "lansrv_spike self";
    bool ok = false;
    if (s >= 0) {
      sendto(s, m, sizeof m, 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
      const int64_t end = tick_us() + 300000;
      char b[64];
      while (!ok && tick_us() < end) {
        if (!wait_readable(L.udp, 50)) continue;
        const ssize_t r = recv(L.udp, b, sizeof b, 0);
        ok = r == static_cast<ssize_t>(sizeof m) && std::memcmp(b, m, sizeof m) == 0;
      }
      close(s);
    }
    out += ok ? "udp_self ok" : "udp_self FAILED (errno " + std::to_string(errno) + ")";
  } else {
    out += "udp none";
  }
  if (L.tcp >= 0) {
    const int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    const sockaddr_in to = loopback(L.port);
    bool ok = false;
    if (s >= 0 && connect(s, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0 && wait_readable(L.tcp, 300)) {
      const int c = accept(L.tcp, nullptr, nullptr);
      ok = c >= 0;
      if (c >= 0) close(c);
    }
    if (s >= 0) close(s);
    out += ok ? ", tcp_self ok" : ", tcp_self FAILED (errno " + std::to_string(errno) + ")";
  } else {
    out += ", tcp none";
  }
  out += ", ip " + local_ip();
  return out;
}

void listen_phase() {
  Listener L;
  const std::string line = L.open(g.cfg.listen_ip, g.cfg.discovery_port);
  {
    std::lock_guard<std::mutex> l(g.mu);
    g.listen_line = line;
  }
  g_bound = L.udp >= 0 ? L.port : 0;
  write_file();
  const int64_t end_us = tick_us() + static_cast<int64_t>(g.cfg.listen_secs) * 1000000;
  int64_t last_tick = tick_us();
  double last_wall = wall_s();
  int64_t next_write = last_tick + 5000000, next_ip = last_tick + 30000000;
  std::string ip = local_ip();
  while (!g_stop.load() && tick_us() < end_us) {
    pollfd p[2];
    int np = 0;
    if (L.udp >= 0) p[np++] = pollfd{L.udp, POLLIN, 0};
    if (L.tcp >= 0) p[np++] = pollfd{L.tcp, POLLIN, 0};
    if (np > 0) poll(p, static_cast<nfds_t>(np), 50);
    else std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const int64_t now = tick_us();
    const double wnow = wall_s();
    const double gap_ms = static_cast<double>(now - last_tick) / 1000.0;
    if (gap_ms >= 250.0) {
      Gap x;
      x.at_s = since_start_s();
      x.tick_ms = gap_ms;
      x.wall_ms = (wnow - last_wall) * 1000.0;
      x.after = check_after_gap(L);
      if (x.after.find("FAILED") != std::string::npos) {   // stale sockets after a sleep: recreate them once
        L.close_all();
        x.after += "; recreated: " + L.open(g.cfg.listen_ip, g.cfg.discovery_port);
        g_bound = L.udp >= 0 ? L.port : 0;
      }
      std::lock_guard<std::mutex> l(g.mu);
      g.gaps.push_back(x);
    }
    last_tick = now;
    last_wall = wnow;
    for (int i = 0; i < np; ++i) {
      if (!(p[i].revents & POLLIN)) continue;
      if (p[i].fd == L.udp) {
        for (int k = 0; k < 16; ++k) {
          char b[512];
          sockaddr_in from{};
          socklen_t fl = sizeof from;
          const ssize_t r = recvfrom(L.udp, b, sizeof b, 0, reinterpret_cast<sockaddr*>(&from), &fl);
          if (r <= 0) break;
          answer_probe(L.udp, b, r, from, fl, L.port);
        }
      } else if (p[i].fd == L.tcp) {
        sockaddr_in from{};
        socklen_t fl = sizeof from;
        const int c = accept(L.tcp, reinterpret_cast<sockaddr*>(&from), &fl);
        if (c >= 0) serve_tcp_client(c, from);
      }
    }
    if (now >= next_ip) {
      next_ip = now + 30000000;
      const std::string ip2 = local_ip();
      if (ip2 != ip) {
        std::lock_guard<std::mutex> l(g.mu);
        g.ip_changes.push_back("at " + std::to_string(static_cast<int>(since_start_s())) + " s: " + ip + " -> " + ip2);
        ip = ip2;
      }
    }
    if (now >= next_write) {
      next_write = now + 5000000;
      write_file();
    }
  }
  L.close_all();
  g_bound = 0;
}

void spike_main() {
  {
    std::lock_guard<std::mutex> l(g.mu);
    g.own_ip = local_ip();
  }
  add_setup("local_ip: " + local_ip());
  add_setup("discovery_port: " + std::to_string(g.cfg.discovery_port) + " (kDiscoveryMagicV2 \"" + app::kDiscoveryMagicV2 +
            "\", proto " + std::to_string(app::kNetProto) + ")");
#if defined(__SWITCH__)
  add_setup("spike thread core " + std::to_string(svcGetCurrentProcessorNumber()) + " (" +
            (g_thread_pinned ? "pinned to core 1, priority 0x2C" : "default core") + ")");
  if (g.cfg.no_suspend) {
    const Result rc = appletSetFocusHandlingMode(AppletFocusHandlingMode_NoSuspend);
    char b[120];
    std::snprintf(b, sizeof b, "focus_mode: NoSuspend rc 0x%x (token lansrvnosusp)", static_cast<unsigned>(rc));
    add_setup(b);
  }
#endif
  write_file();
  const int scale = std::max(1, g.cfg.bench_scale);
  const int64_t b0 = tick_us();
  // the app may stop the spike at any point (exit): each step is short and the next one is skipped
  if (!g_stop.load()) bench_hmac(scale);
  write_file();
  if (!g_stop.load()) bench_poll(scale);
  if (!g_stop.load()) bench_udp_rtt(scale);
  if (!g_stop.load()) bench_tcp_rtt(scale);
  if (!g_stop.load()) bench_concurrency();
  add_bench("bench_total: " + std::to_string((tick_us() - b0) / 1000) + " ms");
  write_file();
  if (!g_stop.load()) listen_phase();
  {
    std::lock_guard<std::mutex> l(g.mu);
    char b[160];
    std::snprintf(b, sizeof b, "%s after %.1f s", g_stop.load() ? "stopped by the app" : "listen time over", since_start_s());
    g.end_line = b;
  }
  write_file();
}

#if defined(__SWITCH__)
void thread_entry(void*) { spike_main(); }
#endif

}  // namespace

uint32_t socket_init_probe() {
#if defined(__SWITCH__)
  SocketInitConfig c = *socketGetDefaultInitConfig();
  const u32 dflt = c.num_bsd_sessions;
  Result rc = 0;
  for (u32 n : {8u, 6u, 4u}) {
    c.num_bsd_sessions = n;
    rc = socketInitialize(&c);
    g.session_tries.emplace_back(n, static_cast<uint32_t>(rc));
    if (R_SUCCEEDED(rc)) {
      g.sessions_ok = static_cast<int>(n);
      return rc;
    }
  }
  rc = socketInitializeDefault();
  g.session_tries.emplace_back(dflt, static_cast<uint32_t>(rc));
  if (R_SUCCEEDED(rc)) g.sessions_ok = static_cast<int>(dflt);
  return rc;
#else
  return 0;
#endif
}

void start(const Config& c) {
  if (g_running.exchange(true)) return;
  g_stop = false;
  {
    std::lock_guard<std::mutex> l(g.mu);
    g.cfg = c;
    g.t0_us = tick_us();
    g.wall0 = wall_s();
  }
  const auto slash = c.out_path.rfind('/');
  if (slash != std::string::npos && slash > 0) mkdir(c.out_path.substr(0, slash).c_str(), 0777);
#if defined(__SWITCH__)
  // off the emulation core: core 1 at priority 0x2C (clock_hold's monitor is on core 2), else the default core
  Result rc = threadCreate(&g_thread, thread_entry, nullptr, nullptr, 0x40000, 0x2C, 1);
  g_thread_pinned = R_SUCCEEDED(rc);
  if (!g_thread_pinned) rc = threadCreate(&g_thread, thread_entry, nullptr, nullptr, 0x40000, 0x2C, -2);
  if (R_SUCCEEDED(rc)) {
    g_thread_libnx = true;   // set before the thread reads it
    if (R_SUCCEEDED(threadStart(&g_thread))) return;
    threadClose(&g_thread);
  }
  g_thread_libnx = false;
  g_thread_pinned = false;
#endif
  g_std_thread = std::thread(spike_main);
}

bool running() { return g_running.load(); }

void stop() {
  if (!g_running.load()) return;
  g_stop = true;
#if defined(__SWITCH__)
  if (g_thread_libnx) {
    threadWaitForExit(&g_thread);
    threadClose(&g_thread);
    g_thread_libnx = false;
  }
#endif
  if (g_std_thread.joinable()) g_std_thread.join();
  g_running = false;
}

void note_main_gap(double gap_s) {
  if (!g_running.load() || gap_s < 0.25) return;
  std::lock_guard<std::mutex> l(g.mu);
  Gap x;
  x.at_s = since_start_s();
  x.tick_ms = gap_s * 1000.0;
  if (g.main_gaps.size() < 200) g.main_gaps.push_back(x);
}

void note_applet(int hook, int value) {
  if (!g_running.load()) return;
  std::lock_guard<std::mutex> l(g.mu);
  char b[120];
  std::snprintf(b, sizeof b, "applet at=%.2f s hook=%d value=%d", since_start_s(), hook, value);
  if (g.applet.size() < 200) g.applet.push_back(b);
}

int bound_port() { return g_bound.load(); }
int probes_answered() { return g_answered.load(); }

}  // namespace blt2::switch_host::lansrv_spike
