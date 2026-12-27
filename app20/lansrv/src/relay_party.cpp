// app20/lansrv/src/relay_party.cpp -- see relay_core.h / vstation.h: the relay glue of V22 online party (vstation.rs
// `impl Relay`): ASSOC_REQ through the association broker, ASSOC_RESP / DISASSOC / WM_ROUND for its aid to the
// machine, replies on the K1 ghost path, DataSharing late join as a member driven by its owner (Sequencer::
// set_driven), K1 for a whole device, STATS mirrored from the owner.
#include <algorithm>
#include <cstdio>

#include "relay_core.h"

namespace lansrv {

using namespace wmnet;

void Relay::set_virtuals_at(uint64_t now, uint32_t room, const std::vector<VirtualSpec>& specs_in) {
  (void)now;
  auto rit = rooms_.find(room);
  if (!cfg.party || rit == rooms_.end()) return;
  std::vector<VirtualSpec> specs;
  for (const auto& s : specs_in) {
    if (s.slot > MAX_SLOT || s.owner_slot > MAX_SLOT || s.slot == s.owner_slot) continue;
    if (rit->second.slot_role[s.slot]) continue;
    if (!rit->second.slot_role[s.owner_slot]) continue;
    specs.push_back(s);
  }
  if (specs.empty()) {
    party_.erase(room);
    return;
  }
  PartyRoom pr(specs);
  ++counters.party.rooms;
  counters.party.virtuals += pr.stations.size();
  std::string list;
  for (const auto& s : pr.stations)
    list += (list.empty() ? "" : " ") + std::to_string(s.spec.slot) + "<-" + std::to_string(s.spec.owner_slot);
  std::fprintf(stderr, "[relay] room %u party: virtual stations (slot<-owner) %s\n", room, list.c_str());
  party_.erase(room);
  party_.emplace(room, std::move(pr));
}

bool Relay::party_is_virtual(uint32_t room, uint8_t slot) const {
  auto it = party_.find(room);
  return it != party_.end() && it->second.is_virtual(slot);
}

void Relay::party_close_room(uint32_t room) { party_.erase(room); }

std::vector<PartySnap> Relay::party_snap(uint32_t room) const {
  std::vector<PartySnap> v;
  auto it = party_.find(room);
  if (it == party_.end()) return v;
  auto rit = rooms_.find(room);
  for (const auto& s : it->second.stations) {
    PartySnap x;
    x.slot = s.spec.slot;
    x.owner_slot = s.spec.owner_slot;
    x.state = PartyRoom::st_name(s.st);
    if (rit != rooms_.end()) {
      for (uint8_t a = 1; a <= MAX_AID; ++a) {
        if (rit->second.assoc[a] && rit->second.assoc[a]->slot == s.spec.slot) {
          x.aid = a;
          break;
        }
      }
    }
    x.mb_done = s.mb_done;
    x.c = s.c;
    v.push_back(std::move(x));
  }
  return v;
}

void Relay::party_parent_state(uint64_t now, uint32_t room, const ParentState& p) {
  auto it = party_.find(room);
  if (it != party_.end()) it->second.on_parent_state(now, p);
}

void Relay::party_beacon(uint32_t room, const Beacon& b) {
  auto it = party_.find(room);
  if (it != party_.end()) it->second.on_beacon(b);
}

// The relay refused a virtual station's request (STALE, TIMEOUT, NO_PARENT, REFUSED).
void Relay::party_assoc_fail(uint64_t now, uint32_t room, uint8_t slot, uint16_t req_id, uint32_t bss, uint8_t result) {
  AssocResp r;
  r.bss_epoch = bss;
  r.assoc_epoch = 0;
  r.req_id = req_id;
  r.child_slot = slot;
  r.result = result;
  r.aid = 0;
  auto it = party_.find(room);
  if (it != party_.end()) {
    ++counters.assoc_fail;
    ++counters.party.assoc_refused;
    it->second.on_assoc_resp(now, r);
  }
}

// The parent's ASSOC_RESP for a virtual slot (its pending request was found and the bss matches): the association
// as for a real child, then the DataSharing late join as a member driven by its owner.
void Relay::party_assoc_resp(uint64_t now, uint64_t psid, uint32_t room_id, const AssocResp& a) {
  const uint32_t bss = rooms_.at(room_id).bss_epoch;
  if (a.result != assoc_result::OK) {
    ++counters.assoc_fail;
    ++counters.party.assoc_refused;
    auto it = party_.find(room_id);
    if (it != party_.end()) it->second.on_assoc_resp(now, a);
    return;
  }
  const bool ok = a.aid >= 1 && a.aid <= MAX_AID && !rooms_.at(room_id).assoc[a.aid];
  if (!ok) {
    violation(now, psid, "ASSOC_RESP aid invalid or in use");
    party_assoc_fail(now, room_id, a.child_slot, a.req_id, bss, assoc_result::REFUSED);
    disassoc_unclaimed_ok(now, psid, room_id, a);
    return;
  }
  bool applied = false;
  {
    auto it = party_.find(room_id);
    if (it != party_.end()) applied = it->second.on_assoc_resp(now, a);
  }
  if (!applied) {
    // the station gave the request up meanwhile: as an unclaimed OK
    ++counters.assoc_resp_unclaimed;
    Disassoc d;
    d.bss_epoch = a.bss_epoch;
    d.assoc_epoch = a.assoc_epoch;
    d.aid = a.aid;
    d.origin = disassoc_origin::RELAY_TIMEOUT;
    d.reason = 3;
    d.child_slot = a.child_slot;
    queue_r(now, psid, d, 0, true, now);
    return;
  }
  {
    Room& room = rooms_.at(room_id);
    Assoc x;
    x.slot = a.child_slot;
    x.assoc_epoch = a.assoc_epoch;
    room.assoc[a.aid] = x;
    room.slot_aid[a.child_slot & 7] = a.aid;
  }
  ++counters.assoc_ok;
  ++counters.party.assoc_ok;
  party_ds_join_virtual(now, room_id, a.child_slot, a.aid);
}

// The owner aid of a virtual slot's owner in this room (NO_AID when the owner has no association), its key index and
// its virtual count.
std::optional<std::tuple<uint8_t, uint8_t, uint8_t>> Relay::party_owner_aid(uint32_t room_id, uint8_t vslot) const {
  auto it = party_.find(room_id);
  if (it == party_.end()) return std::nullopt;
  auto key = it->second.key_of(vslot);
  if (!key) return std::nullopt;
  const uint8_t owner = key->first, idx = key->second;
  const uint8_t nv = static_cast<uint8_t>(it->second.virtuals_of(owner).size());
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) return std::nullopt;
  const Room& room = rit->second;
  uint8_t oaid = NO_AID;
  if (room.slot_role[owner] && *room.slot_role[owner] == role::PARENT) {
    oaid = 0;
  } else if (room.slot_aid[owner]) {
    oaid = *room.slot_aid[owner];
  }
  return std::make_tuple(oaid, idx, nv);
}

