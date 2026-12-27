// app20/host/switch/socket_pool.cpp -- see socket_pool.h (console C3 fix, docs/V3_LANHOST.md §11).
#include "socket_pool.h"

#include <cerrno>
#include <cstdio>
#include <cstring>

#if !defined(_WIN32)
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace blt2::switch_host::socket_pool {

std::vector<Config> init_attempts(std::initializer_list<uint32_t> sessions) {
  std::vector<Config> out;
  for (uint32_t s : sessions) out.push_back(app_config(s));
  for (uint32_t s : sessions) {
    Config c = libnx_default();
    c.sessions = s;
    out.push_back(c);
  }
  return out;
}

std::string describe(const Config& c) {
  char b[128];
  std::snprintf(b, sizeof b, "pool %llu B (sb_efficiency %u, %u BSD sessions)",
                static_cast<unsigned long long>(pool_bytes(c)), unsigned(c.sb_efficiency), unsigned(c.sessions));
  return b;
}

#if !defined(_WIN32)
ProbeResult probe(unsigned tcp_cap) {
  ProbeResult r;
  r.tcp_cap = tcp_cap;
  const int u = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (u < 0) {
    r.udp_errno = errno;
    return r;
  }
  r.udp_ok = true;
  const int sz = static_cast<int>(kRelaySockBuf);   // what wm_net.cpp asks for the relay socket
  r.rcv_ok = ::setsockopt(u, SOL_SOCKET, SO_RCVBUF, &sz, sizeof sz) == 0;
  if (!r.rcv_ok) r.rcv_errno = errno;
  r.snd_ok = ::setsockopt(u, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz) == 0;
  if (!r.snd_ok) r.snd_errno = errno;
  socklen_t l = sizeof r.rcvbuf;
  if (::getsockopt(u, SOL_SOCKET, SO_RCVBUF, &r.rcvbuf, &l) != 0) r.rcvbuf = -1;
  l = sizeof r.sndbuf;
  if (::getsockopt(u, SOL_SOCKET, SO_SNDBUF, &r.sndbuf, &l) != 0) r.sndbuf = -1;
  std::vector<int> tcp;
  tcp.reserve(tcp_cap);
  while (tcp.size() < tcp_cap) {
    const int s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) {
      r.tcp_errno = errno;
      break;
    }
    tcp.push_back(s);
  }
  r.tcp_open = static_cast<unsigned>(tcp.size());
  for (int s : tcp) ::close(s);
  ::close(u);
  return r;
}
#else
ProbeResult probe(unsigned tcp_cap) {
  ProbeResult r;
  r.tcp_cap = tcp_cap;
  return r;
}
#endif

std::string describe(const ProbeResult& r, const Config& c) {
  const Held relay_only{1, 0, 0};
  std::string s = "socket pool probe: " + describe(c) + "; ";
  if (!r.udp_ok) {
    s += "UDP socket refused (errno " + std::to_string(r.udp_errno) + " " + std::strerror(r.udp_errno) + ")";
    return s;
  }
  auto opt = [](const char* name, bool ok, int err, int got) {
    std::string o = std::string(name) + (ok ? " ok" : " REFUSED (errno " + std::to_string(err) + " " + std::strerror(err) + ")");
    o += " (reads " + std::to_string(got) + ")";
    return o;
  };
  s += "a relay-sized UDP socket (SO_RCVBUF / SO_SNDBUF 1 MiB, as wm_net.cpp): " +
       opt("rcvbuf", r.rcv_ok, r.rcv_errno, r.rcvbuf) + ", " + opt("sndbuf", r.snd_ok, r.snd_errno, r.sndbuf) +
       "; then " + std::to_string(r.tcp_open) + " of " + std::to_string(r.tcp_cap) + " TCP sockets";
  if (r.tcp_open < r.tcp_cap) {
    s += " (refused: errno " + std::to_string(r.tcp_errno) + " " + std::strerror(r.tcp_errno) + ")";
  } else {
    s += " (all opened)";
  }
  s += "; the pool model says " + std::to_string(tcp_sockets_free(c, relay_only)) + " fit here (the C3 pool: " +
       std::to_string(tcp_sockets_free(libnx_default(), relay_only)) + ")";
  return s;
}

}  // namespace blt2::switch_host::socket_pool
