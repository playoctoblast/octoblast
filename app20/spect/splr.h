// app20/spect/splr.h -- SPLR v1 decoder, the spectator set codec (SEY-6; docs/v31/SEY_PROTOCOL.md §7 on w9/sey4,
// frozen). The relay (Rust, net/blt2-net/src/splr.rs) encodes; the apps (Mac, Windows, Switch) decode with this.
//
// Placement: app20/spect/ is outside the network identity scope (app20/cmake/blt2_app.cmake hashes
// app20/{session,host,app} only), so this file changes no room identity. SEY-8's spectator session compiles it in.
// Standard library only, no allocation beyond the caller's output vector, no exceptions, no global state.
//
// A SPEC_SETS record holds whole batches of one 600-set chunk; the decoder keeps its state across the records of a
// chunk. Call reset() at a chunk start (SPEC_SETS CHUNK_START, or a record of another chunk than the last), then
// decode(data, len, count, out) per record. The data must be consumed exactly; any error leaves the decoder state
// unspecified (the spectator ends the link with BYE PROTOCOL and resumes from the chunk start, §10).
//
// Strictness (hostile input): every read is bounds-checked; varints are minimal and length/overflow-checked;
// sizes are checked against 508 before any copy; every form the canonical encoder never produces is refused:
// §7.1's list, plus seat-mask bits beyond the present seats, change-mask bits beyond data_len or an empty change
// mask, a run k > 0 outside RNG mode, a run longer than the record's remaining sets, E after the chunk start with
// an unchanged epoch. The Rust decoder applies exactly the same rules (golden vectors + a differential case file).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace blt2::spect {

constexpr size_t kSplrRecMax = 508;   // DS_DATA_MAX: largest record and largest set payload
constexpr uint32_t kSplrChunkSets = 600;
constexpr uint8_t kSplrCodecId = 1;   // SPEC_OPEN.codec / SPEC_SETS.codec

struct SplrSet {
  uint32_t epoch = 0;
  uint32_t n = 0;
  uint16_t bitmap = 0;     // bit a = aid a present (bits 8-15 zero)
  uint16_t data_len = 0;
  uint16_t size = 0;       // popcount(bitmap) * data_len
  std::array<uint8_t, kSplrRecMax> data{};   // the present records in aid order, `size` bytes
};

enum class SplrError : uint8_t {
  Ok = 0,
  Truncated,
  Varint,
  Run,         // a RUN record whose flags are not 0x20, or at a chunk start
  RunArgs,     // run k > 253, m = 0, k > 0 outside RNG mode, or longer than the record
  Flags,       // flag bits 6-7
  ChunkStart,  // first record of a chunk without E, B and L
  Epoch,       // E after the chunk start with an unchanged epoch
  Dn,          // dn < 2 under N
  Size,        // data_len > 508 or popcount * data_len > 508
  RngFlag,     // RNG flag outside RNG mode
  K,           // RNG k = 0 or 255
  SeatMask,    // seat-mask bits beyond the present seats
  ChangeMask,  // change mask empty or with bits beyond data_len
  LeftOver,    // data left over (or a run still open) at the end of the record
  Count,       // count = 0 or above 600
};

const char* splr_error_name(SplrError e);

uint32_t splr_lcg(uint32_t x);

class SplrDecoder {
 public:
  SplrDecoder() { reset(); }
  void reset();
  // Decode exactly `count` (1..600) sets from data[0..len) and append them to `out`.
  SplrError decode(const uint8_t* data, size_t len, size_t count, std::vector<SplrSet>& out);

 private:
  struct Rd {
    const uint8_t* b;
    size_t len;
    size_t p;
  };
  SplrError one(Rd& rd, size_t remaining, SplrSet& s);
  void idle(SplrSet& s);

  bool first_;
  uint32_t pe_, pn_, prng_;
  uint8_t pb_;
  uint16_t pd_;
  uint32_t left_;
  uint8_t rk_;
  uint8_t prev_[8][kSplrRecMax];
};

}  // namespace blt2::spect
