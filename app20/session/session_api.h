// app20/session/session_api.h -- header-only contract of session/ (owner: track A, "A's own").
//
// session/ is the engine side: it owns the melonDS console and layers A (wm_hle) and C (wm_ds_hle),
// the wmnet client, the party peer, save handling, pacing and the debug server (today wp2/src/*).
// It exists on the owner's Mac only (the three Nintendo-derived net_src files are not in the cloud
// repo), so B and C never build it. This header is here so that B and C can see where the in-match
// fields of UiFrameInput come from and what app/ hands over to start a game.
//
// This file contains no emulator, SDL or libnx include and can be included by app/ and host/. ui/
// must not include it (ui sees only ui/ui_input.h).
//
// Implementation notes for A (not for B/C):
//  * SessionConfig is applied with setenv() BEFORE wmnet::Config::from_env() runs, so wp2/net_src
//    stays byte-identical (U3_PLAN 3, row main.cpp).
//  * EngineSession::step() is today's wp2 loop body: poll_events -> party_on_frame -> RunSlice (one DS
//    frame). The host then uploads the two 256x192 textures, calls ram_view::read, runs the UI pass,
//    presents, and calls after_present() (drain_audio / net_pace_frame). Pacing and audio code are unchanged.
//  * Gate (U3-1): 20x create/destroy in one process gives the same --print-identity class and the same
//    first 600 frame hashes as a fresh process; fallback = relaunch self.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ui/ui_input.h"  // UiRamSnapshot is the shared in-match RAM type

union SDL_Event;  // forward declaration only (SDL2's tag); the real type is used inside host/ and session/

