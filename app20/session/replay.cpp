// app20/session/replay.cpp -- see replay.h ([v22-replay], docs/V22_REPLAY_WIRE.md).
#include "session/replay.h"

#include "session/ds_trace.h"   // [3.6 H-IZ-GUNLUK] NDS_WMNET_DS_TRACE of a clean-layer build

#include "NDS.h"

#include "adapter.h"
#include "wm_layer.h"   // layer C: old or clean (BLT2_WM_LAYER)
#include "wm_net.h"
#include "session/v22_ram.h"
#include "session/spect_session.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <sstream>
#include <vector>

namespace blt2::session::replay_rt {

namespace {

using clk = std::chrono::steady_clock;

// ── game RAM (EU YB2P; docs/E4_PERTURBATION.md, docs/U3_RAM_V22.md 1) ──
constexpr uint32_t kRulesWord = 0x0210E094u;        // the rules word: revenge rule = bits 12..13 (bomb_owner_20261107/static_report.md)
constexpr int kPoseMinY = 376;                      // the revenge pose sits at y 376..408; living bombers reach y 352 at most (field bottom), so 353..376 separates them
constexpr uint32_t kIterWord = 0x0210DFA0u;       // [REPLAY-SP] the main loop's iteration counter (GAMESPEED: one per loop iteration, global, +1..2 per DS frame)
constexpr uint32_t kRngWord = 0x0210DD18u;          // the game's RNG word (E4/E7 "rng")
constexpr uint32_t kSceneBattle = 0x18u;            // v22::kSceneCur values
constexpr uint32_t kSceneTheResult = 0x14u;
constexpr uint32_t kWlWorkBytes = 0x40Cu;           // WLWork as E4 hashes it
constexpr uint32_t kWlTick = 0x14Cu;                // WLWork + 0x14C: the match tick (E4 "tick")
constexpr uint32_t kWlRecords = 0x1CCu;             // WLWork + 0x1CC + 0x20 * aid: the shared records (from the sets)
constexpr uint32_t kWlRecordBytes = 8u * 0x20u;
// frame-driven WLWork bytes E4 masks: +0x139 no new set this frame, +0x148 frame timer, +0x15C consecutive Step misses
constexpr std::array<std::pair<uint32_t, uint32_t>, 3> kWlMasks = {{{0x139u, 1u}, {0x148u, 4u}, {0x15Cu, 4u}}};

constexpr size_t kAhead = 4;          // sets the replay peer hands out beyond what layer C consumed (depth <= 3)
// seeds per file: [REPLAY-FMT, W1-H-SEED] rooms and Party one per DataSharing session (no round seeds since 3.5: "Sonraki
// tur" fast-forwards to the round's start mark); single-player streams one per round (REPLAY-SP)
constexpr int kMaxSeeds = 64;
constexpr size_t kMirrorMax = 4096;   // sets kept in the mirror (layer C keeps at most 1024)
constexpr uint64_t kMaxPoints = 1024;  // [DURUM-TEKRAR] round points per recording (the format allows 4096 per file)
constexpr double kSeekBudgetMs = 12.0;   // emulation time per presented frame while fast-forwarding
// [v22-polish-3 R1-1] recording: sets handed to layer C wait here until layer C consumed them (or a later one); past this
// many (layer C queues at most 1024, a live queue holds 1-3) the oldest is written anyway, as the 2.2 recorder did
constexpr size_t kPendMax = 1100;
// [v22-polish-3 R1-1] playback: the file has ended and layer C consumed nothing for this many emulated frames (1 s): the
// game stopped taking sets, the replay is over (a file whose last sets the live session never consumed)
constexpr uint32_t kEndIdleFrames = 60;

uint64_t fnv64(const uint8_t* p, size_t n, uint64_t h = 1469598103934665603ull) {
  for (size_t i = 0; i < n; ++i) {
    h ^= p[i];
    h *= 1099511628211ull;
  }
  return h;
}
// main RAM, 64-bit words (4 MiB: ~0.5 M multiplies)
uint64_t ram_hash_impl(const melonDS::NDS* nds) {
  if (!nds) return 0;
  const uint8_t* r = nds->MainRAM;
  const size_t n = size_t(nds->MainRAMMask) + 1u;
  uint64_t h = 1469598103934665603ull;
  for (size_t i = 0; i + 8 <= n; i += 8) {
    uint64_t w;
    std::memcpy(&w, r + i, 8);
    h ^= w;
    h *= 1099511628211ull;
  }
  return h;
}

struct Key {
  uint32_t e = 0, n = 0;
};
bool key_less(const Key& a, const Key& b) { return a.e != b.e ? a.e < b.e : a.n < b.n; }

struct Seen {   // a set layer C took, as the mirror keeps it
  uint32_t e = 0, n = 0;
  uint16_t bitmap = 0;
  uint32_t rec_frame = 0;   // playback: the frame it was recorded on
  // [DURUM-TEKRAR] DC-4, live only: the set's slot bytes, so that a recording that begins in a running session (a newcomer
  // records after its load) or a load that hands sets again can write the sets layer C holds and has not consumed yet
  uint16_t data_len = 0;
  std::vector<uint8_t> data;
};

struct Digest {
  uint32_t rng = 0, tick = 0, scene = 0;
  uint64_t recs = 0, wl = 0, objs = 0;
  uint32_t own = 0, decided = 0;
  uint32_t rules = 0, posed = 0;   // the rules word (0x0210E094) and the mask of slots the objs hash treats as revenge-posed
  uint64_t raw[8] = {0, 0, 0, 0, 0, 0, 0, 0};   // BLT2_REPLAY_DIGEST_RAW=1: per slot x,y,state,shown (diagnosis of ruling 133)
};

// ── the inert peer layer A configures against in a replay (layer C needs a configured relay for seq mode) ──
class NullPeer final : public wmnet::LocalPeer {
 public:
  void start(const wmnet::Config&) override {}
  void stop() override {}
  uint64_t now_us() const override {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(clk::now().time_since_epoch()).count());
  }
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
  bool ds_take_set(wmnet::DsSet*) override { return false; }
  bool poll_event(wmnet::Event*) override { return false; }
  size_t pending_events() const override { return 0; }
  std::string stats_json() const override { return "{\"replay_null_peer\":true}"; }
};

// ── the replay peer: layer C's client in a replay serves the recorded sets ──
class ReplayPeer final : public wmnet::LocalPeer {
 public:
  explicit ReplayPeer(std::shared_ptr<ReplaySource> src) : src_(std::move(src)) {}
  // after a seed load: the source is positioned at the seed; sets of `epoch` are served from there
  void reset_at(uint32_t epoch) {
    epoch_ = epoch;
    have_ahead_ = false;
    exhausted_ = false;
    delivered_ = consumed_ = 0;
  }
  bool drained() const { return delivered_ == consumed_; }
  uint64_t queued() const { return delivered_ - consumed_; }   // handed to layer C, not consumed yet (<= kAhead)
  bool exhausted() const { return exhausted_ && !have_ahead_; }
  bool bad_set() const { return bad_set_; }
  // the next recorded set belongs to another DataSharing session (its seed must be loaded)
  bool at_boundary() const { return have_ahead_ && ahead_.ds_epoch != epoch_; }
  uint32_t ahead_epoch() const { return ahead_.ds_epoch; }
  uint32_t last_frame() const { return last_frame_; }
  uint64_t delivered() const { return delivered_; }

  void start(const wmnet::Config&) override {}
  void stop() override {}
  uint64_t now_us() const override {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(clk::now().time_since_epoch()).count());
  }
  bool parent_state(const wmnet::ParentState&) override { return true; }
  bool publish_beacon(const wmnet::Beacon&) override { return true; }
  void withdraw_beacon() override {}
  bool assoc_respond(const wmnet::AssocResp&) override { return true; }
  bool send_round(const wmnet::WmRound&) override { return true; }
  bool disassoc(const wmnet::Disassoc&) override { return true; }
  void frame() override {}
  bool ds_open(const wmnet::DsOpen&) override { return true; }    // a new session in the replay: its seed takes over
  bool ds_close(const wmnet::DsClose&) override { return true; }
  // layer C calls this once per consumed set (the station's own input, never used: the sets carry every input)
  bool ds_push_input(uint32_t, uint64_t, std::vector<uint8_t>) override {
    ++consumed_;
    return true;
  }
  bool ds_take_set(wmnet::DsSet* out) override {
    if (delivered_ >= consumed_ + kAhead) return false;
    if (!have_ahead_) {
      if (exhausted_ || !src_->next(&ahead_)) {
        exhausted_ = true;
        return false;
      }
      have_ahead_ = true;
    }
    if (ahead_.ds_epoch != epoch_) return false;
    // [v22-replay V1, kept by ruling 59] a file is not authenticated: hand layer C only what the network codec accepts
    // (wm_net_codec.cpp DS_SET: ds_slots_ok and the exact slot bytes), i.e. what a relay could send in a live match
    unsigned slots = 0;
    for (uint16_t b = ahead_.recv_bitmap; b; b = uint16_t(b & (b - 1u))) ++slots;
    if (!wmnet::ds_slots_ok(ahead_.recv_bitmap, ahead_.data_len) || ahead_.data.size() != size_t(slots) * ahead_.data_len) {
      bad_set_ = exhausted_ = true;
      have_ahead_ = false;
      return false;
    }
    out->ds_epoch = ahead_.ds_epoch;
    out->n = ahead_.n;
    out->recv_bitmap = ahead_.recv_bitmap;
    out->data_len = ahead_.data_len;
    out->data = std::move(ahead_.data);
    last_frame_ = ahead_.frame;
    have_ahead_ = false;
    ++delivered_;
    return true;
  }
  bool poll_event(wmnet::Event*) override { return false; }
  size_t pending_events() const override { return 0; }
  std::string stats_json() const override {
    char b[160];
    std::snprintf(b, sizeof b, "{\"replay_peer\":true,\"delivered\":%llu,\"consumed\":%llu}",
                  (unsigned long long)delivered_, (unsigned long long)consumed_);
    return b;
  }

 private:
  std::shared_ptr<ReplaySource> src_;
  uint32_t epoch_ = 0;
  ReplaySet ahead_;
  bool have_ahead_ = false, exhausted_ = false, bad_set_ = false;
  uint64_t delivered_ = 0, consumed_ = 0;
  uint32_t last_frame_ = 0;
};

// [REPLAY-SP] one recorded frame of a single-player round
struct StreamTick {
  uint32_t n = 0, frame = 0;
  InputNow in;
  uint32_t iter = 0;       // the game's iteration counter when the frame started
};

struct Rt {
  Env env;
  bool rec = false, play = false;
  std::shared_ptr<ReplaySink> sink;
  std::shared_ptr<ReplaySource> src;
  bool hooked = false;

  // mirror (both kinds)
  std::deque<Seen> fifo;
  uint32_t min_epoch = 0;
  bool have_c = false;
  Key c;
  uint16_t c_bitmap = 0;
  uint32_t c_frame = 0;       // playback: the recorded frame of the set consumed last
  uint64_t consumed = 0;
  uint64_t mirror_miss = 0, stale_dropped = 0;

  // digest (tests)
  FILE* dig = nullptr;
  bool cand_ok = false;
  Digest cand;
  uint64_t dig_lines = 0;

  // recording
  bool rec_have_last = false;
  Key rec_last;
  bool seeded_any = false, seeded_epoch_ok = false;
  uint32_t seeded_epoch = 0;
  std::vector<ReplaySet> pre;   // sets handed out before the first seed
  // [v22-polish-3 R1-1] sets handed to layer C that it has not consumed yet: written to the file when it consumes them (or
  // a later set), so the file ends with the last set the session consumed. What is left at the end never reached the game
  // (a client is handed one more set when the host ends the match) and is left out: playback would wait for it forever.
  std::deque<ReplaySet> pend;
  bool keep_tail = false;       // tests: BLT2_REPLAY_KEEP_TAIL=1 writes every set at once (the 2.2 recorder)
  uint64_t pend_overflow = 0;
  uint64_t epoch_tail_dropped = 0;   // [REPLAY-FMT, P3-1] older-session sets never consumed, left out
  int seeds = 0;
  uint64_t seed_bytes = 0;
  double seed_ms_max = 0, seed_ms_sum = 0;
  bool seed_failed = false;
  uint32_t scene = 0xFFFFFFFFu;
  bool round_pending = false;
  uint64_t sets_rec = 0, out_of_order = 0, marks = 0, layerc_mismatch = 0;

