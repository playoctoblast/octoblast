// ps4/src/ps4_net_host.h -- 3.5 PS4-10: the PS4 app's room services (docs/v35/PS4-10.md).
//
// What the PS4 needs to sit in the same rooms as Mac, Windows, Switch and Android is the shared code the build already links
// (app/net_sock, lan_discovery, lobby client, wm_net, lansrv): the OpenOrbis headers carry FreeBSD's socket numbers and
// ps4/include/ps4_compat.h corrects the rest (ps4/tests/net_consts_check.cpp proves every constant the shared network code uses).
// This file only decides what the host wires, the Switch's way (main_switch.cpp knobs, ruling 69 F3/F4; feature parity, ruling 161):
//   * LAN hosting: the in-process LAN server (app20/lansrv through app20/host/switch/lan_host_switch.h, as the Switch and Android),
//     so "Oda Kur" appears on the LAN screen (AppMachine::can_host_lan = the relay object's available());
//   * internet hosting: AppConfig::console_inet_host (the internet screen's "Oda Kur" on the dedicated relay).
// Both are ON by default (CMake PS4_LAN_HOST / PS4_INET_HOST, compile definitions BLT2_PS4_LAN_HOST / BLT2_PS4_INET_HOST). A TEST
// build (never live) also reads BLT2_PS4_LAN_HOST / BLT2_PS4_INET_HOST = on|off from the environment (the Mac desk twin's tests; the
// console has no environment).
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "app/app_api.h"

namespace blt2::ps4net {

constexpr size_t kServerStack = 512 * 1024;   // the in-process server thread's stack (the Switch's kServerStack)
// [3.6 H-095] the hosted room's talker cap is lansrv::kDefaultVoiceTalkers (7, ruling 153): no PS4 copy of it any more

struct Knobs {
    bool lan_host = true;
    bool inet_host = true;
    std::string why;   // one log line: where each value came from
};

using EnvFn = std::function<const char*(const char*)>;

// built-in defaults, then (TEST channel only, `test_env` true) the environment overrides
Knobs read_knobs(bool lan_default, bool inet_default, bool test_env, const EnvFn& env);

// the app's relay child: lan_host on = lan_host_switch's in-process server (bind 0.0.0.0, own connection by 127.0.0.1 with no
// probe at app start, voice talkers 7, a pthread with kServerStack); off = app::make_relay_child()'s null object (joins only)
std::unique_ptr<app::RelayChild> make_relay(const Knobs& k, const std::string& build_note);

}  // namespace blt2::ps4net