namespace blt2::session {

// ─────────────────────────────────────────── configuration ────────────────────────────────────────

enum class SessionKind : uint8_t {
  Single,        // the old single-player launch, byte for byte: JIT when the build has it, no --party, no relay
  Party,         // 2..8 players on this computer (Y1): in-process PartyPeer, --party N, input config file
  RoomHost,      // lobby room, this station is the parent: relay ticket + role "parent"
  RoomClient,    // lobby room, child
  // [v22-replay, additive] plays a recorded match (SessionConfig::replay_source): a fresh boot of the same build, the
  // first seed loaded at the end of frame 0, layer C fed with the recorded sets; no relay, no lobby, no save writes,
  // no game input. docs/V22_REPLAY_WIRE.md.
  Replay,
};

// ───────────────────────────── [v22-replay, additive] match replays (docs/V22_REPLAY_WIRE.md) ─────────────────────────
// The file side (.blt2rep, zstd, the store) is app/replay (replay_seam.h); the session sees it only through the two
// interfaces below, which app/ implements over replay::Recorder and replay::Reader (app/replay/replay_io.cpp). Plain
// std types (this header stays std-only). Every call runs on the emulation (main) thread.
struct ReplayBlob {
  std::string tag;                 // "melonds_state" (NDS::DoSavestate) | "layerc_session" (layer C) | "meta" (text)
  std::vector<uint8_t> bytes;
};
// One DataSharing set handed to layer C (wmnet::DsSet) and the DS frame it was handed out on.
struct ReplaySet {
  uint32_t ds_epoch = 0;
  uint32_t n = 0;
  uint32_t frame = 0;
  uint16_t recv_bitmap = 0;
  uint16_t data_len = 0;
  std::vector<uint8_t> data;       // popcount(recv_bitmap) * data_len bytes, aid order
};
// The state AFTER set next_n - 1 of ds_epoch was consumed, taken at the end of DS frame `frame`.
struct ReplaySeedPoint {
  uint32_t ds_epoch = 0;
  uint32_t next_n = 0;
  uint32_t frame = 0;
  // [DURUM-TEKRAR, additive] playback: the state a recording station loaded mid-match (DURUM-CEKIRDEK DC-4): loaded when
  // playback reaches next_n - 1 (the live console went on from it). Recording: a seed the session marks so (blob "inplace").
  bool in_place = false;
  uint32_t in_place_from = 0;   // [DURUM-TEKRAR] DC-4: the set the recording station was at when it loaded the state
};
enum class ReplayMarkKind : uint8_t { RoundStart = 1, RoundEnd = 2, StationLeft = 3, MatchEnd = 4 };   // = replay::MarkKind
struct ReplayMark {
  uint32_t ds_epoch = 0;
  uint32_t n = 0;                  // the last set consumed when the mark was seen
  ReplayMarkKind kind = ReplayMarkKind::RoundStart;
  uint8_t slot = 0;                // StationLeft: the aid whose input left the sets
};

// Recording (room, party and, since REPLAY-SP, single-player sessions). identity() comes first, once, before anything else.
class ReplaySink {
 public:
  virtual ~ReplaySink() = default;
  // the session's identity: BLT2_STATIC_IDENTITY, the class identity (64 hex each) and "interp" | "jit"
  virtual void identity(const std::string& static_id, const std::string& class_id, const std::string& engine) = 0;
  // [REPLAY-SIMID, additive] the simulation identity (sim static, sim class; 64 hex each), called BEFORE identity() when the
  // session has one (a known ROM in a build with a simulation identity); a sink that ignores it writes the 3.5 header as before
  virtual void sim_identity(const std::string& sim_static, const std::string& sim_class) {
    (void)sim_static;
    (void)sim_class;
  }
  virtual void seed(const ReplaySeedPoint& at, std::vector<ReplayBlob> blobs) = 0;   // moved in: no copy of the state
  virtual void set(const ReplaySet& s) = 0;
  virtual void mark(const ReplayMark& m) = 0;
  // [DURUM-TEKRAR, additive] a round point (format_rev 4): the console at the end of the frame whose last consumed set is
  // the round_start mark (at.ds_epoch, at.next_n - 1); blobs "melonds_state", "layerc_session", "meta" (the REPLAY-IDX
  // meta). The sink stores it as a patch off the emulation thread; a sink that ignores it writes a file without points.
  virtual void point(const ReplaySeedPoint& at, std::vector<ReplayBlob> blobs) {
    (void)at;
    (void)blobs;
  }
};

// What the UI asks of a playing replay (app/ writes it; the session reads it every step).
struct ReplayControls {
  bool paused = false;
  int speed = 1;                   // DS frames per presented frame: 1, 2 or 4 (audio muted above 1)
  uint32_t next_round = 0;         // bumped by "Sonraki tur": a change = jump to the next round
  uint32_t prev_round = 0;         // [DURUM-TEKRAR, additive] bumped by "Önceki tur": a change = jump to the previous round's start
  // [3.6 G-ONE-CIKAN-2, additive] bumped by an «Öne çıkan anlar» row: a change = play from the set (jump_e, jump_n). The session
  // loads the latest round start / point at or before it (the «Önceki tur» path) and runs unpaced to it (at most one round);
  // a target ahead in the same round only runs forward. A target outside the file plays from the nearest end.
  uint32_t jump = 0;
  uint32_t jump_e = 0, jump_n = 0;
};
// What the session reports back every step (app/ turns it into UiReplayPlayer).
struct ReplayProgress {
  bool started = false;            // the first seed is loaded and playing
  int round = 0;                   // 1-based; 0 before the first round start
  uint32_t t_ms = 0;               // DS frames since the first seed at 59.8261 Hz
  bool seeking = false;            // running unpaced to the next round ("İleri sarılıyor…")
  bool ended = false;              // every recorded set was consumed: paused on the last frame ("Tekrar bitti")
  bool can_next_round = false;     // a later seed or round_start mark exists
  bool can_prev_round = false;     // [DURUM-TEKRAR, additive] an earlier round's start exists (round 2 and later)
  bool points_failed = false;      // [G-SUNUCU-NOKTA, additive] a server replay's round point did not load (it plays from set 0)
  uint64_t sets = 0;               // sets consumed since the first seed
  // [3.6 G-ONE-CIKAN-2, additive] the last consumed set's key (key_valid: one was consumed) and a counter that changes whenever
  // the playback loads a state (a round jump, a seed, a point): the highlight list starts a new stretch then
  bool key_valid = false;
  uint32_t key_e = 0, key_n = 0;
  uint32_t loads = 0;
};
class ReplaySource {
 public:
  virtual ~ReplaySource() = default;
  virtual const std::vector<ReplaySeedPoint>& seeds() const = 0;    // file order = time order
  virtual const std::vector<ReplayMark>& marks() const = 0;         // sorted by (ds_epoch, n)
  // The blobs of seed k (decompressed, CRC-checked); next() then continues at that seed's (ds_epoch, next_n).
  // [v22-replay, PLAN §8.1 ruling 59] The bytes are not authenticated (no seal: replays are shared between installs; the
  // owner accepted the risk). The session loads them into melonDS (DoSavestate) and layer C and then runs its cheap
  // checks: the scheduler's event table after every state load, the codec rules of every set it feeds layer C.
  virtual bool load_seed(size_t k, std::vector<ReplayBlob>* blobs) = 0;
  virtual bool next(ReplaySet* s) = 0;   // the next recorded set, in (ds_epoch, n) order; false at the end
  virtual ReplayControls controls() const = 0;
  virtual void report(const ReplayProgress& p) = 0;
  // [v22-replay, additive] why the last load_seed failed ("" = no reason given)
  virtual std::string error() const { return std::string(); }
  // [REPLAY-SP, additive] true = a single-player recording: its "sets" are one per emulated DS frame (bitmap 1, 11 bytes:
  // the keys pressed, touch flag, touch x, touch y, the game's iteration counter at the frame's VBlank point; replay_rt::kStreamBytes) and nothing of it goes through layer C; the
  // seeds carry no layer C session. A replay session of such a file runs a single-player console (no net) and feeds
  // the recorded input to the console. Room and Party files are false.
  virtual bool input_stream() const { return false; }
  // [REPLAY-IDX, additive] the round index (app/replay/replay_index.h; docs/v35/REPLAY-IDX.md): snapshots of the console
  // at the round starts this replay reached, kept on the device beside the file (never in it). Room / Party files of
  // format_rev 2 only; a source without an index answers false / does nothing. A point is the state at the end of the
  // first emulated frame whose last consumed set is the round_start mark's (ds_epoch, n): the frame a fast-forward to that
  // mark ends on. Blobs as a seed's: "melonds_state", "layerc_session", "meta".
  //   index_begin  once at play start with the engine ("interp" | "jit"): true = the index is on for this playback
  //   index_wants  no point is stored (or being stored) for this mark: the session should take one
  //   index_store  the point (moved in; the source compresses and writes it off the emulation thread)
  //   index_load   the stored point (checked: CRC, this replay's content, this build, class and engine); false = fast-forward
  //   index_seek   after a successful load: next() continues at the first set after the mark
  //   index_drop   a loaded point the session refused (its own checks): deleted, never offered again
  virtual bool index_begin(const std::string& /*engine*/) { return false; }
  virtual bool index_wants(const ReplayMark& /*at*/) const { return false; }
  virtual void index_store(const ReplayMark& /*at*/, int /*round*/, std::vector<ReplayBlob> /*blobs*/) {}
  virtual bool index_load(const ReplayMark& /*at*/, std::vector<ReplayBlob>* /*blobs*/) { return false; }
  virtual void index_seek(const ReplayMark& /*at*/) {}
  virtual void index_drop(const ReplayMark& /*at*/) {}
};

// ───────────────────────────── [h265, additive] video export of a replay (docs/v31/w1_H265.md) ─────────────────────────
// A replay session given an AvSink plays headless, as fast as the machine runs, and hands every emulated DS frame and its
// audio to the sink instead of the screen and the sound device. It is the "Videoya çevir" export (host/desktop/video_export).
// The sink is called on the thread that steps the session, from inside step(): audio() with the SPU output of that frame
// (interleaved signed 16-bit stereo at kExportAudioHz, `frames` = sample pairs) FIRST, then video() once per emulated DS frame
// (the two 256x192 ARGB8888 screens, valid during the call only): an MP4 writer interleaves its tracks and would wait for
// audio that is queued behind the video call. Nothing is called while the replay boots or
// loads its seed. The session ignores ReplayControls in this mode (always 1x, never paused), paces nothing, opens no audio
// device and writes nothing to the save. The stub session produces a synthetic picture and a tone.
constexpr int kExportAudioHz = 33513982 / 1024;   // = kAudioFrequency (session/sdl_io.h): the SPU output rate
constexpr double kDsFrameHz = 59.8261;            // DS frames per second (33513982 / 560190)
class AvSink {
 public:
  virtual ~AvSink() = default;
  virtual void video(const uint32_t* top, const uint32_t* bottom) = 0;
  virtual void audio(const int16_t* stereo, uint32_t frames) = 0;
};

// ───────────────────────────── [SEY-8, additive] spectators (docs/v35/SEY-8.md, SEY_PROTOCOL.md) ─────────────────────────
// A spectator watches a running match of a dedicated-server room by REBUILDING it: its own ROM boots as the host seat of an
// in-process party room, the recorded setup block and association tables make the room the players' one, and layer C is
// fed the room's DataSharing sets from set 0 (then the live tail). The link to the relay (the spectator lane) runs on its
// own thread from spectator_link_start until stop(); a Party session given it in SessionConfig::spectator rebuilds the
// link's current session. Nothing of a spectator session is written: no save, no replay, no seed.
struct SpectatorConfig {
  std::string relay_addr;          // "host:port" (UDP) of the relay: the lobby's Spectating.launch
  std::string ticket;              // "b2t1.<id>.<secret>"
  std::string watch;               // this build's watch identity, 64 hex (its first 16 are watch8 in the HELLO)
  std::string rom_path;            // the ROM file (its SHA-1 goes into the HELLO, as the members announce it)
  bool next_session = false;       // SPEC_REQ NEXT_SESSION (watch the next match only) instead of FROM_START
  // [B5-2] a stored server replay (docs/v35/B5_PROTOCOL.md B.2) instead of a relay: the cached file's path (the app builds it,
  // never from a server string). The link then feeds the file's records to the rebuild as a relay would (no socket, no ticket,
  // no ROM hash); relay_addr / ticket are unused, `watch` must equal the file's watch8.
  std::string file_path;
  // [REPLAY-SIMID, additive] this build's simulation watch identity (64 hex, "" = none): a stored file with the key "sim8"
  // plays when its `sim` equals the first 16 of it (whatever its watch8); otherwise `watch` decides as before.
  std::string sim_watch;
  // [3.6 DURUM-UYGULAMA, additive] the round-start state transfer's seed session (docs/v36/DURUM-UYGULAMA.md): 0 = a plain
  // spectator (exactly as before); 1 = the match host's uploader (lobby SeedHost: no SPEC_REQ, uploads the core's containers);
  // 2 = a newcomer (lobby SpectateRoom "take" / RejoinRoom with "seed": waits for the host's answer, receives the base and
  // the J, hands them to this station's core, READY). A seed session accepts the WELCOME flags SPECTATE|SEED and SPEC_SEED
  // records; a plain spectator refuses both as before. Seed sessions start through seed_link_start (session/durum_link.h).
  int seed = 0;
  // [3.6 DURUM-UYGULAMA] seed == 2: this station's own seat comes back (RejoinRoom): the relay grants it without a question
  bool seed_own = false;
  // [DURUM-YOLLAR, additive] seed == 2 for the real "Oyuna dön" / "Yerine geç" (docs/v36/DURUM-YOLLAR.md): the same link
  // is the rebuild's spectator lane (SessionConfig::spectator), so it asks for the set stream from set 0 as a plain
  // spectator does (the rebuild's tables, setup and the fallback), and its agent leaves the sets to the rebuild: no
  // drain, no request from J (the rebuild skips the sets up to the J it loaded). false = the gates' newcomer as before.
  bool seed_rebuild = false;
  // [G-SUNUCU-NOKTA, additive] seed == 1: the server keeps the server replay's round points (its SeedHost answer said
  // `points`, docs/v36/G-SUNUCU-NOKTA.md): the uploader also sends the core's replay point (SPEC_SEED point P, a round start
  // as a delta against the previous one). false = never (a server that does not announce it, a LAN server).
  bool seed_points = false;
  // [G-SUNUCU-NOKTA, additive] a stored server replay (file_path) that starts at a round point of its .b5p instead of set 0:
  // the point's containers (the full one first, then each delta; the app read and checked the file), its key and the round
  // it starts (1-based). The rebuild holds the DataSharing open, the core opens the chain and loads it (durum_rt::offer_chain,
  // rebuild_load), the view goes on from the next set; a chain that does not load plays from set 0
  // (ReplayProgress::points_failed). Empty = from set 0 as before.
  std::shared_ptr<const std::vector<std::vector<uint8_t>>> point_chain;
  uint32_t point_epoch = 0, point_n = 0;
  int point_round = 0;
  // [3.7 T-CILA6 IZLE-SONRAKI-TUR, additive] a watcher of a running match on a build that does not replay a match from set 0 to
  // catch up (ruling 140 item 5; ruling 356: it watches from the next round with the round-start state): when that state does not
  // come for the match it joined (the relay offers no transfer, the transfer fails or the match ends first) its view ends with
  // "seed_next" instead of replaying from set 0, and the app waits for the next match. false = as before.
  bool watch_round_only = false;
};
// [3.6 DURUM-UYGULAMA, additive] what a seed session (SpectatorConfig::seed) is doing, for the app's screens (any thread).
struct SeedStatus {
  int role = 0;                    // SpectatorConfig::seed
  // the uploader: "wait" (no container yet) | "up" (one going up) | "idle" (all stored) | "off" (session ended)
  // the newcomer: "asked" | "granted" | "receiving" | "loading" | "ready" | "done" | "refused" | "missed" | "failed" |
  //               "match_end" | "host_gone" | "link" (the relay link failed)
  std::string phase;
  uint64_t bytes_done = 0, bytes_total = 0;   // the container in flight (up or down), 0/0 = none
  uint32_t uploads = 0, stored = 0, refused = 0;   // uploader: containers sent, stored, refused by the relay
  int last_status = -1;            // the newest STATUS code (seed_wire.rs `status`), -1 = none
  uint32_t misses = 0;             // newcomer: MISSED received
  uint32_t loads = 0;              // newcomer: the core loaded the J it handed
  uint32_t load_e = 0, load_n = 0; // the key of the newest load
  bool welcomed_seed = false;      // the relay's WELCOME carried SEED
  uint32_t j_seen = 0;             // uploader: J containers the core gave (one per Results screen: the silence rule's clock)
  uint64_t j_key = 0;              // [3.7 N-CILA] uploader: the newest J's key (ds_epoch << 32 | n): which Results screen it is
  int last_point = 0;              // uploader: the newest container's point, 1 = J (Results is up), 2 = R (a round runs), 0 = none
  // [G-SUNUCU-NOKTA] uploader: replay points (SPEC_SEED point P) the relay kept / did not keep (not in stored / refused)
  uint32_t points_stored = 0, points_refused = 0;
};
struct SpectatorStatus {
  std::string link;                // "hello" | "bound" | "rejected" | "closed" | "failed" | "stopped"
  std::string error;
  int reject = -1, bye = -1;       // REJECT / BYE reasons from the relay (-1 = none)
  bool room_end = false;           // SPEC_EVENT ROOM_END
  uint32_t ds_epoch = 0;           // the current session (0 = none yet)
  bool ready = false;              // SPEC_OPEN, SPEC_ASSOC and SPEC_SETUP of the current session are in
  int players = 0;                 // members in its setup block
  int host_engine = -1;            // SPEC_OPEN host_engine: 0 arm64 JIT, 1 interpreter, 2 x86-64 JIT
  uint32_t live_n = 0;             // the newest set the relay composed (SPEC_OPEN / SPEC_SETS live_n)
  uint64_t buffered = 0;           // received sets of the current session not played yet
  uint64_t records = 0, sets = 0, dgrams_rx = 0, rebinds = 0;
  uint32_t sessions = 0;           // SPEC_OPENs received
  // [REJOIN-1, additive] a returning station's link (docs/v35/REJOIN-1.md): the relay's answer to its REJOIN_READY
  int rejoin_live_aid = -1;        // SPEC_EVENT REJOIN_LIVE: the seat now driven by this station (-1 = not yet)
  uint32_t rejoin_from = 0;        // ... from this set (S)
  int rejoin_refused = -1;         // SPEC_EVENT REJOIN_REFUSED: the reason (1 not a statue, 2 no session, 3 taken, 4 off)
  uint32_t rtt_us = 0, rttvar_us = 0;   // the link's smoothed round trip to the relay (0 = no sample yet)
};
class SpectatorLink {
 public:
  virtual ~SpectatorLink() = default;
  virtual SpectatorStatus status() const = 0;   // any thread
  virtual void stop() = 0;                      // BYE QUIT, joins the network thread
  // [B5-FMT2, additive] a stored server replay (SpectatorConfig::file_path) has the device player's controls (pause, speed,
  // "Sonraki tur"): the app writes them, the rebuild reads them every step and reports its progress back (any thread). A
  // live link ignores both (the defaults). file_format(): 1 (B5-1) or 2 (B5-FMT2) for a stored file, 0 for a live relay.
  virtual void set_replay_controls(const ReplayControls& /*c*/) {}
  virtual ReplayControls replay_controls() const { return ReplayControls{}; }
  virtual void report_replay(const ReplayProgress& /*p*/) {}
  virtual ReplayProgress replay_progress() const { return ReplayProgress{}; }
  virtual int file_format() const { return 0; }
  // [3.6 DURUM-UYGULAMA, additive] a seed session's progress (SpectatorConfig::seed != 0); a plain link: role 0
  virtual SeedStatus seed_status() const { return SeedStatus{}; }
  // [3.7 N-CILA, additive] a newcomer whose state cannot come any more (the app learnt it from the lobby): the transfer ends as if the
  // relay had said HOST_GONE; nothing once the state has been handed to the core
  virtual void seed_give_up() {}
};
// nullptr + *error when the configuration is unusable (bad ticket text, watch identity, relay address, ROM file).
std::shared_ptr<SpectatorLink> spectator_link_start(const SpectatorConfig& cfg, std::string* error);
// [3.6 DURUM-UYGULAMA, additive] a seed session (cfg.seed 1 uploader / 2 newcomer; session/durum_link.h): the spectator lane
// to the relay plus the agent that moves this station's core's containers. nullptr + *error as spectator_link_start; the
// stub: always nullptr. SeedStatus through SpectatorLink::seed_status().
std::shared_ptr<SpectatorLink> seed_link_start(const SpectatorConfig& cfg, std::string* error);
// The watch identity of a canonical identity text (SEY_PROTOCOL §3): SHA-256("blt2 watch identity v1\n" || the text
// without its bios7= / bios9= lines), 64 lower-case hex.
std::string watch_identity_of(const std::string& canonical_text);

enum class EngineChoice : uint8_t { Auto, Interp, Jit };   // Auto = ruling 22: single-device modes JIT, rooms per lockstep class

struct SessionConfig {
  SessionKind kind = SessionKind::Single;
  EngineChoice engine = EngineChoice::Auto;

