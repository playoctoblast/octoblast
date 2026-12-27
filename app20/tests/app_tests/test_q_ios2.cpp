// app20/tests/app_tests/test_q_ios2.cpp -- [3.7 Q-IOS2] LAN discovery without broadcast (docs/v37/Q-IOS2.md): the prober against small
// UDP responders on 127.0.0.1, through BLT2_LAN_PROBE_TEST (app/lan_discovery.cpp), so no packet leaves this computer. Plus the iOS card
// and the iOS address choice.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <thread>

#include "app/app_api.h"
#include "app/json.h"
#include "app/net_sock.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

namespace {

int port_base() {   // the voice tests' band of the job's port block, else a high band of its own
  const char* b = std::getenv("BLT2_PORT_BLOCK");
  const int n = b != nullptr ? std::atoi(b) : 0;
  return n > 0 ? 10000 + 1000 * n + 880 : 42880;
}

// a LAN server's discovery half: answers every probe on 127.0.0.1:port
struct Responder {
  explicit Responder(int port) : port_(port) {
    net::IoErr e;
    s_ = net::udp_socket(false, &e, static_cast<uint16_t>(port));
    ok = s_ != net::kBadSock;
    if (ok) t_ = std::thread([this] { run(); });
  }
  ~Responder() {
    stop_ = true;
    if (t_.joinable()) t_.join();
    if (ok) net::close_sock(s_);
  }
  void run() {
    char buf[256];
    while (!stop_) {
      net::V4 from;
      net::IoErr e;
      const int n = net::udp_recv(s_, buf, sizeof buf, &from, 50, &e);
      if (n <= 0) continue;
      const std::string m(buf, size_t(n));
      const auto sp = m.find(' ');
      if (sp == std::string::npos) continue;
      ++probes;
      net::udp_send(s_, from, "{\"v\":2,\"nonce\":\"" + m.substr(sp + 1) + "\",\"lobby\":" + std::to_string(port_) + ",\"relay\":" + std::to_string(port_) + ",\"proto\":4}", &e);
    }
  }
  std::atomic<int> probes{0};
  bool ok = false;

