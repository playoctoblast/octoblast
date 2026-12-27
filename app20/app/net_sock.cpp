// app20/app/net_sock.cpp -- see net_sock.h.
#include "app/net_sock.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <mutex>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)   // 0x9800000C, mstcpip.h
#endif
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IOS)
#define BLT2_PHONE_LAN_ADDRESS 1   // [3.7 Q-IOS2] iOS too
#endif
#if (defined(__APPLE__) || defined(__linux__)) && !defined(BLT2_NO_GETIFADDRS)
#define BLT2_GETIFADDRS 1
#include <ifaddrs.h>   // [AND-8] local_ipv4: the Wi-Fi address (bionic, API 24+; minSdk 26); [3.7 Q-IOS5] the netmasks
#include <net/if.h>
#endif
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace blt2::app::net {

namespace {

#if defined(_WIN32)
using native_t = SOCKET;
inline native_t nat(sock_t s) { return static_cast<native_t>(s); }
inline sock_t wrap(native_t s) { return s == INVALID_SOCKET ? kBadSock : static_cast<sock_t>(s); }
inline int select_nfds(sock_t) { return 0; }
#else
using native_t = int;
inline native_t nat(sock_t s) { return static_cast<native_t>(s); }
inline sock_t wrap(native_t s) { return s < 0 ? kBadSock : static_cast<sock_t>(s); }
inline int select_nfds(sock_t s) { return static_cast<int>(s) + 1; }
#endif

void set_err(IoErr* e, int code, bool timed_out) {
  if (!e) return;
  e->os_error = code;
  e->timed_out = timed_out;
}

bool set_nonblocking(sock_t s, bool on) {
#if defined(_WIN32)
  u_long mode = on ? 1 : 0;
  return ioctlsocket(nat(s), FIONBIO, &mode) == 0;
#else
  const int fl = fcntl(nat(s), F_GETFL, 0);
  if (fl < 0) return false;
  return fcntl(nat(s), F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK)) == 0;
#endif
}

// 1 ready, 0 timeout, -1 error
int wait_ready(sock_t s, bool for_write, int timeout_ms) {
  fd_set set;
  FD_ZERO(&set);
  FD_SET(nat(s), &set);
  fd_set err_set;
  FD_ZERO(&err_set);
  FD_SET(nat(s), &err_set);
  timeval tv;
  tv.tv_sec = timeout_ms / 1000;
  tv.tv_usec = (timeout_ms % 1000) * 1000;
  for (;;) {
    const int r = select(select_nfds(s), for_write ? nullptr : &set, for_write ? &set : nullptr, &err_set, &tv);
#if !defined(_WIN32)
    if (r < 0 && errno == EINTR) continue;
#endif
    if (r < 0) return -1;
    if (r == 0) return 0;
    return 1;
  }
}

sockaddr_in to_sa(const V4& v) {
  sockaddr_in sa;
  std::memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET;
  sa.sin_port = htons(v.port);
  sa.sin_addr.s_addr = htonl(v.ip);
  return sa;
}

V4 from_sa(const sockaddr_in& sa) {
  V4 v;
  v.ip = ntohl(sa.sin_addr.s_addr);
  v.port = ntohs(sa.sin_port);
  return v;
}

void no_sigpipe(sock_t s) {
#if defined(SO_NOSIGPIPE)
  int one = 1;
  setsockopt(nat(s), SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&one), sizeof one);
#else
  (void)s;
#endif
}

}  // namespace

bool init() {
#if defined(_WIN32)
  static std::once_flag once;
  static bool ok = false;
  std::call_once(once, [] {
    WSADATA d;
    ok = WSAStartup(MAKEWORD(2, 2), &d) == 0;
  });
  return ok;
#else
  return true;
#endif
}

int last_error() {
#if defined(_WIN32)
  return WSAGetLastError();
#else
  return errno;
#endif
}

