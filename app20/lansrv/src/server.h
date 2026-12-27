// app20/lansrv/src/server.h -- the poll()-driven IO shell of the in-process LAN server (ruling 69 F4, plan §3 F4
// "Threads" and "Suspension"; docs/V3_LANSRV.md commit 4).
//
// One thread, one port: the UDP socket carries B2W/2 (to the relay core), LAN discovery and voice B2V/1 (one compare
// and a push into the voice thread's bounded queue, voice_shell.h; with voice off dropped unread), the TCP listener
// the lobby's one-line connections. Everything is
// non-blocking under a single poll(), so the Switch needs one BSD session for the server whatever the number of
// clients, and nothing ever blocks the emulation thread. Behaviour follows blt2-server and lobby::serve:
//   * per connection: one request line of at most line_cap within read_deadline (a 5 s silence or the deadline
//     is a strike for a non-exempt source; an oversized line or garbage too), one response line, close;
//   * at accept: banned sources, the per-source request rate, the global and per-source connection caps;
//   * discovery V1/V2 in LAN mode; idle exit (no room and no relay session for N s, the lobby ticked every 1 s
//     meanwhile); --run-secs; a pidfile removed at exit.
// Suspension (plan §3 F4): the server clock (`now` of lobby and relay) is active time only. A loop gap longer
// than suspend_gap (1 s; a poll wait is at most 50 ms) is suspended time and is skipped, so neither the relay
// nor the lobby sees it: a short gap is a stall. A gap of t_drop (5 s) or more recreates the sockets (Wi-Fi may
// have gone down, the address may have changed) and, with --hostmig, closes the LAN rooms with host migration with
// ROOM_MOVED so F2 can re-home (stage 2's lobby rule; every other room stays, as blt2-server keeps it). With
// --hostmig the lobby's heartbeat also runs every step on the raw and the wall clock (lobby.rs heartbeat).
// Stage 5 commit 7 (v3/lanhost, docs/V3_LANHOST.md): another thread may report a suspension the clock did not show
// (note_suspension: the Switch's applet hook after sleep); while the sockets are down (a failed recreation, or a hard
// poll/socket error) the shell retries every socket_retry_us (LS-6); every datagram gets its own clock reading (LS-9);
// the shell's own lines can go to a log function (log_fn) instead of stdout.
#pragma once

#include "app/lobby_chan.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "discovery.h"
#include "lan_limits.h"
#include "lobby.h"
#include "net_os.h"
#include "relay_port.h"
#include "voice_shell.h"

namespace lansrv {

struct ServerOptions {
  std::string bind_ip = "0.0.0.0";
  uint16_t port = DEFAULT_LOBBY_PORT;
  bool lobby = true;
  bool discovery = true;          // LAN mode
  std::string advertise_ip;       // empty: detect_local_ip(), else 127.0.0.1
  bool advertise_given = false;   // --advertise-ip (kept across socket recreation)
  std::optional<double> idle_exit_s;
  std::optional<double> run_secs;
  std::optional<std::string> pidfile;
  uint64_t t_drop_us = 5000000;        // suspension of this or more -> sockets recreated, hostmig rooms ROOM_MOVED
  uint64_t suspend_gap_us = 1000000;   // a loop gap longer than this is suspension (skipped)
  bool log = false;
  LobbyConfig lobby_cfg;
  // SEC-2: the lobby channel's static secrets (at most two); empty = a fresh key for this run (LAN rooms)
  std::vector<blt2::app::lchan::Key32> lobby_keys;
  // V3-VOICE (ruling 71, docs/V3_LANSRV.md §17): the voice thread; empty = voice off (B2V/1 dropped unread, as
  // blt2-server --voice off; server.rs ServerOptions::voice defaults to None, blt2-lansrv turns it on)
  std::optional<VoiceShellConfig> voice;
  // stage 5 commit 7: where the shell's own lines go (pause, sockets, idle exit); empty = stdout, as blt2-lansrv. The
  // Switch's in-process server sends them to the app's log (stdout goes nowhere there).
  std::function<void(const std::string&)> log_fn;
  // LS-6 (commit 7): while the sockets are down (a failed recreation after a pause, or a socket error), retry this often
  uint64_t socket_retry_us = 1000000;
};

struct ServerStats {
  uint64_t udp_rx = 0, udp_tx = 0, udp_errors = 0, voice_dropped = 0, discovery_replies = 0;
  uint64_t tcp_accepted = 0, tcp_refused = 0, requests = 0, strikes = 0;
  uint64_t suspensions = 0, rooms_moved = 0, socket_recreations = 0;
  uint64_t skipped_us = 0;
  uint64_t socket_failures = 0, socket_retries = 0, external_pauses = 0;  // commit 7: LS-6 and note_suspension
  uint64_t socket_backoffs = 0;   // [3.5 NR-1] a socket error right after an error-driven reopen: the sockets stay closed for socket_retry_us
  uint64_t legacy_refused = 0;   // SEC-2: 3.1 (plaintext) requests answered with the refusal
};

// Active-time clock: raw time minus the suspended gaps (see the file header).
class SuspendClock {
 public:
  explicit SuspendClock(uint64_t gap_us);
  uint64_t now();            // microseconds of active time, starts at 1
  uint64_t take_gap();       // the gap the last now() skipped (0 if none), once
 private:
  uint64_t gap_us_, last_raw_, active_ = 1, gap_ = 0;
};

class Server {
 public:
  Server(ServerOptions opt, std::unique_ptr<RelayCore> relay);
  ~Server();
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;

