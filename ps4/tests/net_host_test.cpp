// ps4/tests/net_host_test.cpp -- 3.5 PS4-10: the PS4 room services' host test (ps4/src/ps4_net_host.h), on this Mac.
//
//   net_host_test <port> <dir>   (a free TCP + UDP port of the job's port block, the in-process server binds 0.0.0.0:<port>;
//                                 <dir> = a folder of the job's own for the captured stderr file, removed at the end)
//
// What it checks, with the same objects the PS4 program makes (only the console's libkernel is replaced by the Mac's libc):
//   1. read_knobs: built-in defaults, the TEST environment overrides (on/off/1/0, anything else ignored), a live build ignores
//      the environment; the environment is a FAKE (a map), so nothing outside the test is read;
//   2. make_relay with LAN hosting on: available() (so "Oda Kur" shows), ensure_local_server starts the in-process LAN server,
//      its lobby answers ListRooms on 127.0.0.1:<port> and on the loopback host the object names (connect_host), the server
//      thread is the PS4's pthread with the 512 KB stack (the log line, read back from stderr), a second ensure on the same port
//      reuses it, stop() ends it and frees the port (a server's bind, SO_REUSEADDR, succeeds), a new ensure starts it again;
//   3. make_relay with LAN hosting off: the stock object (on this Mac the desktop child spawner; on the PS4 the null object).
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "app/app_api.h"
#include "ps4_net_host.h"

using namespace blt2;

namespace {

int g_fail = 0;
void check(bool ok, const std::string& what) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
    if (!ok) ++g_fail;
}

ps4net::EnvFn fake_env(const std::map<std::string, std::string>& m) {
    return [m](const char* k) -> const char* {
        auto it = m.find(k);
        return it == m.end() ? nullptr : it->second.c_str();
    };
}

bool lobby_lists(const std::string& host, int port) {
    auto c = app::make_tcp_lobby_client();
    app::ClientRequest r;
    r.kind = app::ClientRequest::Kind::ListRooms;
    return c->request(host + ":" + std::to_string(port), port, r, 1).ok;
}

