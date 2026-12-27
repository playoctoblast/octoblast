// share_core_test.cpp -- unit tests of the clean share layer (P2-3), without ROM or emulator: a fake guest memory, a
// scripted wmnet::LocalPeer behind a real wmnet::Client (Config::local).
//
//   the session text range refusals (D-SEEDRANGE): each field out of range is refused with an error, nothing changes
//   the session text round trip: save, begin, save again at a later mark, begin again
//   the set order and the eight counters on scripted relay input; the set copy, the results and the charges
#include "share_core.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace blt2_clean;

namespace {

int g_fail = 0, g_pass = 0;
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (cond) ++g_pass;                                                               \
        else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)
#define CHECK_EQ(a, b)                                                                                     \
    do {                                                                                                   \
        const long long va_ = (long long)(a), vb_ = (long long)(b);                                        \
        if (va_ == vb_) ++g_pass;                                                                          \
        else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, va_, vb_); } \
    } while (0)

class FakeMemory final : public ShareMemory {
public:
    std::vector<uint8_t> ram = std::vector<uint8_t>(0x400000, 0xEE);
    uint8_t read8(uint32_t a) override { return ram[a & 0x3FFFFF]; }
    void write8(uint32_t a, uint8_t v) override { ram[a & 0x3FFFFF] = v; }
    void write16(uint32_t a, uint16_t v) override { write8(a, uint8_t(v)); write8(a + 1, uint8_t(v >> 8)); }
    void write32(uint32_t a, uint32_t v) override { write16(a, uint16_t(v)); write16(a + 2, uint16_t(v >> 16)); }
    uint16_t rd16(uint32_t a) { return uint16_t(read8(a) | read8(a + 1) << 8); }
    void put(uint32_t a, const std::vector<uint8_t>& b) { for (size_t i = 0; i < b.size(); ++i) write8(a + uint32_t(i), b[i]); }
    std::vector<uint8_t> get(uint32_t a, size_t n) { std::vector<uint8_t> b(n); for (size_t i = 0; i < n; ++i) b[i] = read8(a + uint32_t(i)); return b; }
};

struct Push {
    uint32_t epoch;
    uint64_t index;
    std::vector<uint8_t> data;
};

// Hands out the sets a test queues; records what the layer sends.
class ScriptPeer final : public wmnet::LocalPeer {
public:
    std::deque<wmnet::DsSet> sets;
    std::vector<wmnet::DsOpen> opens;
    std::vector<wmnet::DsClose> closes;
    std::vector<Push> pushes;
    std::function<void(const Push&)> on_push;   // e.g. a lockstep relay that composes the next set
    size_t takes = 0;

    void start(const wmnet::Config&) override {}
    void stop() override {}
    uint64_t now_us() const override { return 0; }
    bool parent_state(const wmnet::ParentState&) override { return true; }
    bool publish_beacon(const wmnet::Beacon&) override { return true; }
    void withdraw_beacon() override {}
    bool assoc_respond(const wmnet::AssocResp&) override { return true; }
    bool send_round(const wmnet::WmRound&) override { return true; }
    bool disassoc(const wmnet::Disassoc&) override { return true; }
    void frame() override {}
    bool ds_open(const wmnet::DsOpen& d) override { opens.push_back(d); return true; }
    bool ds_close(const wmnet::DsClose& d) override { closes.push_back(d); return true; }
    bool ds_push_input(uint32_t e, uint64_t i, std::vector<uint8_t> data) override {
        pushes.push_back({e, i, data});
        if (on_push) on_push(pushes.back());
        return true;
    }
    bool ds_take_set(wmnet::DsSet* out) override {
        if (sets.empty()) return false;
        *out = std::move(sets.front());
        sets.pop_front();
        ++takes;
        return true;
    }
    bool poll_event(wmnet::Event*) override { return false; }
    size_t pending_events() const override { return 0; }
    std::string stats_json() const override { return "{}"; }
};

