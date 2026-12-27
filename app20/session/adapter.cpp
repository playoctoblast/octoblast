// app20/session copy of wp2/src/adapter.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// adapter.cpp -- E6 thin integration spike (blt2-2.0/docs/E6_SPIKE.md):
// the runner symbols layer A (wm_hle.cpp) and layer C (wm_ds_hle.cpp) call,
// implemented over the pinned melonDS core (906e9eb + e6/patches/0001), plus
// the three core seams of MELONDS_CORE_FEASIBILITY.md §3.1/§3.3:
//   S1  ARM9 -> ARM7 FIFO words with tag 10 go to layer A
//       (NDS::Blt2Fifo9Hook inside ARM9IOWrite32 case 0x04000188)
//   S2  layer A's callbacks are pushed into the ARM7 -> ARM9 FIFO
//       (NDS::Blt2Inject7to9, a copy of ARM7IOWrite32 case 0x04000188)
//   S3  layer A's deadlines run from the core scheduler (Event_WMHLE, same
//       33.5 MHz clock as every other device event)
//   H1  the entry words of the game's three DataSharing routines (Start,
//       Step, End) are replaced by the reserved undefined opcode 0xE7F000F0
//       once the game has decompressed its ARM9
//       binary and the routine's bytes match the content proof of
//       bomberman-lt2/hle/blt2_arm9_wm_ds.toml; A_UNK dispatches them to
//       layer C (ARMInterpreter::Blt2UndefHook), the same in interpreter and
//       JIT (both JITs fall back to the interpreter for A_UNK).
// The layer A/C and wmnet sources are the 1.0 files, byte-identical
// (e6/NET_SRC_SHA256.txt); only the headers they include are shims (e6/shim).
#include "adapter.h"
#include "state_guard.h"   // [SEC-4] the savestate validator

#include "NDS.h"
#include "ARM.h"
#include "ARMInterpreter.h"   // (melonDS Savestate.h comes with NDS.h; a
                               // quoted "Savestate.h" here would find shim/savestate.h
                               // on a case-insensitive file system)

#include "io.h"
#include "savestate.h"
#include "scheduler.h"
#include "state.h"
#include "sha1.h"
#include "wm_layer.h"   // layers A/C: old or clean (BLT2_WM_LAYER)
#include "seam_tap.h"   // debug tap at the WM layers' seams (tests only); inert unless a developer tracer is linked

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace melonDS;

// ── runner globals the shims declare ─────────────────────────────────────
extern "C" {
NdsCpu g_nds_active = NDS_ARM9;
ArmCpuState g_cpu = {};
}