  std::string rom_path;
  std::string save_path;           // the data dir's saves/ file (app/ settings_store decides the folder)
  // [E-FREEBIOS] no BIOS fields: every session runs the built-in FreeBIOS and the generated firmware (ruling 283)
  std::string player_name;         // ASCII <= 10 (app::runner_name)
  std::string identity_mac;        // per-install guest MAC "00:09:BF:xx:xx:xx"

  // Room sessions (NDS_WMNET_*): filled from the lobby's LaunchInstruction
  std::string relay_addr;          // "host:port" of the UDP relay (NDS_WMNET_SERVER)
  std::string ticket;              // "b2t1.<id>.<secret>" (NDS_WMNET_TICKET)
  int slot = 0;                    // NDS_WMNET_SLOT
  std::string role;                // "parent" | "child" -> NDS_AUTO_BATTLE_ROLE host/client walk

  // Party sessions
  int party_players = 0;           // 2..8
  std::string input_config_path;   // blt2-input/1 file written by app/ input_config

  std::string keymap;              // NDS_KEYMAP string for P1's keyboard
  bool auto_battle_walk = true;    // NDS_AUTO_BATTLE_ROLE: walk the game's own menus until the lobby/battle menu
  // [3.5 KUCUK-4, ruling 255] Single only: the opening animation and the title are skipped under the boot fast-forward and the
  // session starts on the game's Select Mode (NDS_AUTO_BATTLE_ROLE=menu, walk::Role::Menu); input only, the game is not patched
  bool skip_intro = false;
  bool audio_mute = false;         // BLT2_AUDIO_MUTE (tests)
  bool headless = false;           // CLI mode / tests: no audio device pacing
  int debug_port = 0;              // --port (flow tools); 0 = off

