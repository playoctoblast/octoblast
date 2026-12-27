// app20/lansrv/src/splr_enc.cpp -- see splr_enc.h (splr.rs Encoder::push, line for line).
#include "splr_enc.h"

#include <cstring>

namespace lansrv::splr {

namespace {

inline uint32_t lcg(uint32_t x) { return x * 0x5D588B65u + 0x00269EC3u; }

// LCG steps from a to b: 0 when equal, 1..=253, else none
std::optional<uint8_t> steps(uint32_t a, uint32_t b) {
  if (a == b) return uint8_t(0);
  uint32_t x = a;
  for (unsigned k = 1; k <= K_MAX; ++k) {
    x = lcg(x);
    if (x == b) return static_cast<uint8_t>(k);
  }
  return std::nullopt;
}

void put_varint(std::vector<uint8_t>* o, uint64_t v) {
  while (v >= 0x80) {
    o->push_back(static_cast<uint8_t>((v & 0x7F) | 0x80));
    v >>= 7;
  }
  o->push_back(static_cast<uint8_t>(v));
}

size_t varint_len(uint64_t v) {
  size_t n = 1;
  while (v >= 0x80) {
    v >>= 7;
    ++n;
  }
  return n;
}

inline uint32_t rd_u32(const uint8_t* b, size_t at) {
  return uint32_t(b[at]) | (uint32_t(b[at + 1]) << 8) | (uint32_t(b[at + 2]) << 16) | (uint32_t(b[at + 3]) << 24);
}

inline int popcount8(uint8_t b) {
  int c = 0;
  for (; b; b &= static_cast<uint8_t>(b - 1)) ++c;
  return c;
}

}  // namespace

size_t Encoder::pending_len() const { return run_ ? 2 + varint_len(run_->second) : 0; }

void Encoder::flush(std::vector<uint8_t>* out) {
  if (!run_) return;
  out->push_back(F_RUN);
  out->push_back(run_->first);
  put_varint(out, run_->second);
  run_.reset();
}

EncError Encoder::push(uint32_t epoch, uint32_t n, uint16_t bitmap, uint16_t data_len, const uint8_t* data, size_t len,
                       std::vector<uint8_t>* out) {
  if (bitmap > 0xFF) return EncError::Bitmap;
  const uint8_t b = static_cast<uint8_t>(bitmap);
  const size_t seats = static_cast<size_t>(popcount8(b));
  const size_t dl = data_len;
  if (dl > REC_MAX || seats * dl > REC_MAX) return EncError::Size;
  if (len != seats * dl) return EncError::DataLen;
  const bool e_f = first_ || epoch != pe_;
  const bool b_f = first_ || b != pb_;
  const bool l_f = first_ || data_len != pd_;
  const uint32_t dn = e_f ? 0 : n - pn_;
  const bool n_f = !e_f && dn != 1;
  if (!e_f && dn == 0) return EncError::Repeat;
  if (l_f && !first_) prev_ = {};
  const bool rm = data_len == 32 && b != 0;
  const uint32_t srng = rm ? rd_u32(data, 12) : prng_;
  uint8_t seatmask = 0;
  uint64_t cms[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  size_t i = 0;
  for (int a = 0; a < 8; ++a) {
    if (((b >> a) & 1) == 0) continue;
    const uint8_t* r = data + i * dl;
    std::array<uint8_t, REC_MAX> exp{};
    std::memcpy(exp.data(), prev_[a].data(), dl);
    if (rm) {
      exp[12] = static_cast<uint8_t>(srng);
      exp[13] = static_cast<uint8_t>(srng >> 8);
      exp[14] = static_cast<uint8_t>(srng >> 16);
      exp[15] = static_cast<uint8_t>(srng >> 24);
    }
    bool changed;
    if (dl <= 64) {
      uint64_t m = 0;
      for (size_t q = 0; q < dl; ++q)
        if (r[q] != exp[q]) m |= uint64_t(1) << q;
      cms[i] = m;
      changed = m != 0;
    } else {
      changed = std::memcmp(r, exp.data(), dl) != 0;
    }
    if (changed) seatmask = static_cast<uint8_t>(seatmask | (1u << i));
    ++i;
  }
  const std::optional<uint8_t> k = rm ? steps(prng_, srng) : std::optional<uint8_t>(uint8_t(0));
  const bool idle = !first_ && !e_f && !b_f && !l_f && dn == 1 && seatmask == 0 && k.has_value();
  if (idle) {
    const uint8_t kk = k.value_or(0);
    if (run_ && run_->first == kk) {
      ++run_->second;
    } else {
      flush(out);
      run_ = std::make_pair(kk, uint32_t(1));
    }
    pn_ = n;
    prng_ = srng;
    return EncError::None;
  }
  flush(out);
  uint8_t flags = 0;
  if (e_f) flags |= F_E;
  if (b_f) flags |= F_B;
  if (l_f) flags |= F_L;
  if (n_f) flags |= F_N;
  const bool rng_f = rm && srng != prng_;
  if (rng_f) flags |= F_RNG;
  out->push_back(flags);
  if (e_f) {
    put_varint(out, epoch);
    put_varint(out, n);
  } else if (n_f) {
    put_varint(out, dn);
  }
  if (b_f) out->push_back(b);
  if (l_f) put_varint(out, data_len);
  if (rng_f) {
    if (k && *k >= 1) {
      out->push_back(*k);
    } else {
      out->push_back(K_ESC);
      for (int s = 0; s < 4; ++s) out->push_back(static_cast<uint8_t>(srng >> (8 * s)));
    }
  }
  if (seats > 0) out->push_back(seatmask);
  i = 0;
  for (int a = 0; a < 8; ++a) {
    if (((b >> a) & 1) == 0) continue;
    const uint8_t* r = data + i * dl;
    if ((seatmask >> i) & 1) {
      if (dl <= 64) {
        put_varint(out, cms[i]);
        for (size_t q = 0; q < dl; ++q)
          if ((cms[i] >> q) & 1) out->push_back(r[q]);
      } else {
        out->insert(out->end(), r, r + dl);
      }
    }
    std::memcpy(prev_[a].data(), r, dl);
    std::memset(prev_[a].data() + dl, 0, REC_MAX - dl);
    ++i;
  }
  first_ = false;
  pe_ = epoch;
  pn_ = n;
  pb_ = b;
  pd_ = data_len;
  prng_ = srng;
  return EncError::None;
}

void Splr1::push(uint32_t epoch, uint32_t n, uint16_t bitmap, uint16_t data_len, const std::vector<uint8_t>& data) {
  if (failed_) return;
  if (enc_.push(epoch, n, bitmap, data_len, data.data(), data.size(), &buf_) != EncError::None) failed_ = true;
}

std::vector<uint8_t> Splr1::take_batch() {
  enc_.flush(&buf_);
  std::vector<uint8_t> v(buf_.begin(), buf_.end());
  buf_.clear();
  return v;
}

}  // namespace lansrv::splr