namespace {
NDS* g_nds = nullptr;
NdsEventCounts g_counts{};
bool g_in_event = false;      // inside Event_WMHLE (now = the event's time)
uint64_t g_event_now = 0;
bool g_in_h1 = false;         // inside a layer-C handler (ARM9 view, TCM-aware)
bool g_finish_called = false;
uint32_t g_finish_cycles = 0;
E6Counters g_c{};

inline bool in_main(uint32_t a) { return (a & 0xFF000000u) == 0x02000000u; }

// ARM9 data view without timing side effects (CP15.cpp DataRead order:
// ITCM, DTCM, then the bus; only RAM is served here).
bool arm9_ptr(uint32_t a, uint8_t** p) {
    ARMv5& c = g_nds->ARM9;
    if (a < c.ITCMSize) { *p = &c.ITCM[a & (ITCMPhysicalSize - 1)]; return true; }
    if ((a & c.DTCMMask) == c.DTCMBase) { *p = &c.DTCM[a & (DTCMPhysicalSize - 1)]; return true; }
    if (in_main(a)) { *p = &g_nds->MainRAM[a & g_nds->MainRAMMask]; return true; }
    return false;
}
bool arm7_ptr(uint32_t a, uint8_t** p) {
    if (in_main(a)) { *p = &g_nds->MainRAM[a & g_nds->MainRAMMask]; return true; }
    return false;
}
uint8_t rd8(int cpu, uint32_t a) {
    uint8_t* p = nullptr;
    if (cpu == 0 ? arm9_ptr(a, &p) : arm7_ptr(a, &p)) return *p;
    ++g_c.bad_reads;
    return 0;
}
// writes: layer A writes as the ARM7 (main RAM, JIT-invalidating); layer C
// (inside H1) as the ARM9 (TCM first)
void wr8(uint32_t a, uint8_t v) {
    if (g_in_h1) {
        ARMv5& c = g_nds->ARM9;
        if (a < c.ITCMSize) { c.ITCM[a & (ITCMPhysicalSize - 1)] = v; return; }
        if ((a & c.DTCMMask) == c.DTCMBase) { c.DTCM[a & (DTCMPhysicalSize - 1)] = v; return; }
        if (in_main(a)) { g_nds->ARM9Write8(a, v); return; }
    } else if (in_main(a)) {
        g_nds->ARM7Write8(a, v);
        return;
    }
    ++g_c.bad_writes;
    std::fprintf(stderr, "[e6] guest write outside RAM: %08X (h1=%d)\n", a, g_in_h1 ? 1 : 0);
}

uint64_t now_sys() {
    if (g_in_event) return g_event_now;
    if (!g_nds) return 0;
    if (g_nds->CurCPU == 0) return g_nds->ARM9Timestamp >> g_nds->ARM9ClockShift;
    return g_nds->ARM7Timestamp;
}

// ── S3: Event_WMHLE ──────────────────────────────────────────────────────
uint64_t g_armed = UINT64_MAX;
void rearm() {
    const uint64_t next = WM_A(next_event_time)();
    if (seam_tap::g_on) seam_tap::deadline(next);
    if (next == g_armed && (g_armed != UINT64_MAX)) return;
    g_nds->CancelEvent(Event_WMHLE);
    g_armed = next;
    if (next == UINT64_MAX) return;
    const uint64_t base = g_nds->CurCPU == 0 ? (g_nds->ARM9Timestamp >> g_nds->ARM9ClockShift)
                                             : g_nds->ARM7Timestamp;
    uint64_t d = next > base ? next - base : 1;
    if (d > 0x7FFFFFFFull) d = 0x7FFFFFFFull;
    g_nds->ScheduleEvent(Event_WMHLE, false, (s32)d, 0, 0);
}
void on_event(void*, u32) {
    ++g_c.events;
    g_armed = UINT64_MAX;
    g_in_event = true;
    g_event_now = g_nds->Blt2SysTimestamp();
    if (seam_tap::g_on) seam_tap::act_event();
    const NdsCpu old = g_nds_active;
    g_nds_active = NDS_ARM7;
    WM_A(run_events)(g_event_now);
    g_nds_active = old;
    g_in_event = false;
    if (seam_tap::g_on) seam_tap::act_end();
    rearm();
}

// ── S1 ───────────────────────────────────────────────────────────────────
bool fifo9_hook(void*, u32 val) {
    if (!WM_A_NET || (val & 0x1Fu) != 10u) return false;
    ++g_c.fifo9_tag10;
    if (seam_tap::g_on) seam_tap::act_fifo9(val);
    const NdsCpu old = g_nds_active;
    g_nds_active = NDS_ARM9;
    WM_A(on_arm9_word)(val, now_sys());
    g_nds_active = old;
    if (seam_tap::g_on) seam_tap::act_end();
    rearm();
    return true;
}

// ── H1 ───────────────────────────────────────────────────────────────────
struct H1Site {
    const char* id;
    uint32_t addr, validate_end, orig;
    const char* proof;   // SHA-1 of [addr, validate_end) in extracted/arm9.bin
    int (*handler)(void (*)(void));
    bool patched;
};
H1Site g_sites[3] = {
    {"WM_StartDataSharing", 0x02012A38u, 0x02012C8Cu, 0xE92D4FF0u,
     "6c08b5de98f44c7b7355b11749632e6bacb4e86b", WM_C(start), false},
    {"WM_EndDataSharing", 0x02012C8Cu, 0x02012CD4u, 0xE92D4010u,
     "ad058cf342bb6c8982f77df9a1a91934f9c791ef", WM_C(end), false},
    {"WM_StepDataSharing", 0x02012CD4u, 0x0201301Cu, 0xE92D4FF0u,
     "e995eb0c4e7f908055ff5d5c0f01bc2a0679e7c9", WM_C(step), false},
};
constexpr uint32_t kH1Opcode = 0xE7F000F0u;
int g_policy = 0;   // layer C wrapper policy: 0 off, 1 on, 2 force
E6DsStepHook g_ds_step_hook = nullptr;   // [v22-replay] the session's observer of WM_StepDataSharing
E6DsStepHook g_ds_step_obs = nullptr;    // [v3-t1] the second observer slot (F1 consumed-set counter)

// [FROZEN-NET E6-2] Under H1 the original routine cannot be called from inside a handler. A handler that asks for it
// (calls lle) has that request noted here; undef_hook then treats the call as declined, so the game's own routine runs
// natively from its displaced entry instruction (declined = nothing changed).
bool g_lle_wanted = false;
void lle_unsupported() {
    if (!g_in_h1) {
        std::fprintf(stderr, "[e6] a layer-C handler called the LLE body outside H1\n");
        std::abort();
    }
    g_lle_wanted = true;
}

bool undef_hook(ARM* cpu) {
    const uint32_t pc = cpu->R[15] - 8;
    H1Site* s = nullptr;
    for (auto& x : g_sites)
        if (x.patched && x.addr == pc) s = &x;
    if (!s) return false;
    for (int i = 0; i < 16; ++i) g_cpu.R[i] = cpu->R[i];
    g_cpu.R[15] = pc;
    g_cpu.cpsr = cpu->CPSR;
    g_in_h1 = true;
    g_finish_called = false;
    g_finish_cycles = 0;
    g_lle_wanted = false;
    const int k = int(s - g_sites);
    // [v22-replay] observers only; [v3-t1] two slots, the replay's first
    const bool step_site = k == 2 && (g_ds_step_hook != nullptr || g_ds_step_obs != nullptr);
    if (step_site) {
        if (g_ds_step_hook) g_ds_step_hook(true, 0);
        if (g_ds_step_obs) g_ds_step_obs(true, 0);
    }
    if (seam_tap::g_on) seam_tap::act_h1(k, g_cpu.R, g_cpu.cpsr);
    const NdsCpu old = g_nds_active;
    g_nds_active = NDS_ARM9;
    const int r = s->handler(lle_unsupported);
    g_nds_active = old;
    g_in_h1 = false;
    if (seam_tap::g_on) {
        seam_tap::act_h1_end(r, g_finish_called, g_cpu.R[0], g_cpu.R[15], g_finish_cycles);
        seam_tap::act_end();
    }
    if (r && g_finish_called) {
        ++g_c.h1_handled[k];
        if (step_site) {   // [v22-replay] the routine's result
            if (g_ds_step_hook) g_ds_step_hook(false, g_cpu.R[0]);
            if (g_ds_step_obs) g_ds_step_obs(false, g_cpu.R[0]);
        }
        for (int i = 0; i < 15; ++i) cpu->R[i] = g_cpu.R[i];
        cpu->Cycles += (s32)g_finish_cycles;
        cpu->JumpTo(g_cpu.R[15] | ((g_cpu.cpsr & CPSR_T_BIT) ? 1u : 0u));
        rearm();
        return true;
    }
    if (r && !g_lle_wanted) {
        std::fprintf(stderr, "[e6] H1 %s: handled without finish\n", s->id);
        std::abort();
    }
    // declined (nothing changed), or observed and the original routine asked for (E6-2): interpret the displaced entry
    // instruction
    ++g_c.h1_declined[k];
    if (g_policy == 2) {
        std::fprintf(stderr, "[e6] H1 %s declined under force\n", s->id);
        std::abort();
    }
    cpu->CurInstr = s->orig;
    ARMInterpreter::ARMInstrTable[((s->orig >> 4) & 0xF) | ((s->orig >> 16) & 0xFF0)](cpu);
    return true;
}

bool apply_policy(int mode, std::string*) {
    g_policy = mode;
    return true;
}
const WM_C_TITLE kTitle = {"blt2_arm9 (YB2P)", 0x0203AD60u, 0x04u, 0x150u, 0x0201301Cu,
                             apply_policy};

uint64_t g_savestate_hooks = 0;
}  // namespace

