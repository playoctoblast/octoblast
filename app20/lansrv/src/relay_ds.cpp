// app20/lansrv/src/relay_ds.cpp -- see relay_core.h. DataSharing (automatic L at DS_OPEN, late joins, close and
// drain, inputs, acks), the U/C lanes, timers and flush (relay.rs from `choose_l` to the end of `impl Relay`).
#include <algorithm>
#include <cstdio>

#include "relay_core.h"
#include "relay_spect.h"   // 3.5 LANSRV-PAR (spect::PENDING_MAX)

namespace lansrv {

using namespace wmnet;

namespace {
inline uint64_t sat_sub(uint64_t a, uint64_t b) { return a > b ? a - b : 0; }
}  // namespace

// ------------------------------------------------------------------ automatic L

std::pair<uint32_t, std::string> Relay::choose_l(uint64_t now, uint32_t room_id, const LMembers& members) {
  Room& room = rooms_.at(room_id);
  return autol.choose(now, room.lcache, room.name, members,
                      [&](bool spike) { return make_l_input(room_id, members, spike); });
}

// Every station of the room (all slot sessions, associated or not); a slot between relay sessions is a member too,
// with sid 0 and its parked history, when that history is recent (PARKED_RECENT_US).
LMembers Relay::room_members_for_l(uint32_t room_id) const {
  LMembers out;
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) return out;
  const Room& r = rit->second;
  auto parked_last = [&](size_t slot) -> std::optional<uint64_t> {
    std::optional<uint64_t> m;
    for (const auto& seg : r.slot_hist[slot])
      if (!seg.empty()) m = m ? std::max(*m, seg.back().t_us) : seg.back().t_us;
    return m;
  };
  uint64_t newest = 0;
  for (size_t slot = 0; slot < 8; ++slot)
    if (auto m = parked_last(slot)) newest = std::max(newest, *m);
  for (size_t slot = 0; slot < 8; ++slot) {
    if (!r.slot_session[slot]) continue;
    auto s = sessions_.find(*r.slot_session[slot]);
    if (s != sessions_.end() && !s->second.hist.empty()) newest = std::max(newest, s->second.hist.back().t_us);
  }
  for (uint8_t slot = 0; slot < 8; ++slot) {
    if (r.slot_session[slot]) {
      out.emplace_back(slot, *r.slot_session[slot]);
    } else if (auto last = parked_last(slot)) {
      if (sat_sub(newest, *last) <= PARKED_RECENT_US) out.emplace_back(slot, 0);
    }
  }
  return out;
}

LInput Relay::make_l_input(uint32_t room_id, const LMembers& members, bool spike) const {
  std::vector<LMemberHist> mh;
  auto rit = rooms_.find(room_id);
  for (const auto& [slot, sid] : members) {
    LMemberHist h;
    h.slot = slot;
    auto s = sessions_.find(sid);
    if (s != sessions_.end()) {
      // a live session: its earlier sessions' history, then its own
      h.prev = &s->second.hist_prev;
      h.cur = &s->second.hist;
    } else if (rit != rooms_.end() && slot < 8 && !rit->second.slot_hist[slot].empty()) {
      // a slot between sessions (M5 fix round): its parked history
      h.prev = &rit->second.slot_hist[slot];
    } else {
      continue;
    }
    mh.push_back(h);
  }
  return l_input(mh, autol.cfg.policy.history_s, autol.cfg.l_fill_max, spike);
}

// relay.rs Relay::l_rows_bound (R1B-DOS-1, 3.5): every history entry of each member plus its lost-datagram fill cap.
size_t Relay::l_rows_bound(uint32_t room_id, const LMembers& members) const {
  auto rit = rooms_.find(room_id);
  size_t n = 0;
  auto add = [&n](size_t x) { n = x > SIZE_MAX - n ? SIZE_MAX : n + x; };
  for (const auto& [slot, sid] : members) {
    size_t entries = 0;
    auto s = sessions_.find(sid);
    if (s != sessions_.end()) {
      entries = s->second.hist.size();
      for (const auto& g : s->second.hist_prev) entries += g.size();
    } else if (rit != rooms_.end() && slot < 8 && !rit->second.slot_hist[slot].empty()) {
      for (const auto& g : rit->second.slot_hist[slot]) entries += g.size();
    } else {
      continue;
    }
    add(entries);
    add(autol.cfg.l_fill_max);
  }
  return n;
}

// ------------------------------------------------------------------ DataSharing

void Relay::push_ring(RoomDs& ds, const ComposedSet& set, uint64_t origin) {
  if (ds.track) ds.track->note_composed(set, origin);   // 3.5 LANSRV-OZET (ladapt.rs note_composed)
  // 3.5 LANSRV-PAR (relay_spect.rs on_push): every composed set into the open session's pending list (a live store only)
  if (ds.spect) {
    if (ds.spect->sets.size() < spect::PENDING_MAX) {
      ds.spect->sets.emplace_back(static_cast<uint32_t>(set.n), set.recv_bitmap, set.data, origin);
    } else {
      ++ds.spect->lost;
    }
  }
  DsSet rec;
  rec.ds_epoch = ds.epoch;
  rec.n = static_cast<uint32_t>(set.n);
  rec.recv_bitmap = set.recv_bitmap;
  rec.data_len = ds.data_len;
  rec.data = set.data;
  ds.ring.push_back(RingSet{set.n, encode_framed(std::nullopt, rec), origin});
  while (ds.ring.size() > RESEND_WINDOW) ds.ring.pop_front();
}

