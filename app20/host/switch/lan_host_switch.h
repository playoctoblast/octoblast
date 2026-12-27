// app20/host/switch/lan_host_switch.h -- ruling 69 F4 (PLAN 8.1 rulings 69, 90): the Switch hosts LAN rooms. Stage 5
// commit 7 (docs/V3_HOST_ROUNDOK_PLAN.md §6, docs/V3_LANHOST.md).
//
// An app::RelayChild that runs the C++ LAN server (app20/lansrv: lobby, discovery, relay with K1 and F2's host statue,
// automatic L, party, the voice hub) inside the app, on its own thread, instead of a blt2-server child process. The app
// sees what a desktop host sees: available() = true, so Oda Kur appears on the LAN screen (AppMachine::can_host_lan), and
// ensure_local_server() starts the server with the desktop child's command line (lansrv::inproc_config; the app passes
// --k1 on --hostmig <its value>, --party on, --idle-exit-secs 60, --advertise-ip <its IP>).
//
// On by default since console C3 (5 Nov 2026, docs/V3_T2.md §32): main_switch.cpp makes this object with CMake
// BLT2_SWITCH_LAN_HOST=ON (the default) or the NRO token "lanhost", unless the token "nolanhost" says otherwise; then
// the Switch keeps app::make_relay_child()'s null object and only joins LAN rooms.
// Identity: host/switch and app20/lansrv are outside the room identity (the Switch's room class is the desktop static);
// the Switch BUILD identity (logs only) hashes this file and app20/lansrv/src.
//
// On the console (libnx):
//   * the server thread: libnx threadCreate, 512 KB stack, priority 0x2C, core 2 (core 0 runs the emulation, core 1
//     the SW-1200 2D worker; core 2 is voice's), falling back to the default core; the automatic-L worker and the voice
//     hub's thread are pinned to the same core at 0x3B (below the server thread) by their first call;
//   * csrngInitialize before the first start (V3_LANSRV R-2; lansrv falls back to randomGet if it still fails);
//   * the station's own lobby connection: 127.0.0.1 when a loopback probe at construction works (TCP + UDP on
//     127.0.0.1), else the console's own IP; the NRO token "lanhostip" forces the IP (connect_host());
//   * suspension: the server's clock (the system tick) skips a HOME / sleep pause; a pause >= t_drop (5 s) closes the
//     host-migration rooms with ROOM_MOVED and recreates the sockets (F2 re-homes the room). Beside the tick, a jump of
//     the time service's steady clock (RTC based) that the tick did not show counts as such a pause (InProcSpec::
//     sleep_clock_us), so a sleep the tick may not count is seen too (libnx's wall clock is the tick as well). A socket
//     the BSD service invalidated is reopened every second (V3_LANSRV LS-6). The applet's resume message is logged;
//   * NRO token "lanhostnosusp" (owner answer 3, console C3 A/B only): the NoSuspend focus mode while the server runs,
//     so HOME does not pause a hosted match; the default focus mode comes back when the server stops;
//   * 8 BSD sessions (kBsdSessions; main_switch.cpp asks for them when this object is made).
// Portable apart from the libnx calls (__SWITCH__): the host tests run it on the desk over 127.0.0.1.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "app/app_api.h"

namespace blt2::switch_host::lan_host {

constexpr unsigned kBsdSessions = 8;   // the server thread holds one in its poll(); the lobby worker, the station's
                                       // relay link and voice hold the others (V3_SWITCH_VOICE V-S3)

// [v3.1 LDN-5] the relay child's LDN mode (NRO token "ldnlan"; host/switch/ldn/ldn_host.h implements it,
// V31_LDN_PLAN §5 "Host room"): the network is created before any socket of the server, the server advertises the LDN
// address, host migration is off (the network vanishes with its host), the server's idle exit is kLdnIdleExitS (an empty
// network keeps Wi-Fi down and the console from scanning), and the network closes after the server.
constexpr double kLdnIdleExitS = 15;
class LdnHooks {
 public:
  virtual ~LdnHooks() = default;
  // before the server's sockets: the LDN network (CreateNetwork); `ip` = its 169.254.X.1
  virtual bool open(int lobby_port, std::string* ip, std::string* error) = 0;
  // the server answers on `lobby_port`: its rooms go into the advertise data while `running` holds
  virtual void started(int lobby_port, std::function<bool()> running) = 0;
  // the server stopped or never started: DestroyNetwork -> CloseAccessPoint -> ldnExit
  virtual void closed() = 0;
  // [v3.1 LDN-7] the LAN screen's "Wi-Fi | Kablosuz" selector (ldn/ldn_ui.h): false = the next server starts on the Wi-Fi
  // LAN as without hooks (asked when a server starts; a running server of the other kind is stopped and started again)
  virtual bool wanted() const { return true; }
};

struct Options {
  bool force_ip = false;            // NRO token "lanhostip": reach the own server by the console's IP, never 127.0.0.1
  bool no_suspend = false;          // NRO token "lanhostnosusp": NoSuspend focus mode while the server runs (C3 A/B)
  std::string bind_ip = "0.0.0.0";  // desk tests: 127.0.0.1
  bool loopback_probe = true;       // desk tests may skip it (127.0.0.1 always works there)
  int core = 2;                     // the server thread's core on the Switch (-2 = the default core)
  int voice_talkers = 0;            // [v3.1 VOICE8] the hosted rooms' voice talker cap (lansrv sizes); 0 = lansrv::kDefaultVoiceTalkers
                                    // (7, ruling 153; [3.6 H-095] the ONE default: PS4 and Android pass nothing); main_switch.cpp
                                    // passes the NRO knob (default the same constant, voice4 = 4)
  std::string build_note;           // a line for the log (the NRO name, the room class)
  LdnHooks* ldn = nullptr;          // [v3.1 LDN-5] non-null: LDN mode (it outlives the relay child); null: as before
  size_t thread_stack = 0;          // [3.5 PS4-10] > 0 (POSIX hosts, not the Switch): the server thread is a pthread with this
                                    // stack (the PS4: 512 KB, the Switch's size); 0 = lansrv's default std::thread, as before
};

// The in-process server as the app's relay child. Logs go to stderr ("[blt2][switch][lanhost] ...": app20.log on the
// console) and, from ensure_local_server, through the app's log callback.
std::unique_ptr<app::RelayChild> make_relay_child(const Options& o);

// The result of the loopback probe of the last make_relay_child (tests and the log).
bool loopback_works();

}  // namespace blt2::switch_host::lan_host
