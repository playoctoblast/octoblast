// app20/voice/engine.cpp -- see engine.h.
#include "voice/engine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#if defined(__SWITCH__)
// libnx stays out of voice/ (layer rules): host/switch/entropy_switch.cpp wraps randomGet
extern "C" void blt2_switch_random_bytes(void* out, size_t n);
#endif

#include "app/net_sock.h"
#include "voice/codec.h"
#include "voice/dsp.h"
#include "voice/jitter.h"
#include "voice/mix_step.h"
#include "voice/stream_pick.h"
#include "voice/wire.h"

namespace blt2::voice {

namespace net = blt2::app::net;

const char* to_string(LinkState s) {
  switch (s) {
    case LinkState::Off: return "off";
    case LinkState::Connecting: return "connecting";
    case LinkState::Live: return "live";
    case LinkState::NoVoiceServer: return "no_voice_server";
    case LinkState::Rejected: return "rejected";
    case LinkState::Failed: return "failed";
  }
  return "?";
}

uint64_t Engine::now_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

namespace {

constexpr uint64_t kPingUs = 2'000'000;          // keepalive (the server drops a session after 15 s of silence)
constexpr uint64_t kSilentUs = 10'000'000;       // nothing from the server for this long: say HELLO again
constexpr uint64_t kSpeakingUs = 250'000;        // "konuşuyor" after the last audio frame
constexpr uint64_t kPttTailUs = 150'000;         // keep sending this long after push-to-talk is released
constexpr uint64_t kCaptureIdleUs = 10'000'000;  // push-to-talk: close the microphone after this long unused
constexpr uint64_t kVadHoldUs = 300'000;         // voice activity: hang-over after the last loud frame
constexpr double kVadGateDb = -45.0;             // voice activity threshold (dBFS RMS)
constexpr uint64_t kHelloDelaysMs[] = {0, 500, 1000, 2000, 4000};
constexpr int kHelloTries = 5;
constexpr uint64_t kGiveUpUs = 8'000'000;        // no WELCOME 8 s after the first HELLO: the server has no voice
constexpr uint64_t kRetryUs = 10'000'000;        // after a REJECT
constexpr size_t kProbeMax = 4096;
constexpr double kPi = 3.14159265358979323846;

constexpr uint64_t kCaptureGapUs = 100'000;      // [v3-voice2] no microphone frame for this long: the echo reference idles

struct Probe {
  std::array<uint64_t, kProbeMax> t{};
  std::atomic<uint32_t> n{0};
  void add(uint64_t v) {
    const uint32_t i = n.load(std::memory_order_relaxed);
    if (i >= kProbeMax) return;
    t[i] = v;
    n.store(i + 1, std::memory_order_release);
  }
  std::string json() const {
    const uint32_t k = n.load(std::memory_order_acquire);
    std::string s = "[";
    for (uint32_t i = 0; i < k; ++i) {
      if (i) s += ",";
      s += std::to_string(t[i]);
    }
    return s + "]";
  }
};

// [v3-switch-voice] the cost of one net-thread step (capture chain per frame, Opus encode per frame, all decodes of one
// playout frame), for the Switch's in-app measurement (plan V3_SWITCH_VOICE C-V1 C5, V3_VOICE2 V2-9): a histogram of
// 50 us bins to 10 ms plus the exact maximum. Written by the net thread only; read for logs (relaxed atomics).
struct CostStat {
  static constexpr int kBins = 200;
  static constexpr uint32_t kBinUs = 50;
  std::array<std::atomic<uint32_t>, kBins> bins{};
  std::atomic<uint32_t> n{0}, max_us{0};
  void add(uint64_t us) {
    const uint32_t u = us > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(us);
    bins[std::min<size_t>(u / kBinUs, kBins - 1)].fetch_add(1, std::memory_order_relaxed);
    n.fetch_add(1, std::memory_order_relaxed);
    if (u > max_us.load(std::memory_order_relaxed)) max_us.store(u, std::memory_order_relaxed);
  }
  // nearest rank over the bins (the bin's upper edge), us
  uint32_t pct(double q) const {
    const uint32_t total = n.load(std::memory_order_relaxed);
    if (total == 0) return 0;
    const uint64_t want = std::max<uint64_t>(1, uint64_t(std::ceil(q * double(total))));
    uint64_t acc = 0;
    for (int i = 0; i < kBins; ++i) {
      acc += bins[size_t(i)].load(std::memory_order_relaxed);
      if (acc >= want) return uint32_t(i + 1) * kBinUs;
    }
    return max_us.load(std::memory_order_relaxed);
  }
  std::string json() const {
    char b[96];
    std::snprintf(b, sizeof b, "{\"n\":%u,\"p50_us\":%u,\"p90_us\":%u,\"max_us\":%u}", n.load(std::memory_order_relaxed), pct(0.5),
                  pct(0.9), max_us.load(std::memory_order_relaxed));
    return b;
  }
};

// WAV (RIFF, 16-bit PCM) -> 48 kHz mono, linear resampling.
bool load_wav(const std::string& path, std::vector<int16_t>* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 44 || std::memcmp(b.data(), "RIFF", 4) != 0 || std::memcmp(b.data() + 8, "WAVE", 4) != 0) return false;
  auto u16 = [&](size_t o) { return uint16_t(b[o] | (b[o + 1] << 8)); };
  auto u32 = [&](size_t o) { return uint32_t(b[o]) | uint32_t(b[o + 1]) << 8 | uint32_t(b[o + 2]) << 16 | uint32_t(b[o + 3]) << 24; };
  size_t p = 12;
  int ch = 0, rate = 0, bits = 0;
  const uint8_t* data = nullptr;
  size_t data_len = 0;
  while (p + 8 <= b.size()) {
    const uint32_t len = u32(p + 4);
    if (std::memcmp(b.data() + p, "fmt ", 4) == 0 && p + 24 <= b.size()) {
      if (u16(p + 8) != 1) return false;   // PCM only
      ch = u16(p + 10);
      rate = int(u32(p + 12));
      bits = u16(p + 22);
    } else if (std::memcmp(b.data() + p, "data", 4) == 0) {
      data = b.data() + p + 8;
      data_len = std::min<size_t>(len, b.size() - (p + 8));
    }
    p += 8 + len + (len & 1);
  }
  if (!data || bits != 16 || ch < 1 || ch > 2 || rate < 8000 || rate > 192000) return false;
  const size_t frames = data_len / size_t(2 * ch);
  std::vector<float> mono(frames);
  for (size_t i = 0; i < frames; ++i) {
    float acc = 0;
    for (int c = 0; c < ch; ++c) acc += float(int16_t(u16(size_t(data - b.data()) + (i * ch + c) * 2)));
    mono[i] = acc / float(ch);
  }
  const double step = double(rate) / kRate;
  out->clear();
  for (double x = 0; x + 1 < double(frames); x += step) {
    const size_t i = size_t(x);
    const double fr = x - double(i);
    out->push_back(int16_t(std::lround(mono[i] * (1 - fr) + mono[i + 1] * fr)));
  }
  return !out->empty();
}

}  // namespace

struct Engine::Impl {
  // main thread -> net thread
  std::mutex mu;
  std::optional<RoomLink> want_link;
  EngineConfig want_cfg;
  // net thread -> main thread
  mutable std::mutex st_mu;
  EngineStatus st;

