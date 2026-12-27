// station_child.cpp -- clean layer A, the child half (design notes, not public). Clean room,
// P2-2.
#include "station.h"

#include "wm_net.h"

#include <algorithm>
#include <variant>

namespace blt2_clean {

namespace {
uint16_t le16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint16_t pp16(const std::vector<uint8_t>& v, size_t off) { return off + 2 <= v.size() ? le16(&v[off]) : 0; }
}  // namespace

Station::Seen* Station::find_seen(const std::array<uint8_t, 6>& mac) {
    for (auto& s : seen_)
        if (s.mac == mac) return &s;
    return nullptr;
}

// ── beacon cache (design §8.1) ───────────────────────────────────────────────────────────────────────────────────
void Station::child_on_beacon(const wmnet::Beacon& b) {
    if (b.pparam.size() < 0x3E) return;
    std::array<uint8_t, 6> mac{};
    std::copy(b.pparam.begin() + 0x38, b.pparam.begin() + 0x3E, mac.begin());
    Seen* s = find_seen(mac);
    if (!s) {
        seen_.push_back(Seen{});
        s = &seen_.back();
        s->mac = mac;
    }
    s->bss = b.bss_epoch;
    s->flags = b.flags;
    s->pparam = b.pparam;
    s->ginfo = b.ginfo;
    s->fresh = true;
    // a scan in progress on its channel ends at once with a parent whose entry is open [E: m2_03_r_room2_run1 s1:
    // every long scan answered "found" at the poll of the beacon]
    if (scan_at_ != kNever && pp16(b.pparam, 0x32) == scan_ch_ && (b.flags & 3) == 3) {
        const bool any = std::all_of(scan_filter_.begin(), scan_filter_.end(), [](uint8_t v) { return v == 0xFF; });
        if (any || mac == scan_filter_) {
            scan_at_ = kNever;
            child_scan_end();
        }
    }
    if (child_.associated && mac == child_.parent) {
        const uint64_t period = remote_period_cycles(pp16(b.pparam, 0x18));
        child_.period = period;
        child_.last_beacon = now_;
        child_.beacon_loss_at = now_ + 17 * period;
        child_.beacon_lost_sent = false;
        child_.rec = b.ginfo;
        // a lobby parent's beacons reach the game as they come; a match parent's on the station's own timer
        // (child_beacon_ind) [E: m2_03_r_room2_run1 s1: 0x80 / 16 at each beacon poll in the lobby, every period
        // from the connect in the match]
        const bool fresh = !child_.have_ver || b.version != child_.last_ver;   // the relay repeats a record
        child_.have_ver = true;
        child_.last_ver = b.version;
        if (child_.lobby_parent && fresh) child_beacon_ind(b.ginfo);
    }
}

void Station::child_beacon_ind(const std::vector<uint8_t>& rec) {
    const uint16_t tgid = pp16(rec, 8);
    queue_cb(0x80, [this, rec, tgid] {
        head(0x80);
        box16(4, 16);
        box16(6, tgid);
        box16(8, 0x000A);
        box16(0xA, uint16_t(rec.size()));
        boxbytes(0xC, rec.data(), rec.size());
    });
}

// ── scan (design §8.2) ───────────────────────────────────────────────────────────────────────────────────────────
void Station::req_scan(uint32_t a) {
    if (role_ == Role::None) role_ = Role::Child;
    scan_ch_ = bus_->r16(a + 2);
    scan_buf_ = bus_->r32(a + 4);
    const uint16_t ms = bus_->r16(a + 8);
    for (int i = 0; i < 6; ++i) scan_filter_[i] = bus_->r8(a + 0xA + uint32_t(i));
    st32(0x184, scan_buf_);
    st16(0x190, scan_ch_);
    st16(0xE6, 2);
    if (state_ != kScanning) {   // a scan that continues a sweep writes the state 5 only [E: m2_03_r_room2_run2 s1]
        set_state(kBusy);
        st16(0xC6, 1);
    }
    set_state(kScanning);
    scanned_once_ = true;
    scan_at_ = now_ + ms_cycles(ms ? ms : 10);
}

void Station::child_scan_end() {
    const bool any = std::all_of(scan_filter_.begin(), scan_filter_.end(), [](uint8_t v) { return v == 0xFF; });
    Seen* hit = nullptr;
    for (auto& s : seen_) {
        if (!s.fresh || pp16(s.pparam, 0x32) != scan_ch_) continue;
        if (!any && s.mac != scan_filter_) continue;
        if (!(s.flags & 1)) continue;   // an active parent; its entry may still be closed [E: m2_03_r_room2_run1 s1 f1624]
        hit = &s;
        break;
    }
    const uint16_t ch = scan_ch_;
    if (!hit) {
        queue_cb(0x0A, [this, ch] {
            head(0x0A);
            box16(8, 4);
            box16(0x10, ch);
            box16(0x12, 0);
        }, nullptr, scan_addr_);
        scan_addr_ = 0;
        return;
    }
    hit->fresh = false;
    std::vector<uint8_t> rec = hit->ginfo;
    if (rec.size() > 0x80) rec.resize(0x80);   // 16 bytes + at most 0x70 of game info
    const auto mac = hit->mac;
    const uint16_t period = pp16(hit->pparam, 0x18);
    // the descriptor in the scan buffer (interface spec §5.4)
    // the descriptor area ends at scan buffer +0xC0: clear +0x40..+0xBF and write nothing past it (P2-5 fix 2, F2-1;
    // the judge's erratum to interface spec §5.4). The bytes after +0xC0 are the game's own memory.
    for (uint32_t i = 0; i < 0x80; ++i) bus_->w8(scan_buf_ + 0x40 + i, 0);
    std::vector<uint8_t> d(0x40, 0);
    auto put = [&](size_t o, uint16_t v) { d[o] = uint8_t(v); d[o + 1] = uint8_t(v >> 8); };
    put(0x00, uint16_t((0x40 + rec.size()) / 2));
    put(0x02, 0x0080);
    std::copy(mac.begin(), mac.end(), d.begin() + 4);
    put(0x2C, 0x21);
    put(0x2E, 3);
    put(0x30, 3);
    put(0x32, period);
    put(0x34, 2);
    put(0x36, ch);
    put(0x3C, uint16_t(rec.size()));
    d.insert(d.end(), rec.begin(), rec.end());
    for (size_t i = 0; i < d.size(); ++i) bus_->w8(scan_buf_ + uint32_t(i), d[i]);
    queue_cb(0x0A, [this, ch, rec, mac] {
        head(0x0A);
        box16(8, 5);
        boxbytes(0xA, mac.data(), 6);
        box16(0x10, ch);
        box16(0x12, 3);
        box16(0x14, 0);
        boxzero(0x16, 0x20);
        box16(0x36, uint16_t(rec.size()));
        boxbytes(0x38, rec.data(), rec.size());
    }, nullptr, scan_addr_);
    scan_addr_ = 0;
}

void Station::req_scan_stop(uint32_t) {
    set_state(kIdle);
    cb4(0x0B);
}

// ── connect (design §8.3) ────────────────────────────────────────────────────────────────────────────────────────
void Station::req_connect(uint32_t a) {
    if (role_ == Role::None) role_ = Role::Child;
    const uint32_t desc = bus_->r32(a + 4);
    std::array<uint8_t, 6> pm{};
    for (int i = 0; i < 6; ++i) pm[i] = bus_->r8(desc + 4 + uint32_t(i));
    child_.parent = pm;
    child_.connecting = true;
    Seen* s = find_seen(pm);
    child_.bss = s ? s->bss : 0;
    child_.tgid = s ? pp16(s->ginfo, 8) : 0;
    // the immediate callback goes in with the state still 2; the connect's 3 is written right after it, so it stands at
    // no injection [E: p25j4/impl/r_room2_o1 s1 f1759; interface spec §6; P2-5 fix 3, F3-2]
    queue_cb(0x0C, [this] {
        head(0x0C);
        box16(8, 6);
    }, [this] {
        if (!child_.connecting || child_.associated) return;
        st16(0xE6, 2);
        set_state(kBusy);
        st16(0xC6, 1);
    });
    if (net_) {
        static uint16_t req_id = 0;
        wmnet::AssocReq r;
        r.bss_epoch = child_.bss;
        r.assoc_epoch = 0;
        r.req_id = ++req_id;
        r.child_slot = wmnet::NO_SLOT;
        r.mac = mac_;
        net_->assoc_request(r);
    }
}

void Station::child_on_assoc_resp(const wmnet::AssocResp& r) {
    if (!child_.connecting) return;
    child_.connecting = false;
    const auto pm = child_.parent;
    if (r.result != wmnet::assoc_result::OK) {
        set_state(kIdle);
        queue_cb(0x0C, [this, pm] {
            head(0x0C);
            box16(8, 9);
            box16(0xA, 0);
            box16(0xC, 3);
            boxbytes(0x10, pm.data(), 6);
            box16(0x16, 0);
            box16(0x18, 0);
        });
        return;
    }
    Seen* s = find_seen(pm);
    const uint16_t P = s ? pp16(s->ginfo, 12) : uint16_t(r.parent_max - 6);
    const uint16_t C = s ? pp16(s->ginfo, 14) : uint16_t(r.child_max - 2);
    psize_ = P;
    csize_ = C;
    child_.associated = true;
    child_.aid = r.aid;
    child_.bss = r.bss_epoch;
    child_.assoc_epoch = r.assoc_epoch;
    child_.period = s ? remote_period_cycles(pp16(s->pparam, 0x18)) : period_cycles(0xC8);
    child_.last_beacon = now_;
    child_.beacon_loss_at = now_ + 17 * child_.period;
    child_.mp_life_at = now_ + ms_cycles(100.0 * lifetime_units_);
    child_.seq.fill(0);
    child_.have_ver = false;
    child_.lobby_parent = s ? pp16(s->pparam, 0x16) != 0 : true;
    child_.rec = s ? s->ginfo : std::vector<uint8_t>{};
    child_.ind_base = now_;
    child_.ind_n = 1;
    child_.ind_at = child_.lobby_parent ? kNever : now_ + child_.period;
    stbytes(0x18A, pm.data(), 6);
    st16(0x188, r.aid);
    st16(0xBA, child_.tgid);
    st16(0xBC, 3);
    st16(0x182, 1);
    st16(0x86, 1);
    set_state(kChild);
    st16(0x30, P);
    st16(0x34, P);
    st16(0x3E, uint16_t(P + 4));
    st16(0x3A, uint16_t(P + 4));
    st16(0x36, C);
    st16(0x32, C);
    st16(0x3C, uint16_t(C + 2));
    st16(0x38, uint16_t(C + 2));
    st16(0xC2, 1);
    if (notes_.station) notes_.station(false, r.aid, r.bss_epoch);
    const uint8_t aid = r.aid;
    queue_cb(0x0C, [this, aid, pm, P, C] {
        head(0x0C);
        box16(8, 7);
        box16(0xA, aid);
        boxbytes(0x10, pm.data(), 6);
        box16(0x16, P);
        box16(0x18, C);
    });
}

// ── rounds (design §9.5) ─────────────────────────────────────────────────────────────────────────────────────────
void Station::child_on_round(const wmnet::Event& ev) {
    const auto* r = std::get_if<wmnet::WmRound>(&ev.rec);
    if (!r || !child_.associated || r->assoc_epoch != child_.assoc_epoch) return;
    child_.last_round = now_;
    child_.mp_life_at = now_ + ms_cycles(100.0 * lifetime_units_ + 9);   // [E: m2_07_r_killh_lobby s1: 4 009 ms]
    if (!child_.mp) return;
    ++n_rounds_rx_;
    child_.round_t_us = ev.t_us;
    ++child_.arrivals;
    child_.held.push_back(ev);
    child_pump_rounds();
}

// A round's callbacks go in at the later of its poll and the previous round's 0x0E / 13 + 1 ms (33 513 cycles), so the
// game gets each round with time to answer it [E: p25j3/impl/r_room2_o s1: 738 of 1 237 rounds at the previous 0x0E / 13
// + 33 513, 486 at the poll; P2-5 fix 2, F2-2].
void Station::child_pump_rounds() {
    while (!child_.held.empty() && !child_.r13_pending && now_ >= child_.next_ok) {
        const wmnet::Event ev = std::move(child_.held.front());
        child_.held.pop_front();
        child_process_round(ev);
    }
}

void Station::child_process_round(const wmnet::Event& ev) {
    const auto* r = std::get_if<wmnet::WmRound>(&ev.rec);
    if (!r || !child_.associated || !child_.mp || r->assoc_epoch != child_.assoc_epoch) return;
    child_.r13_pending = true;
    half_ ^= 1;
    const uint32_t base = rbuf_ + uint32_t(half_) * rsize_;
    std::vector<FrameItem> mine;
    if (!r->pkts.empty()) {
        std::vector<FrameItem> items;
        if (frame_parse(r->pkts[0].data, &items))
            for (auto& it : items) {
                if (it.has_dest && !(it.dest & (1u << child_.aid))) continue;
                if (it.port & 8) {
                    if (child_.rx_seq[it.port] == it.seq) continue;   // a repeat of the last one on this port
                    child_.rx_seq[it.port] = it.seq;
                }
                mine.push_back(std::move(it));
            }
    }
    const uint16_t us16 = uint16_t(uint64_t(double(now_) * 1e6 / kHz) - 88);
    st16(0x70, uint16_t(half_));
    if (child_.first_round) st16(0x60, 0);
    bus_->w16(base, 0);
    struct Rx { uint8_t port; uint16_t len; uint32_t at; uint16_t seq; };
    std::vector<Rx> rx;
    uint32_t at = base + 0x32;
    for (const auto& it : mine) {
        // the game's receive half ends at base + rsize_ (0x0E +08): network data that does not fit is dropped, never
        // written past it into the game's memory (a modified parent sends up to 512 bytes; 3.7 K-ARAC, fuzz_wm_layer_a)
        if (uint64_t(at - base) + it.data.size() > rsize_) break;
        for (size_t j = 0; j < it.data.size(); ++j) bus_->w8(at + uint32_t(j), it.data[j]);
        rx.push_back(Rx{it.port, uint16_t(it.data.size()), at, (it.port & 8) ? it.seq : uint16_t(0xFFFF)});
        at += uint32_t(it.data.size());
    }
    st16(0x84, 1);
    st16(0x82, us16);
    st16(0x5E, 0);
    child_.first_round = false;
    queue_cb(0x0E, [this, base] {
        head(0x0E);
        box16(4, 12);
        box32(8, base);
    });
    const uint16_t P = psize_, C = csize_;
    const uint8_t aid = child_.aid;
    for (const Rx& x : rx)
        queue_cb(0x82, [this, x, base, aid, P, C] {
            head(0x82);
            box16(4, 21);
            box16(6, x.port);
            box32(8, base);
            box32(0xC, x.at);
            box16(0x10, x.len);
            box16(0x12, 0);
            box16(0x1A, x.seq);
            box16(0x20, aid);
            box8(0x43, 1);
            box16(0x40, C);
            box16(0x42, P);
        });
    bool sent81 = false;
    const auto& info = ev.reply;
    const uint32_t done_seq = info.from_queue ? info.reply_seq : info.discarded_seq;
    if (done_seq) {
        while (!child_.sends.empty() && child_.sends.front().seq <= done_seq) {
            const ChildSend s = child_.sends.front();
            child_.sends.pop_front();
            const uint16_t result = (s.seq == info.discarded_seq) ? 15 : 0;
            sent81 = true;
            queue_cb(0x81, [this, s, result, P, C] {
                st16(0x84, 0);
                head(0x81, result);
                box16(8, 0x14);
                box16(0xA, s.port);
                box16(0xC, 1);
                box16(0xE, result ? 1 : 0);
                box16(0x10, result ? 0 : 1);
                box32(0x14, s.data);
                box16(0x18, s.len);
                box16(0x1A, 0xFFFF);
                box32(0x1C, s.cb);
                box32(0x20, s.arg);
                box16(0x24, C);
                box16(0x26, P);
            });
        }
    }
    const auto pm = child_.parent;
    const uint16_t n13 = uint16_t(0x01A0 + 0x20 * child_.round13_seq++);
    queue_cb(0x0E, [this, sent81, us16, pm, n13] {
        if (!sent81) st16(0x84, 0);
        head(0x0E);
        box16(4, 13);
        box32(8, 0);
        box16(0xC, uint16_t(us16 - 0x20));
        box16(0xE, 0x8014);
        static const uint8_t k10[4] = {0x03, 0x09, 0xBF, 0x00};
        boxbytes(0x10, k10, 4);
        box16(0x14, 0x0300);
        boxbytes(0x16, pm.data(), 6);
        box16(0x1C, n13);
        box16(0x1E, 0x00B8);
        box16(0x20, 0);
    }, [this] {
        child_.r13_pending = false;
        child_.next_ok = now_ + kRoundTime;
    });
}

// ── leaving (design §8.4-§8.6, §11.2) ────────────────────────────────────────────────────────────────────────────
void Station::child_drop_association() {
    child_.associated = false;
    child_.connecting = false;
    child_.mp = false;
    child_.beacon_loss_at = child_.mp_life_at = child_.hold_at = child_.ind_at = kNever;
    child_.hold_pending_close = false;
    child_.sends.clear();
    child_.held.clear();
    child_.r13_pending = false;
    child_.next_ok = 0;
    child_.round_t_us = 0;
    child_.arrivals = 0;
    final_close_ = false;
}

void Station::req_mp_stop(uint32_t) {
    if (net_) {
        net_->child_reply_mode(true, true);
        net_->child_null_reply(true);
        net_->clear_replies();
    }
    child_.mp = false;
    child_.game_mp = false;
    child_.sends.clear();
    st32(0x0C, 0);
    set_state(kChild);
    cb4(0x10);
}

void Station::req_leave(uint32_t) {
    const uint8_t aid = child_.aid;
    const auto pm = child_.parent;
    if (net_ && child_.associated) {
        wmnet::Disassoc d;
        d.bss_epoch = child_.bss;
        d.assoc_epoch = child_.assoc_epoch;
        d.aid = aid;
        d.origin = wmnet::disassoc_origin::CHILD;
        d.reason = 3;
        net_->disassoc(d);
    }
    if (net_) {
        net_->child_auto_reply(false);
        net_->child_null_reply(false);
        net_->clear_replies();
    }
    child_drop_association();
    child_.game_mp = false;
    st16(0x182, 0);
    st16(0x86, 0);
    st32(0x14, 0);
    st32(0x10, 0);
    st32(0x1C, 0);
    st16(0xC2, 0);
    set_state(kBusy);
    set_state(kIdle);
    st32(0x38, 0);
    st32(0x30, 0);
    st32(0x3C, 0);
    st32(0x34, 0);
    queue_cb(0x0C, [this, aid, pm] {
        head(0x0C);
        box16(8, 0x1A);
        box16(0xA, aid);
        box16(0xC, 0xF001);
        boxbytes(0x10, pm.data(), 6);
        box16(0x16, 0);
        box16(0x18, 0);
    });
    queue_cb(0x0D, [this] {
        head(0x0D);
        box16(8, 1);
        box16(0xA, 1);
    });
}

void Station::child_disconnected(uint16_t reason, bool call_disassoc, bool lost) {
    if (!child_.associated) return;
    const uint8_t aid = child_.aid;
    const auto pm = child_.parent;
    if (lost) {
        // the parent lost (timeout): the port sends still waiting complete first, one 0x81 each (result 0, in request
        // order) while the status word still reads 10 [E: p25j8/impl/r_killhl_o1..o3 children, p21b4/impl/
        // m2_07_r_killh_lobby s1 f2788; P2-5 fix 6, F6-1]
        const uint16_t P = psize_, C = csize_;
        for (const ChildSend& cs : child_.sends) {
            const ChildSend snd = cs;
            queue_cb(0x81, [this, snd, P, C] {
                st16(0x84, 0);
                head(0x81, 0);
                box16(8, 0x14);
                box16(0xA, snd.port);
                box16(0xC, 1);
                box16(0xE, 0);
                box16(0x10, 1);
                box32(0x14, snd.data);
                box16(0x18, snd.len);
                box16(0x1A, 0xFFFF);
                box32(0x1C, snd.cb);
                box32(0x20, snd.arg);
                box16(0x24, C);
                box16(0x26, P);
            });
        }
        child_.sends.clear();
    }
    if (net_) {
        if (call_disassoc) {
            wmnet::Disassoc d;
            d.bss_epoch = child_.bss;
            d.assoc_epoch = child_.assoc_epoch;
            d.aid = aid;
            d.origin = wmnet::disassoc_origin::CHILD;
            d.reason = reason;
            net_->disassoc(d);
        }
        net_->child_auto_reply(false);
        net_->child_null_reply(false);
        net_->clear_replies();
    }
    child_drop_association();
    st16(0x182, 0);
    st16(0x86, 0);
    st32(0x14, 0);
    st32(0x10, 0);
    st32(0x1C, 0);
    st16(0xC2, 0);
    st32(0x0C, 0);
    // the host's own reset or end: 10 -> 3 with the indication (interface spec §6); the parent lost: the indication
    // goes in with the status word at 2 (P2-5 fix 6, F6-2)
    if (!lost) set_state(kBusy);
    queue_cb(0x0C, [this, aid, reason, pm, lost] {
        if (lost) set_state(kIdle);
        head(0x0C);
        box16(8, 9);
        box16(0xA, aid);
        box16(0xC, reason);
        boxbytes(0x10, pm.data(), 6);
        box16(0x16, 0);
        box16(0x18, 0);
    });
}

void Station::child_on_close(const wmnet::DsClose& c) {
    if (c.has_final && child_.associated) {
        child_.hold_pending_close = true;
        final_close_ = true;
        hold_from_ = now_;
    }
}

void Station::child_on_disassoc(const wmnet::Disassoc& d) {
    if (!child_.associated || (d.assoc_epoch && d.assoc_epoch != child_.assoc_epoch)) return;
    if (child_.hold_pending_close) {
        if (net_) net_->child_reply_mode(false, false);
        hold_candidate_ = true;
        child_.ind_at = kNever;
        return;
    }
    const uint16_t reason = d.origin == wmnet::disassoc_origin::RELAY_TIMEOUT ? 0x8001 : d.reason;
    // child_reply_mode first, and the game's MP ends here [E: p25j7/impl/r_cancel_o1 s1 f1828]
    if (net_) net_->child_reply_mode(false, false);
    child_.game_mp = false;
    forget_parent_beacon();
    child_disconnected(reason, false);
}

// The parent ended the association (cancel, reset): only a beacon heard after it may report that parent again
// [E: p25j7/impl/r_cancel_o1 children: the next scan "not found"; P2-5 fix 5, F5-2]. A timeout keeps what was heard.
void Station::forget_parent_beacon() {
    if (Seen* s = find_seen(child_.parent)) s->fresh = false;
}

void Station::child_on_parent_state(const wmnet::ParentState& ps) {
    if (!child_.associated || ps.bss_epoch != child_.bss) return;
    using namespace wmnet::parent_state;
    if (hold_candidate_) {
        if (ps.state == RESET) {
            child_.hold_at = hold_from_ + uint64_t(last_ds_l_ + 8) * kFrame;
            hold_candidate_ = false;
        } else if (ps.state == ENDED || ps.state == LOST) {
            hold_candidate_ = false;
            child_.hold_pending_close = false;
            child_disconnected(3, false);
        }
        return;
    }
    if (ps.state == RESET || ps.state == ENDED) {
        if (net_) net_->child_reply_mode(false, false);
        child_.game_mp = false;
        forget_parent_beacon();
        child_disconnected(3, false);
    }
}

void Station::child_release_hold() {
    child_.hold_pending_close = false;
    forget_parent_beacon();
    child_disconnected(3, false);
}

void Station::child_beacon_lost() {
    if (!child_.associated || child_.beacon_lost_sent) return;
    child_.beacon_lost_sent = true;
    queue_cb(0x0C, [this] {
        head(0x0C);
        box16(8, 8);
    });
}

void Station::child_mp_timeout() {
    if (!child_.associated) return;
    ++n_timeouts_;
    if (net_) net_->child_reply_mode(false, false);   // [E: m2_07_r_killh_lobby s1, before the disassoc]
    child_.game_mp = false;
    child_disconnected(0x8001, true, true);
}

}  // namespace blt2_clean
