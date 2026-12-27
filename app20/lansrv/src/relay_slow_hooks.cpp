// app20/lansrv/src/relay_slow_hooks.cpp -- 3.5 LANSRV-OZET: the Relay side of relay_slow.h: the tick-ratio windows of a
// running DataSharing session (ladapt.rs ds_tick_windows / emit_windows / ds_tick_close), the slow-mark events
// (slowmark.rs slow_mark_window / slow_mark_poll) and the end-of-match summary (relay_lcap.rs lcap_closed).
#include <cmath>

#include "relay_core.h"

namespace lansrv {

// relay.rs on_ds_open_parent: `slow` (SLOWLOG accumulators) with slow_mark or match_summary, `mark` with slow_mark, `lcap`
// with match_summary; DsTick::new(now, l)
void Relay::ds_track_open(RoomDs& ds, uint64_t now, uint32_t l) {
  if (!cfg.slow_mark && !cfg.match_summary) return;
  auto t = std::make_unique<DsTrack>();
  t->tick.opened = now;
  t->tick.w_start = now;
  t->tick.l_open = l;
  t->tick.l_max = l;
  t->slow = std::make_unique<DsSlow>(now);
  if (cfg.slow_mark) t->mark = std::make_unique<MarkTracker>(cfg.slow_mark_subst_hot, cfg.slow_mark_subst_severe);
  if (cfg.match_summary) t->lcap = std::make_unique<DsAcc>();
  ds.track = std::move(t);
}

// ladapt.rs ds_tick_windows + emit_windows: every window that ended at least TICK_LOOKAHEAD_US ago is folded into the
// summary and a full one feeds the slow marks
void Relay::ds_tick(uint64_t now, uint32_t room_id) {
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds || !rit->second.ds->track) return;
  DsTrack& tr = *rit->second.ds->track;
  std::vector<WinRec> recs = eval_windows(tr, now, false);
  lcap_fold(tr, recs);
  for (const WinRec& r : recs) {
    // B9: a full window feeds the slow marks (a partial last one does not)
    if (cfg.slow_mark && !r.part_us) {
      std::optional<double> ratio;
      if (r.w.active_us >= LR_MIN_ACTIVE_US) ratio = r.w.ratio;
      std::array<uint64_t, 8> wait{};
      if (r.slow)
        for (size_t a = 0; a < 8; ++a) wait[a] = r.slow->m[a].wait_us;
      slow_mark_window(room_id, ratio, wait);
    }
  }
}

// ladapt.rs ds_tick_close: the session (already taken out of its room) folds its last windows, the last one partial.
// (relay.rs slow_mark_window finds no session in the room any more: the marks are not fed, they go to zero at the next poll.)
void Relay::ds_tick_close(uint64_t now, uint32_t room_id, RoomDs& ds) {
  (void)room_id;
  if (!ds.track) return;
  const std::vector<WinRec> recs = eval_windows(*ds.track, now, true);
  lcap_fold(*ds.track, recs);
}

// slowmark.rs Relay::slow_mark_window
void Relay::slow_mark_window(uint32_t room_id, std::optional<double> ratio, const std::array<uint64_t, 8>& wait_us) {
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds || !rit->second.ds->track || !rit->second.ds->track->mark) return;
  RoomDs& ds = *rit->second.ds;
  std::array<bool, 8> active{};
  std::array<uint64_t, 8> total{};
  for (uint8_t a = 0; a < 8; ++a) {
    active[a] = ds.seq->member_kj(a).has_value();
    if (active[a]) {
      const LateMemberStats* m = ds.seq->late_member(a);
      total[a] = m ? m->substituted : 0;
    }
  }
  MarkWin w;
  w.ratio = ratio;
  w.wait_us = wait_us;
  if (ds.seq->late_enabled()) w.subst = ds.track->mark->subst_delta(total);   // 3.6 C-LAN-GEC: B15's substitutes
  ds.track->mark->window(w, active);
}