void Relay::on_ds_open_parent(uint64_t now, uint64_t psid, uint32_t room_id, const DsOpen& d) {
  uint32_t bss = 0, last = 0;
  {
    const Room& room = rooms_.at(room_id);
    bss = room.bss_epoch;
    last = room.last_ds_epoch;
  }
  if (d.aid != 0 || d.bss_epoch != bss) {
    ++counters.stale_epoch_drops;
    return;
  }
  if (d.ds_epoch <= last) {
    ++counters.stale_epoch_drops;
    return;
  }
  if (rooms_.at(room_id).ds) ds_close(now, room_id, ds_close_reason::SUPERSEDED);
  const uint16_t bitmap = static_cast<uint16_t>(d.aid_bitmap | 1);
  // members: parent + associated children in the bitmap
  std::vector<std::pair<uint8_t, uint64_t>> members = {{0, psid}};
  std::vector<uint8_t> statue_aids;
  {
    const Room& room = rooms_.at(room_id);
    for (uint8_t aid = 1; aid <= MAX_AID; ++aid) {
      if (!(bitmap & (1u << aid)) || !room.assoc[aid]) continue;
      const Assoc& a = *room.assoc[aid];
      if (a.statue) continue;
      if (room.slot_session[a.slot]) members.emplace_back(aid, *room.slot_session[a.slot]);
    }
    // K1: a statue of this BSS is a member of the new session too (the host's game still counts it)
    for (uint8_t aid = 1; aid <= MAX_AID; ++aid)
      if ((bitmap & (1u << aid)) && room.assoc[aid] && room.assoc[aid]->statue) statue_aids.push_back(aid);
  }
  // V22: virtual stations associated now, members driven by their owners
  const std::vector<uint8_t> party_aids = party_ds_open_members(room_id, bitmap);
  const LMembers lm = room_members_for_l(room_id);
  const auto [l, why] = choose_l(now, room_id, lm);
  autol.sess.on_ds_open(rooms_.at(room_id).name);
  std::vector<uint8_t> aids;
  for (const auto& m : members) aids.push_back(m.first);
  aids.insert(aids.end(), statue_aids.begin(), statue_aids.end());
  aids.insert(aids.end(), party_aids.begin(), party_aids.end());
  {
    std::string as;
    for (uint8_t a : aids) as += (as.empty() ? "" : ", ") + std::to_string(a);
    std::fprintf(stderr,
                 "[relay] room %u DataSharing open: ds_epoch %u port %u aidBitmap %#06x dataLength %u kids_at_open %u "
                 "L=%u [%s]; sequencer members at open (aids) [%s], later associations join with lag L\n",
                 room_id, d.ds_epoch, unsigned(d.port), unsigned(bitmap), unsigned(d.data_len),
                 unsigned(d.flags & ds_open_flags::KIDS_AT_OPEN), l, why.c_str(), as.c_str());
  }
  std::vector<ComposedSet> start;
  auto seq = std::make_unique<Sequencer>(l, bitmap, d.data_len, aids, cfg.strict, &start);
  for (uint8_t a : statue_aids) {
    std::vector<ComposedSet> more;
    if (seq->set_statue(a, &more) == SeqError::Ok) {
      start.insert(start.end(), more.begin(), more.end());
    } else {
      ++counters.k1_fallback_native;
      seq->leave(a);
    }
  }
  RoomDs ds;
  ds.epoch = d.ds_epoch;
  ds.seq = std::move(seq);
  ds.port = d.port;
  ds.data_len = d.data_len;
  ds.aid_bitmap = bitmap;
  ds.flags = d.flags & ds_open_flags::KNOWN;
  ds_track_open(ds, now, l);   // 3.5 LANSRV-OZET: the slow mark and the match summary (only when switched on)
  ds.spect = spect_pending_for(room_id);   // 3.5 LANSRV-PAR
  if (cfg.late_fill) ds.seq->enable_late(cfg.late_stale);   // 3.6 C-LAN-GEC (relay.rs on_ds_open: B15)
  for (const auto& set : start) push_ring(ds, set, now);
  {
    Room& room = rooms_.at(room_id);
    room.ds = std::move(ds);
    room.last_ds_epoch = d.ds_epoch;
  }
  spect_ds_open(now, room_id, d, bitmap, l);   // 3.5 LANSRV-PAR
  for (const auto& set : party_ds_opened(room_id, party_aids)) {
    Room& room = rooms_.at(room_id);
    if (room.ds) push_ring(*room.ds, set, now);
  }
  ++counters.ds_opened;
  counters.ds_sets_composed += l;
  for (const auto& [aid, sid] : members) ds_notify_member(now, room_id, aid, sid, 0, l, d, l);
}

void Relay::ds_notify_member(uint64_t now, uint32_t room_id, uint8_t aid, uint64_t sid, uint64_t k, uint64_t j,
                             const DsOpen& d, uint32_t l) {
  DsOpen rec;
  rec.ds_epoch = d.ds_epoch;
  rec.bss_epoch = rooms_.at(room_id).bss_epoch;
  rec.port = d.port;
  rec.aid = aid;
  rec.aid_bitmap = static_cast<uint16_t>(d.aid_bitmap | 1);
  rec.data_len = d.data_len;
  rec.l = static_cast<uint8_t>(l);
  rec.flags = d.flags & ds_open_flags::KNOWN;
  rec.k = static_cast<uint32_t>(k);
  rec.j = static_cast<uint32_t>(j);
  auto sit = sessions_.find(sid);
  if (sit != sessions_.end()) {
    SessDs sd;
    sd.epoch = d.ds_epoch;
    sd.aid = aid;
    sd.k = k;
    sd.ack_next = k;
    sd.ack_sack = 0;
    sd.input_ack_dirty = true;
    sd.input_ack_since = now;
    sd.started = aid == 0;
    sd.scan_needed = true;
    sd.ack_moved_us = now;
    sit->second.ds = std::move(sd);
  }
  queue_r(now, sid, rec, 0, true, now);
}

void Relay::ds_late_join(uint64_t now, uint32_t room_id, uint8_t aid, uint64_t csid) {
  uint64_t k = 0, j = 0;
  DsOpen d;
  uint32_t l = 0;
  {
    Room& room = rooms_.at(room_id);
    if (!room.ds) return;
    RoomDs& ds = *room.ds;
    if (!(ds.aid_bitmap & (1u << aid)) || ds.seq->is_halted()) return;
    if (ds.seq->join(aid, &k, &j) != SeqError::Ok) return;
    d.ds_epoch = ds.epoch;
    d.bss_epoch = 0;
    d.port = ds.port;
    d.aid = 0;
    d.aid_bitmap = ds.aid_bitmap;
    d.data_len = ds.data_len;
    l = ds.seq->l;
    d.l = static_cast<uint8_t>(l);
    d.flags = ds.flags;
  }
  ++counters.ds_late_joins;
  spect_join(room_id, aid, k);   // 3.5 LANSRV-PAR
  auto sit = sessions_.find(csid);
  if (sit != sessions_.end()) party_ds_join_owner(room_id, aid, sit->second.slot);
  ds_notify_member(now, room_id, aid, csid, k, j, d, l);
}

