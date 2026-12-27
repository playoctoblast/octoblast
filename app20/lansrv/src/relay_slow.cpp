// app20/lansrv/src/relay_slow.cpp -- see relay_slow.h. The Relay hooks are in relay_slow_hooks.cpp.
#include "relay_slow.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace lansrv {

namespace {
uint64_t sat_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }
uint64_t frame_us_u() { return static_cast<uint64_t>(1e6 / DS_FRAME_HZ); }   // slowlog.rs frame_us(): (1e6 / HZ) as u64
}  // namespace

// ------------------------------------------------------------------ ladapt.rs tick_stats

LrWindow tick_stats(const std::deque<uint64_t>& times, uint64_t from, uint64_t to, bool cross) {
  const double frame_us = 1e6 / DS_FRAME_HZ;
  LrWindow w;
  const size_t len = times.size();
  if (len < 2) return w;
  // first gap k (times[k] -> times[k + 1]) that can count
  const size_t pp = static_cast<size_t>(std::lower_bound(times.begin(), times.end(), from) - times.begin());
  const size_t first = cross ? (pp > 0 ? pp - 1 : 0) : pp;
  auto gap = [&](size_t k) { return sat_sub(times[k + 1], times[k]); };
  for (size_t k = first; k + 1 < len; ++k) {
    const uint64_t a = times[k], b = times[k + 1];
    if (b >= to) break;
    if ((cross && b < from) || (!cross && a < from)) continue;
    const uint64_t g = gap(k);
    if (g > LR_GAP_LONG_US) {
      ++w.long_gaps;
      w.long_us += g;
      continue;
    }
    bool released = false;
    {
      size_t taken = 0;
      for (size_t x = k + 1; x + 1 < len && taken < LR_RELEASE_SETS; ++x, ++taken) {
        if (gap(x) < LR_BURST_US) {
          released = true;
          break;
        }
      }
    }
    if (static_cast<double>(g) > 3.0 * frame_us && !released) {
      ++w.pauses;
      w.pause_us += g;
      continue;
    }
    ++w.n;
    w.active_us += g;
    if (g < LR_BURST_US) ++w.bursts;
  }
  if (w.active_us > 0) w.ratio = static_cast<double>(w.n) * frame_us / static_cast<double>(w.active_us);
  return w;
}

// ------------------------------------------------------------------ slowlog.rs

void WinAcc::credit(const std::pair<uint8_t, uint64_t>* arr, size_t n, uint64_t prev) {
  if (n < 2) return;
  uint8_t best = arr[0].first;
  uint64_t best_t = arr[0].second, second_t = 0;
  bool have_second = false;
  for (size_t i = 1; i < n; ++i) {
    const uint8_t a = arr[i].first;
    const uint64_t t = arr[i].second;
    if (t > best_t) {
      second_t = best_t;
      have_second = true;
      best = a;
      best_t = t;
    } else if (!have_second || t > second_t) {
      second_t = t;
      have_second = true;
    }
  }
  if (best_t == second_t || best >= 8) return;
  const uint64_t f = frame_us_u();
  // only the excess over one DS frame since the previous composition is a wait
  const uint64_t pf = prev > std::numeric_limits<uint64_t>::max() - f ? std::numeric_limits<uint64_t>::max() : prev + f;
  const uint64_t wait = best_t - std::min(std::max(second_t, pf), best_t);
  MemberWin& m = this->m[best];
  ++m.last;
  m.wait_us += wait;
  m.wait_max_us = std::max(m.wait_max_us, static_cast<uint32_t>(std::min<uint64_t>(wait, 0xFFFFFFFFull)));
  if (wait > f) ++m.w1;
  if (wait > 3 * f) ++m.w3;
}

DsSlow::DsSlow(uint64_t opened) : opened_(opened), prev_t_(opened) {
  arr_.resize(8);
  for (auto& a : arr_)
    for (auto& e : a) e = {std::numeric_limits<uint64_t>::max(), 0};
}

size_t DsSlow::win_ix(uint64_t t) {
  const uint32_t idx = static_cast<uint32_t>(sat_sub(t, opened_) / TICK_WINDOW_US);
  if (!wins_.empty() && wins_.back().idx >= idx) {
    // compositions are in time order; an older time lands in the newest window rather than being lost
    return wins_.size() - 1;
  }
  if (wins_.size() >= SLOW_WINS_MAX) wins_.pop_front();
  wins_.emplace_back(idx);
  return wins_.size() - 1;
}

