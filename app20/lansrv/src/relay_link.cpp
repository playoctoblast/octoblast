// app20/lansrv/src/relay_link.cpp -- see relay_link.h (fork of wp2/net_src/wm_net_link.cpp; reference
// net/blt2-net/src/transport/{link,antireplay,rtt}.rs).
#include "relay_link.h"

#include <algorithm>
#include <cmath>

namespace lansrv {

using namespace wmnet;

namespace {
constexpr uint64_t TOKEN = 1000000;

// SACK_EXT at the start of a DATA payload (always the first record when present). Malformed -> nullopt
// (the owner's record parser rejects the datagram anyway).
std::optional<SackExt> peek_sack_ext(const uint8_t* payload, size_t n) {
  if (n < 3 || payload[0] != rt::SACK_EXT) return std::nullopt;
  size_t len = rd16(payload + 1);
  if (3 + len > n) return std::nullopt;
  Record r;
  if (decode_body(rt::SACK_EXT, payload + 3, len, &r) != WireError::None) return std::nullopt;
  return std::get<SackExt>(r);
}
}  // namespace

uint32_t LinkStats::rx_loss_ppm() const {
  if (rx_accepted == 0 || rx_seq_highest < rx_seq_first) return 0;
  uint64_t span = uint64_t(rx_seq_highest - rx_seq_first) + 1;
  if (span <= rx_accepted) return 0;
  return uint32_t(((span - rx_accepted) * 1000000) / span);
}

// ------------------------------------------------------------------ replay window (antireplay.rs)

bool ReplayWindow::check(uint32_t seq) const {
  if (seq == 0) return false;
  if (seq > highest_) return true;
  uint32_t off = highest_ - seq;
  if (off >= SIZE) return false;
  return !bits_.test(off);
}

bool ReplayWindow::accept(uint32_t seq) {
  if (seq > highest_) {
    uint32_t shift = seq - highest_;
    if (shift >= SIZE) {
      bits_.reset();
    } else {
      bits_ <<= shift;
    }
    bits_.set(0);
    highest_ = seq;
    return true;
  }
  bits_.set(highest_ - seq);
  return false;
}

// ------------------------------------------------------------------ RTT (rtt.rs)

void RttEstimator::on_sample(uint64_t s) {
  double sf = double(s);
  if (samples_ == 0) {
    srtt_ = sf;
    rttvar_ = sf / 2.0;
  } else {
    rttvar_ = 0.75 * rttvar_ + 0.25 * std::fabs(srtt_ - sf);
    srtt_ = 0.875 * srtt_ + 0.125 * sf;
  }
  ++samples_;
  latest_ = s;
  if (s < min_) min_ = s;
}

// ------------------------------------------------------------------ Link (link.rs)

Link::Link(const LinkConfig& c, uint64_t sid, const LaneKey& tx, const LaneKey& rx)
    : cfg(c), session_id(sid), rtt(c.initial_rtt_us), tx_key_(tx), rx_key_(rx) {}

RecvError Link::receive(uint64_t now, const Header& h, uint8_t* d, size_t n, RecvInfo* info) {
  if (!replay_.check(h.seq)) {
    ++stats.replayed;
    return RecvError::Replay;
  }
  if (!wmnet::open_datagram(rx_key_, d, n)) {
    ++stats.bad_tag;
    return RecvError::BadTag;
  }
  bool newest = replay_.accept(h.seq);
  ++stats.dgrams_rx;
  stats.bytes_rx += n;
  if (stats.rx_accepted == 0) stats.rx_seq_first = h.seq;
  ++stats.rx_accepted;
  if (h.seq > stats.rx_seq_highest) stats.rx_seq_highest = h.seq;
  if (h.seq < stats.rx_seq_first) stats.rx_seq_first = h.seq;
  last_rx_us = now;
  if (newest) echo_ = std::make_pair(h.t_tx, now);
  std::optional<uint64_t> echo_sent;
  if (h.echo) {
    uint32_t now32 = uint32_t(now);
    uint64_t age = uint64_t(uint32_t(now32 - h.t_echo));
    if (age < 10000000 && age <= now) {
      echo_sent = now - age;
      if (last_echo_used_ != h.t_echo && age >= uint64_t(h.t_held)) {
        last_echo_used_ = h.t_echo;
        rtt.on_sample(age - h.t_held);
      }
    }
  }
  if (h.kind == KIND_DATA) {
    std::optional<SackExt> ext = peek_sack_ext(d + HEADER_LEN, n - HEADER_LEN - TAG_LEN);
    if (ext && ext->base != h.r_ack) ext.reset();
    on_ack(h.r_ack, h.r_sack, ext ? &*ext : nullptr, echo_sent);
  }
  if (info) {
    info->newest = newest;
    info->echo_sent_us = echo_sent;
  }
  return RecvError::None;
}

void Link::on_ack(uint32_t r_ack, uint32_t r_sack, const SackExt* ext, std::optional<uint64_t> echo_sent) {
  bool newly = false;
  uint64_t newest_acked_tx = 0;
  for (ROut& o : r_out_) {
    if (o.acked || o.tx_count == 0) continue;
    bool acked = o.rseq < r_ack ||
                 (o.rseq > r_ack && o.rseq - r_ack - 1 < 32 && (r_sack & (1u << (o.rseq - r_ack - 1))) != 0) ||
                 (ext && ext->has(o.rseq));
    if (acked) {
      o.acked = true;
      o.lost = false;
      newly = true;
      newest_acked_tx = std::max(newest_acked_tx, o.last_tx);
    }
  }
  while (!r_out_.empty() && r_out_.front().acked) {
    r_out_bytes_ -= r_out_.front().bytes.size();
    r_out_.pop_front();
  }
  if (newly) {
    rto_backoff_ = 0;
    tlp_fired_ = false;
  }
  uint64_t reo = std::max<uint64_t>(rtt.srtt_us() / 4, 1000);
  for (ROut& o : r_out_) {
    if (o.acked || o.lost || o.tx_count == 0) continue;
    if (newest_acked_tx > 0 && o.last_tx + reo < newest_acked_tx) {
      o.lost = true;
      ++stats.r_rack_lost;
    } else if (echo_sent && o.last_tx + reo < *echo_sent) {
      o.lost = true;
      ++stats.r_echo_lost;
    }
  }
}

void Link::recv_r(uint64_t now, uint32_t rseq, Record rec, std::vector<Record>* out) {
  ++stats.r_rx;
  uint64_t due = now + cfg.ack_delay_us;
  ack_due_at_ = ack_due_at_ ? std::min(*ack_due_at_, due) : due;
  if (rseq < r_in_next_ || r_in_buf_.count(rseq)) {
    ++stats.r_rx_dup;
    return;
  }
  if (rseq - r_in_next_ >= cfg.r_window) {
    ++stats.r_rx_out_of_window;
    return;
  }
  if (rseq != r_in_next_) ++stats.r_rx_buffered;
  r_in_buf_.emplace(rseq, std::move(rec));
  size_t delivered = 0;
  for (;;) {
    auto it = r_in_buf_.find(r_in_next_);
    if (it == r_in_buf_.end()) break;
    out->push_back(std::move(it->second));
    r_in_buf_.erase(it);
    ++r_in_next_;
    ++delivered;
  }
  stats.r_delivered += delivered;
}

uint32_t Link::sack_bits() const {
  uint32_t bits = 0;
  uint64_t hi = std::min<uint64_t>(uint64_t(r_in_next_) + 33, UINT32_MAX);  // saturating_add(33)
  for (auto it = r_in_buf_.upper_bound(r_in_next_); it != r_in_buf_.end(); ++it) {
    if (uint64_t(it->first) >= hi) break;
    bits |= 1u << (it->first - r_in_next_ - 1);
  }
  return bits;
}

std::optional<std::vector<uint8_t>> Link::sack_ext_framed() const {
  uint32_t base = r_in_next_;
  if (r_in_buf_.empty()) return std::nullopt;
  uint32_t hi = r_in_buf_.rbegin()->first;
  if (uint64_t(hi) <= std::min<uint64_t>(uint64_t(base) + 32, UINT32_MAX)) return std::nullopt;
  size_t nbits = hi - base;
  size_t nbytes = std::min((nbits + 7) / 8, SACK_EXT_MAX_BYTES);
  std::vector<uint8_t> bits(nbytes, 0);
  for (auto it = r_in_buf_.upper_bound(base); it != r_in_buf_.end(); ++it) {
    size_t i = it->first - base - 1;
    if (i / 8 < bits.size()) bits[i / 8] |= uint8_t(1u << (i % 8));
  }
  while (!bits.empty() && bits.back() == 0) bits.pop_back();
  if (bits.empty()) return std::nullopt;
  SackExt s;
  s.base = base;
  s.bits = std::move(bits);
  return encode_framed(std::nullopt, Record(std::move(s)));
}

std::optional<uint32_t> Link::queue_r(const Record& rec, uint64_t tag, bool sparse, uint64_t origin_us) {
  uint32_t rseq = r_next_;
  std::vector<uint8_t> bytes = encode_framed(rseq, rec);
  if (r_out_.size() >= cfg.r_window || r_out_bytes_ + bytes.size() > cfg.r_bytes_cap) return std::nullopt;
  ++r_next_;
  r_out_bytes_ += bytes.size();
  ++stats.r_queued;
  ROut o;
  o.rseq = rseq;
  o.bytes = std::move(bytes);
  o.rtype = record_type(rec);
  o.tag = tag;
  o.sparse = sparse;
  o.origin_us = origin_us;
  r_out_.push_back(std::move(o));
  return rseq;
}

// 3.5 LANSRV-PAR (link.rs queue_r_raw, SEY-5): an R-lane record given as type and body bytes (the spectator lane's
// records are not members' Records); same window, byte cap and retransmission as queue_r.
std::optional<uint32_t> Link::queue_r_raw(uint8_t rtype, const std::vector<uint8_t>& body, uint64_t tag,
                                          uint64_t origin_us) {
  const uint32_t rseq = r_next_;
  std::vector<uint8_t> bytes;
  bytes.reserve(7 + body.size());
  bytes.push_back(rtype);
  bytes.push_back(static_cast<uint8_t>(body.size()));
  bytes.push_back(static_cast<uint8_t>(body.size() >> 8));
  for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(rseq >> (8 * i)));
  bytes.insert(bytes.end(), body.begin(), body.end());
  if (r_out_.size() >= cfg.r_window || r_out_bytes_ + bytes.size() > cfg.r_bytes_cap) return std::nullopt;
  ++r_next_;
  r_out_bytes_ += bytes.size();
  ++stats.r_queued;
  ROut o;
  o.rseq = rseq;
  o.bytes = std::move(bytes);
  o.rtype = rtype;
  o.tag = tag;
  o.origin_us = origin_us;
  r_out_.push_back(std::move(o));
  return rseq;
}

