// app20/app/lan_discovery.cpp -- LAN discovery V2 on a background thread (owner: track C).
//
// launcher/src/net.rs spawn_prober / probe_once / discover_at / smooth_rtt, one-to-one:
//  * every ~2.5 s while enabled (or at once on wake): broadcast 255.255.255.255, the /24 subnet broadcast and
//    127.0.0.1 with "BLT2_DISCOVER_V2 <nonce>";
//  * [3.7 Q-IOS2] a /24 unicast sweep, whether another room is visible or not: an iPhone or iPad hears no broadcast (Apple's multicast
//    entitlement needs a paid account), so its room is found by unicast alone. All 254 addresses when the list opens, then a slice per
//    probe (32: a full round every 20 s, the load the empty list always had, without its burst; on iOS 64, 10 s: its own broadcasts do
//    not go out either; [3.7 Q-CILA1 20SN] 64 on every platform now: a phone's room shows within ~10 s, not ~20 s, also while another
//    room is in the list; 26 packets a second). A server seen in the last minute is asked by unicast in every probe, so it does not blink between two rounds;
//  * [3.7 Q-IOS5] the network is the interface's own (net::lan_interfaces: its netmask and broadcast; the Wi-Fi's also while a VPN has the
//    default route), not the /24 of our address. A home /24 is asked exactly as above. On a wider one (a /20) the directed broadcast
//    reaches everyone who hears broadcasts, and besides the own /24 as above the other addresses are swept in slices, the nearest /24s first
//    (net::sweep_blocks: at most 4096 addresses): 128 per probe (51 a second). A room in a neighbouring /24
//    shows within about 10 s, one at the far end of a /20 within about 75 s, also when it opens while the list is already up [3.7 Q-CILA2 H-458]; nothing is swept while the LAN list is closed. Where the
//    netmask is not known (PS4) the /24 is a guess, as before;
//  * replies: JSON {"v":2,"nonce":..,"lobby":p,"relay":p,"proto":n}; the server's address is the packet's
//    source IP (multi-NIC fix); our own server answering on loopback and on the LAN address is kept once
//    (loopback, which needs no Local Network permission);
//  * only failing BROADCAST sends count as "no Local Network permission / AP isolation" (an absent sweep
//    target answers EHOSTUNREACH too), [3.7 Q-IOS5] and only when every one of them failed; a guessed subnet broadcast is an ordinary address
//    on a wider network and says nothing. [3.7 Q-IOS2] On iOS a refused broadcast says nothing; there the hint is a whole sweep whose every
//    send was refused, twice in a row, on a wide network with the other slices and the router's usual places in it (the system's question may still be open at the first), and a send that goes out ends it. iOS sends
//    no packet before the LAN list is opened: the first one makes the system ask its question;
//  * then ListRooms on each server, RTT = half the request time, smoothed 0.7/0.3; servers seen in the last
//    8 s are kept (one lost probe is not "gone").
// Windows: the probe sockets have SIO_UDP_CONNRESET off (net_sock udp_socket), and ICMP-reset receive errors
// are skipped (transient_recv_error).
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "app/app_api.h"
#include "app/internal.h"
#include "app/json.h"
#include "app/net_sock.h"

