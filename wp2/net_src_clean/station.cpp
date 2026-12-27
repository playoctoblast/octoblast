// station.cpp -- clean layer A, the host functions blt2_clean::station_* (host API §2; design notes, not public
// §10.1, §13). One Station object over the runner's bus, the IPC FIFO and a wmnet::Client. Clean room, P2-2.
#include "clean_layers.h"
#include "station.h"

#include "io.h"              // nds_ipc_wm_fifo7to9_ready / nds_ipc_wm_inject7to9 (seam S2)
#include "net_identity.h"    // blt2_net_identity(): the installed network identity (app20/session)
#include "runtime_arm.h"     // bus_read_* / bus_write_*_slow
#include "savestate.h"
#include "scheduler.h"       // scheduler_system_timestamp()
#include "sha1.h"
#include "wm_net.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace blt2_clean {

namespace {

struct RunnerBus final : GuestBus {
    uint8_t r8(uint32_t a) override { return bus_read_u8(a); }
    uint16_t r16(uint32_t a) override { return bus_read_u16(a); }
    uint32_t r32(uint32_t a) override { return bus_read_u32(a); }
    void w8(uint32_t a, uint8_t v) override { bus_write_u8_slow(a, v); }
    void w16(uint32_t a, uint16_t v) override { bus_write_u16_slow(a, v); }
    void w32(uint32_t a, uint32_t v) override { bus_write_u32_slow(a, v); }
};

struct RunnerFifo final : Injector {
    bool ready() override { return nds_ipc_wm_fifo7to9_ready(); }
    bool inject(uint32_t w) override { return nds_ipc_wm_inject7to9(w); }
};

// StationNet over the relay client (wm_net.h).
struct ClientNet final : StationNet {
    wmnet::Client* c = nullptr;
    wmnet::Config cfg;
    bool started = false;
    bool local() const override { return cfg.local != nullptr; }
    void start() override {
        if (started || !c) return;
        std::string e;
        if (!c->start(cfg, &e)) std::fprintf(stderr, "[clean] station: relay client start: %s\n", e.c_str());
        started = true;
    }
    void set_dormant(bool on) override { if (started) c->set_dormant(on); }
    bool poll_event(wmnet::Event* out) override { return started && c->poll_event(out); }
    size_t pending_events() const override { return started ? c->pending_events() : 0; }
    uint64_t now_us() const override { return started ? c->now_us() : 0; }
    uint64_t srtt_us() const override { return started ? c->srtt_us() : 0; }
    void parent_state(const wmnet::ParentState& ps) override { if (started) c->parent_state(ps); }
    void publish_beacon(const wmnet::Beacon& b) override { if (started) c->publish_beacon(b); }
    void withdraw_beacon() override { if (started) c->withdraw_beacon(); }
    void assoc_respond(const wmnet::AssocResp& r) override { if (started) c->assoc_respond(r); }
    void send_round(const wmnet::WmRound& r) override { if (started) c->send_round(r); }
    void assoc_request(const wmnet::AssocReq& a) override { if (started) c->assoc_request(a); }
    void child_auto_reply(bool on) override { if (started) c->child_auto_reply(on); }
    void child_null_reply(bool on) override { if (started) c->child_null_reply(on); }
    uint32_t child_reply_mode(bool a, bool n) override { return started ? c->child_reply_mode(a, n) : 0; }
    uint32_t push_reply(uint32_t ae, std::vector<wmnet::Packet> p) override {
        return started ? c->push_reply(ae, std::move(p)) : 0;
    }
    void clear_replies() override { if (started) c->clear_replies(); }
    void disassoc(const wmnet::Disassoc& d) override { if (started) c->disassoc(d); }
};

RunnerBus g_bus;
RunnerFifo g_fifo;
std::unique_ptr<wmnet::Client> g_client;
ClientNet g_net;
std::unique_ptr<Station> g_station;
bool g_net_on = false;
bool g_mac_set = false;
std::array<uint8_t, 6> g_mac{};
uint64_t g_service_cycles = 0;
bool g_hook = false;

// The MAC without station_set_mac: the session's default base with the instance offsets of its apply_player_data,
// instance = NDS_WMNET_SLOT (design §10.1, ruling 02).
std::array<uint8_t, 6> fallback_mac() {
    std::array<uint8_t, 6> m{{0x00, 0x09, 0xBF, 0x0B, 0x17, 0x20}};
    const char* s = std::getenv("NDS_WMNET_SLOT");
    const unsigned i = s && *s ? unsigned(std::strtoul(s, nullptr, 10)) : 0u;
    m[3] = uint8_t(m[3] + i);
    m[4] = uint8_t(m[4] + i * 0x44u);
    m[5] = uint8_t(m[5] + i * 0x10u);
    return m;
}

bool savestate_ok(void*, std::string* err) {
    if (g_station && g_station->session_active()) {
        if (err) *err = "a wireless session is active";
        return false;
    }
    return true;
}

void drop_all() {
    if (g_station) g_station->reset();
    g_station.reset();
    if (g_client) g_client->stop(true);
    g_client.reset();
    g_net = ClientNet{};
    g_net_on = false;
}

Station& station() {
    if (!g_station) g_station = std::make_unique<Station>(&g_bus, &g_fifo);
    return *g_station;
}

bool start_net(const std::vector<uint8_t>& rom, std::string* err) {
    wmnet::Config cfg;
    bool configured = false;
    std::string e;
    if (!wmnet::Config::from_env(&cfg, &configured, &e)) {
        if (err) *err = "clean station: relay settings: " + e;
        return false;
    }
    Station& st = station();
    st.set_mac(g_mac_set ? g_mac : fallback_mac());
    st.set_share_notes(ShareNotes{
        [](bool parent, uint8_t aid, uint32_t bss) { share_note_station(parent, aid, bss); },
        [](const wmnet::DsOpen& o) { share_note_relay_open(o); },
        [](const wmnet::DsClose& c) { share_note_relay_close(c); },
    });
    g_net_on = true;
    if (!configured) return true;   // no relay and no party peer: the game finds no partner
    // build hash: the first 8 bytes of the 64-hex identity, byte 7 XOR this layer's salt (host API §2.3)
    const std::string id = blt2_net_identity();
    for (int i = 0; i < 8; ++i) cfg.build_hash[i] = uint8_t(std::strtoul(id.substr(2 * i, 2).c_str(), nullptr, 16));
    cfg.build_hash[7] ^= kBuildHashSalt;
    cfg.rom_sha1 = gba::sha1(rom.data(), rom.size()).bytes;
    cfg.mac = st.mac();
    g_client = std::make_unique<wmnet::Client>();
    g_net.c = g_client.get();
    g_net.cfg = cfg;
    st.set_net(&g_net);
    if (!cfg.local) {
        // relay mode: the admission HELLO at configure, dormant until request 0x00 (design §10.1)
        if (!g_client->start(cfg, &e)) {
            if (err) *err = "clean station: relay client: " + e;
            g_client.reset();
            g_net = ClientNet{};
            st.set_net(nullptr);
            return false;
        }
        g_net.started = true;
        g_client->set_dormant(true);
        std::fprintf(stderr, "[clean] station: relay %s (mac %02x:%02x:%02x:%02x:%02x:%02x, %s)\n", cfg.server.c_str(),
                     cfg.mac[0], cfg.mac[1], cfg.mac[2], cfg.mac[3], cfg.mac[4], cfg.mac[5],
                     g_mac_set ? "set" : "fallback");
    }
    return true;
}

}  // namespace

