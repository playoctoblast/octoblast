// app20/lansrv/src/auto_l.h -- automatic L for the in-process LAN server (ruling 69 F4; docs/V3_LANSRV.md
// commit 3; the owner's decision: L chosen per room from the network, 2 on a good LAN, at most 9 = 150 ms).
//
// Port of the automatic-L parts of net/blt2-net/src/relay.rs at 77c6eb5, as pure code the relay core (commit 5)
// drives with its own session state:
//   * the M5 rule: each member's lobby history (t_us, seq, rtt_us per accepted datagram, earlier sessions'
//     segments first) -> one-way series (l_input) -> replay through the sequencer (compute_l_explained);
//     < 5 s of history: the p99.5 RTT rule + 1 frame; no samples: L_NO_HISTORY;
//   * the session rule (M8 close-out ruling 2): a time-weighted RTT histogram per (lobby room name, slot) over
//     the whole session, p99.5 with a margin while the history is short (SlotSessHist, session_l, SessHistStore);
//   * the policy (LPolicy, parse_l_policy) and the choice at every DS_OPEN (AutoL::choose): max(M5, session),
//     clamped to [min, max <= 9], one step more for a lobby room's first game when the rule asks for more than 2;
//     a background result (AutoLWorker, a low-priority thread) is used when it is fresh (<= 30 s) and was
//     computed for the same member list over full histories.
//   * v3.1 L9: while the session rule's history is short (its margin above 1: a lobby room's first game and its
//     rematches until 60 s of match data), a member's isolated RTT spike (its highest per-second RTT maximum at least
//     SPIKE_ISOLATED_US above every second outside its own and the two next to it, SecTop) is left out of both rules:
//     its samples above that outside maximum are left out of the session rule's p99.5 (SlotSessHist::spike_tail_ms)
//     and clipped to it in the M5 history (l_input with `spike`, spike_clip_us). AutoLConfig::l_spike_filter
//     (default on; blt2-lansrv --l-spike-filter off = the 3.0 rule).
// vectors/autol.txt (Rust results) is replayed by ctest lansrv_autol: series conversion, replay results, the
// recommendation, session quantiles and rules, the policy parser.
//
// The 2.2 relay hotfix bounds (R-1, R-1b, R-1c; relay.rs on v3/s2-net, docs/V3_S2.md §11, docs/V3_LANSRV.md §16)
// are here too, each a config field (AutoLConfig) with the relay.rs constant as default: the per-member fill
// budget (l_fill_max), the replay's row cap (l_replay_rows_max -> the RTT-quantile rule), one background job per
// room within a row budget (l_job_rows_max, AutoL::l_jobs_out), one DS_OPEN choice per room per interval
// (l_open_min_us, LRoomCache::l_open_last).
#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "dsseq.h"

namespace lansrv {

// ---- history -> one-way series (Relay::l_input)

struct HistEntry {
  uint64_t t_us;
  uint32_t seq;
  uint32_t rtt_us;
};
// R-1d: bytes of one history entry, as relay.rs HIST_ENTRY_BYTES = size_of::<(u64, u32, u32)>()
constexpr size_t HIST_ENTRY_BYTES = 16;
static_assert(sizeof(HistEntry) == HIST_ENTRY_BYTES, "HistEntry must be 16 bytes like Rust's (u64, u32, u32)");

// One history segment: relay.rs's VecDeque<(u64, u32, u32)> as a ring buffer with the same capacity steps, because
// R-1d's global history budget counts allocated capacity (RelayConfig::hist_bytes_max) and a refusal changes which
// entries the automatic L sees: a push into a full buffer grows it to max(2 x capacity, len + 1, 4) (Rust's
// amortized growth for 16-byte elements: 0, 4, 8, 16, ...), shrink_to_fit() makes the capacity the length, a
// moved-from segment is empty with capacity 0 (std::mem::take). The capacity is the real allocation.
class HistSeg {
 public:
  class const_iterator {
   public:
    const_iterator(const HistSeg* s, size_t i) : s_(s), i_(i) {}
    const HistEntry& operator*() const { return (*s_)[i_]; }
    const HistEntry* operator->() const { return &(*s_)[i_]; }
    const_iterator& operator++() {
      ++i_;
      return *this;
    }
    bool operator==(const const_iterator& o) const { return i_ == o.i_ && s_ == o.s_; }
    bool operator!=(const const_iterator& o) const { return !(*this == o); }

