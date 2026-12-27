// app20/voice/crypto.h -- SHA-256, HMAC-SHA256, HKDF-SHA256 and the B2V/2 AEAD for the voice wire (V3-VOICE,
// docs/V3_VOICE.md; SEC-3 3.5: ChaCha20-Poly1305 from SEC-2's vendored Monocypher 4.0.2, compiled into crypto.cpp in a
// private namespace, as wp2/net_src/wm_net_crypto.cpp does).
//
// A small portable copy of what the B2W/2 client has in wp2/net_src/wm_net_crypto.* (that file is frozen and part of
// the network identity; the voice layer keeps its own so it links without wmnet, e.g. in app_tests). Checked against
// the FIPS 180-4 / RFC 4231 / RFC 5869 vectors and the Rust server's golden voice vectors (tests/voice_tests).
// Pure functions, no global state.
#pragma once

#include <cstddef>
#include <cstdint>

namespace blt2::voice {

struct Sha256 {
  uint32_t h[8];
  uint64_t total = 0;
  uint8_t buf[64];
  size_t buflen = 0;
  Sha256() { reset(); }
  void reset();
  void update(const void* data, size_t len);
  void final(uint8_t out[32]);
};

void sha256(const void* data, size_t len, uint8_t out[32]);
void hmac_sha256(const void* key, size_t key_len, const void* msg, size_t msg_len, uint8_t out[32]);
void hkdf_extract(const void* salt, size_t salt_len, const void* ikm, size_t ikm_len, uint8_t prk[32]);
bool hkdf_expand(const uint8_t prk[32], const void* info, size_t info_len, uint8_t* okm, size_t okm_len);
bool ct_equal(const uint8_t* a, const uint8_t* b, size_t n);

constexpr size_t kAeadTagLen = 16;
constexpr uint8_t kDirC2S = 0x01, kDirS2C = 0x02;

// nonce = u32le(seq) | u64le(session_id)[0..7] | dir (the Rust crate's proto::crypto::lane_nonce).
void lane_nonce(uint8_t dir, uint64_t session_id, uint32_t seq, uint8_t out[12]);

// One direction of a voice session: a ChaCha20-Poly1305 (RFC 8439) key and the nonce's direction byte.
class LaneKey {
 public:
  LaneKey();
  LaneKey(const uint8_t key[32], uint8_t dir);
  // buf[0 .. clear) is the AAD, buf[clear .. len) is encrypted in place, the tag goes to tag_out.
  void seal(uint64_t session_id, uint32_t seq, uint8_t* buf, size_t len, size_t clear, uint8_t tag_out[16]) const;
  // d = clear | ciphertext | tag(16): on a good tag the ciphertext becomes the plaintext (in place) and true.
  bool open(uint64_t session_id, uint32_t seq, uint8_t* d, size_t n, size_t clear) const;

 private:
  uint8_t key_[32];
  uint8_t dir_;
};

}  // namespace blt2::voice