  // playback
  std::shared_ptr<NullPeer> null_peer;
  std::shared_ptr<ReplayPeer> peer;
  std::unique_ptr<wmnet::Client> client;
  bool started = false, ended = false, seeking = false, state_loaded = false, plan_seeking = false;
  Key seek_target;
  size_t cur_seed = 0;
  uint32_t next_round_seen = 0;
  bool ctl_seen = false;
  std::string error;
  uint64_t seed_loads = 0;
  std::string seed_check;     // "ok" | "mismatch" | "no meta" (the last load)
  // [v22-polish-3 R1-1] how the replay ended: "drained" (every set handed out was consumed) or "idle" (the file has ended
  // and layer C stopped consuming with end_unconsumed sets still queued)
  uint64_t idle_mark = 0;
  uint32_t idle_frames = 0;
  std::string end_how;
  uint64_t end_unconsumed = 0;
  uint64_t boundary_idle = 0;   // [REPLAY-FMT, P3-1] session boundaries passed by the idle rule

  // [REPLAY-SP] single-player input stream (replay.h): the same Rt serves it, with these on top
  bool single = false;
  uint32_t s_epoch = 0, s_n = 0;   // recording: the round's number and the last tick's n; playback: the epoch being played
  bool s_active = false;           // recording: ticks are being written (a seed was taken and the final result is not shown)
  // single-player input stream (see replay.h): recording writes a tick per frame; playback keeps the round's ticks and
  // picks the input by the game's own iteration counter and the frame's place in that iteration
  bool s_ahead_ok = false;         // playback: s_ahead = the first tick of the next round (read past the end of this one)
  ReplaySet s_ahead;
  bool s_src_end = false;          // playback: the file has no more ticks
  std::vector<StreamTick> s_round;   // playback: this round's ticks
  size_t s_pos = 0;
  uint32_t s_cur_iter = 0;         // playback: the iteration counter at the previous frame's VBlank point
  bool s_have_iter = false;
  uint32_t s_round_n = 0;          // playback: frames run in this round
  uint32_t s_last_iter = 0;        // recording: the last iteration counter written
  bool s_tick_open = false;        // a tick was written / played before the frame that runs now (frame_end closes it)
  bool s_vb_done = false;          // frame_vblank ran for the frame that runs now
  ReplaySet s_pend;                // recording: this frame's tick until its VBlank point gives the iteration counter
  InputNow s_pend_in;
  bool s_pend_open = false;
  size_t s_prov = 0;               // playback: the recorded frame the console runs with until the frame's VBlank point
  uint64_t s_vb_switch = 0;        // playback: frames whose keys changed at the VBlank point (another engine than the recording's)
  bool dig_raw = false;            // tests: BLT2_REPLAY_DIGEST_RAW (the K lines: KEYINPUT reads per frame)
  bool s_k_armed = false, s_k_pre = false, s_k_mid = false;
  uint32_t s_k_vb = 0, s_k_nf = 0;
  uint16_t s_k_keys = 0, s_k_kp = 0;
  Digest s_k_d;                    // tests: the game state at the VBlank point

  // [REPLAY-IDX] the round index (session_api.h ReplaySource::index_*): rooms / Party of format_rev 2 only
  bool idx_on = false;
  size_t idx_mark = 0;             // marks()[idx_mark..]: the round starts this playback has not passed yet
  uint64_t idx_stored = 0, idx_skipped = 0, idx_hits = 0, idx_misses = 0, idx_refused = 0, idx_recovered = 0;
  double idx_capture_ms_max = 0, idx_load_ms_max = 0;
  std::string idx_last;            // the last "Sonraki tur": "hit" | "miss" | "refused: …" | "recovered: …"

  void (*set_obs)(const wmnet::DsSet&) = nullptr;   // [DURUM-CEKIRDEK] durum.cpp's ring of taken sets

  // [DURUM-TEKRAR] round points (format_rev 4): recording takes one at every round start (BLT2_REPLAY_POINTS=0: none)
  bool points_on = true;
  uint64_t points = 0, points_skipped = 0;
  double point_ms_max = 0;
  // DC-4: a state loaded mid-match (mirror_rewind) while recording: the sets, marks and points up to `rec_high` (the last
  // set consumed before the load) are in the file already; a seed "inplace" at the load's key takes over in playback
  bool rec_high_set = false;
  Key rec_high;
  uint64_t inplace_seeds = 0, marks_skipped = 0, refed_rec = 0, begun_late = 0, late_begins = 0;
  // DC-4: the file's frame numbers never go back (a tick's frame is delta coded, every reader requires it): a loaded state
  // carries the HOST's frame counter, often behind this console's. Recording frames = NumFrames + frame_bias.
  uint32_t frame_bias = 0, frame_hi = 0;
  // playback: the next in-place seed after the set consumed last (SIZE_MAX: none), loads of them, "Önceki tur" presses
  size_t inplace_next = SIZE_MAX;
  uint64_t inplace_loads = 0, prev_presses = 0, prev_jumps = 0, prev_seeks = 0;
  uint32_t prev_round_seen = 0;
  uint32_t jump_seen = 0;                       // [G-ONE-CIKAN-2] ReplayControls::jump
  uint64_t hl_jumps = 0, hl_jump_loads = 0, hl_jump_runs = 0;
  bool hl_pending = false;                      // a highlight jump's run to its target is under way (tests: where it landed)
  Key hl_target, hl_landed;
};
Rt g;

// [DURUM-TEKRAR] DC-4: the recording's frame of now (see Rt::frame_bias)
uint32_t rec_frame_now() {
  const uint32_t f = (g.env.nds ? g.env.nds->NumFrames : 0u) + g.frame_bias;
  if (f > g.frame_hi) g.frame_hi = f;
  return f;
}

uint32_t rd32(uint32_t a) {
  const melonDS::NDS* n = g.env.nds;
  if (!n) return 0;
  uint32_t v;
  std::memcpy(&v, n->MainRAM + (a & n->MainRAMMask & ~3u), 4);
  return v;
}

Digest digest_now() {
  Digest d;
  const melonDS::NDS* n = g.env.nds;
  if (!n) return d;
  d.rng = rd32(kRngWord);
  d.scene = rd32(v22::kSceneCur);
  const uint32_t wl = rd32(v22::kWlWorkPtr);
  if (v22::ram_pointer(wl) && wl + kWlWorkBytes <= 0x02400000u) {
    std::array<uint8_t, kWlWorkBytes> b{};
    std::memcpy(b.data(), n->MainRAM + (wl & n->MainRAMMask), kWlWorkBytes);
    std::memcpy(&d.tick, b.data() + kWlTick, 4);
    d.recs = fnv64(b.data() + kWlRecords, kWlRecordBytes);
    for (const auto& m : kWlMasks) std::memset(b.data() + m.first, 0, m.second);
    d.wl = fnv64(b.data(), b.size());
  }
  UiRamSnapshot s;
  ram_view::read(n->MainRAM, n->MainRAMMask + 1u, g.env.rom_known, s);
  d.rules = rd32(kRulesWord);
  const bool revenge = ((d.rules >> 12) & 3u) != 0;
  uint64_t h = fnv64(reinterpret_cast<const uint8_t*>(&s.valid), 1);
  const uint8_t np = uint8_t(s.n_players);
  h = fnv64(&np, 1, h);
  for (int i = 0; i < kMaxPlayers && s.valid; ++i) {
    const UiRamSlot& r = s.slot[size_t(i)];
    // [SAVEWRITE, ruling 133/136] The game's REVENGE rule (rules word 0x0210E094 bits 12..13 != 0). A bomber that dies leaves
    // state 6 about 39 sets later and goes to the bottom (touch) screen of the stacked 256x384 picture (y 376..408) as the
    // revenge bomber; only that bomber's OWN station has its +0x0C "shown" byte set there (the others show nothing): seat-local
    // presentation by game design, with 3 or more players already before the round is decided. Exactly such a slot (revenge
    // rule on, out of state 6, in the touch-screen pose) has `visible` and the derived `alive` left out of this hash, for as
    // long as it is in that pose; x, y and `dying` are still compared. Every other slot compares visible/alive always, also
    // after the round decision. The byte itself is compared live vs replay on the SAME seat (BLT2_REPLAY_DIGEST_RAW `R` lines,
    // tools/savewrite_wl_gate.py), as wl is.
    const bool pose = revenge && !r.dying && r.y >= kPoseMinY;
    if (pose) d.posed |= 1u << i;
    const uint8_t f[4] = {uint8_t(r.valid), uint8_t(pose ? 0 : r.alive), uint8_t(r.dying), uint8_t(pose ? 0 : r.visible)};
    h = fnv64(f, 4, h);
    h = fnv64(reinterpret_cast<const uint8_t*>(&r.x), 2, h);
    h = fnv64(reinterpret_cast<const uint8_t*>(&r.y), 2, h);
    d.raw[i] = (uint64_t(uint16_t(r.x)) << 48) | (uint64_t(uint16_t(r.y)) << 32) | (uint64_t(r.dying) << 8) | uint64_t(r.visible);
  }
  d.objs = h;
  d.own = uint32_t(s.own_slot);
  d.decided = s.decided ? 1u : 0u;
  return d;
}

void put_mark(ReplayMarkKind k, uint8_t slot) {
  if (!g.rec || !g.sink || !g.have_c) return;
  if (g.rec_high_set && !key_less(g.rec_high, g.c)) {   // [DURUM-TEKRAR] DC-4: written in the first pass already
    ++g.marks_skipped;
    return;
  }
  ReplayMark m;
  m.ds_epoch = g.c.e;
  m.n = g.c.n;
  m.kind = k;
  m.slot = slot;
  g.sink->mark(m);
  ++g.marks;
}

// ── recording: a set goes to the file (before the first seed: kept until the seed decides) ──
void rec_write(ReplaySet&& r) {
  if (!g.seeded_any) {
    g.pre.push_back(std::move(r));
    if (g.pre.size() > 4096) g.pre.erase(g.pre.begin());
  } else {
    g.sink->set(r);
    ++g.sets_rec;
  }
}
// [v22-polish-3 R1-1] layer C consumed set k: it and every set handed out before it (stale ones layer C dropped included,
// as the 2.2 recorder wrote them) go to the file, in the order layer C took them
// [REPLAY-FMT, P3-1] A set of an OLDER DataSharing session that is still pending when layer C consumes a set of a newer
// one was never consumed (layer C binds the newer session and drops the older one's queue): like the unconsumed tail at
// the end of a recording (R1-1) it never reached the game and is left out, so playback does not wait for it at the
// session boundary.
void rec_flush_through(const Key& k) {
  while (!g.pend.empty() && !key_less(k, Key{g.pend.front().ds_epoch, g.pend.front().n})) {
    if (g.pend.front().ds_epoch < k.e) ++g.epoch_tail_dropped;
    else rec_write(std::move(g.pend.front()));
    g.pend.pop_front();
  }
}

// ── the wmnet tap and the adapter's Step hook ──
void on_tap_set(const wmnet::DsSet& s) {
  Seen v;
  v.e = s.ds_epoch;
  v.n = s.n;
  v.bitmap = s.recv_bitmap;
  if (g.play && g.peer) v.rec_frame = g.peer->last_frame();
  else if (g.env.nds) v.rec_frame = rec_frame_now();   // [DURUM-TEKRAR] live: = the tick's frame (a point's rec_frame)
  if (!g.play || ds_trace::active()) {   // [DURUM-TEKRAR] DC-4; [H-IZ-GUNLUK] the set trace writes the bytes of every consumed set
    v.data_len = s.data_len;
    v.data = s.data;
  }
  g.fifo.push_back(std::move(v));
  if (g.fifo.size() > kMirrorMax) g.fifo.pop_front();
  if (g.set_obs) g.set_obs(s);   // [DURUM-CEKIRDEK]
  if (!g.rec || !g.sink) return;
  const Key k{s.ds_epoch, s.n};
  if (g.rec_have_last && !key_less(g.rec_last, k)) {   // never seen in practice; layer C drops such a set too
    ++g.out_of_order;
    return;
  }
  g.rec_have_last = true;
  g.rec_last = k;
  ReplaySet r;
  r.ds_epoch = s.ds_epoch;
  r.n = s.n;
  r.frame = rec_frame_now();
  r.recv_bitmap = s.recv_bitmap;
  r.data_len = s.data_len;
  r.data = s.data;
  if (g.keep_tail) {
    rec_write(std::move(r));
    return;
  }
  g.pend.push_back(std::move(r));   // [v22-polish-3 R1-1] written once layer C consumed it (rec_flush_through)
  while (g.pend.size() > kPendMax) {
    ++g.pend_overflow;
    rec_write(std::move(g.pend.front()));
    g.pend.pop_front();
  }
}

void on_tap_open(const wmnet::DsOpen& o) {
  ds_trace::note_open(o);   // [H-IZ-GUNLUK]
  // layer C binds to a newer DataSharing session and drops the older one's queued sets
  if (o.ds_epoch > g.min_epoch) g.min_epoch = o.ds_epoch;
}