struct Rig {
    std::shared_ptr<ScriptPeer> peer = std::make_shared<ScriptPeer>();
    wmnet::Client client;
    Rig() {
        wmnet::Config cfg;
        cfg.local = peer;
        std::string e;
        if (!client.start(cfg, &e)) { std::fprintf(stderr, "client start: %s\n", e.c_str()); std::abort(); }
    }
};

constexpr uint32_t kInfo = 0x02286B40, kSend = 0x022875E0, kSetBuf = 0x02287380, kSp = 0x027E3EF8;
constexpr uint16_t kDl = 32;

std::vector<uint8_t> rec(uint8_t tag, uint32_t i) {   // a 32-byte record: tag, input index
    std::vector<uint8_t> r(kDl, 0);
    r[0] = tag;
    std::memcpy(r.data() + 4, &i, 4);
    r[31] = uint8_t(0x5A ^ tag);
    return r;
}
wmnet::DsSet mkset(uint32_t epoch, uint32_t n, uint16_t recv, const std::vector<std::vector<uint8_t>>& recs) {
    wmnet::DsSet s;
    s.ds_epoch = epoch;
    s.n = n;
    s.recv_bitmap = recv;
    s.data_len = kDl;
    for (const auto& r : recs) s.data.insert(s.data.end(), r.begin(), r.end());
    return s;
}
wmnet::DsOpen mkopen(uint32_t epoch, uint8_t aid, uint8_t l, uint32_t k, uint32_t j) {
    wmnet::DsOpen o;
    o.ds_epoch = epoch;
    o.bss_epoch = 2;
    o.port = 15;
    o.aid = aid;
    o.aid_bitmap = 0x00FF;
    o.data_len = kDl;
    o.l = l;
    o.k = k;
    o.j = j;
    return o;
}
ShareCall start_call(uint64_t f) { ShareCall c; c.r0 = kInfo; c.r1 = 15; c.r2 = 0x00FF; c.r3 = kDl; c.sp = kSp; c.frame = f; return c; }
ShareCall step_call(uint64_t f) { ShareCall c; c.r0 = kInfo; c.r1 = kSend; c.r2 = kSetBuf; c.frame = f; return c; }

