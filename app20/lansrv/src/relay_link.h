// app20/lansrv/src/relay_link.h -- one RELAY-side end of a B2W/2 session for the in-process LAN server
// (ruling 69 F4; docs/V3_LANSRV.md commit 1).
//
// Fork of the frozen runner-side link wp2/net_src/wm_net_link.{h,cpp} (sha-pinned by wp2/NET_SRC_SHA256.txt and
// an identity input, so it is never edited). The fork follows the relay's reference, net/blt2-net/src/transport/
// {link,antireplay,rtt}.rs, decision for decision, and adds what the relay needs and the client lacks
// (docs/V3_HOST_ROUNDOK_MAPS.md "C++ already in the tree", Switch hosting §5):
//   * per-record `tag` and `origin_us` on queue_r (link.rs:428) and `void_r` (NOP tombstones for the records of
//     a disassociated station, link.rs:456-470);
//   * `origin_us` on owner items and on built datagrams (the relay's added-latency histogram);
//   * an optional byte cap on build (anti-amplification before path validation);
//   * `build_raw` (tests and fuzz, link.rs:616).
// The wake-up schedule is link.rs's, not the client's: next_deadline() returns a due ack even while the frame
// budget has no token (the client clamps it to the next token because its select() thread would spin; the
// relay loop clamps every wait to >= 100 us, as server.rs does). Everything else is byte-identical to link.rs:
// vectors/link.txt (generated from the Rust crate) checks the datagrams of a lossy two-link run (ctest
// lansrv_link).
//
// The codec and crypto are the frozen wp2/net_src files, reused read-only (namespace wmnet). This file lives in
// namespace lansrv so the Switch app can link it next to the runner's own wmnet::Link.
//
// Single-threaded: owned by the server thread.
#pragma once

#include <bitset>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "wm_net_codec.h"

namespace lansrv {

using wmnet::Header;
using wmnet::LaneKey;
using wmnet::Record;
using wmnet::SackExt;

constexpr uint64_t FRAME_US = 16715;  // one DS frame (1000/59.8261 ms), Rust crate::FRAME_US
constexpr double DS_FRAME_HZ = 59.8261;

struct LinkConfig {
  uint64_t rto_min_us = 30000;
  uint64_t rto_max_us = 250000;
  uint64_t ack_delay_us = 2000;
  uint64_t frame_us = FRAME_US;
  uint64_t budget_per_frame = 4;
  uint32_t r_window = wmnet::R_WINDOW;
  size_t r_bytes_cap = 512 * 1024;
  uint8_t sparse_repeats = 2;
  uint64_t initial_rtt_us = 100000;
};

struct LinkStats {
  uint64_t dgrams_tx = 0, bytes_tx = 0, dgrams_rx = 0, bytes_rx = 0;
  uint64_t bad_tag = 0, replayed = 0, ack_only_tx = 0, budget_deferred = 0;
  uint64_t r_queued = 0, r_tx_first = 0, r_retx = 0, r_rto_events = 0, r_tlp = 0;
  uint64_t r_rack_lost = 0, r_echo_lost = 0;
  uint64_t r_rx = 0, r_rx_dup = 0, r_rx_buffered = 0, r_rx_out_of_window = 0, r_delivered = 0;
  uint32_t rx_seq_first = 0, rx_seq_highest = 0;
  uint64_t rx_accepted = 0;
  uint32_t rx_loss_ppm() const;  // datagram loss seen by this receiver, ppm
};

namespace prio {
constexpr uint8_t CONTROL = 0;
constexpr uint8_t F = 10;
constexpr uint8_t R_RETX = 20;
constexpr uint8_t R_NEW = 30;
constexpr uint8_t U = 50;
constexpr uint8_t REDUNDANT = 80;  // items at or above only ride in datagrams sent anyway
constexpr uint8_t SPARSE = 90;
}  // namespace prio

// A non-R framed record the owner wants in the next datagram(s).
struct OutItem {
  std::vector<uint8_t> bytes;
  uint8_t prio = prio::U;
  uint64_t key = 0;        // reported back if the item did not fit the budget
  uint64_t origin_us = 0;  // receive time of the datagram that caused it (0 = none)
};

struct OutDatagram {
  std::vector<uint8_t> bytes;
  uint64_t origin_us = 0;  // earliest origin among records sent for the first time (0 = none)
};

struct BuildResult {
  std::vector<OutDatagram> datagrams;
  std::vector<uint64_t> unsent_keys;
};

class ReplayWindow {
 public:
  static constexpr uint32_t SIZE = 128;
  uint32_t highest() const { return highest_; }
  bool check(uint32_t seq) const;
  bool accept(uint32_t seq);  // commit (must have passed check); true if it is the new highest

 private:
  uint32_t highest_ = 0;
  std::bitset<128> bits_;  // bit i: seq (highest - i) accepted
};

class RttEstimator {
 public:
  explicit RttEstimator(uint64_t initial_us)
      : srtt_(double(initial_us)), rttvar_(double(initial_us) / 2.0), initial_(initial_us) {}
  void on_sample(uint64_t s);
  bool has_samples() const { return samples_ > 0; }
  uint64_t srtt_us() const { return uint64_t(srtt_); }
  uint64_t rttvar_us() const { return uint64_t(rttvar_); }
  uint64_t min_us() const { return min_ == UINT64_MAX ? initial_ : min_; }
  uint64_t latest_us() const { return latest_; }
  uint64_t samples() const { return samples_; }