void on_step(bool entry, uint32_t result) {
  if (entry) {
    ds_trace::note_step_entry();   // [H-IZ-GUNLUK]
    g.cand_ok = g.dig != nullptr;
    if (g.cand_ok) g.cand = digest_now();
    return;
  }
  if (result != 0) return;   // NO_DATASET or an error: nothing consumed
  while (!g.fifo.empty()) {
    const Seen& f = g.fifo.front();
    const bool older = f.e < g.min_epoch;
    const bool dup = g.have_c && !key_less(g.c, Key{f.e, f.n});
    if (!older && !dup) break;
    ++g.stale_dropped;
    g.fifo.pop_front();
  }
  if (g.fifo.empty()) {
    ++g.mirror_miss;
    return;
  }
  const Seen p = std::move(g.fifo.front());
  g.fifo.pop_front();
  if (g.rec && g.have_c && p.e == g.c.e) {
    const uint16_t gone = uint16_t(g.c_bitmap & ~p.bitmap);
    for (uint8_t aid = 0; aid < 16; ++aid)
      if (gone & (1u << aid)) {
        g.c = Key{p.e, p.n};   // the mark belongs to the set without the station
        put_mark(ReplayMarkKind::StationLeft, aid);
      }
  }
  g.have_c = true;
  g.c = Key{p.e, p.n};
  g.c_bitmap = p.bitmap;
  g.c_frame = p.rec_frame;
  ++g.consumed;
  if (ds_trace::active()) ds_trace::note_consumed(p.e, p.n, p.bitmap, p.data_len, p.data);   // [H-IZ-GUNLUK]
  if (g.rec && g.sink) rec_flush_through(g.c);
  if (g.dig && g.cand_ok) {
    const Digest& d = g.cand;
    // [SEY-8] a spectator's rebuild writes the room's DataSharing epoch (its layer C runs under its own)
    std::fprintf(g.dig, "D %llu %u %u rng=%08x tick=%u scene=%x recs=%016llx objs=%016llx wl=%016llx\n",
                 (unsigned long long)g.consumed, spect_rt::digest_epoch(p.e), p.n, d.rng, d.tick, d.scene, (unsigned long long)d.recs,
                 (unsigned long long)d.objs, (unsigned long long)d.wl);
    if (const char* we = std::getenv("BLT2_REPLAY_DIGEST_WL"); we && *we && p.n % std::max(1ul, std::strtoul(we, nullptr, 10)) == 0) {
      // [SEY-8, tests] the raw WLWork (wl's masks applied) every K sets: the offsets of a wl difference
      const uint32_t wlp = rd32(v22::kWlWorkPtr);
      if (g.env.nds && v22::ram_pointer(wlp) && wlp + kWlWorkBytes <= 0x02400000u) {
        std::array<uint8_t, kWlWorkBytes> b{};
        std::memcpy(b.data(), g.env.nds->MainRAM + (wlp & g.env.nds->MainRAMMask), kWlWorkBytes);
        for (const auto& m : kWlMasks) std::memset(b.data() + m.first, 0, m.second);
        std::fprintf(g.dig, "W %u %u ", spect_rt::digest_epoch(p.e), p.n);
        for (uint8_t x : b) std::fprintf(g.dig, "%02x", x);
        std::fputc('\n', g.dig);
      }
    }
    if (std::getenv("BLT2_REPLAY_DIGEST_RAW")) {
      std::fprintf(g.dig, "R %llu", (unsigned long long)g.consumed);
      for (int i = 0; i < 8; ++i) std::fprintf(g.dig, " %016llx", (unsigned long long)d.raw[i]);
      std::fprintf(g.dig, " own=%u dec=%u rules=%08x pose=%02x\n", d.own, d.decided, d.rules, d.posed);
    }
    ++g.dig_lines;
  }
}

void hook_on() {
  if (g.hooked || g.single) return;   // [REPLAY-SP] a single-player stream has no DataSharing: nothing to tap
  wmnet::DsTap t;
  t.set = on_tap_set;
  t.open = on_tap_open;
  wmnet::set_ds_tap(std::move(t));
  e6_set_ds_step_hook(on_step);
  g.hooked = true;
}

// "key value" lines -> map (the layer C session text and the meta blob)
std::map<std::string, std::string> kv_parse(const std::vector<uint8_t>& b) {
  std::map<std::string, std::string> m;
  std::istringstream in(std::string(b.begin(), b.end()));
  std::string line;
  while (std::getline(in, line)) {
    const size_t sp = line.find(' ');
    if (sp == std::string::npos) continue;
    m[line.substr(0, sp)] = line.substr(sp + 1);
  }
  return m;
}
uint64_t kv_u64(const std::map<std::string, std::string>& m, const char* k, uint64_t def) {
  auto it = m.find(k);
  return it == m.end() ? def : std::strtoull(it->second.c_str(), nullptr, 0);
}

// [SEC-4, SEC-1 lead 8] the session text of a seed comes from a shared file and is attacker-controlled; layer C must
// not have to trust it. Every line of the fields below is range-checked here first (each occurrence, whatever layer C
// keeps); other lines are left to layer C. The real ranges: aids 0..15,
// WM ports 0..15, 16-bit aid bitmaps, at most kMaxSetBytes per slot.
bool layerc_session_ok_impl(const std::vector<uint8_t>& b, std::string* why) {
  if (b.size() > 64 * 1024) {
    *why = "the layer C session is too long";
    return false;
  }
  struct Range {
    const char* key;
    uint64_t max;
  };
  static const Range kRanges[] = {{"my_aid", 15},         {"bind_aid", 15},          {"port", 15},  {"bind_port", 15},
                                  {"bitmap", 0xFFFF},     {"bind_aid_bitmap", 0xFFFF}, {"dl", 508}, {"bind_data_len", 508}};
  std::istringstream in(std::string(b.begin(), b.end()));
  std::string line;
  bool first = true;
  while (std::getline(in, line)) {
    if (first) {
      first = false;
      if (line != "blt2-layerc-session 1") {
        *why = "the layer C session is not of this version";
        return false;
      }
      continue;
    }
    const size_t sp = line.find(' ');
    const std::string key = line.substr(0, sp);
    for (const Range& r : kRanges) {
      if (key != r.key) continue;
      const std::string v = sp == std::string::npos ? std::string() : line.substr(sp + 1);
      const bool digits = !v.empty() && v.size() <= 10 && std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; });
      if (!digits || std::strtoull(v.c_str(), nullptr, 10) > r.max) {
        *why = std::string("the layer C session's ") + r.key + " is out of range";
        return false;
      }
    }
  }
  if (first) {
    *why = "the layer C session is empty";
    return false;
  }
  return true;
}

// ── recording ──
void take_seed(const char* why, uint32_t in_place_from = 0) {
  const clk::time_point t0 = clk::now();
  ReplaySeedPoint at;
  at.ds_epoch = g.c.e;
  at.next_n = g.c.n + 1u;
  at.frame = rec_frame_now();
  at.in_place = in_place_from != 0;   // [DURUM-TEKRAR] DC-4: the state a station loaded when it was at set in_place_from
  at.in_place_from = in_place_from;
  std::vector<ReplayBlob> blobs;
  bool layerc = false;
#if BLT2_LAYERC_REPLAY
  if (!g.single) {   // [REPLAY-SP] a single-player stream has no layer C session
    const std::string lc = WM_C(session_save)();
    if (lc.empty()) return;   // layer C has no bound session this frame: try again at the next frame end
    ReplayBlob b;
    b.tag = "layerc_session";
    b.bytes.assign(lc.begin(), lc.end());
    const auto m = kv_parse(b.bytes);
    const uint32_t ln = uint32_t(kv_u64(m, "next_n", at.next_n));
    const uint32_t le = uint32_t(kv_u64(m, "bind_epoch", at.ds_epoch));
    if (ln != at.next_n || le != at.ds_epoch) {   // layer C is the truth; the mirror is only used for marks / digest keys
      ++g.layerc_mismatch;
      std::fprintf(stderr, "[replay] seed: layer C says epoch %u next_n %u, the mirror %u / %u (layer C wins)\n", le, ln,
                   at.ds_epoch, at.next_n);
      at.ds_epoch = le;
      at.next_n = ln;
    }
    blobs.push_back(std::move(b));
    layerc = true;
  }
#endif
  ReplayBlob st;
  st.tag = "melonds_state";
  std::string err;
  if (!wp2_state_save_mem(&st.bytes, &err)) {
    std::fprintf(stderr, "[replay] seed (%s) failed: %s; no more seeds this match\n", why, err.c_str());
    g.seed_failed = true;
    return;
  }
  const size_t state_bytes = st.bytes.size();
  // [REPLAY-SP] The JIT's block cache is timing history the savestate does not carry: a block keeps the memory timings it was
  // compiled with. A replay loads the seed into a fresh console (empty cache), so the live console must start the round the
  // same way, or the two differ by a few frames in the phases whose length depends on it (the loading iterations; found
  // with the live-vs-replay digest, docs/v35/REPLAY-SP.md). A state load does this as part of NDS::DoSavestate (JIT.Reset() =
  // write access + block cache reset + memory reset); the memory reset runs inside the block cache reset already, so the two
  // calls below are the same state for ~17 % less time. JitEnableWrite first: on Apple Silicon the code pages are write
  // protected (a bare ResetBlockCache crashes; a no-op elsewhere). [3.7 Y-X64TEKRAR] x86_64 too: its replays run the JIT
  // now, and the E13-1 hang that kept this off there is fixed in the core (patches 0003/0004, docs/E13_FIX_ADOPTION.md).
#if defined(JIT_ENABLED)
  if (g.single && g.env.nds && g.env.nds->IsJITEnabled()) {
    g.env.nds->JIT.JitEnableWrite();
    g.env.nds->JIT.ResetBlockCache();
  }
#endif
  char meta[512];
  std::snprintf(meta, sizeof meta,
                "blt2-replay-meta 1\nwhy %s\nconsumed %llu\nram_fnv 0x%016llx\nframe %u\nepoch %u\nnext_n %u\n"
                "mirror_miss %llu\nlayerc %d\n",
                why, (unsigned long long)g.consumed, (unsigned long long)ram_hash_impl(g.env.nds), at.frame, at.ds_epoch,
                at.next_n, (unsigned long long)g.mirror_miss, layerc ? 1 : 0);
  ReplayBlob mb;
  mb.tag = "meta";
  mb.bytes.assign(meta, meta + std::strlen(meta));
  blobs.insert(blobs.begin(), std::move(st));
  blobs.push_back(std::move(mb));
  g.sink->seed(at, std::move(blobs));
  if (!g.seeded_any) {
    // the sets taken before the first seed that layer C had not consumed yet follow it (the rest is before the match)
    for (ReplaySet& r : g.pre) {
      if (key_less(Key{r.ds_epoch, r.n}, Key{at.ds_epoch, at.next_n})) continue;
      g.sink->set(r);
      ++g.sets_rec;
    }
    g.pre.clear();
    g.pre.shrink_to_fit();
  }
  g.seeded_any = true;
  g.seeded_epoch_ok = true;
  g.seeded_epoch = g.c.e;
  g.round_pending = false;
  ++g.seeds;
  g.seed_bytes += state_bytes;
  const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
  g.seed_ms_max = std::max(g.seed_ms_max, ms);
  g.seed_ms_sum += ms;
  std::fprintf(stderr, "[replay] seed %d (%s): epoch %u next_n %u frame %u, state %zu bytes, %.1f ms on the emulation thread\n",
               g.seeds, why, at.ds_epoch, at.next_n, at.frame, state_bytes, ms);
}

void take_point();   // [DURUM-TEKRAR]
void rec_frame_end() {
  if (!g.have_c) return;   // no DataSharing session yet: nothing to mark or seed
  bool round_start = false;
  if (g.env.rom_known) {
    const uint32_t sc = rd32(v22::kSceneCur);
    if (g.scene == 0xFFFFFFFFu) {
      if (sc == kSceneBattle) {
        put_mark(ReplayMarkKind::RoundStart, 0);
        g.round_pending = true;
        round_start = true;
      }
    } else if (sc != g.scene) {
      if (sc == kSceneBattle) {
        put_mark(ReplayMarkKind::RoundStart, 0);
        g.round_pending = true;
        round_start = true;
      } else if (g.scene == kSceneBattle) {
        put_mark(ReplayMarkKind::RoundEnd, 0);
      }
      if (sc == kSceneTheResult) put_mark(ReplayMarkKind::MatchEnd, 0);
    }
    g.scene = sc;
  }
  if (g.seed_failed) return;
  if (g.seeds >= kMaxSeeds) {   // [v22-replay W4] the cap holds for session seeds too (a later session then has no
                                // seed: playback stops at its boundary with the reason)
    if (round_start && g.seeded_epoch_ok && g.seeded_epoch == g.c.e) take_point();   // [DURUM-TEKRAR] its session is seeded
    return;
  }
  // [REPLAY-FMT, W1-H-SEED; one seed per match, "next round" fast-forwards]
  // one seed per DataSharing session (a match): playback runs every set from it anyway, and "Sonraki tur" fast-forwards
  // to the next round_start mark. A round seed was ~1.4 MB of the file per round and one more 19 MB state that opening the
  // file decompressed (Reader::open validates every chunk).
  if (!g.seeded_epoch_ok || g.seeded_epoch != g.c.e) take_seed("epoch");
  if (round_start && g.seeded_epoch_ok && g.seeded_epoch == g.c.e) take_point();   // [DURUM-TEKRAR] after the seed (a
                                                                                    // session's first round start may be its frame)
}