  // ---- A1 additions (additive; docs/U3_A1_SESSION.md 3) ----
  int instance = 0;                // --instance-index: guest MAC offset + log label (rooms: the slot, as the launcher)
  std::string room_name_label;     // NDS_WMNET_NAME (relay log label; the player name when empty)
  bool audio_device = true;        // false = no SDL audio device (BLT2_AUDIO=none): frame-timer pacing, as headless runs
  uint64_t max_frames = 0;         // stop after this many DS frames (tests; 0 = never) -> phase Ended
  int frame_hashes = 0;            // tests (R1 soak): record a 64-bit hash of both screens for the first N DS frames
  std::vector<std::pair<std::string, std::string>> extra_env;   // tests / BLT2_RUNNER_ENV: set before create, restored at destroy

  // ---- [v22-party, additive] V22 online party (docs/V22_PARTY_NET.md 8b) ----
  // Room sessions: this device's virtual players of the room (LaunchInstruction.party.size(), 1..7; 0 = none). Pads
  // P2..P(n+1) of `input_config_path` (the Y1 blt2-input/1 file) drive them; their keys go to the relay with each
  // DataSharing input (PARTY_INPUT). P1 stays this console (keyboard + first pad, touch). No in-process peer.
  int room_party_players = 0;

  // ---- [v22-replay, additive] match replays (docs/V22_REPLAY_WIRE.md) ----
  // Room, party and single-player sessions: record the match into this sink (null = not recorded). Replay sessions:
  // what to play (required).
  std::shared_ptr<ReplaySink> replay_sink;
  std::shared_ptr<ReplaySource> replay_source;
  // [h265, additive] Replay sessions only: export to video (see AvSink above). Null = a normal replay. [3.7 P-ANLAR] also a Party session
  // that rebuilds a stored server replay (`spectator` with a file link).
  std::shared_ptr<AvSink> av_sink;
  // tests: one line per consumed set with the game digest (BLT2_REPLAY_DIGEST does the same; "" = off)
  std::string replay_digest_log;
  // [v3 app polish, V2-2] the Kurulum's ROM must be the very image it accepted: true (a v3 build) = create fails with an
  // error that starts "rom_unknown" when the loaded image (after the trimmed tail is restored) is not the European image
  // by SHA-1 (rom_known, computed anyway). The Kurulum trusts a remembered ROM by its size and time; a same-size change
  // with the old time (cp -p, rsync -t) would otherwise start once. The stub session ignores it.
  bool require_known_rom = false;
  // [v3 T2, additive] ruling 69 F2: a room session in a room with host migration (the app's BLT2_HOSTMIG and the room's
  // caps). Only then does set_match_host_gone act, a REJECT of an already welcomed station say ROOM_CLOSED (6: the relay
  // retired this station's ticket, stage 2 S2-5) and the relay link's state changes raise RelayLink. false = T1.
  bool hostmig = false;
  // [SEY-8, additive] a Party session given a spectator link rebuilds the link's current match (see SpectatorLink):
  // party_players = the members of its setup block, engine = the host's (SPEC_OPEN host_engine). Null = a local party.
  std::shared_ptr<SpectatorLink> spectator;
  // [REJOIN-1, additive] with `spectator`: this station is the dropped player of seat `rejoin_aid` (0..7) returning to
  // the running match (docs/v35/REJOIN-1.md). It rebuilds the match like a spectator; at the live edge it asks the relay
  // for its seat (REJOIN_READY) and from the agreed set on its local keys drive that seat (REJOIN_KEYS), never this
  // host-seat DS; a child's own view in battle (route A). -1 = a plain spectator.
  int rejoin_aid = -1;
  // [BOT-1, additive; docs/v35/BOT-1.md] the takeover rule: a computer player's seat whose records carry the relay's
  // takeover mark becomes a human seat at a Results screen (every station of a takeover room runs it: players, spectators,
  // returning stations, replays). false = the session before BOT-1 (nothing read or written).
  bool takeover = false;
  // [BOT-1] with `spectator`: this station is a newcomer for a computer player's seat; it rebuilds and watches the match,
  // asks for the lowest free computer seat at the live edge (TAKE_READY) and drives the seat it gets from the agreed set on;
  // the seat is its own from the next round start (SessionStats::take_state). rejoin_aid is ignored then.
  bool take_seat = false;
  // [3.6 DURUM-UYGULAMA, additive] the round-start state transfer (O-033; docs/v36/DURUM-UYGULAMA.md) for this session:
  // the same switch as BLT2_DURUM=1 (either turns it on), so the consoles, Android and iOS reach it the way the desktop
  // does. false = the session exactly as before (nothing captured, nothing loaded).
  bool durum = false;
  // [3.7 P-ANLAR, additive] with `spectator` on a stored replay (SpectatorConfig::file_path): this rebuild also takes the state of every
  // round start it plays (the round points of a file that came without them, or with another build's: «Analiz» writes them beside the
  // replay). Read with round_point_take(). The states are read between frames: the rebuilt match is the same with and without.
  bool round_points = false;
};
// [3.7 P-ANLAR] the next round start state a round_points session made since the last call (false: none): the session's first one is a
// whole state, then seven deltas, each against the one before (`full` false), and so on (a jump opens at most eight: the server's own
// .b5p has the same shape), in the order of the rounds. Nothing is lost while it is
// called at least once per round start; a state that could not be made is missing, and then the next one is a whole state. Any thread.
struct RoundPoint {
  uint32_t epoch = 0, n = 0;
  bool full = true;
  std::vector<uint8_t> box;   // the "B2DZ" container (session/durum_box.h)
};
class RoundPointTake {
 public:
  bool next(RoundPoint* out);   // the stub session: always false