   private:
    const HistSeg* s_;
    size_t i_;
  };

  HistSeg() = default;
  HistSeg(const HistSeg& o);
  HistSeg(HistSeg&& o) noexcept;
  HistSeg& operator=(const HistSeg& o);
  HistSeg& operator=(HistSeg&& o) noexcept;
  ~HistSeg() = default;

  size_t size() const { return len_; }
  bool empty() const { return len_ == 0; }
  size_t capacity() const { return cap_; }
  const HistEntry& operator[](size_t i) const { return buf_[(head_ + i) % cap_]; }
  HistEntry& operator[](size_t i) { return buf_[(head_ + i) % cap_]; }
  const HistEntry& front() const { return (*this)[0]; }
  const HistEntry& back() const { return (*this)[len_ - 1]; }
  HistEntry& front() { return (*this)[0]; }
  HistEntry& back() { return (*this)[len_ - 1]; }
  const_iterator begin() const { return const_iterator(this, 0); }
  const_iterator end() const { return const_iterator(this, len_); }

  void push_back(const HistEntry& e);
  void pop_front();
  void shrink_to_fit();
  void clear() { head_ = len_ = 0; }  // keeps the capacity (VecDeque::clear)

 private:
  void realloc_to(size_t cap);
  std::unique_ptr<HistEntry[]> buf_;
  size_t cap_ = 0, head_ = 0, len_ = 0;
};

constexpr uint64_t HIST_US = 65000000;        // per-session history kept (>= the 60 s the rule uses)
constexpr size_t HIST_MAX = 16384;            // at most this many entries per session
constexpr uint64_t PARKED_RECENT_US = 15000000;  // a slot between sessions still counts this long
// R-1 (stage 2 review): at most this many lost-datagram rows per member in l_input (relay.rs L_FILL_MAX). A
// session-key holder can make every seq jump by up to 99,999; without a budget HIST_MAX such entries would ask
// for ~1.6 G rows (~38 GB). A real member sends at most ~4 datagrams per frame, so its 60 s window never loses
// more than HIST_MAX: real histories are unchanged. A gap that no longer fits the member's remaining budget is
// not filled (as a gap of 100,000 or more never was). Default of AutoLConfig::l_fill_max.
constexpr uint32_t L_FILL_MAX = static_cast<uint32_t>(HIST_MAX);
// R-1c: the automatic L replays at most this many history rows (all members); a larger input takes the
// RTT-quantile rule. An honest 8-player room has at most ~85 k rows; the largest input l_input can build is
// 8 x (5 x HIST_MAX + L_FILL_MAX) = 786,432. Default of AutoLConfig::l_replay_rows_max.
constexpr size_t L_REPLAY_ROWS_MAX = size_t(1) << 18;
// R-1c: background L jobs handed out and not yet answered hold at most this many input rows in all (a job that
// does not fit is skipped as if it had run without a result), one job per room at a time. Default of
// AutoLConfig::l_job_rows_max.
constexpr size_t L_JOB_ROWS_MAX = size_t(1) << 20;
// R-1b: one automatic choice per room per this interval at DS_OPEN; a DS_OPEN inside it reuses the room's previous
// choice (a real room opens DataSharing once per match). Default of AutoLConfig::l_open_min_us.
constexpr uint64_t L_OPEN_MIN_US = 10000000;
// EQ-1 (3.5, relay.rs L_OPEN_CHANGED_MIN_US): a DS_OPEN whose member list differs from the previous choice's reuses it
// only inside this shorter interval.
constexpr uint64_t L_OPEN_CHANGED_MIN_US = 2000000;

struct LMemberHist {
  uint8_t slot = 0;
  const std::vector<HistSeg>* prev = nullptr;  // earlier sessions' segments (oldest first), may be null
  const HistSeg* cur = nullptr;                // the live session's history, may be null
};

struct LInput {
  std::vector<std::vector<std::pair<double, std::optional<double>>>> series;
  std::vector<double> all_rtt;
  bool span_ok = true;
  // per member: (slot, history entries, entries used, span s)
  std::vector<std::tuple<uint8_t, size_t, size_t, double>> members;
  // L9 (a short session history): per member whose isolated spike was clipped (slot, highest per-second RTT us, clip
  // level us, samples clipped)
  std::vector<std::tuple<uint8_t, uint32_t, uint32_t, uint32_t>> spikes;
};

// v3.1 L9 (relay.rs SPIKE_ISOLATED_US): a member's highest per-second RTT maximum this far (one DS frame) above every
// second outside its own and the two next to it is an isolated spike, left out of the first game's rules.
constexpr uint32_t SPIKE_ISOLATED_US = 16715;

// relay.rs SecTop: the per-second maxima of a stream of samples in time order: the four highest finished seconds
// (maximum, second; highest first, an equal one after the earlier; maximum 0 = empty) and the current one.
struct SecTop {
  std::array<std::pair<uint32_t, uint64_t>, 4> top{};
  std::pair<uint32_t, uint64_t> cur{0, 0};
  // one sample v (> 0) in second `sec` (not earlier than the last one's)
  void add(uint64_t sec, uint32_t v);
  // (the highest per-second maximum, the highest of the seconds more than one second away from it); 0 = none
  std::pair<uint32_t, uint32_t> top2() const;
  // (highest, outside maximum) when the highest is SPIKE_ISOLATED_US above the outside maximum
  std::optional<std::pair<uint32_t, uint32_t>> isolated() const;
};

// relay.rs spike_clip_us: SecTop::isolated of (t_us, rtt_us) samples in time order (a second = t_us / 1e6).
std::optional<std::pair<uint32_t, uint32_t>> spike_clip_us(const std::vector<std::pair<uint64_t, uint32_t>>& samples);

// `fill_max`: lost-datagram rows per member (R-1, RelayConfig::l_fill_max in relay.rs); `spike` (L9, a short session
// history): a member whose highest second is an isolated spike has every RTT above the maximum outside it clipped to it
LInput l_input(const std::vector<LMemberHist>& members, double history_s, uint32_t fill_max = L_FILL_MAX,
               bool spike = false);
// relay.rs spike_note: the M5 explanation's note for an input with clipped spikes ("" without)
std::string spike_note(const LInput& input);

constexpr uint32_t L_NO_HISTORY = 4;  // no RTT sample at all: a conservative 4 (67 ms)
// relay.rs compute_l_explained (= compute_l_explained_max with L_REPLAY_ROWS_MAX) and compute_l_explained_max: an
// input of more than `replay_rows_max` history rows takes the RTT-quantile rule instead of a replay (R-1c).
std::pair<uint32_t, std::string> compute_l_explained(const LInput& input, uint32_t min, uint32_t max);
std::pair<uint32_t, std::string> compute_l_explained_max(const LInput& input, uint32_t min, uint32_t max,
                                                         size_t replay_rows_max);
uint32_t compute_l(const LInput& input, uint32_t min, uint32_t max);
// The recommendation behind compute_l_explained's replay branch (tests); nullopt in the other branches.
struct LDetail {
  uint32_t l = 0;
  int branch = 0;  // 0 no history, 1 quantile (< 5 s), 2 replay, 3 quantile (more rows than the replay cap, R-1c)
  bool met = false;
  size_t rows = 0;  // history rows of the input (all members)
  std::vector<std::tuple<uint32_t, double, double>> per_l;
};
LDetail compute_l_detail(const LInput& input, uint32_t min, uint32_t max, size_t replay_rows_max = L_REPLAY_ROWS_MAX);

// ---- session rule (M8 close-out ruling 2)

constexpr size_t SESS_BUCKETS = 256;   // 1 ms buckets; the last holds everything from 255 ms on
constexpr uint64_t SESS_TTL_US = 30ull * 60 * 1000000;
constexpr size_t SESS_ROOMS_MAX = 512;
constexpr uint64_t SESS_WEIGHT_CAP_US = 500000;
constexpr uint64_t SESS_GAP_RESET_US = 2000000;
// C-ISTEK (3.6, H-149; relay.rs SESS_STALL_US): in a match a silence of this long is a stall; the datagram that ends it and
// the held burst in the SESS_STALL_HOLD_US after it weigh nothing (a stall is not latency)
constexpr uint64_t SESS_STALL_US = 500000;
constexpr uint64_t SESS_STALL_HOLD_US = 1000000;
constexpr double SESS_Q = 0.995;

struct SlotSessHist {
  std::vector<uint64_t> w_us = std::vector<uint64_t>(SESS_BUCKETS, 0);
  uint64_t total_us = 0, match_us = 0, samples = 0, last_us = 0;
  uint64_t stall_until_us = 0;   // C-ISTEK: matched samples before this time are a stall's (weight 0)
  uint32_t stalls = 0;           // C-ISTEK: stalls left out
  // L9: per-second maxima of the weighted samples (bucket + 1, in ms the bucket's upper edge as quantile_ms)
  SecTop sec;
  void add(uint64_t now, uint32_t rtt_us, bool in_match);
  double quantile_ms(double p) const;
  // L9: the highest per-second maximum and the highest outside its second and the two next to it (ms; 0 = none)
  std::pair<double, double> sec_top2_ms() const;
  // L9: the tail while the history is short: quantile p; when the highest is an isolated spike that holds it, the
  // quantile without the spike's samples above that outside maximum s2 (quantile_below_ms(p, s2)), at most s2
  double spike_tail_ms(double p) const;
  // quantile_ms over the first nb buckets only (the samples below nb ms; L9)
  double quantile_below_ms(double p, size_t nb) const;
};

struct RoomSessHist {
  std::array<std::optional<SlotSessHist>, 8> slots;
  uint64_t last_us = 0;
  uint32_t ds_opens = 0;
};

struct SessMember {
  uint8_t slot;
  double p50_ms, q_ms, total_s, match_s;
};
std::optional<std::pair<uint32_t, std::string>> session_l(const std::vector<SessMember>& members, uint32_t min,
                                                          uint32_t max);

// The per-lobby-room-name session histories of one relay (Relay::sess_hist and its methods).
class SessHistStore {
 public:
  void note(uint64_t now, const std::string& room_name, uint8_t slot, uint32_t rtt_us, bool in_ds);
  // `spike_filter` (L9, AutoLConfig::l_spike_filter): while the history is short (short_history) isolated spikes are
  // left out; `left_out` (if given) gets relay.rs session_rule_n's note ("slotN p99.5 A -> B ms, ..."; empty: none)
  std::optional<std::pair<uint32_t, std::string>> rule(uint64_t now, const std::string& room_name,
                                                       const std::vector<uint8_t>& slots, uint32_t min,
                                                       uint32_t max, bool spike_filter = false,
                                                       std::string* left_out = nullptr) const;
  // 3.7 N-GECIKME (relay.rs Relay::first_steady): every slot of `slots` has a history and it is steady (below `ms`)
  bool steady(uint64_t now, const std::string& name, const std::vector<uint8_t>& slots, double ms) const;
  // L9 (relay.rs Relay::sess_short): the session rule's history of `slots` is short (its margin above 1) or missing
  bool short_history(uint64_t now, const std::string& room_name, const std::vector<uint8_t>& slots) const;
  void on_ds_open(const std::string& room_name);
  // DataSharing opens of the room name so far (nullopt: no history at all)
  std::optional<uint32_t> ds_opens(const std::string& room_name) const;
  const RoomSessHist* get(const std::string& room_name) const;
  size_t size() const { return rooms_.size(); }