// A virtual station associated while DataSharing runs: late join, driven by its owner (no session, no DS_OPEN).
void Relay::party_ds_join_virtual(uint64_t now, uint32_t room_id, uint8_t vslot, uint8_t aid) {
  auto o = party_owner_aid(room_id, vslot);
  if (!o) return;
  const auto [oaid, idx, nv] = *o;
  std::optional<SeqError> res;
  std::vector<ComposedSet> sets;
  {
    Room& room = rooms_.at(room_id);
    if (!room.ds) return;
    RoomDs& ds = *room.ds;
    if (!(ds.aid_bitmap & (1u << aid)) || ds.seq->is_halted()) return;
    uint64_t k = 0, j = 0;
    if (ds.seq->join(aid, &k, &j) == SeqError::Ok) {
      if (oaid != NO_AID) ds.seq->set_party_owner(oaid, nv);
      res = ds.seq->set_driven(aid, oaid, idx, &sets);
      if (*res == SeqError::Ok)
        for (const auto& set : sets) push_ring(ds, set, now);
    }
  }
  if (!res) return;
  if (*res == SeqError::Ok) {
    ++counters.ds_late_joins;
    ++counters.party.ds_driven;
    counters.ds_sets_composed += sets.size();
    scan_all(room_id);
  } else {
    // not a BLT2 record: the member stays, and halts the session the first time it would be due (never a partial set)
    ++counters.party.driven_fallback;
    std::fprintf(stderr, "[relay] room %u party: virtual slot %u (aid %u) cannot be driven (%s)\n", room_id,
                 unsigned(vslot), unsigned(aid), seq_error_name(*res));
    Room& room = rooms_.at(room_id);
    if (room.ds) room.ds->seq->leave(aid);
  }
}

