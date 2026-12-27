// app20/session copy of wp2/src/debug_net.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// debug_net.cpp -- WP2 debug server transport (see debug_net.h). The E6
// frontend's POSIX server (e6/src/main.cpp serve()), made portable: Winsock
// on Windows (WSAStartup, closesocket, SOCKET), BSD sockets elsewhere.
#include "debug_net.h"

#include <cstdio>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using sock_t = SOCKET;
static const sock_t kBadSock = INVALID_SOCKET;
static void sock_close(sock_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using sock_t = int;
static const sock_t kBadSock = -1;
static void sock_close(sock_t s) { close(s); }
#endif

// [v3.1 CILA2 KI-S2-10] a client that goes away mid-reply must not end the process with SIGPIPE: MSG_NOSIGNAL where it
// exists, SO_NOSIGPIPE on each client socket on macOS (as app/net_sock.cpp); Windows has no SIGPIPE
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace {
struct Req {
    std::string line;
    std::promise<std::string> reply;
};
std::mutex g_qm;
std::deque<std::shared_ptr<Req>> g_q;

void client_loop(sock_t c) {
    std::string buf;
    char tmp[4096];
    for (;;) {
        const size_t nl = buf.find('\n');
        if (nl != std::string::npos) {
            auto r = std::make_shared<Req>();
            r->line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            auto fut = r->reply.get_future();
            {
                std::lock_guard<std::mutex> l(g_qm);
                g_q.push_back(r);
            }
            const std::string out = fut.get() + "\n";
            size_t off = 0;
            while (off < out.size()) {
                const int w = (int)send(c, out.data() + off, (int)(out.size() - off), MSG_NOSIGNAL);
                if (w <= 0) break;
                off += size_t(w);
            }
            continue;
        }
        const int n = (int)recv(c, tmp, (int)sizeof tmp, 0);
        if (n <= 0) break;
        buf.append(tmp, size_t(n));
    }
    sock_close(c);
}

void listen_loop(sock_t s) {
    for (;;) {
        sock_t c = accept(s, nullptr, nullptr);
        if (c == kBadSock) continue;
#if defined(SO_NOSIGPIPE)
        int one = 1;   // [v3.1 CILA2 KI-S2-10]
        setsockopt(c, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
        std::thread(client_loop, c).detach();
    }
}
}  // namespace

namespace { int g_listen_port = 0; }
int blt2_debug_port() { return g_listen_port; }

bool blt2_debug_start(int port) {
    if (g_listen_port == port) return true;   // U3 A1: already listening (one listener per process)
#if defined(_WIN32)
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
#endif
    sock_t s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == kBadSock) return false;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(uint16_t(port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || listen(s, 16) != 0) {
        std::fprintf(stderr, "[blt2] debug server: cannot listen on 127.0.0.1:%d\n", port);
        sock_close(s);
        return false;
    }
    std::fprintf(stderr, "[blt2] debug server on 127.0.0.1:%d\n", port);
    std::thread(listen_loop, s).detach();
    g_listen_port = port;
    return true;
}

void blt2_debug_pump(const std::function<std::string(const std::string&)>& handler) {
    for (;;) {
        std::shared_ptr<Req> r;
        {
            std::lock_guard<std::mutex> l(g_qm);
            if (g_q.empty()) return;
            r = g_q.front();
            g_q.pop_front();
        }
        r->reply.set_value(handler(r->line));
    }
}
