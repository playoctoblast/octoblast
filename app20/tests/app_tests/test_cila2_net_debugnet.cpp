// app20/tests/app_tests/test_cila2_net_debugnet.cpp -- [v3.1 CILA2-NET KI-S2-10] the runner debug server
// (session/debug_net.cpp, the real session's BLT2_RUNNER_DEBUG_PORT) survives a client that goes away in the middle of
// a reply: send() no longer raises SIGPIPE (MSG_NOSIGNAL / SO_NOSIGPIPE), which ended the app. A file of its own:
// debug_net.cpp and host/desktop/debug_port.cpp (test_cila2_net.cpp) both define file-scope socket helpers.

// compiled into this test (app_tests does not link the session library); first, so that on Windows winsock2.h comes
// before anything that could pull in windows.h
#include "session/debug_net.cpp"

#include <chrono>
#include <string>
#include <thread>

#include "test_main.h"

#if !defined(_WIN32)
#include <signal.h>
#include <sys/wait.h>

namespace {

int dn_free_port() {
  const int s = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t n = sizeof a;
  int port = 0;
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0 && getsockname(s, reinterpret_cast<sockaddr*>(&a), &n) == 0)
    port = ntohs(a.sin_port);
  close(s);
  return port;
}

int dn_connect(int port) {
  const int c = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(uint16_t(port));
  if (connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    close(c);
    return -1;
  }
  return c;
}

// answers the queued requests with `reply` until one was answered (at most ~2 s); the number answered
int dn_pump(const std::string& reply) {
  int n = 0;
  for (int i = 0; i < 400 && n == 0; ++i) {
    blt2_debug_pump([&](const std::string&) {
      ++n;
      return reply;
    });
    if (n == 0) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return n;
}


// [CILA-TOOLS KI-2] a peer PROCESS that sends a request and then never reads: the child holds the connection until it is
// killed (SIGKILL: the kernel resets the connection while the server is blocked in a large send()). Only raw syscalls in
// the child (the test process has threads). Returns the pid, or -1.
pid_t dn_fork_silent_peer(int port) {
  const pid_t pid = fork();
  if (pid != 0) return pid;
  const int c = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  a.sin_port = htons(uint16_t(port));
  if (c < 0 || connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) _exit(2);
  const char req[] = "{\"cmd\":\"state\"}\n";
  if (send(c, req, sizeof req - 1, 0) != ssize_t(sizeof req - 1)) _exit(3);
  for (;;) pause();   // never reads
}
}  // namespace

#endif

TEST(cila2_debug_net_survives_a_client_that_leaves_mid_reply) {
#if !defined(_WIN32)
  const int port = dn_free_port();
  CHECK(port > 0 && blt2_debug_start(port));
  for (int round = 0; round < 3; ++round) {
    const int c = dn_connect(port);
    CHECK(c >= 0);
    if (c < 0) break;
    const char req[] = "{\"cmd\":\"state\"}\n";
    CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(30));   // queued by the client thread
    linger lg{1, 0};   // the client goes away with a reset before it reads the reply
    setsockopt(c, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
    close(c);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    // 4 MB: the server's send() fails part way (EPIPE / ECONNRESET); before CILA2 that SIGPIPE ended the process
    CHECK_EQ(dn_pump(std::string(size_t(4) << 20, 'x')), 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
  }
  // still alive and still serving
  const int c = dn_connect(port);
  CHECK(c >= 0);
  if (c >= 0) {
    const char req[] = "{\"cmd\":\"ping\"}\n";
    CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
    CHECK_EQ(dn_pump("{\"ok\":true}"), 1);
    std::string got;
    char buf[256];
    for (int i = 0; i < 100 && got.find('\n') == std::string::npos; ++i) {
      const ssize_t n = recv(c, buf, sizeof buf, 0);
      if (n <= 0) break;
      got.append(buf, size_t(n));
    }
    CHECK_EQ(got, std::string("{\"ok\":true}\n"));
    close(c);
  }
#endif
}

TEST(cila2_debug_net_survives_a_peer_process_killed_mid_write) {
#if !defined(_WIN32)
  int port = blt2_debug_port();   // one listener per process: reuse the one the test above started
  if (port == 0) {
    port = dn_free_port();
    CHECK(port > 0 && blt2_debug_start(port));
  }
  for (int round = 0; round < 3; ++round) {
    const pid_t peer = dn_fork_silent_peer(port);
    CHECK(peer > 0);
    if (peer <= 0) break;
    // 4 MB: far more than the socket buffers hold, so the server's send() is BLOCKED mid-write while the peer sleeps
    CHECK_EQ(dn_pump(std::string(size_t(4) << 20, 'x')), 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    kill(peer, SIGKILL);   // the peer dies in the middle of the write: reset under a blocked send()
    int st = 0;
    CHECK_EQ(waitpid(peer, &st, 0), peer);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
  }
  // this very process is still alive (a SIGPIPE would have ended it) and the server still serves
  const int c = dn_connect(port);
  CHECK(c >= 0);
  if (c >= 0) {
    const char req[] = "{\"cmd\":\"ping\"}\n";
    CHECK(send(c, req, sizeof req - 1, 0) == ssize_t(sizeof req - 1));
    CHECK_EQ(dn_pump("{\"ok\":true}"), 1);
    std::string got;
    char buf[256];
    for (int i = 0; i < 100 && got.find('\n') == std::string::npos; ++i) {
      const ssize_t n = recv(c, buf, sizeof buf, 0);
      if (n <= 0) break;
      got.append(buf, size_t(n));
    }
    CHECK_EQ(got, std::string("{\"ok\":true}\n"));
    close(c);
  }
#endif
}