  // net thread only
  net::sock_t sock = net::kBadSock;
  net::V4 server;
  std::optional<RoomLink> link;
  EngineConfig cfg;
  uint64_t session_id = 0;
  std::optional<Keys> keys;
  uint32_t tx_seq = 0;
  ReplayWindow rx;
  LinkState state = LinkState::Off;
  int hello_tries = 0;
  uint64_t first_hello_us = 0, next_hello_us = 0, last_rx_us = 0, last_ping_us = 0, retry_at_us = 0;
  uint32_t ping_nonce = 0;
  uint64_t ping_sent_us = 0;
  int rtt_ms = -1;
  uint8_t members = 0;
  uint8_t reject_reason = 0;
  std::unique_ptr<Encoder> enc;
  std::array<std::unique_ptr<Decoder>, 8> dec;
  std::array<JitterBuffer, 8> jb;
  PlayoutClock clock;   // [v3/voice-fix] the playout's own 20 ms schedule (voice/playout.h, ruling 89)
  uint64_t out_written = 0;   // [v3/voice-fix] ring samples ever queued (the meter's positions)
  std::array<uint64_t, 8> heard_us{};
  uint32_t frame_seq = 0;
  // [v3-voice2] the capture chain and the echo reference (voice/dsp.h); the playout limiter (voices above 100 %)
  EchoRef ref;
  std::unique_ptr<CaptureDsp> dsp;
  Limiter play_lim{0.97f, 80.0f, kRate};
  uint64_t last_cap_frame_us = 0;
  double gate_db = -180;
  std::atomic<uint64_t> ref_live_frames{0}, ref_dead_frames{0};
  std::atomic<int> erle_db10{-10}, agc_gain_db{0};   // ERLE x 10 (-10 unknown), the AGC's gain (dB)
  bool tx = false;
  uint64_t ptt_up_us = 0, last_ptt_us = 0, vad_until_us = 0;
  bool ptt_was = false;
  float level = 0;
  // SW-MAC: std::random_device is a fixed-seed mt19937 on devkitA64/libnx, so the Switch seeds from the kernel's entropy
  // (blt2_switch_random_bytes); session_id and ping_nonce below would otherwise depend on the clock alone.
  static uint64_t seed_entropy() {
#if defined(__SWITCH__)
    uint64_t v = 0;
    blt2_switch_random_bytes(&v, sizeof v);
    return v;
#else
    return std::random_device{}();
#endif
  }
  std::mt19937_64 rng{seed_entropy() ^ uint64_t(Engine::now_us())};

  // counters (read by debug_json from the main thread)
  std::atomic<uint64_t> frames_sent{0}, frames_recv{0}, frames_played{0}, concealed{0}, late_drops{0}, overflow_drops{0},
      bytes_sent{0}, bytes_recv{0}, hellos{0}, out_underruns{0}, capture_frames{0}, capture_dropped{0}, produced{0};
  // [v3/voice-fix] the playout clock: PLC ticks that waited for a late frame, frames skipped to shrink the delay, and the
  // clock's own counters (net thread writes, debug_json reads)
  std::atomic<uint64_t> slips{0}, shrinks{0}, clk_starts{0}, clk_holds{0}, clk_repads{0}, clk_resyncs{0};
  std::atomic<uint32_t> clk_lead{PlayoutClock().lead()}, clk_period_ns{20000000};
  std::atomic<int32_t> clk_margin_us{int32_t(PlayoutClock::kMarginUs)}, clk_repad_ms{-1};
  std::atomic<uint64_t> clk_ticks{0}, clk_late2{0}, clk_late5{0}, clk_late10{0};
  // [v3-voice2] the heartbeat gate: frames that would have gone out (push-to-talk held / its tail, or "Hep açık" heard
  // speech, with a live link) but the UI had drawn no frame with the mark within the window: dropped, never counted as sent
  std::atomic<uint64_t> gate_dropped{0};
  std::mutex lat_mu;
  std::array<std::vector<uint32_t>, 8> net_lat;   // receive time - the speaker's t_send_us (same machine: one-way)
  Probe bursts;   // test source: the time the first sample of each burst was "spoken"
  Probe onsets;   // mix_into: the time voice first reached the device buffer after >= 250 ms of quiet
  CostStat cost_dsp, cost_enc, cost_dec;   // [v3-switch-voice]
  // [v3.1 VOICE8] the decode cap (voice/stream_pick.h), the decodes of one playout frame by the number of streams it
  // decoded (index 1..8), the frames played per seat; the picker's counters for debug_json (net thread writes)
  StreamPicker picker;
  std::array<CostStat, 9> cost_dec_n;
  std::array<std::atomic<uint64_t>, 8> played_by_slot{};
  std::atomic<uint64_t> dec_skipped{0}, dec_swaps{0}, dec_resets{0};
  std::atomic<int> dec_most{0};
  // [3.6 J-SESLI] one tick of the mix (voice/mix_step.h: pre-roll rewinds, fades, the blend after a skip, who is not heard);
  // the first frame queued after a pad of silence ramps in (no step after a gap); the counters for debug_json
  MixStep mixer;
  bool ramp_next = false;
  std::atomic<uint64_t> dec_rewinds{0}, dec_rewound{0}, dec_fade_outs{0}, catchups{0}, clk_stalls{0};
  // [3.5 AND-SES-2] the receive line (Engine::rx_line): datagrams and why they were dropped; forwarded voice frames and why
  // they were not buffered; decodes that failed; the link's slot and the config in effect (net thread writes)
  std::atomic<uint64_t> rx_dgrams{0}, rx_bad{0}, rx_old_session{0}, rx_replay{0}, rx_auth{0}, fwd_own{0}, fwd_muted{0},
      fwd_end{0}, dec_fail{0};
  std::atomic<int> rx_slot{-1}, rx_volume{100};
  std::atomic<uint32_t> rx_muted{0};
};

namespace {
std::atomic<Engine::LogSink> g_log_sink{nullptr};
}  // namespace

void Engine::set_log_sink(LogSink s) { g_log_sink.store(s); }

std::string Engine::rx_line() const {
  const Impl& m = *impl_;
  const EngineStatus st = status();
  char b[720];
  std::snprintf(b, sizeof b,
                "[voice] receive: link %s slot %d members 0x%02X volume %d muted 0x%02X | datagrams %llu (dropped: bad %llu, old session "
                "%llu, replay %llu, decryption %llu) | voice frames %llu (own slot %llu, muted %llu, end %llu) | played %llu concealed %llu "
                "late %llu overflow %llu decode-failed %llu | device pulls %llu, audible frames %llu, not written %llu",
                to_string(st.state), m.rx_slot.load(), unsigned(st.members), m.rx_volume.load(), unsigned(m.rx_muted.load()),
                (unsigned long long)m.rx_dgrams.load(), (unsigned long long)m.rx_bad.load(), (unsigned long long)m.rx_old_session.load(),
                (unsigned long long)m.rx_replay.load(), (unsigned long long)m.rx_auth.load(), (unsigned long long)m.frames_recv.load(),
                (unsigned long long)m.fwd_own.load(), (unsigned long long)m.fwd_muted.load(), (unsigned long long)m.fwd_end.load(),
                (unsigned long long)m.frames_played.load(), (unsigned long long)m.concealed.load(), (unsigned long long)m.late_drops.load(),
                (unsigned long long)m.overflow_drops.load(), (unsigned long long)m.dec_fail.load(), (unsigned long long)mix_pulls_.load(),
                (unsigned long long)mix_audible_.load(), (unsigned long long)mix_nowrite_.load());
  return b;
}