 private:
  uint64_t serial_ = 0;
  uint32_t last_e_ = 0, last_n_ = 0;   // the newest round start handed out
  int since_full_ = 0;
  bool have_ = false;
};

// ── [3.6 DURUM-UYGULAMA, additive] the app's side of the state transfer (process-wide, any thread; the stub: no-ops) ──
// The app's part of a host's J container (the bets' board, ui/bahis.h; <= 32 KiB text, newer replaces older).
void durum_set_app_part(const std::string& text);
// The host's OK on Results is held (its A and touch do not reach the game while the waiting screen is up) while a granted
// newcomer is not READY; the app sets it and clears it (ruling 287 items 1 and 4).
void durum_set_ok_hold(bool on);
// [3.6 TURBO-BOMBA, TURBO-AYAR ruling 292] the turbo bomb (docs/v36/TURBO-AYAR.md). bomb_turbo_allow: the value the app gives every
// frame (AppMachine::bomb_turbo_in_force: DS frames the A button is pressed and then released, 1..4; 0 = off: the player's "Turbo bomba"
// setting off, no room, a room with turbo off, an older server, a local Party, a replay). There is no separate turbo key: while the
// value is on and the player holds the bomb key itself (the DS A button from this device's keyboard, pads or touch controller, exactly
// what the game would get), the session turns that hold into presses (bomb_turbo_pressed) in the battle scene only. The game and the
// network see ordinary key data. Off: the A button reaches the game exactly as before.
void bomb_turbo_allow(int half);
// The rhythm: frame `n` of a hold of the bomb key (0 = the frame it went down) -> A pressed? [3.6 S-HAZIRLIK, ruling 302: "gecikme
// koyma"] There is no first-press window any more (kBombTurboFirstPress = 0; until ruling 302 the player's own first press lasted 10
// frames, so a tap stayed one press): the repeat starts on the first held frame, `half` frames down and `half` frames up, again and
// again (2: A down on frames 0-1, up on 2-3, down on 4-5 ...: 15 presses a second). The owner knows a short tap (more than `half`
// frames) will therefore often put down two bombs. A non-zero kBombTurboFirstPress still means "the first press lasts at least that
// many frames" (it is stretched to one full `half` so the pattern always starts with a press). `half` outside 1..4: the hold as it is.
// [3.7 T-CILA6, ruling 357] the session no longer runs this fixed rhythm: v22_ram.h BombTurboRule holds each press until its bomb shows
// and passes the real key through on a bomb or while carrying one (the turbo only puts bombs down); this stays the rhythm's reference.
constexpr uint32_t kBombTurboFirstPress = 0;   // ruling 302: no delay (was 10 = a sixth of a second)
constexpr bool bomb_turbo_pressed(uint32_t n, int half) {
  if (half < 1 || half > 4) return true;
  const uint32_t first = kBombTurboFirstPress > uint32_t(half) ? kBombTurboFirstPress : uint32_t(half);   // the first press, at least one `half`
  if (n < first) return true;
  return ((n - first) / uint32_t(half)) % 2u == 1u;
}
// After this station's core loaded a host's J: the app part that came with it (once per load; false = none since the last
// call), and the restored scorecard's tracker serial (UiKarne::tracker after the load; 0 = the card was refused).
// session_control.h hands both to the app (AppMachine::on_durum_loaded).
bool durum_take_loaded(std::string* app_part, uint32_t* tracker);

// ───────────────────────────────────────────── live data ──────────────────────────────────────────

struct SessionStats {
  uint64_t frames = 0;             // DS frames emulated since create
  float present_fps = 0;           // presented DS frames per second over the last second (FPS counter)
  float emu_ms_avg = 0;            // emulator ms per frame (RunSlice), last second
  float emu_ms_p99 = 0;
  uint32_t audio_underruns = 0;
  // [3.6 PS4-MIK-YOK-YAZI, additive] the game's sound device: how many opens failed, and whether there is no device right now (a
  // statistics copy for the host's warning; nothing in the session reads it)
  uint32_t audio_open_fails = 0;
  bool audio_device_missing = false;
  int input_delay_L = -1;          // lockstep L from DS_OPEN (frames); -1 until known / not a room session
  int own_rtt_ms = -1;             // wmnet client stats; -1 unknown
  int relay_reject_reason = -1;    // >= 0: the relay refused this build (REJECT 4 = BUILD_MISMATCH) -> app/ shows the card
  std::string relay_state;         // "connecting" | "connected" | "stalled" | "gone" | "" (debugging)
  double match_timer_ratio = 0;    // game timer / wall clock, ~1.000 in a healthy lockstep match (flows)
  // [B15, additive] a late-fill relay is substituting this station's records (session/net_late.h): the UI shows the
  // small network icon on this player's own screen
  bool net_late = false;
  // [BOT-1, additive] SessionConfig::takeover: the running match's computer seats (aid bitmap) not in the member byte, as
  // this station's game shows them (0 outside a match); a newcomer's state (-1 not a newcomer, 0 watching, 1 seat given,
  // 2 playing it) and its seat (-1 none yet)
  uint8_t com_seats = 0;
  // [GEC-1, additive] the running match's EMPTY seats (aid bitmap, kind 0) not in the member byte, as this station's game
  // shows them (0 outside a match and in a team match: docs/v35/GEC-1.md)
  uint8_t free_seats = 0;
  int take_state = -1;
  int take_aid = -1;
};

enum class SessionPhase : uint8_t {
  Booting,     // boot fast-forward / auto-battle walk (UI shows the room with "Açılıyor…")
  InGame,      // the walk ended; the game's own menus / the battle are on screen
  Ended,       // game quit itself (in-game Quit) or the session was asked to stop
  Crashed,
};

enum class SessionEventKind : uint8_t {
  PhaseChanged,   // phase = new phase
  Rejected,       // relay refused (reason in stats.relay_reject_reason): app/ raises ProblemCode::BuildMismatch
  GameQuit,       // the game returned to its multiplayer menu by itself ("in-game Quit")
  Error,          // text = message; the session cannot continue
  // [SW-2D S2, additive] BLT2_RENDERER=gl builds: the game started a display capture, which the GL renderer does not
  // run (the S1 capture tripwire, fail closed). The session stopped emulating at once (phase Crashed); app/ leaves the
  // room and shows ProblemCode::RendererStopped with `text` as the detail. Never raised by soft builds.
  RendererStopped,
  // [v3 T2, additive] ruling 69 F2 (SessionConfig::hostmig rooms only): after set_match_host_gone(true) the game reached
  // its first host-driven screen (The Result, the rematch Confirm Rules, a battle-setup screen) or the 60 s watchdog fired
  // (v22::HostGoneWatch); `text` = "scene 0x14" | "watchdog (scene 0x13)". app/ ends the session, keeps the seat and shows
  // "Maç bitti: host ayrıldı". The session itself keeps running until app/ stops it (it only read RAM).
  MatchOverHostGone,
  // [v3 T2, additive] (SessionConfig::hostmig rooms only) the relay link's state changed: `text` = SessionStats::relay_state
  // ("connected" | "stalled" | "gone" | ...). app/ uses "gone" for the LAN re-home rule (plan §3 F2).
  RelayLink,
  // [SEY-8, additive] a spectator session's view ended (SessionConfig::spectator): `text` = "closed" (the match's
  // DataSharing session closed), "result" (The Result after the host left: the match is over), "room_end", "parent_lost",
  // "link" (the relay link failed), or "diverged: <why>" (this machine did not play the same match: the card). The
  // session stops emulating; app/ ends it.
  SpectateEnd,
  // [BOT-1, additive] SessionConfig::takeover: the computer seats or a newcomer's state changed (SessionStats::com_seats,
  // take_state, take_aid; `reason` = take_state, `text` = "com=<mask> aid=<aid> free=<mask>" [GEC-1: free_seats]). Information for app/ (PollRoom.com, the
  // newcomer's cards); nothing to do for a host that ignores it.
  TakeOver,
};

struct SessionEvent {
  SessionEventKind kind = SessionEventKind::PhaseChanged;
  SessionPhase phase = SessionPhase::Booting;
  int reason = -1;
  std::string text;
};

// Raw frame access for the host's texture upload (256x192 each, valid until the next step()). Pixel format: the
// melonDS soft renderer's 32-bit words, uploaded today with SDL_PIXELFORMAT_ARGB8888 (wp2 sdl_io; A1 note).
// [SW-2D S2, additive] Kind::GlTextureArray (BLT2_RENDERER=gl): no CPU pixels (top/bottom are null); `gl_texture` is the
// GL renderer's output, a GL_TEXTURE_2D_ARRAY in the host's (the one) GL context, RGBA8 256x192, layer 0 = top screen,
// layer 1 = bottom screen, texture row 0 = DS line 0, nearest filtering. Soft builds only ever return CpuPixels.
struct FrameView {
  enum class Kind : uint8_t { CpuPixels, GlTextureArray };
  const uint32_t* top = nullptr;
  const uint32_t* bottom = nullptr;
  int width = 256;
  int height = 192;
  Kind kind = Kind::CpuPixels;
  uint32_t gl_texture = 0;
};

// ───────────────────────────────────────────── the session ────────────────────────────────────────

class EngineSession {
 public:
  // Creates the console, applies `cfg` (setenv before wmnet::Config::from_env), loads ROM + save.
  // Returns nullptr and fills `error` on failure (app/ turns it into ProblemCode::LaunchFailed/FilesMissing).
  static std::unique_ptr<EngineSession> create(const SessionConfig& cfg, std::string* error);
  virtual ~EngineSession() = default;   // destroy = drop the unique_ptr: flushes the save, joins the wmnet thread