void DsSlow::set(uint64_t t) {
  const size_t k = win_ix(t);
  if (wins_[k].sets != 0xFFFFFFFFu) ++wins_[k].sets;
  prev_t_ = std::max(prev_t_, t);
}

void DsSlow::inputs(uint64_t t, uint8_t aid, uint8_t slot, uint64_t first_i, size_t count, uint64_t ack) {
  if (aid >= 8) return;
  const size_t k = win_ix(t);
  wins_[k].m[aid].slot = slot;
  for (uint64_t off = 0; off < count; ++off) {
    const uint64_t i = first_i + off;
    auto& e = arr_[aid][i % SLOW_ARR_N];
    if (i < ack || e.first == i) continue;           // a duplicate
    if (i >= ack + INPUT_WINDOW) continue;           // refused by the sequencer
    e = {i, t};
  }
}

void DsSlow::composed(uint64_t t, const Sequencer& seq, const std::vector<ComposedSet>& sets) {
  for (const ComposedSet& s : sets) {
    if (s.recv_bitmap == 0) continue;
    std::pair<uint8_t, uint64_t> arr[8];
    size_t k = 0;
    for (uint8_t a = 0; a < 8; ++a) {
      if (!(s.recv_bitmap & (1u << a))) continue;
      const auto kj = seq.member_kj(a);
      if (!kj) continue;
      const uint64_t j = kj->second;
      if (s.n < j) continue;   // checked_sub
      const uint64_t i = s.n - j;
      const auto& e = arr_[a][i % SLOW_ARR_N];
      if (e.first == i) arr[k++] = {a, e.second};
    }
    if (k >= 2) {
      const size_t w = win_ix(t);
      wins_[w].credit(arr, k, prev_t_);
    }
    prev_t_ = std::max(prev_t_, t);
  }
}

std::optional<WinAcc> DsSlow::take(uint32_t idx) {
  while (!wins_.empty() && wins_.front().idx < idx) wins_.pop_front();
  if (!wins_.empty() && wins_.front().idx == idx) {
    WinAcc w = std::move(wins_.front());
    wins_.pop_front();
    return w;
  }
  return std::nullopt;
}

// ------------------------------------------------------------------ slowmark.rs MarkTracker

std::array<uint8_t, 8> MarkTracker::levels() const {
  std::array<uint8_t, 8> l{};
  for (size_t a = 0; a < 8; ++a) l[a] = m_[a].level;
  return l;
}

std::array<uint64_t, 8> MarkTracker::subst_delta(const std::array<uint64_t, 8>& total) {
  std::array<uint64_t, 8> d{};
  for (size_t a = 0; a < 8; ++a) {
    d[a] = total[a] > subst_seen_[a] ? total[a] - subst_seen_[a] : 0;
    subst_seen_[a] = total[a];
  }
  return d;
}

bool MarkTracker::window(const MarkWin& w, const std::array<bool, 8>& active) {
  constexpr uint32_t HIST = 3;
  if (!w.ratio && !w.subst) return false;   // no evidence either way: hold
  uint64_t total = 0;
  for (uint64_t x : w.wait_us) total += x;
  // the culprit of a slow window: the member the room waited for most
  std::optional<size_t> top;
  {
    std::optional<std::pair<size_t, uint64_t>> best;
    bool tie = false;
    for (size_t a = 0; a < 8; ++a) {
      const uint64_t x = w.wait_us[a];
      if (best && x < best->second) {
      } else if (best && x == best->second) {
        tie = true;
      } else {
        best = std::make_pair(a, x);
        tie = false;
      }
    }
    if (best && !tie && best->second >= MARK_BLAME_MIN_US && best->second * 2 >= total) top = best->first;
  }
  bool changed = false;
  for (size_t a = 0; a < 8; ++a) {
    if (!active[a]) {
      // left or never joined: its mark goes with it
      if (m_[a].level != 0) changed = true;
      m_[a] = Mem{};
      continue;
    }
    bool hot = false, severe = false;
    if (w.ratio) {
      if (*w.ratio < MARK_SPEED_HOT && top && *top == a) {
        hot = true;
        severe = severe || (*w.ratio < MARK_SPEED_SEVERE);
      }
    }
    if (w.subst) {
      if ((*w.subst)[a] >= subst_hot_) {
        hot = true;
        severe = severe || ((*w.subst)[a] >= subst_severe_);
      }
    }
    Mem& m = m_[a];
    m.hist = static_cast<uint8_t>(((m.hist << 1) | (hot ? 1 : 0)) & ((1u << HIST) - 1));
    uint32_t n = 0;
    for (uint8_t b = m.hist; b; b >>= 1) n += b & 1;
    uint8_t up;
    if (n == HIST || (severe && n >= 2)) {
      up = 2;
    } else if (n >= 2 || severe) {
      up = 1;
    } else {
      up = 0;
    }
    const uint8_t before = m.level;
    if (up > m.level) {
      m.level = up;
    } else if (n == 0) {
      m.level = 0;
    } else if (m.level == 2 && n <= 1) {
      m.level = 1;
    }
    changed = changed || m.level != before;
  }
  return changed;
}