namespace blt2::app {

namespace {

std::string make_nonce() {
  const auto t = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  static std::atomic<uint32_t> counter{0};
  char buf[48];
  // net.rs: format!("{:x}{:x}", nanos as u64, pid).take(16); a counter stands in for the pid so two probes of one
  // process in the same nanosecond still differ
  std::snprintf(buf, sizeof buf, "%llx%x", static_cast<unsigned long long>(t), static_cast<unsigned>(++counter));
  return std::string(buf).substr(0, 16);
}

bool parse_target(const std::string& target, net::V4& out) {
  const auto c = target.rfind(':');
  if (c == std::string::npos) return false;
  if (!net::parse_ipv4(target.substr(0, c), out.ip)) return false;
  const std::string p = target.substr(c + 1);
  if (p.empty() || p.size() > 5) return false;
  long v = 0;
  for (char ch : p) {
    if (ch < '0' || ch > '9') return false;
    v = v * 10 + (ch - '0');
  }
  if (v > 65535) return false;
  out.port = static_cast<uint16_t>(v);
  return true;
}

struct Found {
  std::string addr;
  int relay = 0;
  int proto = 0;
};

struct ProbeResult {
  std::vector<Found> found;
  std::optional<std::pair<NetHint, std::string>> hint;
  int refused = 0;            // [3.7 Q-IOS2] sweep sends refused as without the permission
  bool all_refused = false;   // every one of them
};

constexpr size_t kMaxFound = 16;   // LAN servers asked per probe

// [3.7 Q-IOS2] TEST channel only: BLT2_LAN_PROBE_TEST=ip=A.B.C.D[,bcast=drop|eperm|PORT][,loop=off][,denied] keeps every probe on this
// computer and plays a network that the simulator does not have. ip = this device's pretended address; a sweep send to it goes to 127.0.0.1,
// every other address swallows its packet; bcast: a broadcast is swallowed, refused, or heard by a server on 127.0.0.1:PORT; loop=off: the
// loopback probe is swallowed; mask=N: the pretended netmask (24); peer=A.B.C.D:PORT: a server there is on 127.0.0.1:PORT (several), and only there; alone: an
// address with nobody refuses its packet, as after a failed ARP, but the ones named by gw=A.B.C.D; denied (or a file named by denied=PATH, while it exists): every send but loopback's is refused.
struct NetTest {
  bool on = false, loop = true, denied = false;
  std::string ip, denied_file, gw;
  int mask = 24;
  bool alone = false;
  std::vector<std::pair<std::string, int>> peers;
  int bcast = 0;   // 0 drop, -1 EPERM, else the port on 127.0.0.1
};
NetTest net_test_from_env() {
  NetTest t;
  if (kLiveChannel) return t;
  const char* v = std::getenv("BLT2_LAN_PROBE_TEST");
  if (v == nullptr || *v == '\0') return t;
  const std::string s = std::string(v) + ",";
  for (size_t i = 0; i < s.size();) {
    const size_t j = s.find(',', i);
    const std::string k = s.substr(i, j - i);
    i = j + 1;
    if (k.rfind("ip=", 0) == 0) t.ip = k.substr(3);
    else if (k == "bcast=eperm") t.bcast = -1;
    else if (k.rfind("bcast=", 0) == 0) t.bcast = std::atoi(k.c_str() + 6);
    else if (k == "loop=off") t.loop = false;
    else if (k == "alone") t.alone = true;
    else if (k.rfind("gw=", 0) == 0) t.gw = k.substr(3);
    else if (k.rfind("mask=", 0) == 0) t.mask = std::clamp(std::atoi(k.c_str() + 5), 0, 32);
    else if (k.rfind("peer=", 0) == 0 && k.rfind(':') != std::string::npos) t.peers.emplace_back(k.substr(5, k.rfind(':') - 5), std::atoi(k.c_str() + k.rfind(':') + 1));
    else if (k == "denied") t.denied = true;
    else if (k.rfind("denied=", 0) == 0) t.denied_file = k.substr(7);
  }
  uint32_t ip = 0;
  t.on = net::parse_ipv4(t.ip, ip);
  return t;
}
bool file_there(const std::string& p) {
  FILE* f = p.empty() ? nullptr : std::fopen(p.c_str(), "rb");
  if (f != nullptr) std::fclose(f);
  return f != nullptr;
}

struct ProbeTarget {
  std::string addr;   // "ip:port"
  bool broadcast = false;
  bool judged = false;   // its refusal can mean a missing permission (iOS: a sweep address that is not this device's own; else a real broadcast)
  bool known = false;    // a server seen lately
};

bool send_probe(net::sock_t sock, net::V4 to, const ProbeTarget& t, const std::string& msg, const NetTest& nt, net::IoErr* se) {
  if (nt.on) {
    const bool loop = (to.ip >> 24) == 127;
    if (loop && !nt.loop && !t.known) return true;
    if (!loop && (nt.denied || file_there(nt.denied_file))) {
      se->os_error = 65;   // EHOSTUNREACH, what iOS and macOS answer without the permission
      return false;
    }
    if (t.broadcast) {
      if (nt.bcast < 0) se->os_error = 1;   // EPERM
      if (nt.bcast <= 0 || t.addr.compare(0, 4, "255.") != 0) return nt.bcast >= 0;
      to.port = static_cast<uint16_t>(nt.bcast);
    } else if (const std::string a = t.addr.substr(0, t.addr.rfind(':')); !loop && (a != nt.ip || !nt.peers.empty())) {
      const auto p = std::find_if(nt.peers.begin(), nt.peers.end(), [&](const auto& x) { return x.first == a; });
      if (p == nt.peers.end()) {
        if (nt.alone && a != nt.gw) se->os_error = 65;
        return !nt.alone || a == nt.gw;
      }
      to.port = static_cast<uint16_t>(p->second);
    }
    net::parse_ipv4("127.0.0.1", to.ip);
  }
  return net::udp_send(sock, to, msg, se);
}

struct ProbePlan {
  net::LanIf net;                    // [3.7 Q-IOS5] our address and its netmask (0 = the /24 is a guess); ip 0 = no local network
  int from = 1, count = 0;           // the own /24's addresses: `count` from `from`, wrapping at 254
  std::vector<uint32_t> far;         // [3.7 Q-IOS5] addresses outside it
  std::vector<std::string> known;    // servers seen lately ("ip:port"), asked by unicast
  bool ios = false;
};

ProbeResult probe_once(const std::string& local_ip, int port, const ProbePlan& plan, const NetTest& nt) {
  ProbeResult out;
  net::IoErr e;
  const net::sock_t sock = net::udp_socket(true, &e);
  if (sock == net::kBadSock) return out;
  const std::string nonce = make_nonce();
  const std::string msg = std::string(kDiscoveryMagicV2) + " " + nonce;
  std::vector<ProbeTarget> targets = {{"255.255.255.255:" + std::to_string(port), true, true}, {"127.0.0.1:" + std::to_string(port), false}};
  if (plan.net.ip != 0) {
    net::LanIf n = plan.net;
    const bool guess = n.mask == 0;
    if (guess) n.mask = 0xFFFFFF00u;
    auto add = [&](uint32_t ip, bool broadcast) {
      targets.push_back({net::V4{ip, static_cast<uint16_t>(port)}.str(), broadcast, broadcast ? !guess : ip != n.ip});
    };
    add(n.broadcast(), true);
    for (int k = 0; k < plan.count; ++k) {
      const uint32_t ip = (n.ip & 0xFFFFFF00u) | uint32_t((plan.from - 1 + k) % 254 + 1);
      if (net::lan_host(n, ip)) add(ip, false);
    }
    for (const uint32_t ip : plan.far) add(ip, false);
  }
  for (const auto& k : plan.known) {
    const auto t = std::find_if(targets.begin(), targets.end(), [&](const ProbeTarget& x) { return x.addr == k; });
    if (t != targets.end()) t->known = true;
    else targets.push_back({k, false, false, true});
  }
  int judged = 0, broadcasts = 0, broadcasts_refused = 0;
  std::pair<NetHint, std::string> refused;
  for (const auto& t : targets) {
    net::V4 to;
    if (!parse_target(t.addr, to)) continue;
    net::IoErr se;
    if (t.judged && !t.broadcast) ++judged;
    if (t.broadcast) ++broadcasts;
    if (!send_probe(sock, to, t, msg, nt, &se)) {
      const NetHint h = classify_io(se.os_error, se.timed_out);
      if (h != NetHint::LocalNetwork) continue;
      if (t.judged && !t.broadcast && out.refused++ == 0) refused = {h, t.addr + " -> " + net::error_text(se.os_error)};
      if (t.broadcast) {
        ++broadcasts_refused;
        if (!out.hint && !plan.ios && t.judged) out.hint = std::make_pair(h, t.addr + " -> " + net::error_text(se.os_error));
      }
    }
  }
  if (broadcasts_refused < broadcasts) out.hint.reset();   // [3.7 Q-IOS5] one went out: no permission is missing
  if (judged > 0) out.all_refused = out.refused == judged;
  // [3.7 Q-IOS3] an iPhone's own hotspot always has this address, and with nobody on it and no mobile data every send is refused as well
  // (the same error): no card there, the empty list's tip names the permission
  if (plan.ios && out.all_refused && plan.count >= 254 && local_ip != "172.20.10" + std::string(".1"))   // the fixed address of an iPhone's own hotspot (in two pieces: app/ holds no whole address, test_launcher)
    out.hint = refused;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(400);
  char buf[512];
  while (std::chrono::steady_clock::now() < deadline) {
    net::V4 src;
    net::IoErr re;
    const int n = net::udp_recv(sock, buf, sizeof buf, &src, 80, &re);
    if (n < 0) {
      if (transient_recv_error(re.os_error, re.timed_out)) continue;
      break;
    }
    json::Value v;
    if (!json::parse(std::string(buf, static_cast<size_t>(n)), v)) continue;
    if (v["v"].as_int(-1) != 2 || !v["nonce"].is_string() || v["nonce"].as_string() != nonce) continue;
    const int lobby = static_cast<int>(v["lobby"].is_int() ? v["lobby"].as_int() : port) & 0xFFFF;
    const int relay = static_cast<int>(v["relay"].is_int() ? v["relay"].as_int() : lobby) & 0xFFFF;
    const int proto = static_cast<int>(v["proto"].is_int() ? v["proto"].as_int() : 0);
    const std::string addr = src.ip_str() + ":" + std::to_string(lobby);
    if (out.found.size() < kMaxFound &&   // [SEC-4 SEC1-16] a flood of fake replies cannot grow the list
        std::none_of(out.found.begin(), out.found.end(), [&](const Found& f) { return f.addr == addr; })) {
      out.found.push_back(Found{addr, relay, proto});
    }
  }
  net::close_sock(sock);
  // the same server answers on loopback and on its LAN address: keep one (loopback)
  const std::string local = local_ip + ":";
  const bool has_loopback =
      std::any_of(out.found.begin(), out.found.end(), [](const Found& f) { return f.addr.compare(0, 10, "127.0.0.1:") == 0; });
  if (has_loopback) {
    out.found.erase(std::remove_if(out.found.begin(), out.found.end(),
                                   [&](const Found& f) { return f.addr.compare(0, local.size(), local) == 0; }),
                    out.found.end());
  }
  return out;
}

class LanDiscoveryImpl final : public LanDiscovery {
 public:
  LanDiscoveryImpl(LobbyClient& client, const PlatformServices& platform)
      : client_(client), platform_(platform), ios_(platform.os() == Os::IOS), test_(net_test_from_env()), enabled_(!ios_) {}
  ~LanDiscoveryImpl() override { stop(); }

