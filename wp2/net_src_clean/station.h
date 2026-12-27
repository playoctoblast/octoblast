// station.h -- clean layer A ("the station"): internal types (design notes, not public).
//
// One Station object answers the game's requests at the IPC FIFO, runs the parent or the child half of a wireless
// session and talks to the relay through a StationNet (a wmnet::Client in the runner, a fake in the unit tests).
// Written from the interface spec revision 2, the host API and the hand-over copies only (clean room, P2-2).
// Everything runs on the emulation thread. All times are system cycles (33 513 982 Hz).
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "wm_net_codec.h"
#include "wm_net.h"   // wmnet::Event (held child rounds)   // the relay records (wmnet::ParentState, Beacon, WmRound, ...)

namespace wmnet { struct Event; }

namespace blt2_clean {

// ── what the station needs from the runner ───────────────────────────────────────────────────────────────────────
struct GuestBus {   // main RAM as the ARM7 sees it
    virtual ~GuestBus() = default;
    virtual uint8_t r8(uint32_t a) = 0;
    virtual void w8(uint32_t a, uint8_t v) = 0;
    virtual uint16_t r16(uint32_t a) { return uint16_t(r8(a) | (r8(a + 1) << 8)); }
    virtual uint32_t r32(uint32_t a) { return uint32_t(r16(a)) | (uint32_t(r16(a + 2)) << 16); }
    virtual void w16(uint32_t a, uint16_t v) { w8(a, uint8_t(v)); w8(a + 1, uint8_t(v >> 8)); }
    virtual void w32(uint32_t a, uint32_t v) { w16(a, uint16_t(v)); w16(a + 2, uint16_t(v >> 16)); }
};

struct Injector {   // the ARM7 -> ARM9 FIFO (host API §4, seam S2)
    virtual ~Injector() = default;
    virtual bool ready() = 0;
    virtual bool inject(uint32_t word) = 0;
};

// The relay client calls the station makes (wm_net.h, the same names and meanings).
struct StationNet {
    virtual ~StationNet() = default;
    virtual bool local() const = 0;   // a party-mode in-process peer stands behind it
    virtual void start() = 0;         // the session start at request 0x00 (party mode only, design §10.1)
    virtual void set_dormant(bool on) = 0;
    virtual bool poll_event(wmnet::Event* out) = 0;
    virtual size_t pending_events() const = 0;
    virtual uint64_t now_us() const = 0;
    virtual uint64_t srtt_us() const = 0;
    virtual void parent_state(const wmnet::ParentState& ps) = 0;
    virtual void publish_beacon(const wmnet::Beacon& b) = 0;
    virtual void withdraw_beacon() = 0;
    virtual void assoc_respond(const wmnet::AssocResp& r) = 0;
    virtual void send_round(const wmnet::WmRound& r) = 0;
    virtual void assoc_request(const wmnet::AssocReq& a) = 0;
    virtual void child_auto_reply(bool on) = 0;
    virtual void child_null_reply(bool on) = 0;
    virtual uint32_t child_reply_mode(bool auto_reply, bool null_reply) = 0;
    virtual uint32_t push_reply(uint32_t assoc_epoch, std::vector<wmnet::Packet> pkts) = 0;
    virtual void clear_replies() = 0;
    virtual void disassoc(const wmnet::Disassoc& d) = 0;
};

// What the station tells layer C (design §10.3); the runner wires these to share_note_*.
struct ShareNotes {
    std::function<void(bool parent, uint8_t aid, uint32_t bss)> station;
    std::function<void(const wmnet::DsOpen&)> open;
    std::function<void(const wmnet::DsClose&)> close;
};

// ── constants (design §3) ────────────────────────────────────────────────────────────────────────────────────────
constexpr uint64_t kFrame = 560190;
constexpr double kHz = 33513982.0;
constexpr uint64_t kHandleDelay = 2144;
constexpr uint64_t kRetry = 1024;
constexpr uint64_t kTick = 8378;
constexpr uint64_t kSlot0 = 133657;
constexpr uint64_t kRoundTime = 33513;
constexpr uint32_t kBusyFlag = 0x027FFF96u;
constexpr uint64_t kNever = UINT64_MAX;

inline uint64_t ms_cycles(double ms) { return uint64_t(ms * kHz / 1000.0); }
inline uint64_t period_cycles(uint32_t v) { return uint64_t(double(v) * 1024e-6 * kHz); }   // ⌊v × 1 024 µs⌋
// a remote parent's beacon period (its parameter block +0x18, from the network): at least 10 units. 0 made the child's
// beacon-indication timer due at the same instant forever (run_events never returned, the callback queue grew until
// the process ran out of memory); real games send much larger values (3.7 K-ARAC, fuzz_wm_layer_a)
inline uint64_t remote_period_cycles(uint32_t v) { return period_cycles(v < 10 ? 10 : v); }
// the parent's four round slots inside a frame [E: every send_round of the D references]
inline uint64_t slot_offset(int k) {
    static const uint64_t kSlots[4] = {133657, 273704, 413752, 553800};
    return kSlots[k & 3];
}

// States of status block +0x00 (interface spec §6).
enum : uint16_t { kReady = 0, kStop = 1, kIdle = 2, kBusy = 3, kScanning = 5, kParent = 7, kChild = 8,
                  kParentMp = 9, kChildMp = 10 };

// ── the station ──────────────────────────────────────────────────────────────────────────────────────────────────
class Station {
public:
    Station(GuestBus* bus, Injector* inj);
    ~Station();