// [DURUM-TEKRAR] A round point at the round_start mark just put: the state now (the end of the frame whose last consumed set
// is the mark's), layer C's session text, the REPLAY-IDX meta. Exactly the snapshot a playback's index takes at the same mark
// (idx_capture), so a jump to it is a jump to an index point. Only when layer C is exactly at the mark (a frame that consumed
// two sets across it gives none: that round fast-forwards, IDX-4). The sink patches and writes it off this thread.
void take_point() {
#if BLT2_LAYERC_REPLAY
  if (!g.points_on || g.seed_failed || !g.seeded_any || !g.sink || g.single) return;
  if (g.points >= kMaxPoints) {
    ++g.points_skipped;
    return;
  }
  if (g.rec_high_set && !key_less(g.rec_high, g.c)) {   // DC-4: this round's point is in the file from the first pass
    ++g.points_skipped;
    return;
  }
  const clk::time_point t0 = clk::now();
  const std::string lc = WM_C(session_save)();
  ReplayBlob lb;
  lb.tag = "layerc_session";
  lb.bytes.assign(lc.begin(), lc.end());
  const auto kv = kv_parse(lb.bytes);
  if (lc.empty() || kv_u64(kv, "next_n", 0) != uint64_t(g.c.n) + 1u || kv_u64(kv, "bind_epoch", ~0ull) != g.c.e) {
    ++g.points_skipped;
    return;
  }
  const clk::time_point t1 = clk::now();
  ReplayBlob st;
  st.tag = "melonds_state";
  std::string err;
  if (!wp2_state_save_mem(&st.bytes, &err)) {
    ++g.points_skipped;
    std::fprintf(stderr, "[replay] no round point at %u/%u: %s\n", g.c.e, g.c.n, err.c_str());
    return;
  }
  const clk::time_point t2 = clk::now();
  char meta[320];
  std::snprintf(meta, sizeof meta,
                "blt2-replay-index 1\nepoch %u\nmark_n %u\nnext_n %u\nram_fnv 0x%016llx\nrec_frame %u\nframe %u\nconsumed %llu\n",
                g.c.e, g.c.n, g.c.n + 1u, (unsigned long long)ram_hash_impl(g.env.nds), g.c_frame,
                g.env.nds ? g.env.nds->NumFrames : 0u, (unsigned long long)g.consumed);
  ReplayBlob mb;
  mb.tag = "meta";
  mb.bytes.assign(meta, meta + std::strlen(meta));
  std::vector<ReplayBlob> blobs;
  blobs.push_back(std::move(st));
  blobs.push_back(std::move(lb));
  blobs.push_back(std::move(mb));
  ReplaySeedPoint at;
  at.ds_epoch = g.c.e;
  at.next_n = g.c.n + 1u;
  at.frame = g.c_frame;
  const clk::time_point t3 = clk::now();
  g.sink->point(at, std::move(blobs));
  ++g.points;
  const clk::time_point t4 = clk::now();
  auto msd = [](clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  const double ms = msd(t0, t4);
  g.point_ms_max = std::max(g.point_ms_max, ms);
  std::fprintf(stderr,
               "[replay] round point %llu at %u/%u, %.1f ms on the emulation thread (layer C %.1f, state %.1f, hash %.1f, hand-over %.1f)\n",
               (unsigned long long)g.points, g.c.e, g.c.n, ms, msd(t0, t1), msd(t1, t2), msd(t2, t3), msd(t3, t4));
#endif
}

// ── [REPLAY-SP] single-player input stream: recording ──
// One digest line, at the point a frame is about to run (the state after the previous frame): the live run and its
// replay write the same key (epoch, n) with the same game state.
std::string stream_digest_text(uint32_t e, uint32_t n, uint32_t keys) {
  const Digest d = digest_now();
  char b[512];
  int len = std::snprintf(b, sizeof b, "D %llu %u %u rng=%08x tick=%u scene=%x recs=%016llx objs=%016llx wl=%016llx\n",
                          (unsigned long long)g.consumed, e, n, d.rng, d.tick, d.scene, (unsigned long long)d.recs,
                          (unsigned long long)d.objs, (unsigned long long)d.wl);
  std::string out(b, size_t(len));
  if (std::getenv("BLT2_REPLAY_DIGEST_RAW")) {
    len = std::snprintf(b, sizeof b, "R %llu", (unsigned long long)g.consumed);
    out.append(b, size_t(len));
    for (int i = 0; i < 8; ++i) {
      len = std::snprintf(b, sizeof b, " %016llx", (unsigned long long)d.raw[i]);
      out.append(b, size_t(len));
    }
    len = std::snprintf(b, sizeof b, " own=%u dec=%u rules=%08x pose=%02x iter=%u keys=%03x\n", d.own, d.decided, d.rules, d.posed,
                        rd32(kIterWord), keys);
    out.append(b, size_t(len));
  }
  return out;
}
void stream_digest(uint32_t e, uint32_t n, uint32_t keys) {
  if (!g.dig) return;
  const std::string t = stream_digest_text(e, n, keys);
  std::fputs(t.c_str(), g.dig);
  ++g.dig_lines;
}

void stream_encode(const InputNow& in, uint32_t iter, std::vector<uint8_t>* o) {
  o->assign(kStreamBytes, 0);
  (*o)[0] = uint8_t(in.keys & 0xFF);
  (*o)[1] = uint8_t((in.keys >> 8) & 0x0F);
  (*o)[2] = in.touch ? 1 : 0;
  (*o)[3] = uint8_t(in.x & 0xFF);
  (*o)[4] = uint8_t(in.x >> 8);
  (*o)[5] = uint8_t(in.y & 0xFF);
  (*o)[6] = uint8_t(in.y >> 8);
  for (int i = 0; i < 4; ++i) (*o)[size_t(7 + i)] = uint8_t(iter >> (8 * i));
}
// A recorded tick; false = not a valid record (a file is not authenticated: only what the recorder writes is accepted)
bool stream_decode(const ReplaySet& r, StreamTick* t) {
  if (r.recv_bitmap != 1 || r.data_len != kStreamBytes || r.data.size() != kStreamBytes) return false;
  const uint8_t* d = r.data.data();
  if ((d[1] & 0xF0) != 0 || d[2] > 1) return false;
  InputNow* in = &t->in;
  in->keys = uint16_t(d[0] | (uint16_t(d[1]) << 8));
  in->touch = d[2] == 1;
  in->x = uint16_t(d[3] | (uint16_t(d[4]) << 8));
  in->y = uint16_t(d[5] | (uint16_t(d[6]) << 8));
  if (in->touch && (in->x > 255 || in->y > 191)) return false;
  if (!in->touch && (in->x != 0 || in->y != 0)) return false;
  t->iter = uint32_t(d[7]) | (uint32_t(d[8]) << 8) | (uint32_t(d[9]) << 16) | (uint32_t(d[10]) << 24);
  t->n = r.n;
  t->frame = r.frame;
  return true;
}

// the round starts (scene 0x0210DE00 turning 0x18): a seed and a new epoch; the final result scene ends the ticks
void rec_frame_end_single() {
  if (!g.env.rom_known) return;
  const uint32_t sc = rd32(v22::kSceneCur);
  const uint32_t prev = g.scene;
  g.scene = sc;
  if (sc == kSceneBattle && prev != kSceneBattle) {
    g.s_active = false;
    if (!g.seed_failed && g.seeds < kMaxSeeds) {
      g.s_n = 0;
      g.s_last_iter = rd32(kIterWord);
      g.c = Key{++g.s_epoch, 0u};
      g.have_c = true;
      put_mark(ReplayMarkKind::RoundStart, 0);
      take_seed("round");
      if (!g.seed_failed) g.s_active = true;
    }
  } else if (prev == kSceneBattle && sc != kSceneBattle && g.s_active) {
    put_mark(ReplayMarkKind::RoundEnd, 0);
  }
  if (sc == kSceneTheResult && prev != kSceneTheResult && g.s_active) {
    put_mark(ReplayMarkKind::MatchEnd, 0);
    g.s_active = false;   // the match is over: nothing after the final result is worth playing
  }
}

// ── playback ──
// [v22-replay V1, kept by PLAN §8.1 ruling 59] melonDS calls SchedList[i].Funcs[FuncID] for every bit of SchedListMask
// with a FuncID it loaded from the state, unchecked (NDS.cpp RunSystem). Replay files are not authenticated (no seal:
// they are shared between installs; the owner accepted the risk), so this cheap check runs after every seed load, before
// any frame: a bad scheduler stops the replay instead of a call through a null or out-of-range slot. It covers this one
// call only, not every index in a savestate. SchedListMask is protected: read through a derived class's member pointer.
struct SchedPeek : melonDS::NDS {
  static uint32_t mask(const melonDS::NDS& n) { return n.*(&SchedPeek::SchedListMask); }
};
bool scheduler_ok_impl(const melonDS::NDS* n, std::string* why) {
  if (!n) return true;
  const uint32_t mask = SchedPeek::mask(*n);
  if (melonDS::Event_MAX < 32 && (mask >> melonDS::Event_MAX) != 0) {
    *why = "the console state's scheduler has an unknown event";
    return false;
  }
  for (int i = 0; i < melonDS::Event_MAX; ++i) {
    if (!(mask & (1u << i))) continue;
    const melonDS::SchedEvent& e = n->SchedList[i];
    if (e.FuncID >= melonDS::MaxEventFunctions || e.Funcs[e.FuncID] == nullptr) {
      *why = "the console state's scheduler is not valid (event " + std::to_string(i) + ")";
      return false;
    }
  }
  return true;
}

const ReplayBlob* find_blob(const std::vector<ReplayBlob>& v, const char* tag) {
  for (const ReplayBlob& b : v)
    if (b.tag == tag) return &b;
  return nullptr;
}

// [REPLAY-SP] playback of a single-player round: every tick of epoch g.s_epoch (the source is positioned at the seed); the
// first tick of the next round stays in s_ahead
constexpr size_t kMaxRoundTicks = size_t(1) << 20;   // a round of a file: 1M frames (4.9 hours), 24 MB of ticks in memory at most
bool stream_preload(std::string* err) {
  g.s_round.clear();
  g.s_pos = 0;
  g.s_round_n = 0;
  g.s_have_iter = false;
  g.s_src_end = false;
  g.s_ahead_ok = false;
  uint32_t prev = 0;
  for (;;) {
    ReplaySet r;
    if (!g.src->next(&r)) {
      g.s_src_end = true;
      break;
    }
    if (r.ds_epoch != g.s_epoch) {
      g.s_ahead = std::move(r);
      g.s_ahead_ok = true;
      break;
    }
    StreamTick t;
    if (!stream_decode(r, &t) || (!g.s_round.empty() && t.iter < prev) || g.s_round.size() >= kMaxRoundTicks) {
      *err = "a recorded input is not valid (round " + std::to_string(g.s_epoch) + ", after frame " + std::to_string(r.n) + ")";
      return false;
    }
    prev = t.iter;
    g.s_round.push_back(t);
  }
  return true;
}

void idx_resync();   // [REPLAY-IDX]
// [DURUM-TEKRAR] DC-4: the next seed "inplace" (a state the recording station loaded when it was at set in_place_from)
// that this playback reaches from where it is now: seeds from `from` on (file order), whose load point is not behind the
// set consumed last. Playback loads it when it consumes that set, as the live station did.
void inplace_resync(size_t from) {
  g.inplace_next = SIZE_MAX;
  if (!g.src || g.single) return;
  const auto& seeds = g.src->seeds();
  for (size_t i = from; i < seeds.size(); ++i)
    if (seeds[i].in_place && !key_less(Key{seeds[i].ds_epoch, seeds[i].in_place_from}, g.c)) {
      g.inplace_next = i;
      return;
    }
}

bool load_seed(size_t k, std::string* err) {
  const auto& seeds = g.src->seeds();
  if (k >= seeds.size()) {
    *err = "no seed " + std::to_string(k);
    return false;
  }
  std::vector<ReplayBlob> blobs;
  if (!g.src->load_seed(k, &blobs)) {   // a seed that does not read (CRC, decompression): the source says why
    const std::string why = g.src->error();
    *err = why.empty() ? "seed " + std::to_string(k) + " does not read" : why;
    return false;
  }
  const ReplayBlob* st = find_blob(blobs, "melonds_state");
  if (!st || st->bytes.empty()) {
    *err = "seed " + std::to_string(k) + " has no melonDS state";
    return false;
  }
  std::string e;
  if (!wp2_state_load_mem(st->bytes.data(), st->bytes.size(), &e)) {
    *err = "seed " + std::to_string(k) + ": " + e;
    return false;
  }
  if (!scheduler_ok_impl(g.env.nds, &e)) {   // no frame runs after this: play_start ends the session, a later seed ends playback
    *err = "seed " + std::to_string(k) + ": " + e;
    return false;
  }
  g.state_loaded = true;
  ++g.seed_loads;
  if (const ReplayBlob* mb = find_blob(blobs, "meta")) {
    const auto m = kv_parse(mb->bytes);
    const uint64_t want = kv_u64(m, "ram_fnv", 0);
    const uint64_t got = ram_hash_impl(g.env.nds);
    g.seed_check = want == got ? "ok" : "mismatch";
    std::fprintf(stderr, "[replay] seed %zu loaded: epoch %u next_n %u frame %u, main RAM hash %s (%016llx)\n", k,
                 seeds[k].ds_epoch, seeds[k].next_n, seeds[k].frame, g.seed_check.c_str(), (unsigned long long)got);
  } else {
    g.seed_check = "no meta";
  }
#if BLT2_LAYERC_REPLAY
  const ReplayBlob* lc = g.single ? nullptr : find_blob(blobs, "layerc_session");
  if (!g.single) {
  if (!lc) {
    *err = "seed " + std::to_string(k) + " has no layer C session (recorded by a build without the replay hook)";
    return false;
  }
  if (!g.client) {
    g.client = std::make_unique<wmnet::Client>();
    wmnet::Config cfg;
    cfg.local = g.peer;
    std::string ce;
    if (!g.client->start(cfg, &ce)) {
      *err = "replay client: " + ce;
      return false;
    }
  }
  g.peer->reset_at(seeds[k].ds_epoch);
  if (!layerc_session_ok_impl(lc->bytes, &e)) {
    *err = "seed " + std::to_string(k) + ": " + e;
    return false;
  }
  if (!WM_C(replay_begin)(std::string(lc->bytes.begin(), lc->bytes.end()), g.client.get(), &e)) {
    *err = "layer C refused the seed's session: " + e;
    return false;
  }
  }
#else
  if (!g.single) {
    *err = "this build cannot play replays: layer C has no replay hook (docs/V22_REPLAY_WIRE.md, request R1); seed check: " +
           g.seed_check;
    return false;
  }
#endif
  g.s_epoch = seeds[k].ds_epoch;   // [REPLAY-SP] the input stream's epoch; the ticks that follow are served by next()
  if (g.single && !stream_preload(err)) return false;
  g.fifo.clear();
  g.have_c = true;
  g.c = Key{seeds[k].ds_epoch, seeds[k].next_n - 1u};
  g.c_bitmap = 0;
  g.c_frame = seeds[k].frame;
  g.cur_seed = k;
  g.ended = false;
  g.idle_frames = 0;
  if (g.idx_on) idx_resync();   // [REPLAY-IDX]
  inplace_resync(k + 1);        // [DURUM-TEKRAR] DC-4
  return true;
}

int round_at(const Key& k) {
  int r = 0;
  for (const ReplayMark& m : g.src->marks())
    if (m.kind == ReplayMarkKind::RoundStart && !key_less(k, Key{m.ds_epoch, m.n})) ++r;
  return r;
}

bool later_round_exists() {
  const Key nxt{g.c.e, g.c.n + 1u};
  for (const ReplaySeedPoint& s : g.src->seeds())
    if (key_less(nxt, Key{s.ds_epoch, s.next_n})) return true;
  for (const ReplayMark& m : g.src->marks())
    if (m.kind == ReplayMarkKind::RoundStart && key_less(g.c, Key{m.ds_epoch, m.n})) return true;
  return false;
}

void stop_with(const std::string& why) {
  if (g.error.empty()) g.error = why;
  g.ended = true;
  g.seeking = false;
  std::fprintf(stderr, "[replay] playback stopped: %s\n", why.c_str());
}

// ── [REPLAY-IDX] the round index ──
// The first mark not before the set consumed last (after a seed or index load, and at play start).
void idx_resync() {
  const auto& marks = g.src->marks();
  g.idx_mark = 0;
  while (g.idx_mark < marks.size() && key_less(Key{marks[g.idx_mark].ds_epoch, marks[g.idx_mark].n}, g.c)) ++g.idx_mark;
}
int round_number_of(const ReplayMark& m) {   // 1-based: the round this mark starts
  int r = 0;
  for (const ReplayMark& x : g.src->marks()) {
    if (x.kind != ReplayMarkKind::RoundStart) continue;
    ++r;
    if (x.ds_epoch == m.ds_epoch && x.n == m.n) break;
  }
  return r;
}
// A point at the mark: the state now (the end of the frame whose last consumed set is the mark's), layer C's session, the
// meta (the main RAM hash the load checks, the recorded frame of the set for the time shown).
void idx_capture(const ReplayMark& m) {
#if BLT2_LAYERC_REPLAY
  const clk::time_point t0 = clk::now();
  const std::string lc = WM_C(session_save)();
  if (lc.empty()) {
    ++g.idx_skipped;
    return;
  }
  ReplayBlob lb;
  lb.tag = "layerc_session";
  lb.bytes.assign(lc.begin(), lc.end());
  const auto kv = kv_parse(lb.bytes);
  if (kv_u64(kv, "next_n", 0) != uint64_t(m.n) + 1u || kv_u64(kv, "bind_epoch", ~0ull) != m.ds_epoch) {
    ++g.idx_skipped;   // layer C is not exactly at the mark: no point (the press fast-forwards, as before)
    return;
  }
  ReplayBlob st;
  st.tag = "melonds_state";
  std::string err;
  if (!wp2_state_save_mem(&st.bytes, &err)) {
    ++g.idx_skipped;
    std::fprintf(stderr, "[replay] index: no point at round mark %u/%u: %s\n", m.ds_epoch, m.n, err.c_str());
    return;
  }
  char meta[320];
  std::snprintf(meta, sizeof meta,
                "blt2-replay-index 1\nepoch %u\nmark_n %u\nnext_n %u\nram_fnv 0x%016llx\nrec_frame %u\nframe %u\nconsumed %llu\n",
                m.ds_epoch, m.n, m.n + 1u, (unsigned long long)ram_hash_impl(g.env.nds), g.c_frame,
                g.env.nds ? g.env.nds->NumFrames : 0u, (unsigned long long)g.consumed);
  ReplayBlob mb;
  mb.tag = "meta";
  mb.bytes.assign(meta, meta + std::strlen(meta));
  std::vector<ReplayBlob> blobs;
  blobs.push_back(std::move(st));
  blobs.push_back(std::move(lb));
  blobs.push_back(std::move(mb));
  const int round = round_number_of(m);
  g.src->index_store(m, round, std::move(blobs));
  ++g.idx_stored;
  const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
  g.idx_capture_ms_max = std::max(g.idx_capture_ms_max, ms);
  std::fprintf(stderr, "[replay] index: point of round %d stored (mark %u/%u, %.1f ms on the emulation thread)\n", round,
               m.ds_epoch, m.n, ms);
#else
  (void)m;
#endif
}
// After every played frame: a round start reached exactly (the last consumed set is the mark's) gets a point if the
// source has none; a mark passed without that frame (two sets in one frame) gets none.
void idx_frame_end() {
  if (!g.idx_on || g.ended) return;
  const auto& marks = g.src->marks();
  while (g.idx_mark < marks.size()) {
    const ReplayMark& m = marks[g.idx_mark];
    const Key k{m.ds_epoch, m.n};
    if (key_less(g.c, k)) break;   // not there yet
    if (m.kind == ReplayMarkKind::RoundStart) {
      if (key_less(k, g.c)) ++g.idx_skipped;
      else if (g.src->index_wants(m)) idx_capture(m);
    }
    ++g.idx_mark;
  }
}
// "Sonraki tur" to `m` from the index. false = no usable point and nothing changed (fast-forward as before). A point that
// fails after the console was changed (the state load, the scheduler, the RAM hash, layer C) is dropped and the replay
// recovers from the last seed before the mark with a fast-forward: never a wrong game.
bool idx_jump(const ReplayMark& m) {
  const clk::time_point t0 = clk::now();
  std::vector<ReplayBlob> blobs;
  if (!g.src->index_load(m, &blobs)) {
    ++g.idx_misses;
    g.idx_last = "miss";
    return false;
  }
  const ReplayBlob* st = find_blob(blobs, "melonds_state");
  const ReplayBlob* lc = find_blob(blobs, "layerc_session");
  const ReplayBlob* mb = find_blob(blobs, "meta");
  std::string why;
  std::map<std::string, std::string> meta;
  if (!st || st->bytes.empty() || !lc || !mb) why = "a blob is missing";
  if (why.empty()) {
    meta = kv_parse(mb->bytes);
    const auto lkv = kv_parse(lc->bytes);
    if (kv_u64(meta, "epoch", ~0ull) != m.ds_epoch || kv_u64(meta, "mark_n", ~0ull) != m.n ||
        kv_u64(meta, "next_n", 0) != uint64_t(m.n) + 1u || kv_u64(lkv, "next_n", 0) != uint64_t(m.n) + 1u ||
        kv_u64(lkv, "bind_epoch", ~0ull) != m.ds_epoch || meta.count("ram_fnv") == 0)
      why = "the point is not at this mark";
  }
  if (why.empty() && !layerc_session_ok_impl(lc->bytes, &why)) {}
  if (!why.empty()) {   // the console is untouched: fast-forward from here
    g.src->index_drop(m);
    ++g.idx_refused;
    g.idx_last = "refused: " + why;
    std::fprintf(stderr, "[replay] index: point of mark %u/%u refused (%s); fast-forward\n", m.ds_epoch, m.n, why.c_str());
    return false;
  }
  // from here the console changes
#if BLT2_LAYERC_REPLAY
  std::string e;
  bool ok = wp2_state_load_mem(st->bytes.data(), st->bytes.size(), &e);
  if (ok) g.state_loaded = true;
  if (ok && !scheduler_ok_impl(g.env.nds, &e)) ok = false;
  if (ok) {
    const uint64_t want = kv_u64(meta, "ram_fnv", 0);
    uint64_t got = ram_hash_impl(g.env.nds);
    if (const char* f = std::getenv("BLT2_REPLAY_INDEX_TEST_FAULT"); f && std::string(f) == "ram") got = ~want;   // gates only
    if (got != want) {
      ok = false;
      e = "the main RAM hash differs";
    }
  }
  if (ok && !g.client) {
    g.client = std::make_unique<wmnet::Client>();
    wmnet::Config cfg;
    cfg.local = g.peer;
    if (!g.client->start(cfg, &e)) ok = false;
  }
  if (ok) {
    g.peer->reset_at(m.ds_epoch);
    if (!WM_C(replay_begin)(std::string(lc->bytes.begin(), lc->bytes.end()), g.client.get(), &e)) ok = false;
  }
  if (!ok) {
    g.src->index_drop(m);
    ++g.idx_recovered;
    g.idx_last = "recovered: " + e;
    std::fprintf(stderr, "[replay] index: point of mark %u/%u failed after the load (%s); from the seed before it\n", m.ds_epoch,
                 m.n, e.c_str());
    const auto& seeds = g.src->seeds();
    size_t ks = seeds.size();
    for (size_t k = 0; k < seeds.size(); ++k)
      if (!key_less(Key{m.ds_epoch, m.n}, Key{seeds[k].ds_epoch, seeds[k].next_n - 1u})) ks = k;
    std::string le;
    if (ks == seeds.size()) {
      stop_with("no seed before the round (" + e + ")");
    } else if (!load_seed(ks, &le)) {
      stop_with(le);
    } else {
      idx_resync();
      if (key_less(g.c, Key{m.ds_epoch, m.n})) {
        g.seeking = true;
        g.seek_target = Key{m.ds_epoch, m.n};
      }
    }
    return true;   // handled (recovered or stopped): the caller does not fast-forward from a changed console
  }
  g.src->index_seek(m);
  g.fifo.clear();
  g.have_c = true;
  g.c = Key{m.ds_epoch, m.n};
  g.c_bitmap = 0;
  g.c_frame = uint32_t(kv_u64(meta, "rec_frame", g.c_frame));
  g.ended = false;
  g.seeking = false;
  g.idle_frames = 0;
  ++g.idx_hits;
  g.idx_last = "hit";
  idx_resync();
  inplace_resync(0);   // [DURUM-TEKRAR] DC-4
  const double ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
  g.idx_load_ms_max = std::max(g.idx_load_ms_max, ms);
  std::fprintf(stderr, "[replay] index: jumped to round %d (mark %u/%u) from the index, %.1f ms\n", round_number_of(m), m.ds_epoch,
               m.n, ms);
  return true;
#else
  return false;
#endif
}

// "Sonraki tur": the next round's start (the next round_start mark after the set consumed last). [REPLAY-FMT] The latest
// seed between here and that mark is loaded first (a 3.1 file has one AT every round start: the jump is instant), then
// the replay runs unpaced from there to the mark (a 3.5 room / Party file has a seed per DataSharing session only). With
// no later mark (the last round) the next seed, if any, is loaded, as before.
void next_round() {
  const Key nxt{g.c.e, g.c.n + 1u};
  const auto& seeds = g.src->seeds();
  bool have_mark = false;
  Key mark;
  ReplayMark mark_m;
  for (const ReplayMark& m : g.src->marks()) {
    if (m.kind != ReplayMarkKind::RoundStart || !key_less(g.c, Key{m.ds_epoch, m.n})) continue;
    have_mark = true;
    mark = Key{m.ds_epoch, m.n};
    mark_m = m;
    break;
  }
  // [REPLAY-IDX] a stored point at the mark: the jump is instant (no fast-forward)
  if (have_mark && g.idx_on && idx_jump(mark_m)) return;
  size_t ks = seeds.size();   // the seed to load: its point (the set consumed before it) in (g.c, mark]
  for (size_t k = 0; k < seeds.size(); ++k) {
    const Key at{seeds[k].ds_epoch, seeds[k].next_n};
    if (!key_less(nxt, at)) continue;   // not after the state now (a seed AT now is no jump)
    if (have_mark && key_less(mark, Key{at.e, at.n - 1u})) break;           // past the mark
    ks = k;
    if (!have_mark) break;   // no later round: the first later seed
  }
  if (ks < seeds.size()) {
    std::string e;
    if (!load_seed(ks, &e)) {
      stop_with(e);
      return;
    }
    g.seeking = false;
  }
  if (have_mark && key_less(g.c, mark)) {
    g.seeking = true;
    g.seek_target = mark;
  }
}

// [DURUM-TEKRAR] "Önceki tur": the start of the round before the one being watched (the round_start mark before the last
// one not after the set consumed last). A round point of the file (or the device index) at that mark: the jump is instant;
// otherwise the last seed at or before the mark is loaded and the replay fast-forwards to the mark.
int prev_target() {   // index into marks(), or -1
  const auto& marks = g.src->marks();
  int cur = -1, prev = -1;
  for (size_t i = 0; i < marks.size(); ++i) {
    const ReplayMark& m = marks[i];
    if (m.kind != ReplayMarkKind::RoundStart || key_less(g.c, Key{m.ds_epoch, m.n})) continue;
    prev = cur;
    cur = int(i);
  }
  return prev;
}
void prev_round() {
  const int t = prev_target();
  if (t < 0) return;
  ++g.prev_presses;
  const ReplayMark m = g.src->marks()[size_t(t)];
  const Key mk{m.ds_epoch, m.n};
  if (g.idx_on && idx_jump(m)) {
    ++g.prev_jumps;
    return;
  }
  const auto& seeds = g.src->seeds();
  size_t ks = seeds.size();
  for (size_t k = 0; k < seeds.size(); ++k)
    if (!key_less(mk, Key{seeds[k].ds_epoch, seeds[k].next_n - 1u})) ks = k;   // its point (the set before it) <= the mark
  if (ks == seeds.size()) return;   // no seed before that round (never: a round follows its session's seed)
  std::string e;
  if (!load_seed(ks, &e)) {
    stop_with(e);
    return;
  }
  ++g.prev_seeks;
  g.seeking = key_less(g.c, mk);
  if (g.seeking) g.seek_target = mk;
}

// [3.6 G-ONE-CIKAN-2] an «Öne çıkan anlar» row: play from the set `t`. A target ahead in the round being watched only runs
// forward; otherwise the latest round start at or before it is loaded the «Önceki tur» way (a round point: instant; else the
// last seed before it) and the replay runs unpaced to the target: at most one round.
void jump_to(const Key& t) {
  if (g.single || !g.error.empty()) return;
  ++g.hl_jumps;
  g.hl_target = t;
  g.hl_pending = true;
  if (!g.ended && !key_less(t, g.c) && round_at(t) == round_at(g.c)) {
    ++g.hl_jump_runs;
    g.seeking = key_less(g.c, t);
    if (g.seeking) g.seek_target = t;
    return;
  }
  ++g.hl_jump_loads;
  const auto& marks = g.src->marks();
  int mi = -1;
  for (size_t i = 0; i < marks.size(); ++i)
    if (marks[i].kind == ReplayMarkKind::RoundStart && !key_less(t, Key{marks[i].ds_epoch, marks[i].n})) mi = int(i);
  if (mi >= 0 && g.idx_on) {
    const ReplayMark m = marks[size_t(mi)];
    if (idx_jump(m)) {
      if (g.error.empty() && key_less(g.c, t)) {
        g.seeking = true;
        g.seek_target = t;
      }
      return;
    }
  }
  const auto& seeds = g.src->seeds();
  if (seeds.empty()) return;
  size_t ks = 0;   // the last seed whose point (the set before it) is at or before the target (else the first)
  for (size_t k = 0; k < seeds.size(); ++k)
    if (!key_less(t, Key{seeds[k].ds_epoch, seeds[k].next_n - 1u})) ks = k;
  std::string e;
  if (!load_seed(ks, &e)) {
    stop_with(e);
    return;
  }
  g.seeking = key_less(g.c, t);
  if (g.seeking) g.seek_target = t;
}

void report() {
  if (!g.src) return;
  ReplayProgress p;
  p.started = g.started;
  p.round = g.started ? round_at(g.c) : 0;
  const auto& seeds = g.src->seeds();
  const uint32_t f0 = seeds.empty() ? 0 : seeds.front().frame;
  p.t_ms = g.c_frame > f0 ? uint32_t(double(g.c_frame - f0) * 1000.0 / 59.8261) : 0;
  p.seeking = g.seeking;
  p.ended = g.ended;
  p.can_next_round = g.started && !g.ended && later_round_exists();
  p.can_prev_round = g.started && g.error.empty() && !g.single && prev_target() >= 0;   // [DURUM-TEKRAR]
  p.sets = g.consumed;
  p.key_valid = g.started && g.have_c;   // [G-ONE-CIKAN-2]
  p.key_e = g.c.e;
  p.key_n = g.c.n;
  p.loads = uint32_t(g.seed_loads + g.idx_hits);
  g.src->report(p);
}

void play_frame_end_single() {
  if (!g.started || g.ended) return;
  if (g.seeking && !key_less(g.c, g.seek_target)) g.seeking = false;
}

void play_frame_end() {
  if (g.single) {
    play_frame_end_single();
    return;
  }
  if (!g.started || g.ended) return;
  if (g.consumed != g.idle_mark) {   // emulated frames since layer C last consumed a set (a paused replay runs none)
    g.idle_mark = g.consumed;
    g.idle_frames = 0;
  } else if (g.idle_frames < kEndIdleFrames) {
    ++g.idle_frames;
  }
  // [DURUM-TEKRAR] DC-4: the recording station loaded a state when it was at this set: so does the playback
  if (g.inplace_next != SIZE_MAX && g.inplace_next < g.src->seeds().size()) {
    const ReplaySeedPoint& sp = g.src->seeds()[g.inplace_next];
    if (!key_less(g.c, Key{sp.ds_epoch, sp.in_place_from})) {
      const size_t k = g.inplace_next;
      const bool seeking = g.seeking;
      const Key target = g.seek_target;
      std::string err;
      if (!load_seed(k, &err)) {
        stop_with(err);
        return;
      }
      ++g.inplace_loads;
      std::fprintf(stderr, "[replay] seed %zu loaded in place (the recording station loaded it at set %u/%u)\n", k, sp.ds_epoch,
                   sp.in_place_from);
      g.seeking = seeking && key_less(g.c, target);
      g.seek_target = target;
      return;
    }
  }
  // [REPLAY-FMT, P3-1] the idle rule (R1-1) at a session boundary too: a file recorded before 3.5 can hold the older
  // session's last sets that the live game never consumed; after kEndIdleFrames without a consumption the next
  // session's seed takes over instead of waiting for them forever
  if (g.peer->at_boundary() && (g.peer->drained() || g.idle_frames >= kEndIdleFrames)) {
    if (!g.peer->drained()) {
      ++g.boundary_idle;
      std::fprintf(stderr, "[replay] session boundary: %llu set(s) of the older session were never consumed; next seed\n",
                   (unsigned long long)g.peer->queued());
    }
    // the recording goes on in another DataSharing session: its first seed is the state after that session's first set
    const uint32_t e = g.peer->ahead_epoch();
    const auto& seeds = g.src->seeds();
    size_t k = seeds.size();
    for (size_t i = 0; i < seeds.size(); ++i)
      if (seeds[i].ds_epoch == e) {
        k = i;
        break;
      }
    if (k == seeds.size()) {
      stop_with("no seed for the recording's next DataSharing session (epoch " + std::to_string(e) + ")");
    } else {
      std::string err;
      if (!load_seed(k, &err)) stop_with(err);
    }
  } else if (g.peer->bad_set()) {
    stop_with("a recorded set is not valid (after set " + std::to_string(g.c.n) + ")");
  } else if (g.peer->exhausted() && g.peer->drained()) {
    g.ended = true;   // every recorded set was consumed: "Tekrar bitti"
    g.seeking = false;
    g.end_how = "drained";
    std::fprintf(stderr, "[replay] the end: %llu sets consumed\n", (unsigned long long)g.consumed);
  } else if (g.peer->exhausted() && g.idle_frames >= kEndIdleFrames && g.peer->queued() <= kAhead) {
    // [v22-polish-3 R1-1] the file has ended, layer C holds a few sets and has consumed none for a second: the game no
    // longer takes sets (the live session ended before it consumed them). "Tekrar bitti" instead of waiting forever.
    g.ended = true;
    g.seeking = false;
    g.end_how = "idle";
    g.end_unconsumed = g.peer->queued();
    std::fprintf(stderr, "[replay] the end: %llu sets consumed; the file has ended and %llu set(s) were never consumed\n",
                 (unsigned long long)g.consumed, (unsigned long long)g.end_unconsumed);
  }
  if (g.seeking && !key_less(g.c, g.seek_target)) g.seeking = false;
  if (g.hl_pending && !g.seeking) {   // [G-ONE-CIKAN-2] the first set the jump's view shows at 1x
    g.hl_pending = false;
    g.hl_landed = g.c;
  }
  idx_frame_end();   // [REPLAY-IDX] after the fast-forward's stop: the point is where the fast-forward ends
}

// [DURUM-TEKRAR] tests (BLT2_REPLAY_TEST_BEGIN_AT_LOAD=1): DC-4 case 2 in a real room. The recording begins at this
// station's first state load (durum), in the running session, as a newcomer's would: record_begin is held until then.
struct LateBegin {
  bool armed = false;
  std::shared_ptr<ReplaySink> sink;
  Env env;
  std::string static_id, class_id;
  bool jit = false;
};
LateBegin g_late;
void record_begin_now(std::shared_ptr<ReplaySink> sink, const Env& env, const std::string& static_id,
                      const std::string& class_id, bool jit);

}  // namespace