int err_timed_out() {
#if defined(_WIN32)
  return WSAETIMEDOUT;
#else
  return ETIMEDOUT;
#endif
}

int err_refused() {
#if defined(_WIN32)
  return WSAECONNREFUSED;
#else
  return ECONNREFUSED;
#endif
}

std::string error_text(int os_error) {
  std::string text;
#if defined(_WIN32)
  char buf[256] = {0};
  if (FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, static_cast<DWORD>(os_error),
                     0, buf, sizeof buf, nullptr) > 0) {
    text = buf;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == '.')) text.pop_back();
  }
#else
  const char* s = std::strerror(os_error);
  if (s) text = s;
#endif
  if (text.empty()) text = "error";
  return text + " (os error " + std::to_string(os_error) + ")";
}

std::string V4::ip_str() const {
  return std::to_string((ip >> 24) & 255) + "." + std::to_string((ip >> 16) & 255) + "." +
         std::to_string((ip >> 8) & 255) + "." + std::to_string(ip & 255);
}

bool parse_ipv4(const std::string& s, uint32_t& out) {
  uint32_t v = 0;
  int parts = 0;
  size_t i = 0;
  while (parts < 4) {
    if (i >= s.size() || s[i] < '0' || s[i] > '9') return false;
    uint32_t n = 0;
    size_t digits = 0;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
      n = n * 10 + static_cast<uint32_t>(s[i] - '0');
      ++i;
      if (++digits > 3 || n > 255) return false;
    }
    if (digits > 1 && s[i - digits] == '0') return false;   // Rust's Ipv4Addr refuses leading zeros
    v = (v << 8) | n;
    ++parts;
    if (parts < 4) {
      if (i >= s.size() || s[i] != '.') return false;
      ++i;
    }
  }
  if (i != s.size()) return false;
  out = v;
  return true;
}

bool resolve_host_v4(const std::string& host, uint32_t& out, std::string* err) {
  if (parse_ipv4(host, out)) return true;
  init();
  addrinfo hints;
  std::memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* res = nullptr;
  const int rc = getaddrinfo(host.c_str(), nullptr, &hints, &res);
  if (rc != 0 || res == nullptr) {
    if (err) {
#if defined(_WIN32)
      *err = error_text(rc);
#else
      const char* m = gai_strerror(rc);
      *err = m ? m : "lookup failed";
#endif
    }
    return false;
  }
  bool found = false;
  for (addrinfo* a = res; a; a = a->ai_next) {
    if (a->ai_family == AF_INET && a->ai_addr) {
      out = ntohl(reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr.s_addr);
      found = true;
      break;
    }
  }
  freeaddrinfo(res);
  if (!found && err) *err = "no IPv4 address";
  return found;
}

