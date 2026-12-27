// app20/lansrv/src/voice_shell.h -- the voice thread of the in-process LAN server (V3-VOICE; ruling 71; plan review
// R5; docs/V3_LANSRV.md §17): the IO shell of VoiceHub, as server.rs voice_loop is the Rust hub's.
//
// The server thread (server.cpp, the one poll() thread of relay, lobby and discovery) does one compare per datagram
// (magic B2 56) and push(): a copy into a fixed single-producer/single-consumer ring of queue_cap slots. A full ring
// drops the datagram (drop_queue_full); the server thread never waits for the voice thread (the only lock it takes
// is the wake-up's, held for a flag write). Everything else runs on the voice thread at a lower priority (macOS QoS
// utility, Linux nice +10, Windows below normal; a hosting Switch sets on_thread_start: core 2, priority below the
// relay thread, commit 7): authentication, caps, sealing and the sends, on the server's own UDP socket (same port,
// so the clients' NAT mappings hold). So voice cannot delay a game datagram beyond one compare and one push.
//
// R5 (a hosting Switch: 4 speakers x 7 listeners x 50 frames/s = 1,400 sendto/s): send_per_s / send_burst is a
// sendto budget of the voice thread (0 = none, as blt2-server); a datagram over it is not sent (drop_send_budget).
// The hub's own caps (member, speakers, room, global) bound the forwards first; the budget bounds what the voice
// path can ask of the OS (on the Switch the BSD service the relay thread also sends through).
//
// The socket: the server hands it over with set_socket() after every open and takes it back (BAD_SOCK) before it
// closes it (a suspension recreates the sockets); set_socket waits for an in-flight send batch, so the voice thread
// never sends on a closed or reused descriptor.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "net_os.h"
#include "voice_hub.h"

namespace lansrv {

struct VoiceShellConfig {
  HubConfig hub;
  size_t queue_cap = 1024;          // server.rs VOICE_QUEUE (datagrams); full = dropped, never waited for
  double send_per_s = 0.0;          // R5 sendto budget per second (0 = no budget, as blt2-server)
  double send_burst = 0.0;          // its burst (0 = a fifth of a second of send_per_s, at least 64)
  uint64_t poll_us = 1000000;       // hub.poll every this (server.rs: 1 s)
  std::function<void()> on_thread_start;  // first call on the voice thread; empty = lower this thread's priority
  // RR-4 / R5 proposal for the in-process server of a hosting Switch (commit 7 decides; nothing uses it yet):
  // 1 LAN room of 8, so 64 sessions, a 256-datagram queue (~170 KB), a 1,600/s sendto budget (R5's 1,400 + PONGs
  // and bursts), the global egress at the room cap; member, speaker and room caps as blt2-server.
  // v3.1 VOICE8: `talkers` = the speaker cap (1..8; 4 = the sizes above, unchanged); above 4 the room cap follows it
  // (room_kbps_for_speakers) and the queue and the sendto budget grow with it (64 slots and 400 sends/s per talker:
  // 7 talkers = 448 slots, 2,800/s for 7 x 7 x 50 = 2,450 forwards/s).
  static VoiceShellConfig switch_host(uint8_t talkers = kDefaultVoiceTalkers);   // [3.6 H-095] was 4
};

class VoiceShell {
 public:
  explicit VoiceShell(VoiceShellConfig cfg);
  ~VoiceShell();  // stops and joins the voice thread
  VoiceShell(const VoiceShell&) = delete;
  VoiceShell& operator=(const VoiceShell&) = delete;

  void start();  // starts the voice thread (idempotent)
  void stop();

  // Server thread (single producer): queue one voice datagram. false = dropped (ring full, or over kMaxDgram: counted
  // as the hub counts an oversized datagram). Never blocks on the voice thread.
  bool push(Ip4 ip, uint16_t port, const uint8_t* d, size_t n);
  // The lobby's directory (server thread).
  void command(VoiceCmd c);
  // Server thread: the UDP socket to send on (BAD_SOCK = none: replies are dropped). Waits for an in-flight batch.
  void set_socket(net::sock_t s);
  // The hub's counters with the shell's own (queue, oversize, budget), published by the voice thread.
  VoiceSnapshot snapshot() const;
  const VoiceShellConfig& config() const { return cfg_; }

  // Tests: run the voice thread's work once on the calling thread (no thread started), at hub time now_us.
  void run_once_for_test(uint64_t now_us);

 private:
  struct Slot {
    Ip4 ip = 0;
    uint16_t port = 0;
    uint16_t len = 0;
    uint8_t data[blt2::voice::kMaxDgram];
  };
  void loop();
  void wake();
  bool drain(uint64_t now_us);  // true when anything was processed
  bool take_cmds(uint64_t now_us);
  void flush();
  void publish();
  uint64_t now_us() const;

  VoiceShellConfig cfg_;
  VoiceHub hub_;
  // SPSC ring: head_ = next slot the voice thread reads, tail_ = next slot the server thread writes (both monotonic)
  std::unique_ptr<Slot[]> ring_;
  size_t cap_;
  std::atomic<size_t> head_{0}, tail_{0};
  std::atomic<uint64_t> queue_full_{0}, oversize_dgrams_{0}, oversize_bytes_{0};
  // wake-up
  std::mutex wake_mu_;
  std::condition_variable wake_cv_;
  bool pending_ = false, stop_ = false;
  std::atomic<bool> stopping_{false};
  // directory commands
  std::mutex cmd_mu_;
  std::deque<VoiceCmd> cmds_;
  // the socket, guarded for the whole of a send batch
  std::mutex sock_mu_;
  net::sock_t sock_ = net::BAD_SOCK;
  // sendto budget (voice thread only)
  std::pair<double, uint64_t> budget_{0.0, 0};
  uint64_t drop_send_budget_ = 0, send_errors_ = 0;
  uint64_t proc_ns_ = 0, proc_n_ = 0, last_poll_ = 0;
  // published snapshot
  mutable std::mutex snap_mu_;
  VoiceSnapshot snap_;
  std::chrono::steady_clock::time_point t0_;
  std::thread th_;
  bool started_ = false;
};

}  // namespace lansrv