namespace {
// [v3-switch-voice] the default spawn: a plain std::thread (the desktop, as before the seam)
class StdThread final : public ThreadHandle {
 public:
  explicit StdThread(std::function<void()> body) : t_(std::move(body)) {}
  ~StdThread() override { join(); }
  void join() override {
    if (t_.joinable()) t_.join();
  }

 private:
  std::thread t_;
};
}  // namespace

Engine::Engine(EngineOptions opt) : opt_(std::move(opt)), impl_(new Impl) {
  net::init();
  impl_->picker.set_cap(opt_.max_decode);   // [v3.1 VOICE8] before the net thread starts
  auto start = [this](const char* name, std::function<void()> body) -> std::unique_ptr<ThreadHandle> {
    std::function<void()> run = [this, name, b = std::move(body)]() {
      if (opt_.on_thread_start) opt_.on_thread_start(name);
      b();
    };
    if (opt_.spawn) return opt_.spawn(name, std::move(run));
    return std::make_unique<StdThread>(std::move(run));
  };
  net_ = start("voice-net", [this] { net_loop(); });
  if (!opt_.test_source.empty()) src_ = start("voice-src", [this] { source_loop(); });
}

Engine::~Engine() {
  stop_.store(true);
  if (src_) src_->join();
  if (net_) net_->join();
}

void Engine::set_room(const std::optional<RoomLink>& link) {
  std::lock_guard<std::mutex> g(impl_->mu);
  impl_->want_link = link;
}

void Engine::set_config(const EngineConfig& c) {
  std::lock_guard<std::mutex> g(impl_->mu);
  impl_->want_cfg = c;
}

void Engine::set_ptt(bool down) { ptt_.store(down, std::memory_order_relaxed); }

void Engine::ui_frame_drawn(bool open_mic_mark, uint64_t t_us) { ui_hb_.drawn(open_mic_mark, t_us, now_us()); }

std::string Engine::cost_line() const {
  const Impl& m = *impl_;
  char b[256];
  std::snprintf(b, sizeof b, "dsp n=%u p50=%u p90=%u max=%u us; enc n=%u p50=%u p90=%u max=%u us; dec n=%u p50=%u p90=%u max=%u us",
                m.cost_dsp.n.load(), m.cost_dsp.pct(0.5), m.cost_dsp.pct(0.9), m.cost_dsp.max_us.load(), m.cost_enc.n.load(),
                m.cost_enc.pct(0.5), m.cost_enc.pct(0.9), m.cost_enc.max_us.load(), m.cost_dec.n.load(), m.cost_dec.pct(0.5),
                m.cost_dec.pct(0.9), m.cost_dec.max_us.load());
  // [v3.1 VOICE8] the same decodes by the number of streams decoded in the frame (only counts that happened), then the cap
  std::string out = b;
  for (size_t k = 1; k < m.cost_dec_n.size(); ++k) {
    const CostStat& c = m.cost_dec_n[k];
    if (c.n.load() == 0) continue;
    char e[96];
    std::snprintf(e, sizeof e, "; dec%zu n=%u p50=%u p90=%u max=%u us", k, c.n.load(), c.pct(0.5), c.pct(0.9), c.max_us.load());
    out += e;
  }
  char d[128];
  std::snprintf(d, sizeof d, "; decode cap=%d most=%d skipped=%llu swaps=%llu", m.picker.cap(), m.dec_most.load(),
                (unsigned long long)m.dec_skipped.load(), (unsigned long long)m.dec_swaps.load());
  return out + d;
}

EngineStatus Engine::status() const {
  std::lock_guard<std::mutex> g(impl_->st_mu);
  return impl_->st;
}

void Engine::push_capture(const int16_t* s, size_t n) {
  const size_t k = cap_.push(s, n);
  if (k < n) impl_->capture_dropped.fetch_add(n - k, std::memory_order_relaxed);
  cap_total_ += n;   // [v3-voice2] the microphone's clock against the steady clock (EchoRef's drift estimate)
  impl_->ref.capture_stamp(cap_total_, now_us());
}