  void start(const std::string& local_ip, int port) override {
    std::lock_guard<std::mutex> lock(mu_);
    if (thread_.joinable()) return;
    local_ip_ = local_ip;
    port_ = port;
    stop_ = false;
    wake_ = true;
    thread_ = std::thread([this] { loop(); });
  }
  void set_enabled(bool on) override {
    std::lock_guard<std::mutex> lock(mu_);
    if (on && !enabled_) {   // [3.7 Q-IOS2] the LAN list opens: a whole sweep now (iOS: also the wake that waited for it)
      whole_ = wake_ = true;
      cv_.notify_all();
    }
    enabled_ = on;
  }
  void wake() override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      wake_ = true;
    }
    cv_.notify_all();
  }
  ProbeSnapshot snapshot() const override {
    std::lock_guard<std::mutex> lock(mu_);
    return snap_;
  }
  void stop() override {
    {
      std::lock_guard<std::mutex> lock(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

 private:
  void loop() {
    using clock = std::chrono::steady_clock;
    std::optional<clock::time_point> last_sweep;   // the last whole sweep
    int slice = 1;        // where the next slice starts
    int denied_run = 0;   // iOS: whole sweeps refused in a row
    std::vector<std::pair<std::string, double>> seen;   // servers and when each last answered
    const int slice_n = 64;   // [3.7 Q-CILA1 20SN] was 32 off iOS
    size_t far_at = 0;    // [3.7 Q-IOS5] where the next slice of the other /24s starts, in the order of net::sweep_blocks
    bool far_round = false;   // ... one whole round is done
    uint32_t far_ip = 0;      // ... for this address
    auto next = clock::now();
    for (;;) {
      std::string local_ip;
      int port = 0;
      ProbePlan plan;
      plan.ios = ios_;
      {
        std::unique_lock<std::mutex> lock(mu_);
        const auto quiet = [&] { return ios_ && !enabled_; };   // [3.7 Q-IOS2] iOS: nothing leaves before the LAN list is open
        cv_.wait_for(lock, std::chrono::milliseconds(100), [&] { return stop_ || (wake_ && !quiet()); });
        if (stop_) return;
        if (quiet()) continue;
        const bool woken = wake_;
        wake_ = false;
        if (!woken && (clock::now() < next || !enabled_)) continue;
        next = clock::now() + std::chrono::milliseconds(2500);
        const double now = mono_s();
        const bool all_old = std::all_of(snap_.servers.begin(), snap_.servers.end(),
                                         [&](const FoundServer& f) { return now - f.last_seen_s > 8.0; });
        local_ip = local_ip_;
        port = port_;
        const double since = last_sweep ? std::chrono::duration<double>(clock::now() - *last_sweep).count() : 1e9;
        const bool whole = (whole_ && since > 5) || denied_run > 0 || (woken && all_old && since > 20);
        if (enabled_) {   // the probe at the app's start asks by broadcast only
          if (whole) whole_ = false;
          plan.from = whole ? 1 : slice;
          plan.count = whole ? 254 : slice_n;
        }
        seen.erase(std::remove_if(seen.begin(), seen.end(), [&](const auto& k) { return now - k.second > 60.0; }), seen.end());
        for (const auto& k : seen) plan.known.push_back(k.first);
      }
      if (ios_) {   // the address may come (or change) after the app started: a sweep is all this device has
        const std::string ip = platform_.local_ip();
        if (!ip.empty()) local_ip = ip;
      }
      if (test_.on) local_ip = test_.ip;
      if (local_ip == "127.0.0.1" || !net::parse_ipv4(local_ip, plan.net.ip)) {
        plan.count = 0;
      } else if (test_.on) {
        plan.net.mask = test_.mask == 0 ? 0 : ~uint32_t(0) << (32 - test_.mask);
      } else {
        plan.net = net::pick_lan_if(net::lan_interfaces(), plan.net.ip);
        local_ip = net::V4{plan.net.ip, 0}.ip_str();
      }
      if (plan.count > 0) {   // the other /24s of a wider network
        if (far_ip != plan.net.ip) far_at = 0, far_round = false;
        far_ip = plan.net.ip;
        plan.far = net::far_slice(plan.net, &far_at, &far_round, plan.count >= 254);
      }
      const ProbeResult pr = probe_once(local_ip, port, plan, test_);
      if (plan.count >= 254) last_sweep = clock::now();
      else if (plan.count > 0) slice = (slice - 1 + plan.count) % 254 + 1;
      if (ios_ && plan.count > 0) denied_run = pr.all_refused ? denied_run + 1 : 0;
      // [SEC-4 SEC1-16] every found server is asked at once (one thread each), so one slow or silent fake server no
      // longer hides the others behind its timeout; probe_once caps how many are asked
      struct Asked {
        LobbyResult r;
        float sample = 0.0f;
      };
      std::vector<Asked> asked(pr.found.size());
      {
        std::vector<std::thread> ask;
        ask.reserve(pr.found.size());
        for (size_t k = 0; k < pr.found.size(); ++k) {
          ask.emplace_back([this, &pr, &asked, k, port] {
            ClientRequest req;
            req.kind = ClientRequest::Kind::ListRooms;
            const auto t0 = clock::now();
            asked[k].r = client_.request(pr.found[k].addr, port, req, 0);
            asked[k].sample = std::chrono::duration<float, std::milli>(clock::now() - t0).count() / 2.0f;
          });
        }
        for (auto& t : ask) t.join();
      }
      std::vector<FoundServer> list;
      for (size_t k = 0; k < pr.found.size(); ++k) {
        const auto& f = pr.found[k];
        const LobbyResult& r = asked[k].r;
        if (!r.ok || r.response.kind != ServerResponse::Kind::RoomList) continue;
        const float sample = asked[k].sample;
        std::optional<float> prev;
        {
          std::lock_guard<std::mutex> lock(mu_);
          for (const auto& s : snap_.servers) {
            if (s.addr == f.addr) prev = s.rtt_ms;
          }
        }
        FoundServer fs;
        fs.addr = f.addr;
        fs.relay_port = f.relay;
        fs.proto = f.proto;
        fs.rooms = r.response.rooms;
        fs.last_seen_s = mono_s();
        fs.rtt_ms = smooth_rtt(prev, sample);
        list.push_back(std::move(fs));
      }
      std::lock_guard<std::mutex> lock(mu_);
      snap_.probes += 1;
      const double now = mono_s();
      std::vector<FoundServer> merged;
      for (auto& o : snap_.servers) {   // keep servers seen in the last 8 s (one lost probe is not "gone")
        const bool replaced = std::any_of(list.begin(), list.end(), [&](const FoundServer& n) { return n.addr == o.addr; });
        if (now - o.last_seen_s < 8.0 && !replaced) merged.push_back(std::move(o));
      }
      for (auto& n : list) merged.push_back(std::move(n));
      std::sort(merged.begin(), merged.end(), [](const FoundServer& a, const FoundServer& b) { return a.addr < b.addr; });
      snap_.servers = std::move(merged);
      for (const auto& s : snap_.servers) {
        if (s.addr.compare(0, 4, "127.") == 0 && !test_.on) continue;   // loopback is asked in every probe anyway
        const auto k = std::find_if(seen.begin(), seen.end(), [&](const auto& x) { return x.first == s.addr; });
        if (k != seen.end()) k->second = s.last_seen_s;
        else if (seen.size() < kMaxFound) seen.emplace_back(s.addr, s.last_seen_s);
      }
      if (ios_ && plan.count > 0 && denied_run == 0) snap_.hint.reset();   // the player gave the permission
      if (pr.hint && (!ios_ || denied_run >= 2)) {
        snap_.hint = pr.hint->first;
        snap_.hint_message = pr.hint->second;
        snap_.hint_at_s = platform_.now_s();
      }
    }
  }

  LobbyClient& client_;
  const PlatformServices& platform_;
  const bool ios_;
  const NetTest test_;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  ProbeSnapshot snap_;
  std::string local_ip_;
  int port_ = kDefaultLobbyPort;
  bool whole_ = true;   // [3.7 Q-IOS2] a whole sweep is due
  bool enabled_;   // net.rs: the prober starts enabled (not on iOS); AppMachine narrows it to the LAN screen
  bool wake_ = false;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace

float smooth_rtt(std::optional<float> prev, float sample) { return prev ? 0.7f * *prev + 0.3f * sample : sample; }

std::optional<std::pair<int, int>> discover_at(const std::string& target, int wait_ms) {
  net::V4 to;
  if (!parse_target(target, to)) return std::nullopt;
  net::IoErr e;
  const net::sock_t sock = net::udp_socket(false, &e);
  if (sock == net::kBadSock) return std::nullopt;
  const std::string nonce = make_nonce();
  if (!net::udp_send(sock, to, std::string(kDiscoveryMagicV2) + " " + nonce, &e)) {
    net::close_sock(sock);
    return std::nullopt;
  }
  std::optional<std::pair<int, int>> out;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
  char buf[512];
  while (std::chrono::steady_clock::now() < deadline) {
    net::IoErr re;
    const int n = net::udp_recv(sock, buf, sizeof buf, nullptr, 50, &re);
    if (n >= 0) {
      json::Value v;
      if (json::parse(std::string(buf, static_cast<size_t>(n)), v) && v["nonce"].is_string() && v["nonce"].as_string() == nonce) {
        out = std::make_pair(static_cast<int>(v["relay"].as_int(0)) & 0xFFFF, static_cast<int>(v["proto"].as_int(0)));
        break;
      }
      continue;
    }
    // nothing listens there (an ICMP error reported on receive): no server, do not spin until the deadline
    if (!re.timed_out && (re.os_error == net::err_refused() || re.os_error == 10054 || re.os_error == 104 || re.os_error == 54)) break;
  }
  net::close_sock(sock);
  return out;
}

std::unique_ptr<LanDiscovery> make_lan_discovery(LobbyClient& client, const PlatformServices& platform) {
  net::init();
  return std::make_unique<LanDiscoveryImpl>(client, platform);
}

}  // namespace blt2::app
