// app20/session/durum_box.h -- [DURUM-CEKIRDEK] the round-start state container ("B2DZ"; docs/v36/DURUM-CEKIRDEK.md §3,
// design docs/v36/E-DURUM-TASARIM.md §3.2 / §3.6).
//
// One container carries one console state of the room's host at a round boundary (J = the Results screen's entry, R = a
// round start), keyed by the last DataSharing set the console consumed (ds_epoch, n), never by a frame number. Blobs: the
// melonDS state (zstd, full or a delta against a base state the receiver already holds: zstd's "patch-from"), layer C's
// session text, a meta text (the main-RAM hash the load checks, the digest fields), and a placeholder for the app blob of
// DURUM-UYGULAMA (H-146: scorecard, bets). The relay and lansrv store and forward the bytes without reading them (they
// may read the fixed header for caps and the set key); the joiner checks everything (check_header, open) before a single
// byte reaches the console.
//
// Pure std + zstd: no emulator, no session state. Every function is safe on any input (the bytes come from the network).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace blt2::session::durum {

// ── SHA-256 (FIPS 180-4), for the blobs and the state ──
using Sha256 = std::array<uint8_t, 32>;
Sha256 sha256(const uint8_t* p, size_t n);
std::string hex(const Sha256& h);

// ── the layout (all integers little-endian; docs/v36/DURUM-CEKIRDEK.md §3 has the byte table) ──
constexpr char kMagic[4] = {'B', '2', 'D', 'Z'};
constexpr uint16_t kVersion = 1;
constexpr size_t kFixedHeader = 112;   // bytes before the three identity strings
constexpr size_t kBlobEntry = 48;      // one blob table entry
constexpr uint8_t kMaxBlobs = 8;

enum class Kind : uint8_t { Full = 1, Delta = 2 };
enum class Point : uint8_t { J = 1, R = 2 };   // Results entry / round start
enum class Tag : uint8_t { State = 1, LayerC = 2, Meta = 3, App = 4 };
enum class Codec : uint8_t { Raw = 0, Zstd = 1, ZstdPatch = 2 };   // ZstdPatch: zstd with the base state as its prefix
constexpr uint16_t kFlagCartSaveBlank = 1u;   // H-265: the host blanked the cart save memory inside the state

// ── caps (design §3.6 item 2): checked before any decompression; named so that a later ruling changes one line ──
constexpr size_t kCapFullBytes = size_t(4) << 20;    // a full container (base): ~1.45 MB measured
constexpr size_t kCapDeltaBytes = size_t(1) << 20;   // a delta container: 56–83 KB measured at J
constexpr size_t kCapAppBlob = size_t(64) << 10;     // the app blob (DURUM-UYGULAMA): a few KB of JSON
constexpr size_t kCapText = size_t(4) << 10;         // layer C's session text (~370 B) and the meta text
constexpr size_t kCapStateRaw = size_t(32) << 20;    // a raw state (19,228,061 B in this build; the receiver also wants
                                                     // exactly the length of its own state, open())
constexpr size_t kCapIdentity = 255;                 // each identity string
constexpr int kZstdLevel = 3;                        // design §2.2: zstd-3 (~1.45 MB full, 56–83 KB delta)
constexpr int kZstdWindowLog = 25;                   // 32 MiB: the 19.2 MB base fits the window as a prefix
constexpr int kZstdWindowLogMax = 25;                // the decoder refuses a larger window (memory bound)

struct BlobInfo {
  Tag tag = Tag::State;
  Codec codec = Codec::Raw;
  uint16_t version = 1;
  uint32_t raw_len = 0, enc_len = 0;
  Sha256 sha{};
  size_t offset = 0;   // in the container (parse only)
};

