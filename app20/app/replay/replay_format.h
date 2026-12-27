// app20/app/replay/replay_format.h -- the .blt2rep v1 byte layout (task H; docs/V22_REPLAY.md "Byte layout"). Owner: task H.
// Encoders and decoders only; no files, no threads (replay_recorder.cpp, replay_reader.cpp and replay_store.cpp use them).
//
// Everything is little-endian, the file is append-only: a crash leaves a prefix that plays up to its last whole chunk.
//
//   file    = magic "BLT2RPL1" | u32 header_len (<= 64 KiB) | u32 crc32(header) | header JSON (UTF-8) | chunk*
//   chunk   = fourcc[4] | u32 raw_len | u32 comp_len | u32 crc | comp_len bytes: ONE zstd frame with its content
//             size, which must equal raw_len (both <= 64 MiB; checked before any allocation).
//             crc = crc32(fourcc[4] ++ raw): the CRC of the raw payload, seeded with the chunk type so that a damaged
//             fourcc cannot turn a TICK chunk into an "unknown, skipped" one (a silent gap in the input)
//   SEED    = u32 ds_epoch | u32 next_n | u32 frame | u8 count (1..16) | count x (u8 tag_len (1..32) | tag [a-z0-9_]
//             | u32 len | len bytes)                                   -- the blobs, exactly filling raw_len
//   TICK    = varint count (1..65536) | count x record; every chunk decodes on its own (the first record carries E|B|L)
//   record  = varint a | varint dframe | u8 flags | [E] varint ds_epoch | [B] u8 recv_bitmap | [L] varint data_len (<= 508)
//             | popcount(recv_bitmap) * data_len slot bytes
//             flags: bit0 E (epoch follows; a = n absolute), bit1 B (bitmap follows), bit2 L (data_len follows),
//             other bits 0. Without E: a = n - prev_n (>= 1). dframe = frame - prev_frame (prev = 0 at chunk start).
//   MARK    = varint count (1..4096) | count x (u32 ds_epoch | u32 n | u8 kind | u8 slot)
//   END     = u64 ticks | u64 frames | u32 duration_ms | u16 rounds | u8 clean   (23 bytes; longer = later fields)
//   SEAT    = [REPLAY-FMT, rev 2, optional] u8 version (1) | u32 ds_epoch | u32 n | u8 count (1..8) | count x (u8 aid (0..7)
//             | u8 slot (0..7) | u8 name_len (0..64) | name, valid UTF-8)   -- distinct aids, exactly filling raw_len
//             (a reader before rev 2 skips it as an unknown chunk: small and CRC-checked)
//   RPNT    = [DURUM-TEKRAR, rev 4, optional] one piece of a round point (replay_seam.h PointInfo); a point is 1..kMaxPointPieces
//             chunks in a row, so that no RPNT chunk is larger than 64 KiB raw (a 3.5 reader skips unknown chunks only up
//             to that size): u8 version (1) | u8 piece | u8 pieces | u8 base (1 seed, 2 previous point) | u32 ds_epoch
//             | u32 mark_n | u32 frame | u32 ordinal | u32 base_epoch | u32 base_n | u32 state_len | u32 delta_len
//             | u32 offset (of this piece's bytes in the patch) | u16 lc_len | lc | u16 meta_len | meta | patch bytes
//             (lc = the layer C session text, meta = the index meta text: piece 0 only, 0 / 0 in the others)
//   TALK    = [G-ONE-CIKAN, rev 5, optional] u8 version (1) | u16 count (1..kMaxTalkPerChunk) | count x (u32 ds_epoch | u32 n
//             | u8 mask)   -- voice activity markers (replay_seam.h TalkMark), keys non-decreasing, mask bits 0..7; at most
//             3 + 9 x 4096 bytes raw (a reader before rev 5 skips it as an unknown chunk: below its 64 KiB cap)
//   HLEV    = [G-ONE-CIKAN-2, rev 6, optional] u8 version (1 | 2) | u16 count (1..kMaxHlPerChunk) | count x (u8 what (0..5,
//             version 2 [3.7 P-ANLAR]: 0..7) | u32 ds_epoch | u32 n | i8 seat (-1..7) | i8 other (-1..7))   -- the highlight detector's primitives of the live
//             match (replay_seam.h HlPrim), keys non-decreasing; at most 3 + 11 x 4096 bytes raw (a reader before rev 6 skips it
//             as an unknown chunk: below its 64 KiB cap)
//   varint  = unsigned LEB128, at most 5 bytes for a u32 value (overlong / overflowing encodings are rejected)
//
// Reader rules: unknown fourcc = skipped; a chunk whose head or payload is cut, too long, not one zstd frame, of the wrong
// size, CRC-failing or syntactically wrong ends the good part of the file (partial). Ticks are strictly increasing in
// (ds_epoch, n) across the whole file and frames never go back. A header "format" (or magic digit) above 1 = FutureFormat.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/replay/replay_seam.h"

