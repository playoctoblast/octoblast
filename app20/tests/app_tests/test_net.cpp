// app20/tests/app_tests/test_net.cpp -- launcher/src/net.rs tests, ported one-to-one (names kept).
#include <chrono>

#include "app/app_api.h"
#include "app/net_sock.h"   // [AND-8] pick_lan_ipv4
#include "test_main.h"
#include "test_util.h"

using namespace blt2;
using namespace blt2::app;

TEST(mac_generation_and_validation) {
  for (int i = 0; i < 50; ++i) {
    const std::string m = random_mac();
    CHECK(valid_mac(m));
    CHECK(m.rfind("00:09:BF:", 0) == 0);
  }
  CHECK(!valid_mac("01:09:BF:00:00:00"));   // multicast bit
  CHECK(!valid_mac("00:09:BF:00:00"));
  CHECK(!valid_mac("zz:09:BF:00:00:00"));
  CHECK(!valid_mac(""));
}

// SW-MAC: stubbed entropy sources (a plain function pointer each).
static bool ent_collision(unsigned char* o, size_t n) {   // the old Switch value: 5C BB 91
  const unsigned char v[3] = {0x5C, 0xBB, 0x91};
  for (size_t i = 0; i < n; ++i) o[i] = v[i % 3];
  return true;
}
static int g_seq = 0;
static bool ent_seq(unsigned char* o, size_t n) {   // 1st call: the collision value, later: distinct bytes
  if (g_seq++ == 0) return ent_collision(o, n);
  for (size_t i = 0; i < n; ++i) o[i] = static_cast<unsigned char>(0x10 * g_seq + i + 1);
  return true;
}
static bool ent_fixed(unsigned char* o, size_t n) {
  const unsigned char v[3] = {0x12, 0xAB, 0xCD};
  for (size_t i = 0; i < n; ++i) o[i] = v[i % 3];
  return true;
}
static bool ent_zero(unsigned char* o, size_t n) {
  for (size_t i = 0; i < n; ++i) o[i] = 0;
  return true;
}
static bool ent_fail(unsigned char*, size_t) { return false; }

TEST(random_mac_uses_the_entropy_source) {
  CHECK_EQ(random_mac_with(ent_fixed), std::string("00:09:BF:12:AB:CD"));
  // a source that draws the known collision value is redrawn, never returned
  g_seq = 0;
  const std::string m = random_mac_with(ent_seq);
  CHECK(m != "00:09:BF:5C:BB:91");
  CHECK(valid_mac(m));
  CHECK(m.rfind("00:09:BF:", 0) == 0);
  // an all-zero or failing source falls back to the clock + pid mix, still a valid MAC
  CHECK(valid_mac(random_mac_with(ent_zero)));
  CHECK(valid_mac(random_mac_with(ent_fail)));
  CHECK(random_mac_with(ent_collision) != "00:09:BF:5C:BB:91");   // stuck on the collision value -> fallback
  // the OS source: many draws are not all equal (the Switch bug gave one value forever)
  std::string first = random_mac();
  bool differ = false;
  for (int i = 0; i < 20; ++i) differ |= (random_mac() != first);
  CHECK(differ);
}

TEST(net_mac_migration_regenerates_only_the_switch_collision_value) {
  bool regen = false;
  CHECK_EQ(ensure_net_mac("00:09:BF:11:22:33", ent_fixed, &regen), std::string("00:09:BF:11:22:33"));
  CHECK(!regen);
  const std::string a = ensure_net_mac("00:09:BF:5C:BB:91", ent_fixed, &regen);
  CHECK(regen);
  CHECK_EQ(a, std::string("00:09:BF:12:AB:CD"));
  CHECK(ensure_net_mac("00:09:bf:5c:bb:91", ent_fixed, &regen) == "00:09:BF:12:AB:CD");   // letter case
  CHECK(regen);
  CHECK(ensure_net_mac("00:09:BF:5C:BB:92", ent_fixed, &regen) == "00:09:BF:5C:BB:92");   // one off: kept
  CHECK(!regen);
  CHECK(ensure_net_mac("garbage", ent_fixed, &regen) == "00:09:BF:12:AB:CD");   // invalid: as before
  CHECK(regen);
  // once: feeding the result back keeps it
  CHECK(ensure_net_mac(a, ent_collision, &regen) == a);
  CHECK(!regen);
}