// ── the set order, the copy, the results and the counters ───────────────────────────────────────────────────────────
void test_live_parent() {
    Rig rig;
    FakeMemory mem;
    ShareCore core;
    CHECK_EQ(core.counters().ds_epoch, 0);
    CHECK_EQ(core.counters().L, 0);
    CHECK(core.session_save().empty());
    // Step before any Start: no session
    ShareResult r = core.step(step_call(1), mem, &rig.client);
    CHECK_EQ(r.r0, kShareNoSession);
    CHECK_EQ(r.cycles, 120);
    CHECK_EQ(core.counters().stall_frames, 1);

    core.note_station(true, 0, 2);
    r = core.start(start_call(10), mem, &rig.client);
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(r.cycles, 2400);
    CHECK_EQ(mem.rd16(kInfo + 0x810), kDl);
    CHECK_EQ(rig.peer->opens.size(), 1);
    const uint32_t E = rig.peer->opens[0].ds_epoch;
    CHECK(E != 0);
    CHECK_EQ(rig.peer->opens[0].aid, 0);
    CHECK_EQ(rig.peer->opens[0].bss_epoch, 2);
    CHECK_EQ(rig.peer->opens[0].port, 15);
    CHECK_EQ(rig.peer->opens[0].aid_bitmap, 0x00FF);
    CHECK_EQ(rig.peer->opens[0].data_len, kDl);
    CHECK_EQ(rig.peer->opens[0].l + rig.peer->opens[0].k + rig.peer->opens[0].j, 0);

    // the relay's open: L 2, K 0, J 2; two empty lead-in sets
    core.note_relay_open(mkopen(E, 0, 2, 0, 2));
    CHECK_EQ(core.counters().ds_epoch, E);
    CHECK_EQ(core.counters().L, 2);
    rig.peer->sets.push_back(mkset(E, 0, 0, {}));
    rig.peer->sets.push_back(mkset(E, 1, 0, {}));
    // a lockstep relay with one child (aid 1): input i of either station lands in set 2 + i
    rig.peer->on_push = [&](const Push& p) {
        rig.peer->sets.push_back(mkset(E, uint32_t(2 + p.index), 0x0003, {p.data, rec(0xC1, uint32_t(p.index))}));
    };
    uint64_t frame = 20;
    for (uint32_t i = 0; i < 6; ++i) {
        mem.put(kSend, rec(0xA0, i));
        r = core.step(step_call(frame++), mem, &rig.client);
        CHECK_EQ(r.r0, 0);
        CHECK_EQ(r.cycles, 1400);
        CHECK_EQ(rig.peer->pushes.back().index, i);
        CHECK_EQ(rig.peer->pushes.back().epoch, E);
        CHECK(rig.peer->pushes.back().data == rec(0xA0, i));
        CHECK_EQ(core.next_n(), i + 1);
        if (i < 2) {   // an empty lead-in set: header 0x0001, nothing received, every slot zero
            CHECK_EQ(mem.rd16(kSetBuf), 0x0001);
            CHECK_EQ(mem.rd16(kSetBuf + 2), 0);
            CHECK(mem.get(kSetBuf + 4, 0x100) == std::vector<uint8_t>(0x100, 0));
        } else {       // set i: own input i - 2 in slot 0, the child's in slot 1, slots 2..7 zero
            CHECK_EQ(mem.rd16(kSetBuf), 0x00FF);
            CHECK_EQ(mem.rd16(kSetBuf + 2), 0x0003);
            CHECK(mem.get(kSetBuf + 4, kDl) == rec(0xA0, i - 2));
            CHECK(mem.get(kSetBuf + 4 + kDl, kDl) == rec(0xC1, i - 2));
            CHECK(mem.get(kSetBuf + 4 + 2 * kDl, 6 * kDl) == std::vector<uint8_t>(6 * kDl, 0));
        }
        CHECK_EQ(mem.read8(kSetBuf + 0x104), 0xEE);   // nothing past the eight slots
    }
    // the first Step took both lead-in sets, every later one a single set
    CHECK_EQ(core.counters().sets_rx, 7);
    CHECK_EQ(core.counters().sets_consumed, 6);
    CHECK_EQ(core.queued(), 1);
    CHECK_EQ(core.counters().own_lag_bad, 0);
    CHECK_EQ(core.counters().sets_stale, 0);
    CHECK_EQ(core.counters().stall_frames, 1);

    // a duplicate and an old-epoch set are stale; an empty client means result 5 once the queue is empty
    rig.peer->on_push = nullptr;
    rig.peer->sets.clear();   // the set the last push composed (7) never arrives; the test sends its own below
    rig.peer->sets.push_back(mkset(E, 6, 0x0003, {rec(0xA0, 4), rec(0xC1, 4)}));   // duplicate of queued set 6
    rig.peer->sets.push_back(mkset(E - 1, 7, 0x0003, {rec(0xA0, 5), rec(0xC1, 5)}));
    mem.put(kSend, rec(0xA0, 6));
    r = core.step(step_call(frame++), mem, &rig.client);   // consumes the queued set 6
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(core.counters().sets_stale, 2);
    CHECK_EQ(core.counters().sets_rx, 9);
    r = core.step(step_call(frame), mem, &rig.client);
    CHECK_EQ(r.r0, kShareNoSet);
    CHECK_EQ(r.cycles, 120);
    const std::vector<uint8_t> before = mem.get(kSetBuf, 0x104);
    r = core.step(step_call(frame++), mem, &rig.client);   // a second stall in the same frame: counted once
    CHECK(mem.get(kSetBuf, 0x104) == before);
    CHECK_EQ(core.counters().stall_frames, 2);
    CHECK_EQ(rig.peer->pushes.size(), 7);   // a Step that returns 5 pushes nothing

    // a late-fill substitute in this station's slot: own_lag_bad; then the set arrives in the same frame as a stall
    rig.peer->sets.push_back(mkset(E, 7, 0x0003, {rec(0x77, 5), rec(0xC1, 5)}));
    r = core.step(step_call(frame - 1), mem, &rig.client);   // the stalled frame consumes after all
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(core.counters().stall_frames, 1);
    CHECK_EQ(core.counters().own_lag_bad, 1);
    // a set lacking this station's record counts too
    rig.peer->sets.push_back(mkset(E, 8, 0x0002, {rec(0xC1, 6)}));
    r = core.step(step_call(frame++), mem, &rig.client);
    CHECK_EQ(core.counters().own_lag_bad, 2);
    CHECK_EQ(mem.rd16(kSetBuf + 2), 0x0002);
    CHECK(mem.get(kSetBuf + 4, kDl) == std::vector<uint8_t>(kDl, 0));
    CHECK(mem.get(kSetBuf + 4 + kDl, kDl) == rec(0xC1, 6));
    // the session's identity: queued = rx - consumed - stale - dropped
    const auto& c = core.counters();
    CHECK_EQ(c.sets_rx - c.sets_consumed - c.sets_stale - c.sets_dropped_full, (long long)core.queued());
    CHECK_EQ(c.sets_consumed, 9);

    // a newer relay session (host move): new epoch, K 3, J 6; counters cumulative
    const uint32_t E2 = E + 7;
    core.note_relay_open(mkopen(E2, 0, 3, 3, 6));
    CHECK_EQ(core.counters().ds_epoch, E2);
    CHECK_EQ(core.counters().L, 3);
    CHECK_EQ(core.next_n(), 3);
    rig.peer->sets.push_back(mkset(E, 9, 0x0003, {rec(0xA0, 7), rec(0xC1, 7)}));   // the old session: stale
    rig.peer->sets.push_back(mkset(E2, 3, 0x0002, {rec(0xC1, 0)}));
    mem.put(kSend, rec(0xB0, 0));
    r = core.step(step_call(frame++), mem, &rig.client);
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(rig.peer->pushes.back().epoch, E2);
    CHECK_EQ(rig.peer->pushes.back().index, 0);
    CHECK_EQ(core.counters().sets_stale, 3);
    CHECK_EQ(core.counters().sets_consumed, 10);

    // End: a close to the relay, the binding dropped
    r = core.end(step_call(frame), mem, &rig.client);
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(rig.peer->closes.size(), 1);
    CHECK_EQ(rig.peer->closes[0].ds_epoch, E2);
    CHECK(core.session_save().empty());
}

