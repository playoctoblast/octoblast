// ps4/tests/net_consts_check.cpp -- 3.5 PS4-10: the socket constants of the PS4 build, checked at compile time.
//
// The shared network code (app/net_sock, lan_discovery, lobby client, relay_child, lansrv, voice, wp2's wm_net, the desk port's
// transport, host/switch/lan_host_switch) is compiled for the PS4 with the OpenOrbis musl headers, but the calls land in libkernel,
// which is FreeBSD 9: every flag, option, errno and structure offset must be FreeBSD's. The headers mostly are (SOL_SOCKET 0xffff,
// errno 35 = EAGAIN, sockaddr_in with sin_len); ps4/include/ps4_compat.h (force-included) corrects the rest (MSG_*, SOCK_NONBLOCK,
// IP_*, POLLWRNORM). This file is compiled into every PS4 app build exactly as the shared code is (ps4_app_compat), so a toolchain
// header that changes, or a compat line that goes missing, stops the build here instead of misbehaving on the console.
// The list = every constant the shared network sources use (grep of the PS4-10 report, section "Sockets"), plus the multicast
// and TOS names ps4_compat.h corrects. Values: FreeBSD's sys/socket.h, netinet/in.h, netinet/tcp.h, sys/poll.h, sys/fcntl.h,
// sys/errno.h (stable since FreeBSD 4; libkernel 9.00 is FreeBSD 9 based). Nothing here runs.
#if !defined(__ORBIS__)
#error "net_consts_check.cpp checks the PS4 toolchain's headers (build it with the PS4 toolchain only)"
#endif

#include <arpa/inet.h>
#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#define BLT2_FBSD(name, value) static_assert((name) == (value), #name " is not FreeBSD's " #value " (ps4/include/ps4_compat.h)")

// sockets
BLT2_FBSD(AF_INET, 2);
BLT2_FBSD(SOCK_STREAM, 1);
BLT2_FBSD(SOCK_DGRAM, 2);
BLT2_FBSD(SOCK_NONBLOCK, 0);   // not taken by socket() on the console: fcntl(O_NONBLOCK) instead
BLT2_FBSD(SOCK_CLOEXEC, 0);
BLT2_FBSD(IPPROTO_TCP, 6);
BLT2_FBSD(IPPROTO_UDP, 17);
BLT2_FBSD(SOL_SOCKET, 0xffff);
BLT2_FBSD(SO_REUSEADDR, 0x0004);
BLT2_FBSD(SO_BROADCAST, 0x0020);
BLT2_FBSD(SO_SNDBUF, 0x1001);
BLT2_FBSD(SO_RCVBUF, 0x1002);
BLT2_FBSD(SO_ERROR, 0x1007);
BLT2_FBSD(SO_NOSIGPIPE, 0x0800);
BLT2_FBSD(TCP_NODELAY, 1);
BLT2_FBSD(MSG_DONTWAIT, 0x80);
BLT2_FBSD(MSG_NOSIGNAL, 0x20000);
BLT2_FBSD(MSG_WAITALL, 0x40);
BLT2_FBSD(MSG_PEEK, 0x2);
BLT2_FBSD(SHUT_RDWR, 2);
BLT2_FBSD(IP_TOS, 3);
BLT2_FBSD(IP_TTL, 4);
BLT2_FBSD(IP_MULTICAST_IF, 9);
BLT2_FBSD(IP_MULTICAST_TTL, 10);
BLT2_FBSD(IP_MULTICAST_LOOP, 11);
BLT2_FBSD(IP_ADD_MEMBERSHIP, 12);
BLT2_FBSD(IP_DROP_MEMBERSHIP, 13);
BLT2_FBSD(INADDR_ANY, 0x00000000u);
BLT2_FBSD(INADDR_LOOPBACK, 0x7f000001u);
BLT2_FBSD(INADDR_BROADCAST, 0xffffffffu);
// the address structures as libkernel reads them (sin_len, then a one-byte family)
static_assert(sizeof(sockaddr) == 16 && sizeof(sockaddr_in) == 16, "sockaddr sizes");
static_assert(offsetof(sockaddr_in, sin_family) == 1 && offsetof(sockaddr_in, sin_port) == 2 && offsetof(sockaddr_in, sin_addr) == 4,
              "sockaddr_in is not FreeBSD's layout (sin_len, sin_family, sin_port, sin_addr)");
static_assert(sizeof(sa_family_t) == 1, "sa_family_t is not FreeBSD's one byte");
static_assert(sizeof(socklen_t) == 4, "socklen_t");
// poll / select
BLT2_FBSD(POLLIN, 0x0001);
BLT2_FBSD(POLLOUT, 0x0004);
BLT2_FBSD(POLLERR, 0x0008);
BLT2_FBSD(POLLHUP, 0x0010);
BLT2_FBSD(POLLNVAL, 0x0020);
BLT2_FBSD(POLLRDNORM, 0x0040);
BLT2_FBSD(POLLWRNORM, 0x0004);
BLT2_FBSD(POLLWRBAND, 0x0100);
static_assert(sizeof(pollfd) == 8 && offsetof(pollfd, events) == 4 && offsetof(pollfd, revents) == 6, "struct pollfd");
BLT2_FBSD(FD_SETSIZE, 1024);
static_assert(sizeof(fd_set) == 128, "fd_set is not FreeBSD's 1024 bits");
// fcntl / open
BLT2_FBSD(F_GETFD, 1);
BLT2_FBSD(F_SETFD, 2);
BLT2_FBSD(F_GETFL, 3);
BLT2_FBSD(F_SETFL, 4);
BLT2_FBSD(FD_CLOEXEC, 1);
BLT2_FBSD(O_NONBLOCK, 0x0004);
// errno values the shared code compares
BLT2_FBSD(EPERM, 1);
BLT2_FBSD(ESRCH, 3);
BLT2_FBSD(EINTR, 4);
BLT2_FBSD(EEXIST, 17);
BLT2_FBSD(EAGAIN, 35);
BLT2_FBSD(EWOULDBLOCK, 35);
BLT2_FBSD(EINPROGRESS, 36);
BLT2_FBSD(EADDRINUSE, 48);
BLT2_FBSD(ECONNRESET, 54);
BLT2_FBSD(ETIMEDOUT, 60);
BLT2_FBSD(ECONNREFUSED, 61);
BLT2_FBSD(EHOSTUNREACH, 65);

#undef BLT2_FBSD
