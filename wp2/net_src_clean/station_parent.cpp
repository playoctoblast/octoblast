// station_parent.cpp -- clean layer A, the parent half (design notes, not public).
// Clean room, P2-2.
#include "station.h"

#include "wm_net.h"

#include <algorithm>
#include <variant>

namespace blt2_clean {

namespace {
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) { return uint32_t(le16(p)) | (uint32_t(le16(p + 2)) << 16); }
void put16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); }
void put32(uint8_t* p, uint32_t v) { put16(p, uint16_t(v)); put16(p + 2, uint16_t(v >> 16)); }
}  // namespace

uint16_t Station::kid_bitmap() const {
    uint16_t m = 0;
    for (int aid = 1; aid <= 7; ++aid)
        if (kids_[aid].used && !kids_[aid].leaving) m = uint16_t(m | (1u << aid));
    return m;
}

uint16_t Station::used_bitmap() const {
    uint16_t m = 0;
    for (int aid = 1; aid <= 7; ++aid)
        if (kids_[aid].used) m = uint16_t(m | (1u << aid));
    return m;
}

// ── requests ─────────────────────────────────────────────────────────────────────────────────────────────────────
void Station::req_parent_param(uint32_t a) {
    const uint32_t p = bus_->r32(a + 4);
    for (size_t i = 0; i < pblock_.size(); ++i) pblock_[i] = bus_->r8(p + uint32_t(i));
    stbytes(0xE8, pblock_.data(), pblock_.size());
    cb4(0x07);
}

void Station::req_parent_start(uint32_t) {
    role_ = Role::Parent;
    ++bss_;
    psize_ = le16(&pblock_[0x34]);
    csize_ = le16(&pblock_[0x36]);
    kids_ = {};
    sends_.clear();
    in_round_.clear();
    deferred_.clear();
    in_flight_ = false;
    slot_waiting_ = false;
    mp_ = false;
    half_ = 1;
    freq_ = 0x10;
    pseq_.fill(0);
    game_info_.clear();
    first_beacon_ = true;
    record_changed_ = false;
    slot_at_ = min_at_ = kNever;
    const uint16_t P = psize_, C = csize_;
    st16(0xE6, 1);
    st16(0x188, 0);
    st16(0x182, 0);
    st16(0x86, 0);
    st16(0xC6, 1);
    st16(0x30, P);
    st16(0x34, P);
    st16(0x3C, uint16_t(P + 4));
    st16(0x38, uint16_t(P + 4));
    st16(0x36, C);
    st16(0x32, C);
    st16(0x3E, uint16_t(C + 2));
    st16(0x3A, uint16_t(C + 2));
    set_state(kParent);
    if (net_) {
        wmnet::ParentState ps;
        ps.bss_epoch = bss_;
        ps.state = wmnet::parent_state::STARTED;
        ps.entry_open = le16(&pblock_[0x0E]) != 0;
        ps.max_entry = uint8_t(std::min<uint16_t>(le16(&pblock_[0x10]), 7));
        ps.parent_max = uint16_t(std::min(P + 6, 512));
        ps.child_max = uint16_t(C + 2);
        ps.mac = mac_;
        net_->parent_state(ps);
    }
    if (notes_.station) notes_.station(true, 0, bss_);
    queue_cb(0x08, [this, P, C] {
        head(0x08);
        box16(8, 0);
        box16(0x2C, P);
        box16(0x2E, C);
    });
    st16(0xC2, 1);   // written after the callback: it shows at the next injection (design §12)
    beacon_period_ = period_cycles(le16(&pblock_[0x18]));
    if (!beacon_period_) beacon_period_ = period_cycles(0xC8);
    beacon_base_ = now_;
    beacon_n_ = 1;
    beacon_at_ = beacon_base_ + beacon_period_;
}

void Station::req_game_info(uint32_t a) {
    const uint32_t p = bus_->r32(a + 4);
    const uint16_t len = std::min<uint16_t>(bus_->r16(a + 8), 0x70);
    game_info_.resize(len);
    for (uint16_t i = 0; i < len; ++i) game_info_[i] = bus_->r8(p + i);
    const bool was_open = le16(&pblock_[0x0E]) != 0;
    put32(&pblock_[0x00], p);
    put16(&pblock_[0x04], bus_->r16(a + 8));
    put16(&pblock_[0x0E], 1);
    put16(&pblock_[0x12], 1);
    stbytes(0xE8, pblock_.data(), pblock_.size());
    record_changed_ = true;
    if (!was_open && net_ && role_ == Role::Parent) {
        wmnet::ParentState ps;
        ps.bss_epoch = bss_;
        ps.state = wmnet::parent_state::ENTRY;
        ps.entry_open = true;
        ps.max_entry = uint8_t(std::min<uint16_t>(le16(&pblock_[0x10]), 7));
        ps.parent_max = uint16_t(std::min(psize_ + 6, 512));
        ps.child_max = uint16_t(csize_ + 2);
        ps.mac = mac_;
        net_->parent_state(ps);
    }
    cb4(0x18);
}