// ── shim implementations ─────────────────────────────────────────────────
namespace {
void w16_raw(uint32_t a, uint16_t v) {
    if (!g_in_h1 && in_main(a) && !(a & 1)) { g_nds->ARM7Write16(a, v); return; }
    wr8(a, uint8_t(v)); wr8(a + 1, uint8_t(v >> 8));
}
}  // namespace
// (the seam_tap calls report each access once, at the shim entry the layers called)
extern "C" {
uint8_t bus_read_u8(uint32_t a) {
    const uint8_t v = rd8(g_in_h1 || g_nds_active == NDS_ARM9 ? 0 : 1, a);
    if (seam_tap::g_on) seam_tap::mem(false, a, 1, v);
    return v;
}
uint16_t bus_read_u16(uint32_t a) {
    const int c = g_in_h1 || g_nds_active == NDS_ARM9 ? 0 : 1;
    const uint16_t v = uint16_t(rd8(c, a) | (rd8(c, a + 1) << 8));
    if (seam_tap::g_on) seam_tap::mem(false, a, 2, v);
    return v;
}
uint32_t bus_read_u32(uint32_t a) {
    const int c = g_in_h1 || g_nds_active == NDS_ARM9 ? 0 : 1;
    const uint32_t v = uint32_t(rd8(c, a)) | (uint32_t(rd8(c, a + 1)) << 8) | (uint32_t(rd8(c, a + 2)) << 16) |
                       (uint32_t(rd8(c, a + 3)) << 24);
    if (seam_tap::g_on) seam_tap::mem(false, a, 4, v);
    return v;
}
void bus_write_u8_slow(uint32_t a, uint8_t v) {
    if (seam_tap::g_on) seam_tap::mem(true, a, 1, v);
    wr8(a, v);
}
void bus_write_u16_slow(uint32_t a, uint16_t v) {
    if (seam_tap::g_on) seam_tap::mem(true, a, 2, v);
    w16_raw(a, v);
}
void bus_write_u32_slow(uint32_t a, uint32_t v) {
    if (seam_tap::g_on) seam_tap::mem(true, a, 4, v);
    if (!g_in_h1 && in_main(a) && !(a & 3)) { g_nds->ARM7Write32(a, v); return; }
    w16_raw(a, uint16_t(v)); w16_raw(a + 2, uint16_t(v >> 16));
}
void runtime_tick(uint32_t cycles) { g_finish_cycles += cycles; }
}