namespace blt2::replay::fmt {

constexpr char kMagic[8] = {'B', 'L', 'T', '2', 'R', 'P', 'L', '1'};
constexpr size_t kPrefixFixed = 16;     // magic + header_len + header crc
constexpr size_t kChunkHead = 16;       // fourcc + raw_len + comp_len + crc
constexpr size_t kEndBytes = 23;
constexpr uint32_t kMaxTicksPerChunk = 65536;
constexpr uint32_t kMaxMarksPerChunk = 4096;
constexpr int kMaxSeedBlobs = 16;
constexpr size_t kMaxTagLen = 32;

constexpr uint32_t fourcc(char a, char b, char c, char d) {
  return uint32_t(uint8_t(a)) | (uint32_t(uint8_t(b)) << 8) | (uint32_t(uint8_t(c)) << 16) | (uint32_t(uint8_t(d)) << 24);
}
constexpr uint32_t kSeed = fourcc('S', 'E', 'E', 'D');
constexpr uint32_t kTick = fourcc('T', 'I', 'C', 'K');
constexpr uint32_t kMark = fourcc('M', 'A', 'R', 'K');
constexpr uint32_t kEnd = fourcc('E', 'N', 'D', ' ');
constexpr uint32_t kSeat = fourcc('S', 'E', 'A', 'T');   // [REPLAY-FMT]
constexpr uint8_t kSeatVersion = 1;
constexpr size_t kMaxSeatChunksPerFile = 1024;            // a seat map changes a few times per match at most
// [DURUM-TEKRAR] round points
constexpr uint32_t kPoint = fourcc('R', 'P', 'N', 'T');
constexpr uint8_t kPointVersion = 1;
constexpr size_t kPointHead = 40;                         // the fixed part of an RPNT payload (before lc_len)
constexpr size_t kPointRawMax = 64u << 10;                // an RPNT chunk's raw payload (a 3.5 reader's "unknown chunk" cap)
constexpr size_t kPointPieceBytes = 60000;                // patch bytes per piece (piece 0 also carries lc + meta, <= 4 KiB)
constexpr size_t kPointTextMax = 2048;                    // lc and meta, each
constexpr uint32_t kMaxPointDelta = 1u << 20;             // a larger patch is not written (the point is left out)
constexpr uint32_t kMaxPointPieces = (kMaxPointDelta + kPointPieceBytes - 1) / kPointPieceBytes;
constexpr size_t kMaxPointsPerFile = 4096;
constexpr uint32_t kMaxStateBytes = 32u << 20;            // a point's raw state (melonDS: 19.2 MB)
constexpr int kPointLevel = 3;                            // design §5: zstd-3 --patch-from
constexpr int kPointWindowLog = 25;                       // 32 MiB: the 19.2 MB base fits the window as a prefix
constexpr const char* kInPlaceTag = "inplace";            // a seed blob: the state a station loaded mid-match (DC-4)
// [G-ONE-CIKAN] voice activity markers
constexpr uint32_t kTalk = fourcc('T', 'A', 'L', 'K');
constexpr uint8_t kTalkVersion = 1;
constexpr size_t kMaxTalkPerChunk = 4096;
constexpr size_t kMaxTalkPerFile = 1u << 20;              // a reader keeps at most this many markers (~9 MB)
// [G-ONE-CIKAN-2] the highlight detector's primitives
constexpr uint32_t kHlev = fourcc('H', 'L', 'E', 'V');
constexpr uint8_t kHlevVersion = 1;
constexpr uint8_t kHlevVersionBombs = 2;   // [3.7 P-ANLAR] + what 6, 7 (a bomb's kicks and throws)
constexpr uint8_t kHlevVersionKeys = 3;    // [3.7 P-VIDEO2] + what 8 (a seat gets the key)
constexpr uint8_t kHlWhatLast = 8;                        // [3.7 P-ANLAR] the last HlPrim::what (= hl::kPrimLast, checked in highlight_list.cpp)
constexpr size_t kMaxHlPerChunk = 4096;
constexpr size_t kMaxHlPerFile = 1u << 16;                 // the detector's own cap (hl::kMaxEvents)

// zstd levels: ticks are small and compress well at a higher level; a 19 MiB seed must not stall the worker
constexpr int kLevelTick = 9;
constexpr int kLevelSeed = 3;
constexpr int kLevelSmall = 3;

using Bytes = std::vector<uint8_t>;

uint32_t crc32(const void* data, size_t n, uint32_t crc = 0);   // IEEE 802.3 (zlib's crc32)

void put_u16(Bytes& o, uint16_t v);
void put_u32(Bytes& o, uint32_t v);
void put_u64(Bytes& o, uint64_t v);
void put_varint(Bytes& o, uint64_t v);
uint16_t get_u16(const uint8_t* p);
uint32_t get_u32(const uint8_t* p);
uint64_t get_u64(const uint8_t* p);

// A bounded little-endian cursor; every read checks the remaining length and sets `ok = false` instead of overrunning.
struct Cursor {
  const uint8_t* p = nullptr;
  const uint8_t* end = nullptr;
  bool ok = true;
  size_t left() const { return ok ? size_t(end - p) : 0; }
  uint8_t u8();
  uint16_t u16();
  uint32_t u32();
  uint64_t u64();
  uint32_t varint32();               // <= 5 bytes, value < 2^32, shortest form
  const uint8_t* take(size_t n);     // nullptr (and ok = false) if fewer than n bytes are left
};

// ── header ──
std::string header_json(const ReplayHeader& h);
enum class HeaderResult : uint8_t { Ok, NotReplay, FutureFormat, BadHeader, Truncated };
// The file prefix: magic, length, crc, JSON.
Bytes encode_prefix(const ReplayHeader& h);
// Parses the prefix from the first bytes of a file. `*prefix_len` = where the first chunk starts.
HeaderResult decode_prefix(const uint8_t* p, size_t n, ReplayHeader* h, size_t* prefix_len, std::string* detail = nullptr);
// Just the fixed part: magic check and the header length (so a reader knows how much to read).
HeaderResult peek_prefix(const uint8_t* p, size_t n, uint32_t* header_len);
bool parse_header_json(const std::string& text, ReplayHeader* h, bool* future, std::string* detail);

// ── chunks ──
struct ChunkHead {
  uint32_t fourcc = 0;
  uint32_t raw_len = 0;
  uint32_t comp_len = 0;
  uint32_t crc = 0;
};
ChunkHead decode_chunk_head(const uint8_t* p);   // kChunkHead bytes
bool chunk_head_sane(const ChunkHead& h);        // both lengths within kMaxChunkBytes (+ zstd bound for comp_len)

uint32_t chunk_crc(uint32_t fourcc, const uint8_t* raw, size_t n);
// Compresses `raw` into a whole chunk (head + payload) appended to `out`. `cctx` = a ZSTD_CCtx* (opaque here) or nullptr.
bool encode_chunk(uint32_t fourcc, const uint8_t* raw, size_t n, int level, Bytes& out, void* cctx = nullptr);
// Checks frame size, content size == raw_len, decompresses, checks the CRC. `dctx` = a ZSTD_DCtx* or nullptr.
bool decode_chunk_payload(const ChunkHead& h, const uint8_t* comp, Bytes* raw, void* dctx = nullptr);

// ── payloads ──
Bytes encode_seed(const SeedPoint& at, const std::vector<SeedBlob>& blobs);
// `blobs` may be nullptr (only the point); tags are validated either way. [DURUM-TEKRAR] `tags` (may be nullptr): every tag.
bool decode_seed(const uint8_t* p, size_t n, SeedPoint* at, std::vector<SeedBlob>* blobs,
                 std::vector<std::string>* tags = nullptr);

// ── [DURUM-TEKRAR] RPNT ──
struct PointPiece {
  PointInfo info;
  uint8_t piece = 0, pieces = 0;
  uint32_t offset = 0;
  Bytes lc, meta;              // piece 0 only
  Bytes data;                  // this piece's patch bytes
};
// The pieces of one point (each <= kPointRawMax raw). False when the point is out of bounds (texts, sizes).
bool encode_point(const PointInfo& info, const Bytes& lc, const Bytes& meta, const Bytes& patch, std::vector<Bytes>* pieces);
bool decode_point_piece(const uint8_t* p, size_t n, PointPiece* out);
// zstd patch-from (the CLI's --patch-from): `base` as a raw prefix, window 2^kPointWindowLog, long-distance matching, the
// content size and checksum in the frame. decode: exactly one frame of exactly `raw_len` bytes, window <= 2^kPointWindowLog.
bool patch_encode(const Bytes& base, const Bytes& target, int level, Bytes* out);
bool patch_decode(const Bytes& base, const uint8_t* patch, size_t n, uint32_t raw_len, Bytes* out);

// The TICK record writer of one chunk (state resets per chunk).
class TickEncoder {
 public:
  void reset();
  // Appends one record. The caller has validated `t` (tick_valid) and the ordering (tick_after).
  void add(const ReplayTick& t, Bytes& body);
  uint32_t count() const { return count_; }

