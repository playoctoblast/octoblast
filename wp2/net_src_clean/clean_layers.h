// clean_layers.h -- the clean layers A ("station") and C ("share") behind BLT2_WM_LAYER=clean
// (P2-2, P2-3, P2-4; the session calls them through app20/session/wm_layer.h).
//
// EMPTY SKELETON. This file and station.cpp / share.cpp were written for P2-4 part a, so that a build with
// -DBLT2_WM_LAYER=clean configures and links without the derived files. They hold no behaviour of the game's wireless
// library and none of the old layers: the declarations follow the host API notes (the runner's calls, stated
// from our own call sites) and nothing else; every body is a placeholder. The phase-2 implementers replace the bodies
// (and may rename or split these files) from the design notes, not public.
// Author: the phase-1d review-fix session (a subagent of the main session; contact logged in the design notes, no
// derived code seen). Its only network action: an admission HELLO (station.cpp), so that the relay can refuse a mixed
// old / clean room (REJECT 4, PLAN.md §4).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace wmnet { class Client; }

namespace blt2_clean {

// ── layer A ───────────────────────────────────────────────────────────────────────────────────────────────────────
bool station_configure(const std::vector<uint8_t>& rom, const std::string& backend, bool dev_room, std::string* err);
void station_reset();
void station_on_arm9_word(uint32_t word, uint64_t now);   // S1
void station_run_events(uint64_t now);                    // S3
uint64_t station_next_event_time();                       // UINT64_MAX = none
bool station_net();                                       // S1 words go to layer A only while true
bool station_session_active();
bool station_relay_session_active();
bool station_service_wanted();
void station_note_service(uint64_t cycles);
bool station_child_round_phase(uint64_t* age_us, uint32_t* arrivals);
bool station_blocks_turbo();
wmnet::Client* station_relay_client();
std::string station_stats_json();
// The station's MAC, before station_configure (ruling 02 of the P2-2 design review): the MAC the session put into the
// console's firmware. Kept across configure and teardown until the next call. Without a call the station uses the
// default base MAC with the instance offsets of NDS_WMNET_SLOT (stats field "mac_source").
void station_set_mac(const uint8_t mac[6]);

// ── layer C ───────────────────────────────────────────────────────────────────────────────────────────────────────
// The title descriptor the adapter fills: a label, three values whose meaning the call site does not
// show [U], the end of the Step routine's proof range, and the H1 policy callback (0 off, 1 on, 2 force).
struct ShareTitle {
    const char* label;
    uint32_t value0, value1, value2;
    uint32_t step_proof_end;
    bool (*apply_policy)(int mode, std::string* err);
};
// P2-3 (share.cpp, share_core.cpp): register_title sets policy 1, every call is handled.
bool share_register_title(const ShareTitle* title);
int share_start(void (*lle)(void));   // H1 site 0; 0 = declined
int share_end(void (*lle)(void));     // H1 site 1
int share_step(void (*lle)(void));    // H1 site 2
bool share_pace_nudge(double* ds, bool allow);
std::string share_stats_json();       // the eight counters of host API §8 (and free-form fields)
std::string share_session_save();     // replay seed blob ("" = no bound session)
bool share_replay_begin(const std::string& blob, wmnet::Client* client, std::string* err);
void share_replay_end();
}  // namespace blt2_clean
namespace wmnet { struct DsSet; }   // wm_net.h
namespace blt2_clean {
// [DURUM-CEKIRDEK] a console state loaded into the LIVE session (share_core.h ShareCore::live_attach): the layer goes on
// from the state's session text on the live relay client; `refeed` = the sets after the state's point this station had
// consumed already. The old layer (wm_ds_hle.cpp, frozen) has no such call: there the join falls back to the rebuild.
bool share_live_attach(const std::string& text, const std::vector<wmnet::DsSet>& refeed, std::string* err);
}  // namespace blt2_clean
namespace wmnet { struct DsOpen; struct DsClose; }   // wm_net_codec.h
namespace blt2_clean {
// From layer A (P2-3 question 01, requests/01-question-station-handoff.md): the facts layer C cannot see itself.
// Layer A calls them on the emulation thread: the station's role / aid / bss epoch at every change, and every relay
// open / close event it polls from the client (the client has one event queue, which layer A owns).
void share_note_station(bool parent, uint8_t aid, uint32_t bss_epoch);
void share_note_relay_open(const wmnet::DsOpen& open);
void share_note_relay_close(const wmnet::DsClose& close);

// The clean layers' own salt for byte 7 of the relay build hash: not the old seq salt
// (0x5C) and not 0, so an old and a clean station never present the same build hash.
constexpr uint8_t kBuildHashSalt = 0xA5;

// Party mode: the most stations the clean layers host in one party session; 0 = refused. `--print-identity` prints
// party=1 / party_max=N from it (the launcher offers party mode only when party=1). The clean station (P2-2) runs the
// parent of an in-process party room of up to 8 stations.
constexpr int kPartyMax = 8;

}  // namespace blt2_clean