void Relay::on_ds_open_child(uint64_t now, uint64_t sid, uint32_t room_id, const DsOpen& d) {
  uint32_t epoch = 0;
  uint8_t port = 0;
  uint16_t dl = 0;
  {
    const Room& room = rooms_.at(room_id);
    if (!room.ds) {
      ++counters.stale_epoch_drops;
      return;
    }
    epoch = room.ds->epoch;
    port = room.ds->port;
    dl = room.ds->data_len;
  }
  Session& s = sessions_.at(sid);
  if (s.ds && (d.ds_epoch == 0 || d.ds_epoch == epoch) && d.aid == s.ds->aid) {
    if (d.port != port || d.data_len != dl) {
      violation(now, sid, "DS_OPEN parameters differ from parent");
      return;
    }
    s.ds->started = true;
  } else {
    ++counters.stale_epoch_drops;
  }
}

void Relay::ds_close(uint64_t now, uint32_t room_id, uint8_t reason) {
  // M6 fix: a graceful close (the parent's RESET/END, its own End) carries the last composed set; a halt (member
  // lost, invariant, window overrun) or a superseded session does not
  const bool graceful = reason == ds_close_reason::RESET || reason == ds_close_reason::PARENT_CLOSED ||
                        reason == ds_close_reason::END;
  spect_ds_close(room_id, reason);   // 3.5 LANSRV-PAR: the last batch, then CLOSE with the final set
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end() || !rit->second.ds) return;
  RoomDs ds = std::move(*rit->second.ds);
  rit->second.ds.reset();
  // REJOIN-1 (3.5 LANSRV-PAR; `--rejoin on` only): a returning station's drive at the end of the session
  for (const auto& kv : ds.seq->rejoins())
    std::fprintf(stderr, "[relay] room %u REJOIN end of session %u: %s\n", unsigned(room_id), unsigned(ds.epoch),
                 spect::rejoin_json(kv.second).c_str());
  ds_tick_close(now, room_id, ds);   // 3.5 LANSRV-OZET (ladapt.rs ds_tick_close): the session's last windows
  if (cfg.late_fill) lf_closed(ds);  // 3.6 C-LAN-GEC (latefill.rs lf_closed): B15's totals
  lcap_closed(room_id, ds);          // v3.1 B10: the match summary for the lobby
  std::optional<uint64_t> final_n;
  const uint32_t epoch = ds.epoch;
  std::vector<uint64_t> sids;
  {
    Room& room = rit->second;
    if (graceful) final_n = ds.seq->newest();
    // keep the ring for the children's drains (replaces an older one)
    if (final_n) {
      room.ds_drain = std::move(ds);
    } else {
      room.ds_drain.reset();
    }
    sids = room.sessions();
  }
  ++counters.ds_closed;
  if (final_n) ++counters.ds_close_final;
  for (uint64_t sid : sids) {
    auto sit = sessions_.find(sid);
    if (sit == sessions_.end()) continue;
    Session& s = sit->second;
    if (!s.ds) continue;
    SessDs sd = std::move(*s.ds);
    s.ds.reset();
    if (sd.epoch != epoch) continue;
    const uint8_t aid = sd.aid;
    if (final_n && s.role == role::CHILD && std::max(sd.ack_next, sd.k) <= *final_n) {
      sd.scan_needed = true;
      s.ds_drain = DsDrain{std::move(sd), *final_n, now + DS_DRAIN_US};
      ++counters.ds_drains;
    }
    DsClose c;
    c.ds_epoch = epoch;
    c.aid = aid;
    c.reason = reason;
    c.has_final = final_n.has_value();
    c.final_n = final_n ? static_cast<uint32_t>(*final_n) : 0;
    queue_r(now, sid, c, 0, true, now);
  }
}

void Relay::on_ds_input(uint64_t now, uint64_t sid, const DsInput& d) {
  counters.ds_inputs_rx += d.count;
  const uint32_t room_id = sessions_.at(sid).room;
  uint32_t epoch = 0;
  uint16_t dl = 0;
  {
    const Room& room = rooms_.at(room_id);
    if (!room.ds) {
      ++counters.stale_epoch_drops;
      return;
    }
    epoch = room.ds->epoch;
    dl = room.ds->data_len;
  }
  if (d.ds_epoch != epoch) {
    ++counters.stale_epoch_drops;
    return;
  }
  uint8_t aid = 0;
  {
    const Session& s = sessions_.at(sid);
    if (!s.ds || s.ds->epoch != epoch) {
      ++counters.ds_input_errors;
      return;
    }
    aid = s.ds->aid;
  }
  if (d.data_len != dl) {
    violation(now, sid, "DS_INPUT data_len");
    return;
  }
  std::vector<ComposedSet> sets;
  SeqError res;
  SeqAsserts before, after;
  bool halted = false;
  const size_t count = dl ? d.data.size() / dl : 0;
  {
    RoomDs& ds = *rooms_.at(room_id).ds;
    before = ds.seq->asserts;
    if (ds.track && ds.track->slow)   // SLOWLOG: when this member's inputs arrived (slowlog.rs DsSlow::inputs)
      ds.track->slow->inputs(now, aid, sessions_.at(sid).slot, d.first_i, count, ds.seq->input_ack(aid).value_or(0));
    res = ds.seq->add_inputs(aid, d.first_i, d.data.data(), count, dl, &sets);
    after = ds.seq->asserts;
    if (res == SeqError::Ok) {
      if (ds.track && ds.track->slow) ds.track->slow->composed(now, *ds.seq, sets);   // credit each set's wait
      for (const auto& set : sets) push_ring(ds, set, now);
    }
    halted = ds.seq->is_halted();
  }
  take_done_events(room_id);   // 3.5 BOT-2 (BOT-1): a newcomer's seat the parent now names (nothing unless takeover)
  if (after.i1 != before.i1 || after.i2 != before.i2 || after.i3 != before.i3) {
    counters.i1_asserts += after.i1 - before.i1;
    counters.i2_asserts += after.i2 - before.i2;
    counters.i3_asserts += after.i3 - before.i3;
    std::fprintf(stderr,
                 "[relay] room %u DataSharing invariant violation (aid %u): SeqAsserts { i1: %llu, i2: %llu, i3: %llu }\n",
                 room_id, unsigned(aid), static_cast<unsigned long long>(after.i1),
                 static_cast<unsigned long long>(after.i2), static_cast<unsigned long long>(after.i3));
  }
  switch (res) {
    case SeqError::Ok:
      counters.ds_sets_composed += sets.size();
      if (!sets.empty()) scan_all(room_id);
      break;
    case SeqError::OutOfWindow:
      ++counters.ds_input_errors;
      break;
    case SeqError::Halted:
      break;
    default:
      ++counters.ds_input_errors;
      violation(now, sid, "DS_INPUT rejected by sequencer");
      break;
  }
  // 3.6 C-LAN-GEC (relay.rs on_ds_input, B15): the deadline clocks of the open sets
  if (cfg.late_fill && !halted) lf_input(now, room_id, sid, aid, d.first_i, count);
  ds_tick(now, room_id);   // U3I-7 / 3.5 LANSRV-OZET: the tick-ratio windows that are due
  {
    auto sit = sessions_.find(sid);
    if (sit != sessions_.end() && sit->second.ds && !sit->second.ds->input_ack_dirty) {
      sit->second.ds->input_ack_dirty = true;
      sit->second.ds->input_ack_since = now;
    }
  }
  if (halted) {
    auto rit = rooms_.find(room_id);
    const bool assert_halt = rit != rooms_.end() && rit->second.ds && rit->second.ds->seq->halt_reason() &&
                             rit->second.ds->seq->halt_reason()->kind == HaltReason::Kind::Assert;
    if (assert_halt) {
      ++counters.ds_halted;
      ds_close(now, room_id, ds_close_reason::HALTED);
    }
  }
}