void Station::req_entry(uint32_t a) {
    const uint16_t v = bus_->r16(a + 4);
    put16(&pblock_[0x0E], v);
    st16(0xE8 + 0x0E, v);
    record_changed_ = true;
    if (net_ && role_ == Role::Parent) {
        wmnet::ParentState ps;
        ps.bss_epoch = bss_;
        ps.state = wmnet::parent_state::ENTRY;
        ps.entry_open = v != 0;
        ps.max_entry = uint8_t(std::min<uint16_t>(le16(&pblock_[0x10]), 7));
        ps.parent_max = uint16_t(std::min(psize_ + 6, 512));
        ps.child_max = uint16_t(csize_ + 2);
        ps.mac = mac_;
        net_->parent_state(ps);
    }
    cb4(0x21);
}

// 0x0E for both roles (design §8.4, §9.4)
void Station::req_mp_start(uint32_t a) {
    rbuf_ = bus_->r32(a + 4);
    rsize_ = bus_->r32(a + 8);
    sbuf_ = bus_->r32(a + 0xC);
    ssize_ = bus_->r32(a + 0x10);
    const uint16_t v39a = uint16_t((bus_->r8(a + 0x14) >> 2) & 1);   // 1 in the lobby (+14 = 7), 0 in the match (3)
    const bool parent = role_ == Role::Parent;
    st16(0x58, parent ? 0x10 : 1);
    st16(0x5A, parent ? 0x10 : 1);
    st16(0x5C, parent ? 0x10 : 1);
    st16(0x98, 0);
    st16(0x9A, v39a);
    st16(0x84, 0);
    st16(0x5E, 0);
    st16(0x60, 1);
    st16(0x88, 0);
    st16(0x9E, 0);
    st16(0xA0, 0x3C);
    st16(0x66, 0);
    st32(0x74, rbuf_);
    st16(0x72, uint16_t(rsize_));
    st32(0x78, rbuf_ + rsize_);
    st16(0x70, 0);
    st32(0x7C, sbuf_);
    st16(0x80, uint16_t(ssize_));
    st32(0x62, 0);
    st32(0x68, 0);
    st16(0xBE, 0xFFFF);
    st16(0xC0, 1);
    // the parent's first round uses the first half [E: D references]; a child's first round after each 0x0E start the
    // second half [E: p25j4/impl/r_room2_o1 s1, 0x02283860 in the lobby, 0x02283940 in the match; P2-5 fix 3, F3-3]
    half_ = parent ? 1 : 0;
    if (parent) {
        set_state(kParentMp);
        mp_ = true;
        freq_ = 0x10;
    } else {
        set_state(kChildMp);
        child_.mp = true;
        child_.game_mp = true;
        child_.first_round = true;
        child_.rx_seq.fill(0xFFFF);
    }
    queue_cb(0x0E, [this] {
        head(0x0E);
        box16(4, 10);
    });
    st32(0x0C, 1);
    if (parent) {
        if (kid_bitmap() && !in_flight_) slot_at_ = next_slot_after(now_);
    } else if (net_) {
        net_->child_null_reply(false);
        net_->child_auto_reply(true);
    }
}