void e6_h1_finish(uint32_t cycles) {
    // nds_hle::finish: return to LR (ARM/Thumb by bit 0) after the charge
    const uint32_t target = g_cpu.R[14];
    g_cpu.R[15] = target & ((target & 1u) ? ~1u : ~3u);
    g_cpu.cpsr = (g_cpu.cpsr & ~CPSR_T_BIT) | ((target & 1u) ? CPSR_T_BIT : 0u);
    g_finish_cycles += cycles;
    g_finish_called = true;
}

uint8_t bus_debug_read8(int cpu, uint32_t addr) {
    const uint8_t v = rd8(cpu, addr);
    if (seam_tap::g_on) seam_tap::mem(false, addr, 1, v, true);
    return v;
}
bool bus_debug_copy(int cpu, uint32_t addr, uint8_t* dst, uint32_t size) {
    for (uint32_t i = 0; i < size; ++i) {
        uint8_t* p = nullptr;
        if (!(cpu == 0 ? arm9_ptr(addr + i, &p) : arm7_ptr(addr + i, &p))) return false;
        dst[i] = *p;
    }
    if (seam_tap::g_on) seam_tap::mem_block(addr, dst, size);
    return true;
}
const NdsEventCounts& nds_event_counts() {
    if (g_nds) {
        g_counts.vblank9 = g_nds->NumFrames;
        g_counts.vblank7 = g_nds->NumFrames;
    }
    return g_counts;
}
uint64_t scheduler_system_timestamp() { return now_sys(); }
bool nds_ipc_wm_fifo7to9_ready() { return g_nds && g_nds->Blt2Fifo7Ready(); }
bool nds_ipc_wm_inject7to9(uint32_t word) {
    const bool ok = g_nds->Blt2Inject7to9(word);
    if (seam_tap::g_on) seam_tap::inject7(word, ok);
    if (!ok) return false;
    ++g_counts.fifo7to9;
    ++g_c.injected;
    return true;
}
void nds_savestate_add_eligibility_hook(NdsSavestateEligibilityHook, void*) { ++g_savestate_hooks; }

// ── frontend API ─────────────────────────────────────────────────────────
bool e6_register_title() { return WM_C(register_title)(&kTitle); }

void e6_attach(NDS* nds) {
    g_nds = nds;
    nds->RegisterEventFuncs(Event_WMHLE, nullptr, {on_event});
    nds->Blt2Fifo9Hook = fifo9_hook;
    nds->Blt2HookCtx = nullptr;
    ARMInterpreter::Blt2UndefHook = undef_hook;
}

void e6_service_rearm() {
    if (WM_A_NET) rearm();
}

