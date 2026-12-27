// app20/session copy of wp2/src/debug_net.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// debug_net.h -- WP2: the runner debug server's transport (127.0.0.1 TCP, one
// JSON line per request, one JSON line per reply), POSIX and Winsock. Request
// lines are queued; the emulation thread answers them at its safe points
// (between frames and inside the pacing waits) through blt2_debug_pump().
#pragma once
#include <functional>
#include <string>

// Starts the listener thread. False when the port cannot be bound.
bool blt2_debug_start(int port);
// U3 A1: the listener lives for the process; a second start on the same port is a no-op (true)
int blt2_debug_port();
// Answers every queued request with handler(line) (emulation thread).
void blt2_debug_pump(const std::function<std::string(const std::string&)>& handler);