 private:
  int port_;
  net::sock_t s_ = net::kBadSock;
  std::atomic<bool> stop_{false};
  std::thread t_;
};

struct RoomsClient final : LobbyClient {
  LobbyResult request(const std::string&, int, const ClientRequest&, int) override {
    LobbyResult r;
    r.ok = true;
    r.response.kind = ServerResponse::Kind::RoomList;
    return r;
  }
};

struct Plat final : PlatformServices {
  explicit Plat(Os o) : o_(o) {}
  Os os() const override { return o_; }
  double now_s() const override { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
  std::string local_ip() const override { return "127.0.0.1"; }
  void open_folder(const std::string&) override {}
  void open_fix(FixKind) override {}
  void set_clipboard(const std::string&) override {}
  std::string display_path(const std::string& p) const override { return p; }
  Os o_;
};

struct ProbeEnv {   // [3.7 Q-IOS4] A-142: the old value comes back (a whole run keeps its discovery hook; nothing leaves this machine)
  explicit ProbeEnv(const std::string& v) {
    const char* old = std::getenv("BLT2_LAN_PROBE_TEST");
    had_ = old != nullptr;
    if (had_) old_ = old;
#if defined(_WIN32)
    _putenv_s("BLT2_LAN_PROBE_TEST", v.c_str());
#else
    setenv("BLT2_LAN_PROBE_TEST", v.c_str(), 1);
#endif
  }
  ~ProbeEnv() {
#if defined(_WIN32)
    _putenv_s("BLT2_LAN_PROBE_TEST", had_ ? old_.c_str() : "");
#else
    if (had_) setenv("BLT2_LAN_PROBE_TEST", old_.c_str(), 1);
    else unsetenv("BLT2_LAN_PROBE_TEST");
#endif
  }
  bool had_ = false;
  std::string old_;
};

double until(double max_s, const std::function<bool()>& f) {   // seconds until f(), -1 when it never came
  const auto t0 = std::chrono::steady_clock::now();
  for (;;) {
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (f()) return t;
    if (t > max_s) return -1;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}
bool has(const LanDiscovery& d, int port) {
  for (const auto& s : d.snapshot().servers)
    if (s.addr == "127.0.0.1:" + std::to_string(port)) return true;
  return false;
}

}  // namespace

TEST(qios2_sweep_finds_a_room_that_hears_no_broadcast_while_another_is_visible) {
  if (kLiveChannel) return;   // the live app has no test network
  const int p = port_base(), q = p + 1;
  Responder other(q);   // a room that hears the broadcast
  CHECK(other.ok);
  // the last address of the last slice: the longest wait the rule can give
  ProbeEnv env("ip=10.9.8.254,loop=off,bcast=" + std::to_string(q));
  RoomsClient cl;
  Plat plat(Os::MacOs);
  auto lan = make_lan_discovery(cl, plat);
  lan->start("127.0.0.1", p);
  lan->set_enabled(true);
  CHECK(until(5, [&] { return has(*lan, q); }) >= 0);
  std::this_thread::sleep_for(std::chrono::milliseconds(1500));
  CHECK(!has(*lan, p));
  Responder quiet(p);   // the room of a device that hears no broadcast opens now
  CHECK(quiet.ok);
  const double t = until(26, [&] { return has(*lan, p); });
  std::fprintf(stderr, "qios2: a room without broadcast found after %.1f s, another one visible (desktop rule)\n", t);
  CHECK(t >= 0 && t < 14);   // [3.7 Q-CILA1 20SN] slices of 64 on every platform: a full round in 10 s (was 32 and < 24)
  // once found it stays: asked by unicast in every probe, also where no slice of the sweep meets it
  int gone = 0;
  for (int i = 0; i < 55; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    if (!has(*lan, p) || !has(*lan, q)) ++gone;
  }
  CHECK_EQ(gone, 0);
}

TEST(qios2_ios_sweeps_alone_and_a_refused_broadcast_is_no_permission_card) {
  if (kLiveChannel) return;
  const int p = port_base() + 2;
  Responder room(p);
  CHECK(room.ok);
  ProbeEnv env("ip=10.9.8.200,loop=off,bcast=eperm");
  RoomsClient cl;
  Plat plat(Os::IOS);
  auto lan = make_lan_discovery(cl, plat);
  lan->start("127.0.0.1", p);
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  CHECK_EQ(room.probes.load(), 0);   // iOS: no packet before the LAN list opens (I1-3)
  CHECK_EQ(lan->snapshot().probes, uint64_t(0));
  lan->wake();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK_EQ(room.probes.load(), 0);
  lan->set_enabled(true);
  const double t = until(5, [&] { return has(*lan, p); });
  std::fprintf(stderr, "qios2: iOS with the broadcast refused found a room after %.1f s\n", t);
  CHECK(t >= 0 && t < 2);
  CHECK(until(8, [&] { return lan->snapshot().probes >= 3; }) >= 0);
  CHECK(!lan->snapshot().hint.has_value());
  // the Mac reads the same refusal as before
  Plat mac(Os::MacOs);
  auto lan2 = make_lan_discovery(cl, mac);
  lan2->start("127.0.0.1", p);
  lan2->set_enabled(true);
  CHECK(until(5, [&] { return lan2->snapshot().hint.has_value(); }) >= 0);
}

TEST(qios2_ios_permission_hint_after_two_refused_sweeps_and_gone_when_given) {
  if (kLiveChannel) return;
  const int p = port_base() + 3;
  Responder room(p);
  CHECK(room.ok);
  char name[L_tmpnam + 8];
  std::snprintf(name, sizeof name, "qios2_denied_%d.tmp", p);
  FILE* f = std::fopen(name, "wb");
  CHECK(f != nullptr);
  if (f) std::fclose(f);
  {
    ProbeEnv env(std::string("ip=10.9.8.7,loop=off,denied=") + name);
    RoomsClient cl;
    Plat plat(Os::IOS);
    auto lan = make_lan_discovery(cl, plat);
    lan->start("127.0.0.1", p);
    lan->set_enabled(true);
    lan->wake();
    CHECK(until(5, [&] { return lan->snapshot().probes >= 1; }) >= 0);
    CHECK(!lan->snapshot().hint.has_value());   // the system's question may be open
    CHECK(until(6, [&] { return lan->snapshot().hint.has_value(); }) >= 0);
    CHECK(lan->snapshot().hint == NetHint::LocalNetwork);
    CHECK_EQ(room.probes.load(), 0);
    std::remove(name);   // the player gives the permission
    const double t = until(6, [&] { return has(*lan, p) && !lan->snapshot().hint.has_value(); });
    std::fprintf(stderr, "qios2: permission given: room found and hint gone after %.1f s\n", t);
    CHECK(t >= 0);
  }
  std::remove(name);
}

TEST(qios3_ios_own_hotspot_with_nobody_on_it_is_no_permission_card) {
  if (kLiveChannel) return;
  ProbeEnv env("ip=172.20.10.1,denied");   // every send refused, as with no mobile data and an empty hotspot
  RoomsClient cl;
  Plat plat(Os::IOS);
  auto lan = make_lan_discovery(cl, plat);
  lan->start("127.0.0.1", port_base() + 4);
  lan->set_enabled(true);
  CHECK(until(12, [&] { return lan->snapshot().probes >= 4; }) >= 0);
  CHECK(!lan->snapshot().hint.has_value());
}

TEST(qios2_ios_card_and_address) {
  const UiProblem c = make_problem(ProblemCode::LocalNetwork, Os::IOS, "d");
  CHECK(c.fix == FixKind::OpenLocalNetworkSettings);
  CHECK_EQ(c.steps.size(), size_t(2));
  CHECK(c.title.get(Lang::Tr).find("olabilir") != std::string::npos);   // iOS never says no: "may be"
  CHECK_EQ(net::ios_if_kind("en0"), std::string("wlan0"));
  CHECK_EQ(net::ios_if_kind("en5"), std::string("eth5"));
  CHECK_EQ(net::ios_if_kind("bridge100"), std::string("eth100"));
  CHECK_EQ(net::ios_if_kind("pdp_ip0"), std::string("pdp_ip0"));
  CHECK_EQ(net::ios_if_kind("utun3"), std::string("utun3"));
}