void Station::req_port_send(uint32_t a) {
    if (role_ == Role::Child) {
        ChildSend s{};
        s.addr = a;
        s.data = bus_->r32(a + 4);
        s.len = bus_->r16(a + 8);
        s.dest = bus_->r16(a + 0xC);
        s.port = bus_->r16(a + 0x10);
        s.cb = bus_->r32(a + 0x18);
        s.arg = bus_->r32(a + 0x1C);
        if (!child_.associated || !net_) {   // pushed once associated, MP or not [E: m2_07_r_killh_lobby s1 f1759]
            const uint16_t P = psize_, C = csize_;
            queue_cb(0x81, [this, s, P, C] {
                head(0x81, 0);
                box16(8, 0x14);
                box16(0xA, s.port);
                box16(0xC, 1);
                box16(0xE, 0);
                box16(0x10, 0);
                box32(0x14, s.data);
                box16(0x18, s.len);
                box16(0x1A, 0xFFFF);
                box32(0x1C, s.cb);
                box32(0x20, s.arg);
                box16(0x24, C);
                box16(0x26, P);
            });
            return;
        }
        FrameItem it;
        it.port = uint8_t(s.port & 0xF);
        it.data.resize(s.len);
        for (uint16_t i = 0; i < s.len; ++i) it.data[i] = bus_->r8(s.data + i);
        for (uint16_t i = 0; i < s.len && sbuf_; ++i) bus_->w8(sbuf_ + i, it.data[i]);   // the send buffer (design §9.5)
        if (it.port & 8) it.seq = uint16_t(++child_.seq[it.port] & 0x7FFF);
        std::vector<uint8_t> frame;
        frame_put(frame, it);
        wmnet::Packet pk;
        pk.dest = 1;
        pk.port = 0;
        pk.prio = 0;
        pk.data = std::move(frame);
        std::vector<wmnet::Packet> pkts;
        pkts.push_back(std::move(pk));
        s.seq = net_->push_reply(child_.assoc_epoch, std::move(pkts));
        child_.sends.push_back(s);
        return;
    }
    SendReq s;
    s.addr = a;
    s.data = bus_->r32(a + 4);
    s.len = bus_->r16(a + 8);
    s.dest = bus_->r16(a + 0xC);
    s.port = bus_->r16(a + 0x10);
    s.prio = bus_->r16(a + 0x14);
    s.cb = bus_->r32(a + 0x18);
    s.arg = bus_->r32(a + 0x1C);
    if (role_ != Role::Parent || !kid_bitmap()) {
        // no child to send to: completed at once (design §9.3)
        const uint16_t P = psize_, C = csize_;
        queue_cb(0x81, [this, s, P, C] {
            head(0x81, 0);
            box16(8, 0x14);
            box16(0xA, s.port);
            box16(0xC, s.dest);
            box16(0xE, 0);
            box16(0x10, 0);
            box32(0x14, s.data);
            box16(0x18, s.len);
            box16(0x1A, s.seq1a);
            box32(0x1C, s.cb);
            box32(0x20, s.arg);
            box16(0x24, P);
            box16(0x26, C);
        });
        return;
    }
    sends_.push_back(s);
    parent_round_status();
}

// ── beacons (design §7.4) ────────────────────────────────────────────────────────────────────────────────────────
std::vector<uint8_t> Station::beacon_pparam() const {
    std::vector<uint8_t> v(pblock_.begin(), pblock_.end());
    v.insert(v.end(), mac_.begin(), mac_.end());
    v.push_back(0);
    v.push_back(0);
    return v;
}

std::vector<uint8_t> Station::beacon_ginfo() const {
    std::vector<uint8_t> v(16, 0);
    put16(&v[0], 1);
    put16(&v[2], 1);
    put32(&v[4], le32(&pblock_[0x08]));
    put16(&v[8], le16(&pblock_[0x0C]));
    v[10] = uint8_t(game_info_.size());
    v[11] = uint8_t((le16(&pblock_[0x0E]) ? 1 : 0) | (le16(&pblock_[0x12]) ? 2 : 0));
    put16(&v[12], psize_);
    put16(&v[14], csize_);
    v.insert(v.end(), game_info_.begin(), game_info_.end());
    return v;
}

void Station::parent_beacon() {
    ++beacon_n_;
    beacon_at_ = beacon_base_ + beacon_n_ * beacon_period_;
    const bool publish = first_beacon_ || record_changed_;
    if (publish && net_) {
        wmnet::Beacon b;
        b.bss_epoch = bss_;
        b.version = ++beacon_version_;
        b.flags = uint8_t(1 | (le16(&pblock_[0x0E]) ? 2 : 0));
        b.pparam = beacon_pparam();
        b.ginfo = beacon_ginfo();
        net_->publish_beacon(b);
    }
    first_beacon_ = false;
    record_changed_ = false;
    queue_cb(0x08, [this] {
        head(0x08);
        box16(8, 2);
    });
}