    void set_net(StationNet* net) { net_ = net; }
    void set_share_notes(ShareNotes n) { notes_ = std::move(n); }
    void set_mac(const std::array<uint8_t, 6>& mac) { mac_ = mac; }
    const std::array<uint8_t, 6>& mac() const { return mac_; }

    // seams (host API §2.1)
    void on_arm9_word(uint32_t word, uint64_t now);
    void run_events(uint64_t now);
    uint64_t next_event_time() const;

    // end every role and forget the session (host API §2.2 reset; design §13)
    void reset();

    // facts for the host API (§6 stats, pacing)
    bool session_active() const { return session_; }
    bool wants_service() const;   // work waiting that needs emulated time (host API §2.2 service slices)
    // A parent's emulated time in the frame's sleep follows the wall clock: true while `emu_now` is behind the line from
    // the frame's start to its end over one frame period of wall time (P2-5 fix 3, F3-1). `wall_us`: a steady clock.
    bool parent_behind_wall(uint64_t emu_now, uint64_t wall_us);
    void set_pace_hold(bool on) { pace_hold_ = on; }   // tests: off = the fix-3 behaviour
    uint16_t status_word() const { return state_; }
    bool child_associated() const { return role_ == Role::Child && child_.associated; }
    uint64_t parent_rounds() const { return parent_rounds_; }
    bool child_round_phase(uint64_t* age_us, uint32_t* arrivals);
    std::string stats_fields() const;   // free-form counters, JSON members without braces

private:
    enum class Role { None, Parent, Child };

    // ---- callbacks (design §5)
    struct Callback {
        uint16_t id = 0;
        std::function<void()> fill;   // writes the mailbox fields and the status fields shown with it; client calls
        std::function<void()> after;  // runs right after the injection, in the same activation
        uint32_t done_addr = 0;       // a request's own callback: its slot gets the done mark after the injection
        uint16_t done_id = 0;
    };
    void queue_cb(uint16_t id, std::function<void()> fill, std::function<void()> after = nullptr,
                  uint32_t done_addr = 0, bool prio = false);
    void pump_mailbox();
    void box8(uint32_t off, uint8_t v) { bus_->w8(box_ + off, v); }
    void box16(uint32_t off, uint16_t v) { bus_->w16(box_ + off, v); }
    void box32(uint32_t off, uint32_t v) { bus_->w32(box_ + off, v); }
    void boxbytes(uint32_t off, const uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) bus_->w8(box_ + off + uint32_t(i), p[i]); }
    void boxzero(uint32_t off, size_t n) { for (size_t i = 0; i < n; ++i) bus_->w8(box_ + off + uint32_t(i), 0); }
    void head(uint16_t id, uint16_t result = 0) { box16(0, id); box16(2, result); }
    void st16(uint32_t off, uint16_t v) { bus_->w16(status_ + off, v); }
    void st32(uint32_t off, uint32_t v) { bus_->w32(status_ + off, v); }
    void stbytes(uint32_t off, const uint8_t* p, size_t n) { for (size_t i = 0; i < n; ++i) bus_->w8(status_ + off + uint32_t(i), p[i]); }
    void set_state(uint16_t s) { state_ = s; st16(0, s); }
    void cb4(uint16_t id, uint16_t result = 0);

    // ---- dispatcher (design §4)
    struct Pending { uint32_t addr; uint64_t due; };
    void handle(uint32_t addr);
    void done_mark(uint32_t addr, uint16_t id) { bus_->w16(addr, uint16_t(id | 0x8000)); }
    void req_init(uint32_t a);
    void req_reset(uint32_t a);
    void req_end(uint32_t a);
    void req_lifetime(uint32_t a);
    void req_mp_param(uint32_t a);
    void req_measure(uint32_t a);
    void req_parent_param(uint32_t a);
    void req_parent_start(uint32_t a);
    void req_game_info(uint32_t a);
    void req_entry(uint32_t a);
    void req_mp_start(uint32_t a);
    void req_port_send(uint32_t a);
    void req_scan(uint32_t a);
    void req_scan_stop(uint32_t a);
    void req_connect(uint32_t a);
    void req_leave(uint32_t a);
    void req_mp_stop(uint32_t a);

