// station_tests.cpp -- unit tests of the clean station (design notes, not public): the slot and mailbox
// rules (interface spec §2), the state table (§6), the round engine (§7, §9 of the design), the frame codec, the
// liveness paths. No ROM and no emulator: a fake main RAM, a fake FIFO that plays the ARM9 (it clears the busy flag a
// little after each injection) and a fake relay client. Clean room, P2-2.
#include "station.h"

#include "wm_net.h"

#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace blt2_clean;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                                         \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(c)) {                                                                      \
            ++g_fail;                                                                    \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);           \
        }                                                                                \
    } while (0)

namespace {

constexpr uint32_t kWork = 0x02284BC0, kStatus = 0x02284EC0, kMbox = 0x022857C0, kSlots = 0x0203AE00;

struct Ram final : GuestBus {
    std::vector<uint8_t> m = std::vector<uint8_t>(0x400000, 0);
    uint8_t r8(uint32_t a) override { return m[a & 0x3FFFFF]; }
    void w8(uint32_t a, uint8_t v) override { m[a & 0x3FFFFF] = v; }
};

struct Seen {   // one injected callback, as the ARM9 sees it
    uint64_t t;
    uint16_t id, result, code, s8;
    uint16_t state;
    std::vector<uint8_t> block;
};

struct Fifo final : Injector {
    Ram* ram = nullptr;
    bool full = false;
    uint64_t now = 0, last = 0;
    std::vector<Seen> seen;
    bool ready() override { return !full; }
    bool inject(uint32_t w) override {
        if (full) return false;
        const uint32_t box = 0x02000000u | ((w >> 6) & 0xFFFFFF);
        Seen s;
        s.t = now;
        s.id = ram->r16(box);
        s.result = ram->r16(box + 2);
        s.code = ram->r16(box + 4);
        s.s8 = ram->r16(box + 8);
        s.state = ram->r16(kStatus);
        for (int i = 0; i < 0x48; ++i) s.block.push_back(ram->r8(box + uint32_t(i)));
        seen.push_back(s);
        last = now;
        return true;
    }
};

struct Net final : StationNet {
    bool is_local = true;
    std::vector<std::string> calls;
    std::deque<wmnet::Event> events;
    std::vector<wmnet::WmRound> rounds;
    std::vector<wmnet::Disassoc> disassocs;
    std::vector<wmnet::AssocResp> resps;
    uint32_t seq = 0, token = 0;
    bool local() const override { return is_local; }
    void start() override { calls.push_back("start"); }
    void set_dormant(bool on) override { calls.push_back(on ? "dormant1" : "dormant0"); }
    size_t pending_events() const override { return events.size(); }
    bool poll_event(wmnet::Event* out) override {
        if (events.empty()) return false;
        *out = events.front();
        events.pop_front();
        return true;
    }
    uint64_t clock_us = 1000000;
    uint64_t now_us() const override { return clock_us; }
    uint64_t srtt = 0;
    uint64_t srtt_us() const override { return srtt; }
    std::vector<uint32_t> started;
    void parent_state(const wmnet::ParentState& ps) override {
        calls.push_back("parent_state" + std::to_string(ps.state));
        if (ps.state == wmnet::parent_state::STARTED) started.push_back(ps.bss_epoch);
    }
    void publish_beacon(const wmnet::Beacon&) override { calls.push_back("publish_beacon"); }
    void withdraw_beacon() override { calls.push_back("withdraw_beacon"); }
    void assoc_respond(const wmnet::AssocResp& r) override { calls.push_back("assoc_respond"); resps.push_back(r); }
    void send_round(const wmnet::WmRound& r) override { calls.push_back("send_round"); rounds.push_back(r); }
    void assoc_request(const wmnet::AssocReq&) override { calls.push_back("assoc_request"); }
    void child_auto_reply(bool on) override { calls.push_back(on ? "auto1" : "auto0"); }
    void child_null_reply(bool on) override { calls.push_back(on ? "null1" : "null0"); }
    uint32_t child_reply_mode(bool, bool) override { calls.push_back("reply_mode"); return ++token; }
    uint32_t push_reply(uint32_t, std::vector<wmnet::Packet>) override { calls.push_back("push_reply"); return ++seq; }
    void clear_replies() override { calls.push_back("clear_replies"); }
    void disassoc(const wmnet::Disassoc& d) override { calls.push_back("disassoc"); disassocs.push_back(d); }
};

// A station with its fake surroundings. The ARM9 clears the busy flag `clear_after` cycles after each injection.
struct Rig {
    Ram ram;
    Fifo fifo;
    Net net;
    Station st{&ram, &fifo};
    uint64_t t = 0;
    int slot = 0;
    uint64_t clear_after = 300;
    std::vector<uint32_t> slot_of;
    Rig() {
        fifo.ram = &ram;
        st.set_net(&net);
    }
    void arm9() {
        if (ram.r16(kBusyFlag) && t >= fifo.last + clear_after) ram.w16(kBusyFlag, 0);
    }
    // run every deadline up to `until`, playing the ARM9 in between
    void run(uint64_t until) {
        for (int guard = 0; guard < 1000000; ++guard) {
            const uint64_t clr = ram.r16(kBusyFlag) ? fifo.last + clear_after : kNever;
            const uint64_t n = std::min(st.next_event_time(), clr);
            if (n > until) break;
            t = n;
            net.clock_us = 1000000 + t / 33;
            arm9();
            if (st.next_event_time() <= t) {
                fifo.now = t;
                st.run_events(t);
            }
        }
        t = until;
        net.clock_us = 1000000 + t / 33;
        arm9();
    }
    uint32_t req(uint16_t id, std::initializer_list<std::pair<uint32_t, uint32_t>> u32s = {},
                 std::initializer_list<std::pair<uint32_t, uint16_t>> u16s = {}) {
        const uint32_t a = kSlots + uint32_t(slot) * 0x100;
        slot = (slot + 1) % 10;
        for (int i = 0; i < 0x40; ++i) ram.w8(a + uint32_t(i), 0);
        ram.w16(a, id);
        for (auto& p : u32s) ram.w32(a + p.first, p.second);
        for (auto& p : u16s) ram.w16(a + p.first, p.second);
        fifo.now = t;
        st.on_arm9_word(((a & 0x3FFFFFF) << 6) | 10u, t);
        return a;
    }
    const Seen* last_cb(uint16_t id) const {
        for (auto it = fifo.seen.rbegin(); it != fifo.seen.rend(); ++it)
            if (it->id == id) return &*it;
        return nullptr;
    }
    size_t count(uint16_t id, int code = -1) const {
        size_t n = 0;
        for (auto& s : fifo.seen)
            if (s.id == id && (code < 0 || s.code == code)) ++n;
        return n;
    }
    void init() {
        req(0x00, {{4, kWork}, {8, kStatus}, {0xC, kMbox}});
        run(t + 10000);
    }
};

void write_block(Ram& ram, uint32_t at, uint16_t p, uint16_t c, uint16_t entry, uint16_t lobby, uint16_t period = 0xD2) {
    for (int i = 0; i < 0x40; ++i) ram.w8(at + uint32_t(i), 0);
    ram.w32(at + 0x08, 0x700);
    ram.w16(at + 0x0C, lobby ? 0x18 : 0x19);
    ram.w16(at + 0x0E, entry);
    ram.w16(at + 0x10, lobby ? 0x0F : 7);
    ram.w16(at + 0x16, lobby);
    ram.w16(at + 0x18, period);
    ram.w16(at + 0x32, 7);
    ram.w16(at + 0x34, p);
    ram.w16(at + 0x36, c);
}

wmnet::Event assoc_req(uint32_t epoch, uint8_t slot) {
    wmnet::Event e;
    e.kind = wmnet::EventKind::AssocReq;
    wmnet::AssocReq r;
    r.bss_epoch = 1;
    r.assoc_epoch = epoch;
    r.req_id = uint16_t(epoch);
    r.child_slot = slot;
    r.mac = {0x02, 0xB1, 0x2F, 0x59, 0x00, uint8_t(slot + 1)};
    e.rec = r;
    return e;
}

wmnet::Event reply(uint32_t epoch, uint8_t aid, uint32_t round, bool data) {
    wmnet::Event e;
    e.kind = wmnet::EventKind::Reply;
    wmnet::WmReply r;
    r.bss_epoch = 1;
    r.assoc_epoch = epoch;
    r.round = round;
    r.aid = aid;
    if (data) {
        FrameItem it;
        it.port = 1;
        it.data = {0x81, 0, 0, 0, 0, 0, 0, uint8_t(aid)};
        wmnet::Packet p;
        p.dest = 1;
        frame_put(p.data, it);
        r.pkts.push_back(p);
    }
    e.rec = r;
    return e;
}

// a lobby parent with `kids` children associated and MP started; returns the time after the setup
void lobby_parent(Rig& r, int kids) {
    r.init();
    write_block(r.ram, 0x02286000, 0x100, 8, 1, 1);
    r.req(0x07, {{4, 0x02286000}});
    r.run(r.t + 5000);
    r.req(0x08);
    r.run(r.t + 5000);
    for (int k = 1; k <= kids; ++k) r.net.events.push_back(assoc_req(uint32_t(k), uint8_t(k)));
    r.run(r.t + 20000);
    r.req(0x0E, {{4, 0x02288200}, {8, 0x160}, {0xC, 0x02286040}, {0x10, 0x120}}, {{0x14, 7}});
    r.run(r.t + 5000);
}

// answer the round in flight from children 1..kids (they become "ready"), then run until it completes
void answer_round(Rig& r, int kids, bool data = false) {
    const uint32_t rn = r.net.rounds.back().round;
    for (int k = 1; k <= kids; ++k) r.net.events.push_back(reply(uint32_t(k), uint8_t(k), rn, data));
    r.run(r.t + 20000);
}

// a send in flight that both children answer: they are ready from then on
void make_ready(Rig& r, int kids) {
    for (int i = 0; i < 8 && r.net.rounds.empty(); ++i) r.run(r.t + kFrame / 4);
    answer_round(r, kids);
    r.run(r.t + 40000);
    // let rounds sent before the answers complete; then one round answered by everybody
    while (true) {
        const size_t n = r.net.rounds.size();
        r.run(r.t + kFrame / 4);
        if (r.net.rounds.size() > n) break;
    }
    answer_round(r, kids);
}

// ── tests ────────────────────────────────────────────────────────────────────────────────────────────────────────
void test_dispatcher_and_mailbox() {
    Rig r;
    r.t = 100000;
    const uint32_t a0 = r.req(0x00, {{4, kWork}, {8, kStatus}, {0xC, kMbox}});
    CHECK(r.st.next_event_time() == 100000 + kHandleDelay);   // handled 2 144 cycles after the word
    CHECK(r.fifo.seen.empty());                                  // nothing inside the S1 hook
    r.run(100000 + kHandleDelay);
    CHECK(r.fifo.seen.size() == 1 && r.fifo.seen[0].t == 100000 + kHandleDelay);
    CHECK(r.fifo.seen[0].id == 0x00 && r.fifo.seen[0].state == kIdle);
    CHECK(r.ram.r16(a0) == 0x8000);                              // done mark after the callback
    CHECK(r.ram.r16(kBusyFlag) == 1);
    CHECK(r.net.calls.size() >= 1 && r.net.calls[0] == "start");   // party mode: the session start at 0x00
    // two requests while the ARM9 keeps the flag: the second waits, retried every 1 024 cycles
    r.clear_after = 5000;
    r.run(r.t + 6000);
    const uint32_t a = r.req(0x19);
    const uint32_t b = r.req(0x1D, {{0x10, 0x28}});
    r.run(r.t + kHandleDelay);
    CHECK(r.fifo.seen.size() == 2 && r.fifo.seen[1].id == 0x19);
    CHECK(r.ram.r16(a) == 0x8019);
    CHECK(r.ram.r16(b) == 0x1D);                                 // its callback has not gone in yet: no mark
    r.run(r.t + 20000);
    CHECK(r.fifo.seen.size() == 3 && r.fifo.seen[2].id == 0x1D);
    CHECK(r.fifo.seen[2].t - r.fifo.seen[1].t >= 5000);
    CHECK((r.fifo.seen[2].t - r.fifo.seen[1].t) % kRetry == 0);   // checks on the 1 024 grid
    CHECK(r.ram.r16(b) == 0x801D);
    // a full FIFO keeps the callback and retries
    r.clear_after = 300;
    r.fifo.full = true;
    r.req(0x19);
    r.run(r.t + 10000);
    CHECK(r.fifo.seen.size() == 3);
    r.fifo.full = false;
    r.run(r.t + 2000);
    CHECK(r.fifo.seen.size() == 4 && r.fifo.seen[3].id == 0x19);
    // an unknown id is answered with result 0 and marked
    const uint32_t u = r.req(0x05);
    r.run(r.t + 5000);
    CHECK(r.last_cb(0x05) && r.last_cb(0x05)->result == 0 && r.ram.r16(u) == 0x8005);
}

void test_mailbox_priority() {
    // a request's own callback goes before waiting indications, but the next one is picked at each injection
    Rig r;
    lobby_parent(r, 2);
    make_ready(r, 2);
    size_t n0 = r.net.rounds.size();
    while (r.net.rounds.size() == n0) r.run(r.t + kFrame / 4);
    r.clear_after = 1500;   // a slow ARM9: the round's callbacks queue up
    const uint32_t rn = r.net.rounds.back().round;
    r.net.events.push_back(reply(1, 1, rn, true));
    r.net.events.push_back(reply(2, 2, rn, true));
    r.run(r.t + 34000);
    const uint64_t word_t = r.t;
    r.req(0x19);   // arrives while the round's callbacks wait
    r.run(r.t + 30000);
    // at most one callback (the one already picked) goes in between the 0x19's handling and its own callback
    const uint64_t handled = word_t + kHandleDelay;
    int between = -1;
    for (auto& x : r.fifo.seen) {
        if (x.t < handled) continue;
        if (x.id == 0x19) break;
        ++between;
    }
    CHECK(r.last_cb(0x19) != nullptr);
    CHECK(between <= 0);
    CHECK(r.count(0x82) >= 2);
}

void test_states_host_and_client() {
    // host (interface spec §6, R-ROOM2 host): 2, 7, 9, ... reset 2, 0x02 -> 0
    Rig r;
    lobby_parent(r, 1);
    CHECK(r.last_cb(0x08) != nullptr);
    CHECK(r.last_cb(0x0E) && r.last_cb(0x0E)->state == kParentMp);
    r.req(0x01);
    r.run(r.t + 5000);
    CHECK(r.last_cb(0x01) && r.last_cb(0x01)->state == kIdle);
    CHECK(std::find(r.net.calls.begin(), r.net.calls.end(), "parent_state5") != r.net.calls.end());
    r.req(0x02);
    r.run(r.t + 5000);
    CHECK(r.last_cb(0x02) && r.last_cb(0x02)->state == kReady);
    CHECK(!r.st.session_active());
    // a second full cycle in the same process (interface spec §7.4, a second setup)
    lobby_parent(r, 1);
    CHECK(r.last_cb(0x0E) && r.last_cb(0x0E)->state == kParentMp);

    // client: 2, 5 (scan), 2 (stop), 3 -> 8 (connect), 10 (MP), 8 (stop MP), 2 (leave), 0
    Rig c;
    c.net.is_local = false;
    c.init();
    wmnet::Event be;
    be.kind = wmnet::EventKind::Beacon;
    wmnet::Beacon b;
    b.bss_epoch = 1;
    b.flags = 3;
    b.pparam.assign(64, 0);
    b.pparam[0x18] = 0xD2;
    b.pparam[0x32] = 7;
    b.pparam[0x34] = 0x00;
    b.pparam[0x35] = 0x01;
    const uint8_t pmac[6] = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
    std::memcpy(&b.pparam[0x38], pmac, 6);
    b.ginfo = {1, 0, 1, 0, 0, 7, 0, 0, 0x18, 0, 0, 3, 0x00, 0x01, 0x08, 0x00};
    be.rec = b;
    c.net.events.push_back(be);
    c.run(c.t + 10000);
    c.req(0x0A, {{4, 0x02283BC0}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + 400000);
    CHECK(c.last_cb(0x0A) && c.last_cb(0x0A)->s8 == 5 && c.last_cb(0x0A)->state == kScanning);
    CHECK(c.ram.r16(0x02283BC0) == 0x28);   // the descriptor's length in u16 units, no game info
    c.req(0x0A, {{4, 0x02283BC0}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + 400000);
    CHECK(c.last_cb(0x0A) && c.last_cb(0x0A)->s8 == 4);   // the beacon was used up: "not found"
    c.req(0x0B);
    c.run(c.t + 5000);
    CHECK(c.last_cb(0x0B) && c.last_cb(0x0B)->state == kIdle);
    c.req(0x0C, {{4, 0x02283BC0}});
    c.run(c.t + 5000);
    CHECK(c.last_cb(0x0C) && c.last_cb(0x0C)->s8 == 6 && c.last_cb(0x0C)->state == kIdle);   // F3-2
    CHECK(c.ram.r16(kStatus) == kBusy);   // the connect's 3, written after that injection
    wmnet::Event ar;
    ar.kind = wmnet::EventKind::AssocResp;
    wmnet::AssocResp resp;
    resp.bss_epoch = 1;
    resp.assoc_epoch = 5;
    resp.result = 0;
    resp.aid = 1;
    resp.parent_max = 262;
    resp.child_max = 10;
    ar.rec = resp;
    c.net.events.push_back(ar);
    c.run(c.t + 20000);
    CHECK(c.last_cb(0x0C) && c.last_cb(0x0C)->s8 == 7 && c.last_cb(0x0C)->state == kChild);
    CHECK(c.st.child_associated());
    c.req(0x0E, {{4, 0x02283720}, {8, 0x140}, {0xC, 0x02283700}, {0x10, 0x20}}, {{0x14, 7}});
    c.run(c.t + 5000);
    CHECK(c.last_cb(0x0E) && c.last_cb(0x0E)->state == kChildMp);
    c.req(0x10);
    c.run(c.t + 5000);
    CHECK(c.last_cb(0x10) && c.last_cb(0x10)->state == kChild);
    c.req(0x0D);
    c.run(c.t + 5000);
    CHECK(c.last_cb(0x0D) && c.last_cb(0x0D)->state == kIdle);
    CHECK(c.count(0x0C, -1) >= 3);
    c.req(0x02);
    c.run(c.t + 5000);
    CHECK(c.last_cb(0x02) && c.last_cb(0x02)->state == kReady);
}

void test_round_engine() {
    Rig r;
    lobby_parent(r, 2);
    // a child that has never answered is waited for, then given up (fix 8: 250 ms while its round trip is not known)
    r.run(r.t + kFrame / 2);
    const size_t first = r.net.rounds.size();
    CHECK(first == 1);
    r.run(r.t + 3 * kFrame);
    CHECK(r.net.rounds.size() == 1);
    r.run(r.t + 16 * kFrame);
    CHECK(r.net.rounds.size() >= 2);
    make_ready(r, 2);
    // wait for the next round; with no replies it holds and later slots are skipped
    size_t n0 = r.net.rounds.size();
    while (r.net.rounds.size() == n0) r.run(r.t + kFrame / 4);
    n0 = r.net.rounds.size();
    const uint64_t done0 = r.st.parent_rounds();
    r.run(r.t + 3 * kFrame);
    CHECK(r.net.rounds.size() == n0);
    CHECK(r.st.parent_rounds() == done0);
    // the replies come: completion at once (the minimum time has long passed), then the next slot
    const size_t c82a = r.count(0x82);
    const uint32_t rn = r.net.rounds.back().round;
    r.net.events.push_back(reply(1, 1, rn, true));
    r.net.events.push_back(reply(2, 2, rn, false));
    r.run(r.t + 20000);
    CHECK(r.st.parent_rounds() == done0 + 1);
    CHECK(r.count(0x82) == c82a + 1);   // one data item (aid 1); aid 2's reply was empty
    CHECK(r.last_cb(0x0E) && r.last_cb(0x0E)->code == 11);
    r.run(r.t + kFrame);
    CHECK(r.net.rounds.size() == n0 + 1);
    // a stall report completes the round without that child
    const uint32_t rn2 = r.net.rounds.back().round;
    r.net.events.push_back(reply(1, 1, rn2, true));
    r.run(r.t + 50000);
    CHECK(r.st.parent_rounds() == done0 + 1);   // aid 2 still expected
    wmnet::Event st;
    st.kind = wmnet::EventKind::MemberEvent;
    wmnet::MemberEvent me;
    me.slot = 2;
    me.aid = 2;
    me.event = wmnet::member_event::STALLED;
    st.rec = me;
    r.net.events.push_back(st);
    r.run(r.t + 20000);
    CHECK(r.st.parent_rounds() == done0 + 2);
    // a late reply of an old round is dropped, never delivered at another round
    r.net.events.push_back(reply(2, 2, rn2, true));
    const size_t c82 = r.count(0x82);
    r.run(r.t + 20000);
    CHECK(r.count(0x82) == c82);
    // the frequency rule: after 0x23 with frequency 1, one round per frame at slot 3
    r.req(0x23, {}, {{4, 3}, {8, 1}, {0xA, 1}});
    r.run(r.t + 5000);
    for (int i = 0; i < 4; ++i) {
        r.run(r.t + kFrame / 2);
        r.net.events.push_back(reply(1, 1, r.net.rounds.back().round, false));
    }
    const size_t a = r.net.rounds.size();
    for (int i = 0; i < 8; ++i) {
        r.run(r.t + kFrame / 2);
        r.net.events.push_back(reply(1, 1, r.net.rounds.back().round, false));
    }
    CHECK(r.net.rounds.size() - a >= 3 && r.net.rounds.size() - a <= 5);
    for (size_t i = a; i < r.net.rounds.size(); ++i) CHECK(r.net.rounds[i].round == r.net.rounds[i - 1].round + 1);
}

void test_party_round_and_ready() {
    // party mode: replies arrive with the send; the first round after an association sees the child not ready
    Rig r;
    lobby_parent(r, 1);
    r.req(0x0F, {{4, 0x02287E00}, {0x18, 0x02019300}}, {{8, 6}, {0xC, 2}, {0x10, 1}, {0x14, 3}});
    r.run(r.t + 4000);
    for (int i = 0; i < 3; ++i) {
        const size_t n = r.net.rounds.size();
        r.run(r.t + 150000);
        if (r.net.rounds.size() > n) r.net.events.push_back(reply(1, 1, r.net.rounds.back().round, true));
        r.run(r.t + 40000);
        r.req(0x0F, {{4, 0x02287E00}, {0x18, 0x02019300}}, {{8, 6}, {0xC, 2}, {0x10, 1}, {0x14, 3}});
        r.run(r.t + 4000);
    }
    CHECK(r.net.rounds.size() >= 2);
    // the first round's item: destination word 0 (not ready), the second's: aid 1's bit
    std::vector<FrameItem> it1, it2;
    CHECK(frame_parse(r.net.rounds[0].pkts[0].data, &it1) && it1.size() == 1 && it1[0].dest == 0);
    CHECK(frame_parse(r.net.rounds[1].pkts[0].data, &it2) && it2.size() == 1 && it2[0].dest == 2);
    CHECK(it1[0].port == 1 && it1[0].has_dest);
    // 0x81 results: 15, then 0
    std::vector<uint16_t> res;
    for (auto& s : r.fifo.seen)
        if (s.id == 0x81) res.push_back(s.result);
    CHECK(res.size() >= 2 && res[0] == 15 && res[1] == 0);
}

void test_frame_codec() {
    std::vector<uint8_t> f;
    FrameItem a;
    a.port = 1;
    a.data = {1, 0, 0, 0, 0, 0};
    a.has_dest = true;
    a.dest = 6;
    frame_put(f, a);
    CHECK(f.size() == 10 && f[0] == 0x03 && f[1] == 0x11 && f[8] == 6);   // 0x1103: dest word, port 1, 3 halfwords
    FrameItem b;
    b.port = 14;
    b.data = {0, 0, 3, 0, 1, 0, 0, 0};
    b.seq = 1;
    b.has_dest = true;
    b.dest = 0xFE;
    std::vector<uint8_t> g;
    frame_put(g, b);
    CHECK(g.size() == 14 && g[0] == 0x04 && g[1] == 0x1E && g[10] == 1 && g[12] == 0xFE);   // 0x1E04 + seq + dest
    std::vector<uint8_t> both = f;
    both.insert(both.end(), g.begin(), g.end());
    std::vector<FrameItem> items;
    CHECK(frame_parse(both, &items) && items.size() == 2);
    CHECK(items.size() == 2 && items[1].port == 14 && items[1].seq == 1 && items[1].dest == 0xFE);
    FrameItem c;   // a child item: no destination word
    c.port = 1;
    c.data.assign(8, 0);
    std::vector<uint8_t> h;
    frame_put(h, c);
    CHECK(h.size() == 10 && h[0] == 0x04 && h[1] == 0x01);
    std::vector<uint8_t> empty = {0, 0};
    CHECK(frame_parse(empty, &items) && items.empty());
    FrameItem big;   // 256 bytes: 0x80 halfwords
    big.port = 1;
    big.data.assign(256, 7);
    big.has_dest = true;
    CHECK(frame_header(big) == 0x1180);
}

void test_parent_lifetime() {
    Rig r;
    lobby_parent(r, 1);
    r.req(0x1D, {{4, 0xFFFF}, {8, 0x28}, {0xC, 5}, {0x10, 0x28}});
    r.run(r.t + 5000);
    // the only child stalls: rounds complete without it; 4 s after its last reply the parent ends it
    wmnet::Event st;
    st.kind = wmnet::EventKind::MemberEvent;
    wmnet::MemberEvent me;
    me.aid = 1;
    me.event = wmnet::member_event::STALLED;
    st.rec = me;
    r.net.events.push_back(st);
    r.run(r.t + ms_cycles(4200));
    CHECK(!r.net.disassocs.empty());
    CHECK(!r.net.disassocs.empty() && r.net.disassocs[0].origin == wmnet::disassoc_origin::PARENT &&
          r.net.disassocs[0].reason == 3);
    const Seen* d = nullptr;
    for (auto& s : r.fifo.seen)
        if (s.id == 0x08 && s.s8 == 9) d = &s;
    CHECK(d && (d->block[0x12] | (d->block[0x13] << 8)) == 0x8001);
}

void test_child_hold_after_final_close() {
    Rig c;
    c.net.is_local = false;
    c.init();
    // associate directly through a scan and connect
    wmnet::Event be;
    be.kind = wmnet::EventKind::Beacon;
    wmnet::Beacon b;
    b.bss_epoch = 2;
    b.flags = 3;
    b.pparam.assign(64, 0);
    b.pparam[0x18] = 0xDB;
    b.pparam[0x32] = 7;
    b.pparam[0x35] = 0x02;
    const uint8_t pmac[6] = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
    std::memcpy(&b.pparam[0x38], pmac, 6);
    b.ginfo = {1, 0, 1, 0, 0, 7, 0, 0, 0x19, 0, 0, 1, 0x00, 0x02, 0x30, 0x00};
    be.rec = b;
    c.net.events.push_back(be);
    c.run(c.t + 10000);
    c.req(0x0A, {{4, 0x02283700}}, {{2, 7}, {8, 0xDC}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + ms_cycles(240));
    c.req(0x0C, {{4, 0x02283700}});
    c.run(c.t + 5000);
    wmnet::Event ar;
    ar.kind = wmnet::EventKind::AssocResp;
    wmnet::AssocResp resp;
    resp.bss_epoch = 2;
    resp.assoc_epoch = 9;
    resp.aid = 1;
    ar.rec = resp;
    c.net.events.push_back(ar);
    c.run(c.t + 20000);
    CHECK(c.st.child_associated());
    // the relay's close with a final set, the parent's Disassoc and RESET in one poll: hold L + 8 frames
    wmnet::Event o;
    o.kind = wmnet::EventKind::DsOpen;
    wmnet::DsOpen open;
    open.l = 4;
    o.rec = open;
    c.net.events.push_back(o);
    c.run(c.t + 10000);
    wmnet::Event cl;
    cl.kind = wmnet::EventKind::DsClose;
    wmnet::DsClose close;
    close.has_final = true;
    close.reason = 4;
    cl.rec = close;
    wmnet::Event da;
    da.kind = wmnet::EventKind::Disassoc;
    wmnet::Disassoc dis;
    dis.bss_epoch = 2;
    dis.assoc_epoch = 9;
    dis.aid = 1;
    dis.reason = 3;
    da.rec = dis;
    wmnet::Event ps;
    ps.kind = wmnet::EventKind::ParentState;
    wmnet::ParentState pst;
    pst.bss_epoch = 2;
    pst.state = wmnet::parent_state::RESET;
    ps.rec = pst;
    c.net.events.push_back(cl);
    c.net.events.push_back(da);
    c.net.events.push_back(ps);
    const size_t n0 = c.count(0x0C);
    c.run(c.t + kTick + 10);
    const uint64_t polled = c.t;
    CHECK(c.count(0x0C) == n0);   // nothing yet
    c.run(polled + 11 * kFrame);
    CHECK(c.count(0x0C) == n0);
    c.run(polled + 13 * kFrame);
    CHECK(c.count(0x0C) == n0 + 1 && c.last_cb(0x0C)->s8 == 9);
    CHECK(!c.st.child_associated());
}

void test_child_beacon_loss_and_lifetime() {
    Rig c;
    c.net.is_local = false;
    c.init();
    c.req(0x1D, {{4, 0xFFFF}, {8, 0x28}, {0xC, 5}, {0x10, 0x28}});
    c.run(c.t + 5000);
    wmnet::Event be;
    be.kind = wmnet::EventKind::Beacon;
    wmnet::Beacon b;
    b.bss_epoch = 1;
    b.flags = 3;
    b.pparam.assign(64, 0);
    b.pparam[0x18] = 0xD2;
    b.pparam[0x32] = 7;
    b.pparam[0x35] = 0x01;
    const uint8_t pmac[6] = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
    std::memcpy(&b.pparam[0x38], pmac, 6);
    b.ginfo.assign(16, 0);
    be.rec = b;
    c.net.events.push_back(be);
    c.run(c.t + 10000);
    c.req(0x0A, {{4, 0x02283BC0}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + 400000);
    c.req(0x0C, {{4, 0x02283BC0}});
    c.run(c.t + 5000);
    wmnet::Event ar;
    ar.kind = wmnet::EventKind::AssocResp;
    wmnet::AssocResp resp;
    resp.bss_epoch = 1;
    resp.assoc_epoch = 3;
    resp.aid = 2;
    ar.rec = resp;
    c.net.events.push_back(ar);
    c.run(c.t + 20000);
    const uint64_t t0 = c.t;
    // silence: 0x0C / 8 at 17 beacon periods (3.66 s), then 0x0C / 9 with 0x8001 at the 4 s lifetime
    c.run(t0 + ms_cycles(3600));
    CHECK(c.last_cb(0x0C)->s8 == 7);
    c.run(t0 + ms_cycles(3700));
    CHECK(c.last_cb(0x0C)->s8 == 8);
    c.run(t0 + ms_cycles(4100));
    const Seen* s = c.last_cb(0x0C);
    CHECK(s && s->s8 == 9 && (s->block[0xC] | (s->block[0xD] << 8)) == 0x8001);
    CHECK(!c.net.disassocs.empty() && c.net.disassocs.back().reason == 0x8001);
}

void test_fix1_done_mark_and_half() {
    // P2-5 fix 1, F1-1: a port send's done mark comes 2 144 cycles after its word, in an activation of its own
    Rig r;
    lobby_parent(r, 1);
    make_ready(r, 1);
    const uint64_t w = r.t;
    const uint32_t a = r.req(0x0F, {{4, 0x02287E00}, {0x18, 0x02019300}}, {{8, 6}, {0xC, 2}, {0x10, 1}, {0x14, 3}});
    r.run(w + kHandleDelay - 1);
    CHECK(r.ram.r16(a) == 0x0F);
    r.run(w + kHandleDelay);
    CHECK(r.ram.r16(a) == 0x800F);
    // F1-2: right after a round's 0x0E / 11 the half index shows the next round's half, with no port send waiting
    size_t n0 = r.net.rounds.size();
    while (r.net.rounds.size() == n0) r.run(r.t + kFrame / 8);
    const uint16_t sent_half = r.ram.r16(kStatus + 0x70);
    const size_t e0 = r.count(0x0E, 11);
    r.net.events.push_back(reply(1, 1, r.net.rounds.back().round, false));
    while (r.count(0x0E, 11) == e0) r.run(r.t + 2000);
    CHECK(r.ram.r16(kStatus + 0x70) == uint16_t(sent_half ^ 1));
}

// a client associated to a lobby parent, MP started; returns nothing (state in the rig)
void child_in_mp(Rig& c) {
    c.net.is_local = false;
    c.init();
    wmnet::Event be;
    be.kind = wmnet::EventKind::Beacon;
    wmnet::Beacon b;
    b.bss_epoch = 1;
    b.flags = 3;
    b.pparam.assign(64, 0);
    b.pparam[0x16] = 1;
    b.pparam[0x18] = 0xD2;
    b.pparam[0x32] = 7;
    b.pparam[0x35] = 0x01;
    const uint8_t pmac[6] = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
    std::memcpy(&b.pparam[0x38], pmac, 6);
    b.ginfo = {1, 0, 1, 0, 0, 7, 0, 0, 0x18, 0, 0, 3, 0x00, 0x01, 0x08, 0x00};
    be.rec = b;
    c.net.events.push_back(be);
    c.run(c.t + 10000);
    c.req(0x0A, {{4, 0x02283BC0}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + 400000);
    c.req(0x0C, {{4, 0x02283BC0}});
    c.run(c.t + 5000);
    wmnet::Event ar;
    ar.kind = wmnet::EventKind::AssocResp;
    wmnet::AssocResp resp;
    resp.bss_epoch = 1;
    resp.assoc_epoch = 5;
    resp.aid = 1;
    ar.rec = resp;
    c.net.events.push_back(ar);
    c.run(c.t + 20000);
    c.req(0x0E, {{4, 0x02283720}, {8, 0x140}, {0xC, 0x02283700}, {0x10, 0x20}}, {{0x14, 7}});
    c.run(c.t + 5000);
}

wmnet::Event child_round(uint32_t n) {
    wmnet::Event e;
    e.kind = wmnet::EventKind::Round;
    wmnet::WmRound r;
    r.bss_epoch = 1;
    r.assoc_epoch = 5;
    r.round = n;
    FrameItem it;
    it.port = 1;
    it.data = {1, 0, 0, 0, 0, 0};
    it.has_dest = true;
    it.dest = 2;
    wmnet::Packet p;
    p.dest = 2;
    frame_put(p.data, it);
    r.pkts.push_back(p);
    e.rec = r;
    return e;
}

void test_fix2_scan_buffer_end() {
    // P2-5 fix 2, F2-1: a found answer writes nothing at or past scan buffer +0xC0, with and without game info
    for (int with_info = 0; with_info < 2; ++with_info) {
        Rig c;
        c.net.is_local = false;
        c.init();
        const uint32_t buf = 0x02283BC0;
        for (uint32_t i = 0xC0; i < 0x200; ++i) c.ram.w8(buf + i, 0xAA);   // the game's own memory after the buffer
        wmnet::Event be;
        be.kind = wmnet::EventKind::Beacon;
        wmnet::Beacon b;
        b.bss_epoch = 1;
        b.flags = 3;
        b.pparam.assign(64, 0);
        b.pparam[0x18] = 0xD2;
        b.pparam[0x32] = 7;
        const uint8_t pmac[6] = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
        std::memcpy(&b.pparam[0x38], pmac, 6);
        b.ginfo = {1, 0, 1, 0, 0, 7, 0, 0, 0x18, 0, 0, 3, 0x00, 0x01, 0x08, 0x00};
        if (with_info) {
            b.ginfo[10] = 0x70;
            for (int i = 0; i < 0x70; ++i) b.ginfo.push_back(uint8_t(i + 1));
        }
        be.rec = b;
        c.net.events.push_back(be);
        c.run(c.t + 10000);
        c.req(0x0A, {{4, buf}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
        c.run(c.t + 400000);
        CHECK(c.last_cb(0x0A) && c.last_cb(0x0A)->s8 == 5);
        CHECK(c.ram.r16(buf) == (with_info ? 0x60 : 0x28));
        bool intact = true;
        for (uint32_t i = 0xC0; i < 0x200; ++i) intact = intact && c.ram.r8(buf + i) == 0xAA;
        CHECK(intact);
        if (with_info) CHECK(c.ram.r8(buf + 0xBF) == 0x70);   // the record's last game-info byte at +0xBF
    }
}

void test_fix2_round_spacing_and_service() {
    // P2-5 fix 2, F2-2: rounds polled together reach the game 1 ms after the previous round's 0x0E / 13
    Rig c;
    child_in_mp(c);
    CHECK(!c.st.wants_service());   // nothing waiting: the service slices may stop
    c.net.events.push_back(child_round(1));
    c.net.events.push_back(child_round(2));
    CHECK(c.st.wants_service());    // events waiting in the client
    c.run(c.t + 200000);
    std::vector<const Seen*> r12, r13;
    for (auto& s : c.fifo.seen) {
        if (s.id == 0x0E && s.code == 12) r12.push_back(&s);
        if (s.id == 0x0E && s.code == 13) r13.push_back(&s);
    }
    CHECK(r12.size() == 2 && r13.size() == 2);
    if (r12.size() == 2 && r13.size() >= 1) CHECK(r12[1]->t == r13[0]->t + kRoundTime);
    CHECK(c.count(0x82) == 2);
    CHECK(!c.st.wants_service());
}

void test_fix3() {
    // F3-3: a child's first round after a 0x0E start goes into the second half of the receive buffer
    Rig c;
    child_in_mp(c);
    c.net.events.push_back(child_round(1));
    c.net.events.push_back(child_round(2));
    c.run(c.t + 200000);
    std::vector<uint32_t> halves;
    for (auto& x : c.fifo.seen)
        if (x.id == 0x0E && x.code == 12)
            halves.push_back(uint32_t(x.block[8] | (x.block[9] << 8) | (x.block[10] << 16) | (x.block[11] << 24)));
    CHECK(halves.size() == 2 && halves[0] == 0x02283720 + 0x140 && halves[1] == 0x02283720);
    // F3-2: the connect's state 3 stands at no injection: 2 at the immediate 0x0C, 8 at the connected one
    for (auto& x : c.fifo.seen)
        if (x.id == 0x0C) CHECK(x.state != kBusy);
    // F3-1: a parent's emulated time in the sleep follows the wall clock over one frame period
    Rig r;
    lobby_parent(r, 1);
    r.st.set_pace_hold(false);   // the wall-clock line alone (fix 3); fix 4 below
    const uint64_t f0 = (r.t / kFrame + 1) * kFrame;   // the next frame's start
    const uint64_t w0 = 5000000;
    CHECK(!r.st.parent_behind_wall(f0, w0));                    // at the start of the line: not behind
    CHECK(r.st.parent_behind_wall(f0 + 1000, w0 + 4179));       // a quarter frame of wall time later
    CHECK(!r.st.parent_behind_wall(f0 + kFrame / 4 + 10, w0 + 4179));
    CHECK(r.st.parent_behind_wall(f0 + kFrame / 2, w0 + 16000));
    // the next frame continues the line one period later (no new anchor at the late first call)
    CHECK(r.st.parent_behind_wall(f0 + kFrame, w0 + 16715 + 2000));
    CHECK(!r.st.parent_behind_wall(f0 + kFrame + kFrame / 4, w0 + 16715 + 2000));
    // a child never asks for wall-clock pacing
    CHECK(!c.st.parent_behind_wall(f0, w0 + 100000));
    // fix 4, F4-1: while a round waits for its replies no time is asked for; once they are in, full speed again
    Rig h;
    lobby_parent(h, 1);
    make_ready(h, 1);
    size_t n0 = h.net.rounds.size();
    while (h.net.rounds.size() == n0) h.run(h.t + kFrame / 8);
    CHECK(!h.st.parent_behind_wall(h.t, 9000000));
    CHECK(!h.st.wants_service());
    h.net.events.push_back(reply(1, 1, h.net.rounds.back().round, false));
    CHECK(h.st.wants_service());   // the reply waits in the client
    const uint64_t done0 = h.st.parent_rounds();
    h.run(h.t + kTick + 10);
    CHECK(h.st.parent_rounds() > done0 || h.st.wants_service());   // polled: completed, or completing
    h.run(h.t + 40000);
    // fix 7, F7-3: between rounds time is asked for only while the next slot lies before the 1/8-frame cap
    auto answer_all = [&](uint64_t until) {
        while (h.t < until) {
            h.run(std::min(h.t + 5000, until));
            if (!h.net.rounds.empty()) h.net.events.push_back(reply(1, 1, h.net.rounds.back().round, false));
        }
    };
    answer_all((h.t / kFrame + 1) * kFrame + 1000);   // just after a frame start: slot 0 is ahead
    int asked = 0;
    for (int i = 0; i < 40; ++i) { answer_all(h.t + kFrame / 40); if (h.st.parent_behind_wall(h.t, 9000000)) ++asked; }
    CHECK(asked > 0);   // the lobby's slots 0-2 lie before the cap
    h.req(0x23, {}, {{4, 3}, {8, 1}, {0xA, 1}});
    answer_all(h.t + 2 * kFrame);
    asked = 0;
    for (int i = 0; i < 80; ++i) { answer_all(h.t + kFrame / 40); if (h.st.parent_behind_wall(h.t, 9000000)) ++asked; }
    CHECK(asked == 0);  // frequency 1: slot 3 only, beyond the cap: no time asked in the sleep
}

// A model of the session's pacing (emu_session.cpp net_pace_frame / service_wm_net) around a parent: frames released
// every 16 715 µs of wall time, each frame's rest run at 2 ms per frame, then the sleep in 250 µs steps; while service_wanted()
// slices of 2 130 cycles up to a quarter frame per call, never past 1/8 frame before the frame end. The child answers
// each round 200 µs (wall) after it was sent. Returns the share of consecutive sends one slot apart and the median
// wall distance of sends (µs). `pace`: the wall-clock line of fix 3 on or off (off = the 0010 behaviour).
struct PaceResult { double one_slot, wall_gap_med, emu_wait_med; };
// `rtt`: the reply comes back 2 500 + (k × 937 mod 1 300) µs after a send when true (a local relay, §2.2 of fix 4),
// else 200 µs. `hold`: fix 4 (no wall-clock time while a round waits for its replies).
PaceResult pacing_model2(bool pace, bool hold, bool rtt, int frames) {
    Rig r;
    r.st.set_pace_hold(hold);
    lobby_parent(r, 1);
    make_ready(r, 1);
    const double frame_us = double(kFrame) * 1e6 / kHz;
    std::vector<std::pair<double, wmnet::Event>> later;   // (wall available, event)
    std::vector<double> send_wall;
    std::vector<uint64_t> send_emu;
    std::vector<double> emu_wait;
    int dbg = 0;
    uint64_t done_seen = r.st.parent_rounds();
    size_t seen_rounds = r.net.rounds.size();
    double wall = 1e6;
    auto deliver = [&] {
        for (auto it = later.begin(); it != later.end();)
            if (it->first <= wall) { r.net.events.push_back(it->second); it = later.erase(it); } else ++it;
    };
    auto note_sends = [&] {
        if (r.st.parent_rounds() > done_seen && !send_emu.empty()) {
            emu_wait.push_back(double(r.t - send_emu.back()));
            done_seen = r.st.parent_rounds();
            if (std::getenv("PACE_DEBUG") && hold && rtt && dbg < 12)
                std::printf("      done: send emu ph %llu, wall since send %.0f, now emu ph %llu wall %.0f\n",
                            (unsigned long long)(send_emu.back() % kFrame), wall - send_wall.back(),
                            (unsigned long long)(r.t % kFrame), wall), ++dbg;
        }
        while (r.net.rounds.size() > seen_rounds) {
            const auto& rd = r.net.rounds[seen_rounds++];
            send_wall.push_back(wall);
            send_emu.push_back(r.t);
            const double d = rtt ? 2500.0 + double((seen_rounds * 937) % 1300) : 200.0;   // 2.5-3.8 ms (fix 4 §2.2: 2 686 / 3 806 µs)
            later.push_back({wall + d, reply(1, 1, rd.round, true)});
        }
    };
    auto wanted = [&] {
        return r.st.wants_service() || (pace && r.st.parent_behind_wall(r.t, uint64_t(wall)));
    };
    uint64_t f = r.t / kFrame + 1;
    r.run(f * kFrame);
    const double w_start = wall;
    for (int k = 0; k < frames; ++k) {
        const double release = w_start + k * frame_us;
        wall = release;
        if (std::getenv("PACE_DEBUG") && hold && rtt && dbg < 12) std::printf("    release %.0f emu ph %llu\n", release, (unsigned long long)(r.t % kFrame));
        deliver();
        // the rest of frame f runs at once: a whole frame costs 2 ms of wall time, the rest its share of that
        const uint64_t rest = (f + 1) * kFrame - r.t;
        while (r.t < (f + 1) * kFrame) { r.run(std::min(r.t + 20000, (f + 1) * kFrame)); note_sends(); }
        wall = release + 2000.0 * double(rest) / double(kFrame);
        ++f;
        // the sleep until the next release
        while (wall + 250 < release + frame_us) {
            wall += 250;
            deliver();
            const uint64_t cap = (f + 1) * kFrame - kFrame / 8;
            const uint64_t limit = std::min(r.t + kFrame / 4, cap);
            while (r.t < limit && wanted()) { r.run(std::min(r.t + 2130, limit)); note_sends(); deliver(); }
        }
    }
    int one = 0, total = 0;
    int lost_by_slot[4] = {0, 0, 0, 0};
    for (size_t i = 1; i < send_emu.size(); ++i) {
        ++total;
        if (send_emu[i] - send_emu[i - 1] < 150000) ++one;
        else {
            const uint64_t ph = send_emu[i - 1] % kFrame;
            const int k = ph < 200000 ? 0 : ph < 340000 ? 1 : ph < 480000 ? 2 : 3;
            ++lost_by_slot[k];
        }
    }
    if (std::getenv("PACE_DEBUG"))
        std::printf("   pace=%d hold=%d rtt=%d: next slot lost after slot 0/1/2/3: %d %d %d %d of %d\n", pace, hold, rtt,
                    lost_by_slot[0], lost_by_slot[1], lost_by_slot[2], lost_by_slot[3], total);
    std::vector<double> gaps;
    for (size_t i = 1; i < send_wall.size(); ++i) gaps.push_back(send_wall[i] - send_wall[i - 1]);
    std::sort(emu_wait.begin(), emu_wait.end());
    std::sort(gaps.begin(), gaps.end());
    const double med = gaps.empty() ? 0 : gaps[gaps.size() / 2];
    return {total ? double(one) / total : 0.0, med, emu_wait.empty() ? 0.0 : emu_wait[emu_wait.size() / 2]};
}

std::pair<double, double> pacing_model(bool pace, int frames) {
    const PaceResult p = pacing_model2(pace, false, false, frames);
    return {p.one_slot, p.wall_gap_med};
}

void test_fix3_pacing() {
    const auto off = pacing_model(false, 120), on = pacing_model(true, 120);
    std::printf("pacing model (120 frames): one-slot gaps %.0f %% (0010) -> %.0f %% (fix 3); median wall gap of sends "
                "%.0f us -> %.0f us (a slot is 4 179 us)\n", 100 * off.first, 100 * on.first, off.second, on.second);
    CHECK(on.first > 0.9);
    CHECK(on.second > 3500 && on.second < 5000);
    // fix 4: replies that come back 2.5-3.8 ms after the send (wall)
    const PaceResult a = pacing_model2(false, false, true, 120), b = pacing_model2(true, false, true, 120),
                     c = pacing_model2(true, true, true, 120);
    std::printf("pacing model, 2.5-3.8 ms round trip: one-slot gaps %.0f %% / %.0f %% / %.0f %% (0010 / fix 3 / fix 4); "
                "send -> completion, emulated cycles (median) %.0f / %.0f / %.0f\n", 100 * a.one_slot, 100 * b.one_slot,
                100 * c.one_slot, a.emu_wait_med, b.emu_wait_med, c.emu_wait_med);
    CHECK(c.one_slot > 0.9);
    CHECK(c.one_slot > b.one_slot);
    CHECK(c.emu_wait_med < 40000);   // the reference: 213 µs (7 150 cycles) of emulated time; the minimum here is 33 513
}

void test_fix5() {
    // F5-1: a reset of a running parent with two children: one 0x08 / 26 (0xF001) per child at status 7, then 0x01 at 2
    Rig r;
    lobby_parent(r, 2);
    make_ready(r, 2);
    const size_t n0 = r.fifo.seen.size();
    r.req(0x01);
    r.run(r.t + 20000);
    std::vector<const Seen*> after(r.fifo.seen.size() - n0);
    for (size_t i = n0; i < r.fifo.seen.size(); ++i) after[i - n0] = &r.fifo.seen[i];
    std::vector<const Seen*> dep;
    const Seen* rst = nullptr;
    for (auto* x : after) {
        if (x->id == 0x08 && x->s8 == 26) dep.push_back(x);
        if (x->id == 0x01) rst = x;
    }
    CHECK(dep.size() == 2);
    for (auto* x : dep) CHECK(x->state == kParent && (x->block[0x12] | (x->block[0x13] << 8)) == 0xF001);
    CHECK(dep.size() == 2 && dep[0]->block[0x10] == 1 && dep[1]->block[0x10] == 2);
    CHECK(rst && rst->state == kIdle && (dep.empty() || rst->t > dep.back()->t));
    // without children left (the room start): no departure indication
    Rig q;
    lobby_parent(q, 0);
    const size_t m0 = q.fifo.seen.size();
    q.req(0x01);
    q.run(q.t + 20000);
    size_t d26 = 0;
    for (size_t i = m0; i < q.fifo.seen.size(); ++i) if (q.fifo.seen[i].id == 0x08 && q.fifo.seen[i].s8 == 26) ++d26;
    CHECK(d26 == 0 && q.last_cb(0x01) && q.last_cb(0x01)->state == kIdle);
    // F5-2: after the parent's disconnect, the next scan does not report that parent from the old beacon
    Rig c;
    child_in_mp(c);
    wmnet::Event be;   // a beacon heard while associated (fresh again)
    be.kind = wmnet::EventKind::Beacon;
    wmnet::Beacon b;
    b.bss_epoch = 1;
    b.version = 9;
    b.flags = 1;
    b.pparam.assign(64, 0);
    b.pparam[0x16] = 1;
    b.pparam[0x18] = 0xD2;
    b.pparam[0x32] = 7;
    const uint8_t pmac[6] = {0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20};
    std::memcpy(&b.pparam[0x38], pmac, 6);
    b.ginfo.assign(16, 0);
    be.rec = b;
    c.net.events.push_back(be);
    c.run(c.t + 20000);
    wmnet::Event da;
    da.kind = wmnet::EventKind::Disassoc;
    wmnet::Disassoc d;
    d.bss_epoch = 1;
    d.assoc_epoch = 5;
    d.aid = 1;
    d.reason = 3;
    da.rec = d;
    c.net.events.push_back(da);
    c.run(c.t + 20000);
    CHECK(c.last_cb(0x0C) && c.last_cb(0x0C)->s8 == 9);
    c.req(0x01);
    c.run(c.t + 5000);
    c.req(0x0A, {{4, 0x02283BC0}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + 400000);
    CHECK(c.last_cb(0x0A) && c.last_cb(0x0A)->s8 == 4);
    c.net.events.push_back(be);   // a beacon heard after the disconnect may report it again
    c.run(c.t + 20000);
    c.req(0x0A, {{4, 0x02283BC0}}, {{2, 7}, {8, 0x0A}, {0xA, 0xFFFF}, {0xC, 0xFFFF}, {0xE, 0xFFFF}});
    c.run(c.t + 400000);
    CHECK(c.last_cb(0x0A) && c.last_cb(0x0A)->s8 == 5);
}

void test_fix6() {
    // F6-1 / F6-2: the parent lost (MP lifetime, 0x8001): the waiting port send completes first (0x81, result 0, status
    // 10), then the 0x0C / 9 with the status word at 2
    Rig c;
    child_in_mp(c);
    c.req(0x1D, {{4, 0xFFFF}, {8, 0x28}, {0xC, 5}, {0x10, 0x28}});
    c.run(c.t + 5000);
    c.req(0x0F, {{4, 0x02283BA0}, {0x18, 0x0201C980}}, {{8, 8}, {0xC, 0xFFFF}, {0x10, 1}, {0x14, 3}});
    c.run(c.t + 5000);
    const size_t n0 = c.fifo.seen.size();
    c.run(c.t + ms_cycles(4200));
    const Seen* s81 = nullptr;
    const Seen* s0c = nullptr;
    for (size_t i = n0; i < c.fifo.seen.size(); ++i) {
        const Seen& x = c.fifo.seen[i];
        if (x.id == 0x81 && !s81) s81 = &x;
        if (x.id == 0x0C && x.s8 == 9) s0c = &x;
    }
    CHECK(s81 && s81->result == 0 && s81->state == kChildMp);
    CHECK(s0c && s0c->state == kIdle && (s0c->block[0xC] | (s0c->block[0xD] << 8)) == 0x8001);
    CHECK(s81 && s0c && s81->t < s0c->t);
    // the host's own reset (reason 3) keeps 10 -> 3 at the indication
    Rig d;
    child_in_mp(d);
    wmnet::Event da;
    da.kind = wmnet::EventKind::Disassoc;
    wmnet::Disassoc dis;
    dis.bss_epoch = 1;
    dis.assoc_epoch = 5;
    dis.aid = 1;
    dis.reason = 3;
    da.rec = dis;
    d.net.events.push_back(da);
    d.run(d.t + 20000);
    CHECK(d.last_cb(0x0C) && d.last_cb(0x0C)->s8 == 9 && d.last_cb(0x0C)->state == kBusy);
}

void test_fix7_epoch() {
    // F7-2: the bss epoch keeps counting across the game's 0x01 / 0x02 / 0x00 (a new room after a finished game)
    Rig r;
    r.net.is_local = false;
    std::vector<uint32_t> epochs;
    for (int cycle = 0; cycle < 2; ++cycle) {
        r.init();
        for (int p = 0; p < 2; ++p) {
            write_block(r.ram, 0x02286000, 0x100, 8, 1, 1);
            r.req(0x07, {{4, 0x02286000}});
            r.run(r.t + 5000);
            r.req(0x08);
            r.run(r.t + 5000);
            r.req(0x01);
            r.run(r.t + 5000);
        }
        r.req(0x02);
        r.run(r.t + 5000);
    }
    epochs = r.net.started;
    CHECK((epochs == std::vector<uint32_t>{1, 2, 3, 4}));
    CHECK(r.net.rounds.empty());
}

void test_fix8() {
    // F8-1: a new child is waited for as long as the round trip to it, not the host's own (0.1 ms here, 150 ms to the child)
    Rig r;
    r.net.srtt = 100;
    wmnet::Event st;
    st.kind = wmnet::EventKind::Stats;
    wmnet::StatsRecord rec;
    wmnet::StatsEntry e0, e1;
    e0.slot = 0;
    e0.rtt_us = 100;
    e1.slot = 1;
    e1.rtt_us = 150000;
    rec.entries = {e0, e1};
    st.rec = rec;
    lobby_parent(r, 1);   // the child of slot 1, never answered
    r.net.events.push_back(st);
    while (r.net.rounds.empty()) r.run(r.t + kFrame / 8);
    const uint32_t rn = r.net.rounds.back().round;
    r.run(r.t + ms_cycles(150));   // longer than 2 x 0.1 ms + 20 ms
    CHECK(r.st.parent_rounds() == 0 && r.net.rounds.size() == 1);
    r.net.events.push_back(reply(1, 1, rn, true));   // the child's first reply, about 150 ms later
    r.run(r.t + 40000);
    CHECK(r.st.parent_rounds() == 1);
    // and without any reply the child is given up after 2 x (0.1 + 150) ms + 20 ms
    Rig q;
    q.net.srtt = 100;
    lobby_parent(q, 1);
    q.net.events.push_back(st);
    while (q.net.rounds.empty()) q.run(q.t + kFrame / 8);
    q.run(q.t + ms_cycles(250));
    CHECK(q.st.parent_rounds() == 0);
    q.run(q.t + ms_cycles(150));
    CHECK(q.st.parent_rounds() >= 1);
}

void test_fix9() {
    // F9-1: a port-14 send that first goes out before the new child answers goes out again (same number) until the child
    // has it; one 0x81, result 0
    Rig r;
    lobby_parent(r, 1);   // the child has never answered
    r.req(0x0F, {{4, 0x02287E00}, {0x18, 0x02019300}}, {{8, 8}, {0xC, 2}, {0x10, 14}, {0x14, 3}});
    while (r.net.rounds.empty()) r.run(r.t + kFrame / 8);
    r.run(r.t + ms_cycles(300));   // no reply: the round is given up (250 ms), the send stays
    CHECK(r.count(0x81) == 0);
    for (int i = 0; i < 6; ++i) {   // the child now runs MP and answers every round
        const size_t n = r.net.rounds.size();
        while (r.net.rounds.size() == n) r.run(r.t + kFrame / 8);
        r.net.events.push_back(reply(1, 1, r.net.rounds.back().round, false));
        r.run(r.t + 40000);
    }
    CHECK(r.count(0x81) == 1);
    CHECK(r.last_cb(0x81) && r.last_cb(0x81)->result == 0);
    int with_item = 0, to_child = 0;
    bool same_seq = true;
    for (auto& rd : r.net.rounds) {
        std::vector<FrameItem> items;
        if (!frame_parse(rd.pkts[0].data, &items) || items.empty()) continue;
        ++with_item;
        same_seq = same_seq && items[0].port == 14 && items[0].seq == 1;
        if (items[0].dest & 2) ++to_child;
    }
    CHECK(with_item >= 2 && same_seq && to_child >= 1);
}

}  // namespace

int main() {
    test_dispatcher_and_mailbox();
    test_mailbox_priority();
    test_states_host_and_client();
    test_round_engine();
    test_party_round_and_ready();
    test_frame_codec();
    test_parent_lifetime();
    test_child_hold_after_final_close();
    test_child_beacon_loss_and_lifetime();
    test_fix1_done_mark_and_half();
    test_fix2_scan_buffer_end();
    test_fix2_round_spacing_and_service();
    test_fix3();
    test_fix3_pacing();
    test_fix5();
    test_fix6();
    test_fix7_epoch();
    test_fix8();
    test_fix9();
    std::printf("station_tests: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