// ── association (design §7.5) ────────────────────────────────────────────────────────────────────────────────────
void Station::parent_on_assoc_req(const wmnet::AssocReq& r) {
    if (!net_) return;
    const int max_entry = std::min<uint16_t>(le16(&pblock_[0x10]), 7);
    int count = 0, aid = 0;
    for (int i = 1; i <= 7; ++i) {
        if (kids_[i].used) ++count;
        else if (!aid) aid = i;
    }
    wmnet::AssocResp resp;
    resp.bss_epoch = r.bss_epoch;
    resp.assoc_epoch = r.assoc_epoch;
    resp.req_id = r.req_id;
    resp.child_slot = r.child_slot;
    resp.parent_max = uint16_t(std::min(psize_ + 6, 512));
    resp.child_max = uint16_t(csize_ + 2);
    if (le16(&pblock_[0x0E]) == 0 || r.bss_epoch != bss_) {
        resp.result = wmnet::assoc_result::NO_ENTRY;
        net_->assoc_respond(resp);
        return;
    }
    if (count >= max_entry || !aid) {
        resp.result = wmnet::assoc_result::OVER_MAX;
        net_->assoc_respond(resp);
        return;
    }
    Kid& k = kids_[aid];
    k = Kid{};
    k.used = true;
    k.mac = r.mac;
    k.assoc_epoch = r.assoc_epoch;
    k.slot = r.child_slot;
    k.last_traffic = now_;
    resp.result = wmnet::assoc_result::OK;
    resp.aid = uint8_t(aid);
    const bool lobby = le16(&pblock_[0x16]) != 0;
    const uint16_t v12 = lobby ? uint16_t(aid - 1) : 3;          // [E: m2_02_d_party8s_d1, both parents]
    const uint16_t v20 = lobby ? 0 : 2;
    const uint16_t P = psize_, C = csize_;
    const auto mac = r.mac;
    queue_cb(0x80, [this] {
        head(0x80);
        box16(4, 19);
    });
    const uint16_t bm = kid_bitmap();
    uint16_t ready = 0;
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].used && kids_[i].ready) ready = uint16_t(ready | (1u << i));
    queue_cb(0x08, [this, resp, aid, v12, v20, P, C, mac, bm, ready] {
        net_->assoc_respond(resp);
        st16(0x182, bm);
        st16(0x86, ready);
        stbytes(uint32_t(0x128 + 6 * (aid - 1)), mac.data(), 6);
        head(0x08);
        box16(8, 7);
        boxbytes(0xA, mac.data(), 6);
        box16(0x10, uint16_t(aid));
        box16(0x12, v12);
        boxzero(0x14, 0x18);
        box16(0x20, v20);
        box16(0x2C, P);
        box16(0x2E, C);
    });
    if (mp_ && !in_flight_ && slot_at_ == kNever) slot_at_ = next_slot_after(now_);
}

void Station::parent_departure(uint8_t aid, uint16_t reason, bool call_disassoc) {
    Kid& k = kids_[aid];
    if (!k.used || k.leaving) return;
    if (call_disassoc && net_) {
        wmnet::Disassoc d;
        d.bss_epoch = bss_;
        d.assoc_epoch = k.assoc_epoch;
        d.aid = aid;
        d.origin = wmnet::disassoc_origin::PARENT;
        d.reason = 3;
        d.child_slot = k.slot;
        net_->disassoc(d);
    }
    const auto mac = k.mac;
    k.leaving = true;
    expected_ = uint16_t(expected_ & ~(1u << aid));
    const uint16_t P = psize_, C = csize_;
    // the child is freed when its 0x08 / 9 goes in: each callback shows the bitmaps without it and without the ones
    // before it [E: m2_02_d_party8s_d1 f1806, +0x386 / +0x482 fc, f8, f0, ...]
    queue_cb(0x08, [this, aid, reason, mac, P, C] {
        kids_[aid] = Kid{};
        st16(0x182, used_bitmap());
        uint16_t ready = 0;
        for (int i = 1; i <= 7; ++i)
            if (kids_[i].used && kids_[i].ready) ready = uint16_t(ready | (1u << i));
        st16(0x86, ready);
        static const uint8_t z[6] = {};
        stbytes(uint32_t(0x128 + 6 * (aid - 1)), z, 6);
        head(0x08);
        box16(8, 9);
        boxbytes(0xA, mac.data(), 6);
        box16(0x10, aid);
        box16(0x12, reason);
        box16(0x2C, P);
        box16(0x2E, C);
    });
    if (!kid_bitmap()) slot_at_ = kNever;
}

void Station::parent_on_disassoc(const wmnet::Disassoc& d) {
    if (d.aid < 1 || d.aid > 7) return;
    Kid& k = kids_[d.aid];
    if (!k.used || k.leaving || (d.assoc_epoch && d.assoc_epoch != k.assoc_epoch)) return;
    const uint16_t reason = d.origin == wmnet::disassoc_origin::RELAY_TIMEOUT ? 0x8001 : d.reason;
    if (in_flight_) {
        for (const auto& x : deferred_)
            if (x.aid == d.aid) return;
        deferred_.push_back(Departure{d.aid, reason});
        expected_ = uint16_t(expected_ & ~(1u << d.aid));
        parent_try_complete();
    } else {
        parent_departure(d.aid, reason, false);
    }
}

