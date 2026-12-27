/* ps4/include/ps4_compat.h -- PS4-6: compatibility header of the PS4 build, force-included (-include) into every
 * translation unit of the real app (ps4_app_compat() in ps4/cmake/ps4_app.cmake). It changes no shared source.
 *
 * Why it exists (docs/v31/w1_PS42I.md K6, console evidence docs/evidence/ps4_s8_20261109/probe_sys.log, FW 9.00): the
 * OpenOrbis toolchain's headers number several constants the Linux way, but the functions behind them are libkernel's
 * FreeBSD ones (the link line has -lkernel first). What the console showed, and what this header does about it:
 *   MSG_DONTWAIT   header 0x40 = ignored (a blocking recv waited its whole 300 ms timeout); FreeBSD 0x80 works.   -> 0x80
 *   MSG_NOSIGNAL   header 0x4000 = FreeBSD's MSG_NBIO (would make a blocking send non-blocking); FreeBSD's is 0x20000. -> 0x20000
 *   MSG_WAITALL    header 0x100 = FreeBSD's MSG_EOF; FreeBSD's is 0x40.                                              -> 0x40
 *   SOCK_NONBLOCK / SOCK_CLOEXEC  socket(type | flag) failed with EPROTONOSUPPORT for BOTH the Linux and the FreeBSD value;
 *                  sockets are made non-blocking with fcntl(O_NONBLOCK), which worked (EAGAIN in 5 us).             -> 0
 *   SO_NOSIGPIPE   missing from the header; FreeBSD's is 0x800 (app/net_sock.cpp sets it when defined, else MSG_NOSIGNAL).
 *   IP_TOS/IP_TTL  Linux 1/2 are FreeBSD's IP_OPTIONS/IP_HDRINCL-neighbours: FreeBSD's are 3 and 4.
 *   IP_MULTICAST_* / IP_ADD_MEMBERSHIP / IP_DROP_MEMBERSHIP  header 32..36 failed (ENOPROTOOPT, errno 42); FreeBSD's 9..13
 *                  (IF 9, TTL 10, LOOP 11, ADD 12, DROP 13) joined a group and looped back.
 *   _SC_* / pthread_once / entropy / DNS: not constants; ps4/src/libc_*.c (--wrap) fix those.
 * INADDR_LOOPBACK: the header defines it (0x7f000001); the Switch build passes -DINADDR_LOOPBACK=0x7f000001UL to wmnet
 * because devkitA64 lacks it. Here it is only guaranteed to exist, with the same host-order value, so htonl() works.
 * The shared code uses none of the multicast/TOS names today (grep, app/session/lansrv/wp2): they are corrected so a later
 * caller cannot silently hit the wrong option.
 * [3.5 PS4-10] POLLWRNORM / POLLWRBAND: <poll.h> has Linux's 0x100 / 0x200; FreeBSD's are 0x004 (= POLLOUT) / 0x100. The shared
 *                  POSIX code polls with POLLIN / POLLOUT only (lansrv net_os.cpp uses the NORM names on Windows only); corrected
 *                  for the same reason. Every socket, poll, fcntl and errno constant the shared network code uses is checked
 *                  against FreeBSD's value at compile time by ps4/tests/net_consts_check.cpp (part of every PS4 app build). */
#ifndef BLT2_PS4_COMPAT_H
#define BLT2_PS4_COMPAT_H

#if defined(__ORBIS__)
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>

#undef MSG_DONTWAIT
#define MSG_DONTWAIT 0x80
#undef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0x20000
#undef MSG_WAITALL
#define MSG_WAITALL 0x40
#undef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0
#undef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#ifndef SO_NOSIGPIPE
#define SO_NOSIGPIPE 0x800
#endif
#undef IP_TOS
#define IP_TOS 3
#undef IP_TTL
#define IP_TTL 4
#undef IP_MULTICAST_IF
#define IP_MULTICAST_IF 9
#undef IP_MULTICAST_TTL
#define IP_MULTICAST_TTL 10
#undef IP_MULTICAST_LOOP
#define IP_MULTICAST_LOOP 11
#undef IP_ADD_MEMBERSHIP
#define IP_ADD_MEMBERSHIP 12
#undef IP_DROP_MEMBERSHIP
#define IP_DROP_MEMBERSHIP 13
#undef POLLWRNORM
#define POLLWRNORM 0x0004
#undef POLLWRBAND
#define POLLWRBAND 0x0100
#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK ((in_addr_t)0x7f000001)
#endif
#endif /* __ORBIS__ */

#endif