void Relay::on_ds_ack(uint64_t now, uint64_t sid, const DsAck& a) {
  const uint32_t room_id = sessions_.at(sid).room;
  std::optional<uint64_t> next_n;
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end() && rit->second.ds && rit->second.ds->epoch == a.ds_epoch) next_n = rit->second.ds->seq->next_n();
  }
  if (!next_n) {
    // M6 fix: the ack of a child draining a gracefully closed session
    auto sit = sessions_.find(sid);
    if (sit != sessions_.end() && sit->second.ds_drain && sit->second.ds_drain->sd.epoch == a.ds_epoch) {
      DsDrain& dr = *sit->second.ds_drain;
      const uint64_t next = a.next;
      if (cur_echo_sent_) dr.sd.last_echo_sent = std::max(dr.sd.last_echo_sent, *cur_echo_sent_);
      dr.sd.last_ack_rx = now;
      dr.sd.scan_needed = true;
      if (next > dr.sd.ack_next && next <= dr.final_n + 1) {
        dr.sd.ack_next = next;
        dr.sd.ack_sack = a.sack;
        dr.sd.tx.erase(dr.sd.tx.begin(), dr.sd.tx.lower_bound(next));
      } else if (next == dr.sd.ack_next) {
        dr.sd.ack_sack |= a.sack;
      }
      return;
    }
    ++counters.stale_epoch_drops;
    return;
  }
  bool bad = false;
  {
    auto sit = sessions_.find(sid);
    if (sit != sessions_.end() && sit->second.ds) {
      SessDs& sd = *sit->second.ds;
      if (sd.epoch != a.ds_epoch) return;
      const uint64_t next = a.next;
      // The echo of the datagram carrying this ack tells which of our transmissions the station had seen
      if (cur_echo_sent_) sd.last_echo_sent = std::max(sd.last_echo_sent, *cur_echo_sent_);
      sd.last_ack_rx = now;
      sd.scan_needed = true;
      if (next > *next_n) {
        bad = true;
      } else if (next > sd.ack_next) {
        sd.ack_moved_us = now;
        sd.ack_next = next;
        sd.ack_sack = a.sack;
        sd.tx.erase(sd.tx.begin(), sd.tx.lower_bound(next));
      } else if (next == sd.ack_next) {
        sd.ack_sack |= a.sack;
      }
    }
  }
  if (bad) violation(now, sid, "DS_ACK beyond newest set");
}

// ------------------------------------------------------------------ U / C lanes

void Relay::handle_unreliable(uint64_t now, uint64_t sid, Record rec) {
  uint32_t room_id = 0;
  uint8_t role_ = 0;
  {
    const Session& s = sessions_.at(sid);
    room_id = s.room;
    role_ = s.role;
  }
  if (auto* d = std::get_if<DsInput>(&rec)) return on_ds_input(now, sid, *d);
  if (auto* a = std::get_if<DsAck>(&rec)) return on_ds_ack(now, sid, *a);
  if (auto* p = std::get_if<PartyInput>(&rec)) return party_input(now, sid, *p);
  if (auto* b = std::get_if<Beacon>(&rec); b && role_ == role::PARENT) return on_beacon(now, room_id, *b);
  if (auto* e = std::get_if<Echo>(&rec)) {
    if (!e->reply) {
      ++counters.echo_replies;
      Echo r;
      r.nonce = e->nonce;
      r.reply = true;
      queue_item(sid, r, prio::U, 0);
    }
    return;
  }
  if (auto* x = std::get_if<PathChallenge>(&rec)) {
    PathResponse r;
    r.data = x->data;
    queue_item(sid, r, prio::CONTROL, 0);
    return;
  }
  if (auto* x = std::get_if<PathResponse>(&rec)) {
    Session& s = sessions_.at(sid);
    if (s.path.challenge && *s.path.challenge == x->data && !s.path.validated) {
      s.path.validated = true;
      s.path.challenge.reset();
      s.path.prev_addr.reset();
      ++counters.path_validated;
    }
    return;
  }
  if (std::holds_alternative<Bye>(rec)) return drop_session(now, sid, DropWhy::Left);
  // consumed by the link (Link::receive) when first in the datagram
  if (std::holds_alternative<SackExt>(rec)) return;
  violation(now, sid, "unreliable record not allowed");
}

void Relay::on_beacon(uint64_t now, uint32_t room_id, const Beacon& b) {
  (void)now;
  ++counters.beacons_rx;
  party_beacon(room_id, b);
  std::vector<uint8_t> framed;
  std::vector<uint64_t> targets;
  {
    Room& room = rooms_.at(room_id);
    if (!room.started || b.bss_epoch != room.bss_epoch) {
      ++counters.stale_epoch_drops;
      return;
    }
    const bool newer = !room.beacon || b.version > room.beacon->first.version;
    if (!newer) return;
    framed = encode_framed(std::nullopt, b);
    room.beacon = std::make_pair(b, framed);
    for (size_t s = 0; s < 8; ++s)
      if (room.slot_role[s] && *room.slot_role[s] == role::CHILD && room.slot_session[s])
        targets.push_back(*room.slot_session[s]);
  }
  for (uint64_t t : targets) {
    auto sit = sessions_.find(t);
    if (sit == sessions_.end()) continue;
    // latest wins: drop older beacons still queued
    auto& items = sit->second.items;
    items.erase(std::remove_if(items.begin(), items.end(),
                               [](const OutItem& i) { return !i.bytes.empty() && i.bytes[0] == rt::BEACON; }),
                items.end());
    OutItem it;
    it.bytes = framed;
    it.prio = prio::U;
    items.push_back(std::move(it));
    ++counters.beacons_pushed;
  }
}

