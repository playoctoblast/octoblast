// app20/voice/wire.h -- the B2V/2 voice wire, client side (V3-VOICE; SEC-3 3.5; the Rust reference is net/blt2-net
// src/voice/mod.rs, byte-exact examples in net/blt2-net/tests/golden/b2v1_vectors.txt (name kept; B2V/2 content),
// checked by tests/voice_tests).
//
//   datagram   magic B2 56 | version 2 | kind u8 | session_id u64 | seq u32 | sealed body | tag[16]   (little endian)
//   keys       PRK   = HKDF-Extract(salt = "B2V/2 voice", IKM = the seat's lobby voice_key)
//              k_c2s = HKDF-Expand(PRK, "B2V/2 c2s" | u8 len | room_id | u8 slot | u64le session_id, 32)  (s2c alike)
//   seal       ChaCha20-Poly1305(k_dir, nonce = u32le(seq) | session_id[0..7] | dir, AAD = the header; a HELLO is all AAD)
// The voice stream goes to the room server's UDP port (the relay's), next to but never inside the game's B2W/3 stream.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "voice/crypto.h"

namespace blt2::voice {

constexpr uint8_t kMagic0 = 0xB2, kMagic1 = 0x56, kVersion = 2;
constexpr uint16_t kProto = 2;
constexpr size_t kHdrLen = 16, kTagLen = kAeadTagLen, kMinDgram = kHdrLen + kTagLen, kMaxDgram = 640, kMaxOpus = 400, kMaxRoomId = 32;
constexpr int kFrameMs = 20;
constexpr int kRate = 48000;                        // Opus, mono
constexpr int kFrameSamples = kRate * kFrameMs / 1000;   // 960

namespace kind {
constexpr uint8_t Hello = 1, Welcome = 2, Reject = 3, Frame = 4, FrameFwd = 5, Ping = 6, Pong = 7, Bye = 8;
}
namespace frame_flag {
constexpr uint8_t Start = 0x01, End = 0x02, All = 0x03;
}
namespace reject {
constexpr uint8_t Proto = 1, Stale = 2, Full = 3;
}
namespace bye {
constexpr uint8_t Quit = 0, Replaced = 1, Removed = 2, Timeout = 3;
}

struct Keys {
  LaneKey c2s, s2c;
};
void derive_raw(const std::string& token, const std::string& room_id, uint8_t slot, uint64_t session_id, uint8_t c2s[32],
                uint8_t s2c[32]);
Keys derive_keys(const std::string& token, const std::string& room_id, uint8_t slot, uint64_t session_id);

struct Header {
  uint8_t kind = 0;
  uint64_t session_id = 0;
  uint32_t seq = 0;
};
inline bool is_voice(const uint8_t* d, size_t n) { return n >= 2 && d[0] == kMagic0 && d[1] == kMagic1; }
std::optional<Header> parse_header(const uint8_t* d, size_t n);
std::vector<uint8_t> seal(uint8_t kind, uint64_t session_id, uint32_t seq, const std::vector<uint8_t>& body, const LaneKey& key);
// The clear (AAD) part of a datagram of `kind` whose header and body are `len` bytes (no tag): the header; a HELLO whole.
size_t clear_len(uint8_t kind, size_t len);
// Open a datagram that parse_header accepted, in place (the body becomes plaintext, the tag stays at the end): true when
// the tag verified under `key`.
bool open(uint8_t* d, size_t n, const LaneKey& key);
// True when `d` would open under `key` (a copy is opened; tests and checks that keep the sealed bytes).
bool verify(const uint8_t* d, size_t n, const LaneKey& key);

struct Hello {
  std::string room_id;
  uint8_t slot = 0;
  uint64_t client_time_ms = 0;
  uint16_t proto = kProto;
  std::vector<uint8_t> encode() const;
};
struct Welcome {
  uint16_t proto = 0;
  uint8_t frame_ms = 0, max_speakers = 0;
  uint16_t member_kbps = 0;
  uint8_t members = 0;
  uint32_t room_kbps = 0;
  static std::optional<Welcome> decode(const uint8_t* b, size_t n);
};
struct Frame {
  uint32_t frame_seq = 0;
  uint8_t flags = 0, level = 0;
  uint32_t t_send_us = 0;
  std::vector<uint8_t> opus;
  std::vector<uint8_t> encode() const;
  static std::optional<Frame> decode(const uint8_t* b, size_t n);
};
// FRAME_FWD body: from_slot, rsv, FRAME body
std::optional<std::pair<uint8_t, Frame>> decode_fwd(const uint8_t* b, size_t n);
std::vector<uint8_t> ping_body(uint32_t nonce, bool talking);
struct Pong {
  uint32_t nonce = 0;
  uint8_t members = 0, talking = 0;
};
std::optional<Pong> decode_pong(const uint8_t* b, size_t n);
std::vector<uint8_t> code_body(uint8_t code);
std::optional<uint8_t> decode_code(const uint8_t* b, size_t n);

// 64-wide anti-replay window on a datagram sequence.
class ReplayWindow {
 public:
  bool check(uint32_t seq) const;
  bool commit(uint32_t seq);   // true when seq is the newest so far
 private:
  uint32_t top_ = 0;
  uint64_t bits_ = 0;
};

std::string to_hex(const uint8_t* p, size_t n);
bool from_hex(const std::string& s, std::vector<uint8_t>* out);

}  // namespace blt2::voice
