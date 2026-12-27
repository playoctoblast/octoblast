// app20/session copy of wp2/src/adapter.h (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// adapter.h -- E6: layer A/C over the melonDS core (see adapter.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace melonDS { class NDS; }

struct E6Counters {
    uint64_t h1_handled[3] = {0, 0, 0};   // start, end, step
    uint64_t h1_declined[3] = {0, 0, 0};
    uint64_t h1_proof_mismatch = 0;
    uint64_t fifo9_tag10 = 0, injected = 0, events = 0;
    uint64_t bad_reads = 0, bad_writes = 0;
};

bool e6_register_title();             // before nds_wm_hle_configure
void e6_attach(melonDS::NDS* nds);    // hooks + Event_WMHLE
void e6_service_rearm();              // re-arm Event_WMHLE (frontend, between slices)
void e6_h1_poll();                    // patch the H1 sites once their content proof matches
const E6Counters& e6_counters();
// U3 A1 (R1): forget the console and every per-console static (H1 sites, policy, deadline, counters), so the next
// EngineSession starts exactly as a fresh process. Call after the NDS is destroyed.
void e6_detach();
std::string e6_h1_json();
// WP2 debug savestates (E7 file format); the caller refuses them during a
// WM session
bool wp2_state_save(const std::string& path, const std::string& ident, std::string* error);
bool wp2_state_load(const std::string& path, const std::string& ident, std::string* error);

// [v22-replay] match replays (docs/V22_REPLAY_WIRE.md)
// The observer of layer C's Step (H1 site WM_StepDataSharing): called with entry = true right before layer C's
// handler runs (the guest state after the previous game tick) and with entry = false after a handled Step, `result`
// = the routine's return value (0 = a set was consumed; 5 = NO_DATASET). A declined Step (the native routine runs)
// reports nothing after entry. Null = none. Emulation thread; reset by e6_detach.
using E6DsStepHook = void (*)(bool entry, uint32_t result);
void e6_set_ds_step_hook(E6DsStepHook hook);
// [v3-t1] F1 (ruling 69, docs/V3_T1.md): a second, independent observer slot with the same contract. The replay keeps
// the first slot; the session's consumed-set counter (F1 round-start countdown, BLT2_ROUND_OK_TRACE) uses this one.
// Both are called on every Step, the first slot first. Null = none; reset by e6_detach.
void e6_set_ds_step_observer(E6DsStepHook hook);
// The melonDS savestate (NDS::DoSavestate) in memory: the "melonds_state" blob of a replay seed. A load follows
// wp2_state_load (the recorded layer-A deadline is dropped, the H1 sites follow the loaded RAM).
bool wp2_state_save_mem(std::vector<uint8_t>* out, std::string* error);
bool wp2_state_load_mem(const uint8_t* data, size_t size, std::string* error);
