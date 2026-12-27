// app20/spect/splr.cpp -- SPLR v1 decoder (see splr.h). A line-by-line twin of the Rust Decoder in
// net/blt2-net/src/splr.rs; both pass the 13 golden vectors of net/blt2-net/tests/golden/splr_v1_vectors.txt.
#include "spect/splr.h"

#include <cstring>

namespace blt2::spect {

namespace {

constexpr uint8_t F_E = 0x01, F_B = 0x02, F_L = 0x04, F_N = 0x08, F_RNG = 0x10, F_RUN = 0x20;
constexpr uint8_t K_ESC = 254, K_MAX = 253;

inline int popc8(uint8_t b) {
  int c = 0;
  for (; b; b &= static_cast<uint8_t>(b - 1)) ++c;
  return c;
}

inline bool rng_mode(uint8_t bitmap, uint16_t data_len) { return data_len == 32 && bitmap != 0; }

inline void put32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

inline bool rd_u8(const uint8_t* b, size_t len, size_t& p, uint8_t& x) {
  if (p >= len) return false;
  x = b[p++];
  return true;
}

// Minimal unsigned LEB128 of at most `bits` bits (32 or 64).
SplrError rd_varint(const uint8_t* b, size_t len, size_t& p, unsigned bits, uint64_t& v) {
  v = 0;
  unsigned sh = 0;
  for (;;) {
    uint8_t x;
    if (!rd_u8(b, len, p, x)) return SplrError::Truncated;
    const uint64_t low = x & 0x7F;
    if (sh >= bits || (bits - sh < 7 && (low >> (bits - sh)) != 0)) return SplrError::Varint;
    v |= low << sh;
    if (!(x & 0x80)) {
      if (x == 0 && sh > 0) return SplrError::Varint;   // not minimal
      return SplrError::Ok;
    }
    sh += 7;
  }
}

}  // namespace

uint32_t splr_lcg(uint32_t x) { return x * 0x5D588B65u + 0x269EC3u; }

const char* splr_error_name(SplrError e) {
  switch (e) {
    case SplrError::Ok: return "Ok";
    case SplrError::Truncated: return "Truncated";
    case SplrError::Varint: return "Varint";
    case SplrError::Run: return "Run";
    case SplrError::RunArgs: return "RunArgs";
    case SplrError::Flags: return "Flags";
    case SplrError::ChunkStart: return "ChunkStart";
    case SplrError::Epoch: return "Epoch";
    case SplrError::Dn: return "Dn";
    case SplrError::Size: return "Size";
    case SplrError::RngFlag: return "RngFlag";
    case SplrError::K: return "K";
    case SplrError::SeatMask: return "SeatMask";
    case SplrError::ChangeMask: return "ChangeMask";
    case SplrError::LeftOver: return "LeftOver";
    case SplrError::Count: return "Count";
  }
  return "?";
}

void SplrDecoder::reset() {
  first_ = true;
  pe_ = pn_ = prng_ = 0;
  pb_ = 0;
  pd_ = 0;
  left_ = 0;
  rk_ = 0;
  std::memset(prev_, 0, sizeof prev_);
}

SplrError SplrDecoder::decode(const uint8_t* data, size_t len, size_t count, std::vector<SplrSet>& out) {
  if (count == 0 || count > kSplrChunkSets) return SplrError::Count;
  if (data == nullptr) len = 0;
  Rd rd{data, len, 0};
  const size_t base = out.size();
  out.resize(base + count);
  for (size_t i = 0; i < count; ++i) {
    const SplrError e = one(rd, count - i, out[base + i]);
    if (e != SplrError::Ok) {
      out.resize(base + i);
      return e;
    }
  }
  if (rd.p != len || left_ != 0) return SplrError::LeftOver;
  return SplrError::Ok;
}

void SplrDecoder::idle(SplrSet& s) {
  const uint32_t n = pn_ + 1u;
  const size_t dl = pd_;
  const bool rm = rng_mode(pb_, pd_);
  uint32_t srng = prng_;
  if (rm)
    for (unsigned i = 0; i < rk_; ++i) srng = splr_lcg(srng);
  size_t at = 0;
  for (int a = 0; a < 8; ++a) {
    if (!((pb_ >> a) & 1)) continue;
    if (rm) put32(&prev_[a][12], srng);
    std::memcpy(&s.data[at], prev_[a], dl);
    at += dl;
  }
  pn_ = n;
  prng_ = srng;
  --left_;
  s.epoch = pe_;
  s.n = n;
  s.bitmap = pb_;
  s.data_len = pd_;
  s.size = static_cast<uint16_t>(at);
}

SplrError SplrDecoder::one(Rd& rd, size_t remaining, SplrSet& s) {
  if (left_ > 0) {
    idle(s);
    return SplrError::Ok;
  }
  uint8_t flags;
  if (!rd_u8(rd.b, rd.len, rd.p, flags)) return SplrError::Truncated;
  uint64_t v;
  SplrError e;
  if (flags & F_RUN) {
    if (flags != F_RUN || first_) return SplrError::Run;
    uint8_t k;
    if (!rd_u8(rd.b, rd.len, rd.p, k)) return SplrError::Truncated;
    if ((e = rd_varint(rd.b, rd.len, rd.p, 32, v)) != SplrError::Ok) return e;
    if (k > K_MAX || v == 0 || v > remaining || (k != 0 && !rng_mode(pb_, pd_))) return SplrError::RunArgs;
    rk_ = k;
    left_ = static_cast<uint32_t>(v);
    idle(s);
    return SplrError::Ok;
  }
  if (flags & 0xC0) return SplrError::Flags;
  if (first_ && (flags & (F_E | F_B | F_L)) != (F_E | F_B | F_L)) return SplrError::ChunkStart;
  uint32_t ep = pe_, n = pn_ + 1u;
  uint8_t b = pb_;
  uint16_t l = pd_;
  if (flags & F_E) {
    if ((e = rd_varint(rd.b, rd.len, rd.p, 32, v)) != SplrError::Ok) return e;
    ep = static_cast<uint32_t>(v);
    if ((e = rd_varint(rd.b, rd.len, rd.p, 32, v)) != SplrError::Ok) return e;
    n = static_cast<uint32_t>(v);
    if (!first_ && ep == pe_) return SplrError::Epoch;
  } else if (flags & F_N) {
    if ((e = rd_varint(rd.b, rd.len, rd.p, 32, v)) != SplrError::Ok) return e;
    if (v < 2) return SplrError::Dn;
    n = pn_ + static_cast<uint32_t>(v);
  }
  if (flags & F_B)
    if (!rd_u8(rd.b, rd.len, rd.p, b)) return SplrError::Truncated;
  if (flags & F_L) {
    if ((e = rd_varint(rd.b, rd.len, rd.p, 32, v)) != SplrError::Ok) return e;
    if (v > kSplrRecMax) return SplrError::Size;
    l = static_cast<uint16_t>(v);
  }
  const size_t dl = l;
  const int seats = popc8(b);
  if (static_cast<size_t>(seats) * dl > kSplrRecMax) return SplrError::Size;
  if ((flags & F_L) && !first_) std::memset(prev_, 0, sizeof prev_);
  const bool rm = rng_mode(b, l);
  uint32_t srng = prng_;
  if (flags & F_RNG) {
    if (!rm) return SplrError::RngFlag;
    uint8_t k;
    if (!rd_u8(rd.b, rd.len, rd.p, k)) return SplrError::Truncated;
    if (k == K_ESC) {
      uint8_t w[4];
      for (uint8_t& x : w)
        if (!rd_u8(rd.b, rd.len, rd.p, x)) return SplrError::Truncated;
      srng = static_cast<uint32_t>(w[0]) | static_cast<uint32_t>(w[1]) << 8 | static_cast<uint32_t>(w[2]) << 16 |
             static_cast<uint32_t>(w[3]) << 24;
    } else if (k >= 1 && k <= K_MAX) {
      for (unsigned i = 0; i < k; ++i) srng = splr_lcg(srng);
    } else {
      return SplrError::K;
    }
  }
  uint8_t seatmask = 0;
  if (seats > 0)
    if (!rd_u8(rd.b, rd.len, rd.p, seatmask)) return SplrError::Truncated;
  if (seats < 8 && (seatmask >> seats) != 0) return SplrError::SeatMask;
  size_t at = 0;
  int i = 0;
  for (int a = 0; a < 8; ++a) {
    if (!((b >> a) & 1)) continue;
    uint8_t* r = &s.data[at];
    std::memcpy(r, prev_[a], dl);
    if (rm) put32(r + 12, srng);
    if ((seatmask >> i) & 1) {
      if (dl <= 64) {
        uint64_t cm;
        if ((e = rd_varint(rd.b, rd.len, rd.p, 64, cm)) != SplrError::Ok) return e;
        if (cm == 0 || (dl < 64 && (cm >> dl) != 0)) return SplrError::ChangeMask;
        for (size_t q = 0; q < dl; ++q)
          if ((cm >> q) & 1)
            if (!rd_u8(rd.b, rd.len, rd.p, r[q])) return SplrError::Truncated;
      } else {
        if (rd.len - rd.p < dl) return SplrError::Truncated;
        std::memcpy(r, rd.b + rd.p, dl);
        rd.p += dl;
      }
    }
    at += dl;
    ++i;
  }
  at = 0;
  for (int a = 0; a < 8; ++a) {
    if (!((b >> a) & 1)) continue;
    std::memcpy(prev_[a], &s.data[at], dl);
    std::memset(prev_[a] + dl, 0, kSplrRecMax - dl);
    at += dl;
  }
  first_ = false;
  pe_ = ep;
  pn_ = n;
  pb_ = b;
  pd_ = l;
  prng_ = srng;
  s.epoch = ep;
  s.n = n;
  s.bitmap = b;
  s.data_len = l;
  s.size = static_cast<uint16_t>(at);
  return SplrError::Ok;
}

}  // namespace blt2::spect
