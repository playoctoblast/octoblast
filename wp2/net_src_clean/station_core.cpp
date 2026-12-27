// station_core.cpp -- clean layer A: the dispatcher, the mailbox, the timers, the requests both roles share and the
// event pump (design notes, not public). Clean room, P2-2.
#include "station.h"

#include "wm_net.h"

#include <algorithm>
#include <cstdio>
#include <variant>

namespace blt2_clean {

Station::Station(GuestBus* bus, Injector* inj) : bus_(bus), inj_(inj) {}
Station::~Station() = default;

// ── timers ───────────────────────────────────────────────────────────────────────────────────────────────────────
// Every deadline the station holds, in the order entries due at the same time run (design §3).
namespace {
enum Due { kDueMailbox, kDueRequest, kDueMeasure, kDueScan, kDueBeacon, kDueSlot, kDueRoundMin, kDueTick,
           kDueLifetime, kDueBeaconLoss, kDueMpLife, kDueHold, kDueInd, kDueRound, kDueCount };
}

uint64_t Station::next_event_time() const {
    uint64_t t = kNever;
    auto take = [&](uint64_t v) { t = std::min(t, v); };
    take(box_retry_);
    if (!pending_.empty()) take(pending_.front().due);
    take(measure_at_);
    take(scan_at_);
    take(beacon_at_);
    take(slot_at_);
    take(min_at_);
    take(tick_);
    take(child_.beacon_loss_at);
    take(child_.mp_life_at);
    take(child_.hold_at);
    take(child_.ind_at);
    if (!child_.held.empty() && !child_.r13_pending) take(child_.next_ok);
    return t;
}

void Station::run_events(uint64_t now) {
    now_ = now;
    for (int guard = 0; guard < 10000; ++guard) {
        uint64_t best = kNever;
        int which = -1;
        auto cand = [&](uint64_t v, int k) {
            if (v <= now && v < best) { best = v; which = k; }
        };
        cand(box_retry_, kDueMailbox);
        if (!pending_.empty()) cand(pending_.front().due, kDueRequest);
        cand(measure_at_, kDueMeasure);
        cand(scan_at_, kDueScan);
        cand(beacon_at_, kDueBeacon);
        cand(slot_at_, kDueSlot);
        cand(min_at_, kDueRoundMin);
        cand(tick_, kDueTick);
        cand(child_.beacon_loss_at, kDueBeaconLoss);
        cand(child_.mp_life_at, kDueMpLife);
        cand(child_.hold_at, kDueHold);
        cand(child_.ind_at, kDueInd);
        if (!child_.held.empty() && !child_.r13_pending) cand(child_.next_ok, kDueRound);
        if (which < 0) return;
        switch (which) {
            case kDueMailbox: box_retry_ = kNever; pump_mailbox(); break;
            case kDueRequest: {
                const Pending p = pending_.front();
                pending_.pop_front();
                word_t_ = p.due - kHandleDelay;
                handle(p.addr);
                if (slot_waiting_ && pending_.empty()) parent_slot();
                break;
            }
            case kDueMeasure: {
                measure_at_ = kNever;
                set_state(kIdle);
                const uint16_t ch = measure_ch_;
                const uint16_t ratio = ch == 1 ? 1 : 0;   // design §7.1 (review §2.2)
                queue_cb(0x1E, [this, ch, ratio] { head(0x1E); box16(8, ch); box16(0xA, ratio); }, nullptr, measure_addr_);
                measure_addr_ = 0;
                break;
            }
            case kDueScan: scan_at_ = kNever; child_scan_end(); break;
            case kDueBeacon: parent_beacon(); break;
            case kDueSlot: parent_slot(); break;
            case kDueRoundMin: min_at_ = kNever; parent_try_complete(); break;
            case kDueTick: service_tick(); break;
            case kDueBeaconLoss: child_.beacon_loss_at = kNever; child_beacon_lost(); break;
            case kDueMpLife: child_.mp_life_at = kNever; child_mp_timeout(); break;
            case kDueHold: child_.hold_at = kNever; child_release_hold(); break;
            case kDueRound: child_pump_rounds(); break;
            case kDueInd:
                ++child_.ind_n;
                child_.ind_at = child_.ind_base + child_.ind_n * child_.period;
                child_beacon_ind(child_.rec);
                break;
        }
    }
}

// ── the mailbox (design §5) ──────────────────────────────────────────────────────────────────────────────────────
void Station::queue_cb(uint16_t id, std::function<void()> fill, std::function<void()> after, uint32_t done_addr,
                       bool prio) {
    Callback cb{id, std::move(fill), std::move(after), done_addr, id};
    if (!cb.done_addr && cur_addr_ && !cur_marked_ && id == cur_id_) {   // the request being handled: its own callback
        cb.done_addr = cur_addr_;
        cur_marked_ = true;
    }
    if (cb.done_addr || prio) prio_q_.push_back(std::move(cb));
    else norm_q_.push_back(std::move(cb));
    if (box_retry_ == kNever) pump_mailbox();
}

bool Station::pick_next() {
    if (have_next_) return true;
    if (!prio_q_.empty()) {
        next_cb_ = std::move(prio_q_.front());
        prio_q_.pop_front();
    } else if (!norm_q_.empty()) {
        next_cb_ = std::move(norm_q_.front());
        norm_q_.pop_front();
    } else {
        return false;
    }
    have_next_ = true;
    return true;
}

void Station::pump_mailbox() {
    if (!box_ || !pick_next()) return;
    if (bus_->r16(kBusyFlag) != 0 || !inj_->ready()) {
        ++n_retry_;
        box_retry_ = now_ + kRetry;
        return;
    }
    if (next_cb_.fill) next_cb_.fill();
    next_cb_.fill = nullptr;
    bus_->w16(kBusyFlag, 1);
    if (!inj_->inject((box_ << 6) | 10u)) {
        ++n_fifo_full_;   // the FIFO filled since ready(): the same callback again at the next check
        box_retry_ = now_ + kRetry;
        return;
    }
    ++n_cb_;
    Callback cb = std::move(next_cb_);
    have_next_ = false;
    if (cb.done_addr) done_mark(cb.done_addr, cb.done_id);
    if (pick_next()) box_retry_ = now_ + kRetry;
    if (cb.after) cb.after();
}

void Station::cb4(uint16_t id, uint16_t result) {
    queue_cb(id, [this, id, result] { head(id, result); });
}

// ── the dispatcher (design §4) ───────────────────────────────────────────────────────────────────────────────────
void Station::on_arm9_word(uint32_t word, uint64_t now) {
    const uint32_t addr = 0x02000000u | ((word >> 6) & 0x00FFFFFFu);
    pending_.push_back(Pending{addr, now + kHandleDelay});
    session_ = true;   // blocks_turbo / session_active from the game's first request (host API §8)
}

void Station::handle(uint32_t a) {
    ++n_req_;
    const uint16_t id = bus_->r16(a);
    cur_addr_ = a;
    cur_id_ = id;
    cur_marked_ = false;
    switch (id) {
        case 0x00: req_init(a); break;
        case 0x01: req_reset(a); break;
        case 0x02: req_end(a); break;
        case 0x07: req_parent_param(a); break;
        case 0x08: req_parent_start(a); break;
        case 0x0A: req_scan(a); break;
        case 0x0B: req_scan_stop(a); break;
        case 0x0C: req_connect(a); break;
        case 0x0D: req_leave(a); break;
        case 0x0E: req_mp_start(a); break;
        case 0x0F: req_port_send(a); break;
        case 0x10: req_mp_stop(a); break;
        case 0x18: req_game_info(a); break;
        case 0x19: cb4(0x19); break;
        case 0x1D: req_lifetime(a); break;
        case 0x1E: req_measure(a); break;
        case 0x21: req_entry(a); break;
        case 0x23: req_mp_param(a); break;
        default:
            ++n_unknown_;
            cb4(id);
            break;
    }
    // a request without a callback of its own in this activation: the port send gets its mark now; the measurement
    // and the scan get theirs with their later answer
    if (!cur_marked_) {
        if (id == 0x1E) measure_addr_ = a;
        else if (id == 0x0A) scan_addr_ = a;
        else done_mark(a, id);
    }
    cur_addr_ = 0;
}

void Station::req_init(uint32_t a) {
    work_ = bus_->r32(a + 4);
    status_ = bus_->r32(a + 8);
    box_ = bus_->r32(a + 0xC);
    role_ = Role::None;
    kids_ = {};
    sends_.clear();
    seen_.clear();
    child_ = {};
    child_.beacon_loss_at = child_.mp_life_at = child_.hold_at = child_.ind_at = kNever;
    // bss_ keeps counting across the game's 0x01 / 0x02 / 0x00: it counts the parents of the process (interface spec
    // §9.1), and the relay drops an old epoch [E: p25j9/impl/r_k1_o1..o3 host: bss 3 for the new room; P2-5 fix 7, F7-2]
    scanned_once_ = measured_once_ = false;
    // the status words set once (field list; design §12)
    st16(0x182, 0);
    st16(0x86, 0);
    st32(0x14, 0);
    st32(0x10, 0);
    st32(0x1C, 0);
    st16(0xC2, 0);
    st16(0x58, 1);
    st16(0x5A, 1);
    st16(0x5C, 6);
    st16(0x98, 0);
    st32(0x9A, 0);
    st32(0x38, 0);
    st32(0x30, 0);
    st32(0x3C, 0);
    st32(0x34, 0);
    static const uint8_t k40[24] = {0x04, 0x01, 0xF0, 0x00, 0xE8, 0x03, 0x00, 0x00, 0x0B, 0x02};
    stbytes(0x40, k40, sizeof k40);
    st16(0xC6, 0);
    set_state(kStop);
    stbytes(0xE0, mac_.data(), 6);
    set_state(kIdle);
    if (net_) {
        if (net_->local()) net_->start();   // party mode: the session start (design §10.1)
        else net_->set_dormant(false);      // relay mode: the client was started dormant at configure
    }
    cb4(0x00);
    tick_ = word_t_ + kTick;   // the service tick starts 8 378 cycles after the 0x00 word (design §10.2)
}

void Station::req_reset(uint32_t) {
    if (role_ == Role::Parent) {
        parent_stop(true);
    } else if (role_ == Role::Child) {
        if (child_.associated && net_) {
            wmnet::Disassoc d;
            d.bss_epoch = child_.bss;
            d.assoc_epoch = child_.assoc_epoch;
            d.aid = child_.aid;
            d.origin = wmnet::disassoc_origin::CHILD;
            d.reason = 3;
            net_->disassoc(d);
        }
        child_drop_association();
        if (child_.game_mp && net_) {   // the game reset without stopping MP itself [E: m2_03_r_room2_run1 s1 f13391]
            net_->child_auto_reply(false);
            net_->clear_replies();
        }
        child_.game_mp = false;
        st16(0x182, 0);
        st16(0x86, 0);
        st32(0x14, 0);
        st32(0x10, 0);
        st32(0x1C, 0);
        st16(0xC2, 0);
        static const uint8_t z[20] = {};
        stbytes(0x128, z, sizeof z);
        set_state(kIdle);
        st32(0x38, 0);
        st32(0x30, 0);
        st32(0x3C, 0);
        st32(0x34, 0);
    } else {
        set_state(kIdle);
    }
    role_ = Role::None;
    if (reset_tail_pending_) {   // departures queued: the rest of the reset shows with the 0x01 callback (fix 5)
        reset_tail_pending_ = false;
        queue_cb(0x01, [this] {
            parent_reset_tail();
            head(0x01);
        });
    } else {
        cb4(0x01);
    }
}

void Station::req_end(uint32_t) {
    set_state(kStop);
    set_state(kReady);
    if (net_ && !net_->local()) net_->set_dormant(true);
    tick_ = kNever;
    cb4(0x02);
    session_ = false;
}

void Station::req_lifetime(uint32_t a) {
    lifetime_units_ = bus_->r32(a + 0x10);
    if (!lifetime_units_) lifetime_units_ = 0x28;
    cb4(0x1D);
}

void Station::req_mp_param(uint32_t a) {
    const uint16_t f1 = bus_->r16(a + 8), f2 = bus_->r16(a + 0xA);
    const uint16_t mask = bus_->r16(a + 4);
    const uint16_t cur = freq_;
    const uint16_t p = psize_, c = csize_;
    if (f1 || f2) {
        st16(0x58, f1);
        st16(0x5A, f2);
        freq_ = f2;
    }
    queue_cb(0x23, [this, mask, cur, p, c] {
        head(0x23);
        box16(4, mask);
        box16(6, 0);
        box16(8, 0x3FFF);
        box16(0xA, 0);
        box16(0xC, cur);
        box16(0xE, cur);
        box16(0x10, cur);
        box16(0x12, p);
        box16(0x14, c);
        box16(0x16, 0x3E8);
        box16(0x18, 0);
        box16(0x1A, 0x104);
        box16(0x1C, 0xF0);
        boxzero(0x1E, 6);
    });
}

void Station::req_measure(uint32_t a) {
    measure_ch_ = bus_->r16(a + 6);
    const uint16_t ms = bus_->r16(a + 8);
    st16(0xE6, 2);
    set_state(kBusy);
    st16(0xC6, 1);
    measured_once_ = true;
    measure_at_ = now_ + ms_cycles(ms ? ms : 30);
}

// ── the event pump (design §10.2) ────────────────────────────────────────────────────────────────────────────────
void Station::service_tick() {
    tick_ = now_ + kTick;
    if (!net_) return;
    wmnet::Event ev;
    while (net_->poll_event(&ev)) route(ev);
    if (role_ == Role::Parent) parent_try_complete();   // a new child given up (fix 7)
    if (hold_candidate_) {   // a final close and a Disassoc without the parent's RESET: no hold (design §8.5)
        hold_candidate_ = false;
        child_.hold_pending_close = false;
        child_disconnected(3, false);
    }
}

void Station::route(const wmnet::Event& ev) {
    using K = wmnet::EventKind;
    switch (ev.kind) {
        case K::DsOpen:
            if (const auto* o = std::get_if<wmnet::DsOpen>(&ev.rec)) {
                last_ds_l_ = o->l;
                if (notes_.open) notes_.open(*o);
            }
            return;
        case K::DsClose:
            if (const auto* c = std::get_if<wmnet::DsClose>(&ev.rec)) {
                if (notes_.close) notes_.close(*c);
                if (role_ == Role::Child) child_on_close(*c);
            }
            return;
        default:
            break;
    }
    if (role_ == Role::Parent) {
        switch (ev.kind) {
            case K::AssocReq:
                if (const auto* r = std::get_if<wmnet::AssocReq>(&ev.rec)) parent_on_assoc_req(*r);
                break;
            case K::Reply:
                if (const auto* r = std::get_if<wmnet::WmReply>(&ev.rec)) parent_on_reply(*r);
                break;
            case K::Disassoc:
                if (const auto* d = std::get_if<wmnet::Disassoc>(&ev.rec)) parent_on_disassoc(*d);
                break;
            case K::MemberEvent:
                if (const auto* m = std::get_if<wmnet::MemberEvent>(&ev.rec)) parent_on_member(*m);
                break;
            case K::Stats:
                if (const auto* st = std::get_if<wmnet::StatsRecord>(&ev.rec))
                    for (const auto& e : st->entries)
                        if (e.slot < member_rtt_us_.size()) member_rtt_us_[e.slot] = e.rtt_us;
                break;
            case K::Disconnected:
            case K::Bye:
                for (int aid = 1; aid <= 7; ++aid)
                    if (kids_[aid].used) kids_[aid].stalled = true;
                parent_try_complete();
                break;
            default:
                break;
        }
    } else {
        switch (ev.kind) {
            case K::Beacon:
                if (const auto* b = std::get_if<wmnet::Beacon>(&ev.rec)) child_on_beacon(*b);
                break;
            case K::AssocResp:
                if (const auto* r = std::get_if<wmnet::AssocResp>(&ev.rec)) child_on_assoc_resp(*r);
                break;
            case K::Round:
                child_on_round(ev);
                break;
            case K::Disassoc:
                if (const auto* d = std::get_if<wmnet::Disassoc>(&ev.rec)) child_on_disassoc(*d);
                break;
            case K::ParentState:
                if (const auto* p = std::get_if<wmnet::ParentState>(&ev.rec)) child_on_parent_state(*p);
                break;
            default:
                break;
        }
    }
}

// ── host-side facts ──────────────────────────────────────────────────────────────────────────────────────────────
void Station::reset() {
    if (net_ && session_) {
        if (role_ == Role::Parent) {
            wmnet::ParentState ps;
            ps.bss_epoch = bss_;
            ps.state = wmnet::parent_state::ENDED;
            ps.parent_max = 6;
            ps.child_max = 2;
            ps.mac = mac_;
            net_->parent_state(ps);
            net_->withdraw_beacon();
        } else if (role_ == Role::Child && child_.associated) {
            wmnet::Disassoc d;
            d.bss_epoch = child_.bss;
            d.assoc_epoch = child_.assoc_epoch;
            d.aid = child_.aid;
            d.origin = wmnet::disassoc_origin::CHILD;
            d.reason = 3;
            net_->disassoc(d);
            net_->clear_replies();
        }
    }
    session_ = false;
    role_ = Role::None;
    state_ = 0;
    work_ = status_ = box_ = 0;
    pending_.clear();
    prio_q_.clear();
    norm_q_.clear();
    have_next_ = false;
    next_cb_ = Callback{};
    cur_addr_ = measure_addr_ = scan_addr_ = 0;
    box_retry_ = tick_ = measure_at_ = scan_at_ = beacon_at_ = slot_at_ = min_at_ = kNever;
    kids_ = {};
    sends_.clear();
    in_round_.clear();
    deferred_.clear();
    in_flight_ = false;
    slot_waiting_ = false;
    mp_ = false;
    seen_.clear();
    child_ = {};
    child_.beacon_loss_at = child_.mp_life_at = child_.hold_at = child_.ind_at = kNever;
    bss_ = 0;
    beacon_version_ = 0;
    round_no_ = 0;
    parent_rounds_ = 0;
    freq_ = 0x10;
    final_close_ = false;
    hold_candidate_ = false;
}

// Emulated time is wanted in the frame's sleep only while there is work for it: an event from the relay client, a
// request, a callback, a held round or a parent round whose replies are all in (P2-5 fix 2, F2-2: running the whole
// service budget early in the sleep left rounds that arrived later waiting for the next frame, two at a time).
bool Station::wants_service() const {
    if (!session_) return false;
    if (net_ && net_->pending_events() > 0) return true;
    if (!pending_.empty() || !mailbox_idle() || !child_.held.empty()) return true;
    if (role_ == Role::Parent && in_flight_) {
        for (int i = 1; i <= 7; ++i)
            if ((expected_ & (1u << i)) && kids_[i].used && !kids_[i].stalled && !kids_[i].have_reply &&
                !new_kid_given_up(i))
                return false;
        return true;
    }
    return false;
}

bool Station::parent_behind_wall(uint64_t emu_now, uint64_t wall_us) {
    if (!session_ || role_ != Role::Parent) return false;
    // while a round waits for the replies of its expected children, emulated time stands still; once they are in, the
    // line pulls it forward again (catch-up) [judge's wall-clock stamps, P2-5 fix 4 §2.2: send -> Reply poll 213 µs of
    // emulated time across 2 969 µs of wall time; F4-1]
    if (pace_hold_ && in_flight_)
        for (int i = 1; i <= 7; ++i)
            if ((expected_ & (1u << i)) && kids_[i].used && !kids_[i].stalled && !kids_[i].have_reply &&
                !new_kid_given_up(i))
                return false;
    // while rounds run, the reference catches up at full speed between its waits (Reply poll -> next send: 3 967 µs of
    // emulated time in about 1 004 µs of wall time, fix 4 §2.2), ahead of a wall-clock line; the line stays for a parent
    // without rounds (beacons only)
    // ... but only while the next send slot lies before the 1/8-frame cap of the sleep: in the match (slot 3 only) and
    // after a frame's last slot inside the sleep nothing needs the time, and a parent without rounds asks for none
    // [judge: the reference host spends about 6 % of its cycles in service windows; P2-5 fix 7, F7-3]
    if (pace_hold_) {
        if (!mp_ || !kid_bitmap() || slot_at_ == kNever) return false;
        const uint64_t cap = (emu_now / kFrame + 1) * kFrame - kFrame / 8;
        return slot_at_ <= cap;
    }
    const double frame_us = double(kFrame) * 1e6 / kHz;   // 16 715.3 µs
    const uint64_t frame = emu_now / kFrame;
    if (frame != pace_frame_) {
        // a new frame: its line starts one period after the previous frame's. The first call of a sleep comes after the
        // frame's own run, so it is never early: an earlier call moves the line back at once, a later one only drifts it
        // forward slowly (a late anchor would put slot 2's reply past the release, and slot 3 is reached only there;
        // P2-5 fix 4, F4-1). Far from the prediction (a pause): start a new line now.
        const double predicted = double(pace_wall0_) + double(frame - pace_frame_) * frame_us;
        const bool near = pace_frame_ && frame > pace_frame_ && frame - pace_frame_ <= 2 &&
                          double(wall_us) > predicted - frame_us / 2 && double(wall_us) < predicted + frame_us / 2;
        if (!near) pace_wall0_ = wall_us;
        else if (double(wall_us) < predicted) pace_wall0_ = wall_us;
        else pace_wall0_ = uint64_t(predicted + (double(wall_us) - predicted) / 16.0);
        pace_frame_ = frame;
    }
    const double into = double(wall_us > pace_wall0_ ? wall_us - pace_wall0_ : 0) / frame_us;
    const uint64_t target = frame * kFrame + uint64_t(std::min(into, 1.0) * double(kFrame));
    return emu_now < target;
}

bool Station::child_round_phase(uint64_t* age_us, uint32_t* arrivals) {
    if (role_ != Role::Child || !child_.mp || !net_ || child_.round_t_us == 0) return false;
    const uint64_t now = net_->now_us();
    *age_us = now > child_.round_t_us ? now - child_.round_t_us : 0;
    *arrivals = child_.arrivals;
    child_.arrivals = 0;
    return true;
}

std::string Station::stats_fields() const {
    char b[512];
    std::snprintf(b, sizeof b,
                  "\"requests\":%llu,\"callbacks\":%llu,\"mailbox_retries\":%llu,\"fifo_full\":%llu,"
                  "\"unknown_requests\":%llu,\"rounds_partial\":%llu,\"replies_stale\":%llu,\"timeouts\":%llu,"
                  "\"rounds_rx\":%llu",
                  (unsigned long long)n_req_, (unsigned long long)n_cb_, (unsigned long long)n_retry_,
                  (unsigned long long)n_fifo_full_, (unsigned long long)n_unknown_, (unsigned long long)n_partial_,
                  (unsigned long long)n_stale_reply_, (unsigned long long)n_timeouts_,
                  (unsigned long long)n_rounds_rx_);
    return b;
}

}  // namespace blt2_clean