  bool open(std::string* err);
  // Runs until `stop`, idle exit or --run-secs.
  void run(const std::atomic<bool>& stop);
  // One iteration, waiting at most max_wait_ms. false when the server wants to exit.
  bool step(int max_wait_ms = 50);

  Lobby& lobby() { return lobby_; }
  RelayCore& relay() { return *relay_; }
  const ServerStats& stats() const { return stats_; }
  const ServerOptions& options() const { return opt_; }
  // V3-VOICE: the voice thread's counters (nullopt with voice off)
  std::optional<VoiceSnapshot> voice_snapshot() const;
  uint16_t port() const { return opt_.port; }
  // SEC-2: the lobby channel (its public key: the KEYS answer; tests)
  const blt2::app::lchan::ServerChan& channel() const { return chan_; }
  std::string advertise_ip() const { return disc_.advertise_ip; }
  // Test hook: behave as if the loop had been suspended for `gap_us` before the next step.
  void inject_gap(uint64_t gap_us) { injected_gap_ = gap_us; }
  // commit 7 (plan §6 stage 5 "applet hook to the suspend-aware clock"): another thread reports that the process was
  // suspended for at least `gap_us` (the Switch's applet hook on a resume from sleep, whose clock may not show it). The
  // next step treats it as a pause of that length (>= t_drop: ROOM_MOVED and new sockets). Thread-safe.
  void note_suspension(uint64_t gap_us);
  bool sockets_up() const { return udp_ != net::BAD_SOCK; }
  // Test hook (LS-6): the next n socket opens fail as if the network were down.
  void inject_open_failures(int n) { fail_opens_ = n; }
  // Test hook ([3.5 NR-1]): the next n steps see a hard poll error, as a socket layer that keeps failing would give.
  void inject_poll_errors(int n) { fail_polls_ = n; }
  // Calls fn(now) every `every_us` of server time from the loop (blt2-lansrv --stats-json).
  void set_periodic(std::function<void(uint64_t)> fn, uint64_t every_us) {
    periodic_ = std::move(fn);
    periodic_us_ = every_us;
  }

 private:
  struct Conn {
    net::sock_t fd;
    Ip4 ip;
    uint64_t opened, last_rx;
    std::string in;
    std::string out;
    size_t out_off = 0;
    bool replied = false;                  // nothing more to read: write `out`, then close
    blt2::app::lchan::ConnState chan;      // SEC-2: the frame order of this connection ([KEYQ] [HS1] REQ)
  };
  bool open_sockets(std::string* err);
  void close_sockets();
  void on_suspension(uint64_t gap);
  void drain_udp(uint64_t now);
  void accept_conns(uint64_t now);
  void service_conn(uint64_t now, Conn& c, bool readable, bool writable);
  void answer(uint64_t now, Conn& c, const std::string& line, bool complete);
  std::string answer_json(uint64_t now, Conn& c, const std::string& bytes, bool complete);   // SEC-2: the JSON, no newline
  void answer_legacy(Conn& c, const std::string& line);                                         // SEC-2: a 3.1 app
  bool take_frames(uint64_t now, Conn& c);                                                       // SEC-2: false = closed
  void send_out();
  void strike(uint64_t now, Ip4 ip);
  void log_msg(const std::string& line);
  bool reopen_sockets(const char* why);  // LS-6: close, re-detect the address, open; false = still down

  ServerOptions opt_;
  std::unique_ptr<RelayCore> relay_;
  Lobby lobby_;
  blt2::app::lchan::ServerChan chan_;   // SEC-2: the B2L/3 lobby channel (a key per run)
  Discovery disc_;
  SuspendClock clock_;
  net::sock_t udp_ = net::BAD_SOCK, listen_ = net::BAD_SOCK;
  std::vector<Conn> conns_;
  RateTable req_rate_;
  StrikeTable strikes_;
  ServerStats stats_;
  uint64_t start_ = 0, idle_since_ = 0, last_idle_check_ = 0;
  uint64_t injected_gap_ = 0;
  std::atomic<uint64_t> external_gap_{0};  // note_suspension (another thread)
  uint64_t socket_retry_at_ = 0;           // LS-6: the next try while the sockets are down (0 = up)
  uint32_t udp_err_run_ = 0;               // LS-6: receive errors in a row with nothing received
  int fail_opens_ = 0;                     // test hook inject_open_failures
  int fail_polls_ = 0;                     // test hook inject_poll_errors
  uint64_t last_error_reopen_ = 0;         // [3.5 NR-1] when the last socket error closed and reopened the sockets (0 = never)
  std::vector<uint8_t> buf_;
  std::function<void(uint64_t)> periodic_;
  uint64_t periodic_us_ = 0, last_periodic_ = 0;
  std::unique_ptr<VoiceShell> voice_;  // V3-VOICE: declared last, destroyed first (its thread stops before the sockets close)
};

}  // namespace lansrv