    // ---- events (design §10)
    void service_tick();
    void route(const wmnet::Event& ev);

    // ---- parent (design §7, §9)
    struct Kid {
        bool used = false;
        bool ready = false;     // one of its replies reached the parent since the association
        bool stalled = false;
        bool leaving = false;   // its 0x08 / 9 is queued; freed when that callback is injected
        std::array<uint8_t, 6> mac{};
        uint32_t assoc_epoch = 0;
        uint8_t slot = 0;
        uint64_t last_traffic = 0;
        bool have_reply = false;   // the reply of the round in flight
        std::vector<uint8_t> payload;   // its data item (empty = none)
        uint8_t port = 0;
        bool reply_has_item = false;
        uint16_t rx_seq = 0;
    };
    struct SendReq {
        uint32_t addr = 0;
        uint32_t data = 0;
        uint16_t len = 0, dest = 0, port = 0, prio = 0;
        uint32_t cb = 0, arg = 0;
        uint16_t fail = 0, ok = 0;
        uint16_t seq1a = 0xFFFF;   // 0x81 +1A
        uint16_t seq = 0;          // ports 8..15: the sequence number, kept when the send goes out again
        int tries = 0;
    };
    struct Departure { uint8_t aid; uint16_t reason; };
    void parent_beacon();
    void parent_slot();
    void parent_prepare_next();
    void parent_round_status();
    void parent_try_complete();
    bool new_kid_given_up(int aid) const;
    uint64_t sent_us_ = 0;
    std::array<uint32_t, 8> member_rtt_us_{};   // the relay's round trip to each member, by slot (STATS)
    void parent_complete();
    void parent_departure(uint8_t aid, uint16_t reason, bool call_disassoc);
    void parent_on_assoc_req(const wmnet::AssocReq& a);
    void parent_on_disassoc(const wmnet::Disassoc& d);
    void parent_on_member(const wmnet::MemberEvent& m);
    void parent_on_reply(const wmnet::WmReply& r);
    void parent_stop(bool from_reset);
    void parent_reset_tail();
    bool reset_tail_pending_ = false;
    std::vector<uint8_t> beacon_ginfo() const;
    std::vector<uint8_t> beacon_pparam() const;
    uint16_t kid_bitmap() const;    // associated and not leaving
    uint16_t used_bitmap() const;   // associated, leaving ones included
    uint64_t next_slot_after(uint64_t t) const;
    bool slot_allowed(int k) const;

    // ---- child (design §8, §9.5)
    struct Seen {   // the beacon cache, one record per parent MAC
        std::array<uint8_t, 6> mac{};
        uint32_t bss = 0;
        uint8_t flags = 0;
        std::vector<uint8_t> pparam, ginfo;
        bool fresh = false;
    };
    struct ChildSend { uint32_t addr; uint32_t seq; uint32_t data; uint16_t len, port, dest; uint32_t cb, arg; };
    void child_on_beacon(const wmnet::Beacon& b);
    void child_on_assoc_resp(const wmnet::AssocResp& r);
    void child_on_round(const wmnet::Event& ev);
    void child_pump_rounds();
    void child_process_round(const wmnet::Event& ev);
    void child_on_disassoc(const wmnet::Disassoc& d);
    void child_on_parent_state(const wmnet::ParentState& ps);
    void child_on_close(const wmnet::DsClose& c);
    void child_scan_end();
    void child_disconnected(uint16_t reason, bool call_disassoc, bool lost = false);
    void child_release_hold();
    void forget_parent_beacon();
    void child_drop_association();
    void child_beacon_lost();
    void child_mp_timeout();
    void child_beacon_ind(const std::vector<uint8_t>& rec);

    // ---- members
    GuestBus* bus_;
    Injector* inj_;
    StationNet* net_ = nullptr;
    ShareNotes notes_;
    std::array<uint8_t, 6> mac_{{0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20}};

    bool session_ = false;
    Role role_ = Role::None;
    uint16_t state_ = 0;
    uint32_t work_ = 0, status_ = 0, box_ = 0;
    uint64_t now_ = 0, word_t_ = 0;
    uint64_t pace_frame_ = 0, pace_wall0_ = 0;
    bool pace_hold_ = true;   // the frame the wall-clock line belongs to, and its start (µs)

    std::deque<Pending> pending_;
    // the mailbox queues (design §5): a request's own callback goes before waiting indications, but the callback to
    // inject next is picked at each injection [E: m2_02_d_party8s_d1 f1512]
    std::deque<Callback> prio_q_, norm_q_;
    bool have_next_ = false;
    Callback next_cb_;
    uint32_t cur_addr_ = 0, measure_addr_ = 0, scan_addr_ = 0;
    uint16_t cur_id_ = 0;
    bool cur_marked_ = false;
    bool pick_next();
    bool mailbox_idle() const { return !have_next_ && prio_q_.empty() && norm_q_.empty(); }
    uint64_t box_retry_ = kNever;
    uint64_t tick_ = kNever;
    uint32_t lifetime_units_ = 0x28;   // 0x1D fourth value, × 100 ms