// slowmark.rs Relay::slow_mark_poll: a SlowMark event for every room whose marks (by lobby slot) changed
void Relay::slow_mark_poll() {
  for (auto& [id, r] : rooms_) {   // an ordered map: rooms in id order
    std::array<uint8_t, 8> now_marks{};
    if (r.ds && r.ds->track && r.ds->track->mark) {
      std::array<bool, 8> live{};
      for (uint8_t a = 0; a < 8; ++a)
        live[a] = r.ds->seq->member_kj(a).has_value() && !r.ds->seq->is_statue(a) && !r.ds->seq->is_driven(a);
      const std::array<uint8_t, 8> lv = marks_shown(r.ds->track->mark->levels(), live);   // 3.7 N-GECIKME
      for (size_t aid = 0; aid < 8; ++aid) {
        if (lv[aid] == 0) continue;
        std::optional<size_t> slot;
        if (aid == 0) {
          for (size_t s = 0; s < 8; ++s)
            if (r.slot_role[s] && *r.slot_role[s] == wmnet::role::PARENT) {
              slot = s;
              break;
            }
        } else if (r.assoc[aid]) {
          slot = r.assoc[aid]->slot;
        }
        if (slot && *slot < 8) now_marks[*slot] = lv[aid];
      }
    }
    if (now_marks != r.mark_sent) {
      r.mark_sent = now_marks;
      RelayEvent e;
      e.kind = RelayEvent::Kind::SlowMark;
      e.room = id;
      e.marks = now_marks;
      events_.push_back(e);
    }
  }
}

// relay_lcap.rs Relay::lcap_closed: the summary of a session that just closed (`ds` is already out of its room)
void Relay::lcap_closed(uint32_t room_id, const RoomDs& ds) {
  if (!ds.track || !ds.track->lcap) return;
  const DsAcc& acc = *ds.track->lcap;
  if (autol.cfg.policy.fixed) return;   // LPolicy::Fixed: no ceiling to recommend against
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) return;
  const Room& room = rit->second;
  const uint32_t max = autol.max_for(room.lcache);
  const RoomSessHist* hist = autol.sess.get(room.name);
  // 3.6 C-LAN-GEC (relay_lcap.rs, B15): the members' replaced inputs (aid -> slot as lf_fields)
  std::array<uint64_t, 8> subst{};
  for (uint8_t aid = 0; aid < 8; ++aid) {
    const LateMemberStats* lm = ds.seq->late_member(aid);
    if (!lm) continue;
    std::optional<size_t> slot;
    if (aid == 0) {
      for (size_t s = 0; s < 8; ++s)
        if (room.slot_role[s] && *room.slot_role[s] == wmnet::role::PARENT) {
          slot = s;
          break;
        }
    } else if (room.assoc[aid]) {
      slot = room.assoc[aid]->slot;
    }
    if (slot && *slot < 8) subst[*slot] += lm->substituted;
  }
  LcapMatch x;
  std::vector<RelayEvent::LcapRtt> rtt;
  for (size_t slot = 0; slot < 8; ++slot) {
    const SlotSessHist* sh = hist && hist->slots[slot] ? &*hist->slots[slot] : nullptr;
    if (!room.slot_role[slot] && !sh) continue;
    LcapMember m;
    m.slot = static_cast<uint8_t>(slot);
    m.wait_ms = acc.wait_ms[slot];
    m.wait_slow_ms = acc.wait_slow_ms[slot];
    m.w1 = acc.w1[slot];
    m.w3 = acc.w3[slot];
    m.subst = subst[slot];
    if (sh) {
      m.p50_ms = sh->quantile_ms(0.5);
      m.q_ms = sh->quantile_ms(SESS_Q);
      m.hist_s = static_cast<double>(sh->total_us) / 1e6;
      m.match_s = static_cast<double>(sh->match_us) / 1e6;
      RelayEvent::LcapRtt r;
      r.slot = static_cast<uint8_t>(slot);
      r.p50_ms = static_cast<uint32_t>(std::round(m.p50_ms));
      r.q_ms = static_cast<uint32_t>(std::round(m.q_ms));
      r.hist_s = static_cast<uint32_t>(std::round(m.hist_s));
      r.match_s = static_cast<uint32_t>(std::round(m.match_s));
      rtt.push_back(r);
    }
    x.members.push_back(m);
  }
  x.judged = acc.judged;
  x.slow = acc.slow;
  x.secs = acc.judged * static_cast<uint32_t>(TICK_WINDOW_US / 1000000);
  x.l_used = ds.track->tick.l_max;
  x.ceiling = max;
  x.late_fill = ds.seq->late_enabled();
  const std::optional<LcapRec> rec = lcap_recommend(x);
  if (!rec) return;
  RelayEvent e;
  e.kind = RelayEvent::Kind::MatchLcap;
  e.room = room_id;
  e.secs = x.secs;
  e.slow_pct = rec->slow_pct;
  e.l_used = x.l_used;
  e.l_max = x.ceiling;
  e.wanted_l = rec->wanted_l;
  e.rec_l = rec->rec_l;
  e.cause = rec->cause;
  e.slots = rec->slots;
  e.late_fill = x.late_fill;
  e.rtt = std::move(rtt);
  events_.push_back(std::move(e));
}

}  // namespace lansrv
