// app20/app/lobby_pins.h -- SEC-2 (3.5): the lobby keys pinned in the app (docs/v35/SEC-2_PROTOCOL.md §6).
//
// The PUBLIC X25519 keys of our own servers (64 hex digits each), at most two per channel (rotation: current, next).
// The private keys are made ON the server by the kit at install time (blt2-server --gen-lobby-key) and never leave
// it; the kit's status line prints the public key and its fingerprint, and the main session copies the public key
// here before the 3.5 identity batch is frozen (app/ is an identity input: filling a key in changes the desktop
// room static, so it belongs to that batch).
//
// The app holds no server address (players type it), so a pin is not tied to an address: every internet address
// without a remembered key is tried with these keys first; an address whose server proved one of them is remembered
// as "pinned" and never falls back to trust on first use. Empty lists (today): every internet address is trust on
// first use (lobby_chan_client.cpp). TEST-PIN (16 Nov 2026): the TEST channel carries the TEST unit's key; LIVE-PIN (2 Dec 2026): the live list
// carries the live unit's key since the owner's live kit run.
#pragma once

namespace blt2::app {

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
inline constexpr const char* kLobbyPins[] = {
    "f19d952b83ec4a7c8a805e9b2b2ec352ddb8e67a15a41783849cb7bf8ae07a29",   // live server (26700): fingerprint e778-cdd3-f1c1-6958 (live kit 3.5, owner's run of 2 Dec 2026)
};
#else
inline constexpr const char* kLobbyPins[] = {
    "2b3ce82ae95a612b6604fbf9e5be408ed7c99a39a5dd429deb20d278f95cda17",   // TEST server (VPS, 26790): fingerprint 70e3-7241-3d5d-6cef (TEST kit, 16 Nov 2026)
};
#endif

}  // namespace blt2::app
