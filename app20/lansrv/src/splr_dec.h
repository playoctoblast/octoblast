// app20/lansrv/src/splr_dec.h -- 3.7 P-YEREL-LANSRV: the SPLR v1 DECODER of the LAN server's replay writer (replay_rec.h).
// The relay thread only encodes (splr_enc.h); the writer thread walks a recorded session's SPEC_SETS records with this to
// check the set stream and hash it (net/blt2-net/src/replay_store.rs SetWalk, which uses splr.rs Decoder). A line-for-line
// twin of the apps' decoder app20/spect/splr.{h,cpp} (the same strict rules as the Rust Decoder; golden vectors shared),
// kept inside lansrv so every build that compiles lansrv/src (the desktop program, the Switch NRO, the PS4 eboot, the
// Android library, the desk tests) links it without depending on the app's session library.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "splr_enc.h"

namespace lansrv::splr {

constexpr uint32_t CHUNK_SETS_DEC = 600;

struct Set {
  uint32_t epoch = 0;
  uint32_t n = 0;
  uint16_t bitmap = 0;     // bit a = aid a present (bits 8-15 zero)
  uint16_t data_len = 0;
  uint16_t size = 0;       // popcount(bitmap) * data_len
  std::array<uint8_t, REC_MAX> data{};   // the present records in aid order, `size` bytes
  // splr.rs Set::canonical: u32le epoch, u32le n, u16le bitmap, u16le data_len, data
  void canonical(std::vector<uint8_t>* out) const;
};

enum class DecError : uint8_t {
  Ok = 0, Truncated, Varint, Run, RunArgs, Flags, ChunkStart, Epoch, Dn, Size, RngFlag, K, SeatMask, ChangeMask, LeftOver, Count,
};

class Decoder {
 public:
  Decoder() { reset(); }
  void reset();
  // Decode exactly `count` (1..600) sets from data[0..len) and append them to `out`.
  DecError decode(const uint8_t* data, size_t len, size_t count, std::vector<Set>& out);

 private:
  struct Rd {
    const uint8_t* b;
    size_t len;
    size_t p;
  };
  DecError one(Rd& rd, size_t remaining, Set& s);
  void idle(Set& s);

  bool first_ = true;
  uint32_t pe_ = 0, pn_ = 0, prng_ = 0;
  uint8_t pb_ = 0;
  uint16_t pd_ = 0;
  uint32_t left_ = 0;
  uint8_t rk_ = 0;
  uint8_t prev_[8][REC_MAX] = {};
};

}  // namespace lansrv::splr