struct Header {
  Kind kind = Kind::Full;
  Point point = Point::J;
  uint16_t flags = 0;
  uint32_t ds_epoch = 0, n = 0;          // the last consumed set: the state is at the end of the frame that consumed it
  uint32_t state_len = 0;                // the raw state's length
  Sha256 state_sha{};                    // of the raw state
  uint32_t base_epoch = 0, base_n = 0;   // Delta: the base state's set key
  Sha256 base_sha{};                     // Delta: sha256 of the base's raw state; Full: zero
  uint16_t ss_major = 0, ss_minor = 0;   // melonDS savestate version
  uint32_t engine_flags = 0;             // bit 0: the host ran the JIT (information; the receiver may differ)
  std::string static_id, class_id, game_sha1;   // the room's static and class identity, the game file's SHA-1 (hex)
  std::vector<BlobInfo> blobs;
};

// A blob to put in: its raw bytes and how to encode them. For Codec::ZstdPatch `base` is the base raw state.
struct BlobIn {
  Tag tag = Tag::State;
  Codec codec = Codec::Raw;
  uint16_t version = 1;
  const std::vector<uint8_t>* raw = nullptr;
};

// Encodes a container. h.blobs is ignored (filled from `blobs`); h.state_len / state_sha must describe the State blob's
// raw bytes (build() checks it). `base` is needed for ZstdPatch blobs. false + *err on any problem (never a partial file).
bool build(const Header& h, const std::vector<BlobIn>& blobs, const std::vector<uint8_t>* base, std::vector<uint8_t>* out,
           std::string* err);

// [3.7 X-GUVENLIK] The header's own digest. The blobs' and the state's SHA-256 say nothing about the header's other fields: a
// container whose point byte was changed opened as the other point. The maker writes kHeadKey + " " + head_digest(...) as a
// line of the meta blob, whose bytes the blob table's SHA-256 covers; open() compares it. It covers every field of the fixed
// header and of the blob table but: the ones a reader derives itself (the total and header lengths, the stored sizes), the
// meta blob's own size and hash, and the static and class names. Those two are compared with the reader's own (Expect), and
// app/replay/server_replays.cpp point_for_build puts a compatible build's names there. No layout change: the container stays
// version 1, a 3.6 reader skips the line.
constexpr const char* kHeadKey = "head_sha256";
std::string head_digest(const Header& h);   // h.blobs must be filled (tag, codec, version, raw_len, sha; order as stored)
std::string head_digest(const Header& h, const std::vector<BlobIn>& blobs);   // the maker's side, before build()

// What the receiver expects: its own identity and state length. Empty strings / 0 = not checked (tests, tools).
struct Expect {
  std::string static_id, class_id, game_sha1;
  uint16_t ss_major = 0, ss_minor = 0;
  uint32_t state_len = 0;
  // the meta must carry the header's digest: rooms, where every station runs one build. A recording of 3.6 has none; its
  // header is compared with what its meta says about the same moment (epoch, set, scene) either way.
  bool need_head = false;
};

// Reads and checks the fixed header and the blob table only (no decompression): magic, version, lengths, the caps, the
// identity (design §3.6 item 1), the blob table's bounds. Cheap; the relay side of DURUM-ROLE needs the same rules.
bool check_header(const uint8_t* p, size_t n, const Expect& want, Header* out, std::string* err);

// check_header, then every blob decoded (the State blob with `base_raw` for a delta) and its sha256 compared (§3.6 item
// 3), the raw state's length and sha256 against the header, the header against its digest and against the meta's own epoch,
// set and scene. On success *state, *layerc, *meta, *app hold the raw bytes
// (app empty when absent). The state is NOT validated against the emulator here (state_guard runs in the loader).
struct Opened {
  Header h;
  std::vector<uint8_t> state, layerc, meta, app;
};
bool open(const uint8_t* p, size_t n, const Expect& want, const std::vector<uint8_t>* base_raw, Opened* out,
          std::string* err);

// zstd helpers (exposed for the capture worker and the tests). `prefix` = patch-from base (nullptr: none).
bool zcompress(const uint8_t* src, size_t n, const std::vector<uint8_t>* prefix, std::vector<uint8_t>* out, std::string* err);
bool zdecompress(const uint8_t* src, size_t n, size_t raw_len, const std::vector<uint8_t>* prefix, std::vector<uint8_t>* out,
                 std::string* err);

// "key value" text helpers for the meta blob
std::string meta_get(const std::vector<uint8_t>& text, const char* key);

}  // namespace blt2::session::durum
