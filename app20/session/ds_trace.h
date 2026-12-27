// app20/session/ds_trace.h -- [3.6 H-IZ-GUNLUK, CLEAN-TAK-1 C-2 / A-003, A-106] the DataSharing set trace of a clean-layer build.
//
// NDS_WMNET_DS_TRACE=<file> has always been the test switch that writes one line per consumed set (and per input) of the
// station: the gates and analysers under tools/, app20/tools/, k1/, y1/ compare stations, replays and the relay's L changes
// with it. The old derived layer C wrote it from inside; the clean layer C writes nothing (clean-room rule: no old trace format
// inside wp2/net_src_clean), so a build with BLT2_WM_LAYER=clean had no trace and the checks that read set bytes could not
// run. This file writes the same file from the session's own mirror of layer C (replay.cpp: the wmnet tap sees every set and
// every DS_OPEN a client hands out, the adapter's Step hook says which set the game consumed). It is layer-independent code:
// in an old-layer build it compiles to nothing (the old layer writes the file itself; two writers must never share it).
//
// File format (the old one, so every existing reader works; see the readers' parse functions, e.g. tools/mp_test/m5_dsstream.py
// load(), app20/tools/v22_replay_gate.py parse_trace()):
//   # wm_ds trace v1 mode=seq layer=clean
//   O seq 00000000 port=<p> bitmap=<aid bitmap, 4 hex> dl=<slot bytes> set_len=<4+dl*popcount(bitmap)> aid=<own aid> epoch=<ds_epoch>
//   B <epoch> <aid> <L> <K> <J> <open flags> <host kids at open>
//   C <step> <mono_us> <n> <seq 4 hex> <image hex>     one per consumed set, image = u16 session aid bitmap, u16 received bitmap,
//                                                      then dl bytes per aid of the session bitmap (absent slots zero)
//   I <step> <n> <index> <hex>                         the input this station pushed with that set (when the api tap is free)
//   E session_end <consumed> <inputs>                  at the end of the session
// The O and B lines are written when the first set of a DataSharing epoch is consumed (the old layer writes them at the
// game's Start); the `dsInfo` address of the old O line is 00000000 here (the session cannot see it). `S`, `F` and `H` lines
// of the old layer (stalls, relay-final and halts seen by layer C itself) are not written. Every consumed set is flushed to the
// file at once (a killed station keeps its last sets, FROZEN-NET E6-3). Size cap: NDS_WMNET_DS_TRACE_MAX_MB (default 512);
// past it the file gets one "# trace cap reached" line and no more C / I lines.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace wmnet {
struct DsOpen;
struct ApiCall;
}

namespace blt2::session::ds_trace {

// Session start (every session kind that can run DataSharing; not Single): opens NDS_WMNET_DS_TRACE when it is set and this is a
// clean-layer build. False + *err only when the file cannot be written. Truncates, as the old layer did per session.
bool open_from_env(std::string* err);
bool active();
// The adapter's Step hook, entry of every WM_StepDataSharing.
void note_step_entry();
// A DS_OPEN the client handed out (the wmnet tap).
void note_open(const wmnet::DsOpen& o);
// One consumed set (replay.cpp on_step): its key, received bitmap and the slots (popcount(recv_bitmap) * data_len bytes).
void note_consumed(uint32_t epoch, uint32_t n, uint16_t recv_bitmap, uint16_t data_len, const std::vector<uint8_t>& data);
// Session end: the E line, close.
void close();

// [3.7 P-YEREL-PARTI] The Party match's server recording (lansrv/src/party_rec.h; docs/v37/P-YEREL-PARTI.md), on every layer.
// The host registers it once at start (host/common/app_config_fill.h, builds that link lansrv). At every session start
// (open_from_env) of a Party session (a wmnet local peer) begin() says whether to record it (the app armed it: "Maçları kaydet"
// on; the host's begin leaves out a spectator's rebuild); then call() sees every client call through the single wmnet api tap (chained with the trace's own tap
// above when NDS_WMNET_DS_TRACE is set too; not while BLT2_IFTRACE owns the tap), and end() runs at close(). Nothing is installed
// when begin() says no: the session runs exactly as without it. Observation only (the calls, their arguments and results are
// untouched).
struct PartyTap {
  bool (*begin)() = nullptr;
  void (*call)(const wmnet::ApiCall&) = nullptr;
  void (*end)() = nullptr;
};
void set_party_tap(const PartyTap* tap);   // nullptr = none; the pointer must outlive every session
bool party_recording();                      // a Party recording is on in this session

}  // namespace blt2::session::ds_trace