void record_begin(std::shared_ptr<ReplaySink> sink, const Env& env, const std::string& static_id, const std::string& class_id,
                  bool jit) {
  if (!sink) return;
  if (const char* lb = std::getenv("BLT2_REPLAY_TEST_BEGIN_AT_LOAD"); lb && *lb == '1') {
    g_late = LateBegin{true, std::move(sink), env, static_id, class_id, jit};
    g.env = env;
    hook_on();
    std::fprintf(stderr, "[replay] test: the recording begins at this station's first state load (DC-4 case 2)\n");
    return;
  }
  record_begin_now(std::move(sink), env, static_id, class_id, jit);
}

namespace {
void record_begin_now(std::shared_ptr<ReplaySink> sink, const Env& env, const std::string& static_id,
                      const std::string& class_id, bool jit) {
  g.env = env;
  g.rec = true;
  g.sink = std::move(sink);
  g.sink->identity(static_id, class_id, jit ? "jit" : "interp");
  if (const char* kt = std::getenv("BLT2_REPLAY_KEEP_TAIL"); kt && *kt == '1') g.keep_tail = true;   // tests (R1-1)
  if (const char* pe = std::getenv("BLT2_REPLAY_POINTS"); pe && *pe == '0') g.points_on = false;   // [DURUM-TEKRAR] tests
  hook_on();
  // [DURUM-TEKRAR] DC-4: the recording begins in a running session (the mirror was on: a station that loaded a state
  // records from there). The sets layer C holds and has not consumed yet wait for their consumption; the first seed
  // (the next frame end, layer C's key) is the state now.
  for (const Seen& v : g.fifo) {
    if (v.data.empty() && v.data_len != 0) continue;
    const Key k{v.e, v.n};
    if (g.have_c && !key_less(g.c, k)) continue;
    if (g.rec_have_last && !key_less(g.rec_last, k)) continue;
    ReplaySet r;
    r.ds_epoch = v.e;
    r.n = v.n;
    r.frame = v.rec_frame;
    r.recv_bitmap = v.bitmap;
    r.data_len = v.data_len;
    r.data = v.data;
    g.pend.push_back(std::move(r));
    g.rec_have_last = true;
    g.rec_last = k;
    ++g.begun_late;
  }
  std::fprintf(stderr, "[replay] recording this match (layer C session in seeds: %s)\n",
#if BLT2_LAYERC_REPLAY
               "yes"
#else
               "no, the replay hook R1 is missing: the file will not play"
#endif
  );
}

}  // namespace