// DS_OPEN of the parent: the virtual stations associated now are members from the open, driven by their owners.
std::vector<uint8_t> Relay::party_ds_open_members(uint32_t room_id, uint16_t bitmap) const {
  std::vector<uint8_t> v;
  auto it = party_.find(room_id);
  if (it == party_.end()) return v;
  const Room& room = rooms_.at(room_id);
  for (const auto& s : it->second.stations) {
    if (!room.slot_aid[s.spec.slot]) continue;
    const uint8_t a = *room.slot_aid[s.spec.slot];
    if (!(bitmap & (1u << a))) continue;
    if (!room.assoc[a] || room.assoc[a]->statue) continue;
    v.push_back(a);
  }
  return v;
}

// After the sequencer opened: register the owners, drive the virtual members. Returns the sets this composed.
std::vector<ComposedSet> Relay::party_ds_opened(uint32_t room_id, const std::vector<uint8_t>& virtual_aids) {
  std::vector<ComposedSet> out;
  auto it = party_.find(room_id);
  if (it == party_.end()) return out;
  std::vector<std::pair<uint8_t, uint8_t>> owners;
  {
    const Room& room = rooms_.at(room_id);
    for (const auto& s : it->second.stations) {
      const uint8_t o = s.spec.owner_slot;
      std::optional<uint8_t> oaid;
      if (room.slot_role[o] && *room.slot_role[o] == role::PARENT) {
        oaid = 0;
      } else {
        oaid = room.slot_aid[o];
      }
      if (oaid && std::none_of(owners.begin(), owners.end(), [&](const auto& x) { return x.first == *oaid; }))
        owners.emplace_back(*oaid, static_cast<uint8_t>(it->second.virtuals_of(o).size()));
    }
  }
  std::vector<std::tuple<uint8_t, uint8_t, uint8_t>> drive;
  {
    const Room& room = rooms_.at(room_id);
    for (uint8_t a : virtual_aids) {
      if (!room.assoc[a]) continue;
      if (auto o = party_owner_aid(room_id, room.assoc[a]->slot))
        drive.emplace_back(a, std::get<0>(*o), std::get<1>(*o));
    }
  }
  uint64_t fallback = 0, driven = 0;
  Room& room = rooms_.at(room_id);
  if (room.ds) {
    for (const auto& [a, nv] : owners) room.ds->seq->set_party_owner(a, nv);
    for (const auto& [a, o, i] : drive) {
      std::vector<ComposedSet> sets;
      if (room.ds->seq->set_driven(a, o, i, &sets) == SeqError::Ok) {
        ++driven;
        out.insert(out.end(), sets.begin(), sets.end());
      } else {
        ++fallback;
        room.ds->seq->leave(a);
      }
    }
  }
  counters.party.ds_driven += driven;
  counters.party.driven_fallback += fallback;
  return out;
}

// A late-joining real station that owns virtual stations: its keys are taken from now on.
void Relay::party_ds_join_owner(uint32_t room_id, uint8_t aid, uint8_t slot) {
  auto it = party_.find(room_id);
  const uint8_t nv = it == party_.end() ? 0 : static_cast<uint8_t>(it->second.virtuals_of(slot).size());
  if (nv == 0) return;
  Room& room = rooms_.at(room_id);
  if (room.ds) room.ds->seq->set_party_owner(aid, nv);
}

