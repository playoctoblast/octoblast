// app20/lansrv/src/dsseq_late.cpp -- 3.6 C-LAN-GEC (owner decision P6, H-094): B15 late fill, the sequencer side.
//
// Port, decision for decision, of net/blt2-net/src/dsseq_late.rs at v36/int a142996a (C-DOKUNMA's P5 rule included). The
// hooks in dsseq.cpp are one line each and do nothing while late fill is off (enable_late() never called: the relay's
// `--late-fill off`, the default of blt2-lansrv). Summary of the rules (the Rust module doc has the full text):
//   * close_late(): the members still missing in set n get a substitute built from the station's newest real record
//     received (late ones included): its TP block and flag2, its keys (mask 0x2FFF), flag 0x08 | its bit 0, the RNG word of
//     a real record of the same set, no message. Refused (the set waits) when no real input of set n is there, a real
//     record of the set carries a message or a start barrier (flag bits 1 / 2), a missing station has sent no record yet,
//     its newest record carries bit 1 / bit 2 (C-DOKUNMA: a touching one is repeated), or its newest real input is more
//     than `stale` inputs older than the one replaced;
//   * late inputs: the real input of a substituted index is accepted as late (its hash replaces the substitute's for the
//     I3 check of a re-send), becomes the station's newest, and its hidden presses are carried; the input ack stops at the
//     oldest substituted index whose real input has not arrived;
//   * carry (Carry::Full): a pending press is OR-ed into the station's next record when that record's previous one showed
//     the key up; a key shown held gets a one-record release, then the press. Statues never carry;
//   * V22 party: a substituted owner's driven members get the owner's newest PARTY keys; late PARTY keys carry per virtual
//     station.
// Drift contract: vectors/dsseq_late.txt (gen dsseq_vec.rs gen_late), replayed by ctest lansrv_dsseq.
#include <algorithm>

#include "dsseq.h"
#include "rng.h"

