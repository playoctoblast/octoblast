// app20/session copy of wp2/src/party.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// party.h -- Y1 party mode: up to 8 players on one device
// (blt2-2.0/docs/WP4_Y1.md; PLAN §8.1 ruling 29, Y1 entry).
//
// The local game is the host of the game's own 8-player wireless battle; up
// to 7 "virtual children" live inside this process and play the protocol a
// real card-owning DS would (MB lobby on port 1, re-association, port-14
// setup ack, one 32-byte DataSharing record per tick built from the host's
// record of the same tick plus that player's own keys). They reach layer A
// and layer C through wmnet::LocalPeer (wm_net.h): no socket, no relay, no
// network. Only one console is emulated.
//
// Off unless the runner is started with --party N (2..8) or BLT2_PARTY=N.
// Everything here runs on the emulation (main) thread.
#pragma once

#include <cstdint>
#include <string>

union SDL_Event;

// ── command line (main.cpp parse) ────────────────────────────────────────
// --party N | --party-config FILE | --party-script FILE. False + *err on a
// bad value. Also reads BLT2_PARTY / BLT2_PARTY_CONFIG / BLT2_PARTY_SCRIPT
// when the flags are absent (party_finish_options).
bool party_option(const std::string& flag, const std::string& value, std::string* err);
bool party_finish_options(std::string* err);
bool party_enabled();  // Y1: the in-process party room (never true in a V22 room party)
int party_players();   // 2..8 when enabled, else 0

// ── V22 online party (blt2-2.0/docs/V22_PARTY_NET.md §8b) ────────────────
// A lobby room launch whose LaunchInstruction.party is not empty: this device
// owns `nv` (1..7) virtual players of the room. Players P2..P(nv+1) get their
// pads / keys / script / debug keys exactly as in Y1 (same input config), and
// party_install registers the wmnet key source (wmnet::set_party_keys) that
// returns player_mask(v + 2, input index) for virtual station v; no LocalPeer
// is installed (the relay plays the virtual children). P1 is the console
// (keyboard + first pad, touch). `input_config`: the blt2-input/1 file ("" =
// defaults). Call before party_finish_options / party_install.
bool party_room_option(int nv, const std::string& input_config, std::string* err);
bool party_room_enabled();   // a room session with this device's virtual players
int party_room_players();    // nv, 0 when off
// The per-player pads and keys are party.cpp's (Y1 party or a V22 room party):
// the frontend opens no controller of its own and routes key/pad events here.
bool party_local_input();

// ── startup ──────────────────────────────────────────────────────────────
// Loads the input config and the script, builds the in-process peer and
// registers it (wmnet::set_local_peer). Call before nds_wm_hle_configure;
// the runner must then run layer A with backend "net".
bool party_install(std::string* err);
// INTEG (U2-1): before SDL_Init, the SDL joystick hints of party mode (the
// same list as the launcher's pad watcher, launcher/src/controls.rs
// PAD_SDL_HINTS). No-op without party mode.
void party_sdl_hints();
// After SDL_Init: opens the game controllers present now, in connection
// order (pad 0, 1, ...). Hot-plug follows through party_handle_event.
void party_open_controllers();
void party_close_controllers();

// ── input ────────────────────────────────────────────────────────────────
// An SDL event from the frontend's loop. True when party mode took it
// (keyboard and game-controller events, except F11); the frontend then
// skips its own handling and republishes P1's keys.
bool party_handle_event(const SDL_Event& ev);
// P1's pressed DS key bits (1 = pressed, bits 0..11) from the devices the
// party config gives P1 (default: the keyboard map + pad 0). P1 is the
// emulated console itself; its touch stays the frontend's mouse.
uint16_t party_p1_keys();
// [3.5 RJ-KEYS] the same devices of P1, read past party_set_input_blocked (a spectator session's own DS forces that on;
// the caller applies the Tab menu itself); a key-scripted test run still reads 0 (party_set_devices_ignored).
uint16_t party_p1_device_keys();
// Once per emulated frame (frontend loop), before the frame runs.
void party_on_frame(uint64_t nds_frame);

// ── diagnostics ──────────────────────────────────────────────────────────
// Debug commands "party" (stats), "party_keys" {"player":2..8,"mask":N}
// (N = pressed bits; test override, OR-ed with the devices) and
// "party_vpad" {"op":"attach"|"button"|"axis"|"detach",...} (tests: SDL
// virtual game controllers, SDL >= 2.24).
bool party_debug_command(const std::string& cmd, const std::string& line, std::string* reply);
std::string party_stats_json();

// ── U3 A1 (R1, EngineSession) ────────────────────────────────────────────
// Back to the state of a fresh process: options, config, script, pads
// (closed), key state, the in-process peer (unregistered).
void party_reset();
// Tab menu open: every player's device keys read as released (debug/script
// keys still apply, tests).
void party_set_input_blocked(bool blocked);
// [v3.1 BAHIS2] The device keys of local player p (2..8, a party guest; 1 is the console and not here) as they are NOW, DS key
// bits 0..11, the stick folded in; 0 when the player does not exist, the devices are blocked (Tab menu) or ignored (test
// runs). Read only; the UI's direct pick reads it (UiLocalKeys), the game still gets the same keys.
uint16_t party_guest_keys(int p);
// Local players of a V22 room party including P1 (1 + guests), 0 when there is none.
int party_local_players();
// [v22-polish-1] A key-scripted test run (BLT2_KEY_SCRIPT): every player's device keys read as released for the
// whole session, so a background test window cannot take the owner's gamepad (debug/script keys still apply).
void party_set_devices_ignored(bool ignored);