std::string Engine::debug_json() const {
  Impl& m = *impl_;
  const EngineStatus st = status();
  auto pct = [](std::vector<uint32_t> v, double q) -> long long {
    if (v.empty()) return -1;
    std::sort(v.begin(), v.end());
    return (long long)v[std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5))];
  };
  std::string lat = "{";
  {
    std::lock_guard<std::mutex> g(m.lat_mu);
    bool first = true;
    for (int s = 0; s < 8; ++s) {
      if (m.net_lat[size_t(s)].empty()) continue;
      char b[160];
      std::snprintf(b, sizeof b, "%s\"%d\":{\"n\":%zu,\"p50_us\":%lld,\"p95_us\":%lld}", first ? "" : ",", s, m.net_lat[size_t(s)].size(),
                    pct(m.net_lat[size_t(s)], 0.5), pct(m.net_lat[size_t(s)], 0.95));
      lat += b;
      first = false;
    }
  }
  lat += "}";
  char b[1024];
  std::snprintf(b, sizeof b,
                "{\"state\":\"%s\",\"members\":%u,\"speaking\":%u,\"talking\":%s,\"capture_wanted\":%s,\"mic_level\":%.3f,"
                "\"rtt_ms\":%d,\"reject\":%u,\"test_source\":%s,\"frames_sent\":%llu,\"frames_recv\":%llu,\"frames_played\":%llu,"
                "\"concealed\":%llu,\"late_drops\":%llu,\"overflow_drops\":%llu,\"bytes_sent\":%llu,\"bytes_recv\":%llu,\"hellos\":%llu,"
                "\"ring_empty\":%llu,\"capture_frames\":%llu,\"capture_dropped\":%llu,\"produced\":%llu,\"want_fill\":%u,\"opus\":\"%s\",",
                to_string(st.state), st.members, st.speaking, st.talking ? "true" : "false", st.capture_wanted ? "true" : "false",
                st.mic_level, st.rtt_ms, st.reject_reason, uses_test_source() ? "true" : "false",
                (unsigned long long)m.frames_sent.load(), (unsigned long long)m.frames_recv.load(), (unsigned long long)m.frames_played.load(),
                (unsigned long long)m.concealed.load(), (unsigned long long)m.late_drops.load(), (unsigned long long)m.overflow_drops.load(),
                (unsigned long long)m.bytes_sent.load(), (unsigned long long)m.bytes_recv.load(), (unsigned long long)m.hellos.load(),
                (unsigned long long)m.out_underruns.load(), (unsigned long long)m.capture_frames.load(),
                (unsigned long long)m.capture_dropped.load(), (unsigned long long)m.produced.load(), m.clk_lead.load(), opus_version());
  // [v3/voice-fix] the playout clock (voice/playout.h): want_fill above is now its lead (the device's pull + 5 ms, what the
  // worst pull should find); slips = PLC ticks that waited for a late frame (none given up), shrinks = frames skipped to
  // take that delay back
  char c[448];
  std::snprintf(c, sizeof c,
                "\"slips\":%llu,\"shrinks\":%llu,\"clock\":{\"starts\":%llu,\"holds\":%llu,\"repads\":%llu,\"resyncs\":%llu,"
                "\"period_us\":%.3f,\"margin_us\":%d,\"last_repad_ms\":%d,\"marks_dropped\":%llu,\"ticks\":%llu,"
                "\"late_2ms\":%llu,\"late_5ms\":%llu,\"late_10ms\":%llu},",
                (unsigned long long)m.slips.load(), (unsigned long long)m.shrinks.load(), (unsigned long long)m.clk_starts.load(),
                (unsigned long long)m.clk_holds.load(), (unsigned long long)m.clk_repads.load(),
                (unsigned long long)m.clk_resyncs.load(), m.clk_period_ns.load() / 1000.0, m.clk_margin_us.load(),
                m.clk_repad_ms.load(), (unsigned long long)meter_.marks_dropped(), (unsigned long long)m.clk_ticks.load(),
                (unsigned long long)m.clk_late2.load(), (unsigned long long)m.clk_late5.load(), (unsigned long long)m.clk_late10.load());
  // [v3-voice2] the capture chain and the echo reference
  char d[640];
  std::snprintf(d, sizeof d,
                "\"dsp\":{\"erle_db\":%.1f,\"agc_gain_db\":%d,\"gate_db\":%.1f,\"ref_live\":%llu,\"ref_dead\":%llu,\"ref_taps\":%llu,"
                "\"ref_busy\":%llu,\"ref_overflow\":%llu,\"ref_restarts\":%llu,\"ref_starts\":%llu,\"ref_drops\":%llu,"
                "\"ref_backs\":%llu,\"ref_stalls\":%llu,\"ref_level\":%zu,\"ref_drift_ppm\":%.1f},",
                m.erle_db10.load() / 10.0, m.agc_gain_db.load(), m.gate_db, (unsigned long long)m.ref_live_frames.load(),
                (unsigned long long)m.ref_dead_frames.load(), (unsigned long long)m.ref.taps.load(),
                (unsigned long long)m.ref.tap_busy.load(), (unsigned long long)m.ref.overflow.load(),
                (unsigned long long)m.ref.restarts.load(), (unsigned long long)m.ref.n_starts.load(),
                (unsigned long long)m.ref.n_drops.load(), (unsigned long long)m.ref.n_backs.load(),
                (unsigned long long)m.ref.n_stalls.load(), m.ref.level(), (m.ref.ratio() - 1.0) * 1e6);
  // [v3-switch-voice] the net thread's per-frame costs
  const std::string cost = "\"cost\":{\"dsp\":" + m.cost_dsp.json() + ",\"enc\":" + m.cost_enc.json() + ",\"dec\":" + m.cost_dec.json() + "},";
  // [v3.1 VOICE8] the decode cap, the decodes by the number of streams decoded per frame, the frames played per seat
  std::string decode = "\"decode\":{\"cap\":" + std::to_string(m.picker.cap()) + ",\"most\":" + std::to_string(m.dec_most.load()) +
                       ",\"skipped\":" + std::to_string(m.dec_skipped.load()) + ",\"swaps\":" + std::to_string(m.dec_swaps.load()) +
                       ",\"resets\":" + std::to_string(m.dec_resets.load()) +
                       // [3.6 J-SESLI] pre-roll rewinds (and the ticks they brought back), fade-outs at a lost place, catch-up
                       // skips, ticks held because the device stopped pulling
                       ",\"rewinds\":" + std::to_string(m.dec_rewinds.load()) + ",\"rewound\":" + std::to_string(m.dec_rewound.load()) +
                       ",\"fade_outs\":" + std::to_string(m.dec_fade_outs.load()) + ",\"catchups\":" + std::to_string(m.catchups.load()) +
                       ",\"stalls\":" + std::to_string(m.clk_stalls.load()) + ",\"by_n\":{";
  bool first_n = true;
  for (size_t k = 1; k < m.cost_dec_n.size(); ++k) {
    if (m.cost_dec_n[k].n.load() == 0) continue;
    decode += std::string(first_n ? "" : ",") + "\"" + std::to_string(k) + "\":" + m.cost_dec_n[k].json();
    first_n = false;
  }
  decode += "},\"played_by_slot\":[";
  for (size_t k = 0; k < m.played_by_slot.size(); ++k) decode += (k ? "," : "") + std::to_string(m.played_by_slot[k].load());
  decode += "]},";
  // [v3-voice2] the heartbeat gate: frames it dropped, the age of the last drawn frame and of the last one with the mark
  // (ms; -1 never)
  const uint64_t tn = now_us();
  auto age_ms = [tn](uint64_t hb) -> long long { return hb == 0 ? -1 : (hb >= tn ? 0 : (long long)((tn - hb) / 1000)); };
  char g[160];
  std::snprintf(g, sizeof g, "\"gate_dropped\":%llu,\"ui_frame_age_ms\":%lld,\"ui_mark_age_ms\":%lld,",
                (unsigned long long)m.gate_dropped.load(), age_ms(ui_hb_.frame_us()), age_ms(ui_hb_.mark_us()));
  return std::string(b) + c + d + cost + decode + g + "\"net_latency\":" + lat + ",\"bursts\":" + m.bursts.json() + ",\"onsets\":" + m.onsets.json() + "}";
}

// ───────────────────────────────────────────── audio thread ─────────────────────────────────────────────

bool Engine::mix_into(int16_t* stereo, uint32_t frames, int rate, bool write) {
  if (flush_out_.exchange(false)) {
    out_read_ += out_.drain();
    prev_ = cur_ = tail_ = 0;
    phase_ = 1.0;
  }
  if (frames == 0 || rate <= 0) return false;
  mix_pulls_.fetch_add(1, std::memory_order_relaxed);   // [3.5 AND-SES-2]
  const double step = double(kRate) / double(rate);
  const uint64_t t0 = now_us();
  const size_t have = out_.size();
  // [v3/voice-fix] report the pull to the net thread's playout clock (voice/playout.h): what this pull takes from the
  // ring, what is queued, when. No playout decision is made here (ruling 89).
  meter_.on_pull(t0, out_read_, pull_need(phase_, frames, rate), have, out_live_);
  if (have == 0 && out_live_) impl_->out_underruns.fetch_add(1, std::memory_order_relaxed);   // the ring ran dry
  if (have == 0 && prev_ == 0 && cur_ == 0 && tail_ == 0) {
    out_live_ = false;
    quiet_ += frames;
    return false;
  }
  out_live_ = have > 0;
  const uint32_t quiet_need = uint32_t(rate / 4);   // 250 ms
  bool onset_done = false;
  uint64_t audible = 0;   // [3.5 AND-SES-2] output frames that got a non-zero voice sample
  for (uint32_t i = 0; i < frames; ++i) {
    while (phase_ >= 1.0) {
      prev_ = cur_;
      float v = 0;
      if (out_.pop(&v, 1) == 0) {
        // [3.6 J-SESLI] (VF-1, VF-3) the ring ran dry: decay from the last sample (~1 ms) instead of a step to 0 (a click)
        tail_ *= 0.98f;
        if (std::fabs(tail_) < 1e-5f) tail_ = 0;
        v = tail_;
      } else {
        ++out_read_;
        tail_ = v;
      }
      cur_ = v;
      phase_ -= 1.0;
    }
    const float y = prev_ + (cur_ - prev_) * float(phase_);
    phase_ += step;
    if (std::fabs(y) > 0.02f) {
      if (quiet_ >= quiet_need && !onset_done) {
        impl_->onsets.add(t0 + uint64_t(double(i) * 1e6 / double(rate)));
        onset_done = true;
      }
      quiet_ = 0;
    } else {
      ++quiet_;
    }
    if (write) {
      const int v = int(std::lround(y * 32767.0f));
      if (v != 0) ++audible;
      for (int c = 0; c < 2; ++c) {
        const int s = int(stereo[2 * i + uint32_t(c)]) + v;
        stereo[2 * i + uint32_t(c)] = int16_t(std::clamp(s, -32768, 32767));
      }
    }
  }
  if (audible) mix_audible_.fetch_add(audible, std::memory_order_relaxed);
  if (!write) mix_nowrite_.fetch_add(1, std::memory_order_relaxed);
  return true;
}