void record_begin_single(std::shared_ptr<ReplaySink> sink, const Env& env, const std::string& static_id,
                         const std::string& class_id, bool jit) {
  if (!sink) return;
  g.single = true;
  g.env = env;
  g.rec = true;
  g.sink = std::move(sink);
  g.sink->identity(static_id, class_id, jit ? "jit" : "interp");
  std::fprintf(stderr, "[replay] recording this single-player match (input stream, engine %s)\n", jit ? "jit" : "interp");
}

void play_prepare_single(std::shared_ptr<ReplaySource> src) {
  g.single = true;
  g.play = true;
  g.src = std::move(src);
}

bool stream_active() { return g.single && (g.rec || g.play); }

bool frame_input(InputNow* io) {
  if (!g.single) return true;
  if (g.rec) {
    if (!g.s_active || !g.sink) return true;
    // the tick of this frame: its keys now, its iteration counter at the frame's VBlank point (frame_vblank writes it)
    ReplaySet& r = g.s_pend;
    r = ReplaySet{};
    r.ds_epoch = g.s_epoch;
    r.n = ++g.s_n;
    r.frame = g.env.nds ? g.env.nds->NumFrames : 0;
    r.recv_bitmap = 1;
    r.data_len = kStreamBytes;
    g.s_pend_in = *io;
    g.s_pend_open = true;
    g.s_k_nf = r.frame;
    g.s_k_kp = io->keys;
    g.c = Key{r.ds_epoch, r.n};
    stream_digest(r.ds_epoch, r.n, io->keys);
    g.s_tick_open = true;
    g.s_vb_done = false;
    ++g.sets_rec;
    ++g.consumed;
    return true;
  }
  if (!g.play || !g.started) return true;   // frame 0 of the boot (the console runs released)
  for (int guard = 0; guard < 4 && !g.ended; ++guard) {
    // [Y-X64TEKRAR R4] Until the frame's VBlank point the console runs with the recorded frame that follows the one played last
    // (on the engine of the recording: this frame's own); frame_vblank then picks the frame whose keys the game reads after that
    // VBlank, by the game's iteration counter (see replay.h).
    const size_t idx = g.s_have_iter ? g.s_pos + 1 : 0;
    if (idx < g.s_round.size()) {
      g.s_prov = idx;
      const StreamTick& t = g.s_round[idx];
      *io = t.in;
      g.s_k_nf = g.env.nds ? g.env.nds->NumFrames : 0;
      g.s_k_kp = t.in.keys;
      g.c = Key{g.s_epoch, t.n};
      g.c_frame = t.frame;
      ++g.s_round_n;
      stream_digest(g.s_epoch, g.s_round_n, io->keys);
      g.s_tick_open = true;
      g.s_vb_done = false;
      ++g.consumed;
      return true;
    }
    // every recorded frame of the round was played: the next round's seed takes over, or the recording is over
    if (!g.s_ahead_ok) {
      g.ended = true;
      g.seeking = false;
      g.end_how = "drained";
      std::fprintf(stderr, "[replay] the end: %llu frames played (%llu took other recorded keys at the VBlank point)\n",
                   (unsigned long long)g.consumed, (unsigned long long)g.s_vb_switch);
      break;
    }
    const auto& seeds = g.src->seeds();
    size_t k = seeds.size();
    for (size_t i = 0; i < seeds.size(); ++i)
      if (seeds[i].ds_epoch == g.s_ahead.ds_epoch) {
        k = i;
        break;
      }
    std::string err;
    if (k == seeds.size()) err = "no seed for the recording's next round (epoch " + std::to_string(g.s_ahead.ds_epoch) + ")";
    else if (!load_seed(k, &err)) {}
    else continue;
    stop_with(err);
  }
  report();
  return false;
}

