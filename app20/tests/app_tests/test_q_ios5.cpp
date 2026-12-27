// app20/tests/app_tests/test_q_ios5.cpp -- [3.7 Q-IOS5] LAN rooms on a network wider than a /24 (docs/v37/Q-IOS5.md): the netmask arithmetic,
// the sweep's order, pace and limit, the choice of the interface, and the prober against UDP responders on 127.0.0.1 that play devices in
// other /24s of one /20 (BLT2_LAN_PROBE_TEST, app/lan_discovery.cpp: no packet leaves this computer).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "app/app_api.h"
#include "app/net_sock.h"
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;
using net::LanIf;

namespace {

uint32_t ip4(const char* s) {
  uint32_t v = 0;
  net::parse_ipv4(s, v);
  return v;
}
LanIf lan_of(const char* ip, int prefix, const char* name = "en0", bool lan = true) {
  LanIf i;
  i.name = name;
  i.ip = ip4(ip);
  i.mask = prefix == 0 ? 0 : ~uint32_t(0) << (32 - prefix);
  i.lan = lan;
  return i;
}

int port_base() {   // four ports nobody else in a port block uses (tools/portblock.py)
  const char* b = std::getenv("BLT2_PORT_BLOCK");
  const int n = b != nullptr ? std::atoi(b) : 0;
  return n > 0 ? 10000 + 1000 * n + 600 : 42888;
}

struct Responder {   // a LAN server's discovery half on 127.0.0.1:port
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
void set_env(const char* v) {
#if defined(_WIN32)
  _putenv_s("BLT2_LAN_PROBE_TEST", v);
#else
  setenv("BLT2_LAN_PROBE_TEST", v, 1);
#endif
}
struct ProbeEnv {
  explicit ProbeEnv(const std::string& v) {
    const char* o = std::getenv("BLT2_LAN_PROBE_TEST");
    old_ = o != nullptr ? o : "";
    set_env(v.c_str());
  }
  ~ProbeEnv() { set_env(old_.c_str()); }
  std::string old_;
};
double until(double max_s, const std::function<bool()>& f) {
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

TEST(qios5_every_mask_from_16_to_30_is_swept_inside_itself) {
  for (int prefix = 16; prefix <= 30; ++prefix) {
    const uint32_t mask = ~uint32_t(0) << (32 - prefix), base = ip4("10.77.240.0") & mask, top = base | ~mask;
    for (const uint32_t own : {base + 1, top - 1, base + (top - base) / 2}) {   // the first, the last and a middle address of the network
      LanIf n;
      n.ip = own;
      n.mask = mask;
      CHECK_EQ(n.prefix(), prefix);
      CHECK_EQ(n.broadcast(), top);
      CHECK(!net::lan_host(n, base) && !net::lan_host(n, top) && net::lan_host(n, own));
      const auto blocks = net::sweep_blocks(n);
      CHECK_EQ(blocks[0], own >> 8);
      const size_t want = prefix >= 24 ? 1u : std::min<size_t>(net::kSweepBlocks, size_t(1) << (24 - prefix));
      CHECK_EQ(blocks.size(), want);
      CHECK_EQ(std::set<uint32_t>(blocks.begin(), blocks.end()).size(), want);
      size_t at = 0;
      bool round = false;
      std::set<uint32_t> asked;
      int probes = 0;
      while (!round && probes < 200) {
        const auto f = net::far_slice(n, &at, &round, false);
        ++probes;
        CHECK(f.size() <= 128);   // the pace
        for (const uint32_t ip : f) {
          CHECK(net::lan_host(n, ip));   // never the network's own address, its broadcast or another network
          CHECK(!(ip >> 8 == own >> 8 && (ip & 255) >= 1 && (ip & 255) <= 254));   // the own /24 has its own slices
          CHECK(asked.insert(ip).second);   // once a round
        }
        if (f.empty()) break;
      }
      if (prefix >= 24) {
        CHECK(asked.empty());   // a home network: nothing new is sent
        continue;
      }
      for (const uint32_t b : blocks)   // everything of the blocks, but the own /24 and the two that are no hosts
        for (uint32_t h = 0; h < 256; ++h) {
          const uint32_t ip = b << 8 | h;
          if (net::lan_host(n, ip) && !(b == own >> 8 && h >= 1 && h <= 254)) CHECK(asked.count(ip) == 1);
        }
      CHECK(probes <= 31);   // 75 s at one probe per 2.5 s
      CHECK(net::far_slice(n, &at, &round, false).size() == 128);   // [3.7 Q-CILA2 H-458] the same pace after the first round (was 64)
    }
  }
  const auto near = net::sweep_blocks(lan_of("10.20.5.9", 20));   // the nearest first: 5, 6, 4, 7, 3 ...
  CHECK(near[1] == (ip4("10.20.6.0") >> 8) && near[2] == (ip4("10.20.4.0") >> 8));
  size_t at = 0;
  bool round = false;
  const auto whole = net::far_slice(lan_of("10.20.5.9", 20), &at, &round, true);   // the router's usual places come with the list's opening
  CHECK(std::count(whole.begin(), whole.end(), ip4("10.20.0.1")) == 1 && std::count(whole.begin(), whole.end(), ip4("10.20.15.254")) == 1);
}

// [3.7 Q-CILA2 H-458] the list is already up when a room opens (the owner's iPad and Mac in a /20, 22 Dec: 107 s): whenever it opens, its address is
// asked within one round of 75 s. At half the pace in the later rounds the worst case was 150 s.
TEST(qcila2_a_room_opened_later_waits_one_round_at_most) {
  const LanIf n = lan_of("10.20.3.58", 20);
  const uint32_t room = ip4("10.20.1.38");
  size_t at = 0;
  bool round = false;
  int since = 0, worst = 0, first = -1;
  for (int probe = 0; probe < 400; ++probe) {   // the list stays up for 1000 s
    const auto f = net::far_slice(n, &at, &round, probe == 0);
    ++since;
    if (std::find(f.begin(), f.end(), room) == f.end()) continue;
    if (first < 0) first = probe;
    else worst = std::max(worst, since);
    since = 0;
  }
  CHECK_EQ(first, 6);     // a cold start: 6 probes of 2.5 s after the first, the ~15 s seen three times
  CHECK(worst > 0 && worst <= 31);
}

TEST(qios5_the_wifi_is_chosen_not_the_vpn_or_a_virtual_machine) {
  const LanIf wifi = lan_of("10.20.5.9", 20), vpn = lan_of("10.8.0.2", 32, "utun4", false), vm = lan_of("10.211.55.2", 24, "bridge100"),
              vm2 = lan_of("192.168.64.1", 24, "vmnet8"), hot = lan_of("172.20.10.1", 28, "bridge100");
  CHECK_EQ(net::pick_lan_if({vm, vpn, wifi}, wifi.ip).ip, wifi.ip);
  const LanIf a = net::pick_lan_if({vm, vm2, vpn, wifi}, vpn.ip);   // the VPN has the default route
  CHECK(a.ip == wifi.ip && a.prefix() == 20);
  CHECK(net::pick_lan_if({hot}, hot.ip).prefix() == 28);   // an iPhone's own hotspot is its LAN
  const LanIf g = net::pick_lan_if({vpn, vm}, vpn.ip);     // nothing better: a guess, as before
  CHECK(g.ip == vpn.ip && g.mask == 0);
  CHECK(net::pick_lan_if({}, wifi.ip).mask == 0);
  for (const LanIf& i : net::lan_interfaces()) CHECK(i.ip != 0 && (i.ip >> 24) != 127);   // reads only
}

TEST(qios5_a_room_in_another_24_of_a_20_is_found_and_stays) {
  if (kLiveChannel) return;
  const int p = port_base(), q = p + 1, r = p + 2;
  Responder far(q), near(r);   // devices that hear no broadcast: at the far end of the network, and in the neighbouring /24
  CHECK(far.ok && near.ok);
  ProbeEnv env("ip=10.20.5.9,mask=20,loop=off,bcast=drop,peer=10.20.14.77:" + std::to_string(q) + ",peer=10.20.6.200:" + std::to_string(r));
  RoomsClient cl;
  for (const Os os : {Os::MacOs, Os::IOS}) {
    Plat plat(os);
    auto lan = make_lan_discovery(cl, plat);
    lan->start("127.0.0.1", p);
    lan->set_enabled(true);
    const double tn = until(20, [&] { return has(*lan, r); });
    const double tf = until(80, [&] { return has(*lan, q); });
    std::fprintf(stderr, "qios5: /20, %s: the neighbouring /24's room after %.1f s, another end's %.1f s later\n", os == Os::IOS ? "iOS" : "Mac", tn, tf);
    CHECK(tn >= 0 && tn < 12);
    CHECK(tf >= 0 && tn + tf < 80);
    int gone = 0;   // once found, asked in every probe
    for (int i = 0; i < 50; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      if (!has(*lan, q) || !has(*lan, r)) ++gone;
    }
    CHECK_EQ(gone, 0);
  }
}

TEST(qios5_nobody_answering_is_no_permission_card_and_a_real_refusal_is) {
  if (kLiveChannel) return;
  const int p = port_base() + 3;
  RoomsClient cl;
  auto hint_after = [&](Os os, const std::string& env, double secs) {
    ProbeEnv e(env);
    Plat plat(os);
    auto lan = make_lan_discovery(cl, plat);
    lan->start("127.0.0.1", p);
    lan->set_enabled(true);
    return until(secs, [&] { return lan->snapshot().hint.has_value(); }) >= 0;
  };
  // an empty /24 of a /20: every address of it refuses (no ARP answer), the router far away answers
  CHECK(!hint_after(Os::IOS, "ip=10.20.5.9,mask=20,loop=off,bcast=eperm,alone,gw=10.20.0.1", 9));
  CHECK(!hint_after(Os::MacOs, "ip=10.20.5.9,mask=20,loop=off,bcast=drop,alone", 6));
  // an unknown netmask: the .255 of the own /24 is only a guess
  CHECK(!hint_after(Os::MacOs, "ip=10.20.5.9,mask=0,loop=off,bcast=drop,alone", 6));
  for (const Os os : {Os::MacOs, Os::IOS})   // the permission is missing: nothing but loopback goes out
    for (const char* m : {"16", "20", "24", "28", "0"})
      CHECK(hint_after(os, std::string("ip=10.20.5.9,loop=off,denied,mask=") + m, 9));
}
