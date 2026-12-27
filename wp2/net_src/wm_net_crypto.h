// wm_net_crypto.h -- SHA-256, HMAC-SHA256, HKDF-SHA256, B2W/3 tickets and the
// lanes' AEAD for the runner-side network client "wmnet" (bomberman-lt2 PLAN
// §4.1; wire spec net/blt2-net/PROTOCOL.md §1, Rust reference
// src/proto/crypto.rs; SEC-3, 3.5).
//
//   PRK   = HKDF-Extract(salt = "B2W/3 ticket", IKM = ticket_secret)
//   k_c2s = HKDF-Expand(PRK, "B2W/3 c2s" | ticket_id | u64le(session_id), 32)
//   k_s2c = HKDF-Expand(PRK, "B2W/3 s2c" | ticket_id | u64le(session_id), 32)
//   nonce = u32le(seq) | u64le(session_id)[0..7] | dir   (dir 0x01 c2s, 0x02 s2c)
//   datagram = clear part (AAD) | ChaCha20-Poly1305(k_dir, nonce, AAD, rest) | tag[16]
//
// The portable SHA-256 (FIPS 180-4) is used for key derivation and is checked
// against FIPS/RFC 4231/RFC 5869 vectors by tests/wm_net_golden_test.cpp. The
// AEAD is Monocypher 4.0.2's IETF ChaCha20-Poly1305 (RFC 8439), the copy SEC-2
// vendored in app20/third_party/monocypher, compiled into wm_net_crypto.cpp
// inside a private namespace (no symbol meets the app's own copy).
//
// Pure functions, no global state: safe from any thread.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace wmnet {

struct Sha256 {
    uint32_t h[8];
    uint64_t total = 0;  // bytes absorbed
    uint8_t buf[64];
    size_t buflen = 0;

    Sha256() { reset(); }
    void reset();
    void update(const void* data, size_t len);
    void final(uint8_t out[32]);
};

void sha256(const void* data, size_t len, uint8_t out[32]);

// Portable HMAC-SHA256 (any key length).
void hmac_sha256(const void* key, size_t key_len, const void* msg, size_t msg_len,
                 uint8_t out[32]);

// RFC 5869 HKDF-SHA256.
void hkdf_extract(const void* salt, size_t salt_len, const void* ikm, size_t ikm_len,
                  uint8_t prk[32]);
// okm_len <= 255*32. Returns false otherwise.
bool hkdf_expand(const uint8_t prk[32], const void* info, size_t info_len, uint8_t* okm,
                 size_t okm_len);

// Constant-time comparison.
bool ct_equal(const uint8_t* a, const uint8_t* b, size_t n);

constexpr size_t AEAD_TAG_LEN = 16;
constexpr uint8_t DIR_C2S = 0x01;  // runner / spectator -> relay
constexpr uint8_t DIR_S2C = 0x02;  // relay -> runner / spectator
// The last seq a sender may use under one key (a sender never wraps).
constexpr uint32_t SEQ_LAST = 0xFFFFFFFFu;

// nonce = u32le(seq) | u64le(session_id)[0..7] | dir.
void lane_nonce(uint8_t dir, uint64_t session_id, uint32_t seq, uint8_t out[12]);

// One direction of a lane session: a ChaCha20-Poly1305 key and the nonce's
// direction byte. A (key, nonce) pair must never be used twice: callers give
// every datagram its own seq.
class LaneKey {
public:
    LaneKey();
    LaneKey(const uint8_t key[32], uint8_t dir);
    // buf[0 .. clear) is the AAD, buf[clear .. len) is encrypted in place; the
    // 16-byte tag goes to tag_out.
    void seal(uint64_t session_id, uint32_t seq, uint8_t* buf, size_t len, size_t clear,
              uint8_t tag_out[16]) const;
    // d = clear | ciphertext | tag(16), n bytes. On a good tag the ciphertext is
    // replaced by the plaintext (in place) and true is returned; otherwise d is
    // untouched.
    bool open(uint64_t session_id, uint32_t seq, uint8_t* d, size_t n, size_t clear) const;
    uint8_t dir() const { return dir_; }
    static const char* backend();  // "monocypher"

private:
    uint8_t key_[32];
    uint8_t dir_;
};

struct SessionKeys {
    LaneKey c2s;  // runner -> relay
    LaneKey s2c;  // relay -> runner
};

// A lobby-issued (or dev) ticket. Text form b2t1.<32 hex id>.<64 hex secret>.
struct Ticket {
    std::array<uint8_t, 16> id{};
    std::array<uint8_t, 32> secret{};

    // Deterministic development ticket for `blt2-server --dev-room`
    // (Rust Ticket::dev): id = HMAC(dev_secret, "B2W/2 dev id" | room | 00 slot)[..16],
    // secret = HMAC(dev_secret, "B2W/2 dev secret" | id). The relay accepts
    // dev tickets only from loopback/private source addresses.
    static Ticket dev(const std::string& dev_secret, const std::string& room, uint8_t slot);
    static bool parse(const std::string& text, Ticket* out);
    std::string encode() const;  // contains the secret: never log it (it crosses the network only inside B2L/3)
    void derive_raw(uint64_t session_id, uint8_t c2s[32], uint8_t s2c[32]) const;
    SessionKeys session_keys(uint64_t session_id) const;
};

std::string to_hex(const uint8_t* p, size_t n);
bool from_hex(const std::string& s, std::vector<uint8_t>* out);

}  // namespace wmnet