namespace {
bool vblank_impl(InputNow* io, bool mid_frame) {
  if (!g.single || !g.s_tick_open || g.s_vb_done) return false;
  g.s_vb_done = true;
  const uint32_t c = rd32(kIterWord);
  if (g.dig_raw && g.env.nds) {   // tests: a KEYINPUT read before the VBlank point (the flag is restored at frame_end)
    g.s_k_pre = !g.env.nds->LagFrameFlag;
    if (mid_frame) g.env.nds->LagFrameFlag = true;
    g.s_k_mid = mid_frame;
    g.s_k_vb = c;
    g.s_k_d = digest_now();
    g.s_k_armed = true;
  }
  if (g.rec) {
    if (!g.s_pend_open || !g.sink) return false;
    g.s_pend_open = false;
    uint32_t it = c;
    if (it < g.s_last_iter) it = g.s_last_iter;   // the counter never goes back within a round of a file
    g.s_last_iter = it;
    stream_encode(g.s_pend_in, it, &g.s_pend.data);
    g.s_k_keys = g.s_pend_in.keys;
    g.sink->set(g.s_pend);
    return false;
  }
  if (!g.play || !g.started || g.ended || g.s_round.empty()) return false;
  // The keys the game reads after this VBlank are those the recording had at the VBlank where the counter showed the same
  // iteration: the first recorded frame of that iteration, then the next recorded frames of it at the further VBlanks of the
  // iteration (lag frames: the game is still busy and reads nothing), the last one again when this playback's iteration is
  // longer. The game waits for a VBlank before each read and bumps the counter before that wait, so the first VBlank of an
  // iteration is where it reads; how many DS frames an iteration lasts depends on the engine (GS-ENGINE), this does not.
  const bool moved = !g.s_have_iter || c != g.s_cur_iter;
  size_t idx;
  if (moved) {
    idx = size_t(std::lower_bound(g.s_round.begin(), g.s_round.end(), c,
                                  [](const StreamTick& t, uint32_t v) { return t.iter < v; }) - g.s_round.begin());
    if (idx >= g.s_round.size()) idx = g.s_round.size() - 1;   // past the recording's last iteration: its last frame again
  } else if (g.s_pos + 1 < g.s_round.size() && g.s_round[g.s_pos + 1].iter == g.s_round[g.s_pos].iter) {
    idx = g.s_pos + 1;
  } else {
    idx = g.s_pos;
  }
  g.s_have_iter = true;
  g.s_cur_iter = c;
  g.s_pos = idx;
  const StreamTick& t = g.s_round[idx];
  g.c = Key{g.s_epoch, t.n};
  g.c_frame = t.frame;
  g.s_k_keys = t.in.keys;
  if (idx == g.s_prov) return false;
  *io = t.in;
  ++g.s_vb_switch;
  return true;
}
}  // namespace

bool frame_vblank(InputNow* io) { return vblank_impl(io, true); }

void play_prepare(std::shared_ptr<ReplaySource> src) {
  g.play = true;
  g.src = std::move(src);
  g.null_peer = std::make_shared<NullPeer>();
  wmnet::set_local_peer(g.null_peer);   // layer A: a configured "relay", so layer C runs in seq mode; A stays dormant
  g.peer = std::make_shared<ReplayPeer>(g.src);
}

bool play_start(const Env& env, std::string* err) {
  g.env = env;
  if (!g.src || g.src->seeds().empty()) {
    *err = "the replay has no seed";
    return false;
  }
  hook_on();
  if (g.single && !env.rom_known) {   // the iteration counter and the scene are the EU image's addresses
    *err = "a single-player replay needs the European game image it was recorded with";
    stop_with(*err);
    report();
    return false;
  }
  // [REPLAY-IDX] rooms / Party of format_rev 2 (the source decides); never a single-player stream
  g.idx_on = !g.single && g.src->index_begin(env.nds && env.nds->IsJITEnabled() ? "jit" : "interp");
  // [DURUM-TEKRAR] DC-4 (design §4): a station that loaded a state before its first round (a newcomer that recorded from
  // the start of its session): its replay starts with the loaded state. No round of the room was played before it.
  size_t first = 0;
  if (!g.single) {
    const auto& seeds = g.src->seeds();
    for (size_t i = 1; i < seeds.size(); ++i) {
      if (!seeds[i].in_place) continue;
      bool round_before = false;
      for (const ReplayMark& m : g.src->marks())
        if (m.kind == ReplayMarkKind::RoundStart && !key_less(Key{seeds[i].ds_epoch, seeds[i].in_place_from}, Key{m.ds_epoch, m.n}))
          round_before = true;
      if (!round_before) first = i;
      break;
    }
  }
  if (!load_seed(first, err)) {
    stop_with(*err);
    report();
    return false;
  }
  g.started = true;
  report();
  return true;
}

// [3.6 H-IZ-GUNLUK] NDS_WMNET_DS_TRACE of a clean-layer build (ds_trace.h): the mirror hooks on, the trace file opens
bool trace_open(const Env& env, std::string* err) {
  g.env = env;
  std::string e;
  if (!ds_trace::open_from_env(&e)) {
    if (err) *err = e;
    return false;
  }
  if (ds_trace::active()) hook_on();
  return true;
}

bool digest_open(const std::string& path, const Env& env, std::string* err) {
  if (path.empty()) return true;
  g.env = env;
  g.dig = std::fopen(path.c_str(), "w");
  if (!g.dig) {
    *err = "cannot write the replay digest log " + path;
    return false;
  }
  std::setvbuf(g.dig, nullptr, _IOFBF, 1 << 16);
  g.dig_raw = std::getenv("BLT2_REPLAY_DIGEST_RAW") != nullptr;
  std::fprintf(g.dig, "# blt2 replay digest v1 (state at the Step entry of each consumed set)\n");
  hook_on();
  return true;
}

void frame_end(const Env& env) {
  g.env = env;
  if (g.single && g.s_tick_open) {
    InputNow none;
    if (!g.s_vb_done) vblank_impl(&none, false);   // a frame that ended without a VBlank point (the console asleep): its end
    g.s_tick_open = false;
    if (g.s_k_armed && env.nds) {   // tests: KEYINPUT read before / after the VBlank point; the flag and the lag count restored
      g.s_k_armed = false;
      const bool post = g.s_k_mid && !env.nds->LagFrameFlag;
      if (g.s_k_mid) {
        if (g.s_k_pre && !post && env.nds->NumLagFrames > 0) --env.nds->NumLagFrames;
        env.nds->LagFrameFlag = !(g.s_k_pre || post);
      }
      if (g.dig)
        std::fprintf(g.dig,
                     "K %llu nf=%u pre=%d rd=%d vb=%u ite=%u kp=%03x kr=%03x vrng=%08x vtick=%u vscene=%x vrecs=%016llx vobjs=%016llx\n",
                     (unsigned long long)g.consumed, g.s_k_nf, g.s_k_pre ? 1 : 0, post ? 1 : 0, g.s_k_vb, rd32(kIterWord),
                     unsigned(g.s_k_kp), unsigned(g.s_k_keys), g.s_k_d.rng, g.s_k_d.tick, g.s_k_d.scene,
                     (unsigned long long)g.s_k_d.recs, (unsigned long long)g.s_k_d.objs);
    }
  }
  if (g.rec) {
    if (g.single) rec_frame_end_single();
    else rec_frame_end();
  }
  if (g.play) {
    play_frame_end();
    report();
  }
}