void e6_h1_poll() {
    if (g_policy == 0) return;
    for (auto& s : g_sites) {
        if (s.patched) continue;
        uint32_t w = 0;
        std::memcpy(&w, &g_nds->MainRAM[s.addr & g_nds->MainRAMMask], 4);
        if (w != s.orig) continue;
        std::vector<uint8_t> b(s.validate_end - s.addr);
        bus_debug_copy(1, s.addr, b.data(), uint32_t(b.size()));
        if (gba::sha1(b.data(), b.size()).hex() != s.proof) {
            ++g_c.h1_proof_mismatch;
            continue;
        }
        g_nds->ARM9Write32(s.addr, kH1Opcode);   // JIT-invalidating
        g_nds->ARM9.ICacheInvalidateByAddr(s.addr);
        s.patched = true;
        std::fprintf(stderr, "[e6] H1: %s @ %08X patched at frame %u (content proof %s ok)\n", s.id,
                     s.addr, g_nds->NumFrames, s.proof);
    }
}

const E6Counters& e6_counters() { return g_c; }

void e6_set_ds_step_hook(E6DsStepHook hook) { g_ds_step_hook = hook; }   // [v22-replay]
void e6_set_ds_step_observer(E6DsStepHook hook) { g_ds_step_obs = hook; }   // [v3-t1]

// U3 A1 (R1): every static above back to its initial value
void e6_detach() {
    g_nds = nullptr;
    g_counts = NdsEventCounts{};
    g_in_event = false;
    g_event_now = 0;
    g_in_h1 = false;
    g_finish_called = false;
    g_finish_cycles = 0;
    g_c = E6Counters{};
    g_armed = UINT64_MAX;
    for (auto& s : g_sites) s.patched = false;
    g_policy = 0;
    g_ds_step_hook = nullptr;   // [v22-replay]
    g_ds_step_obs = nullptr;    // [v3-t1]
    g_savestate_hooks = 0;
    g_nds_active = NDS_ARM9;
    g_cpu = ArmCpuState{};
    ARMInterpreter::Blt2UndefHook = nullptr;
}

std::string e6_h1_json() {
    char b[1024];
    std::snprintf(b, sizeof b,
                  "{\"policy\":%d,\"patched\":[%d,%d,%d],\"handled\":{\"start\":%" PRIu64
                  ",\"end\":%" PRIu64 ",\"step\":%" PRIu64 "},\"declined\":{\"start\":%" PRIu64
                  ",\"end\":%" PRIu64 ",\"step\":%" PRIu64 "},\"proof_mismatch\":%" PRIu64
                  ",\"fifo9_tag10\":%" PRIu64 ",\"injected\":%" PRIu64 ",\"events\":%" PRIu64
                  ",\"bad_reads\":%" PRIu64 ",\"bad_writes\":%" PRIu64 "}",
                  g_policy, g_sites[0].patched, g_sites[1].patched, g_sites[2].patched,
                  g_c.h1_handled[0], g_c.h1_handled[1], g_c.h1_handled[2], g_c.h1_declined[0],
                  g_c.h1_declined[1], g_c.h1_declined[2], g_c.h1_proof_mismatch, g_c.fifo9_tag10,
                  g_c.injected, g_c.events, g_c.bad_reads, g_c.bad_writes);
    return b;
}