size_t Link::void_r(const std::function<bool(uint8_t, uint64_t)>& pred) {
  size_t n = 0;
  for (ROut& o : r_out_) {
    if (!o.acked && o.rtype != rt::NOP && pred(o.rtype, o.tag)) {
      std::vector<uint8_t> nb = encode_framed(o.rseq, Record(Nop{}));
      r_out_bytes_ = r_out_bytes_ - o.bytes.size() + nb.size();
      o.bytes = std::move(nb);
      o.rtype = rt::NOP;
      o.sparse = false;
      o.sparse_left = 0;
      ++n;
    }
  }
  return n;
}

size_t Link::r_outstanding() const {
  size_t n = 0;
  for (const ROut& o : r_out_) n += o.acked ? 0 : 1;
  return n;
}

uint64_t Link::rto_us() const {
  uint64_t base = std::max<uint64_t>(2 * rtt.srtt_us(), cfg.rto_min_us);
  uint32_t sh = std::min<uint32_t>(rto_backoff_, 10);
  uint64_t backed = base << sh;  // saturating_mul(1 << sh)
  if (sh && (backed >> sh) != base) backed = UINT64_MAX;
  return std::min(backed, std::max(cfg.rto_max_us, base));
}

uint64_t Link::pto_us() const { return std::max<uint64_t>(2 * rtt.srtt_us(), cfg.rto_min_us / 3); }