  // One DS frame (today's poll_events -> party_on_frame -> RunSlice). Never blocks on the UI.
  virtual void step() = 0;
  // After the host presented: drain_audio / net_pace_frame (unchanged pacing code).
  virtual void after_present() = 0;

  virtual FrameView frame() const = 0;
  virtual const SessionStats& stats() const = 0;
  virtual SessionPhase phase() const = 0;
  virtual std::vector<SessionEvent> take_events() = 0;

  // The raw SDL event router of the host forwards events here when the game owns the keys
  // (party.cpp/sdl_key_bit handlers stay as they are). Returns true if consumed.
  virtual bool handle_sdl_event(const SDL_Event& e) = 0;
  // Tab menu open: the game receives all-released keys; multiplayer keeps running (lockstep),
  // single/party may pause (set_paused).
  virtual void set_input_blocked(bool blocked) = 0;
  virtual void set_paused(bool paused) = 0;
  virtual void set_sound_on(bool on) = 0;

  // Read-only view of ARM9 main RAM (4 MiB, mask 0x3FFFFF) for ram_view; valid after step().
  virtual const uint8_t* main_ram() const = 0;
  virtual uint32_t main_ram_size() const = 0;

  // ---- A1 additions (additive; docs/U3_A1_SESSION.md 3). Not pure: a session without them (the cloud stub,
  // session_stub.cpp) keeps compiling; the real session overrides every one. ----
  // true when the loaded ROM is the EU YB2P image the ram_view addresses belong to (SHA-1 checked at create)
  virtual bool rom_known() const { return false; }
  // convenience: ram_view::read(main_ram(), main_ram_size(), rom_known(), out) (defined below). Declared `inline` here
  // (task E): a non-inline declaration made it the class's key function, so GCC emitted the vtable, and with it a
  // reference to ram_view::read, into every translation unit that includes this header (app_tests did not link on Linux).
  inline virtual bool read_ram(UiRamSnapshot& out) const;
  // the network identity this session presents (64 hex) and its canonical text (what --print-identity prints)
  virtual std::string identity() const { return std::string(); }
  virtual std::string identity_text() const { return std::string(); }
  virtual bool jit() const { return false; }
  // tests: the hashes recorded with SessionConfig::frame_hashes (one per emulated DS frame, boot turbo included)
  virtual const std::vector<uint64_t>& frame_hashes() const {
    static const std::vector<uint64_t> none;
    return none;
  }
  // the debug-port handler (`frontend_stats`, `keys`, `read_mem`, `party`, ...) for a host that runs its own
  // automation port; returns the JSON reply line. Emulation thread only.
  virtual std::string debug_command(const std::string& json_line) {
    (void)json_line;
    return "{\"error\":\"unknown cmd\"}";
  }

