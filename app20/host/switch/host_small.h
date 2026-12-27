// app20/host/switch/host_small.h -- [3.5 CILA-SWNET] three small, portable rules of the Switch host that main_switch.cpp uses,
// kept here so the host tests run them (tests/test_cila_swnet.cpp). No libnx, no SDL.
//
//   chord_counts  (W9 V2)  the '-' hold that opens the Tab menu in a match, or the quit card on Ana ekran, counts only on the
//                          screen kind where it was pressed. A '-' still held when a match ends used to go on counting on Ana
//                          ekran and open the quit card by itself 0.6 s later.
//   PadOpenRetry  (W9 V3)  a pad SDL lists but cannot open was tried again at every pad resync (twice a second) and logged each
//                          time; now the tries back off (2, 4, 8, ... at most 30 s) and the log says the first failure and
//                          every tenth.
//   SfxReopen     (B1-1)   the menu sounds' own device is opened again at the first sound after a session; when that open
//                          fails (the game's SDL device may still hold the audio renderer) the next try is after 0.5, 1, 2,
//                          then 5 s instead of a flat 5 s, and the log says the first failure and every tenth.
#pragma once

#include <cstdint>
#include <unordered_map>

namespace blt2::switch_host::small {

// ----- W9 V2 -----------------------------------------------------------------------------------------------------------
enum class ChordWhere : uint8_t { Other, Match, Home };
constexpr bool chord_counts(ChordWhere origin, ChordWhere now) { return origin == now && now != ChordWhere::Other; }

// ----- W9 V3 -----------------------------------------------------------------------------------------------------------
class PadOpenRetry {
 public:
  // may the open of pad `id` be tried at `now_s`?
  bool may_try(int id, double now_s) const {
    const auto it = m_.find(id);
    return it == m_.end() || now_s >= it->second.next_s;
  }
  // a failed open: schedules the next try; true = log this failure (the first of a series, then every tenth)
  bool failed(int id, double now_s) {
    Entry& e = m_[id];
    ++e.fails;
    double wait = 2.0;
    for (int i = 1; i < e.fails && wait < 30.0; ++i) wait *= 2.0;
    e.next_s = now_s + (wait > 30.0 ? 30.0 : wait);
    return e.fails == 1 || e.fails % 10 == 0;
  }
  void opened(int id) { m_.erase(id); }
  void forget(int id) { m_.erase(id); }
  int fails(int id) const {
    const auto it = m_.find(id);
    return it == m_.end() ? 0 : it->second.fails;
  }

 private:
  struct Entry {
    int fails = 0;
    double next_s = 0;
  };
  std::unordered_map<int, Entry> m_;
};

// ----- B1-1 ------------------------------------------------------------------------------------------------------------
class SfxReopen {
 public:
  bool may_try(uint32_t now_ms) const { return fails_ == 0 || static_cast<int32_t>(now_ms - next_ms_) >= 0; }
  // a failed open: true = log it (the first of a series, then every tenth)
  bool failed(uint32_t now_ms) {
    ++fails_;
    const uint32_t wait = fails_ == 1 ? 500u : fails_ == 2 ? 1000u : fails_ == 3 ? 2000u : 5000u;
    next_ms_ = now_ms + wait;
    return fails_ == 1 || fails_ % 10 == 0;
  }
  void opened() { fails_ = 0; }
  void reset() { fails_ = 0; }   // a session starts: the series of an earlier open does not carry over
  int fails() const { return fails_; }

 private:
  int fails_ = 0;
  uint32_t next_ms_ = 0;
};

}  // namespace blt2::switch_host::small