bool Link::wants_flush(uint64_t now) const {
  if (ack_due_at_ && *ack_due_at_ <= now) return true;
  for (const ROut& o : r_out_) {
    if (!o.acked && (o.lost || o.tx_count == 0)) return true;
  }
  return false;
}

std::optional<uint64_t> Link::next_deadline(uint64_t now) const {
  std::optional<uint64_t> d = ack_due_at_;
  auto m = [&d](uint64_t t) { d = d ? std::min(*d, t) : t; };
  uint64_t rto = rto_us();
  std::optional<uint64_t> newest_unacked;
  for (const ROut& o : r_out_) {
    if (o.acked) continue;
    if (o.lost || o.tx_count == 0) {
      m(std::max(now, next_token_time(now)));
    } else {
      m(o.last_tx + rto);
      newest_unacked = newest_unacked ? std::max(*newest_unacked, o.last_tx) : o.last_tx;
    }
  }
  if (!tlp_fired_ && newest_unacked) m(std::max(*newest_unacked, last_r_tx_) + pto_us());
  return d;
}

uint64_t Link::next_token_time(uint64_t now) const {
  if (tokens_ >= TOKEN || tokens_at_ == 0) return now;
  uint64_t missing = TOKEN - tokens_;
  uint64_t per_us = cfg.budget_per_frame * TOKEN;
  return tokens_at_ + (missing * cfg.frame_us + per_us - 1) / per_us;
}

