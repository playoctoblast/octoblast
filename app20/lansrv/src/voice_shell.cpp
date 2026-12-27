// app20/lansrv/src/voice_shell.cpp -- see voice_shell.h (port of net/blt2-net/src/server.rs voice_loop and the relay
// thread's voice demux).
#include "voice_shell.h"

#include <algorithm>
#include <cstring>

#if defined(__APPLE__)
#include <pthread.h>
#include <sys/qos.h>
#elif defined(__linux__)
#include <sys/resource.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace lansrv {

namespace {

// server.rs lower_thread_priority (+ Windows): the voice thread yields to the server thread.
void lower_thread_priority() {
#if defined(__APPLE__)
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
#elif defined(__linux__)
  setpriority(PRIO_PROCESS, 0, 10);  // this thread (Linux: per-thread nice)
#elif defined(_WIN32)
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
}

constexpr size_t BATCH_MAX = 256;  // server.rs: at most 256 datagrams per wake-up before the directory and the timers

}  // namespace

VoiceShellConfig VoiceShellConfig::switch_host(uint8_t talkers) {
  VoiceShellConfig c;
  // v3.1 VOICE8: the talker cap and the sizes that follow it; 4 gives exactly the 3.0 sizes (the default is 7 since 3.6 H-095)
  c.hub.max_speakers = static_cast<uint8_t>(std::clamp<int>(talkers, 1, 8));
  c.hub.room_kbps = room_kbps_for_speakers(c.hub.max_speakers);
  const double scale = std::max(4, int(c.hub.max_speakers));
  c.hub.max_sessions = 64;
  c.hub.global_kbps = c.hub.room_kbps;
  c.queue_cap = size_t(64 * scale);  // 256 at 4 talkers: ~1.3 s of 4 x 50 frames/s; 448 at 7: the same time at 7 x 50
  c.send_per_s = 400.0 * scale;      // 1,600 at 4 (R5: 4 x 7 x 50 = 1,400 + PONGs); 2,800 at 7 (7 x 7 x 50 = 2,450)
  c.send_burst = 80.0 * scale;       // 320 at 4
  return c;
}

VoiceShell::VoiceShell(VoiceShellConfig cfg)
    : cfg_(std::move(cfg)),
      hub_(cfg_.hub),
      ring_(new Slot[std::max<size_t>(cfg_.queue_cap, 1)]),
      cap_(std::max<size_t>(cfg_.queue_cap, 1)),
      t0_(std::chrono::steady_clock::now()) {
  publish();
}

VoiceShell::~VoiceShell() { stop(); }

void VoiceShell::start() {
  if (started_) return;
  started_ = true;
  th_ = std::thread([this] { loop(); });
}

void VoiceShell::stop() {
  stopping_.store(true, std::memory_order_relaxed);
  {
    std::lock_guard<std::mutex> g(wake_mu_);
    stop_ = true;
  }
  wake_cv_.notify_all();
  if (th_.joinable()) th_.join();
}

uint64_t VoiceShell::now_us() const {
  // the voice thread's own monotonic clock (server.rs Clock), starting at 1 us (0 means "never" in the hub's timers)
  return 1 + static_cast<uint64_t>(
                 std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0_).count());
}

void VoiceShell::wake() {
  {
    std::lock_guard<std::mutex> g(wake_mu_);
    pending_ = true;
  }
  wake_cv_.notify_one();
}