 private:
  std::map<std::string, RoomSessHist> rooms_;
};

// ---- policy

struct LPolicy {
  bool fixed = false;
  uint32_t l = L_MIN;  // Fixed
  uint32_t min = L_MIN, max = L_MAX;
  double history_s = 60.0;
  static LPolicy native() { return fixed_l(L_MIN); }
  static LPolicy fixed_l(uint32_t l) {
    LPolicy p;
    p.fixed = true;
    p.l = l;
    return p;
  }
  static LPolicy automatic(uint32_t max);
  // ruling 92: the default automatic ceiling is L_AUTO_MAX_DEFAULT (83 ms), as relay.rs LPolicy::default_policy()
  static LPolicy default_policy() { return automatic(L_AUTO_MAX_DEFAULT); }
  std::string debug() const;  // Rust's {:?}: Fixed(2) / Auto { min: 2, max: 5, history_s: 60.0 }
};
// `--l` / `--l-max`: none = default (auto up to l_max), "auto", or a fixed 2..9. `--l-max` takes 2..9 (L_MAX, the
// protocol bound); without it the callers pass L_AUTO_MAX_DEFAULT (5, 83 ms; ruling 92).
bool parse_l_policy(const std::optional<std::string>& l, uint32_t l_max, LPolicy* out, std::string* err);

struct AutoLConfig {
  LPolicy policy = LPolicy::default_policy();
  bool l_session = true;      // max(M5, session); false = `--l-policy legacy`
  uint32_t l_first_step = 1;  // first game of a lobby room: this many steps more (0 = off)
  // 3.7 N-GECIKME (relay.rs RelayConfig::l_first_steady_ms): no step when every member's link is steady (p99.5 of its lobby
  // history less than this above its p50); 0 = every first game takes it. Only with late fill: the Relay sets 0 without it
  double l_first_steady_ms = 12.0;
  bool l_spike_filter = true;  // v3.1 L9: a short history leaves isolated spikes out (false = the 3.0 rule)
  bool async_l = false;       // the IO shell runs an AutoLWorker
  // The automatic L's work and memory bounds (R-1, R-1b, R-1c), relay.rs RelayConfig fields with the constants as
  // defaults, so the in-process server (commit 7, RR-4) can shrink them; nothing changes unless a caller sets them.
  uint32_t l_fill_max = L_FILL_MAX;            // lost-datagram rows per member in l_input
  size_t l_replay_rows_max = L_REPLAY_ROWS_MAX;  // history rows a replay takes (DS_OPEN and every LJob)
  size_t l_job_rows_max = L_JOB_ROWS_MAX;        // input rows of the background jobs out
  uint64_t l_open_min_us = L_OPEN_MIN_US;        // one DS_OPEN choice per room per interval
  // stage 5 commit 7 (v3/lanhost): the first call on the background worker's thread; empty = lower its priority as
  // before (macOS QoS utility, Linux nice +10). The Switch's in-process server pins it off the emulation core
  // (host/switch/lan_host_switch.cpp). No effect on any result.
  std::function<void()> on_worker_start;
};

struct AutoLCounters {
  uint64_t auto_l_runs = 0, auto_l_cached = 0, auto_l_cache_member_miss = 0;
  uint32_t auto_l_last = 0;
  double auto_l_ms_last = 0;
  std::string auto_l_why;
};

using LMembers = std::vector<std::pair<uint8_t, uint64_t>>;  // (slot, session id; 0 = parked history)

// The per-room state of the choice (Room::cached_l* and the background job bookkeeping).
struct LRoomCache {
  std::optional<std::pair<uint32_t, uint64_t>> cached_l;  // (L, computed at)
  std::string cached_why;
  bool cached_full = false;
  LMembers cached_members;
  std::pair<uint64_t, bool> last_job_full{0, false};
  LMembers last_job_members;
  uint64_t last_l_job = 0;
  // R-1b: the last automatic choice of the M5 rule at a DS_OPEN of this room, reused for cfg.l_open_min_us
  struct OpenChoice {
    uint64_t at_us = 0;
    uint32_t l = 0;
    std::string why;
    LMembers members;  // EQ-1: the member list the choice was made for
  };
  std::optional<OpenChoice> l_open_last;
  // v3.1 LCAP (relay_lcap.rs Relay::set_room_l_max / l_policy_for): the room's own ceiling, at most the policy's max
  std::optional<uint32_t> l_max;
};

struct LJob {
  uint32_t room = 0;
  LInput input;
  uint32_t min = L_MIN, max = L_MAX;
  uint64_t at_us = 0;
  size_t replay_rows_max = L_REPLAY_ROWS_MAX;  // R-1c: the worker passes it to compute_l_explained_max
};

class AutoL {
 public:
  AutoLConfig cfg;
  AutoLCounters counters;
  SessHistStore sess;