  // ---- [task E, additive] v2.1. Not pure, empty defaults (like the A1 additions). ----
  // V21-SES: the game volume 0..100 (Settings::volume). Scales the samples on the host side only (session/audio_gain.h,
  // in the SDL audio callback): the emulated game, lockstep, pacing, queue depth and the audio stats never see it.
  // The host calls it at session start (beside set_sound_on) and on every AppRequests::volume.
  virtual void set_volume(int percent) { (void)percent; }
  // [3.5 SES-AYRI-1] the game's music and its sound effects 0..100 (Settings::music_volume / effects_volume): gains in the
  // core's mixer (wp2/patches/0006, SPU::SetMixGains) on this device only; never in a set, a savestate, a recording or the
  // room's view. They multiply with set_volume (applied later, on the device's samples). The host calls it at session start
  // (beside set_volume) and on every AppRequests::mix_volume.
  virtual void set_mix_volumes(int music_percent, int effects_percent) { (void)music_percent; (void)effects_percent; }
  // V21-OK: the round-end waiting screen and who pressed A; the contract is at UiOkWait (ui/ui_input.h). The host
  // calls it after step() in Match / MatchMenu and copies `out` into UiMatch::ok_wait. Returns out.active.
  virtual bool read_ok_wait(UiOkWait& out) const {
    out = UiOkWait{};
    return false;
  }

