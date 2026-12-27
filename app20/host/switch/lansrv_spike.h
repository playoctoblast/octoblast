// app20/host/switch/lansrv_spike.h -- ruling 69 F4 S0: the console feasibility spike for a LAN room server inside the
// Switch app (docs/V3_HOST_ROUNDOK_PLAN.md §5 "Console session C1", stage 1 commit 7; docs/V3_T1.md).
//
// Hidden and off: it runs only when the NRO's file name carries the token "lansrvspike" (the debug verb lansrv_spike; NRO
// tokens split at '_', '-' and '.', sw2d_perf.h name_has_token). It never touches rooms, the lobby client or the game.
// While it runs the app works as usual; the owner can open the LAN screen on a Mac, press HOME or put the console to sleep.
//
// What it measures (one thread, pinned off the emulation core on the Switch, priority 0x2C; helper threads for echoes):
//   1. BSD sessions: socketInitialize with 8, 6, 4 sessions, then the default (main thread, socket_init_probe), and how
//      many blocking calls really run at once (1..8 threads, each a 300 ms poll()).
//   2. ChaCha20-Poly1305 seal/open speed of the frozen crypto (wp2/net_src/wm_net_crypto: LaneKey, SEC-3; was the
//      B2W/2 HMAC tag) and Ticket::session_keys.
//   3. poll() granularity: the real wait for timeouts 0, 1, 2, 5, 10 and 16 ms on an idle socket.
//   4. Loopback UDP and TCP round trips (127.0.0.1, an echo thread).
//   5. UDP broadcast receive on the LAN discovery port (0.0.0.0:<lobby port>, UDP): every BLT2_DISCOVER_V2 probe is
//      recorded (source, nonce) and answered as a LAN server with no rooms; TCP on the same port answers ListRooms with
//      an empty list. The Mac's prober sends broadcasts every ~2.5 s and a /24 unicast sweep only when no server was seen
//      for 8 s (at most every 20 s), so probes from one Mac less than 8 s apart can only be broadcasts.
//   6. Loop gaps: the spike loop and the main loop (note_main_gap) by the system tick and by the wall clock; after every
//      gap of 1 s or more, whether the listening UDP and TCP sockets still work over loopback, and the local IP. Applet
//      messages (note_applet) are listed with their time.
// Optional second token "lansrvnosusp": appletSetFocusHandlingMode(NoSuspend) for the HOME A/B (PLAN §10 answer 3).
//
// Output: Config::out_path (the console: sdmc:/switch/blt2_20/lansrv_spike.txt), rewritten every 5 s and at the end.
// Portable apart from the libnx calls (__SWITCH__), so the host tests run it on the desk over loopback.
#pragma once

#include <cstdint>
#include <string>

// [3.5 CILA-SWPERF REL30-SPIKE] The Switch NRO links the spike only when CMake's BLT2_SWITCH_LANSRV_SPIKE is ON (default OFF:
// the shipped NRO has no hidden listener; the token is ignored). Host tests do not define it: the spike is compiled in.
#ifndef BLT2_SWITCH_LANSRV_SPIKE
#define BLT2_SWITCH_LANSRV_SPIKE 1
#endif

namespace blt2::switch_host::lansrv_spike {

struct Config {
  std::string out_path;          // the result file (its folder is created)
  int discovery_port = 0;        // UDP + TCP listen port (the console: app::kDefaultLobbyPort); 0 = an ephemeral port
  uint32_t listen_ip = 0;        // host byte order; 0 = every interface (the console), 0x7f000001 = loopback (desk tests)
  int listen_secs = 600;         // how long the listener phase runs (the HOME / sleep tests happen in it)
  int bench_scale = 1;           // sample-count divisor (tests: faster)
  bool no_suspend = false;       // token "lansrvnosusp": NoSuspend focus mode for the HOME A/B (Switch only)
  std::string build_note;        // a line for the header (NRO path, room class)
};

#if BLT2_SWITCH_LANSRV_SPIKE
// Switch, main thread, instead of socketInitializeDefault(): tries 8, 6 and 4 BSD sessions, then the default; each
// result is kept for the file. Returns the last rc. On the desk it does nothing and returns 0.
uint32_t socket_init_probe();

void start(const Config& c);   // starts the spike thread (no-op when it already runs)
bool running();
void stop();                   // asks the thread to end, joins it, writes the final file
// the main loop's frame gap (any length; only >= 0.25 s are kept) and the applet hook's messages (hook type, a value)
void note_main_gap(double gap_s);
void note_applet(int hook, int value);

// tests: the listener's bound port (0 until bound) and the number of discovery probes answered so far
int bound_port();
int probes_answered();
#else
// compiled out: every call is a no-op (main_switch.cpp keeps its call sites; knobs.lansrv_spike is false then)
inline uint32_t socket_init_probe() { return 0; }
inline void start(const Config&) {}
inline bool running() { return false; }
inline void stop() {}
inline void note_main_gap(double) {}
inline void note_applet(int, int) {}
inline int bound_port() { return 0; }
inline int probes_answered() { return 0; }
#endif

}  // namespace blt2::switch_host::lansrv_spike
