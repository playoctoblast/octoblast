// app20/lansrv/src/voice_talkers.h -- [3.6 H-095] THE default number of voice talkers heard at once in a room: 7 (PLAN 8.1 ruling 153).
// One place for every C++ host type: the desktop LAN child's server (blt2-lansrv, main_lansrv.cpp), the in-process rooms of the
// Switch, the PS4 and Android (inproc.cpp via lan_host_switch.h Options::voice_talkers = 0), and the Switch's own decode cap
// (voice_switch_core.h BLT2_SWITCH_VOICE_TALKERS). The Rust twin is DEFAULT_VOICE_TALKERS in net/blt2-net/src/voice/hub.rs; a Rust
// unit test (server_default_is_seven_talkers_in_both_languages) reads the number below and fails when the two differ.
// Dependency-free on purpose (a plain header every target can include). `--voice-talkers N` still wins everywhere.
#pragma once

namespace lansrv {

constexpr int kDefaultVoiceTalkers = 7;

}  // namespace lansrv