bool port_bindable(int port) {
    bool ok = true;
    for (int type : {SOCK_STREAM, SOCK_DGRAM}) {
        const int s = ::socket(AF_INET, type, 0);
        const int one = 1;   // as every server binds (lansrv too): the lobby's closed connections may sit in TIME_WAIT
        if (s >= 0) ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(uint16_t(port));
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        ok = ok && s >= 0 && ::bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0;
        if (s >= 0) ::close(s);
    }
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: net_host_test <port> <dir>\n");
        return 2;
    }
    const int port = std::atoi(argv[1]);
    if (port <= 1024 || port >= 65000 || port == 26700 || port == 26790) {
        std::fprintf(stderr, "net_host_test: refusing port %d\n", port);
        return 2;
    }

    // 1. knobs (fake environment)
    {
        auto k = ps4net::read_knobs(true, true, true, fake_env({}));
        check(k.lan_host && k.inet_host, "knobs: defaults on, nothing in the environment -> on/on (" + k.why + ")");
        k = ps4net::read_knobs(true, true, true, fake_env({{"BLT2_PS4_LAN_HOST", "off"}, {"BLT2_PS4_INET_HOST", "0"}}));
        check(!k.lan_host && !k.inet_host, "knobs: TEST env off/0 -> off/off (" + k.why + ")");
        k = ps4net::read_knobs(false, false, true, fake_env({{"BLT2_PS4_LAN_HOST", "on"}, {"BLT2_PS4_INET_HOST", "1"}}));
        check(k.lan_host && k.inet_host, "knobs: built-in off, TEST env on/1 -> on/on");
        k = ps4net::read_knobs(true, false, true, fake_env({{"BLT2_PS4_LAN_HOST", "yes"}, {"BLT2_PS4_INET_HOST", ""}}));
        check(k.lan_host && !k.inet_host, "knobs: an unknown value is no override");
        k = ps4net::read_knobs(true, true, false, fake_env({{"BLT2_PS4_LAN_HOST", "off"}, {"BLT2_PS4_INET_HOST", "off"}}));
        check(k.lan_host && k.inet_host && k.why.find("BLT2_") == std::string::npos, "knobs: a live build ignores the environment");
        k = ps4net::read_knobs(true, true, true, nullptr);
        check(k.lan_host && k.inet_host, "knobs: no environment function");
    }

    // 2. the in-process LAN server object; its stderr lines go to a file read back below
    const std::string errpath = std::string(argv[2]) + "/net_host_test_stderr.txt";
    const int efd = ::open(errpath.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    const int saved = dup(2);
    std::fflush(stderr);
    dup2(efd, 2);
    std::string log_lines;
    {
        ps4net::Knobs k;
        k.lan_host = true;
        auto relay = ps4net::make_relay(k, "net_host_test");
        check(relay != nullptr && relay->available(), "lan on: available() (the LAN screen shows Oda Kur)");
        app::RelayChildOptions o;
        o.port = port;
        o.advertise_ip = "127.0.0.1";
        o.idle_exit_secs = 60;
        o.hostmig = "on";
        std::string err;
        const bool up = relay->ensure_local_server(o, [&](const std::string& l) { log_lines += l + "\n"; }, &err);
        check(up && relay->running(), "lan on: ensure_local_server starts the server (" + err + ")");
        check(lobby_lists("127.0.0.1", port), "lan on: the lobby answers ListRooms on 127.0.0.1:" + std::to_string(port));
        check(relay->connect_host() == "127.0.0.1", "lan on: own connection by 127.0.0.1 (no probe at app start): " + relay->connect_host());
        check(relay->ensure_local_server(o, [&](const std::string& l) { log_lines += l + "\n"; }, &err) && relay->running(),
              "lan on: a second ensure on the same port reuses the server");
        relay->stop();
        check(!relay->running(), "lan on: stop() ends the server");
        check(port_bindable(port), "lan on: the port is free after stop() (TCP and UDP bind, SO_REUSEADDR)");
        check(relay->ensure_local_server(o, nullptr, &err) && relay->running() && lobby_lists("127.0.0.1", port),
              "lan on: started again after a stop");
        relay.reset();   // the destructor stops it
        check(port_bindable(port), "lan on: the port is free after the object is gone");
    }
    std::fflush(stderr);
    dup2(saved, 2);
    close(saved);
    std::string err_text;
    {
        std::ifstream f(errpath);
        std::ostringstream ss;
        ss << f.rdbuf();
        err_text = ss.str();
    }
    close(efd);
    std::remove(errpath.c_str());
    const size_t n_thread = [&] {
        size_t n = 0, at = 0;
        while ((at = err_text.find("server thread: pthread, stack 524288 B (setstacksize rc 0), create rc 0", at)) != std::string::npos) {
            ++n;
            ++at;
        }
        return n;
    }();
    check(n_thread == 2, "lan on: both server starts ran on the 512 KB pthread (log lines: " + std::to_string(n_thread) + ")");
    check(err_text.find("LAN hosting on (ruling 69 F4") != std::string::npos, "lan on: the lan_host log line names the in-process server");
    check(err_text.find("loopback probe: skipped") != std::string::npos, "lan on: no loopback probe at construction (no listen/accept at app start)");
    check(log_lines.find("baslatildi") != std::string::npos, "lan on: the app log line 'uygulama ici LAN sunucusu (lansrv) baslatildi'");

    // 3. LAN hosting off: the stock relay child of this build
    {
        ps4net::Knobs k;
        k.lan_host = false;
        auto relay = ps4net::make_relay(k, "net_host_test");
        check(relay != nullptr && !relay->running(), "lan off: the stock relay object (not started)");
    }

    if (g_fail) {
        std::printf("--- stderr of the server ---\n%s", err_text.c_str());
        std::printf("net_host_test: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("net_host_test: OK (0 failures)\n");
    return 0;
}
