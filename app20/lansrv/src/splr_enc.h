// app20/lansrv/src/splr_enc.h -- 3.5 LANSRV-PAR: the canonical SPLR v1 ENCODER (net/blt2-net/src/splr.rs Encoder and
// spect_codec.rs Splr1, decision for decision; the frozen format is docs/v31/SEY_PROTOCOL.md §7). The apps' decoder is
// app20/spect/splr.{h,cpp}; this server only encodes, for the set store of a returning station (REJOIN-1 on a LAN room,
// relay_spect.h). Checked byte for byte against the 13 golden vectors (net/blt2-net/tests/golden/splr_v1_vectors.txt)
// and the relay transcripts with a returning station (vectors/relay_rejoin_*.txt).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace lansrv::splr {

constexpr uint8_t F_E = 0x01, F_B = 0x02, F_L = 0x04, F_N = 0x08, F_RNG = 0x10, F_RUN = 0x20;
constexpr uint8_t K_ESC = 254, K_MAX = 253;
constexpr size_t REC_MAX = 508;

enum class EncError : uint8_t { None, Bitmap, Size, DataLen, Repeat };

// splr.rs Encoder: one per relay room and DataSharing session, reset at every chunk start.
class Encoder {
 public:
  void reset() { *this = Encoder(); }
  // bytes flush() would append now (the open run)
  size_t pending_len() const;
  // end the open run (batch end, chunk end)
  void flush(std::vector<uint8_t>* out);
  // encode one set, appending to `out` (nothing while it extends a run); on an error nothing is appended and the
  // state is unchanged
  EncError push(uint32_t epoch, uint32_t n, uint16_t bitmap, uint16_t data_len, const uint8_t* data, size_t len,
                std::vector<uint8_t>* out);

 private:
  bool first_ = true;
  uint32_t pe_ = 0, pn_ = 0;
  uint8_t pb_ = 0;
  uint16_t pd_ = 0;
  uint32_t prng_ = 0;
  std::array<std::array<uint8_t, REC_MAX>, 8> prev_{};
  std::optional<std::pair<uint8_t, uint32_t>> run_;  // open run (k, m)
};

// spect_codec.rs Splr1: the encoder behind the store's seam (codec id 1). A batch is the encoder's output since the
// last take_batch, its open run flushed at the batch end.
class Splr1 {
 public:
  static constexpr uint8_t CODEC_ID = 1;
  void reset() { enc_.reset(); }
  void push(uint32_t epoch, uint32_t n, uint16_t bitmap, uint16_t data_len, const std::vector<uint8_t>& data);
  size_t open_len() const { return buf_.size() + enc_.pending_len(); }
  std::vector<uint8_t> take_batch();
  bool failed() const { return failed_; }

 private:
  Encoder enc_;
  std::vector<uint8_t> buf_;
  bool failed_ = false;
};

}  // namespace lansrv::splr
