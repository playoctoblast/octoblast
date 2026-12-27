// app20/lansrv/src/net_os.cpp -- see net_os.h.
#include "net_os.h"

#include <chrono>

#include <cstring>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#else
#if defined(__SWITCH__)
#include <switch.h>
#endif
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#endif

namespace lansrv::net {

namespace {

sockaddr_in addr_of(Ip4 ip, uint16_t port) {
  sockaddr_in a;
  std::memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(ip);
  return a;
}

bool set_nonblocking(sock_t s) {
#if defined(_WIN32)
  u_long on = 1;
  return ioctlsocket(static_cast<SOCKET>(s), FIONBIO, &on) == 0;
#else
  const int fl = fcntl(s, F_GETFL, 0);
  return fl >= 0 && fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0;
#endif
}

bool would_block() {
#if defined(_WIN32)
  const int e = WSAGetLastError();
  return e == WSAEWOULDBLOCK;
#else
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

std::string last_error() {
#if defined(_WIN32)
  return "WSA error " + std::to_string(WSAGetLastError());
#else
  return std::strerror(errno);
#endif
}

}  // namespace

bool init() {
#if defined(_WIN32)
  WSADATA w;
  return WSAStartup(MAKEWORD(2, 2), &w) == 0;
#else
  return true;
#endif
}

void close_sock(sock_t s) {
  if (s == BAD_SOCK) return;
#if defined(_WIN32)
  closesocket(static_cast<SOCKET>(s));
#else
  ::close(s);
#endif
}

sock_t udp_bind(Ip4 ip, uint16_t port, std::string* err) {
  sock_t s = static_cast<sock_t>(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
  if (s == BAD_SOCK) {
    if (err) *err = last_error();
    return BAD_SOCK;
  }
  // blt2-server's UdpSocket::bind sets no SO_REUSEADDR; broadcast is not needed (replies are unicast)
  sockaddr_in a = addr_of(ip, port);
  if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || !set_nonblocking(s)) {
    if (err) *err = last_error();
    close_sock(s);
    return BAD_SOCK;
  }
  return s;
}

sock_t tcp_listen(Ip4 ip, uint16_t port, std::string* err) {
  sock_t s = static_cast<sock_t>(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
  if (s == BAD_SOCK) {
    if (err) *err = last_error();
    return BAD_SOCK;
  }
#if !defined(_WIN32)
  int one = 1;  // as std's TcpListener::bind on Unix
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#endif
  sockaddr_in a = addr_of(ip, port);
  if (::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(s, 128) != 0 || !set_nonblocking(s)) {
    if (err) *err = last_error();
    close_sock(s);
    return BAD_SOCK;
  }
  return s;
}

int udp_recv(sock_t s, uint8_t* buf, size_t cap, Ip4* ip, uint16_t* port) {
  sockaddr_in a;
  socklen_t al = sizeof a;
#if defined(_WIN32)
  const int n = ::recvfrom(static_cast<SOCKET>(s), reinterpret_cast<char*>(buf), static_cast<int>(cap), 0,
                           reinterpret_cast<sockaddr*>(&a), &al);
#else
  const ssize_t n = ::recvfrom(s, buf, cap, 0, reinterpret_cast<sockaddr*>(&a), &al);
#endif
  if (n < 0) return would_block() ? 0 : -1;
  if (a.sin_family != AF_INET) return -1;
  *ip = ntohl(a.sin_addr.s_addr);
  *port = ntohs(a.sin_port);
  return static_cast<int>(n);
}

bool udp_send(sock_t s, const uint8_t* data, size_t n, Ip4 ip, uint16_t port) {
  sockaddr_in a = addr_of(ip, port);
#if defined(_WIN32)
  return ::sendto(static_cast<SOCKET>(s), reinterpret_cast<const char*>(data), static_cast<int>(n), 0,
                  reinterpret_cast<sockaddr*>(&a), sizeof a) == static_cast<int>(n);
#else
  return ::sendto(s, data, n, 0, reinterpret_cast<sockaddr*>(&a), sizeof a) == static_cast<ssize_t>(n);
#endif
}

sock_t tcp_accept(sock_t l, Ip4* ip) {
  sockaddr_in a;
  socklen_t al = sizeof a;
  sock_t c = static_cast<sock_t>(::accept(l, reinterpret_cast<sockaddr*>(&a), &al));
  if (c == BAD_SOCK) return BAD_SOCK;
  if (a.sin_family != AF_INET || !set_nonblocking(c)) {
    close_sock(c);
    return BAD_SOCK;
  }
#if defined(__APPLE__)
  int one = 1;
  setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
  *ip = ntohl(a.sin_addr.s_addr);
  return c;
}

int tcp_read(sock_t s, uint8_t* buf, size_t cap, bool* eof) {
  *eof = false;
#if defined(_WIN32)
  const int n = ::recv(static_cast<SOCKET>(s), reinterpret_cast<char*>(buf), static_cast<int>(cap), 0);
#else
  const ssize_t n = ::recv(s, buf, cap, 0);
#endif
  if (n == 0) {
    *eof = true;
    return 0;
  }
  if (n < 0) return would_block() ? 0 : -1;
  return static_cast<int>(n);
}

int tcp_write(sock_t s, const uint8_t* data, size_t n) {
#if defined(_WIN32)
  const int w = ::send(static_cast<SOCKET>(s), reinterpret_cast<const char*>(data), static_cast<int>(n), 0);
#elif defined(MSG_NOSIGNAL)
  const ssize_t w = ::send(s, data, n, MSG_NOSIGNAL);
#else
  const ssize_t w = ::send(s, data, n, 0);
#endif
  if (w < 0) return would_block() ? 0 : -1;
  return static_cast<int>(w);
}

bool poll_fds(std::vector<PollFd>& fds, int timeout_ms) {
#if defined(_WIN32)
  std::vector<WSAPOLLFD> p(fds.size());
  for (size_t i = 0; i < fds.size(); ++i) {
    p[i].fd = static_cast<SOCKET>(fds[i].fd);
    p[i].events = static_cast<SHORT>((fds[i].want_read ? POLLRDNORM : 0) | (fds[i].want_write ? POLLWRNORM : 0));
    p[i].revents = 0;
  }
  const int r = p.empty() ? (Sleep(static_cast<DWORD>(timeout_ms)), 0) : WSAPoll(p.data(), static_cast<ULONG>(p.size()), timeout_ms);
  if (r < 0) return false;
  for (size_t i = 0; i < fds.size(); ++i) {
    fds[i].readable = (p[i].revents & (POLLRDNORM | POLLHUP)) != 0;
    fds[i].writable = (p[i].revents & POLLWRNORM) != 0;
    fds[i].error = (p[i].revents & (POLLERR | POLLNVAL)) != 0;
    fds[i].invalid = (p[i].revents & POLLNVAL) != 0;
  }
  return true;
#else
  std::vector<pollfd> p(fds.size());
  for (size_t i = 0; i < fds.size(); ++i) {
    p[i].fd = fds[i].fd;
    p[i].events = static_cast<short>((fds[i].want_read ? POLLIN : 0) | (fds[i].want_write ? POLLOUT : 0));
    p[i].revents = 0;
  }
  const int r = ::poll(p.data(), static_cast<nfds_t>(p.size()), timeout_ms);
  if (r < 0) return errno == EINTR;
  for (size_t i = 0; i < fds.size(); ++i) {
    fds[i].readable = (p[i].revents & (POLLIN | POLLHUP)) != 0;
    fds[i].writable = (p[i].revents & POLLOUT) != 0;
    fds[i].error = (p[i].revents & (POLLERR | POLLNVAL)) != 0;
    fds[i].invalid = (p[i].revents & POLLNVAL) != 0;
  }
  return true;
#endif
}

std::optional<std::string> detect_local_ip() {
  sock_t s = static_cast<sock_t>(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
  if (s == BAD_SOCK) return std::nullopt;
  sockaddr_in a = addr_of(0x08080808u, 80);
  std::optional<std::string> out;
  if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) {
    sockaddr_in me;
    socklen_t ml = sizeof me;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&me), &ml) == 0) out = ip4_str(ntohl(me.sin_addr.s_addr));
  }
  close_sock(s);
  return out;
}