// ------------------------------------------------------------------ timers

void Relay::poll(uint64_t now) {
  last_now_ = std::max(last_now_, now);
  std::vector<uint64_t> ids;
  for (const auto& [id, s] : sessions_) ids.push_back(id);
  for (uint64_t sid : ids) {
    auto sit = sessions_.find(sid);
    if (sit == sessions_.end()) continue;
    {
      Session& s = sit->second;
      auto dl = s.link->next_deadline(now);
      if (dl && *dl <= now) s.link->on_timers(now);
    }
    const uint64_t silent = sat_sub(now, sit->second.link->last_rx_us);
    if (silent > cfg.t_drop_us) {
      drop_session(now, sid, DropWhy::Timeout);
      continue;
    }
    // K1: a child member of a running match is declared gone a little earlier (below the game's match mpLifeTime)
    if (cfg.k1_statue && silent > cfg.k1_drop_us && k1_eligible(sid)) {
      drop_session(now, sid, DropWhy::Timeout);
      continue;
    }
    // V3-HOSTMIG F2: the parent of a running match, at the same 4.5 s (its first synthetic round leaves in this poll)
    if (cfg.host_statue && silent > cfg.k1_drop_us && hs_eligible(sid)) {
      drop_session(now, sid, DropWhy::Timeout);
      continue;
    }
    sit = sessions_.find(sid);
    if (sit == sessions_.end()) continue;
    if (silent > cfg.t_stall_us && !sit->second.stalled) {
      sit->second.stalled = true;
      const uint32_t room = sit->second.room;
      const uint8_t slot = sit->second.slot;
      member_event(now, room, slot, member_event::STALLED, 0, static_cast<uint16_t>(std::min<uint64_t>(silent / 1000, 65535)));
      RelayEvent e;
      e.kind = RelayEvent::Kind::MemberState;
      e.room = room;
      e.slot = slot;
      e.state = "stalled";
      events_.push_back(e);
      continue;
    }
    // path validation retries
    Session& s = sessions_.at(sid);
    if (!s.path.validated && now >= s.path.sent_us + cfg.path_retry_us) {
      if (s.path.tries < cfg.path_max_tries) {
        std::array<uint8_t, 8> ch{};
        fill_rand(ch.data(), ch.size());
        s.path.challenge = ch;
        s.path.sent_us = now;
        ++s.path.tries;
        PathChallenge pc;
        pc.data = ch;
        OutItem it;
        it.bytes = encode_framed(std::nullopt, pc);
        it.prio = prio::CONTROL;
        s.items.push_back(std::move(it));
      } else if (s.path.prev_addr) {
        s.addr = *s.path.prev_addr;
        s.path.prev_addr.reset();
        s.path.validated = true;
        s.path.challenge.reset();
        ++counters.path_reverted;
      } else {
        s.path.sent_us = now;
        s.path.tries = 0;
      }
    }
  }
  if (cfg.host_statue) host_statue_poll(now);
  // association timeouts
  std::vector<uint32_t> room_ids;
  for (const auto& [id, r] : rooms_) room_ids.push_back(id);
  for (uint32_t rid : room_ids) {
    std::vector<std::tuple<uint8_t, uint16_t, uint32_t>> expired;
    {
      Room& room = rooms_.at(rid);
      const uint32_t bss = room.bss_epoch;
      std::vector<PendingAssoc> keep;
      for (auto& p : room.pending) {
        if (p.deadline_us <= now) {
          expired.emplace_back(p.child_slot, p.req.req_id, bss);
        } else {
          keep.push_back(std::move(p));
        }
      }
      room.pending.swap(keep);
    }
    for (const auto& [slot, req, bss] : expired) {
      ++counters.assoc_timeout;
      const uint8_t result = rooms_.at(rid).parent_sid() ? assoc_result::TIMEOUT : assoc_result::NO_PARENT;
      assoc_fail(now, rid, slot, req, bss, result);
    }
  }
  // periodic beacon push (latest wins) and stats
  if (now >= last_beacon_push_ + cfg.beacon_push_us) {
    last_beacon_push_ = now;
    // M3b: not while the room's parent link is stalled (silent > t_stall), so the children's beacon-loss path can
    // run instead of a cached beacon keeping it alive until T_drop
    uint64_t skipped = 0, kept = 0;
    std::vector<std::pair<std::vector<uint8_t>, std::vector<uint64_t>>> pushes;
    for (const auto& [id, r] : rooms_) {
      if (!r.beacon) continue;
      bool parent_stalled = true;
      if (auto p = r.parent_sid()) {
        auto ps = sessions_.find(*p);
        if (ps != sessions_.end()) parent_stalled = ps->second.stalled;
      }
      // V3-HOSTMIG F2: under a host statue, and while the parent of a running match is only stalled (it may become a
      // statue at 4.5 s), the beacon keeps going so the children's ~3.3 s BEACON_LOST does not fire
      const bool keep = r.hostmig && (r.hs.has_value() || (r.parent_sid().has_value() && hs_room_ok(r)));
      if (parent_stalled && keep) {
        ++kept;
      } else if (parent_stalled) {
        ++skipped;
        continue;
      }
      std::vector<uint64_t> t;
      for (size_t s = 0; s < 8; ++s)
        if (r.slot_role[s] && *r.slot_role[s] == role::CHILD && r.slot_session[s]) t.push_back(*r.slot_session[s]);
      pushes.emplace_back(r.beacon->second, std::move(t));
    }
    counters.beacon_push_skipped_stalled += skipped;
    counters.hostmig.beacons_kept += kept;
    for (const auto& [f, ts] : pushes) {
      for (uint64_t t : ts) {
        auto sit = sessions_.find(t);
        if (sit == sessions_.end()) continue;
        auto& items = sit->second.items;
        items.erase(std::remove_if(items.begin(), items.end(),
                                   [](const OutItem& i) { return !i.bytes.empty() && i.bytes[0] == rt::BEACON; }),
                    items.end());
        OutItem it;
        it.bytes = f;
        it.prio = prio::U;
        items.push_back(std::move(it));
        ++counters.beacons_pushed;
      }
    }
  }
  if (now >= last_stats_push_ + cfg.stats_push_us) {
    last_stats_push_ = now;
    push_stats();
  }
  party_poll(now);
  if (cfg.late_fill) lf_poll(now);   // 3.6 C-LAN-GEC (relay.rs poll, B15): deadlines that pass while nothing arrives
  // R-1d: the R lanes' global bound (also recounts the running total)
  // U3I-7 / 3.5 LANSRV-OZET: windows that end while nothing is composed
  if (cfg.slow_mark || cfg.match_summary) {
    std::vector<uint32_t> ds_rooms;
    for (const auto& [id, r] : rooms_)
      if (r.ds && r.ds->track) ds_rooms.push_back(id);
    for (uint32_t id : ds_rooms) ds_tick(now, id);
  }
  r_held_check(now);
  if (cfg.seat_map) seat_map_poll();   // v3.1 NAME-SEAT
  if (cfg.slow_mark) slow_mark_poll(); // 3.5 LANSRV-OZET (relay.rs: after seat_map_poll)
  spect_poll(now);                     // 3.5 LANSRV-PAR (relay.rs: last)
}

