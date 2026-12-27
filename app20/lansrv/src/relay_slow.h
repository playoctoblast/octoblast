// app20/lansrv/src/relay_slow.h -- 3.5 LANSRV-OZET: the "slows the room" mark (B9) and the match summary (B10) for the C++
// relay core (the in-process LAN server of a Switch-hosted room and blt2-lansrv).
//
// A port, decision for decision, of the Rust crate's net/blt2-net/src/{slowlog.rs (the blame rule only: who the room
// waited for), ladapt.rs (tick_stats, eval_windows, lcap_fold), slowmark.rs, relay_lcap.rs (DsAcc) and lcap.rs
// (recommend, MemberIn, MatchIn)}. The thresholds are the Rust ones, untouched (NET-L owns tuning). Observation only:
// nothing the relay sends to a station or decides depends on any of it; the results are the RelayEvents SlowMark and
// MatchLcap for the lobby. Behind RelayConfig::slow_mark / RelayConfig::match_summary (both off in RelayConfig{}, as
// RelayConfig::lan()); with both off no hook does anything and the relay is as it was.
//
// Left out on purpose (event log only in Rust, never an input of the two events when `evlog` is off): the RTT histogram,
// duplicate / out-of-order / stall / uplink-loss columns of SLOWLOG's rows, the tick_ratio / tick_member / tick_match
// lines, the round-boundary judgement (L adaptation is off in the LAN subset) and the counters. B15 late fill is not in
// the C++ relay (replaced inputs are 0, late_fill false). Drift contract: vectors/relay_slow_*.txt (relay_vec.rs).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dsseq.h"
#include "relay_link.h"

namespace lansrv {

// relay.rs LR_* (the tick rule the live raise was tuned with) and ladapt.rs window constants
constexpr uint64_t LR_GAP_LONG_US = 200000;
constexpr size_t LR_RELEASE_SETS = 6;
constexpr uint64_t LR_MIN_ACTIVE_US = 6000000;
constexpr uint64_t LR_BURST_US = 2000;
constexpr uint64_t LR_WINDOW_US = 10000000;
constexpr uint64_t TICK_WINDOW_US = 10000000;
constexpr uint64_t TICK_LOOKAHEAD_US = 500000;
constexpr size_t COMP_T_MAX = 16384;

// ---- ladapt.rs tick_stats: the gaps between consecutive composition times, with the live raise's rules
struct LrWindow {
  double ratio = 0.0;
  uint64_t bursts = 0, n = 0, active_us = 0, long_gaps = 0, long_us = 0, pauses = 0, pause_us = 0;
};
LrWindow tick_stats(const std::deque<uint64_t>& times, uint64_t from, uint64_t to, bool cross);

// ---- slowlog.rs: the blame rule (who the room waited for), per 10-s window and member (by aid)
constexpr size_t SLOW_ARR_N = 128;   // arrival times kept per member (twice the sequencer's input window)
constexpr size_t SLOW_WINS_MAX = 8;
constexpr uint8_t SLOW_NO_SLOT = 255;

struct MemberWin {
  uint8_t slot = SLOW_NO_SLOT;   // set by inputs(): the lobby slot of the member (Rust sets it there and, with evlog, by rtt)
  uint32_t last = 0;
  uint64_t wait_us = 0;
  uint32_t wait_max_us = 0, w1 = 0, w3 = 0;
};

struct WinAcc {
  uint32_t idx = 0;
  uint32_t sets = 0;
  std::array<MemberWin, 8> m;
  explicit WinAcc(uint32_t i = 0) : idx(i) {}
  // slowlog.rs WinAcc::credit: `arr` = (aid, arrival us) of the members whose arrival is known; `prev` the previous
  // composition's time
  void credit(const std::pair<uint8_t, uint64_t>* arr, size_t n, uint64_t prev);
};

class DsSlow {
 public:
  explicit DsSlow(uint64_t opened);
  void set(uint64_t t);   // a composition that carries records
  void inputs(uint64_t t, uint8_t aid, uint8_t slot, uint64_t first_i, size_t count, uint64_t ack);
  void composed(uint64_t t, const Sequencer& seq, const std::vector<ComposedSet>& sets);
  std::optional<WinAcc> take(uint32_t idx);   // the accumulator of window idx (older ones are discarded)

