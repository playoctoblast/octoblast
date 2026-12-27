// app20/app/lobby_chan.h -- SEC-2 (3.5): B2L/3, the authenticated and encrypted lobby channel (owner: SEC-2).
//
// The C++ twin of net/blt2-net/src/lobby_chan.rs; docs/v35/SEC-2_PROTOCOL.md is normative, and both sides are pinned by
// net/blt2-net/tests/golden/lobby_chan_v1.txt (tests/app_tests/test_lobby_chan.cpp, lansrv's test_lobby_chan.cpp).
// Noise NK (Noise_NK_25519_ChaChaPoly_SHA256, prologue "B2L/3 lobby") over the lobby's one-request TCP connections:
// the client knows the server's static X25519 key (pinned at build time, remembered on first use, or fetched per run
// on a LAN), the server proves it, and every lobby JSON text -- the player token and every relay ticket among them --
// travels sealed with ChaCha20-Poly1305. X25519 and the AEAD are Monocypher 4.0.2 (third_party/monocypher, compiled
// through lobby_chan_mono.cpp); SHA-256 / HMAC / HKDF are here.
//
// Sans-IO: frames in and out as byte strings. The client transport (lobby_chan_client.cpp) and lansrv's poll() shell
// (lansrv/src/server.cpp) do the sockets.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace blt2::app::lchan {

using Key32 = std::array<uint8_t, 32>;
using Sid = std::array<uint8_t, 16>;
using Kid = std::array<uint8_t, 8>;

constexpr char kMagic[] = "B2L3\n";   // 5 bytes on the wire (no NUL)
constexpr size_t kMagicLen = 5;
constexpr size_t kHdr = 8;            // magic | kind | u16 LE body length
constexpr size_t kMaxBody = 65535;
constexpr size_t kTag = 16;
constexpr size_t kReqPrefix = 24;     // sid | u64 LE ctr
constexpr size_t kHs1Len = 8 + 32 + 16;
constexpr size_t kHs2PayloadLen = 24;
constexpr size_t kHs2Len = 32 + kHs2PayloadLen + 16;
constexpr uint64_t kCtrMax = 0xFFFFFFFFull;
constexpr uint64_t kClientCtrLimit = 1ull << 31;
constexpr size_t kMaxServerKeys = 2;
constexpr int kMaxFramesPerConn = 3;

enum Kind : uint8_t { kKeyq = 0x01, kKeys = 0x02, kHs1 = 0x03, kHs2 = 0x04, kReq = 0x05, kResp = 0x06, kErr = 0x0f };
enum ErrCode : uint8_t { kUnknownKey = 1, kUnknownSession = 2, kBadFrame = 3, kAuth = 4, kBusy = 5, kTooLarge = 6 };

// ---- primitives
Key32 sha256(const std::string& data);
Key32 hmac_sha256(const uint8_t* key, size_t key_len, const std::string& msg);
// ChaCha20-Poly1305 (RFC 8439), nonce = 4 zero bytes | n as u64 LE: ciphertext | tag.
std::string aead_seal(const Key32& key, uint64_t n, const std::string& ad, const std::string& plain);
bool aead_open(const Key32& key, uint64_t n, const std::string& ad, const std::string& sealed, std::string* plain);
// X25519; false for a non-contributory (all-zero) result.
bool x25519(const Key32& secret, const Key32& pub, Key32* out);
Key32 public_of(const Key32& secret);
Kid kid_of(const Key32& pub);
std::string fingerprint(const Key32& pub);   // "xxxx-xxxx-xxxx-xxxx" (the key id)
std::string hex(const uint8_t* p, size_t n);
bool unhex(const std::string& s, std::string* out);
bool key_from_hex(const std::string& s, Key32* out);
// The OS CSPRNG (arc4random_buf / BCryptGenRandom / csrngGetRandomBytes / getentropy / /dev/urandom). false: none.
[[nodiscard]] bool random_bytes(uint8_t* out, size_t n);
// SEC-3 hook: a per-session secret for `label` / `context` (SEC-2_PROTOCOL.md §9).
Key32 export_key(const Key32& exporter, const std::string& label, const std::string& context);
void wipe(void* p, size_t n);

// ---- frames
std::string frame(uint8_t kind, const std::string& body);
std::string header(uint8_t kind, size_t body_len);
// (kind, body length) of an 8-byte header; false: not B2L/3.
bool parse_header(const uint8_t* h, size_t n, uint8_t* kind, size_t* len);
std::string err_frame(uint8_t code);
// A 3.1 request line starts with '{' or '"' ("ListRooms").
inline bool is_legacy_first_byte(uint8_t b) { return b == '{' || b == '"'; }
std::string seal_record(uint8_t kind, const Key32& key, const Sid& sid, uint64_t ctr, const std::string& plain);   // "" = too large
bool open_record(uint8_t kind, const Key32& key, const std::string& body, Sid* sid, uint64_t* ctr, std::string* plain);