void Relay::push_stats() {
  std::map<uint32_t, std::vector<StatsEntry>> per_room;
  for (const auto& [id, s] : sessions_) {
    uint8_t aid = s.role == role::PARENT ? 0 : NO_AID;
    auto rit = rooms_.find(s.room);
    if (rit != rooms_.end() && rit->second.slot_aid[s.slot]) aid = *rit->second.slot_aid[s.slot];
    StatsEntry e;
    e.slot = s.slot;
    e.aid = aid;
    e.flags = s.stalled ? 1 : 0;
    e.rtt_us = static_cast<uint32_t>(std::min<uint64_t>(s.link->rtt.srtt_us(), UINT32_MAX));
    per_room[s.room].push_back(e);
  }
  std::vector<uint64_t> ids;
  for (const auto& [id, s] : sessions_) ids.push_back(id);
  for (uint64_t sid : ids) {
    StatsRecord rec;
    {
      const Session& s = sessions_.at(sid);
      std::vector<StatsEntry> entries = per_room[s.room];
      party_stats_entries(s.room, &entries);
      std::stable_sort(entries.begin(), entries.end(), [](const StatsEntry& a, const StatsEntry& b) { return a.slot < b.slot; });
      if (entries.size() > MAX_STATIONS) entries.resize(MAX_STATIONS);
      rec.rtt_us = static_cast<uint32_t>(std::min<uint64_t>(s.link->rtt.srtt_us(), UINT32_MAX));
      rec.rttvar_us = static_cast<uint32_t>(std::min<uint64_t>(s.link->rtt.rttvar_us(), UINT32_MAX));
      rec.loss_ppm = s.link->stats.rx_loss_ppm();
      rec.entries = std::move(entries);
    }
    {
      auto& items = sessions_.at(sid).items;
      items.erase(std::remove_if(items.begin(), items.end(),
                                 [](const OutItem& i) { return !i.bytes.empty() && i.bytes[0] == rt::STATS; }),
                  items.end());
    }
    queue_item(sid, rec, prio::U, 0);
    const Session& s = sessions_.at(sid);
    RelayEvent e;
    e.kind = RelayEvent::Kind::MemberState;
    e.room = s.room;
    e.slot = s.slot;
    e.state = s.stalled ? "stalled" : "connected";
    e.rtt_ms = static_cast<uint32_t>(s.link->rtt.srtt_us() / 1000);
    events_.push_back(e);
  }
}

// ------------------------------------------------------------------ flush

void Relay::flush(uint64_t now) {
  last_now_ = std::max(last_now_, now);
  std::vector<uint64_t> ids;
  for (const auto& [id, s] : sessions_) ids.push_back(id);
  std::vector<uint64_t> overruns;
  for (uint64_t sid : ids)
    if (flush_session(now, sid)) overruns.push_back(sid);
  for (uint64_t sid : overruns) {
    ++counters.ds_window_overrun;
    auto sit = sessions_.find(sid);
    if (sit == sessions_.end()) continue;
    const uint32_t room = sit->second.room;
    // the member can never get the set it misses: halt (I2/I3 would otherwise break) and let the game take its path
    auto rit = rooms_.find(room);
    if (rit != rooms_.end() && rit->second.ds) {
      HaltReason h;
      h.kind = HaltReason::Kind::Assert;
      h.what = "resend window overrun";
      rit->second.ds->seq->halt(h);
    }
    ++counters.ds_halted;
    ds_close(now, room, ds_close_reason::HALTED);
  }
  // 3.5 LANSRV-PAR (SEY-5): spectators after the members (members never wait for them)
  spect_flush(now);
}