sock_t tcp_connect(const V4& to, int timeout_ms, IoErr* e) {
  init();
  const sock_t s = wrap(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (s == kBadSock) {
    set_err(e, last_error(), false);
    return kBadSock;
  }
  no_sigpipe(s);
  set_nonblocking(s, true);
  const sockaddr_in sa = to_sa(to);
  int rc = connect(nat(s), reinterpret_cast<const sockaddr*>(&sa), sizeof sa);
  if (rc != 0) {
    const int code = last_error();
#if defined(_WIN32)
    const bool pending = code == WSAEWOULDBLOCK || code == WSAEINPROGRESS;
#else
    const bool pending = code == EINPROGRESS || code == EWOULDBLOCK || code == EINTR;
#endif
    if (!pending) {
      set_err(e, code, false);
      close_sock(s);
      return kBadSock;
    }
    const int w = wait_ready(s, true, timeout_ms);
    if (w == 0) {
      set_err(e, err_timed_out(), true);
      close_sock(s);
      return kBadSock;
    }
    int so_err = 0;
    socklen_t len = sizeof so_err;
    if (w < 0 || getsockopt(nat(s), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len) != 0) {
      set_err(e, last_error(), false);
      close_sock(s);
      return kBadSock;
    }
    if (so_err != 0) {
      set_err(e, so_err, false);
      close_sock(s);
      return kBadSock;
    }
  }
  set_nonblocking(s, false);
  int one = 1;
  setsockopt(nat(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof one);
  return s;
}

bool send_all(sock_t s, const std::string& data, int timeout_ms, IoErr* e) {
  size_t off = 0;
  while (off < data.size()) {
    const int w = wait_ready(s, true, timeout_ms);
    if (w == 0) {
      set_err(e, err_timed_out(), true);
      return false;
    }
    if (w < 0) {
      set_err(e, last_error(), false);
      return false;
    }
    const int n = static_cast<int>(send(nat(s), data.data() + off, static_cast<int>(data.size() - off), MSG_NOSIGNAL));
    if (n <= 0) {
#if !defined(_WIN32)
      if (n < 0 && errno == EINTR) continue;
#endif
      set_err(e, last_error(), false);
      return false;
    }
    off += static_cast<size_t>(n);
  }
  return true;
}

bool recv_line(sock_t s, std::string& line, int timeout_ms, size_t cap, IoErr* e) {
  line.clear();
  char buf[2048];
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 0);
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    const int w = left > 0 ? wait_ready(s, false, int(left)) : 0;   // [SEC-4 SEC1-16] the deadline is absolute
    if (w == 0) {
#if defined(_WIN32)
      set_err(e, WSAETIMEDOUT, true);
#else
      set_err(e, EAGAIN, true);   // what a read timeout reports on Unix (Rust: WouldBlock)
#endif
      return false;
    }
    if (w < 0) {
      set_err(e, last_error(), false);
      return false;
    }
    const int n = static_cast<int>(recv(nat(s), buf, sizeof buf, 0));
    if (n < 0) {
#if !defined(_WIN32)
      if (errno == EINTR) continue;
#endif
      set_err(e, last_error(), false);
      return false;
    }
    if (n == 0) return true;   // EOF: whatever arrived (possibly nothing; the caller's parse then fails)
    for (int k = 0; k < n; ++k) {
      if (buf[k] == '\n') return true;   // one response line per connection: the rest is ignored
      line.push_back(buf[k]);
    }
    if (line.size() > cap) {
      set_err(e, 0, false);
      return false;
    }
  }
}

void close_sock(sock_t s) {
  if (s == kBadSock) return;
#if defined(_WIN32)
  closesocket(nat(s));
#else
  close(nat(s));
#endif
}

sock_t udp_socket(bool broadcast, IoErr* e, uint16_t port) {
  init();
  const sock_t s = wrap(socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
  if (s == kBadSock) {
    set_err(e, last_error(), false);
    return kBadSock;
  }
#if defined(_WIN32)
  // PLAN 8.1 M6 ruling 4: a send to a closed port must not end the receive loop with WSAECONNRESET.
  BOOL off = FALSE;
  DWORD returned = 0;
  WSAIoctl(nat(s), SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &returned, nullptr, nullptr);
#endif
  if (broadcast) {
    int one = 1;
    setsockopt(nat(s), SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&one), sizeof one);
  }
  V4 any;
  any.port = port;
  const sockaddr_in sa = to_sa(any);
  if (bind(nat(s), reinterpret_cast<const sockaddr*>(&sa), sizeof sa) != 0) {
    set_err(e, last_error(), false);
    close_sock(s);
    return kBadSock;
  }
  return s;
}

bool udp_send(sock_t s, const V4& to, const std::string& data, IoErr* e) {
  const sockaddr_in sa = to_sa(to);
  const int n = static_cast<int>(sendto(nat(s), data.data(), static_cast<int>(data.size()), 0,
                                        reinterpret_cast<const sockaddr*>(&sa), sizeof sa));
  if (n < 0) {
    set_err(e, last_error(), false);
    return false;
  }
  return true;
}

