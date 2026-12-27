// app20/host/switch/tests/test_lansrv_spike.cpp -- ruling 69 F4 S0 (stage 1 commit 7): the console spike's portable part on
// the desk, over loopback only (ephemeral ports): it benches, answers a discovery probe like a LAN server, answers ListRooms
// with an empty room list, records gaps and applet notes, and writes every section of its result file.
#include "lansrv_spike.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace spike = blt2::switch_host::lansrv_spike;

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

sockaddr_in lo(int port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(static_cast<uint16_t>(port));
  a.sin_addr.s_addr = htonl(0x7f000001u);
  return a;
}

bool readable(int fd, int ms) {
  pollfd p{fd, POLLIN, 0};
  return poll(&p, 1, ms) > 0;
}

std::string read_all(const std::string& path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

}  // namespace

int main(int argc, char** argv) {
  const std::string dir = argc > 1 ? argv[1] : "lansrv_spike_test_dir";
  const std::string out = dir + "/lansrv_spike.txt";
  std::remove(out.c_str());
  spike::Config c;
  c.out_path = out;
  c.discovery_port = 0;   // ephemeral (the console uses the lobby port)
  c.listen_ip = 0x7f000001u;   // loopback only on the desk (the console listens on every interface)
  c.listen_secs = 30;
  c.bench_scale = 10;
  c.build_note = "desk test";
  spike::start(c);
  CHECK(spike::running());
  int port = 0;
  for (int i = 0; i < 200 && port == 0; ++i) {   // the bench first (~3 s), then the listener
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    port = spike::bound_port();
  }
  CHECK(port > 0);
  spike::note_main_gap(0.1);   // too short: not kept
  spike::note_main_gap(6.5);
  spike::note_applet(3, 1);

  // a discovery probe: the reply is a V2 server answer with our nonce
  const int u = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  const sockaddr_in to = lo(port);
  const char probe[] = "BLT2_DISCOVER_V2 0123456789abcdef";
  sendto(u, probe, std::strlen(probe), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
  char b[512] = {0};
  ssize_t n = readable(u, 2000) ? recv(u, b, sizeof b - 1, 0) : -1;
  CHECK(n > 0);
  const std::string reply = n > 0 ? std::string(b, static_cast<size_t>(n)) : std::string();
  CHECK(reply.find("\"v\":2") != std::string::npos);
  CHECK(reply.find("\"nonce\":\"0123456789abcdef\"") != std::string::npos);
  CHECK(reply.find("\"lobby\":" + std::to_string(port)) != std::string::npos);
  CHECK(reply.find("\"proto\":2") != std::string::npos);
  close(u);
  CHECK(spike::probes_answered() >= 1);

  // ListRooms over TCP: an empty room list, one line
  const int t = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  CHECK(connect(t, reinterpret_cast<const sockaddr*>(&to), sizeof to) == 0);
  const char req[] = "\"ListRooms\"\n";
  send(t, req, std::strlen(req), 0);
  std::string resp;
  for (int i = 0; i < 20 && resp.find('\n') == std::string::npos; ++i) {
    if (!readable(t, 200)) continue;
    n = recv(t, b, sizeof b, 0);
    if (n <= 0) break;
    resp.append(b, static_cast<size_t>(n));
  }
  close(t);
  CHECK(resp == "{\"RoomList\":{\"rooms\":[]}}\n");

  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  spike::stop();
  CHECK(!spike::running());
  const std::string txt = read_all(out);
  for (const char* key : {"[setup]", "[bench]", "aead_seal_64B:", "aead_seal_1200B:", "session_keys:", "poll_timeout_1ms:",
                          "poll_timeout_16ms:", "udp_loopback_rtt", "tcp_loopback_rtt", "bsd_concurrency", "[listen]",
                          "[discovery]", "probe t=", "answered", "[tcp]", "accept t=", "ListRooms", "[gaps]",
                          "main_gap at=", "applet at=", "[end]", "stopped by the app"}) {
    if (txt.find(key) == std::string::npos) std::fprintf(stderr, "  missing in the file: %s\n", key);
    CHECK(txt.find(key) != std::string::npos);
  }
  CHECK(txt.find("tick=100 ms") == std::string::npos);   // the 0.1 s main gap is not kept
  if (g_fail) {
    std::fprintf(stderr, "lansrv_spike: %d failure(s)\n%s\n", g_fail, txt.c_str());
    return 1;
  }
  std::printf("lansrv_spike: OK (port %d)\n", port);
  return 0;
}