    // measurement / scan
    uint64_t measure_at_ = kNever;
    uint16_t measure_ch_ = 0;
    uint64_t scan_at_ = kNever;
    uint32_t scan_buf_ = 0;
    uint16_t scan_ch_ = 0;
    std::array<uint8_t, 6> scan_filter_{};
    bool scanned_once_ = false, measured_once_ = false;

    // parent
    std::array<uint8_t, 0x38> pblock_{};
    std::vector<uint8_t> game_info_;
    bool record_changed_ = false, first_beacon_ = true, first_info_ = true;
    uint32_t bss_ = 0, beacon_version_ = 0;
    uint16_t psize_ = 0, csize_ = 0;
    uint64_t beacon_at_ = kNever, beacon_base_ = 0, beacon_period_ = 0;
    uint64_t beacon_n_ = 0;
    bool mp_ = false;
    uint32_t rbuf_ = 0, rsize_ = 0, sbuf_ = 0, ssize_ = 0;
    int half_ = 1;   // the half of the last round (the first round uses half 0)
    uint16_t freq_ = 0x10;
    std::array<Kid, 8> kids_{};
    std::deque<SendReq> sends_;
    std::vector<SendReq> in_round_;
    std::vector<Departure> deferred_;
    bool in_flight_ = false, slot_waiting_ = false;
    uint64_t sent_at_ = 0, slot_at_ = kNever, min_at_ = kNever;
    uint16_t expected_ = 0, round_dest_ = 0, round_ready_ = 0;
    uint32_t round_no_ = 0;
    uint64_t parent_rounds_ = 0;
    std::array<uint16_t, 16> pseq_{};
    bool pending_30c_ = false, pending_3c2_ = false;

    // child
    Seen* find_seen(const std::array<uint8_t, 6>& mac);
    std::vector<Seen> seen_;
    struct {
        bool associated = false, connecting = false, mp = false;
        uint8_t aid = 0;
        uint32_t bss = 0, assoc_epoch = 0;
        std::array<uint8_t, 6> parent{};
        uint16_t tgid = 0;
        uint64_t period = 0;
        uint64_t last_beacon = 0, last_round = 0;
        uint64_t beacon_loss_at = kNever, mp_life_at = kNever, hold_at = kNever, ind_at = kNever, ind_base = 0;
        uint64_t ind_n = 0;
        bool lobby_parent = true;
        bool game_mp = false;
        std::deque<wmnet::Event> held;   // rounds polled, not yet given to the game
        bool r13_pending = false;        // a round's 0x0E / 13 is still to go in
        uint64_t next_ok = 0;            // the earliest time for the next round's callbacks
        uint32_t last_ver = 0;
        bool have_ver = false;   // the game started MP (0x0E) and has not stopped it (0x10, 0x0D, 0x01)
        std::vector<uint8_t> rec;   // the parent's game-info record, for the timed 0x80 / 16
        bool beacon_lost_sent = false;
        bool hold_pending_close = false;
        uint16_t round13_seq = 0;
        bool first_round = true;
        std::deque<ChildSend> sends;
        std::array<uint16_t, 16> seq{};
        std::array<uint16_t, 16> rx_seq{};
        uint64_t round_t_us = 0;
        uint32_t arrivals = 0;
    } child_;
    uint8_t last_ds_l_ = 2;
    bool final_close_ = false, hold_candidate_ = false;
    uint64_t hold_from_ = 0;

    // counters
    uint64_t n_req_ = 0, n_cb_ = 0, n_retry_ = 0, n_fifo_full_ = 0, n_unknown_ = 0, n_partial_ = 0,
             n_stale_reply_ = 0, n_timeouts_ = 0, n_rounds_rx_ = 0;
};

// ── the MP frame (design §9.2): pure functions ───────────────────────────────────────────────────────────────────
struct FrameItem {
    uint8_t port = 0;
    std::vector<uint8_t> data;
    uint16_t seq = 0;      // ports 8..15
    uint16_t dest = 0;     // parent items
    bool has_dest = false;
};
// One item: header (bit 12 when a destination word follows) | port << 8 | len / 2, data, [seq], [dest].
void frame_put(std::vector<uint8_t>& out, const FrameItem& it);
uint16_t frame_header(const FrameItem& it);
// Every item of a frame (an empty parent frame is the u16 0); false on a malformed frame.
bool frame_parse(const std::vector<uint8_t>& f, std::vector<FrameItem>* items);

}  // namespace blt2_clean