// PARTY_INPUT from session `sid`.
void Relay::party_input(uint64_t now, uint64_t sid, const PartyInput& p) {
  (void)now;
  const Session& s = sessions_.at(sid);
  const uint32_t room_id = s.room;
  const uint8_t slot = s.slot;
  auto it = party_.find(room_id);
  const uint8_t nv = it == party_.end() ? 0 : static_cast<uint8_t>(it->second.virtuals_of(slot).size());
  if (nv == 0) {
    ++counters.party.inputs_not_owner;
    return;
  }
  if (p.nv != nv) {
    ++counters.party.nv_mismatch;
    if (counters.party.nv_mismatch <= 4)
      std::fprintf(stderr, "[relay] room %u party: slot %u PARTY_INPUT nv %u (owner of %u): dropped\n", room_id,
                   unsigned(slot), unsigned(p.nv), unsigned(nv));
    return;
  }
  uint8_t aid = 0;
  {
    const Room& room = rooms_.at(room_id);
    if (room.ds && s.ds && room.ds->epoch == p.ds_epoch && s.ds->epoch == p.ds_epoch) {
      aid = s.ds->aid;
    } else {
      ++counters.party.inputs_stale;
      return;
    }
  }
  counters.party.inputs_rx += p.count;
  Room& room = rooms_.at(room_id);
  if (room.ds) {
    size_t took = 0;
    (void)room.ds->seq->add_party_keys(aid, p.first_i, p.nv, p.keys, &took);
  }
}

// The parent's own DISASSOC of a virtual slot (after the cleanup).
void Relay::party_parent_disassoc(uint64_t now, uint32_t room_id, uint8_t slot, const Disassoc& d) {
  auto it = party_.find(room_id);
  if (it != party_.end()) it->second.on_parent_disassoc(now, slot, d);
}

// Rounds for the virtual stations of `room_id` (aids `targets`, not statues): their replies go to the parent at once
// (the K1 ghost path), then the DISASSOCs of those that left.
void Relay::party_round(uint64_t now, uint64_t psid, uint32_t room_id, const WmRound& r,
                        const std::vector<std::tuple<uint8_t, uint32_t, uint8_t>>& targets) {
  std::vector<std::pair<uint8_t, Disassoc>> leaves;
  for (const auto& [aid, ae, slot] : targets) {
    auto it = party_.find(room_id);
    if (it == party_.end()) return;
    RoundOut out = it->second.on_round(now, slot, r);
    if (out.reply) {
      auto rit = rooms_.find(room_id);
      if (rit != rooms_.end() && rit->second.assoc[aid]) {
        Assoc& a = *rit->second.assoc[aid];
        ++a.rounds_out;
        ++a.replies_in;
        a.last_round_out = std::max(a.last_round_out, r.round);
        a.last_reply_round = r.round;
      }
      ++counters.party.replies;
      const uint64_t tag = (static_cast<uint64_t>(aid) << 32) | ae;
      WmReply w;
      w.bss_epoch = r.bss_epoch;
      w.assoc_epoch = ae;
      w.round = r.round;
      w.aid = aid;
      w.pkts = std::move(*out.reply);
      queue_r(now, psid, w, tag, false, now);
    }
    if (out.leave) leaves.emplace_back(slot, *out.leave);
  }
  for (const auto& [slot, d] : leaves) {
    ++counters.party.left;
    on_child_disassoc(now, room_id, slot, d);
  }
}

