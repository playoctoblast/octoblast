// wm_net_link.h -- one end of a B2W/2 session for the runner-side client
// "wmnet": datagram sequencing + 128-wide anti-replay window, tag check, RTT
// from t_tx/t_echo/t_held, and the R lane (bomberman-lt2 PLAN §4.1,
// net/blt2-net/PROTOCOL.md §5). C++ port of net/blt2-net/src/transport/
// {link,antireplay,rtt}.rs; same constants and the same decisions, so a
// runner and the relay behave symmetrically:
//
// - every DATA header carries r_ack (next expected rseq) + 32-bit SACK; while
//   records more than 32 beyond r_ack are buffered, every DATA datagram
//   starts with a SACK_EXT record covering the whole 512-record window;
// - RTO = max(2*SRTT, 30 ms), doubled per consecutive timeout up to 250 ms;
//   tail-loss probe after 2*SRTT; RACK-style loss (a record sent later was
//   acked) and echo-based loss (the peer echoes a datagram we sent after the
//   record's last transmission + SRTT/4 without acking it);
// - sparse records (association, PARENT_STATE, DS_OPEN/CLOSE, DISASSOC) are
//   copied into the next 2 datagrams as well;
// - at most 512 records / 512 KB unacked per link (the owner keeps further
//   records in its own FIFO backlog); the receiver reorders up to 512 ahead;
// - at most budget_per_frame datagrams per DS frame (token bucket), records
//   are coalesced.
//
// Single-threaded: owned by the client's network thread.
#pragma once

#include <bitset>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

#include "wm_net_codec.h"

namespace wmnet {

constexpr uint64_t FRAME_US = 16715;  // one DS frame (1000/59.8261 ms)

struct LinkConfig {
    uint64_t rto_min_us = 30000;
    uint64_t rto_max_us = 250000;
    uint64_t ack_delay_us = 2000;
    uint64_t frame_us = FRAME_US;
    uint64_t budget_per_frame = 4;
    uint32_t r_window = R_WINDOW;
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
    // Datagram loss seen by this receiver (gaps in the peer's seq), ppm.
    uint32_t rx_loss_ppm() const;
};

namespace prio {
constexpr uint8_t CONTROL = 0;
constexpr uint8_t F = 10;
constexpr uint8_t R_RETX = 20;
constexpr uint8_t R_NEW = 30;
constexpr uint8_t U = 50;
// Items at or above this priority only ride in datagrams sent anyway.
constexpr uint8_t REDUNDANT = 80;
constexpr uint8_t SPARSE = 90;
}  // namespace prio

// A non-R framed record the owner wants in the next datagram(s).
struct OutItem {
    std::vector<uint8_t> bytes;
    uint8_t prio = prio::U;
    uint64_t key = 0;
};

struct BuildResult {
    std::vector<std::vector<uint8_t>> datagrams;
    std::vector<uint64_t> unsent_keys;
};

class ReplayWindow {
public:
    static constexpr uint32_t SIZE = 128;
    uint32_t highest() const { return highest_; }
    bool check(uint32_t seq) const;
    // Commit (must have passed check). True if it is the new highest.
    bool accept(uint32_t seq);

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
    // SEC-3: the send key's seq space is used up (after 2^32 - 1 datagrams);
    // build() sends nothing more and the session ends by the peer's silence.
    bool exhausted() const { return next_seq_ == 0; }
    void set_next_seq(uint32_t s) { next_seq_ = s; }  // tests

    // ---- receive
    bool precheck(uint32_t seq) const { return replay_.check(seq); }
    uint32_t highest_rx_seq() const { return replay_.highest(); }
    // Authenticate + account a datagram whose header decoded (timing, acks).
    // SEC-3: d is opened in place: on success its payload is plaintext.
    RecvError receive(uint64_t now, const Header& h, uint8_t* d, size_t n,
                      RecvInfo* info);
    // Hand an R record to the reorder buffer; appends the records now
    // deliverable in rseq order to *out.
    void recv_r(uint64_t now, uint32_t rseq, Record rec, std::vector<Record>* out);
    uint32_t r_in_next() const { return r_in_next_; }
    std::optional<std::vector<uint8_t>> sack_ext_framed() const;

    // ---- send
    // Queue an R record. False when the window (512 records / 512 KB) is
    // full: the owner keeps it in its own FIFO backlog.
    bool queue_r(const Record& rec, bool sparse, uint32_t* rseq_out = nullptr);
    size_t r_unacked() const { return r_out_.size(); }
    size_t r_outstanding() const;
    size_t r_unacked_bytes() const { return r_out_bytes_; }
    uint64_t rto_us() const;
    uint64_t pto_us() const;
    bool wants_flush(uint64_t now) const;
    // Earliest time the frame budget allows another datagram.
    uint64_t token_ready_at(uint64_t now) const { return next_token_time(now); }
    std::optional<uint64_t> next_deadline(uint64_t now) const;
    void on_timers(uint64_t now);
    Header make_header(uint64_t now, uint8_t kind);
    void note_sent(uint64_t now, size_t len);
    // Pack pending R records and the owner's items into as few datagrams as
    // possible within the frame budget; `force` sends at least one.
    BuildResult build(uint64_t now, std::vector<OutItem>& items, bool force);

private:
    struct ROut {
        uint32_t rseq;
        std::vector<uint8_t> bytes;
        uint8_t rtype;
        uint64_t first_tx = 0, last_tx = 0;
        uint32_t tx_count = 0;
        bool acked = false, lost = false, sparse = false;
        uint8_t sparse_left = 0;
    };

    void on_ack(uint32_t r_ack, uint32_t r_sack, const SackExt* ext,
                std::optional<uint64_t> echo_sent);
    uint32_t sack_bits() const;
    uint64_t next_token_time(uint64_t now) const;
    void refill(uint64_t now);

    LaneKey tx_key_, rx_key_;
    uint32_t next_seq_ = 1;  // 0 = used up (SEC-3: never wraps)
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

}  // namespace wmnet