  // Relay::choose_l at a DS_OPEN: `members` from the relay's room_members_for_l, `input` the LInput of those
  // members (built only when needed; its argument is l_input's `spike`, L9), `room_name` the lobby room name
  // (session history key).
  std::pair<uint32_t, std::string> choose(uint64_t now, LRoomCache& rc, const std::string& room_name,
                                          const LMembers& members, const std::function<LInput(bool)>& input);
  // Relay::take_l_jobs for one room: every 10 s while the room has a parent in PARENT state and no DataSharing
  // session (`eligible`). R-1c: not while the room's previous job is out (l_jobs_out); a job that would take the
  // jobs out over cfg.l_job_rows_max rows (any one job fits alone) is skipped as if it had run without a result
  // (the room counts as asked: next try in 10 s). Records the job in `rc` and in l_jobs_out.
  // R1B-DOS-1 (3.5): `rows_bound` is an upper bound of the input's rows (Relay::l_rows_bound); the budget is checked
  // on it BEFORE the input is built.
  std::optional<LJob> take_job(uint64_t now, uint32_t room, LRoomCache& rc, bool eligible, const LMembers& members,
                               const std::function<LInput()>& input, size_t rows_bound);
  // Relay::set_l_result_why for a room that still exists (the relay calls job_answered first, in any case)
  void set_result(LRoomCache& rc, uint32_t l, uint64_t at_us, double ms, std::string why);
  // R-1c: the room's job is answered (also when the room has closed since)
  void job_answered(uint32_t room) { l_jobs_out.erase(room); }
  // v3.1 LCAP (relay.rs l_policy_for): the automatic policy's max for a room, its own ceiling when it has one
  uint32_t max_for(const LRoomCache& rc) const {
    return rc.l_max ? std::max(std::min(cfg.policy.max, *rc.l_max), cfg.policy.min) : cfg.policy.max;
  }