int udp_recv(sock_t s, char* buf, int len, V4* from, int timeout_ms, IoErr* e) {
  const int w = wait_ready(s, false, timeout_ms < 0 ? 0 : timeout_ms);
  if (w == 0) {
#if defined(_WIN32)
    set_err(e, WSAETIMEDOUT, true);
#else
    set_err(e, EAGAIN, true);
#endif
    return -1;
  }
  if (w < 0) {
    set_err(e, last_error(), false);
    return -1;
  }
  sockaddr_in sa;
  socklen_t sl = sizeof sa;
  const int n = static_cast<int>(recvfrom(nat(s), buf, len, 0, reinterpret_cast<sockaddr*>(&sa), &sl));
  if (n < 0) {
    set_err(e, last_error(), false);
    return -1;
  }
  if (from) *from = from_sa(sa);
  return n;
}

bool tcp_port_free(uint16_t port, std::string* err) {
  init();
  const sock_t s = wrap(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (s == kBadSock) {
    if (err) *err = error_text(last_error());
    return false;
  }
#if !defined(_WIN32)
  int one = 1;   // Rust's TcpListener::bind sets SO_REUSEADDR on Unix (TIME_WAIT does not count as "in use")
  setsockopt(nat(s), SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#endif
  V4 any;
  any.port = port;
  const sockaddr_in sa = to_sa(any);
  bool ok = bind(nat(s), reinterpret_cast<const sockaddr*>(&sa), sizeof sa) == 0 && listen(nat(s), 1) == 0;
  if (!ok && err) *err = error_text(last_error());
  close_sock(s);
  return ok;
}

bool udp_port_free(uint16_t port, std::string* err) {
  IoErr e;
  const sock_t s = udp_socket(false, &e, port);
  if (s == kBadSock) {
    if (err) *err = error_text(e.os_error);
    return false;
  }
  close_sock(s);
  return true;
}

// [SEC-2] one bounded read (lobby_chan_client.cpp reads B2L/3 frames with it)
int recv_some(sock_t s, char* buf, int cap, int timeout_ms, IoErr* e) {
  for (;;) {
    const int w = wait_ready(s, false, timeout_ms);
    if (w == 0) {
#if defined(_WIN32)
      set_err(e, WSAETIMEDOUT, true);
#else
      set_err(e, EAGAIN, true);
#endif
      return -1;
    }
    if (w < 0) {
      set_err(e, last_error(), false);
      return -1;
    }
    const int n = static_cast<int>(recv(nat(s), buf, cap, 0));
    if (n < 0) {
#if !defined(_WIN32)
      if (errno == EINTR) continue;
#endif
      set_err(e, last_error(), false);
      return -1;
    }
    return n;
  }
}

std::string ios_if_kind(const std::string& name) {
  if (name == "en0") return "wlan0";
  if (name.compare(0, 2, "en") == 0) return "eth" + name.substr(2);
  return name.compare(0, 6, "bridge") == 0 ? "eth" + name.substr(6) : name;
}

std::string pick_lan_ipv4(const std::vector<std::pair<std::string, std::string>>& ifs, const std::string& def) {
  auto is = [](const std::string& name, const char* prefix) { return name.compare(0, std::strlen(prefix), prefix) == 0; };
  std::string wifi, eth;
  for (const auto& [name, ip] : ifs) {
    const bool w = is(name, "wlan"), en = is(name, "eth");
    if (ip.empty() || !(w || en)) continue;
    if (ip == def) return def;
    if (w && wifi.empty()) wifi = ip;
    if (en && eth.empty()) eth = ip;
  }
  if (!wifi.empty()) return wifi;
  if (!eth.empty()) return eth;
  return def;
}

// ── [3.7 Q-IOS5] the network behind the address ──

int LanIf::prefix() const {
  int n = 0;
  for (uint32_t m = mask; (m & 0x80000000u) != 0; m <<= 1) ++n;
  return n;
}

bool lan_host(const LanIf& n, uint32_t ip) { return ((ip ^ n.ip) & n.mask) == 0 && ip != (n.ip & n.mask) && ip != n.broadcast(); }

std::vector<uint32_t> sweep_blocks(const LanIf& n) {
  const int64_t own = n.ip >> 8, first = (n.ip & n.mask) >> 8, last = n.broadcast() >> 8;
  std::vector<uint32_t> out = {uint32_t(own)};
  for (int64_t d = 1; int(out.size()) < kSweepBlocks && (own + d <= last || own - d >= first); ++d) {
    if (own + d <= last) out.push_back(uint32_t(own + d));
    if (own - d >= first && int(out.size()) < kSweepBlocks) out.push_back(uint32_t(own - d));
  }
  return out;
}

std::vector<uint32_t> far_slice(const LanIf& n, size_t* at, bool* round, bool whole) {
  std::vector<uint32_t> out;
  if (n.mask == 0 || n.prefix() >= 24) return out;
  const std::vector<uint32_t> blocks = sweep_blocks(n);
  const size_t total = blocks.size() * 256, want = 128;
  auto own24 = [&](uint32_t ip) { return ip >> 8 == n.ip >> 8 && (ip & 255) != 0 && (ip & 255) != 255; };
  for (size_t k = 0; k < total && out.size() < want; ++k) {
    const uint32_t ip = blocks[*at / 256] << 8 | uint32_t(*at % 256);
    if (lan_host(n, ip) && !own24(ip)) out.push_back(ip);
    if (++*at == total) {
      *at = 0;
      *round = true;
      break;
    }
  }
  if (whole)
    for (const uint32_t ip : {(n.ip & n.mask) + 1, n.broadcast() - 1})
      if (!own24(ip) && std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
  return out;
}

LanIf pick_lan_if(const std::vector<LanIf>& ifs, uint32_t ip) {
  auto real_lan = [](const LanIf& i) {   // /31 and /32: a tunnel's or a router's own link, no network to look in
    return i.lan && i.prefix() >= 8 && i.prefix() <= 30;
  };
  for (const LanIf& i : ifs)
    if (i.ip == ip && real_lan(i)) return i;
  for (const LanIf& i : ifs) {
    const uint32_t a = i.ip;
    const bool priv = (a >> 24) == 10 || (a >> 20) == 0xAC1 || (a >> 16) == 0xC0A8;
    bool other = false;   // a virtual machine's, a container's or a tunnel's network on this same computer
    for (const char* v : {"bridge", "vmnet", "vnic", "vboxnet", "virbr", "docker", "br-", "veth", "utun", "tun", "tap", "wg", "zt", "awdl", "llw", "ap"})
      other = other || i.name.compare(0, std::strlen(v), v) == 0;
    if (priv && !other && real_lan(i)) return i;
  }
  LanIf guess;
  guess.ip = ip;
  return guess;
}

LanIf (*g_console_lan_if)() = nullptr;

std::vector<LanIf> lan_interfaces() {
  std::vector<LanIf> out;
#if defined(BLT2_GETIFADDRS)
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) != 0) return out;
  for (const ifaddrs* a = list; a != nullptr; a = a->ifa_next) {
    if (a->ifa_addr == nullptr || a->ifa_addr->sa_family != AF_INET || a->ifa_name == nullptr) continue;
    if ((a->ifa_flags & IFF_LOOPBACK) != 0 || (a->ifa_flags & IFF_UP) == 0) continue;
    LanIf i;
    i.name = a->ifa_name;
    i.ip = from_sa(*reinterpret_cast<const sockaddr_in*>(a->ifa_addr)).ip;
    if (a->ifa_netmask != nullptr) i.mask = ntohl(reinterpret_cast<const sockaddr_in*>(a->ifa_netmask)->sin_addr.s_addr);
    i.lan = (a->ifa_flags & IFF_BROADCAST) != 0 && (a->ifa_flags & IFF_POINTOPOINT) == 0;
    if (i.ip != 0 && (i.ip >> 16) != 0xA9FEu) out.push_back(i);
  }
  freeifaddrs(list);
#elif defined(_WIN32)
  IoErr e;
  const sock_t s = udp_socket(false, &e);
  if (s == kBadSock) return out;
  INTERFACE_INFO info[64];
  DWORD n = 0;
  if (WSAIoctl(nat(s), SIO_GET_INTERFACE_LIST, nullptr, 0, info, sizeof info, &n, nullptr, nullptr) == 0) {
    for (DWORD k = 0; k < n / sizeof info[0]; ++k) {
      const u_long f = info[k].iiFlags;
      if ((f & IFF_LOOPBACK) != 0 || (f & IFF_UP) == 0) continue;
      LanIf i;
      i.ip = from_sa(info[k].iiAddress.AddressIn).ip;
      i.mask = from_sa(info[k].iiNetmask.AddressIn).ip;
      i.lan = (f & IFF_BROADCAST) != 0 && (f & IFF_POINTTOPOINT) == 0;
      if (i.ip != 0 && (i.ip >> 16) != 0xA9FEu) out.push_back(i);
    }
  }
  close_sock(s);
#endif
  if (g_console_lan_if != nullptr)
    if (const LanIf i = g_console_lan_if(); i.ip != 0) out.push_back(i);
  return out;
}

#if defined(BLT2_PHONE_LAN_ADDRESS)
static std::string local_ipv4_default_route();

std::string local_ipv4() {
  // [AND-8] the LAN screen probes the /24 of this address: on a phone it must be the Wi-Fi's, also when the default route is
  // mobile data (a Wi-Fi without internet) or a VPN. Falls back to the default-route address below.
  std::vector<std::pair<std::string, std::string>> ifs;
  ifaddrs* list = nullptr;
  if (getifaddrs(&list) == 0) {
    for (const ifaddrs* a = list; a != nullptr; a = a->ifa_next) {
      if (a->ifa_addr == nullptr || a->ifa_addr->sa_family != AF_INET || a->ifa_name == nullptr) continue;
      if ((a->ifa_flags & IFF_LOOPBACK) != 0 || ((a->ifa_flags & IFF_UP) == 0 && a->ifa_flags != 0)) continue;
      const V4 v = from_sa(*reinterpret_cast<const sockaddr_in*>(a->ifa_addr));
#if defined(__APPLE__)   // [3.7 Q-IOS2] a link-local address is no Wi-Fi link
      if (v.ip != 0 && (v.ip >> 16) != 0xA9FEu) ifs.emplace_back(ios_if_kind(a->ifa_name), v.ip_str());
#else
      if (v.ip != 0) ifs.emplace_back(a->ifa_name, v.ip_str());
#endif
    }
    freeifaddrs(list);
  }
  const std::string def = local_ipv4_default_route();
#if defined(__APPLE__)
  if (std::none_of(ifs.begin(), ifs.end(), [](const auto& i) { return i.first.compare(0, 4, "wlan") == 0 || i.first.compare(0, 3, "eth") == 0; })) return {};
#endif
  return pick_lan_ipv4(ifs, def);
}

static std::string local_ipv4_default_route() {
#else
std::string local_ipv4() {
#endif
  IoErr e;
  const sock_t s = udp_socket(false, &e);
  if (s == kBadSock) return {};
  V4 to;
  parse_ipv4("8.8.8.8", to.ip);
  to.port = 80;
  const sockaddr_in sa = to_sa(to);
  std::string out;
  if (connect(nat(s), reinterpret_cast<const sockaddr*>(&sa), sizeof sa) == 0) {
    sockaddr_in me;
    socklen_t len = sizeof me;
    if (getsockname(nat(s), reinterpret_cast<sockaddr*>(&me), &len) == 0) {
      const V4 v = from_sa(me);
      if (v.ip != 0) out = v.ip_str();
    }
  }
  close_sock(s);
  return out;
}

}  // namespace blt2::app::net
