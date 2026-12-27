// app20/lansrv/src/relay_late.cpp -- 3.6 C-LAN-GEC (owner decision P6, H-094): B15 late fill, the relay side.
//
// Port, decision for decision, of net/blt2-net/src/latefill.rs at v36/int a142996a (`impl Relay`: lf_input, lf_try_close,
// lf_poll, lf_sync, lf_closed) without its event-log parts (`late_fill` / `late_fill_w` / NET-L v2 records: the LAN subset
// has no event log; nothing the relay sends depends on them). Behind RelayConfig::late_fill: with it off no hook does
// anything and the relay is as it was.
//
// The deadline ("Slack"): per room a clock for every set that has at least one input: the arrival of its first input and
// the earliest need-by time of the stations whose input is there. Station s, whose input of set n arrived at a_s,
// consumes set n about L*F after it consumed the set that produced that input, so set n must leave the relay by
// a_s + L*F - rtt_s (rtt_s = the relay link's srtt + k rttvar, k = late_rtt_k; a station whose estimate is above L*F adds
// no need-by). The set closes at D(n) = max(min need-by + margin, first input + 1 ms) with substitutes for the members
// still missing (Sequencer::close_late). No input of set n means no clock: the room waits. A refusal leaves the set
// waiting for its inputs; long silence still goes to the K1 statue path. The relay checks the clocks after every
// DS_INPUT and in every poll (the IO shell wakes at least every tick_us, 1 ms, while sessions exist).
// Drift contract: vectors/relay_late_*.txt (gen relay_vec.rs), replayed by ctest lansrv_relay.
#include "relay_core.h"

namespace lansrv {

namespace {
constexpr uint64_t LATE_FLOOR_US = 1000;   // latefill.rs LATE_FLOOR_US: never earlier than this after the first input
// latefill.rs LATE_RING_GUARD (NET-L2): a set is not closed with substitutes while a member's oldest unacked set is this
// many sets from falling out of the resend ring
constexpr uint64_t LATE_RING_GUARD = 8;
}  // namespace

std::optional<uint64_t> Relay::RoomLate::deadline(uint64_t n, int64_t margin_us) const {
  auto it = clocks.find(n);
  if (it == clocks.end() || !it->second.need) return std::nullopt;
  const int64_t d0 = static_cast<int64_t>(*it->second.need) + margin_us;
  const uint64_t d = d0 > 0 ? static_cast<uint64_t>(d0) : 0;
  return std::max(d, it->second.first + LATE_FLOOR_US);
}

// latefill.rs lf_input: after a DS_INPUT of `aid` (inputs first_i ..+count): note the arrivals of the sets still open,
// then close what is due
void Relay::lf_input(uint64_t now, uint32_t room_id, uint64_t sid, uint8_t aid, uint64_t first_i, uint64_t count) {
  std::optional<uint64_t> est;
  {
    auto sit = sessions_.find(sid);
    if (sit != sessions_.end() && sit->second.link->rtt.has_samples()) {
      const RttEstimator& r = sit->second.link->rtt;
      est = r.srtt_us() + static_cast<uint64_t>(cfg.late_rtt_k * static_cast<double>(r.rttvar_us()));
    }
  }
  {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end() || !rit->second.ds) return;
    RoomDs& ds = *rit->second.ds;
    if (!ds.seq->late_enabled() || ds.seq->is_halted()) return;
    const auto kj = ds.seq->member_kj(aid);
    if (!kj) return;
    const uint64_t j = kj->second;
    const uint64_t lf_us = static_cast<uint64_t>(ds.seq->l) * FRAME_US;
    const uint64_t next = ds.seq->next_n();
    const uint64_t horizon = next + INPUT_WINDOW + ds.seq->l;
    for (uint64_t i = first_i; i < first_i + count; ++i) {
      const uint64_t n = j + i;
      if (n < next || n > horizon) continue;
      auto ins = ds.late.clocks.emplace(n, SetClock{now, std::nullopt});
      SetClock& c = ins.first->second;
      if (est && *est <= lf_us) {
        const uint64_t need = now + lf_us - *est;
        c.need = c.need ? std::min(*c.need, need) : need;
      }
    }
  }
  lf_try_close(now, room_id);
}

