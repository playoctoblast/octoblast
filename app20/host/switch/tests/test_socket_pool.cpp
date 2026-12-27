// app20/host/switch/tests/test_socket_pool.cpp -- console C3 fix (docs/V3_LANHOST.md §11): the Switch's BSD socket buffer
// pool (socket_pool.h) against the sockets a LAN-hosted match holds. The model is calibrated on both console runs: it
// must reproduce C3 (no TCP socket left after the relay link: every lobby poll failed) and C2 (one left: played), and the
// app's pool must hold an 8-player LAN-hosted match with spare room. The pre-fix pool (libnx's, as main_switch.cpp asked
// before) fails that check; the app's passes. probe() runs on the desk as a smoke test (the desk has no such pool).
#include "socket_pool.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

using namespace blt2::switch_host::socket_pool;

// the pool main_switch.cpp asked for before the fix: libnx's default config, num_bsd_sessions 8
Config pre_fix() {
  Config c = libnx_default();
  c.sessions = 8;
  return c;
}

bool fits(const Config& c, const Held& h) { return held_bytes(c, h) <= pool_bytes(c); }

// the requirement: an 8-player LAN-hosted match (every child count 1..7) fits with >= 4 TCP sockets to spare
// (TCP autotuning growth, a poll that overlaps the next, a discovery answer)
bool holds_lan_host_matches(const Config& c) {
  for (unsigned children = 1; children <= 7; ++children) {
    const Held h = lan_host_match_peak(children);
    if (!fits(c, h) || tcp_sockets_free(c, h) < 4) return false;
  }
  return true;
}

void libnx_formula() {
  CHECK(pool_bytes(libnx_default()) == 0x234000);   // 4 x page_round(0x40000 + 0x40000 + 0x2400 + 0xA500)
  CHECK(pool_bytes(libnx_default()) == 2310144);
  CHECK(pool_bytes(app_config(8)) == 4620288);
  CHECK(tcp_socket_bytes(libnx_default()) == 98304);
  CHECK(udp_socket_bytes(libnx_default()) == 51456);
  CHECK(relay_socket_bytes() == 2097152);
  Config fixed = libnx_default();   // max 0: the buffer is fixed at its initial size
  fixed.tcp_tx_max = fixed.tcp_rx_max = 0;
  CHECK(pool_bytes(fixed) == 4ull * ((0x8000 + 0x10000 + 0x2400 + 0xA500 + 0xFFF) & ~0xFFFull));
}

// C3 (in-process server + voice, then the relay link): ~11.8 KB left, no TCP socket fits
void c3_reproduces() {
  const Held c3{1, 2, 1};   // relay link; UDP: the server's relay socket, voice; TCP: the server's listener
  CHECK(pool_bytes(pre_fix()) - held_bytes(pre_fix(), c3) == 11776);
  CHECK(tcp_sockets_free(pre_fix(), c3) == 0);
  // before the link the lobby worked (polls answered while the room filled and the game started)
  CHECK(tcp_sockets_free(pre_fix(), Held{0, 2, 1}) >= 3);
  // the same moment on the app's pool
  CHECK(tcp_sockets_free(app_config(8), c3) >= 20);
}

// C2 (the VPS relay: no in-process server): relay link + voice left ~161 KB, one lobby TCP socket at a time
void c2_calibration() {
  const Held c2{1, 1, 0};
  CHECK(pool_bytes(pre_fix()) - held_bytes(pre_fix(), c2) == 161536);
  CHECK(tcp_sockets_free(pre_fix(), c2) == 1);
}

void pre_fix_fails_app_passes() {
  CHECK(!holds_lan_host_matches(pre_fix()));                // C3: fails already with one child
  CHECK(!fits(pre_fix(), lan_host_match_peak(1)));
  CHECK(holds_lan_host_matches(app_config(8)));
  CHECK(holds_lan_host_matches(app_config(6)));             // the fallback session counts keep the pool
  CHECK(holds_lan_host_matches(app_config(4)));
  CHECK(holds_lan_host_matches(app_config(3)));             // the default-session path (token novoice)
  CHECK(tcp_sockets_free(app_config(8), lan_host_match_peak(7)) == 14);
}