// The real station in `slot` lost its association (`statue`: as a K1 statue). Its virtual stations go with it:
// statues in the same step, else a native DISASSOC each.
void Relay::party_owner_gone(uint64_t now, uint32_t room_id, uint8_t slot, uint8_t origin, bool statue) {
  std::vector<uint8_t> vs;
  {
    auto it = party_.find(room_id);
    if (it == party_.end()) return;
    vs = it->second.virtuals_of(slot);
    if (vs.empty()) return;
  }
  ++counters.party.owner_left;
  std::vector<uint8_t> statues;
  if (statue) {
    for (uint8_t v : vs) {
      Room& room = rooms_.at(room_id);
      if (!room.slot_aid[v]) continue;
      const uint8_t aid = *room.slot_aid[v];
      const bool st = room.ds && room.ds->seq->is_statue(aid);
      if (!st) continue;
      room.pending.erase(std::remove_if(room.pending.begin(), room.pending.end(),
                                        [&](const PendingAssoc& p) { return p.child_slot == v; }),
                         room.pending.end());
      room.slot_aid[v].reset();
      if (room.assoc[aid]) room.assoc[aid]->statue = true;
      statues.push_back(v);
      ++counters.k1_statues;
      ++counters.party.statues;
      auto it = party_.find(room_id);
      if (it != party_.end()) it->second.set_statue(v);
    }
    std::string sl;
    for (uint8_t v : statues) sl += (sl.empty() ? "" : ", ") + std::to_string(v);
    std::fprintf(stderr, "[relay] room %u party: owner slot %u is a statue, with its virtual stations [%s]\n", room_id,
                 unsigned(slot), sl.c_str());
  }
  // the rest leave natively (outside a match, K1 off, or not a member)
  std::vector<Disassoc> leaves;
  {
    auto it = party_.find(room_id);
    if (it != party_.end()) leaves = it->second.owner_left(slot);
  }
  {
    auto rit = rooms_.find(room_id);
    if (rit != rooms_.end()) {
      for (uint8_t v : vs) {
        if (std::find(statues.begin(), statues.end(), v) != statues.end()) continue;
        auto& pend = rit->second.pending;
        pend.erase(std::remove_if(pend.begin(), pend.end(), [&](const PendingAssoc& p) { return p.child_slot == v; }),
                   pend.end());
      }
    }
  }
  std::vector<uint8_t> left;
  for (const auto& d : leaves) left.push_back(d.child_slot);
  for (const auto& d : leaves) {
    ++counters.party.left;
    on_child_disassoc(now, room_id, d.child_slot, d);
  }
  if (!left.empty()) {
    std::string ls;
    for (uint8_t v : left) ls += (ls.empty() ? "" : ", ") + std::to_string(v);
    std::fprintf(stderr, "[relay] room %u party: owner slot %u gone (origin %u): virtual stations [%s] leave\n", room_id,
                 unsigned(slot), unsigned(origin), ls.c_str());
  }
}

// Timers: once per frame each room's virtual stations may request an association through the broker (when their
// owner is ready).
void Relay::party_poll(uint64_t now) {
  std::vector<uint32_t> ids;
  for (const auto& [id, p] : party_) ids.push_back(id);
  for (uint32_t room_id : ids) {
    auto rit = rooms_.find(room_id);
    if (rit == rooms_.end()) continue;
    std::array<bool, 8> ready{};
    for (size_t s = 0; s < 8; ++s) {
      const Room& room = rit->second;
      if (!room.slot_role[s]) {
        ready[s] = false;
      } else if (*room.slot_role[s] == role::PARENT) {
        ready[s] = room.slot_session[s].has_value();
      } else {
        ready[s] = room.slot_session[s].has_value() && room.slot_aid[s].has_value();
      }
    }
    std::optional<AssocReq> req;
    {
      auto it = party_.find(room_id);
      if (it != party_.end()) req = it->second.poll(now, [&](uint8_t o) { return ready[o & 7]; });
    }
    if (req) {
      ++counters.party.assoc_req;
      const uint8_t slot = req->child_slot;
      AssocReq a = *req;
      a.child_slot = NO_SLOT;
      on_assoc_req(now, room_id, slot, a);
    }
  }
}

// STATS entries of the virtual stations: their aid, the owner's state.
void Relay::party_stats_entries(uint32_t room_id, std::vector<StatsEntry>* entries) const {
  auto it = party_.find(room_id);
  if (it == party_.end()) return;
  auto rit = rooms_.find(room_id);
  if (rit == rooms_.end()) return;
  const Room& room = rit->second;
  for (const auto& s : it->second.stations) {
    if (!room.slot_session[s.spec.owner_slot]) continue;
    auto o = sessions_.find(*room.slot_session[s.spec.owner_slot]);
    if (o == sessions_.end()) continue;
    StatsEntry e;
    e.slot = s.spec.slot;
    e.aid = room.slot_aid[s.spec.slot] ? *room.slot_aid[s.spec.slot] : NO_AID;
    e.flags = o->second.stalled ? 1 : 0;
    e.rtt_us = static_cast<uint32_t>(std::min<uint64_t>(o->second.link->rtt.srtt_us(), UINT32_MAX));
    entries->push_back(e);
  }
}

}  // namespace lansrv