StepPlan play_plan() {
  StepPlan p;
  g.plan_seeking = false;
  if (!g.play || !g.started) return p;
  const ReplayControls ctl = g.src->controls();
  if (!g.ctl_seen) {
    g.ctl_seen = true;
    g.next_round_seen = ctl.next_round;
    g.prev_round_seen = ctl.prev_round;
    g.jump_seen = ctl.jump;
  } else if (ctl.next_round != g.next_round_seen) {
    g.next_round_seen = ctl.next_round;
    if (!g.ended) next_round();
    report();
  }
  if (ctl.prev_round != g.prev_round_seen) {   // [DURUM-TEKRAR] also from "Tekrar bitti" (not after an error)
    g.prev_round_seen = ctl.prev_round;
    if (g.error.empty() && !g.single) prev_round();
    report();
  }
  if (ctl.jump != g.jump_seen) {   // [G-ONE-CIKAN-2] a highlight row, also from "Tekrar bitti"
    g.jump_seen = ctl.jump;
    jump_to(Key{ctl.jump_e, ctl.jump_n});
    report();
  }
  if (g.ended) {
    p.frames = 0;
    p.paused = true;
  } else if (g.seeking) {
    p.frames = 100000;   // bounded by play_stop_early (time budget, target)
    p.fast = true;
    p.seeking = true;
    g.plan_seeking = true;
  } else if (ctl.paused) {
    p.frames = 0;
    p.paused = true;
  } else {
    p.frames = ctl.speed >= 4 ? 4u : (ctl.speed >= 2 ? 2u : 1u);
    p.fast = p.frames > 1;
  }
  return p;
}

bool play_stop_early(double elapsed_ms) {
  if (!g.play) return false;
  if (g.ended) return true;
  if (!g.plan_seeking) return false;           // 1x / 2x / 4x: the planned frames run
  return !g.seeking || elapsed_ms >= kSeekBudgetMs;   // the target is reached, or this present's budget is spent
}

bool take_state_loaded() {
  const bool v = g.state_loaded;
  g.state_loaded = false;
  return v;
}

std::string play_error() { return g.error; }
bool recording() { return g.rec; }
bool playing() { return g.play; }

std::string debug_json() {
  char b[4096];
  std::snprintf(b, sizeof b,
                "{\"single\":%s,\"recording\":%s,\"playing\":%s,\"layerc_hook\":%s,\"consumed\":%llu,\"epoch\":%u,\"n\":%u,"
                "\"mirror_miss\":%llu,\"stale_dropped\":%llu,\"min_epoch\":%u,\"fifo\":%zu,\"digest_lines\":%llu,"
                "\"rec\":{\"sets\":%llu,\"out_of_order\":%llu,\"seeds\":%d,\"seed_state_bytes\":%llu,\"seed_ms_max\":%.2f,"
                "\"seed_ms_avg\":%.2f,\"marks\":%llu,\"layerc_mismatch\":%llu,\"seed_failed\":%s,\"pre\":%zu,"
                "\"pend\":%zu,\"pend_overflow\":%llu,\"keep_tail\":%s,\"epoch_tail_dropped\":%llu,"
                "\"points\":%llu,\"points_on\":%s,\"points_skipped\":%llu,\"point_ms_max\":%.2f,\"inplace_seeds\":%llu,"
                "\"marks_skipped\":%llu,\"refed_rec\":%llu,\"begun_late\":%llu,\"late_begins\":%llu},"
                "\"play\":{\"started\":%s,\"ended\":%s,\"seeking\":%s,\"seed\":%zu,\"seed_loads\":%llu,\"seed_check\":\"%s\","
                "\"delivered\":%llu,\"end\":\"%s\",\"end_unconsumed\":%llu,\"boundary_idle\":%llu,\"error\":\"%s\","
                "\"index\":{\"on\":%s,\"stored\":%llu,\"skipped\":%llu,\"hits\":%llu,\"misses\":%llu,\"refused\":%llu,"
                "\"recovered\":%llu,\"capture_ms_max\":%.2f,\"load_ms_max\":%.2f,\"last\":\"%s\"},"
                "\"inplace_loads\":%llu,\"prev\":{\"presses\":%llu,\"jumps\":%llu,\"seeks\":%llu},"
                "\"hl_jump\":{\"n\":%llu,\"loads\":%llu,\"runs\":%llu,\"pending\":%s,\"target\":[%u,%u],\"landed\":[%u,%u]}}}",
                g.single ? "true" : "false", g.rec ? "true" : "false", g.play ? "true" : "false",
#if BLT2_LAYERC_REPLAY
                "true",
#else
                "false",
#endif
                (unsigned long long)g.consumed, g.c.e, g.c.n, (unsigned long long)g.mirror_miss,
                (unsigned long long)g.stale_dropped, g.min_epoch, g.fifo.size(), (unsigned long long)g.dig_lines,
                (unsigned long long)g.sets_rec, (unsigned long long)g.out_of_order, g.seeds, (unsigned long long)g.seed_bytes,
                g.seed_ms_max, g.seeds ? g.seed_ms_sum / g.seeds : 0.0, (unsigned long long)g.marks,
                (unsigned long long)g.layerc_mismatch, g.seed_failed ? "true" : "false", g.pre.size(), g.pend.size(),
                (unsigned long long)g.pend_overflow, g.keep_tail ? "true" : "false", (unsigned long long)g.epoch_tail_dropped,
                (unsigned long long)g.points, g.points_on ? "true" : "false", (unsigned long long)g.points_skipped, g.point_ms_max,
                (unsigned long long)g.inplace_seeds, (unsigned long long)g.marks_skipped, (unsigned long long)g.refed_rec,
                (unsigned long long)g.begun_late, (unsigned long long)g.late_begins,
                g.started ? "true" : "false", g.ended ? "true" : "false", g.seeking ? "true" : "false", g.cur_seed,
                (unsigned long long)g.seed_loads, g.seed_check.c_str(), g.peer ? (unsigned long long)g.peer->delivered() : 0ull,
                g.end_how.c_str(), (unsigned long long)g.end_unconsumed, (unsigned long long)g.boundary_idle, g.error.c_str(),
                g.idx_on ? "true" : "false", (unsigned long long)g.idx_stored, (unsigned long long)g.idx_skipped,
                (unsigned long long)g.idx_hits, (unsigned long long)g.idx_misses, (unsigned long long)g.idx_refused,
                (unsigned long long)g.idx_recovered, g.idx_capture_ms_max, g.idx_load_ms_max, g.idx_last.c_str(),
                (unsigned long long)g.inplace_loads, (unsigned long long)g.prev_presses, (unsigned long long)g.prev_jumps,
                (unsigned long long)g.prev_seeks, (unsigned long long)g.hl_jumps, (unsigned long long)g.hl_jump_loads,
                (unsigned long long)g.hl_jump_runs, g.hl_pending ? "true" : "false", g.hl_target.e, g.hl_target.n, g.hl_landed.e,
                g.hl_landed.n);
  return b;
}

// ── [DURUM-CEKIRDEK] ──
void mirror_on(const Env& env) {
  g.env = env;
  hook_on();
}
bool last_key(uint32_t* e, uint32_t* n) {
  if (!g.have_c) return false;
  *e = g.c.e;
  *n = g.c.n;
  return true;
}
void set_set_observer(void (*fn)(const wmnet::DsSet&)) { g.set_obs = fn; }
void mirror_rewind(uint32_t e, uint32_t n, const std::vector<std::pair<uint32_t, uint16_t>>& refed,
                   const std::vector<wmnet::DsSet>* sets) {
  // the sets layer C took and has not consumed stay behind the ones it gets again
  const bool had_c = g.have_c;
  const Key was = g.c;
  std::deque<Seen> f;
  for (size_t i = 0; i < refed.size(); ++i) {
    Seen v;
    v.e = e;
    v.n = refed[i].first;
    v.bitmap = refed[i].second;
    v.rec_frame = g.frame_hi;
    if (sets && i < sets->size() && (*sets)[i].n == v.n) {   // [DURUM-TEKRAR] DC-4: the bytes, for a recording
      v.data_len = (*sets)[i].data_len;
      v.data = (*sets)[i].data;
    }
    f.push_back(std::move(v));
  }
  for (Seen& v : g.fifo)
    if (v.e == e && v.n > n + uint32_t(refed.size())) f.push_back(std::move(v));
  g.fifo.swap(f);
  g.have_c = true;
  g.c = Key{e, n};
  g.c_bitmap = 0;
  if (g_late.armed) {   // [DURUM-TEKRAR] tests: DC-4 case 2, the recording begins now, at the loaded state
    g_late.armed = false;
    LateBegin lb = std::move(g_late);
    record_begin_now(std::move(lb.sink), lb.env, lb.static_id, lb.class_id, lb.jit);
    if (g.env.rom_known) g.scene = rd32(v22::kSceneCur);
    if (const uint32_t now = g.env.nds ? g.env.nds->NumFrames : 0u; now + g.frame_bias < g.frame_hi)
      g.frame_bias = g.frame_hi - now;   // the sets it moved carry the frames before the load
    take_seed("begin");   // the file's first seed: the loaded state itself (layer C at the load's set)
    ++g.late_begins;
    std::fprintf(stderr, "[replay] test: recording begun at the load of set %u/%u (%zu set(s) handed again)\n", e, n, refed.size());
    return;
  }
  // [DURUM-TEKRAR] DC-4: this station records. Every set it consumed in the first pass is in the file already (written
  // when consumed; the handed-again sets are not tapped again), so nothing is written twice. A handed-again set the file
  // does not have yet (the recording began after the sets were taken) waits for its consumption like a tapped one. The
  // marks and round points up to the set it was at belong to the first pass; the state it loaded goes into the file as
  // a seed "inplace" at the load's key, which playback loads when it reaches that same set (the live station's
  // sequence: the first pass, the load, the sets again).
  if (!g.rec || !g.sink) return;
  if (g.env.rom_known) g.scene = rd32(v22::kSceneCur);   // the loaded console's scene: no boundary is seen twice
  if (const uint32_t now = g.env.nds ? g.env.nds->NumFrames : 0u; now + g.frame_bias < g.frame_hi)
    g.frame_bias = g.frame_hi - now;   // the loaded state's frame counter is behind the file's: the file's frames go on
  if (had_c && (!g.rec_high_set || key_less(g.rec_high, was))) {
    g.rec_high = was;
    g.rec_high_set = true;
  }
  std::deque<ReplaySet> front;
  for (const Seen& v : g.fifo) {
    if (v.n > n + uint32_t(refed.size())) break;
    const Key k{v.e, v.n};
    if (g.rec_have_last && !key_less(g.rec_last, k)) continue;
    if (v.data.empty() && v.data_len != 0) continue;
    ReplaySet r;
    r.ds_epoch = v.e;
    r.n = v.n;
    r.frame = v.rec_frame;
    r.recv_bitmap = v.bitmap;
    r.data_len = v.data_len;
    r.data = v.data;
    front.push_back(std::move(r));
    g.rec_have_last = true;
    g.rec_last = k;
    ++g.refed_rec;
  }
  if (!front.empty()) {
    for (ReplaySet& r : g.pend) front.push_back(std::move(r));
    g.pend.swap(front);
  }
  if (g.seeded_any && !g.seed_failed && g.seeds < kMaxSeeds && had_c && was.e == e && was.n >= n) {
    take_seed("load", was.n == 0 ? 1u : was.n);   // (0 means "not in place"; a load at set 0 never happens)
    ++g.inplace_seeds;
  }
}
void digest_note(const std::string& line) {
  if (!g.dig) return;
  std::fprintf(g.dig, "L %s\n", line.c_str());
  std::fflush(g.dig);
}
uint64_t ram_hash(const melonDS::NDS* nds) { return ram_hash_impl(nds); }
bool scheduler_ok(const melonDS::NDS* nds, std::string* why) { return scheduler_ok_impl(nds, why); }
bool layerc_session_ok(const std::vector<uint8_t>& text, std::string* why) {
  return layerc_session_ok_impl(text, why);
}
std::string digest_fields() {
  const Digest d = digest_now();
  char b[200];
  std::snprintf(b, sizeof b, "rng=%08x tick=%u scene=%x recs=%016llx objs=%016llx wl=%016llx", d.rng, d.tick, d.scene,
                (unsigned long long)d.recs, (unsigned long long)d.objs, (unsigned long long)d.wl);
  return b;
}

void reset() {
  if (g.rec && !g.pend.empty())   // [v22-polish-3 R1-1] the end of a recording: these never reached the game
    std::fprintf(stderr, "[replay] recording ends: %zu set(s) handed to layer C and never consumed are left out (last n %u)\n",
                 g.pend.size(), g.pend.back().n);
#if BLT2_LAYERC_REPLAY
  if (g.play && !g.single) WM_C(replay_end)();
#endif
  ds_trace::close();   // [H-IZ-GUNLUK]
  if (g.hooked) {
    wmnet::set_ds_tap(wmnet::DsTap{});
    e6_set_ds_step_hook(nullptr);
  }
  if (g.play && g.null_peer) wmnet::set_local_peer(nullptr);
  if (g.client) g.client->stop(false);
  if (g.dig) std::fclose(g.dig);
  g = Rt{};
}

}  // namespace blt2::session::replay_rt