namespace lansrv {

namespace {
uint16_t keys_of(const uint8_t* r, size_t n) {
  if (n < K1_RECORD_LEN) return 0;
  return static_cast<uint16_t>((r[0x08] | (r[0x09] << 8)) & PARTY_KEY_MASK);
}

uint32_t popcount16(uint16_t v) {
  uint32_t c = 0;
  for (; v; v &= static_cast<uint16_t>(v - 1)) ++c;
  return c;
}
}  // namespace

const char* late_refusal_name(LateRefusal r) {
  switch (r) {
    case LateRefusal::Ok: return "ok";
    case LateRefusal::Off: return "off";
    case LateRefusal::Halted: return "halted";
    case LateRefusal::Shape: return "shape";
    case LateRefusal::Complete: return "complete";
    case LateRefusal::NoRealInput: return "no_input";
    case LateRefusal::SetBusy: return "set_busy";
    case LateRefusal::NoRecord: return "no_record";
    case LateRefusal::NotIdle: return "not_idle";
    case LateRefusal::Stale: return "stale";
  }
  return "?";
}

bool late_idle(const uint8_t* r, size_t len) {
  if (len < K1_RECORD_LEN) return false;
  return (r[0x0A] & 0x06) == 0;
}

std::vector<uint8_t> late_substitute(const std::vector<uint8_t>& last, const uint8_t* seed, size_t seed_len) {
  std::vector<uint8_t> r(K1_RECORD_LEN, 0);
  if (last.size() < K1_RECORD_LEN || seed_len < 4) return r;
  std::copy(last.begin(), last.begin() + 8, r.begin());
  const uint16_t k = static_cast<uint16_t>((last[0x08] | (last[0x09] << 8)) & PARTY_KEY_MASK);
  r[0x08] = static_cast<uint8_t>(k & 0xFF);
  r[0x09] = static_cast<uint8_t>(k >> 8);
  r[0x0A] = static_cast<uint8_t>(0x08 | (last[0x0A] & 0x01));
  r[0x0B] = last[0x0B];
  std::copy(seed, seed + 4, r.begin() + 0x0C);
  return r;
}

uint16_t carry_full(uint16_t base, uint16_t last, uint16_t* pending) {
  uint16_t k = static_cast<uint16_t>(base | (*pending & ~last));
  const uint16_t hold = static_cast<uint16_t>(*pending & last);
  k = static_cast<uint16_t>(k & ~hold);
  *pending = hold;
  *pending = static_cast<uint16_t>(*pending & ~(k & ~last));
  return k;
}

// ------------------------------------------------------------------ LateMember / LateFill

uint16_t Sequencer::LateMember::shown_press(uint64_t i) const {
  auto at_it = comp_keys.find(i);
  const uint16_t at = at_it == comp_keys.end() ? 0 : at_it->second;
  uint16_t before = 0;
  if (i > 0) {
    auto b = comp_keys.find(i - 1);
    if (b != comp_keys.end()) before = b->second;
  }
  return static_cast<uint16_t>(at & ~before);
}

void Sequencer::LateMember::prune(uint64_t i) {
  // the same horizon as the I3 hashes (`recent`, RESEND_WINDOW)
  const uint64_t keep = i > RESEND_WINDOW - 1 ? i - (RESEND_WINDOW - 1) : 0;
  subst.erase(subst.begin(), subst.lower_bound(keep));
  comp_keys.erase(comp_keys.begin(), comp_keys.lower_bound(keep));
  real_keys.erase(real_keys.begin(), real_keys.lower_bound(keep));
}

void Sequencer::LateFill::reset(uint8_t aid) {
  if (aid >= 8) return;
  m[aid] = LateMember{};
  party_real[aid].clear();
  party_newest[aid].reset();
}

uint64_t Sequencer::LateFill::ack(uint8_t aid, uint64_t recv_next) const {
  for (const auto& [i, got] : m[aid].subst)
    if (!got) return std::min(i, recv_next);
  return recv_next;
}

void Sequencer::LateFill::learn(uint8_t aid, uint64_t i, const uint8_t* d, size_t n) {
  LateMember& lm = m[aid];
  lm.real_keys[i] = keys_of(d, n);   // BTreeMap::insert overwrites
  if (!lm.newest || i > lm.newest->first) lm.newest = std::make_pair(i, std::vector<uint8_t>(d, d + n));
}

bool Sequencer::LateFill::take_late(uint8_t aid, uint64_t i, const uint8_t* d, size_t n,
                                    std::deque<std::pair<uint64_t, uint64_t>>* recent) {
  LateMember& lm = m[aid];
  auto s = lm.subst.find(i);
  if (s == lm.subst.end() || s->second) return false;
  s->second = true;
  for (auto& e : *recent) {
    if (e.first == i) {
      e.second = hash64(d, n);
      break;
    }
  }
  const uint16_t k = keys_of(d, n);
  bool known = false;
  if (i > 0) {
    auto p = lm.real_keys.find(i - 1);
    if (p != lm.real_keys.end()) {
      lm.pending = static_cast<uint16_t>(lm.pending | (k & ~p->second & ~lm.shown_press(i)));
      known = true;
    }
  }
  if (!known) ++stats.carry_unknown;
  lm.real_keys[i] = k;
  if (!lm.newest || i > lm.newest->first) lm.newest = std::make_pair(i, std::vector<uint8_t>(d, d + n));
  ++lm.stats.late_inputs;
  ++stats.late_inputs;
  return true;
}

std::vector<uint8_t> Sequencer::LateFill::compose_record(uint8_t aid, uint64_t i, std::vector<uint8_t> d, bool carry) {
  LateMember& lm = m[aid];
  if (d.size() >= K1_RECORD_LEN) {
    const uint16_t raw = static_cast<uint16_t>(d[0x08] | (d[0x09] << 8));
    const uint16_t base = static_cast<uint16_t>(raw & PARTY_KEY_MASK);
    uint16_t k = base;
    if (carry) {
      k = carry_full(base, lm.last_keys, &lm.pending);
    } else {
      lm.pending = 0;
    }
    if (k != base) {
      const uint64_t added = popcount16(static_cast<uint16_t>(k & ~base));
      lm.stats.carried += added;
      stats.carried += added;
      const uint16_t out = static_cast<uint16_t>((raw & ~PARTY_KEY_MASK) | k);
      d[0x08] = static_cast<uint8_t>(out & 0xFF);
      d[0x09] = static_cast<uint8_t>(out >> 8);
    }
    lm.last_keys = k;
    lm.comp_keys[i] = k;
  }
  if (lm.subst.count(i)) {
    ++lm.stats.run;
    lm.stats.run_max = std::max(lm.stats.run_max, lm.stats.run);
  } else {
    lm.stats.run = 0;
  }
  lm.prune(i);
  return d;
}

void Sequencer::LateFill::party_learn(uint8_t owner, uint64_t i, const std::vector<uint16_t>& k) {
  auto& pr = party_real[owner];
  pr[i] = k;
  const uint64_t keep = i > RESEND_WINDOW - 1 ? i - (RESEND_WINDOW - 1) : 0;
  pr.erase(pr.begin(), pr.lower_bound(keep));
  if (!party_newest[owner] || i > party_newest[owner]->first) party_newest[owner] = std::make_pair(i, k);
}

bool Sequencer::LateFill::awaiting(uint8_t owner, uint64_t i) const {
  auto s = m[owner].subst.find(i);
  return s != m[owner].subst.end() && !s->second;
}

std::vector<uint16_t> Sequencer::LateFill::party_fresh(uint8_t owner, size_t nv) const {
  std::vector<uint16_t> out(nv, 0);
  if (party_newest[owner]) {
    const auto& k = party_newest[owner]->second;
    for (size_t v = 0; v < nv; ++v) out[v] = v < k.size() ? k[v] : 0;
  }
  return out;
}

void Sequencer::LateFill::party_late(uint8_t owner, uint64_t i, const std::vector<uint16_t>& k,
                                     const std::vector<std::tuple<uint8_t, uint8_t, uint64_t>>& driven) {
  const std::vector<uint16_t>* prev = nullptr;
  std::vector<uint16_t> prev_copy;
  if (i > 0) {
    auto p = party_real[owner].find(i - 1);
    if (p != party_real[owner].end()) {
      prev_copy = p->second;
      prev = &prev_copy;
    }
  }
  if (prev) {
    for (const auto& [a, v, di] : driven) {
      const uint16_t kv = static_cast<uint16_t>((v < k.size() ? k[v] : 0) & PARTY_KEY_MASK);
      const uint16_t pv = static_cast<uint16_t>((v < prev->size() ? (*prev)[v] : 0) & PARTY_KEY_MASK);
      LateMember& lm = m[a];
      lm.pending = static_cast<uint16_t>(lm.pending | (kv & ~pv & ~lm.shown_press(di)));
    }
  } else if (!driven.empty()) {
    ++stats.carry_unknown;
  }
  party_learn(owner, i, k);
}

void Sequencer::LateFill::note_driven_subst(uint8_t aid, uint64_t i) {
  LateMember& lm = m[aid];
  lm.subst[i] = true;
  ++lm.stats.substituted;
}

// ------------------------------------------------------------------ Sequencer

void Sequencer::enable_late(uint64_t stale) {
  late_ = std::make_unique<LateFill>();
  late_->stale = stale;
}

const LateStats* Sequencer::late_stats() const { return late_ ? &late_->stats : nullptr; }

const LateMemberStats* Sequencer::late_member(uint8_t aid) const {
  if (!late_ || aid >= 8) return nullptr;
  return &late_->m[aid].stats;
}

LateRefusal Sequencer::close_late(std::vector<ComposedSet>* out, uint32_t* count) {
  if (count) *count = 0;
  if (!late_) return LateRefusal::Off;
  const uint64_t stale = late_->stale;
  if (halted_) return LateRefusal::Halted;
  if (data_len != K1_RECORD_LEN) return LateRefusal::Shape;
  const uint64_t n = next_n_;
  bool any_statue = false, any_driven = false;
  for (const auto& m : members_) {
    if (m && m->statue) any_statue = true;
    if (m && m->driven) any_driven = true;
  }
  if (any_statue) fill_statues(n);
  if (any_driven) fill_driven(n);
  std::vector<std::pair<uint8_t, uint64_t>> missing;
  std::optional<std::array<uint8_t, 4>> seed;
  bool busy = false;
  for (uint8_t a = 0; a < 8; ++a) {
    const auto& mo = members_[a];
    if (!mo) continue;
    const MemberDs& m = *mo;
    if (m.j > n) continue;
    const uint64_t i = n - m.j;
    const bool real = !m.statue && !m.driven;
    auto it = m.pending.find(i);
    if (it != m.pending.end()) {
      if (real) {
        const std::vector<uint8_t>& d = it->second;
        if (!seed) {
          std::array<uint8_t, 4> s{};
          std::copy(d.begin() + 0x0C, d.begin() + 0x10, s.begin());
          seed = s;
        }
        if (d[0x0A] & 0x06) busy = true;
      }
    } else if (real) {
      missing.emplace_back(a, i);
    }
    // a statue's or a driven member's record waits for its source (the lead) or its owner: filled once those are in
  }
  if (missing.empty()) {
    std::vector<ComposedSet> made;
    compose(&made);
    if (made.empty()) return LateRefusal::Complete;
    out->insert(out->end(), std::make_move_iterator(made.begin()), std::make_move_iterator(made.end()));
    return LateRefusal::Ok;
  }
  if (!seed) return LateRefusal::NoRealInput;
  if (busy) return LateRefusal::SetBusy;
  for (const auto& [a, i] : missing) {
    const LateMember& lm = late_->m[a];
    if (!lm.newest) return LateRefusal::NoRecord;
    if (!late_idle(lm.newest->second.data(), lm.newest->second.size())) return LateRefusal::NotIdle;
    const uint64_t ni = lm.newest->first;
    if ((i > ni ? i - ni : 0) > stale) return LateRefusal::Stale;
  }
  const uint32_t cnt = static_cast<uint32_t>(missing.size());
  for (const auto& [a, i] : missing) {
    std::vector<uint8_t> rec;
    {
      LateMember& lm = late_->m[a];
      const uint64_t ni = lm.newest->first;
      const size_t age = static_cast<size_t>(std::min<uint64_t>(i > ni ? i - ni : 0, LATE_AGE_BUCKETS - 1));
      rec = late_substitute(lm.newest->second, seed->data(), seed->size());
      lm.subst[i] = false;
      ++lm.stats.substituted;
      if (lm.stats.age_hist[age] != UINT32_MAX) ++lm.stats.age_hist[age];
      ++late_->stats.substituted;
    }
    {
      MemberDs& m = *members_[a];
      m.pending[i] = std::move(rec);
      while (m.pending.count(m.recv_next)) ++m.recv_next;
    }
    // V22: a substituted owner's driven members take its newest keys
    if (party_[a]) late_fix_party(a, i, n);
  }
  std::vector<ComposedSet> made;
  compose(&made);
  if (!made.empty()) ++late_->stats.sets_filled;
  out->insert(out->end(), std::make_move_iterator(made.begin()), std::make_move_iterator(made.end()));
  if (count) *count = cnt;
  return LateRefusal::Ok;
}

void Sequencer::late_fix_party(uint8_t owner, uint64_t i, uint64_t n) {
  std::vector<std::pair<uint8_t, uint64_t>> driven;
  for (uint8_t a = 1; a < 8; ++a) {
    const auto& m = members_[a];
    if (m && m->driven && m->driven->first == owner && m->j <= n) driven.emplace_back(a, n - m->j);
  }
  if (!party_[owner]) return;
  PartyOwner& p = *party_[owner];
  const size_t nv = p.nv;
  std::vector<uint16_t> k;
  auto it = p.keys.find(i);
  if (it != p.keys.end()) {
    k = std::move(it->second);
    p.keys.erase(it);
  } else {
    k = late_ ? late_->party_fresh(owner, nv) : std::vector<uint16_t>(nv, 0);
  }
  p.fixed[i] = std::move(k);
  if (late_)
    for (const auto& [a, di] : driven) late_->note_driven_subst(a, di);
}

void Sequencer::late_party_keys(uint8_t owner, const std::vector<std::pair<uint64_t, std::vector<uint16_t>>>& taken,
                                const std::vector<std::pair<uint64_t, std::vector<uint16_t>>>& late) {
  if (!late_) return;
  std::optional<uint64_t> jo;
  if (owner < 8 && members_[owner]) jo = members_[owner]->j;
  for (const auto& [i, k] : taken) late_->party_learn(owner, i, k);
  for (const auto& [i, k] : late) {
    if (!late_->awaiting(owner, i)) continue;
    if (!jo) continue;
    const uint64_t n = *jo + i;
    std::vector<std::tuple<uint8_t, uint8_t, uint64_t>> driven;
    for (uint8_t a = 1; a < 8; ++a) {
      const auto& m = members_[a];
      if (!m || !m->driven) continue;
      if (m->driven->first == owner && m->j <= n) driven.emplace_back(a, m->driven->second, n - m->j);
    }
    late_->party_late(owner, i, k, driven);
  }
}

}  // namespace lansrv