void station_set_mac(const uint8_t mac[6]) {
    for (int i = 0; i < 6; ++i) g_mac[i] = mac[i];
    g_mac_set = true;
}

bool station_configure(const std::vector<uint8_t>& rom, const std::string& backend_arg, bool, std::string* err) {
    drop_all();
    if (!g_hook) {
        nds_savestate_add_eligibility_hook(&savestate_ok, nullptr);
        g_hook = true;
    }
    // an empty backend: NDS_WM_BACKEND decides, as the session's own room test does (host API §7); none = "lle"
    std::string backend = backend_arg;
    if (backend.empty()) {
        const char* be = std::getenv("NDS_WM_BACKEND");
        backend = be && *be ? be : "lle";
    }
    if (backend == "lle") return true;
    if (backend == "net") return start_net(rom, err);
    if (err) *err = "clean station: unknown backend '" + backend + "'";
    return false;
}

void station_reset() {
    if (g_station) g_station->reset();
}

void station_on_arm9_word(uint32_t word, uint64_t now) {
    if (g_net_on) station().on_arm9_word(word, now);
}

void station_run_events(uint64_t now) {
    if (g_station) g_station->run_events(now);
}

uint64_t station_next_event_time() { return g_station ? g_station->next_event_time() : UINT64_MAX; }
bool station_net() { return g_net_on; }
bool station_session_active() { return g_station && g_station->session_active(); }
bool station_relay_session_active() { return station_session_active() && g_client && !g_net.local(); }
bool station_service_wanted() {
    if (!g_station) return false;
    if (g_station->wants_service()) return true;
    // a parent's emulated time keeps step with the wall clock in the sleep, so its sends go out at their wall-clock
    // moments (P2-5 fix 3, F3-1)
    const uint64_t wall = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch()).count());
    return g_station->parent_behind_wall(scheduler_system_timestamp(), wall);
}
void station_note_service(uint64_t cycles) { g_service_cycles += cycles; }
bool station_child_round_phase(uint64_t* age_us, uint32_t* arrivals) {
    return g_station && g_station->child_round_phase(age_us, arrivals);
}
bool station_blocks_turbo() { return station_session_active(); }
wmnet::Client* station_relay_client() { return g_client.get(); }

std::string station_stats_json() {
    const Station* s = g_station.get();
    std::string j = "{\"layer\":\"clean-station\"";
    char b[256];
    std::snprintf(b, sizeof b,
                  ",\"station_active\":%s,\"status_word\":%u,\"child_associated\":%s,\"parent_rounds\":%llu,"
                  "\"relay_srtt_us\":%llu,\"mac_source\":\"%s\",\"service_cycles\":%llu",
                  s && s->session_active() ? "true" : "false", s ? unsigned(s->status_word()) : 0u,
                  s && s->child_associated() ? "true" : "false",
                  (unsigned long long)(s ? s->parent_rounds() : 0),
                  (unsigned long long)(g_client && g_net.started ? g_client->srtt_us() : 0),
                  g_mac_set ? "set" : "fallback", (unsigned long long)g_service_cycles);
    j += b;
    if (s) j += "," + s->stats_fields();
    j += "}";
    return j;
}

}  // namespace blt2_clean
