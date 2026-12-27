// app20/voice/crypto.cpp -- see crypto.h.
#include "voice/crypto.h"

#include <cstring>

// SEC-3: Monocypher 4.0.2 (SEC-2's vendored copy, unmodified; CC-0) in a private namespace: voice/ links without the
// app's extern "C" copy (app_tests, the Switch lansrv build) and never clashes with it.
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wpragmas"
#pragma GCC diagnostic ignored "-Wunknown-warning-option"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wcast-align"
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wuseless-cast"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#define MONOCYPHER_CPP_NAMESPACE blt2_voice_mono
#include "../third_party/monocypher/monocypher.c"
#undef MONOCYPHER_CPP_NAMESPACE
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

namespace blt2::voice {
namespace {

constexpr uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
    0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
    0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
    0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void block(uint32_t h[8], const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; ++i) w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 | p[4 * i + 3];
  for (int i = 16; i < 64; ++i) {
    const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
  for (int i = 0; i < 64; ++i) {
    const uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    const uint32_t ch = (e & f) ^ (~e & g);
    const uint32_t t1 = hh + S1 + ch + K[i] + w[i];
    const uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
    const uint32_t t2 = S0 + mj;
    hh = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
  h[4] += e;
  h[5] += f;
  h[6] += g;
  h[7] += hh;
}

}  // namespace

void Sha256::reset() {
  static constexpr uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  std::memcpy(h, init, sizeof h);
  total = 0;
  buflen = 0;
}

void Sha256::update(const void* data, size_t len) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  total += len;
  if (buflen) {
    const size_t n = len < 64 - buflen ? len : 64 - buflen;
    std::memcpy(buf + buflen, p, n);
    buflen += n;
    p += n;
    len -= n;
    if (buflen == 64) {
      block(h, buf);
      buflen = 0;
    }
  }
  while (len >= 64) {
    block(h, p);
    p += 64;
    len -= 64;
  }
  if (len) {
    std::memcpy(buf, p, len);
    buflen = len;
  }
}

void Sha256::final(uint8_t out[32]) {
  const uint64_t bits = total * 8;
  const uint8_t pad = 0x80;
  update(&pad, 1);
  const uint8_t zero = 0;
  while (buflen != 56) update(&zero, 1);
  uint8_t len[8];
  for (int i = 0; i < 8; ++i) len[i] = uint8_t(bits >> (56 - 8 * i));
  update(len, 8);
  for (int i = 0; i < 8; ++i) {
    out[4 * i] = uint8_t(h[i] >> 24);
    out[4 * i + 1] = uint8_t(h[i] >> 16);
    out[4 * i + 2] = uint8_t(h[i] >> 8);
    out[4 * i + 3] = uint8_t(h[i]);
  }
}

void sha256(const void* data, size_t len, uint8_t out[32]) {
  Sha256 s;
  s.update(data, len);
  s.final(out);
}

void hmac_sha256(const void* key, size_t key_len, const void* msg, size_t msg_len, uint8_t out[32]) {
  uint8_t k[64] = {0};
  if (key_len > 64) sha256(key, key_len, k);
  else std::memcpy(k, key, key_len);
  uint8_t ip[64], op[64];
  for (int i = 0; i < 64; ++i) {
    ip[i] = uint8_t(k[i] ^ 0x36);
    op[i] = uint8_t(k[i] ^ 0x5c);
  }
  Sha256 a;
  a.update(ip, 64);
  a.update(msg, msg_len);
  uint8_t inner[32];
  a.final(inner);
  Sha256 b;
  b.update(op, 64);
  b.update(inner, 32);
  b.final(out);
}

void hkdf_extract(const void* salt, size_t salt_len, const void* ikm, size_t ikm_len, uint8_t prk[32]) {
  hmac_sha256(salt, salt_len, ikm, ikm_len, prk);
}

bool hkdf_expand(const uint8_t prk[32], const void* info, size_t info_len, uint8_t* okm, size_t okm_len) {
  if (okm_len > 255 * 32) return false;
  uint8_t t[32];
  size_t tlen = 0, done = 0;
  uint8_t ctr = 1;
  uint8_t msg[32 + 512 + 1];
  if (info_len > 512) return false;
  while (done < okm_len) {
    size_t m = 0;
    std::memcpy(msg, t, tlen);
    m += tlen;
    std::memcpy(msg + m, info, info_len);
    m += info_len;
    msg[m++] = ctr++;
    hmac_sha256(prk, 32, msg, m, t);
    tlen = 32;
    const size_t n = okm_len - done < 32 ? okm_len - done : 32;
    std::memcpy(okm + done, t, n);
    done += n;
  }
  return true;
}

bool ct_equal(const uint8_t* a, const uint8_t* b, size_t n) {
  uint8_t d = 0;
  for (size_t i = 0; i < n; ++i) d |= uint8_t(a[i] ^ b[i]);
  return d == 0;
}

void lane_nonce(uint8_t dir, uint64_t session_id, uint32_t seq, uint8_t out[12]) {
  for (int i = 0; i < 4; ++i) out[i] = uint8_t(seq >> (8 * i));
  for (int i = 0; i < 7; ++i) out[4 + i] = uint8_t(session_id >> (8 * i));
  out[11] = dir;
}

LaneKey::LaneKey() : dir_(0) { std::memset(key_, 0, sizeof key_); }

LaneKey::LaneKey(const uint8_t key[32], uint8_t dir) : dir_(dir) { std::memcpy(key_, key, 32); }

void LaneKey::seal(uint64_t session_id, uint32_t seq, uint8_t* buf, size_t len, size_t clear, uint8_t tag_out[16]) const {
  if (clear > len) clear = len;
  uint8_t nonce[12];
  lane_nonce(dir_, session_id, seq, nonce);
  blt2_voice_mono::crypto_aead_ctx ctx;
  blt2_voice_mono::crypto_aead_init_ietf(&ctx, key_, nonce);
  blt2_voice_mono::crypto_aead_write(&ctx, buf + clear, tag_out, buf, clear, buf + clear, len - clear);
  blt2_voice_mono::crypto_wipe(&ctx, sizeof ctx);
}

bool LaneKey::open(uint64_t session_id, uint32_t seq, uint8_t* d, size_t n, size_t clear) const {
  if (n < clear + kAeadTagLen) return false;
  uint8_t nonce[12];
  lane_nonce(dir_, session_id, seq, nonce);
  blt2_voice_mono::crypto_aead_ctx ctx;
  blt2_voice_mono::crypto_aead_init_ietf(&ctx, key_, nonce);
  const int bad =
      blt2_voice_mono::crypto_aead_read(&ctx, d + clear, d + n - kAeadTagLen, d, clear, d + clear, n - kAeadTagLen - clear);
  blt2_voice_mono::crypto_wipe(&ctx, sizeof ctx);
  return bad == 0;
}

}  // namespace blt2::voice