// a child: the relay's open arrives before its Start; its ds_open carries that epoch and its own aid
void test_live_child() {
    Rig rig;
    FakeMemory mem;
    ShareCore core;
    core.note_station(false, 1, 0);
    const uint32_t E = 1795652449u;
    core.note_relay_open(mkopen(E, 1, 2, 2, 4));
    // sets from K on may already be waiting
    rig.peer->sets.push_back(mkset(E, 2, 0x0001, {rec(0xA0, 0)}));
    rig.peer->sets.push_back(mkset(E, 3, 0x0001, {rec(0xA0, 1)}));
    ShareResult r = core.start(start_call(5), mem, &rig.client);
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(rig.peer->opens[0].ds_epoch, E);
    CHECK_EQ(rig.peer->opens[0].aid, 1);
    CHECK_EQ(rig.peer->opens[0].bss_epoch, 0);
    mem.put(kSend, rec(0xC1, 0));
    r = core.step(step_call(6), mem, &rig.client);
    CHECK_EQ(r.r0, 0);
    CHECK_EQ(mem.rd16(kSetBuf), 0x00FF);   // a non-empty lead-in set: the Start's bitmap
    CHECK_EQ(rig.peer->pushes[0].index, 0);   // input n - K
    CHECK_EQ(core.counters().sets_rx, 2);
    CHECK_EQ(core.next_n(), 3);
    // set 4 carries this station's input 0 (J + 0)
    rig.peer->sets.push_back(mkset(E, 4, 0x0003, {rec(0xA0, 2), rec(0xC1, 0)}));
    r = core.step(step_call(7), mem, &rig.client);
    r = core.step(step_call(8), mem, &rig.client);
    CHECK_EQ(core.next_n(), 5);
    CHECK_EQ(core.counters().own_lag_bad, 0);
}

