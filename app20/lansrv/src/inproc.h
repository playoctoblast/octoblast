// app20/lansrv/src/inproc.h -- the LAN server inside an app process (ruling 69 F4, plan §6 stage 5 commit 7;
// docs/V3_LANHOST.md). Portable: the Switch host (host/switch/lan_host_switch.cpp) runs it on a console, the desk tests
// run it on 127.0.0.1.
//
// InProcSpec is what the app's relay child would pass to blt2-lansrv on the command line
// (`--mode lan --port P --idle-exit-secs N --party on [--advertise-ip IP] [--k1 on --hostmig on|off]`, relay_child.cpp);
// inproc_config() builds the same ServerOptions + RelayConfig as main_lansrv.cpp does for that line (a TEST build's
// defaults: K1 on, party on, host migration on unless the app says off, automatic L in the background worker, voice on),
// minus the process parts (pidfile, signals, environment). console_caps applies the RR-4 / R5 sizes for a console
// (smaller memory bounds, VoiceShellConfig::switch_host()); no protocol value changes with it.
//
// InProcServer owns one Server and runs it on a thread the caller provides (ThreadOps: the Switch pins a libnx thread
// off the emulation core; the default is a std::thread). start() opens the sockets on the calling thread first, so a
// port in use is reported at once; stop() asks the loop to end and joins. note_suspension() may be called from any
// thread (the Switch's applet hook after sleep).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "relay_core.h"
#include "server.h"

namespace lansrv {

namespace b5 {
class Writer;
}

struct InProcSpec {
  uint16_t port = DEFAULT_LOBBY_PORT;
  std::string bind_ip = "0.0.0.0";
  std::string advertise_ip;      // the app's local IP; empty or 127.0.0.1 = detect (as blt2-lansrv without the flag)
  double idle_exit_s = 60;       // --idle-exit-secs (the app passes 60); <= 0 = never
  bool party = true;             // --party on (the app always passes it)
  std::string hostmig;           // "on" | "off" (--k1 on --hostmig X) | "" = the TEST defaults (K1 on, hostmig on)
  bool voice = true;             // blt2-lansrv's default (--voice on)
  bool console_caps = false;     // RR-4 / R5: the console sizes (see inproc.cpp)
  int voice_talkers = 0;         // v3.1 VOICE8: the voice talker cap (1..8; 0 = kDefaultVoiceTalkers = 7, 3.6 H-095), its room cap and sizes
  bool rejoin = true;            // 3.5 LANSRV-PAR: --rejoin on (the app child line's default: BLT2_SPECTATE on)
  // 3.5 SW-ODA (ruling 148): the host device's own member leaving closes its room for everyone, and its seat is never
  // re-elected away (see LobbyConfig::host_leave_closes). stop() also closes every room and keeps answering for
  // `stop_drain_ms` (the members' 1.2 s polls get "Oda bulunamadi." = their 'odayi kapatti' card before the sockets go);
  // 0 = no wait
  bool host_leave_closes = true;
  uint32_t stop_drain_ms = 2600;
  bool takeover = false;         // 3.5 BOT-2: --takeover on (the app child line with BLT2_TAKEOVER; needs rejoin)
  bool seed = false;             // 3.6 DURUM-LANSRV: --seed on (DURUM-ROLE; needs rejoin); the Switch host sets it (DURUM-YOLLAR, ruling 288)
  std::function<void()> worker_thread_start;              // AutoLWorker's and the voice thread's first call
  std::function<void(const std::string&)> log;             // the shell's lines (empty: stdout)
  // a clock (µs) that keeps counting while the machine sleeps, read at most once per second of the loop: a jump the raw
  // clock did not show is a suspension of that length (with host migration). Empty: the wall clock. The Switch passes
  // the time service's steady clock, because there both the raw and the wall clock come from the system tick.
  std::function<uint64_t()> sleep_clock_us;
  // R-7 / relay_cost on a console (plan stage 5 gate C3): every cost_log_s of loop time while the relay has sessions,
  // one "[blt2-lansrv] cost:" line through `log`: datagrams in/out, the server thread's CPU time (thread_cpu_us, read on
  // that thread; empty = CLOCK_THREAD_CPUTIME_ID where it exists, else not shown) per received datagram, the voice
  // thread's processing time, the last automatic-L computation. 0 = off.
  double cost_log_s = 0;
  std::function<uint64_t()> thread_cpu_us;
  // 3.7 P-YEREL-LANSRV (docs/v37/P-YEREL-LANSRV.md): the LAN match's recording, the desktop child's `--replays on --replay-dir
  // DIR --replay-max-mb N --replay-max-files N` (relay_child.cpp). Non-empty with rejoin: every finished match of the room is
  // written to DIR on its own thread (replay_rec.h; worker_thread_start is its first call) for the host's "Sunucuya gönder".
  // The device host's limits (b5::DEVICE_MAX_*): smaller than the desktop's 512 MiB, the folder shares the console's storage.
  std::string replay_dir;
  uint64_t replay_max_mb = 256;
  size_t replay_max_files = 100;
  uint64_t replay_days = 90;
  // 3.7 Y-NOKTA (YUKLENEN-TEKRAR-NOKTA, H-410): with the recording, the round points beside each match (`<id>.b5p`; the desktop
  // child's `--replay-points on`), so an upload plays from any round. Needs seed (the points are the round-start states).
  bool replay_points = true;
};

struct InProcConfig {
  ServerOptions so;
  RelayConfig rc;
  bool k1 = true, hostmig = true;
};

InProcConfig inproc_config(const InProcSpec& spec);
// One line for the logs: what runs (port, advertise, L, K1, hostmig, party, voice, caps).
std::string inproc_describe(const InProcConfig& c);

class InProcServer {
 public:
  struct ThreadOps {
    // start `body` on a new thread; false = could not (the server is then closed again)
    std::function<bool(std::function<void()> body)> spawn;
    std::function<void()> join;   // waits for that thread
  };
  InProcServer();   // out of line: b5::Writer is complete in inproc.cpp only
  ~InProcServer();
  InProcServer(const InProcServer&) = delete;
  InProcServer& operator=(const InProcServer&) = delete;

  // Opens the sockets (here, on the caller's thread) and starts the loop. false + err: port in use ("kullaniliyor"),
  // or the thread did not start. A running server is stopped first.
  bool start(const InProcSpec& spec, ThreadOps ops, std::string* err);
  void stop();
  // the loop runs (false after stop(), idle exit or a thread that ended)
  bool running() const { return started_ && !loop_done_.load(); }
  uint16_t port() const { return port_; }
  std::string advertise_ip() const { return advertise_; }
  std::string describe() const { return describe_; }
  void note_suspension(uint64_t gap_us);
  // the shell's counters, copied by the loop once per second and once more by stop() (any thread)
  ServerStats stats() const;

 private:
  std::unique_ptr<b5::Writer> writer_;   // 3.7 P-YEREL-LANSRV: outlives server_ (the relay offers into it until it goes)
  std::unique_ptr<Server> server_;
  ThreadOps ops_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> loop_done_{false};
  std::atomic<bool> started_{false};
  uint16_t port_ = 0;
  std::string advertise_, describe_;
  mutable std::atomic<uint64_t> pending_gap_{0};
  struct StatsBox;
  std::shared_ptr<StatsBox> stats_box_;
};

}  // namespace lansrv