void Link::on_timers(uint64_t now) {
  uint64_t rto = rto_us();
  bool fired = false;
  for (ROut& o : r_out_) {
    if (!o.acked && !o.lost && o.tx_count > 0 && o.last_tx + rto <= now) {
      o.lost = true;
      fired = true;
    }
  }
  if (fired) {
    ++stats.r_rto_events;
    rto_backoff_ = std::min<uint32_t>(rto_backoff_ + 1, 10);
    return;
  }
  if (!tlp_fired_) {
    uint64_t pto = pto_us();
    for (auto it = r_out_.rbegin(); it != r_out_.rend(); ++it) {
      if (!it->acked && it->tx_count > 0) {
        if (std::max(it->last_tx, last_r_tx_) + pto <= now && !it->lost) {
          it->lost = true;
          tlp_fired_ = true;
          ++stats.r_tlp;
        }
        break;
      }
    }
  }
}

void Link::refill(uint64_t now) {
  uint64_t cap = cfg.budget_per_frame * TOKEN;
  if (tokens_at_ == 0) {
    tokens_ = cap;
    tokens_at_ = now;
    return;
  }
  uint64_t dt = now > tokens_at_ ? now - tokens_at_ : 0;
  // saturating_mul then / frame_us, as link.rs
  const uint64_t mul = cfg.budget_per_frame * TOKEN;
  uint64_t add = (mul != 0 && dt > UINT64_MAX / mul) ? UINT64_MAX : dt * mul;
  add /= std::max<uint64_t>(cfg.frame_us, 1);
  uint64_t sum = tokens_ + add;
  if (sum < tokens_) sum = UINT64_MAX;
  tokens_ = std::min(sum, cap);
  tokens_at_ = now;
}

Header Link::make_header(uint64_t now, uint8_t kind) {
  Header h;
  h.kind = kind;
  h.session_id = session_id;
  h.seq = next_seq_;
  next_seq_ = next_seq_ + 1;  // SEC-3: 0 after SEQ_LAST = used up (no wrap)
  if (echo_ && kind == KIND_DATA) {
    h.echo = true;
    h.t_echo = echo_->first;
    uint64_t held = now > echo_->second ? now - echo_->second : 0;
    h.t_held = uint32_t(std::min<uint64_t>(held, 0xFFFFFFFFull));
  }
  if (kind == KIND_DATA) {
    h.r_ack = r_in_next_;
    h.r_sack = sack_bits();
  }
  h.t_tx = uint32_t(now);
  return h;
}

std::vector<uint8_t> Link::build_raw(uint64_t now, const std::vector<uint8_t>& payload) {
  Header h = make_header(now, KIND_DATA);
  std::vector<uint8_t> buf;
  Writer w(buf);
  h.encode(w);
  size_t room = MAX_DATAGRAM - HEADER_LEN - TAG_LEN;
  w.bytes(payload.data(), std::min(payload.size(), room));
  wmnet::seal_datagram(tx_key_, &buf);
  return buf;
}

void Link::note_sent(uint64_t now, size_t len) {
  ++stats.dgrams_tx;
  stats.bytes_tx += len;
  last_tx_us = now;
}

