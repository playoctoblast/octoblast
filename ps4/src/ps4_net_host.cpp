// ps4/src/ps4_net_host.cpp -- see ps4_net_host.h (3.5 PS4-10).
#include "ps4_net_host.h"

#include <cstring>

#include "host/switch/lan_host_switch.h"

namespace blt2::ps4net {

namespace {

// "on" / "off" (also 1 / 0); anything else = no override
int parse_switch(const char* v) {
    if (v == nullptr) return -1;
    if (std::strcmp(v, "on") == 0 || std::strcmp(v, "1") == 0) return 1;
    if (std::strcmp(v, "off") == 0 || std::strcmp(v, "0") == 0) return 0;
    return -1;
}

}  // namespace

Knobs read_knobs(bool lan_default, bool inet_default, bool test_env, const EnvFn& env) {
    Knobs k;
    k.lan_host = lan_default;
    k.inet_host = inet_default;
    std::string why = std::string("LAN hosting ") + (lan_default ? "on" : "off") + " (build), internet hosting " +
                      (inet_default ? "on" : "off") + " (build)";
    if (test_env && env) {
        const int l = parse_switch(env("BLT2_PS4_LAN_HOST"));
        const int i = parse_switch(env("BLT2_PS4_INET_HOST"));
        if (l >= 0) {
            k.lan_host = l == 1;
            why += std::string("; BLT2_PS4_LAN_HOST=") + (k.lan_host ? "on" : "off");
        }
        if (i >= 0) {
            k.inet_host = i == 1;
            why += std::string("; BLT2_PS4_INET_HOST=") + (k.inet_host ? "on" : "off");
        }
    }
    k.why = why;
    return k;
}

std::unique_ptr<app::RelayChild> make_relay(const Knobs& k, const std::string& build_note) {
    if (!k.lan_host) return app::make_relay_child();   // the null object of relay_child.cpp (supported() false on the PS4)
    switch_host::lan_host::Options o;
    o.bind_ip = "0.0.0.0";
    // no loopback probe at construction: it would call listen()/accept() at app start, two imports with no console run yet
    // (ps4/audit/imports_fw900.txt), so the start of the app stays the console-proven path of 01.12; they run only when the player
    // hosts. The own lobby connection goes to 127.0.0.1 (TCP/UDP loopback: console probe_sys 01.06, S8); if the server does not
    // answer there, ensure_local_server stops it and the app shows its "LAN sunucusu yanit vermiyor" error (lan_host_switch.cpp)
    o.loopback_probe = false;
    o.core = -2;               // no core pinning (the PS4's threads float, docs/v35/PS4-8.md 2.3)
    // [3.6 H-095] o.voice_talkers stays 0 = lansrv::kDefaultVoiceTalkers (7, ruling 153): the one default of every host type
    o.thread_stack = kServerStack;
    o.build_note = build_note;
    return switch_host::lan_host::make_relay_child(o);
}

}  // namespace blt2::ps4net