void Station::parent_on_member(const wmnet::MemberEvent& m) {
    if (m.aid < 1 || m.aid > 7 || !kids_[m.aid].used) return;
    if (m.event == wmnet::member_event::STALLED) {
        kids_[m.aid].stalled = true;
        expected_ = uint16_t(expected_ & ~(1u << m.aid));
        parent_try_complete();
    } else if (m.event == wmnet::member_event::RESUMED) {
        kids_[m.aid].stalled = false;
    }
}


// ── rounds (design §9.1-§9.3) ────────────────────────────────────────────────────────────────────────────────────
bool Station::slot_allowed(int k) const {
    if (freq_ == 0 || freq_ >= 4) return true;
    if (freq_ == 1) return k == 3;
    if (freq_ == 2) return k == 1 || k == 3;
    return k != 2;
}

uint64_t Station::next_slot_after(uint64_t t) const {
    for (uint64_t f = t / kFrame;; ++f)
        for (int k = 0; k < 4; ++k) {
            const uint64_t s = f * kFrame + slot_offset(k);
            if (s > t && slot_allowed(k)) return s;
        }
}

void Station::parent_slot() {
    slot_at_ = kNever;
    const uint16_t dest_all = kid_bitmap();
    if (!mp_ || in_flight_ || !dest_all || !net_) return;
    if (!pending_.empty()) {
        // a slot waits for the requests already written (a port send among them goes into this round); the round
        // goes out right after them, in the same activation [E: m2_02_d_party8s_d1 / d_party3 f1725]
        slot_waiting_ = true;
        return;
    }
    slot_waiting_ = false;
    uint16_t ready = 0;
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].used && kids_[i].ready) ready = uint16_t(ready | (1u << i));
    std::vector<uint8_t> frame;
    in_round_.clear();
    size_t sum = 0;
    uint16_t first_hdr = 0, first_len = 0;
    while (!sends_.empty()) {
        SendReq s = sends_.front();
        if (!in_round_.empty() && sum + s.len > psize_) break;
        sends_.pop_front();
        FrameItem it;
        it.port = uint8_t(s.port & 0xF);
        it.data.resize(s.len);
        for (uint16_t i = 0; i < s.len; ++i) it.data[i] = bus_->r8(s.data + i);
        if (it.port & 8) {
            if (!s.seq) s.seq = uint16_t(++pseq_[it.port] & 0x7FFF);   // a repeat keeps its number
            it.seq = s.seq;
            s.seq1a = uint16_t(it.seq * 2);   // [E: m2_02_d_party8s_d1 setup: 4, 6 for the sends with numbers 2, 3]
        }
        it.has_dest = true;
        it.dest = uint16_t(s.dest & dest_all & ready);
        s.fail = uint16_t(s.dest & dest_all & ~ready);
        s.ok = it.dest;
        if (in_round_.empty()) {
            first_hdr = frame_header(it);
            first_len = uint16_t(((it.data.size() + 1) & ~size_t(1)) + ((it.port & 8) ? 2 : 0) + 2);
        }
        frame_put(frame, it);
        sum += s.len;
        in_round_.push_back(s);
    }
    if (frame.empty()) frame = {0, 0};
    half_ ^= 1;
    st16(0x70, uint16_t(half_));
    st16(0x68, dest_all);
    st16(0x6A, first_hdr);
    st16(0x6C, uint16_t(csize_ + 4));
    st16(0x6E, first_len);
    (void)ready;
    wmnet::WmRound r;
    r.bss_epoch = bss_;
    r.assoc_epoch = 0;
    r.round = ++round_no_;
    r.flags = 0;
    wmnet::Packet pk;
    pk.dest = dest_all;
    pk.port = 0;
    pk.prio = 0;
    pk.data = std::move(frame);
    r.pkts.push_back(std::move(pk));
    for (int i = 1; i <= 7; ++i) {
        kids_[i].have_reply = false;
        kids_[i].payload.clear();
        kids_[i].reply_has_item = false;
    }
    round_dest_ = dest_all;
    round_ready_ = ready;
    // a round waits only for children that have answered before: a child just associated may not run MP yet, and a
    // round it never answers must not hold the parent [E: m2_03_r_room2_run1 s0 rounds 1220-1221, sent to a new child
    // and completed without its reply]
    // every associated child is waited for, a new one too (its first reply comes back over the relay); a child that
    // has never answered is given up after 2 x the relay's smoothed RTT + 20 ms of wall time (it may not run MP yet)
    // [E: p25j9/impl/r_delay75_o1 host: round 1 waited 10 frames for the new child's reply, the match's round 42 was
    // given up after 15; P2-5 fix 7, F7-1]
    expected_ = dest_all;
    sent_us_ = net_ ? net_->now_us() : 0;
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].stalled) expected_ = uint16_t(expected_ & ~(1u << i));
    in_flight_ = true;
    sent_at_ = now_;
    min_at_ = now_ + kRoundTime;
    net_->send_round(r);
}