  // R-1c: background jobs handed out by take_job and not yet answered: room -> rows of the job's input (relay.rs
  // Relay::l_jobs_out)
  std::map<uint32_t, size_t> l_jobs_out;

 private:
  // R-1b: choose_m5 at most once per room per cfg.l_open_min_us with an automatic policy (relay.rs
  // choose_l_m5_open); a DS_OPEN inside the interval reuses the room's previous choice
  // `spike` (L9, a short session history): the history leaves isolated spikes out, and a background result (computed
  // without that) is used only when no member's history has one
  std::pair<uint32_t, std::string> choose_m5_open(uint64_t now, LRoomCache& rc, const LMembers& members,
                                                  const std::function<LInput(bool)>& input, bool spike);
  std::pair<uint32_t, std::string> choose_m5(uint64_t now, LRoomCache& rc, const LMembers& members,
                                             const std::function<LInput(bool)>& input, bool spike);
};

// The background L worker (server.rs "blt2-auto-l"): computes compute_l_explained_max (with the job's
// replay_rows_max) for jobs off the relay thread, at low priority (the Switch build pins it off the emulation core,
// commit 7).
class AutoLWorker {
 public:
  struct Result {
    uint32_t room;
    uint32_t l;
    uint64_t at_us;
    double ms;
    std::string why;
  };
  // on_start: the thread's first call (AutoLConfig::on_worker_start); empty = the platform's lower priority
  explicit AutoLWorker(std::function<void()> on_start = {});
  ~AutoLWorker();
  AutoLWorker(const AutoLWorker&) = delete;
  AutoLWorker& operator=(const AutoLWorker&) = delete;
  void submit(LJob job);
  std::vector<Result> take_results();

 private:
  void loop();
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<LJob> jobs_;
  std::vector<Result> results_;
  bool stop_ = false;
  std::function<void()> on_start_;  // before th_: the thread reads it
  std::thread th_;
};

}  // namespace lansrv