std::array<uint8_t, 8> marks_shown(const std::array<uint8_t, 8>& levels, const std::array<bool, 8>& live) {
  size_t n = 0, m = 0;
  for (size_t a = 0; a < 8; ++a) {
    n += live[a] ? 1 : 0;
    m += live[a] && levels[a] > 0 ? 1 : 0;
  }
  if ((n >= 2 && m == n) || (n >= 4 && m + 1 == n)) return {};
  return levels;
}

// ------------------------------------------------------------------ relay_lcap.rs DsAcc

void DsAcc::window(bool judged_win, double ratio, const std::vector<std::array<uint64_t, 4>>& waits) {
  if (!judged_win) return;
  ++judged;
  const bool is_slow = ratio < LCAP_SLOW_RATIO;
  if (is_slow) ++slow;
  for (const auto& wt : waits) {
    const uint64_t slot = wt[0];
    if (slot < 8) {
      const double ms = static_cast<double>(wt[1]) / 1000.0;
      wait_ms[slot] += ms;
      w1[slot] += static_cast<uint32_t>(wt[2]);
      w3[slot] += static_cast<uint32_t>(wt[3]);
      if (is_slow) wait_slow_ms[slot] += ms;
    }
  }
}

// ------------------------------------------------------------------ lcap.rs

double lcap_margin_k(double shortest_hist_s, double room_match_s) {
  if (shortest_hist_s < 20.0) return 2.0;
  if (room_match_s < 60.0) return 1.5;
  return 1.0;
}

uint32_t lcap_member_l(const LcapMember& m, double k) {
  return l_from_rtt_quantile_uncapped(m.p50_ms + k * std::max(m.q_ms - m.p50_ms, 0.0));
}

bool lcap_spiky(const LcapMember& m, double k) {
  return m.q_ms - m.p50_ms >= LCAP_SPIKY_TAIL_MS || lcap_member_l(m, k) > RSL_CEIL_MAX;
}

