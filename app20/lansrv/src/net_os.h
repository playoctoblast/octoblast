// app20/lansrv/src/net_os.h -- the few socket calls of the LAN server's IO shell (ruling 69 F4; docs/V3_LANSRV.md
// commit 4): POSIX on macOS/Linux and libnx (BSD sockets, commit 7), Winsock on Windows. IPv4 only, non-blocking,
// one poll() over everything (the Switch has few BSD sessions: one server thread, no blocking calls).
#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "lan_limits.h"

namespace lansrv::net {

#if defined(_WIN32)
using sock_t = uintptr_t;
constexpr sock_t BAD_SOCK = ~static_cast<uintptr_t>(0);
#else
using sock_t = int;
constexpr sock_t BAD_SOCK = -1;
#endif

bool init();  // WSAStartup on Windows; no-op elsewhere
void close_sock(sock_t s);
sock_t udp_bind(Ip4 ip, uint16_t port, std::string* err);
sock_t tcp_listen(Ip4 ip, uint16_t port, std::string* err);
// recvfrom: >0 bytes, 0 = nothing queued (would block), <0 = error (counted, the loop goes on)
int udp_recv(sock_t s, uint8_t* buf, size_t cap, Ip4* ip, uint16_t* port);
bool udp_send(sock_t s, const uint8_t* data, size_t n, Ip4 ip, uint16_t port);
// accept: a non-blocking connection or BAD_SOCK when none is waiting
sock_t tcp_accept(sock_t l, Ip4* ip);
// read/write: >0 bytes, 0 = would block, -1 = closed or failed
int tcp_read(sock_t s, uint8_t* buf, size_t cap, bool* eof);
int tcp_write(sock_t s, const uint8_t* data, size_t n);

struct PollFd {
  sock_t fd;
  bool want_read, want_write;
  bool readable = false, writable = false, error = false;
  bool invalid = false;  // POLLNVAL: the descriptor is no longer a socket (commit 7, LS-6)
};
// poll() / WSAPoll(); timeout in milliseconds. Returns false on a hard error.
bool poll_fds(std::vector<PollFd>& fds, int timeout_ms);

// The local IPv4 of the default route (a UDP connect, no packet sent): blt2-server's detect_local_ip.
std::optional<std::string> detect_local_ip();

// A monotonic microsecond clock that keeps running while the process is suspended or the machine sleeps
// (CLOCK_MONOTONIC on Apple, CLOCK_BOOTTIME on Linux, QueryPerformanceCounter merged with GetTickCount64 on Windows,
// R-3): the IO shell compares it with its own active time to see a suspension.
uint64_t raw_clock_us();

// R-3: the Windows raw clock. GetTickCount64 alone has a 10-16 ms resolution (15.625 ms by default), so
// every RTT sample, RTO/TLP deadline and auto-L history the relay takes from raw_clock_us() would be quantized to
// about one frame. QueryPerformanceCounter has sub-microsecond resolution (Windows XP and later) but its behaviour
// across a sleep depends on the machine, so QpcTickMerge keeps QPC for the resolution and the tick counter (which does
// count a sleep) for the suspension: v = qpc + offset, with offset fixed at the first call (so v starts at the
// tick value) and only ever raised, when the tick has run more than `slack_us` past v (QPC stopped in a sleep): the
// offset is then set so that v equals the tick again. v never goes backwards. Pure (the two readings are arguments)
// so that every platform's unit test can drive it; thread-safe.
class QpcTickMerge {
 public:
  explicit QpcTickMerge(uint64_t slack_us = 500000) : slack_us_(slack_us) {}
  uint64_t merge(uint64_t qpc_us, uint64_t tick_us) {
    std::lock_guard<std::mutex> g(mu_);
    if (!init_) {
      init_ = true;
      offset_ = tick_us - qpc_us;  // modular: QPC may be ahead of the tick after a fast startup
    }
    uint64_t v = qpc_us + offset_;
    if (static_cast<int64_t>(tick_us - v) > static_cast<int64_t>(slack_us_)) {
      offset_ = tick_us - qpc_us;
      v = tick_us;
    }
    if (static_cast<int64_t>(v - last_) < 0) v = last_;  // belt and braces: never backwards
    last_ = v;
    return v;
  }

 private:
  std::mutex mu_;
  uint64_t slack_us_;
  bool init_ = false;
  uint64_t offset_ = 0, last_ = 0;
};
// The wall clock in microseconds since the Unix epoch (std::chrono::system_clock): the lobby's heartbeat also
// counts a wall-clock gap as a suspension, as lobby.rs does (S2 deviation D8).
uint64_t wall_clock_us();

}  // namespace lansrv::net