uint64_t raw_clock_us() {
#if defined(_WIN32)
  // R-3: QueryPerformanceCounter for the resolution, GetTickCount64 for sleep (see QpcTickMerge).
  static QpcTickMerge merge;
  static const uint64_t freq = []() -> uint64_t {
    LARGE_INTEGER f;
    return QueryPerformanceFrequency(&f) && f.QuadPart > 0 ? static_cast<uint64_t>(f.QuadPart) : 0;
  }();
  const uint64_t tick = static_cast<uint64_t>(GetTickCount64()) * 1000;
  LARGE_INTEGER c;
  if (freq == 0 || !QueryPerformanceCounter(&c)) return tick;  // cannot happen on Windows XP+; the old clock if it did
  const uint64_t q = static_cast<uint64_t>(c.QuadPart);
  // whole seconds and remainder apart: q * 1e6 overflows 64 bits after ~5 hours at 10 MHz
  return merge.merge((q / freq) * 1000000 + (q % freq) * 1000000 / freq, tick);
#elif defined(__SWITCH__)
  // LS-8 (commit 7): the system tick (19.2 MHz), as the app's other Switch clocks (lansrv_spike, voice). It keeps
  // counting while the process is suspended by HOME; whether it counts through sleep is not relied on: the app's
  // applet hook reports a resume from sleep (Server::note_suspension) and the lobby's heartbeat reads the wall clock.
  return armTicksToNs(armGetSystemTick()) / 1000;
#else
#if defined(__linux__) && defined(CLOCK_BOOTTIME)
  const clockid_t id = CLOCK_BOOTTIME;
#else
  const clockid_t id = CLOCK_MONOTONIC;  // Apple: keeps counting while the machine sleeps
#endif
  timespec ts;
  clock_gettime(id, &ts);
  return static_cast<uint64_t>(ts.tv_sec) * 1000000 + static_cast<uint64_t>(ts.tv_nsec) / 1000;
#endif
}

uint64_t wall_clock_us() {
  const auto d = std::chrono::system_clock::now().time_since_epoch();
  const long long us = std::chrono::duration_cast<std::chrono::microseconds>(d).count();
  return us > 0 ? static_cast<uint64_t>(us) : 0;
}

}  // namespace lansrv::net
