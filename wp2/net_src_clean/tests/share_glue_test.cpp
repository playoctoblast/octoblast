// share_glue_test.cpp -- the share layer through its H1 glue (share.cpp), without emulator: the shim calls it uses
// (registers, guest memory, finish, frame counter) and the two station calls are stubbed here.
//
//   P2-5 fix C-1: register_title returns the layer to the state of a fresh process (host API §1): after a scripted
//   session and a teardown, the next register_title leaves ds_epoch 0, L 0 and every counter 0 in the stats text,
//   no bound session (session_save empty) and no playback.
#include "clean_layers.h"

#include "hle_vector_math.h"
#include "io.h"
#include "runtime_arm.h"
#include "wm_net.h"

#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>

// ── stubs of the shim and of layer A ────────────────────────────────────────────────────────────────────────────────
ArmCpuState g_cpu;
NdsCpu g_nds_active = NDS_ARM9;
namespace {
std::map<uint32_t, uint8_t> g_mem;
uint32_t g_finished = 0;
NdsEventCounts g_counts{};
wmnet::Client* g_station_client = nullptr;
}  // namespace
uint8_t bus_read_u8(uint32_t a) { auto it = g_mem.find(a); return it == g_mem.end() ? 0 : it->second; }
uint16_t bus_read_u16(uint32_t a) { return uint16_t(bus_read_u8(a) | bus_read_u8(a + 1) << 8); }
uint32_t bus_read_u32(uint32_t a) { return uint32_t(bus_read_u16(a) | uint32_t(bus_read_u16(a + 2)) << 16); }
void bus_write_u8_slow(uint32_t a, uint8_t v) { g_mem[a] = v; }
void bus_write_u16_slow(uint32_t a, uint16_t v) { bus_write_u8_slow(a, uint8_t(v)); bus_write_u8_slow(a + 1, uint8_t(v >> 8)); }
void bus_write_u32_slow(uint32_t a, uint32_t v) { bus_write_u16_slow(a, uint16_t(v)); bus_write_u16_slow(a + 2, uint16_t(v >> 16)); }
void runtime_tick(uint32_t) {}
void e6_h1_finish(uint32_t cycles) { g_finished = cycles; }
const NdsEventCounts& nds_event_counts() { return g_counts; }
namespace blt2_clean {
bool station_net() { return g_station_client != nullptr; }
wmnet::Client* station_relay_client() { return g_station_client; }
}  // namespace blt2_clean

namespace {

int g_fail = 0, g_pass = 0;
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (cond) ++g_pass;                                                                        \
        else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); }    \
    } while (0)

class Peer final : public wmnet::LocalPeer {
public:
    std::deque<wmnet::DsSet> sets;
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
    bool ds_open(const wmnet::DsOpen&) override { return true; }
    bool ds_close(const wmnet::DsClose&) override { return true; }
    bool ds_push_input(uint32_t, uint64_t, std::vector<uint8_t>) override { return true; }
    bool ds_take_set(wmnet::DsSet* out) override {
        if (sets.empty()) return false;
        *out = std::move(sets.front());
        sets.pop_front();
        return true;
    }
    bool poll_event(wmnet::Event*) override { return false; }
    size_t pending_events() const override { return 0; }
    std::string stats_json() const override { return "{}"; }
};

int g_policy = -1;
bool policy(int mode, std::string*) { g_policy = mode; return true; }
const blt2_clean::ShareTitle kTitle = {"test", 0x0203AD60u, 0x04u, 0x150u, 0x0201301Cu, policy};

long long field(const std::string& j, const char* key) {
    const std::string k = std::string("\"") + key + "\":";
    const size_t p = j.find(k);
    return p == std::string::npos ? -999 : std::strtoll(j.c_str() + p + k.size(), nullptr, 10);
}

void regs(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3) {
    std::memset(&g_cpu, 0, sizeof g_cpu);
    g_cpu.R[0] = r0; g_cpu.R[1] = r1; g_cpu.R[2] = r2; g_cpu.R[3] = r3; g_cpu.R[13] = 0x027E3EF8;
}

void test_register_title_is_a_fresh_process() {
    using namespace blt2_clean;
    auto peer = std::make_shared<Peer>();
    auto client = std::make_unique<wmnet::Client>();
    wmnet::Config cfg;
    cfg.local = peer;
    std::string e;
    CHECK(client->start(cfg, &e));
    g_station_client = client.get();

    // the first console: a scripted session (a parent, L 2, a stall, three consumed sets, a substitute)
    CHECK(share_register_title(&kTitle));
    CHECK(g_policy == 1);
    share_note_station(true, 0, 2);
    regs(0x02286B40, 15, 0x00FF, 32);
    CHECK(share_start(nullptr) == 1);
    wmnet::DsOpen o;
    o.ds_epoch = 1795650965u; o.bss_epoch = 2; o.port = 15; o.aid = 0; o.aid_bitmap = 0x00FF; o.data_len = 32;
    o.l = 2; o.k = 0; o.j = 2;
    share_note_relay_open(o);
    g_counts.vblank9 = 10;
    regs(0x02286B40, 0x022875E0, 0x02287380, 0);
    CHECK(share_step(nullptr) == 1 && g_cpu.R[0] == 5);   // no set yet: a stalled frame
    for (uint32_t n = 0; n < 3; ++n) {
        wmnet::DsSet s;
        s.ds_epoch = o.ds_epoch; s.n = n; s.data_len = 32;
        if (n == 2) { s.recv_bitmap = 0x0001; s.data.assign(32, 0x77); }   // differs from the pushed input 0
        peer->sets.push_back(s);
    }
    for (int i = 0; i < 3; ++i) {
        g_counts.vblank9 = 11 + i;
        regs(0x02286B40, 0x022875E0, 0x02287380, 0);
        CHECK(share_step(nullptr) == 1 && g_cpu.R[0] == 0 && g_finished == 1400);
    }
    const std::string live = share_stats_json();
    CHECK(field(live, "ds_epoch") == 1795650965LL);
    CHECK(field(live, "L") == 2);
    CHECK(field(live, "sets_rx") == 3);
    CHECK(field(live, "sets_consumed") == 3);
    CHECK(field(live, "own_lag_bad") == 1);
    CHECK(field(live, "stall_frames") == 1);
    CHECK(!share_session_save().empty());

    // teardown (layer A drops its client), then the next console registers the title
    g_station_client = nullptr;
    client.reset();
    CHECK(share_register_title(&kTitle));
    const std::string fresh = share_stats_json();
    static const char* const kZero[] = {"ds_epoch", "L", "sets_rx", "sets_consumed", "sets_stale", "sets_dropped_full",
                                        "own_lag_bad", "stall_frames", "next_n", "queued"};
    for (const char* k : kZero) {
        CHECK(field(fresh, k) == 0);
        if (field(fresh, k) != 0) std::fprintf(stderr, "  %s = %lld after register_title\n", k, field(fresh, k));
    }
    CHECK(fresh.find("\"bound\":false") != std::string::npos);
    CHECK(fresh.find("\"playback\":false") != std::string::npos);
    CHECK(share_session_save().empty());
    // and with no station client the handlers decline (nothing changed), as in a fresh process
    regs(0x02286B40, 0x022875E0, 0x02287380, 0);
    CHECK(share_step(nullptr) == 0);
    CHECK(share_stats_json() == fresh);
}

}  // namespace

int main() {
    test_register_title_is_a_fresh_process();
    std::printf("share_glue_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