// ── WP2: debug savestates (single-device play only; the frontend refuses
// them while a WM session is active, as layer A's eligibility rule does).
// File format of the E7 harness (e7/src/adapter.cpp): "BLT2E7S1", u32
// identity length, identity, u32 length, the melonDS savestate buffer
// (NDS::DoSavestate; engine-neutral, a load resets the JIT), so an E7 seed
// state loads here too.
namespace {
constexpr char kStateMagic[8] = {'B', 'L', 'T', '2', 'E', '7', 'S', '1'};
}
bool wp2_state_save(const std::string& path, const std::string& ident, std::string* error) {
    Savestate st;
    if (st.Error) { if (error) *error = "savestate alloc"; return false; }
    if (!g_nds->DoSavestate(&st) || st.Error) { if (error) *error = "DoSavestate"; return false; }
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { if (error) *error = "open " + path; return false; }
    const uint32_t il = uint32_t(ident.size()), sl = st.Length();
    bool ok = std::fwrite(kStateMagic, 1, 8, f) == 8 && std::fwrite(&il, 4, 1, f) == 1 &&
              std::fwrite(ident.data(), 1, il, f) == il && std::fwrite(&sl, 4, 1, f) == 1 &&
              std::fwrite(st.Buffer(), 1, sl, f) == sl;
    ok = std::fclose(f) == 0 && ok;
    if (!ok && error) *error = "write " + path;
    std::fprintf(stderr, "[blt2] savestate %s: %u bytes at frame %u\n", path.c_str(), sl, g_nds->NumFrames);
    return ok;
}
bool wp2_state_load(const std::string& path, const std::string& ident, std::string* error) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { if (error) *error = "open " + path; return false; }
    char mg[8] = {};
    uint32_t il = 0, sl = 0;
    bool ok = std::fread(mg, 1, 8, f) == 8 && !std::memcmp(mg, kStateMagic, 8) &&
              std::fread(&il, 4, 1, f) == 1 && il < 4096;
    std::string got(ok ? il : 0, '\0');
    ok = ok && std::fread(got.data(), 1, il, f) == il && std::fread(&sl, 4, 1, f) == 1 && sl < (64u << 20);
    std::vector<uint8_t> buf(ok ? sl : 0);
    ok = ok && std::fread(buf.data(), 1, sl, f) == sl;
    std::fclose(f);
    if (!ok) { if (error) *error = "bad state file " + path; return false; }
    if (got != ident)
        std::fprintf(stderr, "[blt2] note: state identity '%s', this runner '%s'\n", got.c_str(), ident.c_str());
    if (std::string why; !blt2::state_guard::check(buf.data(), buf.size(), blt2::state_guard::env_from(*g_nds), &why)) {
        if (error) *error = "state refused: " + why;   // [SEC-4] nothing of it is loaded
        return false;
    }
    Savestate st(buf.data(), sl, false);
    if (st.Error || !g_nds->DoSavestate(&st) || st.Error) {
        if (error) *error = "DoSavestate load";
        return false;
    }
    // no WM session may be restored into: drop a recorded layer-A deadline
    g_nds->CancelEvent(Event_WMHLE);
    g_armed = UINT64_MAX;
    // the H1 opcodes are part of the loaded RAM: follow it
    for (auto& x : g_sites) {
        uint32_t w = 0;
        std::memcpy(&w, &g_nds->MainRAM[x.addr & g_nds->MainRAMMask], 4);
        x.patched = w == kH1Opcode;
    }
    std::fprintf(stderr, "[blt2] state %s loaded (%u bytes): frame %u, H1 armed %d%d%d\n", path.c_str(), sl,
                 g_nds->NumFrames, g_sites[0].patched, g_sites[1].patched, g_sites[2].patched);
    return true;
}

// ── [v22-replay] the replay seed's melonDS state in memory (docs/V22_REPLAY_WIRE.md) ──
bool wp2_state_save_mem(std::vector<uint8_t>* out, std::string* error) {
    if (!g_nds || !out) { if (error) *error = "no console"; return false; }
    Savestate st;
    if (st.Error) { if (error) *error = "savestate alloc"; return false; }
    if (!g_nds->DoSavestate(&st) || st.Error) { if (error) *error = "DoSavestate"; return false; }
    const uint8_t* b = static_cast<const uint8_t*>(st.Buffer());
    out->assign(b, b + st.Length());
    return true;
}
bool wp2_state_load_mem(const uint8_t* data, size_t size, std::string* error) {
    if (!g_nds || !data || size == 0 || size >= (64u << 20)) { if (error) *error = "bad state blob"; return false; }
    // [SEC-4] a replay seed is not authenticated: walk it before melonDS restores a single field of it
    if (std::string why; !blt2::state_guard::check(data, size, blt2::state_guard::env_from(*g_nds), &why)) {
        if (error) *error = "the console state is not valid (" + why + ")";
        return false;
    }
    std::vector<uint8_t> buf(data, data + size);   // melonDS reads the buffer in place (non-const)
    Savestate st(buf.data(), uint32_t(buf.size()), false);
    if (st.Error || !g_nds->DoSavestate(&st) || st.Error) {
        if (error) *error = "DoSavestate load";
        return false;
    }
    // as wp2_state_load: no WM session is restored into, and the H1 opcodes are part of the loaded RAM
    g_nds->CancelEvent(Event_WMHLE);
    g_armed = UINT64_MAX;
    for (auto& x : g_sites) {
        uint32_t w = 0;
        std::memcpy(&w, &g_nds->MainRAM[x.addr & g_nds->MainRAMMask], 4);
        x.patched = w == kH1Opcode;
    }
    std::fprintf(stderr, "[blt2] replay state loaded (%zu bytes): frame %u, H1 armed %d%d%d\n", size, g_nds->NumFrames,
                 g_sites[0].patched, g_sites[1].patched, g_sites[2].patched);
    return true;
}