TEST(resolve_forces_ipv4_and_default_port) {
  CHECK(relay_reject_reason("[wm_hle] t=1313542193 f=2344 relay REJECTED this runner (reason 4): no network play") == std::optional<int>(4));
  CHECK(!relay_reject_reason("[wmnet slot0] REJECT reason 4").has_value());
  std::string a, err;
  CHECK(resolve_v4("127.0.0.1", 26700, &a, &err));
  CHECK_EQ(a, std::string("127.0.0.1:26700"));
  std::string b;
  CHECK(resolve_v4(" 127.0.0.1:26800 ", 26700, &b, &err));
  CHECK_EQ(b.substr(b.rfind(':') + 1), std::string("26800"));
  std::string c;
  CHECK(resolve_v4("localhost", 26700, &c, &err));   // an IPv4 answer (IPv4 forced)
  uint32_t ip = 0;
  CHECK(c.find(':') != std::string::npos);
  CHECK(c.substr(0, 4) == "127.");
  (void)ip;
}

TEST(local_network_errors_are_classified) {
  CHECK(classify_io(65, false) == NetHint::LocalNetwork);   // EHOSTUNREACH (macOS)
  CHECK(classify_io(1, false) == NetHint::LocalNetwork);    // EPERM
  CHECK(classify_io(61, false) == NetHint::Refused);        // ECONNREFUSED (macOS)
  // U3: the Linux and Winsock numbers of the same table
  CHECK(classify_io(113, false) == NetHint::LocalNetwork);
  CHECK(classify_io(10065, false) == NetHint::LocalNetwork);
  CHECK(classify_io(10051, false) == NetHint::LocalNetwork);
  CHECK(classify_io(111, false) == NetHint::Refused);
  CHECK(classify_io(10061, false) == NetHint::Refused);
  CHECK(classify_io(0, true) == NetHint::Timeout);
}

// [AND-8] the Android local_ipv4: the LAN address is the Wi-Fi's (or Ethernet's), whatever the default route is
TEST(android_lan_address_prefers_wifi_over_the_default_route) {
  using net::pick_lan_ipv4;
  using L = std::vector<std::pair<std::string, std::string>>;
  // the usual case: the default route is the Wi-Fi: unchanged
  CHECK_EQ(pick_lan_ipv4(L{{"rmnet_data0", "10.20.30.40"}, {"wlan0", "192.168.1.50"}}, "192.168.1.50"), std::string("192.168.1.50"));
  // mobile data is the default route (a Wi-Fi without internet): the Wi-Fi address
  CHECK_EQ(pick_lan_ipv4(L{{"rmnet_data0", "10.20.30.40"}, {"wlan0", "192.168.1.50"}}, "10.20.30.40"), std::string("192.168.1.50"));
  // a VPN is the default route: the Wi-Fi address
  CHECK_EQ(pick_lan_ipv4(L{{"tun0", "10.8.0.2"}, {"wlan0", "192.168.1.50"}}, "10.8.0.2"), std::string("192.168.1.50"));
  // hotspot / P2P interfaces are not the LAN link; Ethernet is
  CHECK_EQ(pick_lan_ipv4(L{{"swlan0", "192.168.43.1"}, {"p2p-wlan0-0", "192.168.49.1"}, {"eth0", "192.168.2.9"}}, "10.0.0.1"),
           std::string("192.168.2.9"));
  // Ethernet as the default route next to Wi-Fi: kept
  CHECK_EQ(pick_lan_ipv4(L{{"wlan0", "192.168.1.50"}, {"eth0", "192.168.2.9"}}, "192.168.2.9"), std::string("192.168.2.9"));
  // no LAN link at all (Wi-Fi off): the default-route answer, also ""
  CHECK_EQ(pick_lan_ipv4(L{{"rmnet_data0", "10.20.30.40"}}, "10.20.30.40"), std::string("10.20.30.40"));
  CHECK_EQ(pick_lan_ipv4(L{}, ""), std::string(""));
}

TEST(rtt_is_smoothed_and_probe_ignores_icmp_errors) {
  CHECK_EQ(smooth_rtt(std::nullopt, 40.0f), 40.0f);
  CHECK(std::abs(smooth_rtt(10.0f, 110.0f) - 40.0f) < 1e-3f);
  CHECK(transient_recv_error(10054, false));   // WSAECONNRESET
  CHECK(transient_recv_error(0, true));        // TimedOut
  CHECK(!transient_recv_error(22, false));     // EINVAL ~ InvalidData: not transient
  // nothing listens on this loopback port: no server, and no hang
  const auto t0 = std::chrono::steady_clock::now();
  CHECK(!discover_at("127.0.0.1:9", 300).has_value());
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2));
}

TEST(unsent_requests_are_retried_and_reported) {
  // nothing listens on this port: connect fails, the request was never sent
  auto client = make_tcp_lobby_client();
  const auto t0 = std::chrono::steady_clock::now();
  ClientRequest req;
  req.kind = ClientRequest::Kind::ListRooms;
  const LobbyResult r = client->request("127.0.0.1:9", 9, req, 1);
  CHECK(!r.ok);
  CHECK(r.error.not_sent);
  CHECK(r.error.hint == NetHint::Refused);
  CHECK(std::chrono::steady_clock::now() - t0 >= std::chrono::milliseconds(250));   // one retry with back-off
}