// Returns true on a resend-window overrun for this member.
bool Relay::flush_session(uint64_t now, uint64_t sid) {
  auto sit = sessions_.find(sid);
  if (sit == sessions_.end()) return false;
  Session& s = sit->second;
  // backlogged R records enter the link as acks free its window
  while (!s.r_backlog.empty()) {
    const Backlogged& b = s.r_backlog.front();
    if (!s.link->queue_r(b.rec, b.tag, b.sparse, b.origin)) break;
    s.r_backlog_bytes -= b.len;
    s.r_backlog.pop_front();
  }
  std::vector<OutItem> items;
  items.swap(s.items);
  bool overrun = false;
  std::vector<std::pair<uint64_t, bool>> set_keys;
  std::vector<std::pair<uint64_t, bool>> redundant;
  bool input_ack_opportunistic = false;
  auto rit = rooms_.find(s.room);
  Room* room = rit != rooms_.end() ? &rit->second : nullptr;
  if (s.ds && room && room->ds) {
    SessDs& sd = *s.ds;
    const RoomDs& ds = *room->ds;
    if (ds.epoch == sd.epoch && (sd.scan_needed || now >= sd.next_scan_us || sd.input_ack_dirty)) {
      const bool do_scan = sd.scan_needed || now >= sd.next_scan_us;
      uint64_t next_timer = UINT64_MAX;
      const uint64_t srtt = s.link->rtt.srtt_us();
      const uint64_t reo = std::max<uint64_t>(srtt / 4, 2000);
      const uint64_t rto = std::max<uint64_t>(2 * srtt, cfg.link.rto_min_us);
      // an ack that arrives this long after a transmission should have covered it (ack waits up to one frame)
      const uint64_t fr = cfg.link.frame_us;
      const uint64_t overdue = srtt + std::max<uint64_t>(4 * s.link->rtt.rttvar_us(), fr) + fr;
      const uint64_t next_n = ds.seq->next_n();
      const uint64_t first_kept = ds.ring.empty() ? next_n : ds.ring.front().n;
      uint64_t n = std::max(sd.ack_next, sd.k);
      size_t count = 0;
      // M8: a kick makes the oldest unacked sets due, as many as fill KICK_DATAGRAMS datagrams
      const size_t set_len = std::max<size_t>(ds.ring.empty() ? 1 : ds.ring.front().framed.size(), 1);
      const size_t kick_max = std::max<size_t>(KICK_DATAGRAMS * MAX_RECORD / set_len, 1);
      size_t kicked = 0;
      auto is_sacked = [&](uint64_t m) {
        return m > sd.ack_next && m - sd.ack_next - 1 < 32 && ((sd.ack_sack >> (m - sd.ack_next - 1)) & 1) == 1;
      };
      while (do_scan && n < next_n && count < cfg.max_sets_per_flush) {
        if (!is_sacked(n)) {
          std::optional<bool> due;
          auto tx = sd.tx.find(n);
          if (tx == sd.tx.end()) {
            due = true;
          } else {
            const uint64_t last = tx->second.first;
            const uint32_t cnt = tx->second.second;
            const uint64_t back = 1ull << std::min<uint32_t>(cnt > 0 ? cnt - 1 : 0, cfg.ds_backoff_max_shift);
            if (sd.last_echo_sent > last + reo) {
              ++counters.ds_resend_echo;
              due = false;
            } else if (sd.last_ack_rx >= last + overdue) {
              ++counters.ds_resend_overdue;
              due = false;
            } else if (now >= last + rto * back) {
              ++counters.ds_resend_timer;
              due = false;
            } else if (sd.gap_kick && kicked < kick_max) {
              ++kicked;
              ++counters.ds_resend_gap;
              due = false;
            } else {
              next_timer = std::min(next_timer, last + rto * back);
            }
          }
          if (due) {
            if (n < first_kept) {
              overrun = true;
              break;
            }
            const RingSet& rs = ds.ring[static_cast<size_t>(n - first_kept)];
            OutItem it;
            it.bytes = rs.framed;
            it.prio = prio::F;
            it.key = SET_KEY | n;
            it.origin_us = *due ? rs.origin : 0;
            items.push_back(std::move(it));
            set_keys.emplace_back(n, *due);
            ++count;
          }
        }
        ++n;
      }
      if (do_scan) {
        // sets just (re)sent get a timer at now + rto
        if (count > 0) next_timer = std::min(next_timer, now + rto);
        sd.scan_needed = overrun || n < next_n;
        sd.next_scan_us = next_timer;
        if (!sd.scan_needed) sd.gap_kick = false;
      }
      // proactive redundancy: older unacked sets ride along (M8: with the fill, every datagram that carries a set,
      // new or resent, is filled)
      bool any_new = false;
      for (const auto& x : set_keys) any_new = any_new || x.second;
      const bool carries = cfg.set_fill ? !set_keys.empty() : any_new;
      if (carries && (cfg.set_redundancy > 1 || cfg.set_fill)) {
        const uint64_t lo = std::max(sd.ack_next, sd.k);
        // an unacked, un-SACKed set already sent (at least `min_age` ago) and still in the ring: its last tx
        auto cand = [&](uint64_t m, uint64_t min_age) -> std::optional<uint64_t> {
          if (m < first_kept) return std::nullopt;
          for (const auto& x : set_keys)
            if (x.first == m) return std::nullopt;
          if (is_sacked(m)) return std::nullopt;
          auto tx = sd.tx.find(m);
          if (tx != sd.tx.end() && now >= tx->second.first + min_age) return tx->second.first;
          return std::nullopt;
        };
        size_t extra = 0;
        uint64_t m = next_n;
        while (m > lo && extra + 1 < cfg.set_redundancy) {
          --m;
          if (cand(m, cfg.link.frame_us / 2)) {
            OutItem it;
            it.bytes = ds.ring[static_cast<size_t>(m - first_kept)].framed;
            it.prio = prio::REDUNDANT;
            it.key = SET_KEY | m;
            items.push_back(std::move(it));
            redundant.emplace_back(m, false);
            ++extra;
          }
        }
        // M8 fill: the remaining unacked sets below the newest ones, least recently transmitted first
        if (cfg.set_fill && m > lo) {
          std::vector<std::pair<uint64_t, uint64_t>> fill;
          for (uint64_t x = lo; x < m; ++x)
            if (auto last = cand(x, 0)) fill.emplace_back(*last, x);
          std::sort(fill.begin(), fill.end());
          for (size_t k = 0; k < fill.size() && k < SET_FILL_MAX; ++k) {
            const uint64_t x = fill[k].second;
            OutItem it;
            it.bytes = ds.ring[static_cast<size_t>(x - first_kept)].framed;
            it.prio = prio::REDUNDANT;
            it.key = SET_KEY | x;
            items.push_back(std::move(it));
            redundant.emplace_back(x, true);
          }
        }
      }
      // The input ack is not latency critical: it rides along with sets or other traffic, and only forces its own
      // datagram after 50 ms.
      if (sd.input_ack_dirty || count > 0) {
        const uint64_t next = ds.seq->input_ack(sd.aid).value_or(0);
        const bool forced = count > 0 || now >= sd.input_ack_since + 50000;
        DsAck ack;
        ack.ds_epoch = sd.epoch;
        ack.next = static_cast<uint32_t>(next);
        ack.sack = 0;
        OutItem it;
        it.bytes = encode_framed(std::nullopt, ack);
        it.prio = forced ? prio::F : prio::REDUNDANT;
        it.key = INPUT_ACK_KEY;
        items.push_back(std::move(it));
        if (forced) {
          sd.input_ack_dirty = false;
        } else {
          input_ack_opportunistic = true;
        }
      }
    }
  }
  // M6 fix: resend a drained (gracefully closed) session's sets up to its final set until the child acks them all or
  // the drain expires
  std::vector<uint64_t> drain_keys;
  std::optional<bool> drain_end;
  if (s.ds) {
    if (s.ds_drain) drain_end = false;  // a newer session replaced it
  } else if (s.ds_drain) {
    DsDrain& dr = *s.ds_drain;
    const RoomDs* ring = (room && room->ds_drain && room->ds_drain->epoch == dr.sd.epoch) ? &*room->ds_drain : nullptr;
    if (!ring) {
      drain_end = false;
    } else if (dr.sd.ack_next > dr.final_n) {
      drain_end = true;
    } else if (now >= dr.until) {
      drain_end = false;
    } else if (dr.sd.scan_needed || now >= dr.sd.next_scan_us) {
      SessDs& sd = dr.sd;
      const uint64_t srtt = s.link->rtt.srtt_us();
      const uint64_t reo = std::max<uint64_t>(srtt / 4, 2000);
      const uint64_t rto = std::max<uint64_t>(2 * srtt, cfg.link.rto_min_us);
      const uint64_t fr = cfg.link.frame_us;
      const uint64_t overdue = srtt + std::max<uint64_t>(4 * s.link->rtt.rttvar_us(), fr) + fr;
      const uint64_t first_kept = ring->ring.empty() ? UINT64_MAX : ring->ring.front().n;
      uint64_t next_timer = dr.until;
      uint64_t n = std::max(sd.ack_next, sd.k);
      while (n <= dr.final_n && drain_keys.size() < cfg.max_sets_per_flush) {
        const bool sacked =
            n > sd.ack_next && n - sd.ack_next - 1 < 32 && ((sd.ack_sack >> (n - sd.ack_next - 1)) & 1) == 1;
        bool due = false;
        if (!sacked) {
          auto tx = sd.tx.find(n);
          if (tx == sd.tx.end()) {
            due = true;
          } else {
            const uint64_t last = tx->second.first;
            const uint32_t cnt = tx->second.second;
            const uint64_t back = 1ull << std::min<uint32_t>(cnt > 0 ? cnt - 1 : 0, cfg.ds_backoff_max_shift);
            if (sd.last_echo_sent > last + reo || sd.last_ack_rx >= last + overdue || now >= last + rto * back) {
              due = true;
            } else {
              next_timer = std::min(next_timer, last + rto * back);
            }
          }
        }
        if (due) {
          if (n < first_kept || static_cast<size_t>(n - first_kept) >= ring->ring.size()) {
            drain_end = false;  // no longer in the ring
            break;
          }
          OutItem it;
          it.bytes = ring->ring[static_cast<size_t>(n - first_kept)].framed;
          it.prio = prio::F;
          it.key = SET_KEY | n;
          items.push_back(std::move(it));
          drain_keys.push_back(n);
        }
        ++n;
      }
      if (!drain_keys.empty()) next_timer = std::min(next_timer, now + rto);
      sd.scan_needed = n <= dr.final_n && !drain_end.has_value();
      sd.next_scan_us = next_timer;
    }
  }
  if (drain_end) {
    s.ds_drain.reset();
    drain_keys.clear();
    if (*drain_end) {
      ++counters.ds_drains_done;
    } else {
      ++counters.ds_drains_expired;
    }
  }
  if (items.empty() && !s.link->wants_flush(now)) return overrun;
  // The parent's downlink carries one WM_REPLY per associated child per round, so its datagram budget scales with
  // the number of children: 4 + 4 * children per frame (README "Budget").
  if (s.role == role::PARENT) {
    uint64_t kids = 0;
    if (room)
      for (const auto& a : room->assoc) kids += a ? 1 : 0;
    s.link->cfg.budget_per_frame = cfg.link.budget_per_frame * (1 + kids);
  }
  std::optional<size_t> cap;
  if (!s.path.validated) {
    const uint64_t allowed3 = s.path.bytes_in > UINT64_MAX / 3 ? UINT64_MAX : s.path.bytes_in * 3;
    cap = static_cast<size_t>(sat_sub(allowed3, s.path.bytes_out));
  }
  // Owner items (beacons, STATS, echo replies, control records) that the frame budget or the amplification cap defers
  // are kept for the next flush instead of being dropped (M3a fix round 1); at most KEEP_ITEMS_MAX wait.
  constexpr uint64_t REQUEUE_KEY = 1ull << 61;
  constexpr size_t KEEP_ITEMS_MAX = 64;
  std::vector<std::pair<uint64_t, OutItem>> keep;
  for (size_t i = 0; i < items.size(); ++i) {
    OutItem& it = items[i];
    if (it.key == 0 && it.prio < prio::REDUNDANT) {
      it.key = REQUEUE_KEY | i;
      keep.emplace_back(it.key, it);
    }
  }
  BuildResult res = s.link->build(now, items, false, cap);
  auto unsent = [&](uint64_t k) { return std::find(res.unsent_keys.begin(), res.unsent_keys.end(), k) != res.unsent_keys.end(); };
  if (!res.unsent_keys.empty() && cap) ++counters.amp_limited;
  for (auto& [k, it] : keep) {
    if (unsent(k)) {
      it.key = 0;
      if (s.items.size() >= KEEP_ITEMS_MAX) {
        ++counters.items_dropped;
        continue;
      }
      ++counters.items_kept;
      s.items.push_back(std::move(it));
    }
  }
  if (s.ds) {
    SessDs& sd = *s.ds;
    for (const auto& [n, first] : set_keys) {
      if (unsent(SET_KEY | n)) {
        sd.scan_needed = true;
        continue;
      }
      sd.last_set_tx_us = now;
      auto ins = sd.tx.emplace(n, std::make_pair(now, 0u));
      ins.first->second.first = now;
      ++ins.first->second.second;
      if (first) {
        ++counters.ds_sets_sent;
      } else {
        ++counters.ds_sets_resent;
      }
    }
    if (input_ack_opportunistic && !unsent(INPUT_ACK_KEY)) sd.input_ack_dirty = false;
    for (const auto& [n, fill] : redundant) {
      if (unsent(SET_KEY | n)) continue;
      auto tx = sd.tx.find(n);
      if (tx != sd.tx.end()) tx->second.first = now;
      ++counters.ds_sets_redundant;
      if (fill) ++counters.ds_sets_fill;
    }
  }
  if (s.ds_drain) {
    for (uint64_t n : drain_keys) {
      if (unsent(SET_KEY | n)) {
        s.ds_drain->sd.scan_needed = true;
        continue;
      }
      auto ins = s.ds_drain->sd.tx.emplace(n, std::make_pair(now, 0u));
      const bool first = ins.first->second.second == 0;
      ins.first->second.first = now;
      ++ins.first->second.second;
      if (!first) ++counters.ds_drain_resent;
    }
  }
  for (auto& d : res.datagrams) {
    if (!s.path.validated) s.path.bytes_out += d.bytes.size();
    ++counters.tx_dgrams;
    counters.tx_bytes += d.bytes.size();
    out_.push_back({s.addr.ip, s.addr.port, std::move(d.bytes), d.origin_us});
  }
  return overrun;
}

}  // namespace lansrv