// without layer A's hand-off (question 01): the binding follows the sets
void test_no_handoff() {
    Rig rig;
    FakeMemory mem;
    ShareCore core;
    core.start(start_call(1), mem, &rig.client);
    const uint32_t E = rig.peer->opens[0].ds_epoch;
    rig.peer->sets.push_back(mkset(E, 0, 0, {}));
    rig.peer->sets.push_back(mkset(E, 1, 0, {}));
    rig.peer->sets.push_back(mkset(E, 2, 0x0001, {rec(0xA0, 0)}));
    for (int i = 0; i < 3; ++i) CHECK_EQ(core.step(step_call(2 + i), mem, &rig.client).r0, 0);
    CHECK_EQ(core.counters().ds_epoch, E);
    CHECK_EQ(core.counters().L, 2);
    CHECK_EQ(core.binding().j, 2);
    CHECK_EQ(core.next_n(), 3);
}

// ── session text ────────────────────────────────────────────────────────────────────────────────────────────────────
std::string text_with(const std::string& base, const std::string& key, const std::string& val) {
    std::string out;
    size_t p = 0;
    bool done = false;
    while (p < base.size()) {
        size_t e = base.find('\n', p);
        std::string line = base.substr(p, e - p);
        if (line.compare(0, key.size() + 1, key + " ") == 0 && !done) {
            line = val == "<drop>" ? std::string() : key + " " + val;
            done = true;
        }
        if (!line.empty()) out += line + "\n";
        p = e == std::string::npos ? base.size() : e + 1;
    }
    return out;
}

void test_seedrange() {
    Rig rig, rig2;
    FakeMemory mem;
    ShareCore core;
    core.note_station(true, 0, 2);
    core.start(start_call(1), mem, &rig.client);
    const uint32_t E = rig.peer->opens[0].ds_epoch;
    core.note_relay_open(mkopen(E, 0, 2, 0, 2));
    rig.peer->sets.push_back(mkset(E, 0, 0, {}));
    rig.peer->sets.push_back(mkset(E, 1, 0, {}));
    core.step(step_call(2), mem, &rig.client);
    const std::string good = core.session_save();
    CHECK(good.rfind("blt2-layerc-session 1\n", 0) == 0);
    CHECK(good.find("\nnext_n 1\n") != std::string::npos);
    CHECK(good.find("\nbind_epoch " + std::to_string(E) + "\n") != std::string::npos);

    struct Bad { const char* key; const char* val; };
    const Bad bads[] = {
        {"bind_aid", "16"}, {"bind_aid", "4294967296"}, {"bind_aid", "-1"}, {"bind_aid", "1x"}, {"bind_aid", "<drop>"},
        {"bind_port", "16"}, {"bind_port", "99999999999"},
        {"bind_aid_bitmap", "0"}, {"bind_aid_bitmap", "65536"}, {"bind_aid_bitmap", "254"},   // 254: own bit 0 missing
        {"bind_data_len", "0"}, {"bind_data_len", "509"}, {"bind_data_len", ""},
        {"set_bytes", "264"}, {"set_bytes", "513"}, {"set_bytes", "0"},
        {"bind_epoch", "0"}, {"next_n", "<drop>"}, {"first_k", "5"}, {"lag", "17"},
    };
    const std::string stats0 = core.stats_json(), save0 = core.session_save();
    for (const Bad& b : bads) {
        std::string err;
        const std::string t = text_with(good, b.key, b.val);
        const bool ok = core.replay_begin(t, &rig2.client, &err);
        CHECK(!ok);
        CHECK(!err.empty());
        if (ok || err.empty()) std::fprintf(stderr, "  (field %s = %s)\n", b.key, b.val);
        CHECK(core.session_save() == save0);   // nothing changed
        CHECK(!core.playback());
    }
    // a station range the bitmap allows but the set length does not: bitmap 0xFFFF with 32-byte records is 0x204 bytes
    {
        std::string t = text_with(good, "bind_aid_bitmap", "65535");
        t = text_with(t, "set_bytes", "516");
        std::string err;
        CHECK(!core.replay_begin(t, &rig2.client, &err));
        CHECK(err.find("set_bytes") != std::string::npos);
    }
    // whole-text refusals
    std::string err;
    CHECK(!core.replay_begin("", &rig2.client, &err));
    CHECK(!core.replay_begin("blt2-layerc-session 2\n" + good.substr(good.find('\n') + 1), &rig2.client, &err));
    CHECK(!core.replay_begin(good + "next_n 1\n", &rig2.client, &err));   // repeated key
    CHECK(!core.replay_begin(good + std::string(70000, '#'), &rig2.client, &err));
    CHECK(!core.replay_begin(good, nullptr, &err));
    CHECK(core.session_save() == save0);
    // the counters did not move either (only the refusal count of the free-form part)
    const std::string stats1 = core.stats_json();
    CHECK(stats1.substr(0, stats1.find("\"next_n\"")) == stats0.substr(0, stats0.find("\"next_n\"")));
    // and the good text is accepted, with unknown keys ignored
    CHECK(core.replay_begin(good + "comment hello\n", &rig2.client, &err));
}