bool VoiceShell::push(Ip4 ip, uint16_t port, const uint8_t* d, size_t n) {
  if (n > blt2::voice::kMaxDgram) {
    // the hub would count it (rx, drop_bad) without reading it: count it here and keep the slot
    oversize_dgrams_.fetch_add(1, std::memory_order_relaxed);
    oversize_bytes_.fetch_add(n, std::memory_order_relaxed);
    return false;
  }
  const size_t t = tail_.load(std::memory_order_relaxed);
  const size_t h = head_.load(std::memory_order_acquire);
  if (t - h >= cap_) {
    queue_full_.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  Slot& s = ring_[t % cap_];
  s.ip = ip;
  s.port = port;
  s.len = static_cast<uint16_t>(n);
  if (n) std::memcpy(s.data, d, n);
  tail_.store(t + 1, std::memory_order_release);
  wake();
  return true;
}

void VoiceShell::command(VoiceCmd c) {
  {
    std::lock_guard<std::mutex> g(cmd_mu_);
    cmds_.push_back(std::move(c));
  }
  wake();
}

void VoiceShell::set_socket(net::sock_t s) {
  std::lock_guard<std::mutex> g(sock_mu_);
  sock_ = s;
}

VoiceSnapshot VoiceShell::snapshot() const {
  std::lock_guard<std::mutex> g(snap_mu_);
  return snap_;
}

void VoiceShell::publish() {
  VoiceSnapshot s = hub_.snapshot();
  const uint64_t od = oversize_dgrams_.load(std::memory_order_relaxed);
  s.counters.rx_dgrams += od;
  s.counters.rx_bytes += oversize_bytes_.load(std::memory_order_relaxed);
  s.counters.drop_bad += od;
  s.counters.drop_queue_full = queue_full_.load(std::memory_order_relaxed);
  s.proc_ns_total = proc_ns_;
  s.proc_dgrams = proc_n_;
  s.drop_send_budget = drop_send_budget_;
  s.send_errors = send_errors_;
  std::lock_guard<std::mutex> g(snap_mu_);
  snap_ = s;
}

void VoiceShell::flush() {
  if (!hub_.has_out()) return;
  std::vector<VoiceOut> outs = hub_.take_out();
  const double burst = cfg_.send_burst > 0 ? cfg_.send_burst : std::max(64.0, cfg_.send_per_s / 5.0);
  std::lock_guard<std::mutex> g(sock_mu_);
  for (const VoiceOut& o : outs) {
    if (cfg_.send_per_s > 0 && !bucket_take(&budget_, now_us(), burst, cfg_.send_per_s)) {
      ++drop_send_budget_;
      continue;
    }
    if (sock_ == net::BAD_SOCK || !net::udp_send(sock_, o.bytes.data(), o.bytes.size(), o.ip, o.port)) ++send_errors_;
  }
}

bool VoiceShell::drain(uint64_t now) {
  // the directory first (a seat's HELLO right after its JoinRoom finds its room even when both wait in this round;
  // server.rs takes datagrams first and lets the client's HELLO resend cover it), then the datagrams, then the
  // directory again (what the lobby sent meanwhile), then the timers
  bool any = take_cmds(now);
  size_t h = head_.load(std::memory_order_relaxed);
  for (size_t k = 0; k < BATCH_MAX; ++k) {
    const size_t t = tail_.load(std::memory_order_acquire);
    if (h == t) break;
    const Slot& s = ring_[h % cap_];
    const auto t0 = std::chrono::steady_clock::now();
    hub_.on_datagram(now, s.ip, s.port, s.data, s.len);
    flush();
    proc_ns_ += static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
    ++proc_n_;
    ++h;
    head_.store(h, std::memory_order_release);  // the slot is free for the server thread from here on
    any = true;
  }
  any = take_cmds(now) || any;
  if (now >= last_poll_ + cfg_.poll_us) {
    last_poll_ = now;
    hub_.poll(now);
    flush();
  }
  return any;
}

bool VoiceShell::take_cmds(uint64_t now) {
  std::deque<VoiceCmd> cmds;
  {
    std::lock_guard<std::mutex> g(cmd_mu_);
    cmds.swap(cmds_);
  }
  for (const auto& c : cmds) {
    hub_.on_cmd(now, c);
    flush();
  }
  return !cmds.empty();
}

void VoiceShell::run_once_for_test(uint64_t now) {
  while (drain(now)) {
  }
  publish();
}

void VoiceShell::loop() {
  if (cfg_.on_thread_start) {
    cfg_.on_thread_start();
  } else {
    lower_thread_priority();
  }
  for (;;) {
    {
      std::unique_lock<std::mutex> lk(wake_mu_);
      // server.rs: 5 ms while sessions exist (timers), else 50 ms
      const auto wait = std::chrono::milliseconds(hub_.session_count() > 0 ? 5 : 50);
      wake_cv_.wait_for(lk, wait, [this] { return pending_ || stop_; });
      if (stop_) break;
      pending_ = false;
    }
    // a steady flood keeps this inner loop busy; it still publishes per round and sees a stop
    while (!stopping_.load(std::memory_order_relaxed) && drain(now_us())) publish();
    publish();
  }
  publish();
}

}  // namespace lansrv
