// app20/host/switch/lan_host_switch.cpp -- see lan_host_switch.h (ruling 69 F4, stage 5 commit 7).
#include "lan_host_switch.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#include "inproc.h"   // app20/lansrv: the in-process server

#if defined(__SWITCH__)
#include <switch.h>
#endif
#if !defined(_WIN32)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>   // [3.5 PS4-10] Options::thread_stack
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace blt2::switch_host::lan_host {

namespace {

std::atomic<bool> g_loopback_ok{true};

void logf(const char* fmt, const std::string& a) {
  std::fprintf(stderr, fmt, a.c_str());
  std::fflush(stderr);
}

#if !defined(_WIN32)
// TCP and UDP over 127.0.0.1 with ephemeral ports, non-blocking, at most ~0.5 s each (the F4 S0 spike's loopback check,
// short form): the station's own lobby connection and relay link go there when it works.
bool probe_loopback(std::string* why) {
  bool ok_udp = false, ok_tcp = false;
  {
    const int u = ::socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    socklen_t al = sizeof a;
    if (u >= 0 && ::bind(u, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 &&
        ::getsockname(u, reinterpret_cast<sockaddr*>(&a), &al) == 0) {
      const char msg[] = "lanhost loopback";
      ::sendto(u, msg, sizeof msg, 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
      pollfd p{u, POLLIN, 0};
      char b[64];
      ok_udp = ::poll(&p, 1, 500) == 1 && ::recv(u, b, sizeof b, 0) == static_cast<ssize_t>(sizeof msg) &&
               std::memcmp(b, msg, sizeof msg) == 0;
    }
    if (u >= 0) ::close(u);
  }
  {
    const int l = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7F000001);
    socklen_t al = sizeof a;
    int c = -1;
    if (l >= 0 && ::bind(l, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && ::listen(l, 1) == 0 &&
        ::getsockname(l, reinterpret_cast<sockaddr*>(&a), &al) == 0) {
      c = ::socket(AF_INET, SOCK_STREAM, 0);
      if (c >= 0) {
        const int fl = ::fcntl(c, F_GETFL, 0);
        ::fcntl(c, F_SETFL, fl | O_NONBLOCK);
        ::connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a);   // EINPROGRESS
        pollfd p{l, POLLIN, 0};
        if (::poll(&p, 1, 500) == 1) {
          const int s = ::accept(l, nullptr, nullptr);
          ok_tcp = s >= 0;
          if (s >= 0) ::close(s);
        }
      }
    }
    if (c >= 0) ::close(c);
    if (l >= 0) ::close(l);
  }
  if (why) *why = std::string("udp ") + (ok_udp ? "ok" : "FAILED") + ", tcp " + (ok_tcp ? "ok" : "FAILED");
  return ok_udp && ok_tcp;
}
#else
bool probe_loopback(std::string* why) {
  if (why) *why = "not probed (Windows)";
  return true;
}
#endif

bool lobby_answers(const std::string& host, int port, int timeout_ms) {
  auto client = app::make_tcp_lobby_client();
  app::ClientRequest req;
  req.kind = app::ClientRequest::Kind::ListRooms;
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < end) {
    if (client->request(host + ":" + std::to_string(port), port, req, 0).ok) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  return false;
}

#if defined(__SWITCH__)
constexpr int kServerPrio = 0x2C;   // the main thread's: the relay's rounds are time-critical for every station
constexpr int kWorkerPrio = 0x3B;   // the pthread default: the automatic-L worker and the voice hub yield to it
constexpr size_t kServerStack = 0x80000;

// first call on the automatic-L worker and the voice hub's thread: the server's core, below its priority
void pin_worker(int core) {
  const Result r1 = core >= 0 ? svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core) : 0;
  const Result r2 = svcSetThreadPriority(CUR_THREAD_HANDLE, kWorkerPrio);
  std::fprintf(stderr, "[blt2][switch][lanhost] worker thread on core %u (asked %d, rc 0x%x), prio 0x%X (rc 0x%x)\n",
               unsigned(svcGetCurrentProcessorNumber()), core, unsigned(r1), unsigned(kWorkerPrio), unsigned(r2));
  std::fflush(stderr);
}

struct NxThread {
  Thread t{};
  bool live = false;
  std::function<void()> body;
  static void entry(void* p) { static_cast<NxThread*>(p)->body(); }
};
#endif

#if !defined(_WIN32) && !defined(__SWITCH__)
// [3.5 PS4-10] the server thread as a pthread with an explicit stack (Options::thread_stack): the PS4's libkernel default thread
// stack is not documented, so the console host asks for the Switch's 512 KB. One attribute object per process, never destroyed
// (pthread_attr_destroy is not in the PS4 import list); the size is set again before each create.
struct PosixThread {
  pthread_t t{};
  bool live = false;
  std::function<void()> body;
  static void* entry(void* p) {
    static_cast<PosixThread*>(p)->body();
    return nullptr;
  }
};
bool spawn_posix(const std::shared_ptr<PosixThread>& th, size_t stack, std::function<void()> body) {
  static std::mutex mu;
  static pthread_attr_t attr;
  static bool attr_ok = false;
  std::lock_guard<std::mutex> g(mu);
  if (!attr_ok) attr_ok = pthread_attr_init(&attr) == 0;
  th->body = std::move(body);
  const int rs = attr_ok ? pthread_attr_setstacksize(&attr, stack) : -1;
  const int rc = pthread_create(&th->t, rs == 0 ? &attr : nullptr, &PosixThread::entry, th.get());
  std::fprintf(stderr, "[blt2][switch][lanhost] server thread: pthread, stack %zu B (setstacksize rc %d), create rc %d\n", stack, rs,
               rc);
  std::fflush(stderr);
  th->live = rc == 0;
  return th->live;
}
#endif

class SwitchLanHost final : public app::RelayChild {
 public:
  explicit SwitchLanHost(const Options& o) : opt_(o) {
    std::string why = "skipped";
    loopback_ = !opt_.loopback_probe || probe_loopback(&why);
    g_loopback_ok = loopback_;
    std::fprintf(stderr, "[blt2][switch][lanhost] LAN hosting on (ruling 69 F4, in-process server app20/lansrv); loopback "
                 "probe: %s -> own connection by %s%s; NoSuspend on host: %s; %s\n", why.c_str(),
                 opt_.force_ip ? "the console's IP" : (loopback_ ? "127.0.0.1" : "the console's IP"),
                 opt_.force_ip ? " (token lanhostip)" : "", opt_.no_suspend ? "yes (token lanhostnosusp)" : "no",
                 opt_.build_note.c_str());
    std::fflush(stderr);
#if defined(__SWITCH__)
    appletHook(&cookie_, &SwitchLanHost::on_applet, this);
    hooked_ = true;
#endif
  }
  ~SwitchLanHost() override {
    stop();
#if defined(__SWITCH__)
    if (hooked_) appletUnhook(&cookie_);
    if (csrng_) csrngExit();
#endif
  }

  bool available() const override { return true; }

  std::string connect_host() const override {
    if (opt_.force_ip || !loopback_) {
      const std::string ip = app::detect_local_ip();
      if (!ip.empty()) return ip;
    }
    return "127.0.0.1";
  }

  bool ensure_local_server(const app::RelayChildOptions& opt, const std::function<void(const std::string&)>& log,
                           std::string* error) override {
    std::lock_guard<std::mutex> g(mu_);
    auto say = [&](const std::string& l) {
      if (log) log(l);
      logf("[blt2][switch][lanhost] %s\n", l);
    };
    const bool want_ldn = opt_.ldn && opt_.ldn->wanted();   // [v3.1 LDN-7] the selector's choice for this server
    if (srv_.running() && srv_.port() == opt.port && want_ldn == ldn_on_) {
      say("[server] uygulama ici LAN sunucusu zaten calisiyor (port " + std::to_string(opt.port) + "), yeniden kullaniliyor");
      return true;
    }
    if (srv_.running()) stop_locked();
    ldn_on_ = want_ldn;
#if defined(__SWITCH__)
    if (!csrng_) {
      const Result rc = csrngInitialize();
      csrng_ = R_SUCCEEDED(rc);
      std::fprintf(stderr, "[blt2][switch][lanhost] csrngInitialize rc=0x%x%s\n", unsigned(rc),
                   csrng_ ? "" : " (tokens and tickets come from randomGet instead)");
    }
#endif
    lansrv::InProcSpec sp;
    sp.port = static_cast<uint16_t>(opt.port);
    sp.bind_ip = opt_.bind_ip;
    sp.advertise_ip = opt.advertise_ip;
    sp.idle_exit_s = opt.idle_exit_secs;
    sp.party = true;           // relay_child.cpp always passes --party on
    sp.hostmig = opt.hostmig;  // "on" | "off" = --k1 on --hostmig X; "" = the TEST defaults
    sp.takeover = opt.takeover;   // [BOT-2] relay_child.cpp's `--takeover on` (BLT2_TAKEOVER with the match return)
    sp.seed = opt.rejoin && opt.seed;   // [DURUM-YOLLAR] relay_child.cpp's `--seed on` (ruling 288)
    // [3.7 P-YEREL-LANSRV] relay_child.cpp's `--replays on --replay-dir <data>/lan_replays`: the room's finished matches are
    // recorded for the host's "Sunucuya gönder" (Tekrarlar); the device limits are InProcSpec's (100 files / 256 MiB / 90 days)
    if (opt.rejoin) sp.replay_dir = opt.replay_dir;
    sp.voice = true;
    sp.console_caps = true;    // RR-4 / R5 sizes (lansrv/src/inproc.cpp)
    sp.voice_talkers = opt_.voice_talkers;   // [v3.1 VOICE8] 4 = the 3.0 sizes; 7: the room cap, queue and send budget grow
    sp.cost_log_s = 30;        // C3: the server thread's CPU per datagram on the console (R-7, relay_cost), in app20.log
    sp.log = [](const std::string& l) { logf("[blt2][switch][lanhost] %s\n", l); };
#if defined(__SWITCH__)
    // libnx's wall clock is boot time + the system tick (newlib.o __syscall_gettod_r), so it cannot show a sleep the tick
    // missed; the time service's standard steady clock (RTC based, seconds) keeps counting through sleep
    sp.sleep_clock_us = []() -> uint64_t {
      TimeSteadyClockTimePoint tp{};
      if (R_SUCCEEDED(timeGetStandardSteadyClockTimePoint(&tp)) && tp.time_point > 0) {
        return static_cast<uint64_t>(tp.time_point) * 1000000u;
      }
      // [3.5 CILA-SWNET LR-3 / NR-3] no time service: the tick (no extra detection). Said once, so a console log shows that a
      // sleep the tick does not count would go unseen on this run (it never answered so on any console so far)
      static std::atomic<bool> said{false};
      if (!said.exchange(true)) {
        std::fprintf(stderr, "[blt2][switch][lanhost] the steady clock did not answer: sleep is judged by the system tick only\n");
        std::fflush(stderr);
      }
      return armTicksToNs(armGetSystemTick()) / 1000u;
    };
    // the calling (server) thread's own run time: ticks spent on it, all cores ([13.0.0+] id 25, older firmware the
    // deprecated id); 0 when neither answers (the cost line then shows 0 ms)
    sp.thread_cpu_us = []() -> uint64_t {
      u64 t = 0;
      if (R_FAILED(svcGetInfo(&t, InfoType_ThreadTickCount, CUR_THREAD_HANDLE, ~0ull)) &&
          R_FAILED(svcGetInfo(&t, InfoType_ThreadTickCountDeprecated, CUR_THREAD_HANDLE, ~0ull))) {
        return 0;
      }
      return armTicksToNs(t) / 1000u;
    };
#endif
    if (ldn_on_) {   // [v3.1 LDN-5] the LDN network before any socket of the server (CreateNetwork drops Wi-Fi)
      std::string ip, e;
      if (!opt_.ldn->open(opt.port, &ip, &e)) {
        say("[server] Lokal oyun agi kurulamadi / the local play network did not come up: " + e);   // [3.5 L7T-1b] ruling 145's words
        if (error) *error = e;
        return false;
      }
      sp.advertise_ip = ip;     // the LDN address, never the 8.8.8.8 trick (V31_LDN_PLAN §5, §6 point 4)
      sp.hostmig = "off";       // K1 on, host migration off: the host is the access point (plan §2)
      // [3.7 Y-LANESIT] LDN-KATIL-DURUM (H-411): "Katıl / Yerine geç" and the round-start state stay as above (opt.takeover,
      // opt.rejoin && opt.seed): since 3.5 SEY-10 / 3.6 the Switch has the spectator link and takes the state, so a Switch
      // newcomer or a returning Switch rebuilds the match like any station (ruling 288); the advert carries the take seats
      // (ldn_advert.h) and the LDN lobby client connects for SpectateRoom / RejoinRoom (ldn_discovery.h)
      sp.idle_exit_s = std::min(sp.idle_exit_s, kLdnIdleExitS);
    }
    lansrv::InProcServer::ThreadOps ops;
#if defined(__SWITCH__)
    const int core = opt_.core;
    sp.worker_thread_start = [core]() { pin_worker(core); };
    auto th = std::make_shared<NxThread>();
    ops.spawn = [th, core](std::function<void()> body) {
      th->body = std::move(body);
      Result rc = threadCreate(&th->t, &NxThread::entry, th.get(), nullptr, kServerStack, kServerPrio, core);
      if (R_FAILED(rc)) rc = threadCreate(&th->t, &NxThread::entry, th.get(), nullptr, kServerStack, kServerPrio, -2);
      if (R_FAILED(rc)) return false;
      if (R_FAILED(threadStart(&th->t))) {
        threadClose(&th->t);
        return false;
      }
      th->live = true;
      return true;
    };
    ops.join = [th]() {
      if (!th->live) return;
      threadWaitForExit(&th->t);
      threadClose(&th->t);
      th->live = false;
    };
#elif !defined(_WIN32)
    if (opt_.thread_stack > 0) {   // [3.5 PS4-10]
      auto th = std::make_shared<PosixThread>();
      const size_t stack = opt_.thread_stack;
      ops.spawn = [th, stack](std::function<void()> body) { return spawn_posix(th, stack, std::move(body)); };
      ops.join = [th]() {
        if (!th->live) return;
        pthread_join(th->t, nullptr);
        th->live = false;
      };
    }
#endif
    std::string err;
    if (!srv_.start(sp, ops, &err)) {
      say("[server] uygulama ici LAN sunucusu baslamadi: " + err);
      if (error) *error = err;
      if (ldn_on_) opt_.ldn->closed();   // [v3.1 LDN-5]
      return false;
    }
    // the station's own lobby connection must reach it (the app's CreateRoom goes to connect_host():port next)
    const std::string host = connect_host();
    if (!lobby_answers(host, opt.port, 4000)) {
      say("[server] uygulama ici LAN sunucusu " + host + ":" + std::to_string(opt.port) + " uzerinden yanit vermiyor");
      stop_locked();
      if (error) {
        *error = "LAN sunucusu yanit vermiyor / the LAN server is not answering on " + host + ":" + std::to_string(opt.port) +
                 (host == "127.0.0.1" ? " (NRO adina lanhostip ekleyin / add the lanhostip token)" : "");
      }
      return false;
    }
#if defined(__SWITCH__)
    if (opt_.no_suspend && !nosusp_) {
      const Result rc = appletSetFocusHandlingMode(AppletFocusHandlingMode_NoSuspend);
      nosusp_ = R_SUCCEEDED(rc);
      std::fprintf(stderr, "[blt2][switch][lanhost] focus mode NoSuspend (token lanhostnosusp): rc=0x%x\n", unsigned(rc));
    }
#endif
    if (ldn_on_) opt_.ldn->started(opt.port, [this] { return srv_.running(); });   // [v3.1 LDN-5] the advertise data
    say("[server] uygulama ici LAN sunucusu (lansrv) baslatildi: " + srv_.describe() + "; own connection " + host +
        (ldn_on_ ? "; LDN (ldnlan)" : ""));
    return true;
  }

  bool running() const override { return srv_.running(); }

  void stop() override {
    std::lock_guard<std::mutex> g(mu_);
    stop_locked();
  }

 private:
  void stop_locked() {
    const bool was = srv_.running();
    srv_.stop();
    if (ldn_on_) opt_.ldn->closed();   // [v3.1 LDN-5] after the server: DestroyNetwork -> CloseAccessPoint -> ldnExit
    const lansrv::ServerStats st = srv_.stats();   // the final counters (the loop has ended)
#if defined(__SWITCH__)
    if (nosusp_) {
      const Result rc = appletSetFocusHandlingMode(AppletFocusHandlingMode_SuspendHomeSleep);
      std::fprintf(stderr, "[blt2][switch][lanhost] focus mode back to SuspendHomeSleep: rc=0x%x\n", unsigned(rc));
      nosusp_ = false;
    }
#endif
    if (was) {
      std::fprintf(stderr, "[blt2][switch][lanhost] server stopped: requests %llu, udp rx %llu tx %llu, discovery %llu, "
                   "pauses %llu (%llu moved rooms), socket recreations %llu, failures %llu\n",
                   (unsigned long long)st.requests, (unsigned long long)st.udp_rx, (unsigned long long)st.udp_tx,
                   (unsigned long long)st.discovery_replies, (unsigned long long)st.suspensions,
                   (unsigned long long)st.rooms_moved, (unsigned long long)st.socket_recreations,
                   (unsigned long long)st.socket_failures);
      std::fflush(stderr);
    }
  }

#if defined(__SWITCH__)
  // the main thread (appletMainLoop): logged only. The server judges a pause by its own clocks (the tick for HOME, the
  // steady clock for sleep); a resume message is not proof of a long pause (it may follow a short HOME as well)
  static void on_applet(AppletHookType hook, void* param) {
    auto* self = static_cast<SwitchLanHost*>(param);
    if (hook == AppletHookType_OnResume && self->srv_.running()) {
      std::fprintf(stderr, "[blt2][switch][lanhost] applet resume message while hosting\n");
    } else if (hook == AppletHookType_OnFocusState && self->nosusp_) {
      std::fprintf(stderr, "[blt2][switch][lanhost] focus state %d while hosting with NoSuspend\n", int(appletGetFocusState()));
    }
  }
  AppletHookCookie cookie_{};
  bool hooked_ = false;
  bool csrng_ = false;
  bool nosusp_ = false;
#endif
  Options opt_;
  bool ldn_on_ = false;   // [v3.1 LDN-7] the running (or last) server is an LDN one (LdnHooks::wanted() at its start)
  bool loopback_ = true;
  std::mutex mu_;
  lansrv::InProcServer srv_;
};

}  // namespace

std::unique_ptr<app::RelayChild> make_relay_child(const Options& o) { return std::make_unique<SwitchLanHost>(o); }

bool loopback_works() { return g_loopback_ok.load(); }

}  // namespace blt2::switch_host::lan_host