// save, begin, save again at a later mark, begin again (the index jumps of a replay)
void test_round_trip() {
    // a recorded session: epoch E, L 2, sets 0..19, two stations
    const uint32_t E = 1795650965u;
    std::vector<wmnet::DsSet> recorded;
    for (uint32_t n = 0; n < 20; ++n)
        recorded.push_back(n < 2 ? mkset(E, n, 0, {}) : mkset(E, n, 0x0003, {rec(0xA0, n - 2), rec(0xC1, n - 2)}));

    Rig live;
    FakeMemory mem;
    ShareCore core;
    core.note_station(true, 0, 2);
    // the parent's Start picks its own epoch; the recorded sets carry the relay's: bind through the open
    core.start(start_call(1), mem, &live.client);
    core.note_relay_open(mkopen(E, 0, 2, 0, 2));
    for (const auto& s : recorded) live.peer->sets.push_back(s);
    std::string at5, at12;
    std::vector<std::vector<uint8_t>> bufs(20);
    for (uint32_t f = 0; f < 15; ++f) {
        CHECK_EQ(core.step(step_call(10 + f), mem, &live.client).r0, 0);
        bufs[f] = mem.get(kSetBuf, 0x104);
        if (f == 5) at5 = core.session_save();     // the frame end whose last consumed set is 5
        if (f == 12) at12 = core.session_save();
    }
    CHECK(at5.find("\nnext_n 6\n") != std::string::npos);
    CHECK(at12.find("\nnext_n 13\n") != std::string::npos);
    CHECK(at5.find("\nbind_epoch 1795650965\n") != std::string::npos);

    // playback from the mark of set 5: a replay peer serves sets 6.. of epoch E
    auto play_from = [&](const std::string& text, uint32_t from, uint32_t until, ShareCore& c, FakeMemory& m) {
        Rig rp;
        for (uint32_t n = from; n < 20; ++n) rp.peer->sets.push_back(recorded[n]);
        std::string err;
        CHECK(c.replay_begin(text, &rp.client, &err));
        CHECK(c.playback());
        CHECK_EQ(c.next_n(), from);
        for (uint32_t n = from; n <= until; ++n) {
            CHECK_EQ(c.step(step_call(100 + n), m, &rp.client).r0, 0);
            CHECK(m.get(kSetBuf, 0x104) == bufs[n]);   // the same bytes the live run gave the game
            CHECK_EQ(rp.peer->pushes.back().index, n);   // one push per consumed set (the replay peer's pacing)
        }
        std::string s = c.session_save();
        c.replay_end();   // the next play_from begins a fresh client; end the old one's use first
        return s;
    };
    ShareCore p;   // a fresh process
    FakeMemory pm;
    const std::string at9 = play_from(at5, 6, 9, p, pm);
    CHECK(at9.find("\nnext_n 10\n") != std::string::npos);
    CHECK(at9.find("\nbind_epoch 1795650965\n") != std::string::npos);
    // jump forward with the later mark, then back with the first one, then with the text saved during playback
    play_from(at12, 13, 14, p, pm);
    play_from(at5, 6, 7, p, pm);
    play_from(at9, 10, 12, p, pm);
    CHECK_EQ(p.counters().sets_consumed, 4 + 2 + 2 + 3);
    CHECK(p.session_save().empty());   // after replay_end
    // the live layer's own text is still valid and unchanged by the others
    CHECK(core.session_save().find("\nnext_n 15\n") != std::string::npos);
}

