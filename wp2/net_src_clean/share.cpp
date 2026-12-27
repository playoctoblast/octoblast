// share.cpp -- clean layer C (the share layer) at the H1 seam: registers in, guest memory, cycle charge out
// (host API §3, §4; the layer itself is share_core.cpp).
//
// Written in the clean room (P2-3) from interface spec revision 2 and host API; it replaces the skeleton of P2-4 part a.
// Inside an H1 trap the ARM9 is the active CPU, so the bus calls below read and write as the ARM9 (TCM first).
#include "clean_layers.h"
#include "share_core.h"

#include "hle_vector_math.h"   // nds_hle::finish (the shim)
#include "io.h"                // nds_event_counts: the frame number
#include "runtime_arm.h"       // g_cpu, bus_read / bus_write

#include <string>

namespace blt2_clean {

namespace {

const ShareTitle* g_title = nullptr;
ShareCore g_core;

class Arm9Memory final : public ShareMemory {
public:
    uint8_t read8(uint32_t a) override { return bus_read_u8(a); }
    void write8(uint32_t a, uint8_t v) override { bus_write_u8_slow(a, v); }
    void write16(uint32_t a, uint16_t v) override { bus_write_u16_slow(a, v); }
    void write32(uint32_t a, uint32_t v) override { bus_write_u32_slow(a, v); }
};

ShareCall call_now() {
    ShareCall c;
    c.r0 = g_cpu.R[0];
    c.r1 = g_cpu.R[1];
    c.r2 = g_cpu.R[2];
    c.r3 = g_cpu.R[3];
    c.sp = g_cpu.R[13];
    c.frame = nds_event_counts().vblank9;
    return c;
}

// every handled routine: result in r0, return to LR with the charge (host API §3.1)
int finish_with(const ShareResult& r) {
    g_cpu.R[0] = r.r0;
    nds_hle::finish(r.cycles);
    return 1;
}

}  // namespace

bool share_register_title(const ShareTitle* title) {
    g_title = title;
    g_core.reset();   // a new console: the state of a fresh process, the eight counters 0 (P2-5 fix C-1)
    // policy 1: the three sites are patched and every call comes here (the lle argument is never called)
    return title && title->apply_policy && title->apply_policy(1, nullptr);
}

// Without layer A's network backend or a relay client (backend "lle": the game's own ARM7 runs its wireless side) and
// outside playback the layer has nothing to share with: the call is declined before anything changes and the game's
// own routine runs (host API §3.1; declining is refused only under policy 2).
static bool no_partner(wmnet::Client* live) { return (!station_net() || !live) && !g_core.playback(); }

int share_start(void (*)(void)) {
    wmnet::Client* live = station_relay_client();
    if (no_partner(live)) return 0;
    Arm9Memory mem;
    return finish_with(g_core.start(call_now(), mem, live));
}
int share_end(void (*)(void)) {
    wmnet::Client* live = station_relay_client();
    if (!g_core.bound() && no_partner(live)) return 0;
    Arm9Memory mem;
    return finish_with(g_core.end(call_now(), mem, live));
}
int share_step(void (*)(void)) {
    wmnet::Client* live = station_relay_client();
    if (!g_core.bound() && no_partner(live)) return 0;
    Arm9Memory mem;
    return finish_with(g_core.step(call_now(), mem, live));
}

bool share_pace_nudge(double* ds, bool allow) { return g_core.pace_nudge(ds, allow); }
std::string share_stats_json() { return g_core.stats_json(); }
std::string share_session_save() { return g_core.session_save(); }
bool share_replay_begin(const std::string& text, wmnet::Client* client, std::string* err) {
    return g_core.replay_begin(text, client, err);
}
void share_replay_end() { g_core.replay_end(); }
bool share_live_attach(const std::string& text, const std::vector<wmnet::DsSet>& refeed, std::string* err) {
    return g_core.live_attach(text, refeed, err);
}

void share_note_station(bool parent, uint8_t aid, uint32_t bss_epoch) { g_core.note_station(parent, aid, bss_epoch); }
void share_note_relay_open(const wmnet::DsOpen& open) { g_core.note_relay_open(open); }
void share_note_relay_close(const wmnet::DsClose& close) { g_core.note_relay_close(close); }

}  // namespace blt2_clean
