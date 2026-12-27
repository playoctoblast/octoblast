// app20/host/desktop/debug_port.cpp -- see debug_port.h (track A).
#include "host/desktop/debug_port.h"

#include <chrono>
#include <cstdio>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
namespace {
using sock_t = SOCKET;
void sock_close(intptr_t s) { closesocket(SOCKET(s)); }
void sock_shutdown(intptr_t s) { shutdown(SOCKET(s), SD_BOTH); }
// [v3.1 CILA2 W3-V-5] the LAN relay child (app/relay_child.cpp, CreateProcessW with inherited handles) must not hold
// the automation port: a socket is inheritable by default on Windows
void sock_private(SOCKET s) { SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0); }
constexpr int kSendFlags = 0;   // no SIGPIPE on Windows
}  // namespace
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
namespace {
using sock_t = int;
void sock_close(intptr_t s) { close(int(s)); }
void sock_shutdown(intptr_t s) { shutdown(int(s), SHUT_RDWR); }
// [v3.1 CILA2 W3-V-5] close-on-exec: the LAN relay child (app/relay_child.cpp, posix_spawn) no longer inherits the
// listening socket or a client's, so the port is free once the app has gone even while a match's relay lives on.
// [KI-S2-10] and no SIGPIPE when a client goes away mid-reply (SO_NOSIGPIPE on macOS, MSG_NOSIGNAL in send elsewhere)
void sock_private(int s) {
  const int fl = fcntl(s, F_GETFD);
  if (fl >= 0) fcntl(s, F_SETFD, fl | FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
}
#if defined(MSG_NOSIGNAL)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif
}  // namespace
#endif

namespace blt2::host {

bool DebugPort::start(int port, std::string* error) {
#if defined(_WIN32)
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
    *error = "WSAStartup failed";
    return false;
  }
#endif
  sock_t s = socket(AF_INET, SOCK_STREAM, 0);
#if defined(_WIN32)
  if (s == INVALID_SOCKET) {
#else
  if (s < 0) {
#endif
    *error = "socket() failed";
    return false;
  }
  sock_private(s);
#if !defined(_WIN32)
  int one = 1;   // a restart right after a crash finds the port in TIME_WAIT (on Windows this flag would allow stealing it)
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
#endif
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(uint16_t(port));
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 16) != 0) {
    sock_close(intptr_t(s));
    *error = "cannot listen on 127.0.0.1:" + std::to_string(port);
    return false;
  }
  listen_ = intptr_t(s);
  port_ = port;
  stop_ = false;
  listener_ = std::thread([this] { listen_loop(); });
  std::fprintf(stderr, "[host] automation port on 127.0.0.1:%d\n", port);
  return true;
}

void DebugPort::listen_loop() {
  while (!stop_) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(sock_t(listen_), &rd);
    timeval tv{0, 200000};
    const int n = select(int(listen_) + 1, &rd, nullptr, nullptr, &tv);
    if (n <= 0) continue;
    const sock_t c = accept(sock_t(listen_), nullptr, nullptr);
#if defined(_WIN32)
    if (c == INVALID_SOCKET) continue;
#else
    if (c < 0) continue;
#endif
    sock_private(c);   // [v3.1 CILA2 W3-V-5, KI-S2-10]
    std::lock_guard<std::mutex> l(mu_);
    client_socks_.push_back(intptr_t(c));
    clients_.emplace_back([this, c] { client_loop(intptr_t(c)); });
  }
}

void DebugPort::client_loop(intptr_t c) {
  std::string buf;
  char tmp[4096];
  while (!stop_) {
    const size_t nl = buf.find('\n');
    if (nl != std::string::npos) {
      auto r = std::make_shared<Request>();
      r->line = buf.substr(0, nl);
      if (!r->line.empty() && r->line.back() == '\r') r->line.pop_back();
      buf.erase(0, nl + 1);
      auto fut = r->reply.get_future();
      {
        std::lock_guard<std::mutex> l(mu_);
        queue_.push_back(r);
      }
      std::string out;
      while (!stop_) {
        if (fut.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready) {
          out = fut.get();
          break;
        }
      }
      if (stop_) break;
      out += "\n";
      size_t off = 0;
      while (off < out.size()) {
        const int w = int(send(sock_t(c), out.data() + off, int(out.size() - off), kSendFlags));
        if (w <= 0) break;
        off += size_t(w);
      }
      continue;
    }
    // wait with a timeout so stop() never depends on shutdown() waking a blocked recv (it does not under wine)
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(sock_t(c), &rd);
    timeval tv{0, 200000};
    const int ready = select(int(c) + 1, &rd, nullptr, nullptr, &tv);
    if (ready == 0) continue;
    if (ready < 0) break;
    const int n = int(recv(sock_t(c), tmp, int(sizeof tmp), 0));
    if (n <= 0) break;
    buf.append(tmp, size_t(n));
  }
}

std::vector<std::shared_ptr<DebugPort::Request>> DebugPort::take() {
  std::lock_guard<std::mutex> l(mu_);
  std::vector<std::shared_ptr<Request>> out;
  out.swap(queue_);
  return out;
}

void DebugPort::stop() {
  if (listen_ == -1) return;
  stop_ = true;
  if (listener_.joinable()) listener_.join();
  sock_close(listen_);
  listen_ = -1;
  std::vector<std::thread> clients;
  {
    std::lock_guard<std::mutex> l(mu_);
    for (intptr_t s : client_socks_) sock_shutdown(s);
    clients.swap(clients_);
  }
  for (auto& t : clients) {
    if (t.joinable()) t.join();
  }
  std::lock_guard<std::mutex> l(mu_);
  for (intptr_t s : client_socks_) sock_close(s);
  client_socks_.clear();
  for (auto& r : queue_) r->answer("{\"ok\":false,\"error\":\"app exiting\"}");
  queue_.clear();
}

}  // namespace blt2::host