void Engine::tap_reference(const int16_t* stereo, uint32_t frames, int rate, int source) {
  if (!ref_wanted_.load(std::memory_order_relaxed)) return;
  impl_->ref.tap(stereo, frames, rate, source, now_us());
}

// ───────────────────────────────────────────── test source ─────────────────────────────────────────────

void Engine::source_loop() {
  std::string spec = opt_.test_source;
  std::vector<std::string> f;
  for (size_t p = 0; p <= spec.size();) {
    const size_t q = spec.find(':', p);
    if (spec.compare(p, 4, "wav:") == 0 && f.empty()) {   // a path may hold ':'
      f.push_back("wav");
      f.push_back(spec.substr(p + 4));
      break;
    }
    f.push_back(spec.substr(p, q == std::string::npos ? std::string::npos : q - p));
    if (q == std::string::npos) break;
    p = q + 1;
  }
  const std::string kind = f.empty() ? "silence" : f[0];
  auto num = [&](size_t i, double d) { return i < f.size() && !f[i].empty() ? std::atof(f[i].c_str()) : d; };
  const double hz = num(1, kind == "tone" ? 440.0 : 880.0);
  const uint64_t on = uint64_t(num(2, 200)) * kRate / 1000, period = std::max<uint64_t>(uint64_t(num(3, 1000)) * kRate / 1000, 1);
  std::vector<int16_t> wav;
  if (kind == "wav") test_ok_ = load_wav(f.size() > 1 ? f[1] : "", &wav);
  else test_ok_ = kind == "bursts" || kind == "tone" || kind == "noise" || kind == "silence";
  std::mt19937 rng(12345);
  std::normal_distribution<float> gauss(0.0f, 3000.0f);
  uint64_t sample = 0;
  auto next = std::chrono::steady_clock::now();
  std::array<int16_t, kFrameSamples> buf{};
  while (!stop_.load()) {
    next += std::chrono::milliseconds(kFrameMs);
    std::this_thread::sleep_until(next);
    bool burst_starts = false;
    for (int i = 0; i < kFrameSamples; ++i, ++sample) {
      double v = 0;
      if (kind == "bursts") {
        const uint64_t ph = sample % period;
        if (ph == 0) burst_starts = true;
        if (ph < on) v = 0.4 * std::sin(2.0 * kPi * hz * double(ph) / kRate);
      } else if (kind == "tone") {
        v = 0.3 * std::sin(2.0 * kPi * hz * double(sample) / kRate);
      } else if (kind == "noise") {
        v = double(gauss(rng)) / 32768.0;
      } else if (kind == "wav" && !wav.empty()) {
        v = double(wav[size_t(sample % wav.size())]) / 32768.0;
      }
      buf[size_t(i)] = int16_t(std::lround(std::clamp(v, -1.0, 1.0) * 32767.0));
    }
    // a microphone buffer delivered now holds the last 20 ms: the burst's first sample was spoken 20 ms ago
    const uint64_t t = now_us();
    if (burst_starts) impl_->bursts.add(t - uint64_t(kFrameMs) * 1000);
    push_capture(buf.data(), buf.size());
  }
}

// ───────────────────────────────────────────── net thread ─────────────────────────────────────────────