// [DURUM-CEKIRDEK] live_attach: another station's state (its session text at an earlier set) loaded into this live child
void test_live_attach() {
    const uint32_t E = 1795652449u;
    auto set_n = [&](uint32_t n) { return mkset(E, n, 0x0003, {rec(0xA0, n), rec(0xC1, n)}); };
    // the host's text at the end of the frame that consumed set 5 (a parent of the same session)
    std::string host_text;
    {
        Rig hr;
        FakeMemory hm;
        ShareCore host;
        host.note_station(true, 0, 2);
        host.start(start_call(1), hm, &hr.client);
        host.note_relay_open(mkopen(E, 0, 2, 0, 2));
        for (uint32_t n = 0; n < 8; ++n) hr.peer->sets.push_back(n < 2 ? mkset(E, n, 0, {}) : set_n(n));
        for (uint32_t f = 0; f < 6; ++f) host.step(step_call(10 + f), hm, &hr.client);
        host_text = host.session_save();
        CHECK(host_text.find("\nnext_n 6\n") != std::string::npos);
    }
    Rig rig;
    FakeMemory mem;
    ShareCore core;
    core.note_station(false, 1, 0);
    core.note_relay_open(mkopen(E, 1, 2, 2, 4));
    for (uint32_t n = 2; n < 10; ++n) rig.peer->sets.push_back(set_n(n));
    core.start(start_call(5), mem, &rig.client);
    for (uint32_t f = 0; f < 8; ++f) {
        mem.put(kSend, rec(0xC1, f));
        CHECK_EQ(core.step(step_call(6 + f), mem, &rig.client).r0, 0);
    }
    CHECK_EQ(core.next_n(), 10);
    const size_t pushed = rig.peer->pushes.size();
    CHECK_EQ(rig.peer->pushes.back().index, 7);
    const std::string own_before = core.session_save();

    std::vector<wmnet::DsSet> refeed;
    for (uint32_t n = 6; n < 10; ++n) refeed.push_back(set_n(n));
    std::string err;
    // refusals: nothing changes
    {
        auto gap = refeed;
        gap.erase(gap.begin() + 1);
        CHECK(!core.live_attach(host_text, gap, &err));
        auto shortr = refeed;
        shortr.pop_back();
        CHECK(!core.live_attach(host_text, shortr, &err));
        auto other = refeed;
        other[0].ds_epoch = E + 1;
        CHECK(!core.live_attach(host_text, other, &err));
        auto badlen = refeed;
        badlen[2].data.pop_back();
        CHECK(!core.live_attach(host_text, badlen, &err));
        CHECK(!core.live_attach("blt2-layerc-session 1\nnonsense\n", refeed, &err));
        std::string ahead = host_text;
        ahead.replace(ahead.find("\nnext_n 6\n"), 10, "\nnext_n 11\n");
        CHECK(!core.live_attach(ahead, {}, &err));
        CHECK(core.session_save() == own_before);
        CHECK_EQ(core.next_n(), 10);
    }
    CHECK(core.live_attach(host_text, refeed, &err));
    CHECK_EQ(core.next_n(), 6);
    // the re-consumed sets 6..9 hand the game the same bytes, and push nothing (inputs 4..7 are out already)
    for (uint32_t f = 0; f < 4; ++f) {
        mem.put(kSend, rec(0xC1, 100 + f));
        CHECK_EQ(core.step(step_call(20 + f), mem, &rig.client).r0, 0);
    }
    CHECK_EQ(core.next_n(), 10);
    CHECK_EQ(rig.peer->pushes.size(), pushed);
    // the next live set: input 8 goes out under this station's own seat
    rig.peer->sets.push_back(set_n(10));
    mem.put(kSend, rec(0xC1, 8));
    CHECK_EQ(core.step(step_call(30), mem, &rig.client).r0, 0);
    CHECK_EQ(rig.peer->pushes.size(), pushed + 1);
    CHECK_EQ(rig.peer->pushes.back().index, 8);
    CHECK(core.session_save().find("\nbind_aid 1\n") != std::string::npos);   // this station's facts stayed
    CHECK(core.stats_json().find("\"live_attach\":1") != std::string::npos);
    CHECK(core.stats_json().find("\"refed\":4") != std::string::npos);
    // in playback the attach is refused
    Rig rp;
    ShareCore pb;
    CHECK(pb.replay_begin(host_text, &rp.client, &err));
    CHECK(!pb.live_attach(host_text, {}, &err));
}