 private:
  bool first_ = true;
  uint32_t epoch_ = 0, n_ = 0, frame_ = 0;
  uint8_t bitmap_ = 0;
  uint16_t len_ = 0;
  uint32_t count_ = 0;
};
// The finished TICK payload: varint count + the records.
Bytes tick_payload(uint32_t count, const Bytes& body);
bool tick_valid(const ReplayTick& t);            // bitmap <= 0xFF, data size = popcount * data_len, <= kMaxSetBytes
// (ds_epoch, n) strictly after `prev`, frame not before it
bool tick_after(const ReplayTick& prev, const ReplayTick& t);

// Decodes a TICK payload. `prev`/`have_prev`: the last tick before this chunk (ordering across chunks); updated.
// `out` may be nullptr (validate only); `count` (may be nullptr) gets the record count.
bool decode_ticks(const uint8_t* p, size_t n, ReplayTick* prev, bool* have_prev, std::vector<ReplayTick>* out, uint32_t* count);

Bytes encode_marks(const std::vector<ReplayMark>& m);
bool decode_marks(const uint8_t* p, size_t n, std::vector<ReplayMark>* out);
// [REPLAY-FMT] SEAT: entries are taken as given (Recorder::put_seats validates them); decode is strict
Bytes encode_seats(const SeatMap& m);
bool decode_seats(const uint8_t* p, size_t n, SeatMap* out);
// the recorder's clean-up of a seat list: aid/slot 0..7, the first entry of an aid kept, names cut at a UTF-8 boundary
std::vector<SeatEntry> clean_seats(std::vector<SeatEntry> in);
// [G-ONE-CIKAN] TALK: encode takes 1..kMaxTalkPerChunk entries in key order; decode is strict (version, count, order)
Bytes encode_talk(const std::vector<TalkMark>& v);
bool decode_talk(const uint8_t* p, size_t n, std::vector<TalkMark>* out);
// [G-ONE-CIKAN-2] HLEV: encode takes 1..kMaxHlPerChunk entries in key order; decode is strict (version, count, ranges, order)
Bytes encode_hlev(const std::vector<HlPrim>& v);
bool decode_hlev(const uint8_t* p, size_t n, std::vector<HlPrim>* out);
Bytes encode_end(const ReplayEnd& e);
bool decode_end(const uint8_t* p, size_t n, ReplayEnd* e);

uint32_t duration_ms_for_frames(uint64_t frames);   // 59.8261 DS frames per second

}  // namespace blt2::replay::fmt