// Right after a round's 0x0E / 11 the half index (status +0x70) already shows the next round's half, whether or not a
// port send waits [E: m2_02_d_party8s_d1 f1885: a beacon between two match rounds shows the next half; P2-5 fix 1,
// F1-2]. Port sends are handled 2 144 cycles after their word like every request, so their done mark is written in an
// activation of its own (P2-5 fix 1, F1-1).
void Station::parent_prepare_next() {
    if (mp_) st16(0x70, uint16_t(half_ ^ 1));
}

// The next round's half and frame words, set when a port send is taken while no round is in flight.
void Station::parent_round_status() {
    if (!mp_ || !used_bitmap() || in_flight_ || sends_.empty()) return;
    st16(0x70, uint16_t(half_ ^ 1));
    st16(0x68, used_bitmap());
    uint16_t hdr = 0, len = 0;
    if (!sends_.empty()) {
        const SendReq& s = sends_.front();
        FrameItem it;
        it.port = uint8_t(s.port & 0xF);
        it.data.resize(s.len);
        it.has_dest = true;
        hdr = frame_header(it);
        len = uint16_t(((s.len + 1) & ~1) + ((it.port & 8) ? 2 : 0) + 2);
    }
    st16(0x6A, hdr);
    st16(0x6C, uint16_t(csize_ + 4));
    st16(0x6E, len);
}

void Station::parent_on_reply(const wmnet::WmReply& r) {
    if (r.aid < 1 || r.aid > 7) return;
    Kid& k = kids_[r.aid];
    if (!k.used || r.assoc_epoch != k.assoc_epoch) return;
    k.last_traffic = now_;
    k.ready = true;
    if (!in_flight_ || r.round != round_no_ || !(round_dest_ & (1u << r.aid))) {
        ++n_stale_reply_;
        return;
    }
    k.have_reply = true;
    k.payload.clear();
    k.reply_has_item = false;
    if (!r.pkts.empty()) {
        std::vector<FrameItem> items;
        // a reply larger than the child size of the game's parameter block (+0x36) would run into the next child's
        // entry and past the receive half: dropped (a modified child; 3.7 K-ARAC, fuzz_wm_layer_a)
        if (frame_parse(r.pkts[0].data, &items) && !items.empty() && items[0].data.size() <= csize_) {
            k.reply_has_item = true;
            k.port = items[0].port;
            k.payload = items[0].data;
            k.rx_seq = items[0].seq;
        }
    }
    parent_try_complete();
}

// A child that has never answered is given up only after the round trip to it: 2 x (the host's round trip to the relay
// + the relay's round trip to that child, from the relay's STATS) + 20 ms; 250 ms while the child's is not known yet
// (P2-5 fix 8, F8-1: the host's own round trip alone is about 0.1 ms, the child's reply needs about 150 ms more at a
// 75 ms delay; the reference holds the setup's first send until the child's first reply comes back).
bool Station::new_kid_given_up(int aid) const {
    if (kids_[aid].ready || !net_) return false;
    const uint8_t slot = kids_[aid].slot;
    const uint32_t child_rtt = slot < member_rtt_us_.size() ? member_rtt_us_[slot] : 0;
    const uint64_t limit = child_rtt ? 2 * (net_->srtt_us() + child_rtt) + 20000 : 250000;
    return net_->now_us() > sent_us_ + limit;
}

void Station::parent_try_complete() {
    if (!in_flight_ || now_ < sent_at_ + kRoundTime) return;
    for (int i = 1; i <= 7; ++i)
        if ((expected_ & (1u << i)) && kids_[i].used && !kids_[i].stalled && !kids_[i].have_reply &&
            !new_kid_given_up(i))
            return;
    parent_complete();
}