BuildResult Link::build(uint64_t now, const std::vector<OutItem>& items, bool force, std::optional<size_t> byte_cap) {
  if (next_seq_ == 0) {  // SEC-3: the send key's seq space is used up (never reuse a nonce)
    BuildResult r;
    for (const OutItem& it : items) r.unsent_keys.push_back(it.key);
    return r;
  }
  refill(now);
  enum class Src : uint8_t { Item, R, Sparse };
  struct Cand {
    uint8_t prio;
    uint64_t order;
    Src src;
    size_t idx;
  };
  std::vector<Cand> cands;
  cands.reserve(items.size() + 8);
  for (size_t i = 0; i < items.size(); ++i) cands.push_back({items[i].prio, i, Src::Item, i});
  for (size_t i = 0; i < r_out_.size(); ++i) {
    const ROut& o = r_out_[i];
    if (o.acked) continue;
    if (o.lost) {
      cands.push_back({prio::R_RETX, o.rseq, Src::R, i});
    } else if (o.tx_count == 0) {
      cands.push_back({prio::R_NEW, o.rseq, Src::R, i});
    } else if (o.sparse_left > 0) {
      cands.push_back({prio::SPARSE, o.rseq, Src::Sparse, i});
    }
  }
  std::stable_sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) {
    return a.prio != b.prio ? a.prio < b.prio : a.order < b.order;
  });
  bool ack_due = ack_due_at_ && *ack_due_at_ <= now;
  bool has_real = false;
  for (const Cand& c : cands) {
    if (c.src == Src::R || (c.src == Src::Item && items[c.idx].prio < prio::REDUNDANT)) {
      has_real = true;
      break;
    }
  }
  BuildResult res;
  if (!(force || ack_due || has_real)) {
    for (const OutItem& it : items) res.unsent_keys.push_back(it.key);
    return res;
  }
  size_t cap_left = byte_cap ? *byte_cap : SIZE_MAX;
  std::optional<std::vector<uint8_t>> ext = sack_ext_framed();
  size_t ext_len = ext ? ext->size() : 0;
  std::optional<DatagramBuilder> cur;
  uint64_t cur_origin = 0;
  std::vector<bool> sent(cands.size(), false);
  std::vector<OutDatagram> finished;
  auto sat_sub = [](size_t a, size_t b) { return a > b ? a - b : 0; };
  for (size_t ci = 0; ci < cands.size(); ++ci) {
    const Cand& c = cands[ci];
    const std::vector<uint8_t>* bytes = nullptr;
    uint64_t origin = 0;
    switch (c.src) {
      case Src::Item:
        bytes = &items[c.idx].bytes;
        origin = items[c.idx].origin_us;
        break;
      case Src::R:
        bytes = &r_out_[c.idx].bytes;
        origin = r_out_[c.idx].tx_count == 0 ? r_out_[c.idx].origin_us : 0;
        break;
      case Src::Sparse:
        bytes = &r_out_[c.idx].bytes;
        break;
    }
    if (cur && cur->push(*bytes)) {
      sent[ci] = true;
      if (origin != 0 && (cur_origin == 0 || origin < cur_origin)) cur_origin = origin;
      continue;
    }
    bool opportunistic = c.src == Src::Sparse || (c.src == Src::Item && items[c.idx].prio >= prio::REDUNDANT);
    if (opportunistic) continue;
    if (cur) {
      OutDatagram d{cur->finish(tx_key_), cur_origin};
      cap_left = sat_sub(cap_left, d.bytes.size());
      finished.push_back(std::move(d));
      cur.reset();
      cur_origin = 0;
    }
    size_t need = HEADER_LEN + TAG_LEN + ext_len + bytes->size();
    if (tokens_ < TOKEN || cap_left < need) {
      ++stats.budget_deferred;
      continue;
    }
    tokens_ -= TOKEN;
    Header h = make_header(now, KIND_DATA);
    cur.emplace(h, std::min(cap_left, MAX_DATAGRAM));
    if (ext) cur->push(*ext);
    bool ok = cur->push(*bytes);
    sent[ci] = ok;
    cur_origin = origin;
  }
  if (cur) {
    finished.push_back(OutDatagram{cur->finish(tx_key_), cur_origin});
    cur.reset();
  }
  if (finished.empty() && (force || ack_due) && tokens_ >= TOKEN && cap_left >= HEADER_LEN + TAG_LEN + ext_len) {
    tokens_ -= TOKEN;
    Header h = make_header(now, KIND_DATA);
    DatagramBuilder b(h);
    if (ext) b.push(*ext);
    finished.push_back(OutDatagram{b.finish(tx_key_), 0});
    ++stats.ack_only_tx;
  }
  bool any_r_new = false, any_r = false;
  for (size_t ci = 0; ci < cands.size(); ++ci) {
    const Cand& c = cands[ci];
    switch (c.src) {
      case Src::Item:
        if (!sent[ci]) res.unsent_keys.push_back(items[c.idx].key);
        break;
      case Src::R:
        if (sent[ci]) {
          ROut& o = r_out_[c.idx];
          if (o.tx_count == 0) {
            o.first_tx = now;
            ++stats.r_tx_first;
            any_r_new = true;
            if (o.sparse) o.sparse_left = cfg.sparse_repeats;
          } else {
            ++stats.r_retx;
          }
          ++o.tx_count;
          o.last_tx = now;
          o.lost = false;
          any_r = true;
        }
        break;
      case Src::Sparse:
        if (sent[ci]) {
          ROut& o = r_out_[c.idx];
          if (o.sparse_left) --o.sparse_left;
        }
        break;
    }
  }
  if (any_r) last_r_tx_ = now;
  if (any_r_new) tlp_fired_ = false;
  if (!finished.empty()) {
    ack_due_at_.reset();
    last_tx_us = now;
    for (const auto& d : finished) {
      ++stats.dgrams_tx;
      stats.bytes_tx += d.bytes.size();
    }
  }
  res.datagrams = std::move(finished);
  return res;
}

}  // namespace lansrv