  // ---- [v22-s1, additive] v2.2 (docs/U3_RAM_V22.md, docs/V22_S1.md). Not pure, empty defaults. ----
  // V22-BGUARD: the contract is at UiLeaveGuard (ui/ui_input.h). The host calls it after step() in Match / MatchMenu,
  // copies `out` into UiMatch::leave_guard and routes keys and pads to the UI while out.asking. Returns out.asking.
  virtual bool read_leave_guard(UiLeaveGuard& out) const {
    out = UiLeaveGuard{};
    return false;
  }
  // The card's answer (AppRequests::leave_guard_answer): true = let one B through to the game if the screen is still
  // the one that asked, false = drop it. Either closes the card.
  virtual void answer_leave_guard(bool leave) { (void)leave; }
  // [v3.1 BAHIS2, additive] The DS keys the devices of this machine's players hold now (contract at UiLocalKeys, ui/ui_input.h):
  // P1 (the keyboard and the first pad) and, in a room with party guests, P2.. . The host calls it after step() in Match /
  // MatchMenu and copies `out` into UiMatch::local_keys; the dead player's direct pick (ui/bahis.h) reads only its edges. Room
  // sessions only (the other kinds, the stub: n = 0). Read only; the game still gets the same keys. Returns out.n > 0.
  virtual bool read_local_keys(UiLocalKeys& out) const {
    out = UiLocalKeys{};
    return false;
  }
  // [v3 T2, additive] ruling 69 F2: the lobby says the running match's host became a relay host statue (RoomDetail::match
  // host_statue, the parent is another station). From then on the session watches the scene (v22::HostGoneWatch) and
  // raises MatchOverHostGone at the first host-driven screen. Only in SessionConfig::hostmig room sessions; never writes
  // emulated state. Default: nothing (the stub, sessions without host migration).
  virtual void set_match_host_gone(bool gone) { (void)gone; }
  // ---- [v3.1 KARNE, additive] the Maç Karnesi (PLAN 8.1 rulings 101-102; contract at UiKarne, ui/ui_input.h) ----
  // The per-game report card, tallied from the emulated RAM (read only, once per emulated frame) by session/karne_ram.*.
  // The host calls it after step() in Match / MatchMenu and copies `out` into UiMatch::karne. Returns out.show (The Result
  // screen of a tracked game). Default: nothing (the stub fakes it with its `karne` verb).
  virtual bool read_karne(UiKarne& out) const {
    out = UiKarne{};
    return false;
  }
  // U3I-5 decision 1b (PLAN 8.1 ruling 50) is internal to the real session: after the profile loads and before any
  // Recruiting/Join opens, SessionConfig::player_name is written into the in-game profile name in emulated RAM (the
  // save is backed up once first). Nothing to call; the session's debug command `v22` reports it.
};

// ---- A1 additions: process-level entry points (the host's main() calls these) ----
// True when argv is a blt2_runner command line (--rom, --print-identity, --cli, or any runner flag): the binary then
// behaves exactly like blt2_runner (CLI mode: its own stacked window, its own loop). The host's main() does
//   if (blt2::session::is_cli_invocation(argc, argv)) return blt2::session::cli_main(argc, argv);
bool is_cli_invocation(int argc, char** argv);
int cli_main(int argc, char** argv);
// SDL hints that must be set before SDL_Init (the party pad hints, U2-1: the same list in every mode now that the
// UI and the game share one SDL). The host calls this once before SDL_Init.
void sdl_hints_before_init();
// Only one EngineSession may exist at a time (process-wide emulator/layer-A state); create() fails otherwise.
bool session_alive();
// [v22-replay, additive] true when this build can play replays: layer C carries the replay hook (request R1 of
// docs/V22_REPLAY_WIRE.md, detected at configure time as BLT2_LAYERC_REPLAY). Recording works either way. The cloud
// stub plays a synthetic picture and says true.
bool replay_playback_supported();

// U3-3 integration (additive): the network identity a ROOM session of this build presents, computed without a
// console (the Home pill, the REJECT 4 card, Gelişmiş/Hakkında). Same code path as EngineSession::create with
// EngineChoice::Auto in a room (ruling 38): JIT when this build's JIT is a lockstep-class member, else the
// interpreter -- which both print the same class identity, so `id` does not depend on that choice. [E-FREEBIOS] Every
// build runs the built-in FreeBIOS and the generated firmware, so there is one class per build. While a session is
// alive it returns that session's identity and touches nothing.
struct IdentityProbe {
  std::string id;          // 64 hex: the room/class identity
  std::string text;        // its canonical text (what `blt2 --print-identity` prints before `identity=`)
  std::string static_id;   // the static source identity (BLT2_STATIC_IDENTITY), 64 hex
  bool jit_available = false;   // this build has the JIT at all
  bool room_jit = false;        // a room session would run the JIT (Auto)
  std::string watch;            // [SEY-8, additive] watch_identity_of(text): the spectators' admission identity (64 hex)
};
// The FreeBIOS and generated-firmware hashes are part of the identity (the same on every station).
bool probe_identity(IdentityProbe* out, std::string* error);
// [REPLAY-SIMID, additive] the simulation identity of a class identity this process computed (a probe above or a session):
// the sim static, the sim class (device recordings) and the sim watch (server recordings; first 16 hex = "sim8"), 64 hex
// each. False (nothing written) for a class it never computed, and in a build without a simulation identity (the stub, a
// build without the generated header): the replay code then keeps the room-identity rule. session/sim_identity.h.
bool sim_identity_for(const std::string& class_id, std::string* sim_static, std::string* sim_class, std::string* sim_watch);

// ───────────────────────────────────────────── ram_view ───────────────────────────────────────────

namespace ram_view {

// The U3_RAM 5a read, ~60 byte loads per frame, run on the emulation thread right after step():
//   table 0x02137584 + 4*slot -> object; x = s16 +0x04, y = s16 +0x06 (+8, +24 into the stacked picture);
//   alive/dying/visible from the OBJECT (+0x1CA == 6, +0x0C == 0), never the alive array alone;
//   kind (+0x1CC: 2 = CPU) only for slot < n with a valid pointer; guard: n = u8 0x021375F4 in 2..8,
//   pointer in 0x02200000..0x023FFFFF 4-aligned, +0x58 == 1, +0x59 == 1, +0x5B == slot+1, u16 +0x1C8 == slot;
//   any failure -> out.valid = false (no tags that frame). Addresses are keyed on the EU YB2P ROM hash:
//   `rom_known` false -> always out.valid = false. Never caches object addresses.
// Returns out.valid.
bool read(const uint8_t* ram, uint32_t ram_size, bool rom_known, UiRamSnapshot& out);

// [3.7 X-GIRIS H-125] the host's "Recruiting" (the game's own lobby before a match) and the aids that are in it now (bit = aid 1..7; the
// game's lobby table, as the spectators' rebuild counts them). open false on every other screen. Returns out.open. Read only.
struct Recruit {
  bool open = false;
  uint8_t in = 0;
};
bool read_recruit(const uint8_t* ram, uint32_t ram_size, bool rom_known, Recruit& out);

// [3.7 P-OZET3] the round's exit and the field around it, for the analysis and the summary («Bahtsız»). 15 x 21 tiles over both screens, the
// bridge between them is rows 9..11; a seat's tile: ((x + 8) / 16 - 1, (y + 8) / 16 - 2). The caller knows from the card (UiKarne::key_mode)
// that the round has an exit. `map`: the live tile map was read (it marks the exit on the same tile, else it is not believed); `solid` =
// stone or a brick still standing. Without it only the exit's tile is known. false: no exit's tile.
struct ExitField {
  static constexpr int kColumns = 15, kRows = 21;
  int column = -1, row = -1;
  bool map = false;
  bool solid[kColumns * kRows] = {};
  bool covered() const { return map && column >= 0 && solid[row * kColumns + column]; }   // still under its brick: nobody can see it
};
bool read_exit(const uint8_t* ram, uint32_t ram_size, bool rom_known, ExitField& out);

}  // namespace ram_view

inline bool EngineSession::read_ram(UiRamSnapshot& out) const {
  return ram_view::read(main_ram(), main_ram_size(), rom_known(), out);
}

}  // namespace blt2::session