void Station::parent_complete() {
    in_flight_ = false;
    min_at_ = kNever;
    const uint32_t base = rbuf_ + uint32_t(half_) * rsize_;
    const uint16_t stride = uint16_t(csize_ + 14);
    const uint16_t P = psize_, C = csize_;
    // the lifetime of each child is checked at a round's end (design §11.1; review §2.3)
    std::vector<uint8_t> timed_out;
    const uint64_t life = ms_cycles(100.0 * lifetime_units_);
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].used && !kids_[i].leaving && !kids_[i].have_reply && now_ >= kids_[i].last_traffic + life) {
            timed_out.push_back(uint8_t(i));
            if (net_) {
                wmnet::Disassoc d;
                d.bss_epoch = bss_;
                d.assoc_epoch = kids_[i].assoc_epoch;
                d.aid = uint8_t(i);
                d.origin = wmnet::disassoc_origin::PARENT;
                d.reason = 3;
                d.child_slot = kids_[i].slot;
                net_->disassoc(d);
            }
        }
    uint16_t replied = 0;
    int count = 0;
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].used && kids_[i].have_reply) {
            replied = uint16_t(replied | (1u << i));
            if (kids_[i].reply_has_item) ++count;
        }
    if (count) {
        bus_->w16(base + 4, uint16_t(count));
        bus_->w16(base + 6, stride);
    }
    struct Rx { uint8_t aid, port; uint16_t len; uint32_t entry; uint16_t seq; };
    std::vector<Rx> rx;
    uint16_t ready = 0;
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].used && kids_[i].ready) ready = uint16_t(ready | (1u << i));
    for (int i = 1; i <= 7; ++i) {
        if (!(replied & (1u << i))) continue;
        Kid& k = kids_[i];
        if (k.reply_has_item) {
            const uint32_t e = base + 0x0A + uint32_t(i - 1) * stride;
            bus_->w16(e, uint16_t(k.payload.size()));
            bus_->w16(e + 4, uint16_t(i));
            for (size_t j = 0; j < k.payload.size(); ++j) bus_->w8(e + 0x0A + uint32_t(j), k.payload[j]);
            rx.push_back(Rx{uint8_t(i), k.port, uint16_t(k.payload.size()), e, (k.port & 8) ? k.rx_seq : uint16_t(0xFFFF)});
        }
        st16(0x86, ready);
    }
    for (const Rx& x : rx)
        queue_cb(0x82, [this, x, base, P, C] {
            head(0x82);
            box16(4, 21);
            box16(6, x.port);
            box32(8, base);
            box32(0xC, x.entry + 0x0A);
            box16(0x10, x.len);
            box16(0x12, x.aid);
            box16(0x1A, x.seq);
            box16(0x20, 0);
            box8(0x43, 0);
            box16(0x40, P);
            box16(0x42, C);
        });
    const uint16_t delivered = uint16_t(round_ready_ & replied);
    // a send on a sequential port (8..15) that has not reached every child it names goes out again, with its number, in
    // the next rounds (the child drops repeats by number) until it does; only then its 0x81 [P2-5 fix 9, F9-1: the
    // battle setup's first block reaches a child that starts its MP after the block first went out; the references
    // complete it with result 0, 320-470 ms after the host's 0x80]
    std::vector<SendReq> again;
    for (SendReq s : in_round_) {
        s.ok = uint16_t(s.dest & round_dest_ & delivered);
        s.fail = uint16_t(s.dest & round_dest_ & ~delivered);
        if ((s.port & 8) && s.fail && s.tries < 600) {
            ++s.tries;
            again.push_back(s);
            continue;
        }
        const uint16_t result = s.fail ? 15 : 0;
        queue_cb(0x81, [this, s, result, P, C] {
            head(0x81, result);
            box16(8, 0x14);
            box16(0xA, s.port);
            box16(0xC, s.dest);
            box16(0xE, s.fail);
            box16(0x10, s.ok);
            box32(0x14, s.data);
            box16(0x18, s.len);
            box16(0x1A, s.seq1a);
            box32(0x1C, s.cb);
            box32(0x20, s.arg);
            box16(0x24, P);
            box16(0x26, C);
        });
    }
    in_round_.clear();
    for (auto it = again.rbegin(); it != again.rend(); ++it) sends_.push_front(*it);
    for (uint8_t aid : timed_out) {   // review §2.3: after the round's 0x82 / 0x81, before its 0x0E / 11
        ++n_timeouts_;
        parent_departure(aid, 0x8001, false);
    }
    if (replied != (expected_ & round_dest_)) ++n_partial_;
    queue_cb(0x0E, [this, base] {   // +06 is not written: it keeps the last 0x82's or 0x23's value
        head(0x0E);
        box16(4, 11);
        box32(8, base);
    }, [this] { parent_prepare_next(); });
    std::vector<Departure> later;
    later.swap(deferred_);
    for (const Departure& d : later) parent_departure(d.aid, d.reason, false);
    ++parent_rounds_;
    for (int i = 1; i <= 7; ++i) {
        kids_[i].have_reply = false;
        kids_[i].payload.clear();
        kids_[i].reply_has_item = false;
    }
    if (mp_ && kid_bitmap()) slot_at_ = next_slot_after(now_);
}