std::optional<LcapRec> lcap_recommend(const LcapMatch& x) {
  if (x.judged < LCAP_MIN_JUDGED) return std::nullopt;
  const uint32_t slow_pct = static_cast<uint32_t>(
      std::min(std::round((static_cast<double>(x.slow) * 100.0) / static_cast<double>(x.judged)), 100.0));
  std::vector<const LcapMember*> ms;
  for (const auto& m : x.members)
    if (m.hist_s >= LCAP_HIST_MIN_S) ms.push_back(&m);
  double shortest = std::numeric_limits<double>::infinity();
  for (const auto* m : ms) shortest = std::min(shortest, m->hist_s);
  double room_match = 0.0;
  for (const auto* m : ms) room_match = std::max(room_match, m->match_s);
  const double k = lcap_margin_k(shortest, room_match);
  auto need_of = [&](const std::vector<uint8_t>& out) -> std::optional<uint32_t> {
    std::optional<uint32_t> r;
    for (const auto* m : ms) {
      if (std::find(out.begin(), out.end(), m->slot) != out.end()) continue;
      const uint32_t l = lcap_member_l(*m, k);
      if (!r || l > *r) r = l;
    }
    return r;
  };
  const uint32_t wanted = std::max(need_of({}).value_or(x.l_used), L_MIN);
  // who held the room up
  double slow_waits = 0.0;
  for (const auto& m : x.members) slow_waits += m.wait_slow_ms;
  auto blame = [&](const LcapMember& m) -> double {
    if (x.late_fill) return static_cast<double>(m.subst);
    if (slow_waits > 0.0) return m.wait_slow_ms;
    return m.wait_ms;
  };
  std::vector<const LcapMember*> ranked;
  for (const auto& m : x.members) ranked.push_back(&m);
  std::stable_sort(ranked.begin(), ranked.end(), [&](const LcapMember* a, const LcapMember* b) {
    const double ba = blame(*a), bb = blame(*b);
    if (bb < ba) return true;    // b.partial_cmp(a) == Less: a first
    if (bb > ba) return false;
    return a->slot < b->slot;
  });
  double total = 0.0;
  for (const auto* m : ranked) total += blame(*m);
  const double minutes = std::max(static_cast<double>(x.secs) / 60.0, 1.0 / 6.0);
  bool troubled;
  if (x.late_fill) {
    troubled = !ranked.empty() && static_cast<double>(ranked[0]->subst) / minutes > LCAP_LATE_OK_PER_MIN;
  } else {
    troubled = slow_pct >= LCAP_SLOW_PCT_MIN;
  }
  std::vector<const LcapMember*> suspects;
  if (troubled && total > 0.0) {
    const double s0 = blame(*ranked[0]) / total;
    const double s1 = ranked.size() > 1 ? blame(*ranked[1]) / total : 0.0;
    if (s0 >= LCAP_BLAME_ONE && s0 >= 2.0 * s1) {
      suspects.push_back(ranked[0]);
    } else if (s0 + s1 >= LCAP_BLAME_TWO && s1 >= LCAP_BLAME_SECOND) {
      suspects.push_back(ranked[0]);
      suspects.push_back(ranked[1]);
    }
    // a cause is a minority: when the suspects are everyone it is the network
    if (suspects.size() >= ms.size()) suspects.clear();
  }
  std::stable_sort(suspects.begin(), suspects.end(), [](const LcapMember* a, const LcapMember* b) { return a->slot < b->slot; });
  auto fit = [](uint32_t l) { return std::min(std::max(l, RSL_CEIL_MIN), RSL_CEIL_MAX); };
  auto mk = [&](const char* cause, std::vector<uint8_t> slots, uint32_t rec_l) {
    LcapRec r;
    r.slow_pct = slow_pct;
    r.wanted_l = std::min(wanted, RSL_CEIL_MAX);   // C-ISTEK (3.6): the request is never above L 9 (lcap.rs mk)
    r.cause = cause;
    r.slots = std::move(slots);
    r.rec_l = rec_l;
    return r;
  };
  std::vector<uint8_t> spiky_slots;
  std::vector<const LcapMember*> rest;
  for (const auto* m : suspects) {
    if (lcap_spiky(*m, k)) {
      spiky_slots.push_back(m->slot);
    } else {
      rest.push_back(m);
    }
  }
  if (x.late_fill) {
    // the normal round trips: every spiky member left out, one frame of headroom in a room with a spiky or a jittery link
    bool any_head = false;
    for (const auto* m : ms)
      if (lcap_spiky(*m, k) || m->q_ms - m->p50_ms >= LCAP_JITTER_TAIL_MS) any_head = true;
    const uint32_t headroom = any_head ? 1u : 0u;
    std::optional<uint32_t> normal;
    for (const auto* m : ms) {
      if (lcap_spiky(*m, k)) continue;
      const uint32_t l = lcap_member_l(*m, k);
      if (!normal || l > *normal) normal = l;
    }
    if (normal) *normal += headroom;
    if (!spiky_slots.empty()) return mk("link", spiky_slots, fit(normal.value_or(RSL_CEIL_MIN)));
    const uint32_t nrm = normal.value_or(wanted);
    if (!rest.empty()) {
      std::vector<uint8_t> slots;
      for (const auto* m : rest) slots.push_back(m->slot);
      for (const auto* m : rest)
        if (lcap_member_l(*m, k) > x.ceiling) return mk("ceiling", {}, fit(nrm));
      return mk("player", slots, fit(std::min(nrm, std::max(x.ceiling, RSL_CEIL_MIN))));
    }
    if (troubled) {
      if (wanted > x.ceiling) return wanted <= RSL_CEIL_MAX ? mk("ceiling", {}, wanted) : mk("network", {}, RSL_CEIL_MAX);
      return mk("hiccup", {}, fit(std::min(nrm, std::max(x.ceiling, RSL_CEIL_MIN))));
    }
    if (slow_pct >= LCAP_SLOW_PCT_MIN) return mk("hiccup", {}, fit(std::min(nrm, std::max(x.ceiling, RSL_CEIL_MIN))));
    return mk("none", {}, fit(nrm));
  }
  if (!spiky_slots.empty()) {
    // CILA RV-1: lockstep keeps waiting for the spiky player
    const uint32_t others = need_of(spiky_slots).value_or(RSL_CEIL_MIN);
    return mk("link", spiky_slots, fit(std::max(others, x.ceiling)));
  }
  if (slow_pct < LCAP_SLOW_PCT_MIN) {
    // smooth: the smallest ceiling the round trips need, never above the one it was smooth with
    return mk("none", {}, fit(std::min(wanted, std::max(x.ceiling, RSL_CEIL_MIN))));
  }
  if (wanted > x.ceiling) return wanted <= RSL_CEIL_MAX ? mk("ceiling", {}, wanted) : mk("network", {}, RSL_CEIL_MAX);
  // slow inside the ceiling: a higher one does not help
  const uint32_t keep = fit(std::min(std::max(wanted, x.l_used), std::max(x.ceiling, RSL_CEIL_MIN)));
  if (!rest.empty()) {
    bool all = true;
    for (const auto* m : rest)
      if (!(m->w1 > 0 && static_cast<double>(m->w3) < 0.5 * static_cast<double>(m->w1))) all = false;
    if (all) {
      std::vector<uint8_t> slots;
      for (const auto* m : rest) slots.push_back(m->slot);
      return mk("player", slots, keep);
    }
  }
  return mk("hiccup", {}, keep);
}