 private:
  size_t win_ix(uint64_t t);
  uint64_t opened_, prev_t_;
  std::vector<std::array<std::pair<uint64_t, uint64_t>, SLOW_ARR_N>> arr_;   // 8 members: (input index, arrival us)
  std::deque<WinAcc> wins_;
};

// ---- slowmark.rs: levels 0..2 with hysteresis from the windows' blame
constexpr double MARK_SPEED_HOT = 0.95;
constexpr double MARK_SPEED_SEVERE = 0.85;
constexpr uint64_t MARK_BLAME_MIN_US = 500000;
constexpr uint64_t MARK_SUBST_HOT = 10;
constexpr uint64_t MARK_SUBST_SEVERE = 60;

struct MarkWin {
  std::optional<double> ratio;   // room speed of the window when it had enough activity
  std::array<uint64_t, 8> wait_us{};
  std::optional<std::array<uint64_t, 8>> subst;   // substituted records per aid in this window; only with late fill
};

// 3.7 N-GECIKME (slowmark.rs shown): the levels the players are shown. A mark on everybody at the same moment (from four
// players on: on everybody but one) is the room's delay, not a player: then nobody is marked. `live`: the players in the match
std::array<uint8_t, 8> marks_shown(const std::array<uint8_t, 8>& levels, const std::array<bool, 8>& live);

class MarkTracker {
 public:
  MarkTracker() = default;
  // 3.7 Y-LANESIT (slowmark.rs MarkTracker::with_subst, NET-L B9-3): the "replaced" rule's hot / severe substitutes per
  // window (RelayConfig::slow_mark_subst; the default 10 / 60 is MarkTracker::new)
  MarkTracker(uint64_t hot, uint64_t severe)
      : subst_hot_(hot < 1 ? 1 : hot), subst_severe_(severe < subst_hot_ ? subst_hot_ : severe) {}
  std::array<uint8_t, 8> levels() const;
  // Evaluate one window. `active[a]`: the aid takes part in the session. True when a level changed.
  bool window(const MarkWin& w, const std::array<bool, 8>& active);
  // 3.6 C-LAN-GEC (slowmark.rs subst_delta): feed the cumulative substituted counts, get this window's per aid
  std::array<uint64_t, 8> subst_delta(const std::array<uint64_t, 8>& total);

 private:
  struct Mem {
    uint8_t hist = 0, level = 0;
  };
  std::array<Mem, 8> m_{};
  std::array<uint64_t, 8> subst_seen_{};   // cumulative substitutions already counted, per aid
  uint64_t subst_hot_ = MARK_SUBST_HOT, subst_severe_ = MARK_SUBST_SEVERE;
};

// ---- relay_lcap.rs DsAcc: the evaluated windows folded for the match summary (by lobby slot)
struct DsAcc {
  uint32_t judged = 0, slow = 0;
  std::array<double, 8> wait_ms{}, wait_slow_ms{};
  std::array<uint32_t, 8> w1{}, w3{};
  void window(bool judged_win, double ratio, const std::vector<std::array<uint64_t, 4>>& waits);   // (slot, us, w1, w3)
};

// ---- lcap.rs: the recommendation of a finished match
constexpr uint32_t RSL_CEIL_MIN = L_MIN;
constexpr uint32_t RSL_CEIL_MAX = L_MAX;
constexpr double LCAP_SLOW_RATIO = 0.95;
constexpr uint32_t LCAP_MIN_JUDGED = 3;
constexpr uint32_t LCAP_SLOW_PCT_MIN = 5;
constexpr double LCAP_BLAME_ONE = 0.5;
constexpr double LCAP_BLAME_TWO = 0.7;
constexpr double LCAP_BLAME_SECOND = 0.25;
constexpr double LCAP_SPIKY_TAIL_MS = 50.0;
constexpr double LCAP_LATE_OK_PER_MIN = 120.0;
constexpr double LCAP_HIST_MIN_S = 2.0;
constexpr double LCAP_JITTER_TAIL_MS = 15.0;

struct LcapMember {
  uint8_t slot = 0;
  double p50_ms = 0, q_ms = 0, hist_s = 0, match_s = 0, wait_ms = 0, wait_slow_ms = 0;
  uint32_t w1 = 0, w3 = 0;
  uint64_t subst = 0;
};
struct LcapMatch {
  uint32_t judged = 0, slow = 0, secs = 0, l_used = 0, ceiling = 0;
  bool late_fill = false;
  std::vector<LcapMember> members;
};
struct LcapRec {
  uint32_t slow_pct = 0, wanted_l = 0, rec_l = 0;
  std::string cause;
  std::vector<uint8_t> slots;
};
double lcap_margin_k(double shortest_hist_s, double room_match_s);
uint32_t lcap_member_l(const LcapMember& m, double k);
bool lcap_spiky(const LcapMember& m, double k);
std::optional<LcapRec> lcap_recommend(const LcapMatch& x);

// ---- one DataSharing session's tracking (RoomDs::track; present only with slow_mark or match_summary)
struct DsTick {
  uint64_t opened = 0, w_start = 0;
  uint32_t w_idx = 0, l_open = 0, l_max = 0, windows = 0, empty = 0;
};
struct DsTrack {
  DsTick tick;
  std::deque<uint64_t> comp_t;
  std::unique_ptr<DsSlow> slow;
  std::unique_ptr<MarkTracker> mark;
  std::unique_ptr<DsAcc> lcap;
  // ladapt.rs note_composed (via push_ring): only sets that carry records count
  void note_composed(const ComposedSet& set, uint64_t origin);
};
struct WinRec {
  uint32_t idx = 0;
  LrWindow w;
  std::optional<WinAcc> slow;
  std::optional<uint64_t> part_us;   // the last (partial) window's length
};
// ladapt.rs eval_windows: the windows of `tr` due at `now` (all of them, the last one partial, when `closing`)
std::vector<WinRec> eval_windows(DsTrack& tr, uint64_t now, bool closing);
// ladapt.rs lcap_fold
void lcap_fold(DsTrack& tr, const std::vector<WinRec>& recs);

}  // namespace lansrv
