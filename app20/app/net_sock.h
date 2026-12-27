// app20/app/net_sock.h -- the small socket layer of app/ (owner: track C). Internal to app/.
//
// One code path for the three socket APIs the app meets:
//   Windows   Winsock 2 (WSAStartup once, WSA error codes, SIO_UDP_CONNRESET off on UDP sockets)
//   macOS / Linux   BSD sockets (errno; SIGPIPE suppressed per send / per socket)
//   Switch    libnx's BSD sockets (the host calls socketInitializeDefault() before app/ runs)
// IPv4 only, as the runner and the Rust launcher (PLAN 4.3). Blocking sockets driven with select()
// timeouts, used from worker threads only. Error codes are the raw OS numbers that classify_io() and
// transient_recv_error() expect (errno, or the WSA code on Windows).
#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace blt2::app::net {

using sock_t = intptr_t;
constexpr sock_t kBadSock = -1;

bool init();                          // idempotent; WSAStartup on Windows, nothing elsewhere
int last_error();                     // errno / WSAGetLastError()
std::string error_text(int os_error); // strerror-like text plus " (os error N)", like Rust's io::Error Display

// Raw codes of the conditions the callers branch on, per platform.
int err_timed_out();
int err_refused();

struct V4 {
  uint32_t ip = 0;     // host byte order
  uint16_t port = 0;
  std::string ip_str() const;
  std::string str() const { return ip_str() + ":" + std::to_string(port); }
  bool is_loopback() const { return (ip >> 24) == 127; }
};

bool parse_ipv4(const std::string& s, uint32_t& ip_host_order);
// "host" -> the first IPv4 address (literal or DNS). false + err otherwise.
bool resolve_host_v4(const std::string& host, uint32_t& ip_host_order, std::string* err);

struct IoErr {
  int os_error = 0;
  bool timed_out = false;
};

sock_t tcp_connect(const V4& to, int timeout_ms, IoErr* e);
bool send_all(sock_t s, const std::string& data, int timeout_ms, IoErr* e);
// Reads until '\n' (not included) or EOF within timeout_ms IN TOTAL ([SEC-4 SEC1-16]: an absolute deadline, so a
// server that trickles one byte per wait can no longer hold a request open forever). false on error/timeout before any
// line end (EOF with data returns what was read, like BufRead::read_line).
bool recv_line(sock_t s, std::string& line, int timeout_ms, size_t cap, IoErr* e);
void close_sock(sock_t s);
// [SEC-2] Up to `cap` bytes into buf within timeout_ms: > 0 bytes read, 0 = EOF, -1 = error/timeout (e says which).
int recv_some(sock_t s, char* buf, int cap, int timeout_ms, IoErr* e);

// UDP socket bound to 0.0.0.0:0 (or `port`), broadcast allowed when asked, ICMP reset reporting off on Windows.
sock_t udp_socket(bool broadcast, IoErr* e, uint16_t port = 0);
bool udp_send(sock_t s, const V4& to, const std::string& data, IoErr* e);
// One datagram within timeout_ms: >= 0 bytes, -1 on error/timeout (e says which).
int udp_recv(sock_t s, char* buf, int len, V4* from, int timeout_ms, IoErr* e);

// The port can be bound right now (TCP: like Rust's TcpListener::bind, SO_REUSEADDR on Unix only).
bool tcp_port_free(uint16_t port, std::string* err);
bool udp_port_free(uint16_t port, std::string* err);

// Default-route trick: connect a UDP socket to a public address (no packet is sent) and read its local
// address. "" when there is no route. [AND-8] Android: the Wi-Fi address instead when the default route is not on Wi-Fi
// (mobile data next to a Wi-Fi without internet, a VPN): pick_lan_ipv4 over the interfaces (getifaddrs).
std::string local_ipv4();

// [AND-8] Pure, unit-tested on every host (only Android calls it from local_ipv4): `ifs` = (interface name, IPv4 text) of the
// interfaces that are up, `def` = the default-route address. Returns `def` when it is a Wi-Fi ("wlan*") or Ethernet ("eth*")
// interface's address, else the first Wi-Fi address, else the first Ethernet address, else `def` (no LAN link: unchanged).
// Hotspot ("swlan*", "ap*"), P2P, mobile data and tunnel interfaces never count.
std::string pick_lan_ipv4(const std::vector<std::pair<std::string, std::string>>& ifs, const std::string& def);
// [3.7 Q-IOS2] an iOS interface name in the terms of pick_lan_ipv4: en0 (Wi-Fi) -> wlan0; another en<N> (an Ethernet adapter) or
// bridge<N> (this phone's own hotspot) -> eth<N>; the rest (mobile data pdp_ip*, a VPN utun*) as it is. With none of them up iOS's
// local_ipv4 is "": the unicast sweep never walks a mobile operator's network.
std::string ios_if_kind(const std::string& name);

// [3.7 Q-IOS5] The local network this device is on, with its real netmask: a room can be anywhere in it, not only in the /24 of our address.
struct LanIf {
  std::string name;        // "" where the system does not say (Windows, Switch)
  uint32_t ip = 0;         // host byte order
  uint32_t mask = 0;       // 0 = not known: the caller takes the /24 of `ip` as a guess
  bool lan = true;         // can broadcast and is not a point-to-point link (a VPN tunnel is)
  uint32_t broadcast() const { return ip | ~mask; }
  int prefix() const;      // the mask as the number of its bits (24, 20 ...)
};
extern LanIf (*g_console_lan_if)();   // a console's own answer (set by its host before the discovery starts; ip 0 = not connected)
std::vector<LanIf> lan_interfaces();   // up, with an IPv4 address, not loopback; empty where the system has no list (PS4)
// Pure: the interface to look for rooms on. `ip` = local_ipv4(). Its own interface when that is a LAN one; else (the default route is a VPN)
// the first private-address LAN interface that is no virtual machine's or tunnel's; else `ip` with an unknown mask.
LanIf pick_lan_if(const std::vector<LanIf>& ifs, uint32_t ip);
// Pure: the addresses a sweep may ask on `n`, the nearest first, as /24 blocks (the first three numbers): our own, then +1, -1, +2, -2 ...
// inside the netmask, at most kSweepBlocks (a /20; a wider network is asked by its broadcast and in the 4096 nearest addresses).
constexpr int kSweepBlocks = 16;
std::vector<uint32_t> sweep_blocks(const LanIf& n);
// Pure: the next addresses outside the own /24 (empty on a /24 or smaller). `whole` = the list has just opened: the router's usual places,
// the network's first and last address, are asked with it (on iOS a refusal by everyone, them included, is the missing permission).
// 128 addresses; *at is the caller's place, *round = a whole round is done. [3.7 Q-CILA2 H-458] the later rounds are as fast as the first (they
// were half as fast: a room opened while the list was already up took up to 150 s, 107 s on the owner's iPad).
std::vector<uint32_t> far_slice(const LanIf& n, size_t* at, bool* round, bool whole);
bool lan_host(const LanIf& n, uint32_t ip);   // Pure: an address a device can have there (not the network's own, not its broadcast)

}  // namespace blt2::app::net