// latefill.rs lf_try_close: close every set of `room_id` whose deadline has passed, in order
void Relay::lf_try_close(uint64_t now, uint32_t room_id) {
  const int64_t margin = cfg.late_margin_us;
  size_t composed = 0;
  std::vector<uint64_t> sids;
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end()) sids = rit->second.sessions();
  }
  for (;;) {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end() || !rit->second.ds) break;
    RoomDs& ds = *rit->second.ds;
    if (!ds.seq->late_enabled() || ds.seq->is_halted()) break;
    const uint64_t n = ds.seq->next_n();
    ds.late.clocks.erase(ds.late.clocks.begin(), ds.late.clocks.lower_bound(n));
    const auto d = ds.late.deadline(n, margin);
    if (!d || *d > now) break;
    // NET-L2: the set ring keeps only RESEND_WINDOW sets. A member whose set acks stopped must never fall out of it (the
    // relay would halt the match instead of waiting): past the guard the set waits, as at the staleness cap.
    uint64_t lag = 0;
    for (uint64_t x : sids) {
      auto sit = sessions_.find(x);
      if (sit == sessions_.end() || !sit->second.ds || sit->second.ds->epoch != ds.epoch) continue;
      const SessDs& sd = *sit->second.ds;
      const uint64_t from = std::max(sd.ack_next, sd.k);
      lag = std::max(lag, n > from ? n - from : 0);
    }
    std::vector<ComposedSet> sets;
    uint32_t subst = 0;
    const LateRefusal r = lag >= RESEND_WINDOW - LATE_RING_GUARD ? LateRefusal::Stale : ds.seq->close_late(&sets, &subst);
    if (r == LateRefusal::Ok) {
      if (sets.empty()) break;
      composed += sets.size();
      for (const auto& set : sets) push_ring(ds, set, now);
      continue;
    }
    if (r == LateRefusal::Complete || r == LateRefusal::NoRealInput) break;
    if (ds.late.waited != n) {
      ds.late.waited = n;
      LateCounters& c = counters.late_fill;
      switch (r) {
        case LateRefusal::SetBusy: ++c.waits_set_busy; break;
        case LateRefusal::NotIdle: ++c.waits_not_idle; break;
        case LateRefusal::Stale: ++c.waits_stale; break;
        case LateRefusal::NoRecord: ++c.waits_no_record; break;
        default: break;
      }
    }
    break;
  }
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end() && rit->second.ds) lf_sync(*rit->second.ds);
  }
  if (composed > 0) {
    counters.ds_sets_composed += composed;
    scan_all(room_id);
  }
}

// latefill.rs lf_poll (without the event-log windows): deadlines that pass while no datagram arrives
void Relay::lf_poll(uint64_t now) {
  const int64_t margin = cfg.late_margin_us;
  std::vector<uint32_t> due;
  for (const auto& [id, r] : rooms_) {
    if (!r.ds) continue;
    const RoomDs& ds = *r.ds;
    const uint64_t n = ds.seq->next_n();
    if (ds.late.waited == n) continue;
    const auto d = ds.late.deadline(n, margin);
    if (d && *d <= now) due.push_back(id);
  }
  for (uint32_t rid : due) lf_try_close(now, rid);
}

// latefill.rs lf_sync: add what the sequencer counted since the last call to the relay counters (live)
void Relay::lf_sync(RoomDs& ds) {
  const LateStats* st = ds.seq->late_stats();
  if (!st) return;
  LateCounters& c = counters.late_fill;
  LateStats& s = ds.late.synced;
  c.sets_filled += st->sets_filled - s.sets_filled;
  c.substituted += st->substituted - s.substituted;
  c.late_inputs += st->late_inputs - s.late_inputs;
  c.carried += st->carried - s.carried;
  s = *st;
}

// latefill.rs lf_closed (without the event-log record): the session `ds` (already taken out of its room) closed
void Relay::lf_closed(RoomDs& ds) {
  if (!ds.seq->late_enabled()) return;
  lf_sync(ds);
  ++counters.late_fill.sessions;
}

}  // namespace lansrv
