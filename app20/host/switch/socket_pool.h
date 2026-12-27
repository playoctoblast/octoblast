// app20/host/switch/socket_pool.h -- console C3 fix (4 Nov 2026, docs/V3_LANHOST.md §11): the size of the process's BSD
// socket buffer pool on the Switch, and a model of what the app's sockets reserve from it.
//
// libnx's socketInitialize hands the bsd:u service one transfer memory block per process: the socket buffer pool. Its size
// is sb_efficiency x page_round(tcp_tx_max + tcp_rx_max + udp_tx + udp_rx) (libnx bsd.c; read back from the libnx.a of
// devkitPro used here). The service's FreeBSD-derived stack reserves each socket's buffer high-water marks from that pool:
// a new TCP socket reserves tcp_tx + tcp_rx (0x8000 + 0x10000 = 96 KiB), a UDP socket udp_tx + udp_rx (51,456 B), and
// SO_RCVBUF / SO_SNDBUF re-reserve at the asked size. A socket that does not fit is refused (ENOBUFS); a listener cannot
// take a new connection (the peer sees a reset). This is the mechanism inferred for C3; the probe below measures it on the
// console.
//
// C3 (Switch V1 as the LAN host, NRO 916f08ec, 4 Nov 2026): the station's relay socket (wp2/net_src/wm_net.cpp, frozen:
// SO_RCVBUF = SO_SNDBUF = 1 MiB, return values not checked) took 2 MiB of the default 2,310,144 B pool when the match
// linked; with the in-process server's UDP socket and TCP listener and the voice client's UDP socket ~11.8 KB were left,
// less than one TCP socket. Every lobby poll after that failed (the Switch's own to 127.0.0.1 at once, the Mac's with
// "Connection reset by peer"); after 8 failed polls both apps judged the server lost (app_state.cpp update_lost_rule)
// and ended the DataSharing session ~9 s after the link, at set 111 in both runs. C2 (the same Switch as parent on the VPS
// relay, no in-process server) left ~161 KB, one lobby TCP socket at a time, and played.
//
// The fix: the app asks for sb_efficiency 8 (libnx's default is 4; 8 is FreeBSD's own default and the top of the
// documented 1-8 range). Every other field stays libnx's default, so no socket's own buffer sizes change; only the pool
// doubles, to 4,620,288 B: room for the relay socket, the in-process server and voice, the station's own poll and all 7
// children's polls at once, with ~14 TCP sockets to spare (test_socket_pool.cpp). main_switch.cpp falls back to the old
// pool when the larger one is refused, so nothing gets worse than before.
//
// Portable (no libnx): the model runs in the host tests; probe() uses BSD sockets (the console, or the desk).
#pragma once

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace blt2::switch_host::socket_pool {

// libnx's SocketInitConfig without the service type (main_switch.cpp copies the fields to and from the real struct).
// The defaults are libnx's g_defaultSocketInitConfig (socket.c), as read from the devkitPro libnx.a on 4 Nov 2026.
struct Config {
  uint32_t tcp_tx = 0x8000;
  uint32_t tcp_rx = 0x10000;
  uint32_t tcp_tx_max = 0x40000;
  uint32_t tcp_rx_max = 0x40000;
  uint32_t udp_tx = 0x2400;
  uint32_t udp_rx = 0xA500;
  uint32_t sb_efficiency = 4;
  uint32_t sessions = 3;
};

constexpr bool same_buffers(const Config& a, const Config& b) {
  return a.tcp_tx == b.tcp_tx && a.tcp_rx == b.tcp_rx && a.tcp_tx_max == b.tcp_tx_max && a.tcp_rx_max == b.tcp_rx_max &&
         a.udp_tx == b.udp_tx && a.udp_rx == b.udp_rx;
}

constexpr Config libnx_default() { return Config{}; }

// libnx bsd.c: the transfer memory size for a config (max sizes 0 = fixed at the initial size)
constexpr uint64_t pool_bytes(const Config& c) {
  const uint64_t tx = c.tcp_tx_max != 0 ? c.tcp_tx_max : c.tcp_tx;
  const uint64_t rx = c.tcp_rx_max != 0 ? c.tcp_rx_max : c.tcp_rx;
  const uint64_t sum = tx + rx + c.udp_tx + c.udp_rx;
  return uint64_t(c.sb_efficiency) * ((sum + 0xFFF) & ~uint64_t(0xFFF));
}

constexpr uint64_t tcp_socket_bytes(const Config& c) { return uint64_t(c.tcp_tx) + c.tcp_rx; }
constexpr uint64_t udp_socket_bytes(const Config& c) { return uint64_t(c.udp_tx) + c.udp_rx; }

// wp2/net_src/wm_net.cpp (frozen, NET_SRC_SHA256.txt): the station's relay UDP socket asks SO_RCVBUF = SO_SNDBUF = 1 MiB
constexpr uint32_t kRelaySockBuf = 1u << 20;
constexpr uint64_t relay_socket_bytes() { return 2ull * kRelaySockBuf; }

// The app's pool: libnx's buffers, sb_efficiency 8.
constexpr uint32_t kAppEfficiency = 8;
constexpr Config app_config(uint32_t sessions) {
  Config c;
  c.sb_efficiency = kAppEfficiency;
  c.sessions = sessions;
  return c;
}

// What the process holds at one moment (each relay link = one socket at 1 MiB + 1 MiB).
struct Held {
  unsigned relay_links = 0;
  unsigned udp = 0;
  unsigned tcp = 0;
};

constexpr uint64_t held_bytes(const Config& c, const Held& h) {
  return h.relay_links * relay_socket_bytes() + h.udp * udp_socket_bytes(c) + h.tcp * tcp_socket_bytes(c);
}

// How many more TCP sockets fit beside what is held (0 when even the held set does not fit).
constexpr uint64_t tcp_sockets_free(const Config& c, const Held& h) {
  const uint64_t pool = pool_bytes(c), used = held_bytes(c, h);
  return used >= pool ? 0 : (pool - used) / tcp_socket_bytes(c);
}

// The peak of a LAN-hosted match with `children` other stations (at most 7): the station's relay link; UDP: the
// in-process server's relay socket, the voice client's, one more (LAN discovery or the short local-IP probe); TCP: the
// server's listener, the station's own lobby poll (both ends over 127.0.0.1) and every child's poll accepted at once.
constexpr Held lan_host_match_peak(unsigned children) {
  Held h;
  h.relay_links = 1;
  h.udp = 3;
  h.tcp = 1 + 2 + children;
  return h;
}

// The configs main_switch.cpp tries in order: the app's pool with each session count, then libnx's pool with each
// (the pre-fix behaviour), so a refused larger pool falls back to exactly what ran before.
std::vector<Config> init_attempts(std::initializer_list<uint32_t> sessions);

// "pool 4620288 B (sb_efficiency 8, 8 BSD sessions)"
std::string describe(const Config& c);

// Console check (NRO token lanhost; main_switch.cpp right after socketInitialize, before any other socket exists): a UDP
// socket asks the relay socket's SO_RCVBUF / SO_SNDBUF, then TCP sockets are opened until one is refused or `tcp_cap` are
// open; everything is closed again. On the C3 pool the model says 2 TCP sockets fit here, on the app's pool 25.
struct ProbeResult {
  bool udp_ok = false;
  int udp_errno = 0;
  bool rcv_ok = false, snd_ok = false;
  int rcv_errno = 0, snd_errno = 0;
  int rcvbuf = -1, sndbuf = -1;   // getsockopt after the setsockopt
  unsigned tcp_cap = 0;
  unsigned tcp_open = 0;
  int tcp_errno = 0;              // the refusal that stopped the count (0 = reached tcp_cap)
};
ProbeResult probe(unsigned tcp_cap);

// The probe's log line, with the model's figure for the same pool.
std::string describe(const ProbeResult& r, const Config& c);

}  // namespace blt2::switch_host::socket_pool
