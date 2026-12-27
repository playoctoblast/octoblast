// app20/session/spect_session.h -- [SEY-8] the spectator's session: the inputs-only rebuild of a dedicated-server room's
// match (docs/v35/SEY-8.md; protocol docs/v31/SEY_PROTOCOL.md §8.3, §9, §10 on w9/sey4; carried from the SEY-2 spike's
// rebuild and SEY-0's live pacing, w9/sey2 and w9/sey0). Session-internal: emu_session.cpp is the only caller. One
// instance per process; every function runs on the emulation thread.
//
// A Party session given SessionConfig::spectator boots this machine's own ROM (and BIOS or FreeBIOS) with the host's
// engine as the HOST SEAT of a party room whose virtual children associate, in each BSS, under the recorded aids, MACs,
// SSIDs and MB request data (names and colours) of the real room (SPEC_ASSOC: the match and the lobby table). At the
// host's battle setup (phase 5) the recorded setup block goes over the game's own; from the DataSharing open on, layer C
// is served the room's sets from set 0 (the link's SPEC_SETS) under the recorded L, this station's own input discarded.
// Its own record of every input is compared with the real host's (aid 0 of the set L later): a difference is a
// divergence and ends the view with the card. LEFT events disassociate a virtual child at their set; after HOST_STATUE the
// host seat follows the statue (ruling 161) and the view ends at The Result, as the players' match does.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "session/replay.h"
#include "session/session_api.h"

namespace blt2::session::spect_rt {

// Before core_start (create(), Party kind): the link's current session must be ready (open, tables, setup). Out: the
// party size to create (host + one virtual child per lobby or match child), the engine (true = interpreter), the
// recorded host's name (ASCII). False + *err otherwise.
// [REJOIN-1] rejoin_aid >= 0: SessionConfig::rejoin_aid (a returning station of that seat; -1 = a plain spectator).
bool prepare(std::shared_ptr<SpectatorLink> link, int rejoin_aid, int* party_players, bool* interp, std::string* host_name,
             std::string* err);
// Right after party_install: wraps the party peer (layer A keeps the virtual children, layer C gets the recorded sets).
bool install(std::string* err);
bool active();
// the host's A on Recruiting (ORed into the walk's keys), and nothing else
uint16_t keys();
// after every emulated frame
void frame_end(const replay_rt::Env& env);
replay_rt::StepPlan plan();
bool stop_early(double elapsed_ms);
// a view that ended since the last call: true + *why (SessionEventKind::SpectateEnd text)
bool take_end(std::string* why);
// the layer C epoch the digest writes under: the recorded session's (tests compare with the players' digests)
uint32_t digest_epoch(uint32_t local_epoch);
std::string debug_json();
void reset();
// [REJOIN-1; docs/v35/REJOIN-1.md] true while this spectator session is a returning player's (SessionConfig::rejoin_aid):
// its local keys (rejoin_local_keys, every publish) go to the relay for its seat, never to this host-seat DS.
bool rejoin_active();
void rejoin_local_keys(uint16_t pressed);
// [3.7 M-DONUS RJ-TOUCH] the returning / taking player's DS touch (bottom screen, x < 256, y < 192), every publish: it goes to the relay
// for its seat next to the keys (spect_link.h kRejoinTouchTag), never to this host-seat DS
void rejoin_local_touch(bool down, uint16_t x, uint16_t y);
// [BOT-1; docs/v35/BOT-1.md] prepare's rejoin_aid == kTakeAid: a newcomer for a computer player's seat (SessionConfig::
// take_seat). take_state: -1 not a newcomer, 0 watching (no seat yet), 1 seat given (it turns human at the next round start),
// 2 playing it; take_aid: the seat (-1 before the relay gave one).
constexpr int kTakeAid = 8;
int take_state();
int take_aid();
// [3.7 T-CILA6 TURBO-FIRLATMA] the seat this station plays on the rebuild (a returning player's own seat, a newcomer's given seat; -1
// none yet / not one): the turbo bomb reads that seat's bomber
int rejoin_seat();
int take_free();   // [GEC-1] the empty seats a newcomer asked for (TAKE_READY free_mask; 0 = none or not asked yet)
// [DURUM-YOLLAR; docs/v36/DURUM-YOLLAR.md] a returning player / a newcomer whose link is a seed agent (SpectatorConfig::
// seed_rebuild): the rebuild holds the DataSharing open for the room host's state and loads it (durum_rt::rebuild_load), or
// plays from set 0 when the transfer ends otherwise. seed_session(): known at prepare (emu_session begins the core for it);
// seed_state(): 0 none, 1 holding, 2 the host's J loaded, 3 released (from set 0)
bool seed_session();
int seed_state();
// [3.6 A-YERINE-GEC H-120] a returning / taking station playing its seat (REJOIN_LIVE): its round trip to the relay (the spectator
// link's smoothed RTT, ms; the station has no wmnet client), -1 otherwise
int own_rtt_ms();

}  // namespace blt2::session::spect_rt