// ------------------------------------------------------------------ ladapt.rs: composition bookkeeping, windows, fold

void DsTrack::note_composed(const ComposedSet& set, uint64_t origin) {
  if (set.recv_bitmap == 0) return;
  comp_t.push_back(origin);
  if (slow) slow->set(origin);
  // ladapt.rs keep_from() without the round state (no round judgement here): a window still open plus the gap
  // that crosses into it
  const uint64_t keep_from = sat_sub(tick.w_start, 2000000);
  const uint64_t keep = std::min(keep_from, sat_sub(origin, LR_WINDOW_US + 2000000));
  while (comp_t.size() > COMP_T_MAX || (comp_t.size() > 1 && comp_t.front() < keep)) comp_t.pop_front();
}

std::vector<WinRec> eval_windows(DsTrack& tr, uint64_t now, bool closing) {
  std::vector<WinRec> recs;
  for (;;) {
    const uint64_t start = tr.tick.w_start;
    const uint64_t end = start + TICK_WINDOW_US;
    const bool due = now >= end + TICK_LOOKAHEAD_US;
    if (!due && !(closing && now > start)) break;
    const LrWindow w = tick_stats(tr.comp_t, start, due ? end : std::min(end, now + 1), true);
    ++tr.tick.w_idx;
    tr.tick.w_start = end;
    std::optional<WinAcc> slow;
    if (tr.slow) slow = tr.slow->take(tr.tick.w_idx - 1);
    if (w.n == 0 && w.long_gaps == 0 && w.pauses == 0) {
      ++tr.tick.empty;
    } else {
      ++tr.tick.windows;
      WinRec r;
      r.idx = tr.tick.w_idx - 1;
      r.w = w;
      r.slow = std::move(slow);
      if (!due) r.part_us = sat_sub(now, start);
      recs.push_back(std::move(r));
    }
    if (!due) break;
  }
  return recs;
}

void lcap_fold(DsTrack& tr, const std::vector<WinRec>& recs) {
  if (!tr.lcap) return;
  for (const WinRec& r : recs) {
    std::vector<std::array<uint64_t, 4>> waits;
    if (r.slow) {
      for (const MemberWin& m : r.slow->m)
        if (m.slot < 8) waits.push_back({m.slot, m.wait_us, m.w1, m.w3});
    }
    tr.lcap->window(r.w.active_us >= LR_MIN_ACTIVE_US, r.w.ratio, waits);
  }
}

}  // namespace lansrv