void Engine::net_loop() {
  Impl& m = *impl_;
  std::vector<int16_t> frame(kFrameSamples);
  std::vector<uint8_t> pkt(kMaxOpus);
  std::array<float, kFrameSamples> mix{};   // [3.6 J-SESLI] the decode buffers are in MixStep
  char rbuf[2048];
  uint64_t rx_log_us = now_us();   // [3.5 AND-SES-2] the receive line's last time (the first one 10 s after the start)
  const char* rx_knob = std::getenv("BLT2_VOICE_RX_LOG");
  const bool rx_env = rx_knob != nullptr && rx_knob[0] == '1';

  auto send = [&](uint8_t k, const std::vector<uint8_t>& body) {
    if (m.sock == net::kBadSock || !m.keys || m.tx_seq == 0xFFFFFFFFu) return;   // SEC-3: never wrap (a repeated nonce)
    m.tx_seq = m.tx_seq + 1;
    const std::vector<uint8_t> d = seal(k, m.session_id, m.tx_seq, body, m.keys->c2s);
    net::IoErr e;
    if (net::udp_send(m.sock, m.server, std::string(d.begin(), d.end()), &e)) m.bytes_sent.fetch_add(d.size());
  };
  auto reset_audio = [&]() {
    for (auto& j : m.jb) j = JitterBuffer();
    m.mixer.reset();        // [3.6 J-SESLI]
    m.ramp_next = false;
    m.clock.stop();   // [v3/voice-fix] the next spurt starts the clock again (with the ring flushed)
    m.heard_us.fill(0);
    m.tx = false;
    flush_out_.store(true);
  };
  auto close_link = [&](bool bye_first) {
    if (bye_first && m.state == LinkState::Live) send(kind::Bye, code_body(bye::Quit));
    if (m.sock != net::kBadSock) net::close_sock(m.sock);
    m.sock = net::kBadSock;
    m.keys.reset();
    m.state = LinkState::Off;
    m.members = 0;
    m.rtt_ms = -1;
    reset_audio();
  };
  auto new_session = [&](uint64_t now) {
    m.session_id = m.rng() | 1;
    m.keys = derive_keys(m.link->token, m.link->room_id, uint8_t(m.link->slot), m.session_id);
    m.tx_seq = 0;
    m.rx = ReplayWindow();
    m.state = LinkState::Connecting;
    m.hello_tries = 0;
    m.first_hello_us = now;
    m.next_hello_us = now;
    m.last_rx_us = now;
  };
  auto open_link = [&](uint64_t now) -> bool {
    m.first_hello_us = now;
    const std::string& s = m.link->server;
    const size_t colon = s.rfind(':');
    uint32_t ip = 0;
    std::string err;
    const std::string host = colon == std::string::npos ? s : s.substr(0, colon);
    const int port = colon == std::string::npos ? 0 : std::atoi(s.c_str() + colon + 1);
    if (port <= 0 || port > 65535 || !net::resolve_host_v4(host, ip, &err) || m.link->slot < 0 || m.link->slot > 7 ||
        m.link->room_id.empty() || m.link->room_id.size() > kMaxRoomId || m.link->token.empty()) {
      m.state = LinkState::Failed;
      return false;
    }
    m.server.ip = ip;
    m.server.port = uint16_t(port);
    net::IoErr e;
    m.sock = net::udp_socket(false, &e);
    if (m.sock == net::kBadSock) {
      m.state = LinkState::Failed;
      return false;
    }
    new_session(now);
    return true;
  };

  while (!stop_.load()) {
    const uint64_t now = now_us();
    // ---- desired state from the main thread
    std::optional<RoomLink> want_link;
    EngineConfig want_cfg;
    {
      std::lock_guard<std::mutex> g(m.mu);
      want_link = m.want_link;
      want_cfg = m.want_cfg;
    }
    if (!want_cfg.enabled) want_link.reset();
    if (want_link != m.link) {
      close_link(true);
      m.link = want_link;
      m.reject_reason = 0;
      if (m.link) open_link(now);
    }
    if (!(want_cfg == m.cfg)) {
      if (want_cfg.bitrate != m.cfg.bitrate) m.enc.reset();
      // [3.6 J-SESLI] (VF-R3) a seat muted mid-spurt stops now: its buffer goes, so no PLC tail (it waited up to 8 slips)
      const uint8_t newly_muted = uint8_t(want_cfg.muted & ~m.cfg.muted);
      for (int s = 0; s < 8; ++s) {
        if (newly_muted & (1u << s)) m.jb[size_t(s)] = JitterBuffer();
      }
      m.cfg = want_cfg;
    }
    // test only (BLT2_VOICE_LOOPBACK=1): outside a room the engine plays its own frames as seat 7 (no network), so the
    // whole capture -> encode -> jitter buffer -> decode -> mix path runs into the game's audio callback in single player
    const bool loop = opt_.loopback && !m.link;
    if (m.link && m.sock == net::kBadSock) {   // the server address did not resolve / no socket: retry every 5 s, never spin
      cap_.drain();
      ref_wanted_.store(false, std::memory_order_relaxed);   // [v3-voice2]
      m.ref.idle();
      {
        std::lock_guard<std::mutex> g(m.st_mu);
        m.st = EngineStatus{};
        m.st.state = m.state;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      if (now - m.first_hello_us > 5'000'000) {
        m.first_hello_us = now;
        open_link(now);
      }
      continue;
    }
    if (!m.link && !loop) {
      cap_.drain();
      ref_wanted_.store(false, std::memory_order_relaxed);   // [v3-voice2]
      m.ref.idle();
      {
        std::lock_guard<std::mutex> g(m.st_mu);
        m.st = EngineStatus{};
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
      continue;
    }
    if (loop) std::this_thread::sleep_for(std::chrono::milliseconds(2));

    // ---- receive (waits up to 2 ms, the capture cadence; [v3/voice-fix] and no longer than the playout clock's next tick)
    bool audio_active = m.tx;
    for (const auto& j : m.jb) audio_active = audio_active || j.active();
    int wait_ms = (audio_active || cap_.size() > 0) ? 2 : 10;
    if (m.clock.running()) wait_ms = std::min(wait_ms, m.clock.wait_ms(now_us()));
    while (m.sock != net::kBadSock) {
      net::V4 from;
      net::IoErr e;
      const int n = net::udp_recv(m.sock, rbuf, sizeof rbuf, &from, wait_ms, &e);
      wait_ms = 0;
      if (n < 0) break;
      m.rx_dgrams.fetch_add(1, std::memory_order_relaxed);   // [3.5 AND-SES-2] every drop below by its reason
      uint8_t* d = reinterpret_cast<uint8_t*>(rbuf);
      const auto h = parse_header(d, size_t(n));
      // SEC-3 (B2V/2): opened in place; the body below is plaintext
      if (!h) {
        m.rx_bad.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (h->session_id != m.session_id || !m.keys) {
        m.rx_old_session.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (!m.rx.check(h->seq)) {
        m.rx_replay.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      if (!open(d, size_t(n), m.keys->s2c)) {
        m.rx_auth.fetch_add(1, std::memory_order_relaxed);
        continue;
      }
      m.rx.commit(h->seq);
      m.bytes_recv.fetch_add(size_t(n));
      const uint64_t t = now_us();
      m.last_rx_us = t;
      const uint8_t* b = d + kHdrLen;
      const size_t bl = size_t(n) - kHdrLen - kTagLen;
      switch (h->kind) {
        case kind::Welcome:
          if (auto w = Welcome::decode(b, bl)) {
            if (m.state != LinkState::Live) m.last_ping_us = t;
            m.state = LinkState::Live;
            m.members = w->members;
          }
          break;
        case kind::Reject:
          if (auto c = decode_code(b, bl)) {
            m.state = LinkState::Rejected;
            m.reject_reason = *c;
            m.retry_at_us = t + kRetryUs;
          }
          break;
        case kind::Pong:
          if (auto p = decode_pong(b, bl)) {
            m.members = p->members;
            if (p->nonce == m.ping_nonce && m.ping_sent_us) m.rtt_ms = int((t - m.ping_sent_us + 500) / 1000);
          }
          break;
        case kind::Bye:
          if (auto c = decode_code(b, bl)) {
            // removed from the room / replaced: stay off until the link changes (a timeout BYE: try again)
            m.state = *c == bye::Timeout ? LinkState::Connecting : LinkState::Rejected;
            m.reject_reason = *c == bye::Timeout ? 0 : uint8_t(10 + *c);
            if (*c == bye::Timeout) new_session(t);
            else m.retry_at_us = UINT64_MAX;
            reset_audio();
          }
          break;
        case kind::FrameFwd:
          if (auto fw = decode_fwd(b, bl)) {
            const uint8_t from_slot = fw->first;
            const Frame& f = fw->second;
            if (int(from_slot) == m.link->slot) {
              m.fwd_own.fetch_add(1, std::memory_order_relaxed);   // [3.5 AND-SES-2]
              break;
            }
            m.frames_recv.fetch_add(1);
            if (f.opus.empty()) {   // END
              m.fwd_end.fetch_add(1, std::memory_order_relaxed);   // [3.5 AND-SES-2]
              m.jb[from_slot].push(t, f.frame_seq, f.flags, 0, nullptr, 0);
              m.heard_us[from_slot] = 0;
              break;
            }
            m.heard_us[from_slot] = t;
            {
              std::lock_guard<std::mutex> g(m.lat_mu);
              auto& v = m.net_lat[from_slot];
              if (v.size() < 20000) v.push_back(uint32_t(t) - f.t_send_us);
            }
            if (m.cfg.muted & (1u << from_slot)) {   // muted: never buffered, never decoded
              m.fwd_muted.fetch_add(1, std::memory_order_relaxed);   // [3.5 AND-SES-2]
              break;
            }
            m.jb[from_slot].push(t, f.frame_seq, f.flags, f.level, f.opus.data(), f.opus.size());
          }
          break;
        default: break;
      }
    }
    const uint64_t t = now_us();

    // ---- playout ([v3/voice-fix] AIR30-V1, ruling 89; voice/playout.h): the engine's own 20 ms clock pops every jitter
    // buffer once per tick and queues one mixed frame; the device's pulls only report what they found (DeviceMeter).
    // Right after the receive, before the capture chain, so a tick is not held up by the encoder.
    {
      const float gain = percent_gain(m.cfg.volume);   // [v3-voice2] 0..200 %
      uint32_t pad = m.clock.update(t, out_.size(), meter_.take());
      if (!m.clock.running()) {
        bool ready = false;
        for (const auto& j : m.jb) ready = ready || j.ready(t);
        if (ready) pad = m.clock.start(t, out_.size());
      }
      if (pad > 0) {   // silence first: the lead the device's worst pull needs
        static const std::array<float, kFrameSamples> zeros{};
        for (uint32_t left = pad; left > 0;) {
          const uint32_t k = std::min<uint32_t>(left, uint32_t(zeros.size()));
          m.out_written += out_.push(zeros.data(), k);
          left -= k;
        }
        m.ramp_next = true;   // [3.6 J-SESLI] the voice after this silence starts with a 2.5 ms ramp, not a step
      }
      for (int guard = 0; guard < 8 && m.clock.due(t); ++guard) {
        if (m.clock.tick(t, out_.size()) == PlayoutClock::Tick::Hold) {
          // [3.6 J-SESLI] (VF-R1) the device stopped pulling: this tick's frame waits in the buffers; they take that delay
          // back at their next quiet frames once it pulls again
          if (m.clock.stalled()) {
            for (auto& j : m.jb) j.add_catchup(1);
          }
          continue;
        }
        mix.fill(0.0f);
        const uint64_t c0 = now_us();   // [v3-switch-voice] every decode of this playout frame
        // [v3.1 VOICE8] pop every buffer first (each keeps its own time), then decode at most the picker's cap of them
        // (voice/stream_pick.h); [3.6 J-SESLI] voice/mix_step.h: a skipped stream keeps its frames for a rewind when it
        // gets a place, fades in and out at a place change, a shrink's skip blends
        auto get_dec = [&](int s) -> Decoder* {
          auto& dc = m.dec[size_t(s)];
          if (!dc) dc = Decoder::create();
          return dc.get();
        };
        const MixTickResult mr = m.mixer.run(t, m.jb, m.picker, get_dec, gain, mix.data());
        const bool any = mr.any;
        const int mix_count = mr.mixed;
        if (mr.played) m.frames_played.fetch_add(mr.played);
        if (mr.slips) m.slips.fetch_add(mr.slips);
        if (mr.concealed) m.concealed.fetch_add(mr.concealed);
        if (mr.dec_fail) m.dec_fail.fetch_add(mr.dec_fail, std::memory_order_relaxed);   // [3.5 AND-SES-2]
        if (mr.resets) m.dec_resets.fetch_add(mr.resets, std::memory_order_relaxed);
        if (mr.rewinds) m.dec_rewinds.fetch_add(mr.rewinds, std::memory_order_relaxed);
        if (mr.rewound) m.dec_rewound.fetch_add(mr.rewound, std::memory_order_relaxed);
        if (mr.fade_outs) m.dec_fade_outs.fetch_add(mr.fade_outs, std::memory_order_relaxed);
        for (int s = 0; s < 8; ++s) {
          if (mr.played_slot[size_t(s)]) m.played_by_slot[size_t(s)].fetch_add(1, std::memory_order_relaxed);
        }
        m.dec_skipped.store(m.picker.skipped, std::memory_order_relaxed);
        m.dec_swaps.store(m.picker.swaps, std::memory_order_relaxed);
        m.dec_most.store(m.picker.most, std::memory_order_relaxed);
        if (!any) {   // every buffer is idle or still buffering: the clock stops, the ring drains
          m.clock.stop();
          break;
        }
        const uint64_t dec_us = now_us() - c0;
        m.cost_dec.add(dec_us);   // [v3-switch-voice]
        m.cost_dec_n[size_t(std::min(mix_count, int(m.cost_dec_n.size()) - 1))].add(dec_us);   // [v3.1 VOICE8]
        if (gain > 1.0f || mix_count > 1) m.play_lim.process(mix.data(), mix.size());   // [v3-voice2] above 100 % / several talkers
        else m.play_lim.reset();
        if (m.ramp_next) {   // [3.6 J-SESLI] after a pad of silence (a spurt's start, a gap): ramp in over 2.5 ms
          for (int i = 0; i < MixStep::kXfade; ++i) mix[size_t(i)] *= (float(i) + 0.5f) / float(MixStep::kXfade);
          m.ramp_next = false;
        }
        for (float& v : mix) v = v > 1.0f ? 1.0f : (v < -1.0f ? -1.0f : v);
        meter_.queued(m.out_written, t);   // where this tick's frame starts (its slack is measured at the pull)
        m.out_written += out_.push(mix.data(), mix.size());
        m.produced.fetch_add(1);
      }
      uint64_t late = 0, over = 0, shrink = 0, catchup = 0;
      for (const auto& j : m.jb) {
        late += j.late_drops;
        over += j.overflow_drops;
        shrink += j.shrinks;
        catchup += j.catchups;   // [3.6 J-SESLI]
      }
      m.catchups.store(catchup, std::memory_order_relaxed);
      m.clk_stalls.store(m.clock.stalls, std::memory_order_relaxed);
      m.late_drops.store(late);
      m.overflow_drops.store(over);
      m.shrinks.store(shrink);
      m.clk_starts.store(m.clock.starts, std::memory_order_relaxed);
      m.clk_holds.store(m.clock.holds, std::memory_order_relaxed);
      m.clk_repads.store(m.clock.repads, std::memory_order_relaxed);
      m.clk_resyncs.store(m.clock.resyncs, std::memory_order_relaxed);
      m.clk_lead.store(m.clock.lead(), std::memory_order_relaxed);
      m.clk_period_ns.store(uint32_t(m.clock.period_us() * 1000.0), std::memory_order_relaxed);
      m.clk_margin_us.store(int32_t(m.clock.margin_us()), std::memory_order_relaxed);
      m.clk_ticks.store(m.clock.ticks, std::memory_order_relaxed);
      m.clk_late2.store(m.clock.late2, std::memory_order_relaxed);
      m.clk_late5.store(m.clock.late5, std::memory_order_relaxed);
      m.clk_late10.store(m.clock.late10, std::memory_order_relaxed);
      m.clk_repad_ms.store(int32_t(std::min<int64_t>(m.clock.last_repad_ms, 1 << 30)), std::memory_order_relaxed);
    }

    // ---- session upkeep
    if (m.state == LinkState::Connecting && m.hello_tries < kHelloTries && t >= m.next_hello_us) {
      Hello hello;
      hello.room_id = m.link->room_id;
      hello.slot = uint8_t(m.link->slot);
      hello.client_time_ms = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::system_clock::now().time_since_epoch()).count());
      send(kind::Hello, hello.encode());
      m.hellos.fetch_add(1);
      ++m.hello_tries;
      if (m.hello_tries < kHelloTries) m.next_hello_us = t + kHelloDelaysMs[m.hello_tries] * 1000;
    }
    if (m.state == LinkState::Connecting && m.hello_tries >= kHelloTries && t - m.first_hello_us > kGiveUpUs) {
      m.state = LinkState::NoVoiceServer;   // stays quiet until the room link changes (zero traffic)
    }
    if (m.state == LinkState::Rejected && m.retry_at_us != UINT64_MAX && t >= m.retry_at_us) new_session(t);
    if (m.state == LinkState::Live) {
      if (t - m.last_ping_us >= kPingUs) {
        m.ping_nonce = uint32_t(m.rng());
        m.ping_sent_us = t;
        m.last_ping_us = t;
        send(kind::Ping, ping_body(m.ping_nonce, m.tx));
      }
      if (t - m.last_rx_us > kSilentUs) {   // the server forgot us (restart, long sleep): a new session
        new_session(t);
        reset_audio();
      }
    }

    // ---- capture -> frames
    const bool ptt = ptt_.load(std::memory_order_relaxed);
    if (ptt) m.last_ptt_us = t;
    if (m.ptt_was && !ptt) m.ptt_up_us = t;
    m.ptt_was = ptt;
    if (!ptt && ptt_cancel_.exchange(false, std::memory_order_relaxed)) m.ptt_up_us = 0;   // [v3-voice2] no tail
    // [v3-voice2] the capture chain (voice/dsp.h): created on the first frame that needs it, reconfigured cheaply
    DspConfig dc;
    dc.aec = m.cfg.aec;
    dc.ns = m.cfg.ns;
    dc.agc = m.cfg.agc;
    dc.mic_gain = m.cfg.mic_gain;
    const bool need_dsp = dc.aec || dc.ns || dc.agc || dc.mic_gain != 100;
    while (cap_.size() >= size_t(kFrameSamples)) {
      cap_.pop(frame.data(), frame.size());
      m.capture_frames.fetch_add(1);
      ++m.frame_seq;
      m.last_cap_frame_us = t;
      double db, sent_db;
      bool speech;   // the "Hep açık" gate for this frame
      if (need_dsp) {
        if (!m.dsp) m.dsp = std::make_unique<CaptureDsp>();
        m.dsp->configure(dc);
        std::array<int16_t, kFrameSamples> refbuf{};
        bool live = false;
        if (dc.aec) {
          live = m.ref.take(refbuf.data(), refbuf.size(), now_us());
          if (m.ref.source_changed()) m.dsp->reset_echo();
        } else {
          m.ref.idle();
        }
        (live ? m.ref_live_frames : m.ref_dead_frames).fetch_add(1, std::memory_order_relaxed);
        const uint64_t c0 = now_us();
        const CaptureDsp::Out o = m.dsp->process(frame.data(), frame.size(), live ? refbuf.data() : nullptr);
        m.cost_dsp.add(now_us() - c0);   // [v3-switch-voice]
        db = o.gate_db;
        sent_db = o.level_db;
        speech = o.speech;
        m.erle_db10.store(int(std::lround(m.dsp->erle_db() * 10.0)), std::memory_order_relaxed);
        if ((m.frame_seq & 15u) == 0) m.agc_gain_db.store(m.dsp->agc_gain_db(), std::memory_order_relaxed);
      } else {
        m.ref.idle();
        db = sent_db = rms_dbfs(frame.data(), frame.size());
        speech = db > kVadGateDb;   // the v3-voice gate, unchanged
      }
      m.gate_db = db;
      m.level = float(std::clamp((sent_db + 60.0) / 60.0, 0.0, 1.0));
      bool want_tx;
      if (m.cfg.always_on) {
        if (speech) m.vad_until_us = t + kVadHoldUs;
        want_tx = t < m.vad_until_us;
      } else {
        want_tx = ptt || (m.ptt_up_us && t - m.ptt_up_us < kPttTailUs);
      }
      want_tx = want_tx && (m.state == LinkState::Live || loop);
      // [v3-voice2] the heartbeat gate (voice/ui_heartbeat.h): only while the UI drew, within the window, a frame that
      // showed this device's mark ("Hep açık": "Mikrofon açık"; push-to-talk: any frame). Else the frame is dropped
      // (a talk spurt in progress ends with its END below); the capture chain above ran as usual.
      if (want_tx && !ui_hb_.open(m.cfg.always_on, now_us())) {
        want_tx = false;
        m.gate_dropped.fetch_add(1, std::memory_order_relaxed);
      }
      if (want_tx) {
        if (!m.enc) m.enc = Encoder::create(m.cfg.bitrate, std::clamp(opt_.complexity, 0, 10));
        if (!m.enc) continue;
        const bool start = !m.tx;
        if (start) m.enc->reset();
        const uint64_t c0 = now_us();
        const int len = m.enc->encode(frame.data(), pkt.data(), int(pkt.size()));
        m.cost_enc.add(now_us() - c0);   // [v3-switch-voice]
        if (len <= 0) continue;
        Frame f;
        f.frame_seq = m.frame_seq;
        f.flags = start ? frame_flag::Start : 0;
        f.level = uint8_t(std::lround(m.level * 255.0f));
        f.t_send_us = uint32_t(now_us());
        f.opus.assign(pkt.begin(), pkt.begin() + len);
        if (loop) {
          m.jb[7].push(now_us(), f.frame_seq, f.flags, f.level, f.opus.data(), f.opus.size());
          m.heard_us[7] = now_us();
        } else {
          send(kind::Frame, f.encode());
        }
        m.frames_sent.fetch_add(1);
        m.tx = true;
      } else if (m.tx) {
        Frame f;
        f.frame_seq = m.frame_seq;
        f.flags = frame_flag::End;
        f.t_send_us = uint32_t(now_us());
        if (loop) m.jb[7].push(now_us(), f.frame_seq, f.flags, 0, nullptr, 0);
        else send(kind::Frame, f.encode());
        m.tx = false;
      }
    }

    if (t - m.last_cap_frame_us > kCaptureGapUs) m.ref.idle();   // [v3-voice2] the microphone is closed: nothing to pair

    // ---- status for the main thread
    EngineStatus st;
    st.state = m.state;
    st.members = m.members;
    // [3.6 J-SESLI] (VOICE8-3) a talker the decode cap leaves out is not marked: the mark shows who is heard (a muted
    // seat is never buffered, so it keeps its mark)
    uint8_t unheard = m.mixer.unheard();
    for (int s = 0; s < 8; ++s) {
      if (!m.jb[size_t(s)].active()) unheard = uint8_t(unheard & ~(1u << s));
    }
    for (int s = 0; s < 8; ++s) {
      if (m.heard_us[size_t(s)] && t - m.heard_us[size_t(s)] < kSpeakingUs && !(unheard & (1u << s))) st.speaking |= uint8_t(1u << s);
    }
    st.talking = m.tx;
    st.capture_wanted = (m.state == LinkState::Live || m.state == LinkState::Connecting) &&
                        (m.cfg.always_on || ptt || (m.last_ptt_us && t - m.last_ptt_us < kCaptureIdleUs));
    st.mic_level = st.capture_wanted ? m.level : 0.0f;
    ref_wanted_.store(m.cfg.aec && st.capture_wanted, std::memory_order_relaxed);   // [v3-voice2] the audio threads tap
    st.reject_reason = m.reject_reason;
    st.rtt_ms = m.rtt_ms;
    {
      std::lock_guard<std::mutex> g(m.st_mu);
      m.st = st;
    }
    // [3.5 AND-SES-2] the receive line every 10 s while a link exists (rx_line; the sink or BLT2_VOICE_RX_LOG=1)
    m.rx_slot.store(m.link ? m.link->slot : (loop ? 7 : -1), std::memory_order_relaxed);
    m.rx_volume.store(m.cfg.volume, std::memory_order_relaxed);
    m.rx_muted.store(m.cfg.muted, std::memory_order_relaxed);
    if (t - rx_log_us >= 10'000'000) {
      rx_log_us = t;
      if (const LogSink sink = g_log_sink.load()) sink(rx_line().c_str());
      else if (rx_env) std::fprintf(stderr, "%s\n", rx_line().c_str());
    }
  }
  close_link(true);
}

}  // namespace blt2::voice
