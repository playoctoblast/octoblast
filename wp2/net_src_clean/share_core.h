// share_core.h -- clean layer C (the share layer): the three replaced routines Start / Step / End over the relay
// client's set sequencer, free of the emulator (design notes, not public).
//
// Written in the clean room (P2-3) from interface spec revision 2 (§8, §12) and host API §3, §8, our session's call
// sites and the hand-over traces; no code or design of the earlier runner layers was seen. share.cpp binds it to the
// H1 seam (registers, guest memory, cycle charge); the unit tests drive it with a fake memory and a scripted peer.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include "wm_net.h"

namespace blt2_clean {

// Guest memory as the ARM9 sees it inside the trap (host API §4).
class ShareMemory {
public:
    virtual ~ShareMemory() = default;
    virtual uint8_t read8(uint32_t addr) = 0;
    virtual void write8(uint32_t addr, uint8_t v) = 0;
    virtual void write16(uint32_t addr, uint16_t v) = 0;
    virtual void write32(uint32_t addr, uint32_t v) = 0;
};

// The registers a routine is entered with, and its outcome.
struct ShareCall {
    uint32_t r0 = 0, r1 = 0, r2 = 0, r3 = 0, sp = 0;
    uint64_t frame = 0;   // the emulated frame the call runs in (stall_frames)
};
struct ShareResult {
    uint32_t r0 = 0;       // the routine's result
    uint32_t cycles = 0;   // the cycle charge
};

// Results the game knows (interface spec §8.2, §10).
enum : uint32_t {
    kShareOk = 0,         // a set was consumed
    kShareBadParam = 6,   // [own] Start with parameters outside the DS ranges (never seen)
    kShareNoSet = 5,      // no set this frame
    kShareNoSession = 7,  // [own] Step without a bound session
};

// The eight counters of host API §8, cumulative over the process.
struct ShareCounters {
    long long ds_epoch = 0;   // 0 / 0 before the first session (interface spec §8.5)
    long long L = 0;
    long long sets_rx = 0, sets_consumed = 0, sets_stale = 0, sets_dropped_full = 0;
    long long own_lag_bad = 0, stall_frames = 0;
};

class ShareCore {
public:
    static constexpr size_t kQueueCap = 64;     // [own] sets held between take and consume
    static constexpr size_t kPushMemory = 64;   // inputs kept for own_lag_bad
    static constexpr uint32_t kSetBufBytes = 0x200;
    static constexpr uint32_t kInfoReadOffset = 0x810;   // the dsInfo u16 the game reads (interface spec §8.4)
    static constexpr uint32_t kCyclesStart = 2400, kCyclesStepOk = 1400, kCyclesStepNone = 120, kCyclesEnd = 400;

    // ── the routines (H1 sites 0, 2, 1); `client` = the live relay client (may be null) ──
    ShareResult start(const ShareCall& c, ShareMemory& mem, wmnet::Client* client);
    ShareResult step(const ShareCall& c, ShareMemory& mem, wmnet::Client* client);
    ShareResult end(const ShareCall& c, ShareMemory& mem, wmnet::Client* client);

    // ── from layer A (P2-3 question 01) ──
    void note_station(bool parent, uint8_t aid, uint32_t bss_epoch);
    void note_relay_open(const wmnet::DsOpen& o);
    void note_relay_close(const wmnet::DsClose& c);

    // ── runner ──
    bool pace_nudge(double* ds, bool allow) const;
    std::string stats_json() const;
    std::string session_save() const;
    bool replay_begin(const std::string& text, wmnet::Client* client, std::string* err);
    void replay_end();
    // [DURUM-CEKIRDEK] a console state of another station (the room's host) was loaded into this LIVE session
    // (docs/v36/DURUM-CEKIRDEK.md §4): the layer goes on from the state's set key on the live client, never in playback.
    // `text` = the state's session text; `refeed` = the sets after the state's point that this station already consumed
    // (in order: text's next_n .. this binding's next_n - 1), handed to the game again before the queued ones. Bound to
    // the same session: this station keeps its own aid / K / J / L (its inputs keep going to its own seat) and pushes no
    // input it pushed already. Not bound (a console that never started the session, DURUM-YOLLAR), or bound only by its
    // own Start with no relay open seen and nothing consumed (a rebuild that held the open back: "opened by state"): the
    // text's binding (its aid, K, J, L, epoch), the refeed as its queue, no input below the text's next index pushed again.
    // false + *err: refused, nothing changed.
    bool live_attach(const std::string& text, const std::vector<wmnet::DsSet>& refeed, std::string* err);
    void reset();   // the state of a fresh process (register_title, i.e. every new console): counters 0 included

    const ShareCounters& counters() const { return cnt_; }
    bool bound() const { return b_.on; }
    uint32_t next_n() const { return b_.next_n; }
    size_t queued() const { return b_.queue.size(); }
    bool playback() const { return playback_; }

    // The bound session (public for tests).
    struct Binding {
        bool on = false;
        bool open_seen = false;   // K / J / L come from the relay's open (else provisional, question 01)
        bool closed = false;
        uint32_t epoch = 0;
        uint8_t aid = 0, port = 0;
        uint16_t bitmap = 0, dl = 0;
        uint32_t set_bytes = 0;
        uint32_t k = 0, j = 0, l = 0;
        uint32_t next_n = 0;   // the next set the game consumes
        uint32_t want = 0;     // the lowest set still accepted into the queue (below: stale)
        bool lead_counting = true;   // provisional binding: counting the empty lead-in sets
        bool first_seen = false;     // provisional binding: K taken from the first set
        uint64_t consumed = 0;       // sets the game consumed in this binding
        uint64_t push_from = 0;      // [DURUM-CEKIRDEK] inputs below this index were pushed before a live_attach
        std::deque<wmnet::DsSet> queue;
        std::deque<std::pair<uint64_t, std::vector<uint8_t>>> pushed;   // (input index, record)
    };
    const Binding& binding() const { return b_; }

private:
    void bind_from_open(const wmnet::DsOpen& o);
    void take_all(wmnet::Client* client);
    void note_frame_result(uint64_t frame, bool ok);
    wmnet::Client* source(wmnet::Client* live) const { return playback_ ? replay_client_ : live; }

    Binding b_;
    ShareCounters cnt_;
    // layer A's facts
    bool st_parent_ = true;
    uint8_t st_aid_ = 0;
    uint32_t st_bss_ = 0;
    bool have_open_ = false;
    wmnet::DsOpen last_open_{};
    // playback
    bool playback_ = false;
    wmnet::Client* replay_client_ = nullptr;
    // frames
    bool have_frame_ = false;
    uint64_t frame_ = 0;
    bool frame_ok_ = false, frame_counted_ = false;
    bool last_step_stalled_ = false;
    // diagnostics
    uint32_t last_epoch_made_ = 0;
    uint64_t n_start_ = 0, n_step_ = 0, n_end_ = 0, n_stall_steps_ = 0, n_replay_begin_ = 0, n_refused_ = 0;
    uint64_t n_live_attach_ = 0, n_refed_ = 0;   // [DURUM-CEKIRDEK]
};

// Parse and range-check a session text without changing anything (D-SEEDRANGE). On success fills *out.
bool share_parse_session(const std::string& text, ShareCore::Binding* out, std::string* err);

}  // namespace blt2_clean