 private:
  double srtt_, rttvar_;
  uint64_t min_ = UINT64_MAX, latest_ = 0, samples_ = 0, initial_;
};

struct RecvInfo {
  bool newest = false;
  std::optional<uint64_t> echo_sent_us;  // local send time of the echoed datagram
};

enum class RecvError { None, Replay, BadTag };

class Link {
 public:
  Link(const LinkConfig& cfg, uint64_t session_id, const LaneKey& tx_key, const LaneKey& rx_key);

  LinkConfig cfg;
  uint64_t session_id;
  RttEstimator rtt;
  LinkStats stats;
  uint64_t last_tx_us = 0;
  uint64_t last_rx_us = 0;

  const LaneKey& tx_key() const { return tx_key_; }
  const LaneKey& rx_key() const { return rx_key_; }
  // SEC-3 (Rust Link::exhausted / set_next_seq): the seq space of the send key is used up; a REJECT's one-datagram
  // link starts at a random seq
  bool exhausted() const { return next_seq_ == 0; }
  void set_next_seq(uint32_t s) { next_seq_ = s; }

  // ---- receive
  bool precheck(uint32_t seq) const { return replay_.check(seq); }
  uint32_t highest_rx_seq() const { return replay_.highest(); }
  // Authenticate + account a datagram whose header decoded (timing, acks).
  // SEC-3 (B2W/3): d is opened in place; on success its payload is plaintext.
  RecvError receive(uint64_t now, const Header& h, uint8_t* d, size_t n, RecvInfo* info);
  // Hand an R record to the reorder buffer; appends the records now deliverable in rseq order to *out.
  void recv_r(uint64_t now, uint32_t rseq, Record rec, std::vector<Record>* out);
  uint32_t r_in_next() const { return r_in_next_; }
  // R-1d: received R records waiting in the reorder buffer for an earlier one (at most r_window - 1; link.rs
  // r_in_buffered)
  size_t r_in_buffered() const { return r_in_buf_.size(); }
  std::optional<std::vector<uint8_t>> sack_ext_framed() const;

  // ---- send
  // Queue an R record with an owner tag (void_r) and origin. nullopt when the window (512 records / 512 KB)
  // is full: the owner keeps it in its own backlog.
  std::optional<uint32_t> queue_r(const Record& rec, uint64_t tag, bool sparse, uint64_t origin_us);
  // 3.5 LANSRV-PAR (link.rs queue_r_raw): an R record as type + body (the spectator lane, relay_spect.cpp)
  std::optional<uint32_t> queue_r_raw(uint8_t rtype, const std::vector<uint8_t>& body, uint64_t tag, uint64_t origin_us);
  // Replace queued/unacked R records matching pred(rtype, tag) by NOP tombstones (keeps the rseq stream
  // contiguous). Returns how many.
  size_t void_r(const std::function<bool(uint8_t, uint64_t)>& pred);
  size_t r_unacked() const { return r_out_.size(); }
  size_t r_outstanding() const;
  size_t r_unacked_bytes() const { return r_out_bytes_; }
  uint64_t rto_us() const;
  uint64_t pto_us() const;
  bool wants_flush(uint64_t now) const;
  std::optional<uint64_t> next_deadline(uint64_t now) const;
  void on_timers(uint64_t now);
  Header make_header(uint64_t now, uint8_t kind);
  // Test/fuzz helper: a correctly tagged DATA datagram whose record area is `payload` verbatim.
  std::vector<uint8_t> build_raw(uint64_t now, const std::vector<uint8_t>& payload);
  void note_sent(uint64_t now, size_t len);
  // Pack pending R records and the owner's items into as few datagrams as possible, within the frame budget
  // and an optional byte cap; `force` sends at least one (keepalive / ack).
  BuildResult build(uint64_t now, const std::vector<OutItem>& items, bool force,
                    std::optional<size_t> byte_cap = std::nullopt);

 private:
  struct ROut {
    uint32_t rseq = 0;
    std::vector<uint8_t> bytes;
    uint8_t rtype = 0;
    uint64_t tag = 0;
    uint64_t first_tx = 0, last_tx = 0;
    uint32_t tx_count = 0;
    bool acked = false, lost = false, sparse = false;
    uint8_t sparse_left = 0;
    uint64_t origin_us = 0;
  };

  void on_ack(uint32_t r_ack, uint32_t r_sack, const SackExt* ext, std::optional<uint64_t> echo_sent);
  uint32_t sack_bits() const;
  uint64_t next_token_time(uint64_t now) const;
  void refill(uint64_t now);

  LaneKey tx_key_, rx_key_;
  uint32_t next_seq_ = 1;
  ReplayWindow replay_;
  std::optional<std::pair<uint32_t, uint64_t>> echo_;  // (peer t_tx, our rx time)
  std::optional<uint32_t> last_echo_used_;
  uint32_t r_next_ = 1;
  std::deque<ROut> r_out_;
  size_t r_out_bytes_ = 0;
  uint32_t rto_backoff_ = 0;
  bool tlp_fired_ = false;
  uint64_t last_r_tx_ = 0;
  uint32_t r_in_next_ = 1;
  std::map<uint32_t, Record> r_in_buf_;
  std::optional<uint64_t> ack_due_at_;
  uint64_t tokens_ = 0;
  uint64_t tokens_at_ = 0;
};

}  // namespace lansrv
