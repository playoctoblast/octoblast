// app20/lansrv/src/dsseq.cpp -- see dsseq.h (port of net/blt2-net/src/dsseq.rs, with stage 2's F2 host statue).
#include "dsseq.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "relay_link.h"  // DS_FRAME_HZ
#include "rng.h"

namespace lansrv {

const uint8_t K1_TP_RELEASED[8] = {0, 0, 0, 0, 0, 0, 3, 0};

std::vector<uint8_t> k1_statue_record(const std::vector<uint8_t>& host, bool released) {
  std::vector<uint8_t> r(K1_RECORD_LEN, 0);
  if (host.size() < K1_RECORD_LEN) return r;
  uint8_t flag = static_cast<uint8_t>(0x08 | (host[0x0A] & 0x06));
  if (released) {
    std::copy(K1_TP_RELEASED, K1_TP_RELEASED + 8, r.begin());
    flag |= 0x01;
  }
  r[0x0A] = flag;  // +0x08 keys 0, +0x0B flag2 0 (children leave it 0)
  std::copy(host.begin() + 0x0C, host.begin() + 0x10, r.begin() + 0x0C);
  if (host[0x0A] & 0x02) std::copy(host.begin() + 0x10, host.begin() + 0x20, r.begin() + 0x10);
  return r;
}

std::vector<uint8_t> host_statue_record(const std::vector<uint8_t>& src, bool released, uint8_t flag2) {
  std::vector<uint8_t> r = k1_statue_record(src, released);
  if (src.size() >= K1_RECORD_LEN) r[0x0B] = flag2;
  return r;
}

bool rejoin_touch_point(uint16_t t, uint16_t* x, uint16_t* y) {
  const uint16_t px = t & 0xFF, py = t >> 8;
  if (t == REJOIN_TOUCH_NONE || py >= 192) return false;
  if (x) *x = px;
  if (y) *y = py;
  return true;
}

bool apply_rejoin_touch(std::vector<uint8_t>& r, uint16_t t) {
  uint16_t x = 0, y = 0;
  if (!rejoin_touch_point(t, &x, &y) || r.size() < K1_RECORD_LEN) return false;
  const uint8_t tp[8] = {uint8_t(x & 0xFF), uint8_t(x >> 8), uint8_t(y & 0xFF), uint8_t(y >> 8), 1, 0, 0, 0};
  std::copy(tp, tp + 8, r.begin());
  r[0x0A] |= 0x01;
  return true;
}

std::vector<uint8_t> party_record(const std::vector<uint8_t>& host, uint16_t keys) {
  std::vector<uint8_t> r = k1_statue_record(host, true);
  if (host.size() >= K1_RECORD_LEN) {
    const uint16_t k = keys & PARTY_KEY_MASK;
    r[0x08] = static_cast<uint8_t>(k);
    r[0x09] = static_cast<uint8_t>(k >> 8);
  }
  return r;
}

bool record_is_idle(const uint8_t* r, size_t len) {
  if (len < K1_RECORD_LEN) return false;
  const uint16_t keys = static_cast<uint16_t>((r[0x08] | (r[0x09] << 8)) & PARTY_KEY_MASK);
  const uint8_t flag = r[0x0A];
  const uint16_t touch = static_cast<uint16_t>(r[0x04] | (r[0x05] << 8));
  return keys == 0 && (flag & 0x06) == 0 && ((flag & 0x01) == 0 || touch == 0);
}

const char* seq_error_name(SeqError e) {
  switch (e) {
    case SeqError::Ok: return "Ok";
    case SeqError::Halted: return "Halted";
    case SeqError::NotMember: return "NotMember";
    case SeqError::NotInBitmap: return "NotInBitmap";
    case SeqError::AlreadyMember: return "AlreadyMember";
    case SeqError::BadLength: return "BadLength";
    case SeqError::OutOfWindow: return "OutOfWindow";
    case SeqError::StatueNotSupported: return "StatueNotSupported";
    case SeqError::RaiseRefused: return "RaiseRefused";
    case SeqError::LowerRefused: return "LowerRefused";
  }
  return "?";
}

Sequencer::MemberDs Sequencer::fresh(uint64_t k, uint64_t j) {
  MemberDs m;
  m.k = k;
  m.j = j;
  return m;
}

Sequencer::Sequencer(uint32_t l_, uint16_t bitmap, size_t dl, const std::vector<uint8_t>& initial, bool strict_,
                     std::vector<ComposedSet>* start)
    : l(l_), data_len(dl), aid_bitmap(static_cast<uint16_t>(bitmap | 1)), strict(strict_) {
  // dsseq.rs asserts 1 <= l <= 16 and 1 <= data_len <= DS_DATA_MAX; the relay validates DS_OPEN before, so an
  // out-of-range value is a caller bug: halt instead of aborting the host's game process.
  if (l < 1 || l > 16 || data_len < 1 || data_len > SEQ_DS_DATA_MAX) {
    halted_ = HaltReason{HaltReason::Kind::Assert, 0, "bad open parameters"};
    if (start) start->clear();
    return;
  }
  for (uint8_t a : initial) {
    if (a <= SEQ_MAX_AID && (aid_bitmap & (1u << a)) && !members_[a]) members_[a] = fresh(0, l);
  }
  check_i1();
  std::vector<ComposedSet> out;
  compose(&out);
  if (start) *start = std::move(out);
}

void Sequencer::violation(int which, const char* what) {
  if (which == 1) {
    ++asserts.i1;
  } else if (which == 2) {
    ++asserts.i2;
  } else {
    ++asserts.i3;
  }
  // strict (Rust: panic) only logs here: the sequencer runs inside the Switch's game process in commit 7, where an
  // abort would kill the host's game (R-2, stage 2 review). Strict or not, the stream halts below and the counters
  // say which invariant failed; the relay core keeps strict off anyway (blt2-lansrv ignores --strict).
  if (strict) std::fprintf(stderr, "DataSharing invariant I%d violated: %s\n", which, what);
  // a violated invariant means the stream can no longer be trusted: stop composing
  if (!halted_) halted_ = HaltReason{HaltReason::Kind::Assert, 0, what};
}

void Sequencer::check_i1() {
  for (const auto& m : members_) {
    if (m && (m->j < m->k || m->j - m->k != l)) {
      violation(1, "J_s - K_s != L");
      return;
    }
  }
}

void Sequencer::halt(const HaltReason& r) {
  if (!halted_) halted_ = r;
}

std::optional<uint64_t> Sequencer::newest() const {
  if (next_n_ == 0) return std::nullopt;
  return next_n_ - 1;
}

uint16_t Sequencer::members_bitmap() const {
  uint16_t b = 0;
  for (size_t a = 0; a < 8; ++a) {
    if (members_[a]) b |= static_cast<uint16_t>(1u << a);
  }
  return b;
}

std::optional<std::pair<uint64_t, uint64_t>> Sequencer::member_kj(uint8_t aid) const {
  if (aid >= 8 || !members_[aid]) return std::nullopt;
  return std::make_pair(members_[aid]->k, members_[aid]->j);
}

std::optional<uint64_t> Sequencer::input_ack(uint8_t aid) const {
  if (aid >= 8 || !members_[aid]) return std::nullopt;
  // 3.6 C-LAN-GEC (dsseq_late.rs ack): real receipt only, the oldest substituted index whose real input has not arrived
  if (late_) return late_->ack(aid, members_[aid]->recv_next);
  return members_[aid]->recv_next;
}

const ComposedSet* Sequencer::get(uint64_t n) const {
  if (ring_.empty()) return nullptr;
  const uint64_t first = ring_.front().n;
  if (n < first || n - first >= ring_.size()) return nullptr;
  return &ring_[static_cast<size_t>(n - first)];
}

std::optional<uint64_t> Sequencer::oldest_kept() const {
  if (ring_.empty()) return std::nullopt;
  return ring_.front().n;
}

bool Sequencer::newest_is_idle() const {
  if (halted_ || data_len != K1_RECORD_LEN) return false;
  auto nw = newest();
  if (!nw || *nw < l) return false;
  const ComposedSet* set = get(*nw);
  if (!set) return false;
  for (const auto& m : members_) {
    if (m && m->j > *nw) return false;
  }
  if (set->recv_bitmap != members_bitmap()) return false;
  for (size_t off = 0; off + data_len <= set->data.size(); off += data_len) {
    if (!record_is_idle(set->data.data() + off, data_len)) return false;
  }
  return true;
}

SeqError Sequencer::raise_l(uint32_t k, std::vector<ComposedSet>* out) {
  if (halted_) return SeqError::Halted;
  if (k == 0 || l + k > L_MAX || !newest_is_idle()) return SeqError::RaiseRefused;
  if (lower_at_) {  // an armed lowering does not survive a raise
    ++stats.l_lower_cancelled;
    lower_outcome_ = LowerOutcome{false, *lower_at_, 0, 0, 0};
    lower_at_.reset();
  }
  for (uint32_t x = 0; x < k; ++x) {
    ComposedSet set;
    set.n = next_n_;
    set.recv_bitmap = 0;
    set.hash = set_hash(set.n, 0, nullptr, 0);
    ring_.push_back(set);
    if (ring_.size() > RESEND_WINDOW) ring_.pop_front();
    ++next_n_;
    ++stats.sets_composed;
    out->push_back(std::move(set));
  }
  for (auto& m : members_) {
    if (m) m->j += k;
  }
  l += k;
  ++stats.l_raises;
  stats.l_raise_sets += k;
  check_i1();
  compose(out);
  return SeqError::Ok;
}

bool Sequencer::inputs_pending() const {
  for (const auto& m : members_) {
    if (m && !m->pending.empty()) return true;
  }
  return false;
}

SeqError Sequencer::arm_lower(uint64_t* armed) {
  if (halted_) return SeqError::Halted;
  if (l <= L_MIN || lower_at_ || !newest_is_idle()) return SeqError::LowerRefused;
  lower_at_ = next_n_;
  if (armed) *armed = next_n_;
  return SeqError::Ok;
}

std::optional<LowerOutcome> Sequencer::take_lower_outcome() {
  auto o = lower_outcome_;
  lower_outcome_.reset();
  return o;
}

bool Sequencer::try_lower(uint64_t n) {
  lower_at_.reset();
  bool ok = l > L_MIN && data_len == K1_RECORD_LEN;
  for (const auto& m : members_) {
    if (!ok) break;
    if (!m) continue;
    if (m->j > n) {
      ok = false;
      break;
    }
    auto it = m->pending.find(n - m->j);
    ok = it != m->pending.end() && record_is_idle(it->second.data(), it->second.size());
  }
  if (!ok) {
    ++stats.l_lower_cancelled;
    lower_outcome_ = LowerOutcome{false, n, 0, 0, 0};
    return false;
  }
  uint32_t dropped = 0;
  for (auto& m : members_) {
    if (!m) continue;
    const uint64_t i = n - m->j;
    auto it = m->pending.find(i);
    std::vector<uint8_t> d = std::move(it->second);
    m->pending.erase(it);
    // a re-send of the dropped input is checked like a composed one
    m->recent.emplace_back(i, hash64(d.data(), d.size()));
    if (m->recent.size() > RESEND_WINDOW) m->recent.pop_front();
    // K1: a dropped released-touch statue record is sent again
    if (m->statue && (d[0x0A] & 0x01) && *m->statue < K1_RELEASE_RECORDS) *m->statue += 1;
    m->composed = i + 1;
    m->j -= 1;
    ++dropped;
  }
  const uint32_t from = l;
  l -= 1;
  ++stats.l_lowers;
  stats.l_lower_inputs += dropped;
  lower_outcome_ = LowerOutcome{true, n, from, l, dropped};
  check_i1();
  return true;
}

SeqError Sequencer::join(uint8_t aid, uint64_t* k_out, uint64_t* j_out) {
  if (halted_) return SeqError::Halted;
  if (aid > SEQ_MAX_AID || !(aid_bitmap & (1u << aid))) return SeqError::NotInBitmap;
  if (members_[aid]) return SeqError::AlreadyMember;
  const uint64_t k = next_n_;  // newest + 1
  const uint64_t j = k + l;
  members_[aid] = fresh(k, j);
  ++stats.late_joins;
  if (late_) late_->reset(aid);   // 3.6 C-LAN-GEC
  check_i1();
  if (k_out) *k_out = k;
  if (j_out) *j_out = j;
  return SeqError::Ok;
}

void Sequencer::leave(uint8_t aid) {
  if (aid <= SEQ_MAX_AID && members_[aid]) halt(HaltReason{HaltReason::Kind::MemberLost, aid, ""});
}

SeqError Sequencer::set_statue(uint8_t aid, std::vector<ComposedSet>* out) {
  if (halted_) return SeqError::Halted;
  if (aid == 0 || aid > SEQ_MAX_AID || data_len != K1_RECORD_LEN || !members_[0]) return SeqError::StatueNotSupported;
  auto& m = members_[aid];
  if (!m) return SeqError::NotMember;
  // V3-HOSTMIG F2: under a host statue the last live member cannot become a statue too (no lead would be left to
  // build any record)
  if (host_flag2_ && !m->statue && live_count_except(aid) == 0) return SeqError::StatueNotSupported;
  if (!m->statue) {
    const uint64_t rn = m->recv_next;
    for (auto it = m->pending.begin(); it != m->pending.end();) {
      if (it->first >= rn) {
        it = m->pending.erase(it);
      } else {
        ++it;
      }
    }
    m->statue = K1_RELEASE_RECORDS;
    m->driven.reset();
    ++stats.statues;
  }
  // V22: the owner's virtual stations go with it, in the same step
  for (size_t a = 1; a < 8; ++a) {
    auto& d = members_[a];
    if (d && d->driven && d->driven->first == aid) {
      d->driven.reset();
      d->statue = K1_RELEASE_RECORDS;
      ++stats.statues;
    }
  }
  compose(out);
  return SeqError::Ok;
}

void Sequencer::set_party_owner(uint8_t owner, uint8_t nv) {
  if (owner <= SEQ_MAX_AID && nv >= 1) {
    if (!party_[owner]) party_[owner] = PartyOwner{};
    party_[owner]->nv = nv;
  }
}

SeqError Sequencer::set_driven(uint8_t aid, uint8_t owner, uint8_t idx, std::vector<ComposedSet>* out) {
  if (halted_) return SeqError::Halted;
  if (aid == 0 || aid > SEQ_MAX_AID || (owner > SEQ_MAX_AID && owner != SEQ_NO_AID) || owner == aid ||
      data_len != K1_RECORD_LEN)
    return SeqError::StatueNotSupported;
  auto& m = members_[aid];
  if (!m) return SeqError::NotMember;
  if (m->statue || m->recv_next != 0 || !m->pending.empty()) return SeqError::AlreadyMember;
  if (!m->driven) ++stats.party_driven;
  m->driven = std::make_pair(owner, idx);
  compose(out);
  return SeqError::Ok;
}

bool Sequencer::is_driven(uint8_t aid) const { return aid < 8 && members_[aid] && members_[aid]->driven.has_value(); }

uint16_t Sequencer::driven_bitmap() const {
  uint16_t b = 0;
  for (size_t a = 0; a < 8; ++a) {
    if (members_[a] && members_[a]->driven) b |= static_cast<uint16_t>(1u << a);
  }
  return b;
}

SeqError Sequencer::add_party_keys(uint8_t owner, uint64_t first_i, uint8_t nv, const std::vector<uint16_t>& keys,
                                   size_t* took_out) {
  if (took_out) *took_out = 0;
  if (halted_) return SeqError::Halted;
  if (owner >= 8 || !members_[owner]) return SeqError::NotMember;
  const MemberDs& m = *members_[owner];
  const uint64_t composed = m.composed, recv_next = m.recv_next;
  if (!party_[owner]) return SeqError::NotMember;
  PartyOwner& p = *party_[owner];
  if (nv == 0 || nv != p.nv || keys.size() % nv != 0) return SeqError::BadLength;
  size_t took = 0;
  // 3.6 C-LAN-GEC (B15): keys taken and late keys, for the late fill's carry
  const bool lf = late_ != nullptr;
  std::vector<std::pair<uint64_t, std::vector<uint16_t>>> lf_taken, lf_late;
  for (size_t off = 0; off * nv < keys.size(); ++off) {
    const uint64_t i = first_i + off;
    if (i < recv_next || m.pending.count(i) || p.fixed.count(i)) {
      ++stats.party_keys_late;
      if (lf) lf_late.emplace_back(i, std::vector<uint16_t>(keys.begin() + off * nv, keys.begin() + (off + 1) * nv));
      continue;
    }
    if (i >= composed + INPUT_WINDOW) {
      ++stats.party_keys_refused;
      continue;
    }
    if (p.keys.count(i)) continue;
    p.keys.emplace(i, std::vector<uint16_t>(keys.begin() + off * nv, keys.begin() + (off + 1) * nv));
    ++stats.party_keys_rx;
    ++took;
    if (lf) lf_taken.emplace_back(i, std::vector<uint16_t>(keys.begin() + off * nv, keys.begin() + (off + 1) * nv));
  }
  if (lf) late_party_keys(owner, lf_taken, lf_late);
  if (took_out) *took_out = took;
  return SeqError::Ok;
}

void Sequencer::fix_party_keys(uint8_t owner, const std::vector<uint64_t>& accepted) {
  bool has_driven = false;
  for (const auto& m : members_) {
    if (m && m->driven && m->driven->first == owner) has_driven = true;
  }
  if (owner >= 8 || !party_[owner]) return;
  PartyOwner& p = *party_[owner];
  for (uint64_t i : accepted) {
    std::vector<uint16_t> k;
    auto it = p.keys.find(i);
    if (it != p.keys.end()) {
      k = std::move(it->second);
      p.keys.erase(it);
    } else {
      if (has_driven) ++stats.party_keys_missing;
      k.assign(p.nv, 0);
    }
    p.fixed[i] = std::move(k);
  }
}

std::optional<std::pair<uint8_t, std::vector<uint8_t>>> Sequencer::recipe_src(uint64_t n) const {
  uint8_t src = 0;
  if (host_flag2_) {
    const auto lead = lead_of(n);
    if (!lead) return std::nullopt;
    src = *lead;
  }
  if (!members_[src]) return std::nullopt;
  const MemberDs& p = *members_[src];
  if (p.j > n) return std::nullopt;
  auto it = p.pending.find(n - p.j);
  if (it == p.pending.end()) return std::nullopt;
  return std::make_pair(src, it->second);
}

std::optional<uint8_t> Sequencer::lead_of(uint64_t n) const {
  for (uint8_t a = 0; a < 8; ++a) {
    const auto& m = members_[a];
    if (m && !m->statue && !m->driven && m->j <= n) return a;
  }
  return std::nullopt;
}

size_t Sequencer::live_count_except(uint8_t except) const {
  size_t c = 0;
  for (uint8_t a = 1; a < 8; ++a) {
    if (a == except) continue;
    const auto& m = members_[a];
    if (m && !m->statue && !m->driven) ++c;
  }
  return c;
}

size_t Sequencer::live_players_except0() const {
  auto real_live = [&](uint8_t a) {
    return a >= 1 && a < 8 && members_[a] && !members_[a]->statue && !members_[a]->driven;
  };
  size_t c = 0;
  for (uint8_t a = 1; a < 8; ++a) {
    const auto& m = members_[a];
    if (!m || m->statue) continue;
    if (!m->driven || real_live(m->driven->first)) ++c;
  }
  return c;
}

std::optional<uint8_t> Sequencer::parent_last_flag2() const {
  if (!members_[0]) return std::nullopt;
  const MemberDs& m = *members_[0];
  // the newest received input below recv_next (contiguous, not yet composed)
  auto it = m.pending.lower_bound(m.recv_next);
  if (it != m.pending.begin()) {
    --it;
    if (it->second.size() > 0x0B) return it->second[0x0B];
    return std::nullopt;
  }
  if (data_len <= 0x0B) return std::nullopt;
  // aid 0 is the first record of every set that holds it
  for (auto r = ring_.rbegin(); r != ring_.rend(); ++r) {
    if (r->recv_bitmap & 1) {
      if (r->data.size() > 0x0B) return r->data[0x0B];
      return std::nullopt;
    }
  }
  return std::nullopt;
}

SeqError Sequencer::set_host_statue(size_t min_live, std::vector<ComposedSet>* out, uint8_t* flag2_out) {
  if (halted_) return SeqError::Halted;
  if (data_len != K1_RECORD_LEN) return SeqError::StatueNotSupported;
  if (!members_[0]) return SeqError::NotMember;
  if (host_flag2_) {
    if (flag2_out) *flag2_out = *host_flag2_;
    return SeqError::Ok;
  }
  // QC-PARTY: players, not devices; the lead needs one real live child
  if (live_count_except(0) < 1 || live_players_except0() < std::max<size_t>(min_live, 1)) return SeqError::StatueNotSupported;
  const uint8_t flag2 = static_cast<uint8_t>(members_bitmap() | 1);
  {
    MemberDs& m = *members_[0];
    const uint64_t rn = m.recv_next;
    for (auto it = m.pending.begin(); it != m.pending.end();) {
      if (it->first >= rn) {
        it = m.pending.erase(it);
      } else {
        ++it;
      }
    }
    m.statue = K1_RELEASE_RECORDS;
    m.driven.reset();
  }
  host_flag2_ = flag2;
  last_lead_.reset();
  ++stats.statues;
  ++stats.host_statues;
  // V22: the parent's own virtual stations go with it
  for (size_t a = 1; a < 8; ++a) {
    auto& d = members_[a];
    if (d && d->driven && d->driven->first == 0) {
      d->driven.reset();
      d->statue = K1_RELEASE_RECORDS;
      ++stats.statues;
    }
  }
  compose(out);
  if (flag2_out) *flag2_out = flag2;
  return SeqError::Ok;
}

void Sequencer::fill_driven(uint64_t n) {
  auto src = recipe_src(n);
  if (!src) return;
  const std::vector<uint8_t>* host = &src->second;
  for (size_t a = 1; a < 8; ++a) {
    if (!members_[a] || !members_[a]->driven) continue;
    const uint8_t owner = members_[a]->driven->first, idx = members_[a]->driven->second;
    const uint64_t j = members_[a]->j, recv_next = members_[a]->recv_next;
    if (j > n) continue;
    const uint64_t i = n - j;
    if (i < recv_next || members_[a]->pending.count(i)) continue;
    uint16_t keys = 0;
    if (owner < 8 && members_[owner] && members_[owner]->j <= n) {
      const MemberDs& o = *members_[owner];
      const uint64_t oi = n - o.j;
      const std::vector<uint16_t>* fixed = nullptr;
      if (party_[owner]) {
        auto f = party_[owner]->fixed.find(oi);
        if (f != party_[owner]->fixed.end()) fixed = &f->second;
      }
      if (fixed) {
        keys = idx < fixed->size() ? (*fixed)[idx] : 0;
      } else if (o.pending.count(oi)) {
        ++stats.party_keys_missing;  // the owner's input came before its keys were taken
        keys = 0;
      } else {
        continue;  // the owner's input of this set is not there yet
      }
    }
    MemberDs& m = *members_[a];
    m.pending[i] = party_record(*host, keys);
    m.recv_next = i + 1;
    ++stats.party_records;
  }
}

bool Sequencer::is_statue(uint8_t aid) const { return aid < 8 && members_[aid] && members_[aid]->statue.has_value(); }

uint16_t Sequencer::statues_bitmap() const {
  uint16_t b = 0;
  for (size_t a = 0; a < 8; ++a) {
    if (members_[a] && members_[a]->statue) b |= static_cast<uint16_t>(1u << a);
  }
  return b;
}

void Sequencer::fill_statues(uint64_t n) {
  auto src = recipe_src(n);
  if (!src) return;
  const uint8_t lead = src->first;
  const std::vector<uint8_t>* host = &src->second;
  size_t first = 1;
  if (host_flag2_) {
    if (last_lead_ && *last_lead_ != lead) ++stats.host_lead_changes;
    last_lead_ = lead;
    first = 0;  // aid 0 gets records too
  }
  for (size_t a = first; a < 8; ++a) {
    auto& mo = members_[a];
    if (!mo || !mo->statue) continue;
    MemberDs& m = *mo;
    const uint32_t left = *m.statue;
    if (m.j > n) continue;
    const uint64_t i = n - m.j;
    if (i < m.recv_next || m.pending.count(i)) continue;
    const bool released = left > 0;
    if (released) {
      m.statue = left - 1;
      ++stats.statue_released;
    }
    // REJOIN-1 (3.5 LANSRV-PAR): from `from` on the returning station's keys (party recipe); none: its previous keys for
    // at most REJOIN_REPEAT_MAX records, then 0 (3.6 A-YERINE-GEC)
    auto rj = rejoin_.find(static_cast<uint8_t>(a));
    if (rj != rejoin_.end() && n >= rj->second.from) {
      Rejoin& r = rj->second;
      uint16_t k = 0;
      // 3.7 M-DONUS (RJ-TOUCH; dsseq.rs): the set's touch; keys without a touch = released; no input = the previous touch
      // within the keys' repeat window, then released
      std::optional<uint16_t> t;
      auto tt = r.touch.find(n);
      if (tt != r.touch.end()) {
        t = tt->second;
        r.touch.erase(tt);
      }
      auto kk = r.keys.find(n);
      if (kk != r.keys.end()) {
        k = kk->second;
        r.keys.erase(kk);
        r.last_key = k;
        r.gap = 0;
        r.last_touch = t;
      } else {
        ++r.missing;
        ++r.gap;
        if (t) r.last_touch = t;
        else if (r.gap > REJOIN_REPEAT_MAX) r.last_touch.reset();
        if (r.gap <= REJOIN_REPEAT_MAX && r.last_key != 0) {
          ++r.repeated;
          k = r.last_key;
        }
      }
      const uint16_t touch = r.last_touch ? *r.last_touch : REJOIN_TOUCH_NONE;
      ++r.records;
      r.last_n = n;
      if (k != 0) {
        ++r.records_keys;
        if (!r.first_keys_n) r.first_keys_n = n;
      }
      r.keys.erase(r.keys.begin(), r.keys.upper_bound(n));
      r.touch.erase(r.touch.begin(), r.touch.upper_bound(n));
      // 3.5 BOT-2 (BOT-1): the mark until the parent's flag2 (its record of this set, or the host statue's frozen one)
      // names the seat, then for the tail; from then on the seat's records are the plain drive
      bool mark = false;
      if (r.takeover && !r.done) {
        mark = true;
        const uint8_t f2 = host_flag2_ ? *host_flag2_ : (host->size() >= K1_RECORD_LEN ? (*host)[0x0B] : uint8_t(0));
        if (f2 & (1u << a)) {
          r.done = true;
          r.tail = TAKEOVER_TAIL;
          take_done_.emplace_back(static_cast<uint8_t>(a), r.owner);
        }
      } else if (r.takeover && r.tail > 0) {
        mark = true;
        --r.tail;
      }
      std::vector<uint8_t> rec;
      if (a == 0 && host_flag2_) {
        rec = host_statue_record(*host, true, *host_flag2_);
        const uint16_t km = k & PARTY_KEY_MASK;
        if (rec.size() >= 0x0A) {
          rec[0x08] = static_cast<uint8_t>(km & 0xFF);
          rec[0x09] = static_cast<uint8_t>(km >> 8);
        }
        ++stats.host_statue_records;
      } else {
        rec = party_record(*host, k);
      }
      if (apply_rejoin_touch(rec, touch)) ++r.records_touch;
      if (mark && rec.size() >= K1_RECORD_LEN) {
        rec[0x0B] = TAKEOVER_MARK;
        ++stats.take_marked;
      }
      m.pending[i] = std::move(rec);
      m.recv_next = i + 1;
      ++stats.statue_records;
      continue;
    }
    if (a == 0 && host_flag2_) {
      m.pending[i] = host_statue_record(*host, released, *host_flag2_);
      ++stats.host_statue_records;
    } else {
      m.pending[i] = k1_statue_record(*host, released);
    }
    m.recv_next = i + 1;
    ++stats.statue_records;
  }
}

SeqError Sequencer::rejoin_start(uint8_t aid, uint64_t owner, uint64_t from, uint64_t* first) {
  if (halted_) return SeqError::Halted;
  auto it = rejoin_.find(aid);
  if (it != rejoin_.end()) {
    if (it->second.owner != owner) return SeqError::AlreadyMember;
    if (first) *first = it->second.from;
    return SeqError::Ok;
  }
  for (const auto& kv : rejoin_)
    if (kv.second.owner == owner) return SeqError::AlreadyMember;
  if (aid > SEQ_MAX_AID || data_len != K1_RECORD_LEN || !is_statue(aid) || (aid == 0 && !host_flag2_))
    return SeqError::StatueNotSupported;
  const MemberDs& m = *members_[aid];
  Rejoin r;
  r.aid = aid;
  r.owner = owner;
  r.from = std::max(from, m.j + m.recv_next);
  if (first) *first = r.from;
  rejoin_.emplace(aid, std::move(r));
  return SeqError::Ok;
}

SeqError Sequencer::take_seat(uint8_t com_mask, uint64_t owner, uint64_t from, uint8_t* aid_out, uint64_t* first,
                              std::vector<ComposedSet>* out) {
  if (halted_) return SeqError::Halted;
  if (host_flag2_ || data_len != K1_RECORD_LEN || !members_[0]) return SeqError::StatueNotSupported;
  for (const auto& kv : rejoin_)
    if (kv.second.owner == owner) return SeqError::AlreadyMember;
  uint8_t aid = 0;
  for (uint8_t a = 1; a <= SEQ_MAX_AID; ++a)
    if ((com_mask & (1u << a)) && !members_[a] && (aid_bitmap & (1u << a))) {
      aid = a;
      break;
    }
  if (aid == 0) return SeqError::NotInBitmap;
  SeqError e = join(aid, nullptr, nullptr);
  if (e != SeqError::Ok) return e;
  e = set_statue(aid, out);
  if (e != SeqError::Ok) return e;
  const MemberDs& m = *members_[aid];
  Rejoin r;
  r.aid = aid;
  r.owner = owner;
  r.from = std::max(from, m.j + m.recv_next);
  r.takeover = true;
  if (first) *first = r.from;
  if (aid_out) *aid_out = aid;
  rejoin_.emplace(aid, std::move(r));
  ++stats.take_seats;
  return SeqError::Ok;
}

std::vector<std::pair<uint8_t, uint64_t>> Sequencer::take_done() {
  std::vector<std::pair<uint8_t, uint64_t>> d;
  d.swap(take_done_);
  return d;
}

bool Sequencer::rejoin_keys(uint64_t owner, uint64_t n, uint16_t keys) {
  Rejoin* r = nullptr;
  for (auto& kv : rejoin_)
    if (kv.second.owner == owner) r = &kv.second;
  if (!r) return false;
  if (!members_[r->aid]) return false;
  const MemberDs& m = *members_[r->aid];
  const uint64_t next = m.j + m.recv_next;
  if (n < r->from) return false;
  if (n < next) {
    ++r->late;
    return false;
  }
  if (n >= next + REJOIN_KEYS_AHEAD) {
    ++r->refused;
    return false;
  }
  if (r->keys.count(n)) return false;
  r->keys[n] = keys & PARTY_KEY_MASK;
  ++r->rx;
  return true;
}

bool Sequencer::rejoin_touch(uint64_t owner, uint64_t n, uint16_t touch) {   // 3.7 M-DONUS (RJ-TOUCH)
  Rejoin* r = nullptr;
  for (auto& kv : rejoin_)
    if (kv.second.owner == owner) r = &kv.second;
  if (!r || !members_[r->aid]) return false;
  const MemberDs& m = *members_[r->aid];
  const uint64_t next = m.j + m.recv_next;
  if (n < r->from || n < next || n >= next + REJOIN_KEYS_AHEAD || r->touch.count(n)) return false;
  r->touch[n] = rejoin_touch_point(touch, nullptr, nullptr) ? touch : REJOIN_TOUCH_NONE;
  ++r->touch_rx;
  return true;
}

std::optional<Rejoin> Sequencer::rejoin_stop(uint64_t owner) {
  for (auto it = rejoin_.begin(); it != rejoin_.end(); ++it) {
    if (it->second.owner != owner) continue;
    Rejoin r = std::move(it->second);
    const uint8_t aid = it->first;
    rejoin_.erase(it);
    if (members_[aid] && members_[aid]->statue) members_[aid]->statue = K1_RELEASE_RECORDS;
    return r;
  }
  return std::nullopt;
}

SeqError Sequencer::add_inputs(uint8_t aid, uint64_t first_i, const uint8_t* data, size_t count, size_t item_len,
                               std::vector<ComposedSet>* out) {
  if (aid > SEQ_MAX_AID || !members_[aid]) return SeqError::NotMember;
  // K1: a statue's (and a driven member's) records come from the sequencer only
  if (members_[aid]->statue || members_[aid]->driven) return SeqError::NotMember;
  if (count > 0 && item_len != data_len) return SeqError::BadLength;
  const uint64_t next_n = next_n_;
  std::vector<std::pair<int, const char*>> viol;
  bool refused = false;
  std::vector<uint64_t> accepted;
  {
    MemberDs& m = *members_[aid];
    for (size_t off = 0; off < count; ++off) {
      const uint64_t i = first_i + off;
      const uint8_t* d = data + off * item_len;
      ++stats.inputs_rx;
      // I1 causality: input i follows consumption of set K+i
      if (m.k + i >= next_n) {
        viol.emplace_back(1, "input for a set the station cannot have consumed");
        continue;
      }
      if (i < m.composed) {
        // 3.6 C-LAN-GEC (B15): the real input of a substitute is accepted as late
        if (late_ && late_->take_late(aid, i, d, item_len, &m.recent)) continue;
        // already composed: must be an identical re-send
        const uint64_t h = hash64(d, item_len);
        for (const auto& r : m.recent) {
          if (r.first == i) {
            if (r.second != h) viol.emplace_back(3, "re-sent input differs from composed input");
            break;
          }
        }
        ++stats.inputs_dup;
        continue;
      }
      if (i >= m.composed + INPUT_WINDOW) {
        refused = true;
        ++stats.inputs_refused;
        continue;
      }
      auto prev = m.pending.find(i);
      if (prev != m.pending.end()) {
        if (prev->second.size() != item_len || !std::equal(prev->second.begin(), prev->second.end(), d))
          viol.emplace_back(3, "re-sent input differs from pending input");
        ++stats.inputs_dup;
        continue;
      }
      if (i != m.recv_next) ++stats.inputs_buffered_ooo;
      m.pending.emplace(i, std::vector<uint8_t>(d, d + item_len));
      if (late_) late_->learn(aid, i, d, item_len);   // 3.6 C-LAN-GEC
      accepted.push_back(i);
      while (m.pending.count(m.recv_next)) ++m.recv_next;
    }
  }
  for (const auto& v : viol) violation(v.first, v.second);
  if (party_[aid] && !accepted.empty()) fix_party_keys(aid, accepted);
  std::vector<ComposedSet> made;
  compose(&made);
  const bool none = made.empty();
  out->insert(out->end(), std::make_move_iterator(made.begin()), std::make_move_iterator(made.end()));
  if (refused && none) return SeqError::OutOfWindow;
  return SeqError::Ok;
}

void Sequencer::compose(std::vector<ComposedSet>* out) {
  for (;;) {
    if (halted_) break;
    const uint64_t n = next_n_;
    bool any_statue = false, any_driven = false;
    for (const auto& m : members_) {
      if (m && m->statue) any_statue = true;
      if (m && m->driven) any_driven = true;
    }
    if (any_statue) fill_statues(n);
    if (any_driven) fill_driven(n);
    uint16_t bitmap = 0;
    bool ready = true;
    for (size_t a = 0; a < 8; ++a) {
      const auto& m = members_[a];
      if (m && m->j <= n) {
        if (!m->pending.count(n - m->j)) {
          ready = false;
          break;
        }
        bitmap |= static_cast<uint16_t>(1u << a);
      }
    }
    if (!ready) break;
    // U3I-7 round mode: an armed lowering decides here, once every input due in its set is there
    if (lower_at_ && *lower_at_ == n && try_lower(n)) continue;
    // only the L start sets may be empty: past them a set needs at least one due member
    if (bitmap == 0 && n >= l) break;
    // I2: bitmap equals the set of due members (structural check)
    uint16_t due = 0;
    for (size_t a = 0; a < 8; ++a) {
      if (members_[a] && members_[a]->j <= n) due |= static_cast<uint16_t>(1u << a);
    }
    if (due != bitmap) {
      violation(2, "partial set");
      break;
    }
    ComposedSet set;
    set.n = n;
    set.recv_bitmap = bitmap;
    int nmem = 0;
    for (size_t a = 0; a < 8; ++a) nmem += (bitmap >> a) & 1;
    set.data.reserve(static_cast<size_t>(nmem) * data_len);
    bool i3 = false;
    for (size_t a = 0; a < 8; ++a) {
      if (!(bitmap & (1u << a))) continue;
      MemberDs& m = *members_[a];
      const uint64_t i = n - m.j;
      if (m.composed != i) i3 = true;
      auto it = m.pending.find(i);
      std::vector<uint8_t> d = std::move(it->second);
      m.pending.erase(it);
      m.recent.emplace_back(i, hash64(d.data(), d.size()));
      if (m.recent.size() > RESEND_WINDOW) m.recent.pop_front();
      m.composed = i + 1;
      // 3.6 C-LAN-GEC (B15): the carry of hidden presses (the I3 hash above stays the received bytes')
      if (late_) d = late_->compose_record(static_cast<uint8_t>(a), i, std::move(d), !m.statue.has_value());
      set.data.insert(set.data.end(), d.begin(), d.end());
    }
    if (i3) {
      violation(3, "input composed out of order");
      break;
    }
    set.hash = set_hash(n, bitmap, set.data.data(), set.data.size());
    ring_.push_back(set);
    if (ring_.size() > RESEND_WINDOW) ring_.pop_front();
    ++next_n_;
    ++stats.sets_composed;
    // V22: an owner's fixed keys are needed until its input is composed
    for (size_t o = 0; o < 8; ++o) {
      if (party_[o] && members_[o]) {
        const uint64_t c = members_[o]->composed;
        for (auto* mp : {&party_[o]->fixed, &party_[o]->keys}) {
          for (auto it = mp->begin(); it != mp->end();) {
            if (it->first < c) {
              it = mp->erase(it);
            } else {
              ++it;
            }
          }
        }
      }
    }
    out->push_back(std::move(set));
  }
}

uint32_t l_from_rtt_quantile_uncapped(double rtt_q_ms) {
  const double f = 1000.0 / DS_FRAME_HZ;
  const double v = std::fmax(std::ceil((rtt_q_ms + 8.0) / f), static_cast<double>(L_MIN));  // fmax ignores NaN as f64::max
  // Rust `as u32` saturates (NaN -> 0)
  if (!(v == v)) return 0;
  if (v >= 4294967295.0) return UINT32_MAX;
  return static_cast<uint32_t>(v);
}

uint32_t l_from_rtt_quantile(double rtt_q_ms) {
  return std::min(std::max(l_from_rtt_quantile_uncapped(rtt_q_ms), L_MIN), L_MAX);
}

}  // namespace lansrv