// [DURUM-YOLLAR] "opened by state": a rebuild parent whose Start bound provisionally (its own epoch, no relay open, nothing
// consumed) takes the host's text: the host's epoch / aid / K / J / L, next_n from the text, inputs pushed from there on
void test_live_attach_opened_by_state() {
    const uint32_t E = 1795652449u;
    auto set_n = [&](uint32_t n) { return mkset(E, n, 0x0003, {rec(0xA0, n), rec(0xC1, n)}); };
    std::string host_text;
    {
        Rig hr;
        FakeMemory hm;
        ShareCore host;
        host.note_station(true, 0, 2);
        host.start(start_call(1), hm, &hr.client);
        host.note_relay_open(mkopen(E, 0, 2, 0, 2));
        for (uint32_t n = 0; n < 8; ++n) hr.peer->sets.push_back(n < 2 ? mkset(E, n, 0, {}) : set_n(n));
        for (uint32_t f = 0; f < 6; ++f) host.step(step_call(10 + f), hm, &hr.client);
        host_text = host.session_save();
    }
    std::string err;
    {   // the rebuild: a parent that started (its own epoch) and saw no open
        Rig rig;
        FakeMemory mem;
        ShareCore core;
        core.note_station(true, 0, 3);
        CHECK_EQ(core.start(start_call(1), mem, &rig.client).r0, 0);
        CHECK(core.bound());
        CHECK(core.binding().epoch != E);
        CHECK_EQ(core.step(step_call(2), mem, &rig.client).r0, kShareNoSet);   // held: no set
        CHECK(core.live_attach(host_text, {}, &err));
        CHECK_EQ(core.binding().epoch, E);
        CHECK_EQ(core.binding().aid, 0);
        CHECK_EQ(core.next_n(), 6);
        CHECK_EQ(core.binding().push_from, 6);
        const size_t pushed = rig.peer->pushes.size();
        rig.peer->sets.push_back(set_n(6));
        rig.peer->sets.push_back(set_n(7));
        mem.put(kSend, rec(0xA0, 6));
        CHECK_EQ(core.step(step_call(3), mem, &rig.client).r0, 0);
        CHECK_EQ(core.next_n(), 7);
        CHECK_EQ(rig.peer->pushes.size(), pushed + 1);
        CHECK_EQ(rig.peer->pushes.back().index, 6);
        CHECK_EQ(rig.peer->pushes.back().epoch, E);
    }
    {   // a bound session that saw its relay open is a session: another session's state is still refused
        Rig rig;
        FakeMemory mem;
        ShareCore core;
        core.note_station(true, 0, 3);
        core.start(start_call(1), mem, &rig.client);
        core.note_relay_open(mkopen(E + 7, 0, 2, 0, 2));
        CHECK(!core.live_attach(host_text, {}, &err));
        CHECK(core.binding().epoch == E + 7);
    }
}

}  // namespace

int main() {
    test_live_parent();
    test_live_child();
    test_no_handoff();
    test_seedrange();
    test_round_trip();
    test_live_attach();
    test_live_attach_opened_by_state();
    std::printf("share_core_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