void app_config_changes_only_the_pool() {
  const Config a = app_config(8);
  CHECK(same_buffers(a, libnx_default()));                  // no socket's own buffer sizes change
  CHECK(a.sessions == 8);
  CHECK(a.sb_efficiency >= 1 && a.sb_efficiency <= 8);      // libnx's documented range
  CHECK(a.sb_efficiency == kAppEfficiency);
  CHECK(pool_bytes(a) == 2 * pool_bytes(libnx_default()));
}

void attempts_fall_back_to_the_old_pool() {
  const auto v = init_attempts({8u, 6u, 4u});
  CHECK(v.size() == 6);
  if (v.size() != 6) return;
  const unsigned want[] = {8, 6, 4};
  for (unsigned i = 0; i < 3; ++i) {
    CHECK(v[i].sb_efficiency == kAppEfficiency && v[i].sessions == want[i] && same_buffers(v[i], libnx_default()));
    CHECK(v[3 + i].sb_efficiency == libnx_default().sb_efficiency && v[3 + i].sessions == want[i] &&
          same_buffers(v[3 + i], libnx_default()));
  }
  CHECK(describe(v[0]) == "pool 4620288 B (sb_efficiency 8, 8 BSD sessions)");
  CHECK(describe(v[3]) == "pool 2310144 B (sb_efficiency 4, 8 BSD sessions)");
}

// the model's relay figure is wm_net.cpp's (frozen): if that file ever asks other sizes, this fails
void relay_size_is_wm_net_s() {
#if defined(BLT2_WM_NET_CPP)
  std::ifstream f(BLT2_WM_NET_CPP);
  std::stringstream ss;
  ss << f.rdbuf();
  const std::string src = ss.str();
  CHECK(!src.empty());
  const auto at = src.find("int sz = 1 << 20;");
  CHECK(at != std::string::npos);
  if (at != std::string::npos) {
    const std::string next = src.substr(at, 400);
    CHECK(next.find("SO_RCVBUF, reinterpret_cast<const char*>(&sz)") != std::string::npos);
    CHECK(next.find("SO_SNDBUF, reinterpret_cast<const char*>(&sz)") != std::string::npos);
  }
  CHECK((1 << 20) == static_cast<int>(kRelaySockBuf));
#else
  CHECK(false && "BLT2_WM_NET_CPP not set");
#endif
}

void probe_smoke() {
#if !defined(_WIN32)
  const ProbeResult r = probe(4);
  CHECK(r.udp_ok);
  CHECK(r.rcv_ok && r.snd_ok);          // the desk grants 1 MiB
  CHECK(r.tcp_cap == 4 && r.tcp_open == 4 && r.tcp_errno == 0);
  const std::string line = describe(r, app_config(8));
  CHECK(line.find("pool 4620288 B") != std::string::npos);
  CHECK(line.find("4 of 4 TCP sockets (all opened)") != std::string::npos);
  CHECK(line.find("the pool model says 25 fit here (the C3 pool: 2)") != std::string::npos);
  std::printf("  desk probe: %s\n", line.c_str());
  ProbeResult refused = r;
  refused.tcp_open = 2;
  refused.tcp_errno = 55;
  CHECK(describe(refused, pre_fix()).find("2 of 4 TCP sockets (refused: errno 55") != std::string::npos);
#endif
}

}  // namespace

int main() {
  libnx_formula();
  c3_reproduces();
  c2_calibration();
  pre_fix_fails_app_passes();
  app_config_changes_only_the_pool();
  attempts_fall_back_to_the_old_pool();
  relay_size_is_wm_net_s();
  probe_smoke();
  if (g_fail) {
    std::fprintf(stderr, "socket_pool: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("socket_pool: OK\n");
  return 0;
}