// 0x01 on a running parent (design §7.6)
void Station::parent_stop(bool) {
    if (net_) {
        wmnet::ParentState ps;
        ps.bss_epoch = bss_;
        ps.state = wmnet::parent_state::RESET;
        ps.entry_open = false;
        ps.max_entry = uint8_t(std::min<uint16_t>(le16(&pblock_[0x10]), 7));
        ps.parent_max = 6;
        ps.child_max = 2;
        ps.mac = mac_;
        net_->parent_state(ps);
        net_->withdraw_beacon();
    }
    ++beacon_version_;   // a withdrawn record uses up a version (interface spec §4.2: 30 was skipped at the reset)
    const uint16_t P = psize_, C = csize_;
    while (!sends_.empty()) {
        const SendReq s = sends_.front();
        sends_.pop_front();
        queue_cb(0x81, [this, s, P, C] {
            head(0x81, 0);
            box16(8, 0x14);
            box16(0xA, s.port);
            box16(0xC, s.dest);
            box16(0xE, 0);
            box16(0x10, 0);
            box32(0x14, s.data);
            box16(0x18, s.len);
            box16(0x1A, s.seq1a);
            box32(0x1C, s.cb);
            box32(0x20, s.arg);
            box16(0x24, P);
            box16(0x26, C);
        });
    }
    beacon_at_ = slot_at_ = min_at_ = kNever;
    in_flight_ = false;
    slot_waiting_ = false;
    in_round_.clear();
    deferred_.clear();
    // children still associated get the departure indication of interface spec §5.1 (+08 = 26, +12 = 0xF001: the
    // parent's own reset), one each, with the status word at 7, before the 0x01 callback [E: p25j7/impl/r_cancel_o1
    // host; p25j5/impl/r_room2_o3 host f13185; P2-5 fix 5, F5-1]
    struct Gone { uint8_t aid; std::array<uint8_t, 6> mac; };
    std::vector<Gone> gone;
    uint16_t bm = 0, ready = 0;
    for (int i = 1; i <= 7; ++i)
        if (kids_[i].used && !kids_[i].leaving) {
            gone.push_back(Gone{uint8_t(i), kids_[i].mac});
            bm = uint16_t(bm | (1u << i));
            if (kids_[i].ready) ready = uint16_t(ready | (1u << i));
        }
    kids_ = {};
    mp_ = false;
    st32(0x0C, 0);
    set_state(kParent);
    if (!gone.empty()) {
        for (const Gone& g : gone) {
            bm = uint16_t(bm & ~(1u << g.aid));
            ready = uint16_t(ready & ~(1u << g.aid));
            const uint16_t b = bm, rd = ready;
            queue_cb(0x08, [this, g, b, rd, P, C] {
                st16(0x182, b);
                st16(0x86, rd);
                static const uint8_t z6[6] = {};
                stbytes(uint32_t(0x128 + 6 * (g.aid - 1)), z6, 6);
                head(0x08);
                box16(4, 11);
                box16(6, 1);
                box16(8, 26);
                boxbytes(0xA, g.mac.data(), 6);
                box16(0x10, g.aid);
                box16(0x12, 0xF001);
                box16(0x2C, P);
                box16(0x2E, C);
            }, nullptr, 0, true);
        }
        reset_tail_pending_ = true;
        return;
    }
    parent_reset_tail();
}

void Station::parent_reset_tail() {
    st16(0x182, 0);
    st16(0x86, 0);
    st32(0x14, 0);
    st32(0x10, 0);
    st32(0x1C, 0);
    st16(0xC2, 0);
    put16(&pblock_[0x0E], 0);
    st16(0xE8 + 0x0E, 0);
    static const uint8_t z[20] = {};
    stbytes(0x128, z, sizeof z);
    set_state(kBusy);
    set_state(kIdle);
    st32(0x38, 0);
    st32(0x30, 0);
    st32(0x3C, 0);
    st32(0x34, 0);
    psize_ = csize_ = 0;
}

}  // namespace blt2_clean