// ---- Noise NK
struct SessionKeys {
  Key32 c2s{}, s2c{}, exporter{}, h{};
  bool operator==(const SessionKeys& o) const { return c2s == o.c2s && s2c == o.s2c && exporter == o.exporter && h == o.h; }
};

struct SymState {
  Key32 ck{}, h{}, k{};
  bool has_k = false;
  uint64_t n = 0;
};

struct ClientHs {
  SymState sym;
  Key32 e{};
  Key32 server_pub{};
};

struct ClientSession {
  Sid sid{};
  SessionKeys keys;
  uint32_t idle_ttl_s = 0;
  Key32 server_pub{};
  uint64_t next_ctr = 1;
};

// HS1 body for the server key `rs`, ephemeral secret `e` (random in use, fixed in the vectors).
bool client_hs1(const Key32& rs, const Key32& e, std::string* body, ClientHs* hs);
bool client_hs2(const ClientHs& hs, const std::string& body, ClientSession* out);
// The REQ frame of `plain` (the session's next counter in *ctr); false when the session must be replaced.
bool seal_request(ClientSession& s, const std::string& plain, std::string* frame_out, uint64_t* ctr);
bool open_response(const ClientSession& s, uint64_t ctr, const std::string& body, std::string* plain);
// The server's handshake: 0 and HS2 body + keys, or an ErrCode.
int server_hs(const Key32& s, const Key32& s_pub, const std::string& hs1, const Key32& e, const Sid& sid, uint32_t idle_ttl_s,
              std::string* hs2, SessionKeys* keys);
std::string seal_response(const Sid& sid, uint64_t ctr, const Key32& s2c, const std::string& plain);

// ---- the 3.1 refusal (byte-identical to the Rust server's: golden legacy_list_reply / legacy_error_reply)
extern const char* const kLegacyRoomId;
extern const char* const kLegacyRoomName;
extern const char* const kLegacyError;
std::string legacy_refusal(const std::string& line, bool dedicated);

// ---- the server side (lansrv): keys, sessions, the frame order of one connection
struct ChanLimits {
  size_t max_sessions = 1024;
  size_t per_ip_sessions = 64;
  uint32_t idle_ttl_s = 600;
};

struct ChanStats {
  uint64_t handshakes = 0, requests = 0, keyq = 0, legacy = 0, refused = 0, evicted = 0;
};

struct ConnState {
  int frames = 0;
  bool hs_done = false;
};

struct FrameOut {
  enum class Kind { Reply, Request, Refuse } kind = Kind::Refuse;
  std::string bytes;   // Reply: the frame to write
  Sid sid{};           // Request
  uint64_t ctr = 0;
  Key32 s2c{};
  std::string plain;
  uint8_t code = kBadFrame;   // Refuse
  bool strike = false;
};

// 128-wide sliding replay window (net/blt2-net transport/antireplay.rs).
class ReplayWindow {
 public:
  bool check(uint32_t seq) const;
  void accept(uint32_t seq);

 private:
  uint32_t highest_ = 0;
  uint64_t lo_ = 0, hi_ = 0;   // bit i (lo_ 0..63, hi_ 64..127) = seq highest_ - i accepted
};

class ServerChan {
 public:
  // At most two secrets (rotation); empty -> a fresh key for this run. ok() is false when no OS random source works.
  explicit ServerChan(std::vector<Key32> secrets = {}, ChanLimits limits = {});
  bool ok() const { return !keys_.empty(); }
  std::vector<Key32> publics() const;
  // One frame of a connection; `ip` = the source (IPv4, host order), now_us = the server clock.
  FrameOut on_frame(ConnState& st, uint8_t kind, const std::string& body, uint32_t ip, uint64_t now_us);
  void note_legacy();
  ChanStats stats() const;
  size_t session_count() const;
  // Tests: the session table's fixed ids (sid) and ephemerals come from the OS; inject them for the vectors.
  void set_test_entropy(const Key32& e, const Sid& sid);

 private:
  struct Session {
    SessionKeys keys;
    ReplayWindow window;
    uint32_t ip = 0;
    uint64_t last_us = 0;
  };
  struct SidHash {
    size_t operator()(const Sid& s) const;
  };
  FrameOut refuse(uint8_t code, bool strike);
  FrameOut on_request(const std::string& body, uint64_t now_us);
  void insert(const Sid& sid, const SessionKeys& keys, uint32_t ip, uint64_t now_us);

  std::vector<std::pair<Key32, Key32>> keys_;   // (secret, public)
  ChanLimits limits_;
  mutable std::mutex mu_;
  std::unordered_map<Sid, Session, SidHash> sessions_;
  ChanStats stats_;
  bool test_entropy_ = false;
  Key32 test_e_{};
  Sid test_sid_{};
};

}  // namespace blt2::app::lchan
