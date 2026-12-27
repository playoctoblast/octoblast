// app20/session/spect_session.cpp -- see spect_session.h ([SEY-8], docs/v35/SEY-8.md).
//
// Carried from the spikes (not merged, ported here onto v35/int): w9/sey2 app20/session/replay.cpp's RebuildPeer, the
// host's A on Recruiting and the phase-5 setup write (SEY-2), w9/sey0's live pacing (no exhausted latch, the buffer
// drives the speed, never a frame without a set). New in SEY-8: the link source (SpectatorLink instead of the loopback
// tap), the per-BSS association from SPEC_ASSOC (KI-1: aids, MACs, SSIDs, MB request data = names and colours), the
// lobby-only children (aid gaps, KI-S2-1), LEFT, the host's engine, the host-statue rule of ruling 161 (the view goes on
// to The Result), the divergence check (this seat's own record against the real host's), game sound at 1x, the ETA.
#include "session/spect_session.h"

#include "NDS.h"

#include "session/spect_link.h"
#include "session/durum.h"        // [DURUM-YOLLAR] the rebuild newcomer's load
#include "session/durum_link.h"   // [DURUM-YOLLAR] its seed agent
#include "session/spect_own_check.h"   // [REJOIN-L2] the own-record check
#include "session/gec_seats.h"   // [GEC-1] the empty seats and the team rule
#include "session/v22_ram.h"
#include "wm_net.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <variant>
#include <vector>

namespace blt2::session::spect_rt {

namespace {

using clk = std::chrono::steady_clock;

// fields of the game's link work area (the SEY-2 spike's constants)
constexpr uint32_t kWlPhase = 0x12Fu, kWlSub = 0x130u, kWlComm = 0x131u, kWlRole = 0x136u, kWlBarrier = 0x13Au;
constexpr uint32_t kWlSetupPtr = 0x1ACu, kWlLobby = 0x2CCu, kWlLobbyEntry = 0x1Eu, kWlRule = 0x12Cu;
constexpr uint32_t kRngWord = 0x0210DD18u;
constexpr uint32_t kPlayerKinds = 0x0210E0ACu;   // [BOT-1] u8 x 8: 0 none, 1 human, 4 / 5 computer (Normal / Hard); docs/v35/BOT-0.md
constexpr uint32_t kWlOwnAid = 0x12Eu;   // [REJOIN-1, route A of REJOIN-VIEW] the game's own aid (ram_view own_slot, v22_ram)
constexpr uint32_t kWlRecords = 0x1CCu, kWlRecordStride = 0x20u;   // WLWork's copy of the set's records (replay.cpp's `recs`)
constexpr uint32_t kPressFixFrames = 600;   // LF-8-1: the injected record must show up in WLWork's copy within 10 s of frames
constexpr size_t kSetupBytes = 0x128u, kSetupEntry = 0x24u;
constexpr uint32_t kSceneTheResult = 0x14u;
constexpr uint32_t kSceneBattle = 0x18u, kSceneRoundEnd = 0x17u;   // [REJOIN-1] route A: the returning seat's own view only here
constexpr size_t kAhead = 4;                // sets handed to layer C beyond what it consumed
constexpr uint64_t kRbKidsSettle = 90;      // frames the room is full before the host's A
constexpr uint64_t kRbPressFrames = 12;     // the A is held this long
constexpr uint64_t kRbPressEvery = 240;     // and pressed again while the host is still recruiting
constexpr uint64_t kCatchUp = 90;           // sets behind (1.5 s): unpaced ...
constexpr uint64_t kTarget = 24;            // ... until this close; also the jitter buffer refilled after a starve (0.4 s)
constexpr double kSilentEndS = 25.0;        // waiting with nothing to play, the link unanswered (after its 5 s of silence): the view ends
constexpr uint32_t kStallFrames = 900;      // the game took no set for 15 s of frames while sets were waiting: diverged
constexpr uint32_t kEndIdle = 120;          // after CLOSE: the game took no set for 2 s of frames
constexpr double kSeekBudgetMs = 12.0;
constexpr uint32_t kFramesBeforeFirstSet = 1620;   // SEY-2 §4.1 measured 2,532 on the w9/sey2 walk; v35/int's C1/C2 walk: DataSharing open at ~1,565, first set ~1,600 (SEY-8 runs; debug JSON frames)
constexpr double kSetsPerS = 59.8261;
// [REJOIN-1] a returning station plays like a member once it is at the live edge: a small buffer instead of the spectator's
// 0.4 s (its keys go kRjMargin sets beyond the measured lag + L), unpaced back to kRjTarget when it falls kRjCatchUp behind
constexpr uint64_t kRjTarget = 2, kRjCatchUp = 8, kRjReadyLag = 4;
constexpr uint32_t kRjMargin = 2, kRjRing = 8, kRjAheadMax = 6;
constexpr double kRjDryS = 1.0;             // [3.7 Q-ARKAPLAN H-509] in its own seat: frames run on for this long without a set
// [3.6 A-YERINE-GEC H-108] at most this many sets are filled with one frame's keys (one REJOIN_KEYS run): a longer jump is a
// stall whose older sets the relay has built already
constexpr uint32_t kRjFillMax = uint32_t(spect::kRejoinKeysMax);

uint64_t mono_us() {
  return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(clk::now().time_since_epoch()).count());
}
unsigned popcount8(unsigned b) { unsigned c = 0; for (; b; b &= b - 1u) ++c; return c; }

// ── the rebuild peer: the party peer for layer A (MB lobby, re-association, port-14 acks of the virtual children), every
// association under the recorded aid's identity; layer C's DataSharing served the recorded session ──
class RebuildPeer final : public wmnet::LocalPeer {
 public:
  RebuildPeer(std::shared_ptr<wmnet::LocalPeer> inner, spect::Link* link, const spect::Open& open,
              const std::vector<spect::AssocTable>& tabs)
      : inner_(std::move(inner)), link_(link), rec_(open), chk_(open.l) {
    for (const auto& t : tabs) {
      if (t.kind == 2) match_ = t, have_match_ = true;
      if (t.kind == 1) lobby_ = t, have_lobby_ = true;
    }
    for (uint8_t a = 1; a < 8; ++a) {
      if (have_match_ && (match_.aid_mask & (1u << a))) match_aids_.push_back(a);
      if (have_lobby_ && (lobby_.aid_mask & (1u << a))) lobby_aids_.push_back(a);
    }
    if (!have_lobby_) lobby_aids_ = match_aids_;   // no lobby table: the match aids in the lobby too (MACs of the match)
  }
  size_t lobby_kids() const { return lobby_aids_.size(); }
  size_t match_kids() const { return match_aids_.size(); }
  bool opened() const { return opens_ > 0; }
  uint32_t local_epoch() const { return local_epoch_; }
  uint32_t rec_epoch() const { return rec_.ds_epoch; }
  uint64_t queued() const { return delivered_ - consumed_; }
  uint64_t delivered() const { return delivered_; }
  uint64_t consumed() const { return consumed_; }
  bool has_ahead() const { return have_ahead_; }
  const std::string& bad() const { return bad_.empty() ? chk_.bad() : bad_; }
  uint32_t host_gone_n() const { return host_gone_n_; }
  bool parent_lost() const { return parent_lost_; }
  uint64_t checks() const { return checks_ + chk_.checks(); }
  uint64_t relay_skipped() const { return chk_.relay_skipped(); }   // [REJOIN-L2] inputs whose stream record was the relay's
  uint64_t cold_skipped() const { return chk_.cold_skipped(); }     // [REJOIN-L2] inputs of the start before a warm record
  uint64_t macs() const { return macs_; }
  uint64_t names() const { return names_; }
  uint64_t swallowed() const { return swallowed_; }
  uint64_t lefts() const { return lefts_; }
  uint64_t k1s() const { return k1s_; }
  uint32_t last_handed_n() const { return last_n_; }
  // every frame's end: is the Results screen up, does it wait for this seat's OK (the state after the sets consumed so far)
  void set_results(bool up, bool waiting) {
    results_up_ = up;
    results_waiting_ = waiting;
    results_at_ = consumed_;
  }
  // [DURUM-YOLLAR] "opened by state" (docs/v36/DURUM-YOLLAR.md): a rebuild newcomer holds the game's DataSharing open back
  // (no DsOpen event, no set) while its seed agent brings the room host's J. Then either the J is loaded (state_attach: the
  // console is the host's at J, layer C took the state's binding, so the sets go out under the ROOM's epoch from J's next
  // set on, the older ones dropped with their events) or the hold ends (release_hold: the open goes out as it would have,
  // the sets from set 0: today's rebuild).
  void set_seed_hold(bool on) { seed_hold_ = on; }
  bool holding() const { return held_; }
  bool attached() const { return attached_; }
  uint64_t skipped() const { return skipped_; }
  void release_hold() {
    if (!held_) return;
    held_ = false;
    ev_.push_back(std::move(held_ev_));
    std::fprintf(stderr, "[spect] state hold released: the DataSharing open goes out, the rebuild plays from set 0\n");
  }
  // [3.7 P-ANLAR] `epoch` = the session the state's layer C is bound to: the room's own (a state the room's host made) or, for a round
  // point a rebuild of the file made («Analiz»), that rebuild's; the sets go out under it, the keys it reports stay the room's
  void state_attach(uint32_t next_n, uint32_t epoch) {
    held_ = false;
    attached_ = true;
    local_epoch_ = epoch;
    skip_below_ = next_n;
    // the counters read as set numbers (host gone, the own-record trim, the ETA): a state-loaded rebuild consumed the
    // sets below next_n inside the state (u2_hostmig: counted from 0, the host-gone OK was never pressed)
    const uint64_t q = delivered_ - consumed_;
    consumed_ = next_n;
    delivered_ = next_n + q;
    drop_old();
    std::fprintf(stderr, "[spect] state attached: the room's session %u from set %u (%llu older sets dropped)%s\n", rec_.ds_epoch, next_n,
                 (unsigned long long)skipped_, epoch == rec_.ds_epoch ? "" : ", a state of a rebuild");
  }
  void force_diverge_at(int64_t n) { force_n_ = n; }
  void set_press_record(bool on) { press_mode_record_ = on; }
  // [REJOIN-1] route A: while this seat presents the returning child's aid (battle scenes) its own records are that
  // view's, not the host's: the records it pushes then are not checked (counted); every other record keeps the check
  void set_view_patched(bool on) { view_patched_ = on; }
  bool view_patched() const { return view_patched_; }
  uint64_t view_skipped() const { return chk_.view_skipped(); }
  uint64_t host_presses() const { return host_presses_; }
  // LF-8-1: the aid-0 record of the press set as handed to layer C (with this seat's A) and its key byte before the A
  struct PressFix {
    bool pending = false;
    uint32_t n = 0;
    uint8_t orig = 0;
    bool twin = false;   // [3.7 N-HOSTDONUS] an equal record was up before the press set was consumed (log)
    std::vector<uint8_t> rec;
  };
  PressFix& press_fix() { return fix_; }
  // [3.7 N-HOSTDONUS] the frame that consumes set n pushes this seat's input n (ds_push_input): the game has taken set n
  bool set_consumed(uint32_t n) const { return next_index_ != UINT64_MAX && next_index_ > uint64_t(n); }
  // [TEKRAR-KOK] the host seat's own keypad. The live host's game reads its local pad outside the lockstep records too (The
  // Result: the first A skips the score count, so the OK prompt and the start barrier's bit 2 come earlier; server replay
  // 02b9b42f stopped at input 52392 because the rebuild's pad was 0). That pad is in the stream: the host's record of input i
  // (aid 0 of set L + i) carries the keys of the frame that built it, and the game builds input i + 1 in the frame that
  // consumes set i (K = 0). So the frame about to consume set c gets aid 0's keys of set c + 1 + L as its pad. A spectator
  // or a stored file waits until that set is in (wait_pad); a returning station or a newcomer never waits (pad 0 when not in).
  void set_wait_pad(bool on) { wait_pad_ = on; }
  bool wait_pad() const { return wait_pad_; }
  // [3.7 N-DONUS] the sets a pad-waiting rebuild holds beyond the one it plays (set n + 1 + L must be in before set n goes);
  // none once the session's CLOSE is in (or the room's end, a dead link), also while the link still holds sets: the pacing has
  // to let a frame run for pad_ready to take them, else a session that closes right after the wait went on would never end
  uint64_t pad_horizon() const { return wait_pad_ && !stream_ending() ? uint64_t(rec_.l) + 1u : 0u; }
  bool stream_ending() const {   // [3.7 X-GIRIS2] CLOSE in (sets may be left), the room's end or a dead link
    uint32_t fin = 0;
    std::string why;
    return link_->closed_received(&fin) || link_->room_end() || link_->failed(&why);
  }
  uint16_t host_pad() {
    if (next_index_ == UINT64_MAX || view_patched_) return 0;   // before the first set; route A presents a child's view
    const uint64_t want = next_index_ + 1u + rec_.l;
    // [3.7 N-CILA] N-HOSTDONUS KI-3: after the host left, its records are the statue's (keys 0). On the Results the players' games go on
    // reading their LOCAL pads (an A skips the score count, N-DONUS H-422), so a player that presses early is at its OK prompt while
    // this seat, which nobody holds, still counted: it took no OK, missed the round's start barrier and the view ended "diverged". Its
    // pad there is the A of whoever is live, at the very frame that player's game read it (the same lookahead as the host's own pad)
    const bool gone = want >= std::min(host_gone_n_, link_->host_statue_n());
    if (gone && !results_up_) return 0;
    // [3.7 N-DONUS] the frame's pad is read BEFORE the game polls its sets: near the live edge (a returner's / newcomer's buffer
    // of 1-2 sets) the wanted set is often in, but still in the link, and the pad read 0 (660 frames of one match in the gate);
    // a spectator's 24-set buffer hid it
    if (wait_pad_) (void)pad_ready(want);
    auto it = pad_.find(want);
    if (it == pad_.end()) {
      if ((!pulled_any_ || last_pulled_ < want) && !stream_over()) ++pad_misses_;   // not in yet (absent aid 0: 0, no miss)
      return 0;
    }
    const uint16_t v = gone ? uint16_t(it->second & kPadAnyA ? v22::kKeyA : 0) : uint16_t(it->second & 0x0FFFu);
    if (v) ++pad_fed_;
    return v;
  }
  uint64_t looked() const { return look_.size(); }   // sets taken from the link for the pad, not handed out yet
  uint64_t pad_fed() const { return pad_fed_; }
  uint64_t pad_misses() const { return pad_misses_; }

  void start(const wmnet::Config& c) override { inner_->start(c); }
  void stop() override { inner_->stop(); }
  uint64_t now_us() const override { return inner_->now_us(); }
  bool parent_state(const wmnet::ParentState& ps) override { return inner_->parent_state(ps); }
  bool publish_beacon(const wmnet::Beacon& b) override { return inner_->publish_beacon(b); }
  void withdraw_beacon() override { inner_->withdraw_beacon(); }
  bool assoc_respond(const wmnet::AssocResp& r) override {
    auto it = want_aid_.find(r.req_id);
    if (it != want_aid_.end()) {
      if (r.result == wmnet::assoc_result::OK && r.aid != it->second.aid && bad_.empty())
        bad_ = "the host gave a virtual child aid " + std::to_string(r.aid) + ", the recording has aid " +
               std::to_string(it->second.aid);
      if (r.result == wmnet::assoc_result::OK && it->second.match && r.aid < 8) {
        kid_bss_[r.aid] = r.bss_epoch;
        kid_ae_[r.aid] = r.assoc_epoch;
        kid_slot_[r.aid] = r.child_slot;
      }
      if (r.result != wmnet::assoc_result::OK) --assocs_[it->second.bss];   // a refused try is asked again
      want_aid_.erase(it);
    }
    return inner_->assoc_respond(r);
  }
  bool send_round(const wmnet::WmRound& r) override { return inner_->send_round(r); }
  bool disassoc(const wmnet::Disassoc& d) override { return inner_->disassoc(d); }
  void frame() override { inner_->frame(); }

  bool ds_open(const wmnet::DsOpen& o) override {
    if (o.aid != 0) return true;
    if (seed_hold_ && opens_ == 0) held_ = true;   // [DURUM-YOLLAR] the open waits for the state (or the release)
    if (opens_ > 0) {
      ++opens_;
      if (bad_.empty()) bad_ = "the game opened DataSharing a second time (epoch " + std::to_string(o.ds_epoch) + ")";
      return true;
    }
    if (o.data_len != rec_.data_len || o.port != rec_.port)
      bad_ = "the game's DataSharing (port " + std::to_string(o.port) + ", " + std::to_string(o.data_len) +
             " B) is not the recorded one (port " + std::to_string(rec_.port) + ", " + std::to_string(rec_.data_len) + " B)";
    ++opens_;
    local_epoch_ = o.ds_epoch;
    wmnet::DsOpen a = o;
    a.aid = 0;
    a.aid_bitmap = uint16_t(o.aid_bitmap | 1u);
    a.l = rec_.l;
    a.k = 0;
    a.j = rec_.l;
    a.flags = uint8_t(o.flags & wmnet::ds_open_flags::KNOWN);
    wmnet::Event ev;
    ev.kind = wmnet::EventKind::DsOpen;
    ev.t_us = now_us();
    ev.rec = a;
    if (held_) {
      held_ev_ = std::move(ev);
      std::fprintf(stderr, "[spect] DataSharing open held: the rebuild waits for the room's state\n");
    } else {
      ev_.push_back(std::move(ev));
    }
    std::fprintf(stderr, "[spect] DataSharing open: local epoch %u plays the room's session %u (port %u, %u B, L %u, "
                         "bitmap 0x%04X here / 0x%04X recorded)\n",
                 o.ds_epoch, rec_.ds_epoch, o.port, o.data_len, rec_.l, a.aid_bitmap, rec_.aid_bitmap);
    return true;
  }
  bool ds_close(const wmnet::DsClose& d) override {
    if (d.aid == 0 && opens_ > 0 && d.ds_epoch == local_epoch_) closed_ = true;
    return true;
  }
  // this seat's own record of input `index`: the real host's is in set L + index (its aid 0), checked there
  bool ds_push_input(uint32_t, uint64_t index, std::vector<uint8_t> data) override {
    ++consumed_;
    next_index_ = index + 1u;   // [TEKRAR-KOK] the input the next consuming frame builds is next_index_ + 1
    while (!pad_.empty() && pad_.begin()->first < next_index_ + 1u + rec_.l) pad_.erase(pad_.begin());
    // [REJOIN-1] route A: a record of the returning child's view (not the host's) is not checked; [REJOIN-L2] nor one
    // whose stream record was the relay's (spect_own_check.h)
    chk_.own(index, std::move(data), view_patched_);
    return true;
  }
  bool ds_take_set(wmnet::DsSet* out) override {
    if (opens_ == 0 || !bad().empty() || held_) return false;
    if (delivered_ >= consumed_ + kAhead) return false;
    if (!have_ahead_) {
      if (attached_) drop_old();   // [DURUM-YOLLAR] the sets the loaded state has consumed already
      if (!pull(&ahead_)) return false;   // not yet: the stream is live
      have_ahead_ = true;
    }
    // [TEKRAR-KOK] the frame that consumes this set needs the host's pad of set n + 1 + L (host_pad)
    if (wait_pad_ && !pad_ready(uint64_t(ahead_.n) + 1u + rec_.l)) return false;
    unsigned slots = 0;
    for (uint16_t b = ahead_.recv_bitmap; b; b = uint16_t(b & (b - 1u))) ++slots;
    if (ahead_.ds_epoch != rec_.ds_epoch || !wmnet::ds_slots_ok(ahead_.recv_bitmap, ahead_.data_len) ||
        ahead_.data.size() != size_t(slots) * ahead_.data_len) {
      bad_ = "a received set is not valid (epoch " + std::to_string(ahead_.ds_epoch) + " n " + std::to_string(ahead_.n) + ")";
      have_ahead_ = false;
      return false;
    }
    // the session's events up to this set (LEFT disassociates a virtual child before its set is played)
    for (const spect::Event& e : link_->take_events(ahead_.n)) on_event(e);
    // ruling 161, after HOST_STATUE: the Results screen waits for this seat's own OK, which the departed host can no longer
    // send. In the set where a live child presses A (its A edge in its record's keys) this seat presses too: A goes into
    // aid 0's keys of that one set (the statue's keys are 0), so the host seat's game takes the OK in the same step as the
    // child's and enters the start barrier with the room (SEY-8 report: the only press the host seat's Results registers).
    // LF-8-1: WLWork's copy of aid 0's record would then carry the A until the next set; frame_end puts the statue's key
    // byte back right after the frame that took the set (the press is registered by then), so `recs` stays the room's.
    // [3.7 N-CILA] N-HOSTDONUS KI-3: "waits" is the game's state right before THIS set, on every station: a set with a child's A edge
    // on the Results screen is handed out only once the game has consumed all sets before it. Sets go out up to kAhead early, so the
    // answer was up to four sets old, and how old depended on the station's buffer: an A in the first sets of the wait was taken by
    // one station and missed by another
    const bool child_edge = host_gone_n_ != UINT32_MAX && child_a_edge(ahead_);
    if (child_edge && results_up_ && results_at_ < delivered_) return false;
    const bool edge = child_edge && results_waiting_;
    // (every edge while it waits, as every press of the player counts in its own game: one that comes during the score count is taken by
    // nobody, and the next one may come a few sets later)
    if (edge && !fix_.pending && press_mode_record_ &&
        (ahead_.recv_bitmap & 1u) && ahead_.data_len >= 10) {
      fix_.orig = ahead_.data[8];
      ahead_.data[8] = uint8_t(ahead_.data[8] | v22::kKeyA);
      fix_.pending = true;
      fix_.twin = false;
      fix_.n = ahead_.n;
      fix_.rec.assign(ahead_.data.begin(), ahead_.data.begin() + std::min<size_t>(ahead_.data_len, kWlRecordStride));
      ++host_presses_;
      std::fprintf(stderr, "[spect] host gone: this seat's OK on Results with a child's A, set %u\n", ahead_.n);
    }
    note_keys(ahead_);
    if (force_n_ >= 0 && int64_t(ahead_.n) >= force_n_ && int64_t(ahead_.n) < force_n_ + 600 && slots >= 2 &&
        ahead_.data_len >= 10) {   // tests (BLT2_SPECT_FORCE_DIVERGE=N): aid 1 (the 2nd slot) walks right and bombs for 600 sets
      uint8_t* k = ahead_.data.data() + ahead_.data_len + 8;
      k[0] = uint8_t(0x10 | ((ahead_.n % 40) < 4 ? v22::kKeyA : 0));
      k[1] = 0;
      if (int64_t(ahead_.n) == force_n_) std::fprintf(stderr, "[spect] test: sets from %u altered (BLT2_SPECT_FORCE_DIVERGE)\n", ahead_.n);
    }
    // the real host's record of input n - L against this seat's own (ruling 133: the rebuild is the host's game)
    if ((ahead_.recv_bitmap & 1u) && ahead_.n >= rec_.l && ahead_.n < host_gone_n_) {
      const uint64_t i = ahead_.n - rec_.l;
      chk_.host(i, std::vector<uint8_t>(ahead_.data.begin(), ahead_.data.begin() + ahead_.data_len));
    }
    // after HOST_STATUE aid 0's records are the statue's: this seat's RNG word is checked against a live child's record of
    // the same input index instead (a member's input i sits in set J + i, J = K + L from its JOIN)
    // Around a start barrier the members' RNG words differ by design (each record carries the station's own value and the
    // barrier reseeds to their average): no check while any record shows bit 2 and for 300 sets (5 s) after.
    if (host_gone_n_ != UINT32_MAX && ahead_.data_len >= 16) {
      size_t o2 = 0;
      for (uint8_t a = 0; a < 8; ++a) {
        if (!(ahead_.recv_bitmap & (1u << a))) continue;
        if (ahead_.data[o2 + 10] & 0x04) barrier_n_ = ahead_.n;
        o2 += ahead_.data_len;
      }
    }
    if (host_gone_n_ != UINT32_MAX && ahead_.n >= host_gone_n_ && ahead_.data_len >= 16 &&
        (barrier_n_ == UINT32_MAX || ahead_.n > barrier_n_ + 300)) {
      size_t off = 0;
      for (uint8_t a = 0; a < 8; ++a) {
        if (!(ahead_.recv_bitmap & (1u << a))) continue;
        if (a > 0 && join_j_.count(a) && !k1_aids_.count(a) && ahead_.n >= join_j_[a]) {
          // [BOT-2] the same frame: a member's record in set n was made after the set n - L was consumed, as was this
          // seat's own input n - L (the host seat's K is 0); a late-joined child's input index is n - J (J = K + L), so
          // comparing input indexes was K frames off: a false "diverged" after the host left a room whose RNG moves every
          // frame (computer players)
          auto it = chk_.own_records().find(ahead_.n - rec_.l);
          if (it != chk_.own_records().end() && it->second.size() >= 16) {
            ++checks_;
            if (bad_.empty() && std::memcmp(it->second.data() + 12, ahead_.data.data() + off + 12, 4) != 0)
            {
              char v[64];
              std::snprintf(v, sizeof v, " (%02x%02x%02x%02x here, %02x%02x%02x%02x)", it->second[12], it->second[13],
                            it->second[14], it->second[15], ahead_.data[off + 12], ahead_.data[off + 13], ahead_.data[off + 14],
                            ahead_.data[off + 15]);
              bad_ = "this seat's RNG at input " + std::to_string(it->first) + " is not the room's (aid " + std::to_string(a) +
                     ", set " + std::to_string(ahead_.n) + ")" + v;
            }
          }
          break;
        }
        off += ahead_.data_len;
      }
    }
    chk_.trim(consumed_);
    out->ds_epoch = local_epoch_;
    out->n = ahead_.n;
    out->recv_bitmap = ahead_.recv_bitmap;
    out->data_len = ahead_.data_len;
    out->data = std::move(ahead_.data);
    last_n_ = ahead_.n;
    if (next_index_ == UINT64_MAX) next_index_ = ahead_.n;   // [TEKRAR-KOK] K = 0: the first push is input n
    have_ahead_ = false;
    ++delivered_;
    return true;
  }
  bool poll_event(wmnet::Event* out) override {
    if (!ev_.empty()) {
      *out = std::move(ev_.front());
      ev_.pop_front();
      return true;
    }
    for (;;) {
      if (!inner_->poll_event(out)) return false;
      if (out->kind == wmnet::EventKind::AssocReq) {
        auto* a = std::get_if<wmnet::AssocReq>(&out->rec);
        if (!a) return true;
        const bool match = a->ssid[12] == 2;   // party.cpp on_frame: a virtual child's match association
        if (!match) lobby_bss_[a->bss_epoch] = true;
        const std::vector<uint8_t>& aids = match ? match_aids_ : lobby_aids_;
        const int k = assocs_[a->bss_epoch]++;
        if (k >= int(aids.size())) {   // a lobby-only child (it left before the match): it does not come back
          ++swallowed_;
          continue;
        }
        const uint8_t aid = aids[size_t(k)];
        const spect::AssocTable& t = match ? match_ : (have_lobby_ ? lobby_ : match_);
        if (have_match_ || have_lobby_) {
          std::memcpy(a->mac.data(), t.mac[aid].data(), 6);
          // [B5-2] a stored server replay of FORMAT 1 has VIRTUAL MACs that differ by table (02 00 B5 00 <table> <aid>): the game's host
          // sees the same child under another MAC in the match than in the lobby and refuses it (reason 3, B5-1 KI-1). A real room keeps
          // one MAC per device, so the match association reuses the MAC the same aid had in the lobby table (right only while the aids
          // stay: KI-B2-1). [B5-FMT2] Format 2 stores one stable virtual MAC per device in both tables: the recorded MAC is used as it is,
          // so a match whose aids changed after the lobby rebuilds too.
          if (link_->file_mode() && link_->file_format() == 1 && match && have_lobby_ && (lobby_.aid_mask & (1u << aid)))
            std::memcpy(a->mac.data(), lobby_.mac[aid].data(), 6);
          ++macs_;
        }
        // [B5-2] a stored server replay has its SSIDs zeroed (B5_PROTOCOL.md B.2): then the virtual child keeps its own (a zero SSID
        // makes the game's host refuse the association: reason 3, B5-1 KI-1, proven by the file2 gate)
        bool ssid_any = false;
        if (match && have_match_) {
          for (uint8_t b : match_.info[aid]) ssid_any = ssid_any || b;
          if (ssid_any) std::memcpy(a->ssid.data(), match_.info[aid].data(), wmnet::SSID_LEN);
          else ++zero_ssids_;
        }
        want_aid_[a->req_id] = Want{aid, match, a->bss_epoch};
        return true;
      }
      if (out->kind == wmnet::EventKind::Reply && have_lobby_) {   // the MB request pieces: the recorded child's name / colour
        auto* rp = std::get_if<wmnet::WmReply>(&out->rec);
        if (rp && rp->aid < 8 && (lobby_.aid_mask & (1u << rp->aid)) && lobby_bss_ok(rp->bss_epoch)) {
          bool any = false;
          for (uint8_t b : lobby_.info[rp->aid]) any = any || b;
          for (auto& p : rp->pkts) {
            if (!any || p.data.size() < 10 || p.data[2] != 7 || p.data[3] > 4) continue;
            std::memcpy(p.data.data() + 4, lobby_.info[rp->aid].data() + 6 * p.data[3], 6);
            ++names_;
          }
        }
      }
      return true;
    }
  }
  size_t pending_events() const override { return ev_.size() + inner_->pending_events(); }
  std::string stats_json() const override {
    char b[200];
    std::snprintf(b, sizeof b, "{\"spect_peer\":true,\"opens\":%d,\"delivered\":%llu,\"consumed\":%llu,\"inner\":", opens_,
                  (unsigned long long)delivered_, (unsigned long long)consumed_);
    return std::string(b) + inner_->stats_json() + "}";
  }

 private:
  struct Want {
    uint8_t aid = 0;
    bool match = false;
    uint32_t bss = 0;
  };
  // [TEKRAR-KOK] the next set of the stream (the pad's lookahead first) and aid 0's keys of every set taken from the link
  bool pull(ReplaySet* s) {
    if (!look_.empty()) {
      *s = std::move(look_.front());
      look_.pop_front();
      return true;
    }
    if (!link_->next_set(s)) return false;
    note_pad(*s);
    return true;
  }
  void note_pad(const ReplaySet& s) {
    pulled_any_ = true;
    last_pulled_ = s.n;
    if ((s.recv_bitmap & 1u) && s.data_len >= 10 && s.data.size() >= 10) {
      uint16_t v = uint16_t((s.data[8] | (s.data[9] << 8)) & 0x0FFFu);
      size_t off = 0;
      for (uint8_t aid = 0; aid < 8; ++aid) {
        if (!(s.recv_bitmap & (1u << aid))) continue;
        if (off + 10 <= s.data.size() && (s.data[off + 8] & v22::kKeyA)) v = uint16_t(v | kPadAnyA);   // [3.7 N-CILA]
        off += s.data_len;
      }
      pad_[s.n] = v;
    }
  }
  // set `want` is in (its aid-0 keys known, or aid 0 absent there), or no set will come any more
  bool pad_ready(uint64_t want) {
    while (!pulled_any_ || last_pulled_ < want) {
      ReplaySet s;
      if (!link_->next_set(&s)) break;
      note_pad(s);
      look_.push_back(std::move(s));
    }
    return (pulled_any_ && last_pulled_ >= want) || stream_over();
  }
  bool stream_over() const {   // no set of this session will come any more
    uint32_t fin = 0;
    std::string why;
    return (link_->closed_received(&fin) && link_->buffered() == 0) || link_->room_end() || link_->failed(&why);
  }
  // [DURUM-YOLLAR] after a state load: the stream's sets before the state's next set go, their events played in order
  void drop_old() {
    for (;;) {
      if (look_.empty()) {
        ReplaySet s;
        if (!link_->next_set(&s)) return;
        note_pad(s);
        look_.push_back(std::move(s));
      }
      if (look_.front().n >= skip_below_) return;
      for (const spect::Event& e : link_->take_events(look_.front().n)) on_event(e);
      look_.pop_front();
      ++skipped_;
    }
  }
  // replies of the lobby BSS only: the match BSS's are the port-14 acks
  bool lobby_bss_ok(uint32_t bss) const { return lobby_bss_.count(bss) != 0; }
  bool child_a_edge(const ReplaySet& s) const {
    size_t off = 0;
    for (uint8_t aid = 0; aid < 8; ++aid) {
      if (!(s.recv_bitmap & (1u << aid))) continue;
      if (aid > 0 && s.data_len >= 10 && (s.data[off + 8] & v22::kKeyA) && !(prev_keys_[aid] & v22::kKeyA)) return true;
      off += s.data_len;
    }
    return false;
  }
  void note_keys(const ReplaySet& s) {
    size_t off = 0;
    for (uint8_t aid = 0; aid < 8; ++aid) {
      if (!(s.recv_bitmap & (1u << aid))) {
        prev_keys_[aid] = 0;
        continue;
      }
      if (s.data_len >= 10) prev_keys_[aid] = uint16_t(s.data[off + 8] | (s.data[off + 9] << 8));
      off += s.data_len;
    }
  }
  void on_event(const spect::Event& e) {
    switch (e.kind) {
      case spect::ev::LEFT: {
        ++lefts_;
        if (e.aid < 8 && kid_bss_.count(e.aid)) {
          wmnet::Disassoc d;
          d.bss_epoch = kid_bss_[e.aid];
          d.assoc_epoch = kid_ae_[e.aid];
          d.aid = e.aid;
          d.origin = wmnet::disassoc_origin::CHILD;
          d.reason = 3;
          d.child_slot = kid_slot_[e.aid];
          wmnet::Event ev;
          ev.kind = wmnet::EventKind::Disassoc;
          ev.t_us = now_us();
          ev.rec = d;
          ev_.push_back(std::move(ev));
          std::fprintf(stderr, "[spect] LEFT: virtual child aid %u leaves at set %u\n", e.aid, e.n);
        }
        break;
      }
      case spect::ev::K1:
        ++k1s_;
        k1_aids_[e.aid] = true;
        break;
      case spect::ev::JOIN:
        if (e.aid < 8) join_j_[e.aid] = uint64_t(e.arg) + rec_.l;
        break;
      case spect::ev::HOST_STATUE:
        if (host_gone_n_ == UINT32_MAX) host_gone_n_ = e.n;
        std::fprintf(stderr, "[spect] HOST_STATUE at set %u: the host seat follows the statue (ruling 161)\n", e.n);
        break;
      case spect::ev::PARENT_LOST:
        parent_lost_ = true;
        break;
      default:
        break;
    }
  }

  std::shared_ptr<wmnet::LocalPeer> inner_;
  spect::Link* link_;
  spect::Open rec_;
  spect::AssocTable match_, lobby_;
  bool have_match_ = false, have_lobby_ = false;
  std::vector<uint8_t> match_aids_, lobby_aids_;
  std::map<uint32_t, int> assocs_;     // local bss epoch -> associations presented
  std::map<uint32_t, bool> lobby_bss_;   // local bss epochs of the MB lobby (non-match associations)
  std::map<uint16_t, Want> want_aid_;
  std::map<uint8_t, uint32_t> kid_bss_, kid_ae_;
  std::map<uint8_t, uint8_t> kid_slot_;
  std::map<uint8_t, uint64_t> join_j_;   // J of each member that joined late (JOIN arg = K)
  std::map<uint8_t, bool> k1_aids_;
  std::deque<wmnet::Event> ev_;
  bool seed_hold_ = false, held_ = false, attached_ = false;   // [DURUM-YOLLAR]
  wmnet::Event held_ev_;
  uint32_t skip_below_ = 0;
  uint64_t skipped_ = 0;
  OwnRecordCheck chk_;   // [REJOIN-L2] this seat's own records against the host's (spect_own_check.h)
  int opens_ = 0;
  uint32_t local_epoch_ = 0, last_n_ = 0;
  ReplaySet ahead_;
  bool have_ahead_ = false, closed_ = false, parent_lost_ = false;
  bool results_waiting_ = false, results_up_ = false;
  uint64_t results_at_ = 0;   // [3.7 N-CILA] sets consumed when the two were read
  int64_t force_n_ = -1;
  std::string bad_;
  uint64_t delivered_ = 0, consumed_ = 0, checks_ = 0, macs_ = 0, names_ = 0, swallowed_ = 0, zero_ssids_ = 0, lefts_ = 0, k1s_ = 0;
  uint32_t host_gone_n_ = UINT32_MAX;
  uint32_t barrier_n_ = UINT32_MAX;   // the newest set with a record in a start barrier (bit 2)
  uint64_t host_presses_ = 0;
  std::array<uint16_t, 8> prev_keys_{};
  bool press_mode_record_ = true;
  bool view_patched_ = false;   // [REJOIN-1] route A: the own-aid byte presents the returning child now
  PressFix fix_;
  // [TEKRAR-KOK] the host's pad (host_pad): the lookahead, aid 0's keys by set n, the next own input index
  std::deque<ReplaySet> look_;
  std::map<uint64_t, uint16_t> pad_;
  static constexpr uint16_t kPadAnyA = 0x8000;   // [3.7 N-CILA] some player's record of the set has A (above the 12 key bits)
  bool wait_pad_ = false, pulled_any_ = false;
  uint64_t last_pulled_ = 0, next_index_ = UINT64_MAX, pad_fed_ = 0, pad_misses_ = 0;
};

struct St {
  bool on = false;
  std::shared_ptr<SpectatorLink> link_hold;
  spect::Link* link = nullptr;
  bool file_mode = false;   // [B5-2] the link plays a stored replay file
  spect::Open open;
  std::vector<spect::AssocTable> tabs;
  std::vector<uint8_t> setup;
  std::shared_ptr<RebuildPeer> peer;
  replay_rt::Env env;
  int players = 0;
  uint16_t keys = 0;
  uint64_t full_since = 0, press_until = 0, next_press = 0;
  int presses = 0, last_phase = -1;
  uint64_t setup_writes = 0;
  uint32_t setup_ptr = 0, f_recruit = 0, f_full = 0, f_open = 0, f_setup = 0, f_p7 = 0, f_first = 0;
  std::string applied;
  // pacing
  bool catching = false, starving = true, plan_seeking = false;
  clk::time_point silent_from{};   // [3.7 X-GIRIS2] waiting since, with the link unanswered; {} = not
  uint64_t lag = 0, lag_max = 0, catchups = 0, wait_presents = 0;
  clk::time_point dry_from{};   // [3.7 Q-ARKAPLAN H-509] no playable set since; {} = there is one
  uint64_t seat_dry = 0;        // ... frames run without one in the player's own seat
  uint64_t pad_wait_on = 0, pad_wait_off = 0;   // [3.7 N-DONUS] a playing returner / newcomer: pad waits switched on / off
  uint64_t idle_mark = 0;
  uint32_t idle_frames = 0;
  // the speed of this machine (unpaced frames per second), for the ETA
  double f_est = 0;
  uint64_t f_frames = 0;
  double f_secs = 0;
  uint32_t pres_frames = 0;   // frames run in the current present
  bool last_seek = false;
  double last_ms = 0;
  clk::time_point t0, t_open, t_first, t_edge;
  bool edge = false;
  // end
  bool ended = false, end_taken = false;
  std::string end_why;
  // ruling 161: the Results press after the host left
  // ruling 161 after HOST_STATUE: "record" puts this seat's OK (A) into aid 0's keys of the one set it is played with (the
  // only way the host seat's Results registers it: SEY-8 report, the hostleave runs); "ram" / "keys" were tried and do not
  // pass the barrier; "off" leaves the seat on Results (the view then ends at the stall as diverged)
  std::string press_mode = "record";
  bool press_restore = true;   // LF-8-1 (tests: BLT2_SPECT_HOSTGONE_RESTORE=off leaves the A in WLWork's copy)
  uint64_t restores = 0, restore_missed = 0;
  uint64_t fix_since = 0;
  int64_t force_after = -1;
  uint32_t last_scene = 0;
  // [REJOIN-1] a returning station (SessionConfig::rejoin_aid >= 0; docs/v35/REJOIN-1.md): its seat, the state (0 catching
  // up, 1 READY sent, 2 live, 3 refused), the set offset of its keys (the keys of the frame that consumes set n go into
  // set n + rj_d), the set it asked for and the set the relay agreed (S), the newest targets sent, counters
  int rj_aid = -1;
  int rj_state = 0;
  uint16_t rj_local = 0;
  uint16_t rj_touch = spect::kRejoinTouchNone;   // [3.7 M-DONUS RJ-TOUCH] x | y << 8, or none
  uint32_t rj_d = 0, rj_asked = 0, rj_from = 0, rj_last_t = 0, rj_edge_lag = 0, rj_rtt_us = 0, rj_last_hn = 0, rj_d_max = 0;
  uint64_t rj_d_sum = 0, rj_d_n = 0;
  std::deque<std::pair<uint32_t, uint16_t>> rj_ring;
  std::deque<uint16_t> rj_ring_touch;   // [3.7 M-DONUS RJ-TOUCH] the touch of each rj_ring entry (same order)
  uint64_t rj_sent = 0, rj_pressed = 0, rj_frames_live = 0, rj_filled = 0;   // [3.6 A-YERINE-GEC] rj_filled: sets filled between targets
  uint64_t rj_touched = 0, rj_touch_sent = 0;   // [3.7 M-DONUS RJ-TOUCH] live sets with a touch, touch runs sent
  clk::time_point t_rj_live;
  // route A (REJOIN-VIEW, battle only): the own-aid byte = the child's seat in battle from S on, 0 elsewhere
  uint64_t view_writes = 0, view_frames = 0;
  uint32_t view_first_n = 0;
  // [BOT-1] a newcomer for a computer player's seat (prepare's rejoin_aid == kTakeAid; docs/v35/BOT-1.md): it rebuilds and
  // watches like a returning station, asks for a seat with TAKE_READY (its own game's computer seats) and drives the seat
  // the relay gives from S on; the seat becomes a human one at the next round start in every station's game (session
  // botseat rule). tk_state: 0 watching (no seat yet), 1 seat given (waiting for the round start), 2 playing the seat
  bool take = false;
  int tk_state = 0;
  uint8_t tk_mask = 0;
  uint8_t tk_free = 0;   // [GEC-1] the empty seats it asked for (TAKE_READY free_mask)
  uint32_t tk_set = 0;   // the set its seat became a human one (its own game: member byte)
  // [B5-FMT2] a stored replay's player (the device player's controls: pause, 1x/2x/4x, "Sonraki tur"): the controls the app
  // wrote on the link, the round starts seen (the scene entering the battle, as the device recorder's round_start mark), the
  // unpaced run to the next round start, counters for the gates
  ReplayControls ctl;
  bool ctl_seen = false;
  uint32_t next_seen = 0;
  bool rseek = false;
  // [G-ONE-CIKAN-2] an «Öne çıkan anlar» row: the unpaced run forward to set tseek_n (the app restarts the view at a round point
  // for a target behind; jump_seen starts at 0 so that the jump a restarted view was opened for runs at once)
  uint32_t jump_seen = 0;
  bool tseek = false;
  uint32_t tseek_n = 0, tlanded = 0;
  uint64_t tjumps = 0, tjumps_done = 0;
  int round = 0;
  uint32_t rscene = 0xFFFFFFFFu;
  uint64_t jumps = 0, jumps_done = 0, paused_presents = 0, fast_presents = 0;
  uint32_t seek_from_n = 0;
  std::vector<uint32_t> round_n;   // the last set handed out at each round start (the gate's key)
  // [DURUM-YOLLAR] the rebuild newcomer (docs/v36/DURUM-YOLLAR.md): the seed agent of a returning player / a newcomer for a
  // seat (its link is this rebuild's), the hold's state (0 none, 1 holding the open, 2 the host's J loaded, 3 released: from
  // set 0), the loaded J's key, why the hold ended, READY said, counters
  seedlink::Agent* seed = nullptr;
  int seed_state = 0;
  uint32_t seed_e = 0, seed_n = 0;
  uint64_t seed_fail0 = 0;
  std::string seed_why;
  bool seed_ready_said = false;
  clk::time_point t_hold, t_attach;
  uint32_t seed_first_n = 0;   // the first set this rebuild handed out after the load
  // [G-SUNUCU-NOKTA] a stored replay that starts at a round point of its .b5p (SpectatorConfig::point_chain): the chain, its
  // key and round; the hold above (seed_state) is reused without a seed agent; failed = it plays from set 0
  std::shared_ptr<const std::vector<std::vector<uint8_t>>> jump_chain;
  uint32_t jump_e = 0, jump_n = 0;
  int jump_round = 0;
  bool jump_failed = false;
  // [3.7 T-CILA6] SpectatorConfig::watch_round_only (a plain watcher only): no replay of the joined match from set 0; the view ends
  // "seed_next" (end_pending: said at the next plan(), the rebuild has not run a frame yet)
  bool round_only = false;
  std::string end_pending;
};
St g;

uint8_t rd8(uint32_t a) {
  const melonDS::NDS* n = g.env.nds;
  return n ? n->MainRAM[a & n->MainRAMMask] : uint8_t(0);
}
uint32_t rd32(uint32_t a) {
  const melonDS::NDS* n = g.env.nds;
  if (!n) return 0;
  uint32_t v;
  std::memcpy(&v, n->MainRAM + (a & n->MainRAMMask & ~3u), 4);
  return v;
}
double secs(const clk::time_point& t) {
  return t == clk::time_point{} ? -1.0 : std::chrono::duration<double>(t - g.t0).count();
}
uint64_t lag_now() {
  if (!g.peer || !g.link) return 0;
  return g.link->buffered() + g.peer->queued() + (g.peer->has_ahead() ? 1u : 0u) + g.peer->looked();   // [TEKRAR-KOK] + the pad's lookahead
}
// [3.7 N-DONUS] the pacing's lag of a returning station / a newcomer: the sets it can play now. While it waits for the host's
// pad (its own view is the host seat's: the Results, the menus) the last L + 1 sets of its buffer are the pad's lookahead,
// not playable yet; its member-like buffer (kRjTarget / kRjCatchUp) counts the playable ones. A spectator's pacing is
// unchanged (its 0.4 s buffer holds the lookahead).
uint64_t lag_pace() {
  const uint64_t lag = lag_now();
  if (!g.peer || !(g.rj_aid >= 0 || g.take)) return lag;
  const uint64_t h = g.peer->pad_horizon();
  return lag > h ? lag - h : 0;
}
void report_file();
void end_with(const std::string& why) {
  if (g.ended) return;
  g.ended = true;
  g.end_why = why;
  g.catching = false;
  g.rseek = false;
  g.tseek = false;
  report_file();
  std::fprintf(stderr, "[spect] the view ends: %s (%llu sets played)\n", why.c_str(),
               (unsigned long long)(g.peer ? g.peer->consumed() : 0));
  if (g.peer)   // [TEKRAR-KOK]
    std::fprintf(stderr, "[spect] host pad: %llu frames with keys, %llu frames whose set was not in (%s; waits on/off %llu/%llu)\n",
                 (unsigned long long)g.peer->pad_fed(), (unsigned long long)g.peer->pad_misses(),
                 g.peer->wait_pad() ? "waited" : "no wait", (unsigned long long)g.pad_wait_on, (unsigned long long)g.pad_wait_off);
}
// [B5-FMT2] what the app shows on the device player's bar (file mode only; a live link ignores it)
void report_file() {
  if (!g.file_mode || !g.link) return;
  ReplayProgress p;
  p.started = g.peer && g.peer->opened();
  p.round = g.round;
  const uint64_t c = g.peer ? g.peer->consumed() : 0;
  p.sets = c;
  p.t_ms = uint32_t(double(c) * 1000.0 / kSetsPerS);
  p.seeking = g.rseek || g.tseek;
  p.ended = g.ended;
  if (g.peer && g.peer->opened() && c > 0) {   // [G-ONE-CIKAN-2] the highlight list's key (a stored file has one DataSharing session)
    p.key_valid = true;
    p.key_e = g.open.ds_epoch;
    p.key_n = g.peer->last_handed_n();
  }
  p.can_next_round = !g.ended && g.rscene != kSceneTheResult;
  p.points_failed = g.jump_failed;   // [G-SUNUCU-NOKTA]
  g.link->report_replay(p);
}

double eta_s() {
  if (!g.link) return -1;
  const double f = g.f_est > 0 ? g.f_est : 300.0;   // before the first measurement: a conservative default
  if (f <= kSetsPerS + 1) return -1;
  const uint64_t frames_now = g.env.nds ? g.env.nds->NumFrames : 0;
  const double pre = g.peer && g.peer->opened() ? 0.0 : double(kFramesBeforeFirstSet > frames_now ? kFramesBeforeFirstSet - frames_now : 0);
  const uint32_t live = g.link->live_n();
  const uint64_t played = g.peer ? g.peer->consumed() : 0;
  const double backlog = live > played ? double(live - played) : 0.0;
  return (pre + backlog) / (f - kSetsPerS);
}

}  // namespace

bool prepare(std::shared_ptr<SpectatorLink> link, int rejoin_aid, int* party_players, bool* interp, std::string* host_name,
             std::string* err) {
  g = St{};
  g.rj_aid = (rejoin_aid >= 0 && rejoin_aid <= 7) ? rejoin_aid : -1;
  g.take = rejoin_aid == kTakeAid;   // [BOT-1]
  auto* l = dynamic_cast<spect::Link*>(link.get());
  if (!l) {   // [DURUM-YOLLAR] a returning player's / a newcomer's seed agent: its lane is the rebuild's link
    g.seed = dynamic_cast<seedlink::Agent*>(link.get());
    if (g.seed) l = g.seed->lane();
  }
  if (!l) {
    *err = "spectator: not a spectator link";
    return false;
  }
  if (!l->current(&g.open, &g.tabs, &g.setup) || g.setup.size() != kSetupBytes) {
    *err = "spectator: the match's DataSharing open, association tables and setup block are not all received yet";
    return false;
  }
  g.link_hold = std::move(link);
  g.link = l;
  g.file_mode = l->file_mode();   // [B5-2]
  g.round_only = l->config().watch_round_only && g.rj_aid < 0 && !g.take && !g.file_mode;   // [3.7 T-CILA6]
  if (g.file_mode && l->config().point_chain && !l->config().point_chain->empty()) {   // [G-SUNUCU-NOKTA]
    g.jump_chain = l->config().point_chain;
    g.jump_e = l->config().point_epoch;
    g.jump_n = l->config().point_n;
    g.jump_round = std::max(1, l->config().point_round);
  }
  // the virtual children: one per lobby child and per match child (whichever table has more)
  int lobby = 0, match = 0;
  for (const auto& t : g.tabs) {
    const int k = int(popcount8(t.aid_mask & 0xFEu));
    if (t.kind == 1) lobby = k;
    if (t.kind == 2) match = k;
  }
  const int members = int(popcount8(g.setup[0x120]));
  g.players = 1 + std::max(std::max(lobby, match), members - 1);
  if (g.players < 2 || g.players > 8) {
    *err = "spectator: the room has " + std::to_string(g.players) + " stations (2..8 can be rebuilt)";
    return false;
  }
  *party_players = g.players;
  *interp = g.open.host_engine == spect::host_engine::INTERP;
  std::string nm;
  for (size_t i = 0; i < 10; ++i) {
    const uint16_t ch = uint16_t(g.setup[2 + 2 * i] | (g.setup[3 + 2 * i] << 8));
    if (!ch) break;
    nm += (ch >= 0x20 && ch < 0x7F) ? char(ch) : '?';
  }
  *host_name = nm;
  g.on = true;
  g.t0 = clk::now();
  std::fprintf(stderr, "[spect] rebuilding session %u: %d stations (members 0x%02X, lobby children %d, match children %d), "
                       "L %u, %u B per record, host engine %u (%s here)\n",
               g.open.ds_epoch, g.players, g.setup[0x120], lobby, match, g.open.l, g.open.data_len, g.open.host_engine,
               *interp ? "interpreter" : "JIT");
  return true;
}

bool install(std::string* err) {
  if (!g.on) return true;
  std::shared_ptr<wmnet::LocalPeer> inner = wmnet::local_peer();
  if (!inner) {
    *err = "spectator: no party peer to wrap";
    return false;
  }
  g.peer = std::make_shared<RebuildPeer>(inner, g.link, g.open, g.tabs);
  if (const char* f = std::getenv("BLT2_SPECT_FORCE_DIVERGE"); f && *f) g.force_after = std::strtoll(f, nullptr, 10);   // tests
  if (const char* m = std::getenv("BLT2_SPECT_HOSTGONE_PRESS"); m && *m) g.press_mode = m;   // tests: record | off
  g.peer->set_press_record(g.press_mode == "record");
  // [DURUM-YOLLAR] a seed agent whose relay welcomed the transfer: the open waits for the room's state; else from set 0 (also
  // a spectator's next match: its transfer ended with the match before)
  if (g.seed) {
    const std::string ph = g.seed->seed_status().phase;
    const bool over = ph == "refused" || ph == "failed" || ph == "match_end" || ph == "host_gone" || ph == "link" || ph == "done" ||
                      ph == "late";
    if (g.rj_aid == 0) {
      // [3.7 N-HOSTDONUS] H-430: the room's host returns to its own seat. Only the room's host sends the round-start state, so nobody
      // sends one for it, and none was sent since it left: waiting would last until the match ends (a 3.6 relay grants it and stays
      // silent; a 3.7 relay says HOST_GONE). Its game is rebuilt from set 0, like before the state transfer
      g.seed_state = 3;
      g.seed_why = "own_host_seat";
      std::fprintf(stderr, "[spect] state transfer: none for the room host's own seat: the rebuild plays from set 0\n");
    } else if (g.seed->welcomed_seed() && !over) {
      g.peer->set_seed_hold(true);
      g.seed_fail0 = [] { durum_rt::Progress p; return durum_rt::progress(&p) ? p.load_fail : 0ull; }();
      std::fprintf(stderr, "[spect] state transfer: the rebuild holds the DataSharing open for the room host's state\n");
    } else {
      g.seed_state = 3;
      g.seed_why = "no_seed_welcome";
      // [3.7 T-CILA6] a watcher that must not replay the match it joined from set 0 (its first view: "done" / "late" = the state of
      // an earlier match of this link loaded, so this is a later match, watched from its start as before)
      if (g.round_only && ph != "done" && ph != "late") {
        g.end_pending = "seed_next";
        std::fprintf(stderr, "[spect] state transfer: none for the running match (%s): this build waits for the next match\n",
                     ph.c_str());
      } else {
        std::fprintf(stderr, "[spect] state transfer: the relay offers none: the rebuild plays from set 0\n");
      }
    }
  } else if (g.round_only) {   // [3.7 T-CILA6] no seed agent at all (its link could not start): never the replay from set 0
    g.end_pending = "seed_next";
    std::fprintf(stderr, "[spect] state transfer: no seed agent for the running match: this build waits for the next match\n");
  }
  if (g.jump_chain) {   // [G-SUNUCU-NOKTA] the open waits for the round point's state (or plays from set 0 when it fails)
    g.peer->set_seed_hold(true);
    std::fprintf(stderr, "[spect] replay: starting at round %d's point %u/%u (%zu containers): the open waits for its state\n",
                 g.jump_round, g.jump_e, g.jump_n, g.jump_chain->size());
  }
  // [TEKRAR-KOK] a spectator / a stored file waits for the pad; [3.7 N-DONUS] a returning child / a newcomer too, except while its
  // own view is up (frame_end switches it per frame); [3.7 N-HOSTDONUS] a returning host too, up to the set it left at: its game of
  // the rounds before read the pad of the time (an early A on the Results skips the score count), which only the stream has
  g.peer->set_wait_pad(true);
  if (const char* r = std::getenv("BLT2_SPECT_HOSTGONE_RESTORE"); r && std::strcmp(r, "off") == 0) g.press_restore = false;
  if (g.take)
    std::fprintf(stderr, "[spect] TAKEOVER: this newcomer watches, then asks for a computer player's seat at the live edge\n");
  if (g.rj_aid >= 0)
    std::fprintf(stderr, "[spect] REJOIN: this station returns to seat aid %d (it rebuilds the match, then drives that seat)\n",
                 g.rj_aid);
  wmnet::set_local_peer(g.peer);
  return true;
}

bool active() { return g.on; }
// [TEKRAR-KOK] the host seat's own pad (RebuildPeer::host_pad) and, after the host left, this seat's OK (ruling 161)
uint16_t keys() {
  if (!g.on) return 0;
  return uint16_t(g.keys | (g.peer && g.peer->opened() ? g.peer->host_pad() : uint16_t(0)));
}

void frame_end(const replay_rt::Env& env) {
  if (!g.on) return;
  g.env = env;
  melonDS::NDS* n = env.nds;
  if (g.ended || !n || !g.peer) return;
  ++g.pres_frames;
  const uint64_t f = n->NumFrames;
  if (g.peer->opened() && !g.f_open) {
    g.f_open = uint32_t(f);
    g.t_open = clk::now();
    g.idle_frames = 0;   // the stall rule counts from the DataSharing open
  }
  const uint32_t wl = rd32(v22::kWlWorkPtr);
  const bool wl_ok = env.rom_known && v22::ram_pointer(wl) && wl + 0x40Cu <= 0x02400000u;
  const int phase = wl_ok ? rd8(wl + kWlPhase) : -1, role = wl_ok ? rd8(wl + kWlRole) : -1, comm = wl_ok ? rd8(wl + kWlComm) : -1;
  if (phase != g.last_phase) {
    std::fprintf(stderr, "[spect] host phase %d -> %d (role %d, comm %d) at frame %llu\n", g.last_phase, phase, role, comm,
                 (unsigned long long)f);
    g.last_phase = phase;
  }
  // 1. the host's A on Recruiting once every lobby child is in the room (the human host's start press)
  if (!g.peer->opened() && wl_ok && role == 0 && phase == 3 && comm == 3) {
    if (!g.f_recruit) g.f_recruit = uint32_t(f);
    int kids = 0;
    for (uint32_t aid = 1; aid < 8; ++aid)
      if (rd8(wl + kWlLobby + kWlLobbyEntry * aid) == 1) ++kids;
    if (size_t(kids) >= g.peer->lobby_kids()) {
      if (!g.full_since) {
        g.full_since = f;
        if (!g.f_full) g.f_full = uint32_t(f);
      }
      if (f >= g.full_since + kRbKidsSettle && f >= g.next_press) {
        g.press_until = f + kRbPressFrames;
        g.next_press = f + kRbPressEvery;
        ++g.presses;
        std::fprintf(stderr, "[spect] the room is full (%d): the host's A (press %d) at frame %llu\n", kids + 1, g.presses,
                     (unsigned long long)f);
      }
    } else {
      g.full_since = 0;
    }
  }
  // 2. the battle setup (host phase 5): the recorded block over the host's own, every frame until phase 6 applies it
  if (wl_ok && role == 0 && phase == 5) {
    const uint32_t bp = rd32(wl + kWlSetupPtr);
    if (v22::ram_pointer(bp) && bp + kSetupBytes <= 0x02400000u) {
      if (bp != g.setup_ptr) g.setup_ptr = bp;
      for (size_t i = 0; i < kSetupBytes; i += 4) {
        uint32_t w;
        std::memcpy(&w, g.setup.data() + i, 4);
        n->ARM9Write32(bp + uint32_t(i), w);   // the bus write (JIT-safe), between frames
      }
      if (!g.setup_writes) g.f_setup = uint32_t(f);
      ++g.setup_writes;
    }
  }
  // 3. phase 7: what the game applied against the recorded block (log)
  if (wl_ok && role == 0 && phase == 7 && g.applied.empty() && g.seed_state != 2) {   // [DURUM-YOLLAR] a loaded state: applied
    if (!g.setup_writes) {
      end_with("diverged: the host reached the match before the setup block could be written");
      return;
    }
    g.f_p7 = uint32_t(f);
    const uint8_t* b = g.setup.data();
    int name_bad = 0;
    for (uint32_t aid = 0; aid < 8; ++aid) {
      if (!(b[0x120] & (1u << aid))) continue;
      for (uint32_t i = 0; i < 0x16; ++i)
        if (rd8(wl + 2 + 0x16 * aid + i) != b[kSetupEntry * aid + 2 + i]) {
          ++name_bad;
          break;
        }
    }
    char t[200];
    std::snprintf(t, sizeof t, "members %02X/%02X rule %04X names_differ %d rng %08X", rd8(wl), b[0x120],
                  unsigned(rd8(wl + kWlRule) | (rd8(wl + kWlRule + 1) << 8)), name_bad, rd32(kRngWord));
    g.applied = t;
    std::fprintf(stderr, "[spect] setup applied (frame %llu, %llu writes): %s\n", (unsigned long long)f,
                 (unsigned long long)g.setup_writes, t);
  }
  g.keys = f < g.press_until ? v22::kKeyA : uint16_t(0);
  // LF-8-1 (ruling 133 with ruling 161): once the frame that took the press set has run, WLWork's copy of aid 0's record
  // is the injected one; its key byte goes back to the statue's, which every station holds there (the next set's Step
  // overwrites the copy anyway). The digest of the next set is taken at that Step's entry, after this.
  // [3.7 N-HOSTDONUS] only once the game has consumed that set (it is handed out up to kAhead sets early): a host that returned
  // and left again had pressed A itself, so its record a set or two BEFORE the press set can be the same 32 bytes; the fix then
  // hit that one (a catch-up over such a match: `recs` differed on two sets) and left the press set's A in
  if (RebuildPeer::PressFix& fx = g.peer->press_fix(); fx.pending) {
    const bool taken = g.peer->set_consumed(fx.n);
    if (taken && !g.fix_since) g.fix_since = f;
    const uint32_t rp = wl + kWlRecords;
    bool here = wl_ok && !fx.rec.empty() && fx.rec.size() > 8;
    for (size_t i = 0; here && i < fx.rec.size(); ++i) here = rd8(rp + uint32_t(i)) == fx.rec[i];
    if (!taken) {
      if (here && !fx.twin) std::fprintf(stderr, "[spect] host gone: an equal record stands before set %u: not the press set's\n", fx.n);
      fx.twin = fx.twin || here;
    } else if (here) {
      if (g.press_restore) {
        n->ARM9Write8(rp + 8u, fx.orig);
        ++g.restores;
        std::fprintf(stderr, "[spect] host gone: set %u's A taken, WLWork's aid-0 record restored to the statue's\n", fx.n);
      }
      fx.pending = false;
      g.fix_since = 0;
    } else if (f >= g.fix_since + kPressFixFrames) {
      ++g.restore_missed;
      std::fprintf(stderr, "[spect] host gone: set %u's record never showed in WLWork's copy (not restored)\n", fx.n);
      fx.pending = false;
      g.fix_since = 0;
    }
  }
  if (!g.peer->bad().empty()) {
    end_with("diverged: " + g.peer->bad());
    return;
  }
  // 4. ruling 161: after HOST_STATUE the host seat's Results waits for its own OK; the view ends at The Result
  const uint32_t scene = rd32(v22::kSceneCur), pend = rd32(v22::kScenePending);
  // [B5-FMT2] a stored replay's round starts: the frame on which the scene becomes the battle (the device recorder's
  // round_start mark, replay.cpp rec_frame_end); a running "Sonraki tur" ends on that frame
  if (g.file_mode && g.peer->opened() && env.rom_known) {
    if (scene == kSceneBattle && g.rscene != kSceneBattle) {
      ++g.round;
      g.round_n.push_back(g.peer->last_handed_n());
      if (g.round_n.size() > 64) g.round_n.erase(g.round_n.begin());
      if (g.rseek) {
        g.rseek = false;
        ++g.jumps_done;
        std::fprintf(stderr, "[spect] replay: \"Sonraki tur\" from set %u landed on round %d (set %u, frame %llu)\n", g.seek_from_n,
                     g.round, g.peer->last_handed_n(), (unsigned long long)f);
      }
    }
    g.rscene = scene;
    if (g.tseek && g.peer->last_handed_n() >= g.tseek_n) {   // [G-ONE-CIKAN-2] the highlight row's set was handed out
      g.tseek = false;
      ++g.tjumps_done;
      g.tlanded = g.peer->last_handed_n();
      std::fprintf(stderr, "[spect] replay: highlight jump landed on set %u (target %u, round %d, frame %llu)\n", g.peer->last_handed_n(),
                   g.tseek_n, g.round, (unsigned long long)f);
    }
  }
  if (g.force_after >= 0 && scene == 0x18u) {   // tests: the altered sets start N sets into the first battle
    g.peer->force_diverge_at(int64_t(g.peer->last_handed_n()) + g.force_after);
    g.force_after = -1;
  }
  {   // [3.7 N-CILA] every frame, also before the host is gone: it may leave on a Results screen
    const bool waiting = scene == v22::kSceneResults && pend == v22::kSceneNone && wl_ok && phase == 7;
    g.peer->set_results(scene == v22::kSceneResults || pend == v22::kSceneResults, waiting && rd8(wl + kWlBarrier) == 0);
  }
  const bool host_gone = g.peer->host_gone_n() != UINT32_MAX && g.peer->consumed() > g.peer->host_gone_n();
  if (host_gone) {
    if (scene == kSceneTheResult) {
      end_with("result");
      return;
    }
  }
  if (g.peer->parent_lost()) {
    end_with("parent_lost");
    return;
  }
  // 5. consumption, the live edge, the end of the session
  const uint64_t consumed = g.peer->consumed();
  if (consumed != g.idle_mark) {
    g.idle_mark = consumed;
    g.idle_frames = 0;
    if (g.t_first == clk::time_point{}) {
      g.t_first = clk::now();
      g.f_first = uint32_t(f);
    }
  } else if (g.idle_frames < 1000000u && g.peer->opened()) {
    ++g.idle_frames;
  }
  const uint64_t lag = lag_pace();   // [3.7 N-DONUS] a returner's / newcomer's pad lookahead is not behind the edge
  if (!g.edge && g.peer->opened() && consumed > 0 && lag <= kTarget) {
    g.edge = true;
    g.t_edge = clk::now();
    std::fprintf(stderr, "[spect] at the live edge %.1f s after the start (set %u, frame %llu)\n", secs(g.t_edge),
                 g.peer->last_handed_n(), (unsigned long long)f);
  }
  // [REJOIN-1] a returning station (docs/v35/REJOIN-1.md): at the live edge (its buffer down to a few sets) it asks for its
  // seat from set hn + D, D = the lag to the relay's newest set + L + a margin (REJOIN_READY); the relay answers with the
  // set S its seat takes the keys from (REJOIN_LIVE) or a refusal. From then on this frame's local keys go into set
  // (the set just handed out) + D; every key run is repeated in the next kRjRing datagrams (loss); a set whose statue
  // record the relay built before its keys arrived keeps keys 0 there (the stream never waits for this station).
  if ((g.rj_aid >= 0 || g.take) && g.edge && g.link && g.peer->opened() && g.rj_state < 3) {
    const uint32_t hn = g.peer->last_handed_n(), live = g.link->live_n();
    const SpectatorStatus ls = g.link->status();
    // the set a key sent now must go into: the relay's newest set as last heard (live_n), plus the round trip (the
    // newest is older by the way down, the key arrives later by the way up), plus L (the relay builds a statue record
    // when the parent's record of that set arrives, up to L sets ahead of its newest), plus a margin. Measured on the
    // relay's clock, not this station's consumption: a buffer that grows (a starve, jitter) does not make keys late.
    const double rtt_sets = double(ls.rtt_us + 2u * ls.rttvar_us) * kSetsPerS / 1e6;
    const uint32_t t_calc = live + g.open.l + uint32_t(rtt_sets + 0.999) + kRjMargin;
    // [BOT-1] a newcomer asks during a battle (never on a Results screen, where the seat would change too late to be
    // seated before the next round: the relay's mark must be in the stream when the Results screen starts) for the lowest
    // free computer seat its own game shows; none = the card
    // [DURUM-YOLLAR] a newcomer that loaded the host's J asks on that Results screen: the host's OK waits for its READY, which
    // goes only once the seat is human in its own game (rule A, every station at the same set)
    const bool take_scene = scene == kSceneBattle || (g.seed_state == 2 && scene == v22::kSceneResults);
    if (g.take && g.rj_state == 0 && lag <= kRjReadyLag && wl_ok && take_scene) {
      uint8_t mask = 0;
      for (uint32_t a = 1; a < 8; ++a) {
        const uint8_t k = rd8(kPlayerKinds + a);
        if ((k == 4 || k == 5) && !(rd8(wl) & (1u << a))) mask |= uint8_t(1u << a);
      }
      // [GEC-1] and the empty seats inside the room's DataSharing aid bitmap (none in a team match); the relay gives an
      // empty seat first (owner, 24 Nov 2026)
      const uint8_t fmask = uint8_t(gec::free_seats([&](uint32_t a) { return rd8(a); }, rd8(wl)) & g.open.aid_bitmap & ~mask);
      g.tk_free = fmask;
      if (!mask && !fmask) {
        g.rj_state = 3;
        end_with("take_none");
        return;
      }
      g.tk_mask = mask;
      g.rj_edge_lag = live > hn ? live - hn : 0u;
      g.rj_rtt_us = ls.rtt_us;
      g.rj_d = t_calc > hn ? t_calc - hn : 0u;
      g.rj_asked = t_calc;
      g.link->take_ready(g.open.ds_epoch, g.rj_asked, mask, fmask);
      g.rj_state = 1;
      std::fprintf(stderr, "[spect] TAKEOVER: at the edge (handed %u, relay newest %u, L %u): computer seats %02X, empty seats %02X, keys go %u sets ahead, asking for set %u\n",
                   hn, live, unsigned(g.open.l), mask, fmask, g.rj_d, g.rj_asked);
    }
    if (!g.take && g.rj_state == 0 && lag <= kRjReadyLag) {
      g.rj_edge_lag = live > hn ? live - hn : 0u;
      g.rj_rtt_us = ls.rtt_us;
      g.rj_d = t_calc > hn ? t_calc - hn : 0u;
      g.rj_asked = t_calc;
      g.link->rejoin_ready(g.open.ds_epoch, g.rj_asked);
      g.rj_state = 1;
      std::fprintf(stderr, "[spect] REJOIN: at the edge (handed %u, relay newest %u, L %u): keys go %u sets ahead, asking for set %u\n",
                   hn, live, unsigned(g.open.l), g.rj_d, g.rj_asked);
    }
    if (g.rj_state == 1 && ls.rejoin_refused >= 0) {
      g.rj_state = 3;
      end_with((g.take ? "take_refused: " : "rejoin_refused: ") + std::to_string(ls.rejoin_refused));
      return;
    }
    if (g.take && g.rj_state == 1 && ls.rejoin_live_aid >= 1 && ls.rejoin_live_aid <= 7) {   // [BOT-1] the relay's seat
      g.rj_aid = ls.rejoin_live_aid;
      g.tk_state = 1;
    }
    if (g.rj_state == 1 && ls.rejoin_live_aid >= 0) {
      if (ls.rejoin_live_aid != g.rj_aid) {
        g.rj_state = 3;
        end_with("rejoin_refused: the relay gave another seat");
        return;
      }
      g.rj_from = ls.rejoin_from;
      g.rj_state = 2;
      g.t_rj_live = clk::now();
      std::fprintf(stderr, "[spect] %s: LIVE: seat aid %d takes this station's keys from set %u (asked %u; keys %u sets ahead)\n",
                   g.take ? "TAKEOVER" : "REJOIN", g.rj_aid, g.rj_from, g.rj_asked, g.rj_d);
    }
    // [BOT-1] the seat is a human one in this station's own game (the member byte has it): playing
    if (g.take && g.tk_state == 1 && wl_ok && g.rj_aid > 0 && (rd8(wl) & (1u << g.rj_aid)) &&
        rd8(kPlayerKinds + uint32_t(g.rj_aid)) == 1) {
      g.tk_state = 2;
      g.tk_set = hn;
      std::fprintf(stderr, "[spect] TAKEOVER: seat aid %d is this player's from set %u (frame %llu)\n", g.rj_aid, hn,
                   (unsigned long long)f);
    }
    if (g.rj_state >= 1) {
      if (hn != g.rj_last_hn) {   // one target per consumed set, increasing (a stale live_n never sends a key backwards)
        g.rj_last_hn = hn;
        uint32_t t = t_calc;
        if (g.rj_last_t && t <= g.rj_last_t) t = g.rj_last_t + 1u;
        if (t > t_calc + kRjAheadMax) t = t_calc + kRjAheadMax;   // never far beyond the relay's own estimate
        if (t != g.rj_last_t) {
          // [3.6 A-YERINE-GEC H-108] every set from the previous target + 1 up to t gets this frame's keys. One target per
          // frame left the sets between two targets without any key when t moved by more than one (a frame that handed out
          // several sets: a device below 60 FPS, a catch-up frame; a jump of the relay's estimate), and the relay built
          // them with keys 0: the 2 Dec taker's held direction reached its seat in runs of 1-2 sets (41 % of its records)
          uint32_t first = t;
          if (g.rj_last_t && t > g.rj_last_t + 1u) first = std::max(g.rj_last_t + 1u, t - (kRjFillMax - 1u));
          const uint16_t k = uint16_t(g.rj_local & 0xFFFu);
          const uint16_t tch = g.rj_touch;   // [3.7 M-DONUS RJ-TOUCH]
          for (uint32_t s = first; s <= t; ++s) {
            g.rj_ring.emplace_back(s, k);
            g.rj_ring_touch.push_back(tch);
            if (k && g.rj_state == 2) ++g.rj_pressed;
            if (tch != spect::kRejoinTouchNone && g.rj_state == 2) ++g.rj_touched;
          }
          g.rj_filled += t - first;
          g.rj_last_t = t;
        }
        g.rj_d = t > hn ? t - hn : 0u;   // this station's input delay now (sets)
        if (g.rj_state == 2) {
          g.rj_d_sum += g.rj_d;
          ++g.rj_d_n;
          g.rj_d_max = std::max(g.rj_d_max, g.rj_d);
        }
      }
      // the ring as runs of consecutive sets (a catch-up frame may skip targets)
      size_t a = 0;
      while (a < g.rj_ring.size()) {
        size_t b = a + 1;
        while (b < g.rj_ring.size() && g.rj_ring[b].first == g.rj_ring[b - 1].first + 1 && b - a < spect::kRejoinKeysMax) ++b;
        std::vector<uint16_t> ks, ts;
        bool touching = false;
        for (size_t k = a; k < b; ++k) {
          ks.push_back(g.rj_ring[k].second);
          ts.push_back(g.rj_ring_touch[k]);
          touching = touching || g.rj_ring_touch[k] != spect::kRejoinTouchNone;
        }
        g.link->rejoin_keys(g.open.ds_epoch, g.rj_ring[a].first, ks);
        ++g.rj_sent;
        // [3.7 M-DONUS RJ-TOUCH] the run's touch, only when some set of it touches (the relay reads a set without one as released)
        if (touching) {
          g.link->rejoin_keys(g.open.ds_epoch | spect::kRejoinTouchTag, g.rj_ring[a].first, ts);
          ++g.rj_touch_sent;
        }
        a = b;
      }
      // [3.6 A-YERINE-GEC] trimmed after the send: a frame that filled more than kRjRing sets sends every one of them once
      while (g.rj_ring.size() > kRjRing) {
        g.rj_ring.pop_front();
        g.rj_ring_touch.pop_front();
      }
    }
    if (g.rj_state == 2) ++g.rj_frames_live;
  }
  // [DURUM-YOLLAR] READY for the loaded J once the seat is this station's: a newcomer's seat is human in its own game (the
  // relay's mark taken on Results: rule A); a returning player and a spectator said it at the attach. Said once (A-079: the
  // agent sends one READY for exactly that key; none after a MISSED).
  if (g.seed_state == 2 && !g.seed_ready_said) {
    bool ok = false;
    if (g.take) ok = g.tk_state >= 1 && g.rj_aid > 0 && rd8(kPlayerKinds + uint32_t(g.rj_aid)) == 1;
    else ok = g.rj_state == 2;
    if (ok) {
      g.seed_ready_said = true;
      durum_rt::allow_ready(g.seed_e, g.seed_n);
      std::fprintf(stderr, "[spect] state transfer: the seat is this station's (set %u): READY may go for J %u/%u\n", g.peer->last_handed_n(),
                   g.seed_e, g.seed_n);
    }
  }
  // [REJOIN-1] route A (REJOIN-VIEW, battle only; a returning CHILD): between frames the game's own-aid byte is its seat
  // while the battle runs (0x18) or ends (0x17), the host's (0) everywhere else, from S on: its own "You Win!/You Lose!",
  // while the Results stay the host seat's (their OK comes from the own aid's record: REJOIN-VIEW §3.1). A returning
  // host rebuilds its own seat: nothing to patch.
  if (g.rj_aid > 0 && g.rj_state == 2 && (!g.take || g.tk_state == 2) && wl_ok && g.peer->opened() &&
      g.peer->last_handed_n() >= g.rj_from) {   // [BOT-1] a newcomer's own view only once the seat is its own
    ++g.view_frames;
    const uint8_t want = (scene == kSceneBattle || scene == kSceneRoundEnd) ? uint8_t(g.rj_aid) : uint8_t(0);
    if (rd8(wl + kWlOwnAid) != want) {
      if (!g.view_writes) {
        g.view_first_n = g.peer->last_handed_n();
        std::fprintf(stderr, "[spect] REJOIN: own aid %u -> %u at set %u (frame %llu)\n", rd8(wl + kWlOwnAid), unsigned(want),
                     g.view_first_n, (unsigned long long)f);
      }
      n->ARM9Write8(wl + kWlOwnAid, want);   // the bus write (JIT-safe), between frames
      ++g.view_writes;
    }
    g.peer->set_view_patched(want != 0);
  }
  // [3.7 N-DONUS] (H-422 / H-423, TEKRAR-KOK KI-3): a returning child or a newcomer waits for the host's pad whenever its game
  // shows the host seat's own view (own aid 0: the rebuild before its seat is its own, the Results, the round loader, The
  // Result), exactly as a spectator does. The host's game reads the A that skips the Results score count from its local pad; without that pad the
  // rebuild's count ran on, the host's OK (in the lockstep record) came while its screen still counted, and its own record
  // missed the OK bit (16 Dec live: byte +0x0A 0x0b here / 0x0f host, "host pad: 0 frames with keys"): the view ended
  // "diverged" and the player lost the seat. In battle and at the round end (route A: its own view) the pad is not used and
  // nothing waits, so its keys keep their timing; back there, the pad's lookahead is played off at once (catch-up).
  // [3.7 N-HOSTDONUS] a returning host: the pad of the rounds before it left (HOST_STATUE); from there on aid 0's records are the
  // statue's and, from S on, this player's, and the seat's local pad stays 0 (host_pad), so nothing waits any more. [3.7 N-CILA] except
  // on the Results, where the seat's pad is the live players' A.
  if ((g.rj_aid >= 0 || g.take) && g.peer->opened() && !g.file_mode && !g.ended) {
    // the scene change the game has queued counts already (REJV-4: the Results' first frame runs while the own aid still is
    // the seat's; pending 0x24 = nothing queued)
    const bool to_host_view = pend != v22::kSceneNone && pend != kSceneBattle && pend != kSceneRoundEnd;
    const bool want_wait = (g.rj_aid == 0 && !g.take) ? g.peer->host_gone_n() == UINT32_MAX || scene == v22::kSceneResults || pend == v22::kSceneResults
                                                      : (!g.peer->view_patched() || to_host_view);
    if (want_wait != g.peer->wait_pad()) {
      g.peer->set_wait_pad(want_wait);
      ++(want_wait ? g.pad_wait_on : g.pad_wait_off);
      if (!want_wait && lag_pace() > kRjTarget && !g.catching) {
        g.catching = true;
        ++g.catchups;
      }
      if (g.pad_wait_on + g.pad_wait_off <= 4)
        std::fprintf(stderr, "[spect] %s: the host's pad is %s from set %u (lag %llu)\n", g.take ? "TAKEOVER" : "REJOIN",
                     want_wait ? "awaited" : "not used", g.peer->last_handed_n(), (unsigned long long)lag_now());
    }
  }
  // CLOSE: the session is over once the game has taken every set or stopped taking sets (after The Result's Quit the
  // game leaves the match; the relay's last composed sets were never consumed by the host either)
  uint32_t final_n = 0;
  const bool closed = g.link->closed_received(&final_n);
  // [B5-2] a stored replay has its CLOSE from the first moment: the idle rule counts only once the game has taken a set
  const bool idle_end = g.idle_frames >= kEndIdle && (!g.file_mode || consumed > 0);
  if (closed && ((lag == 0 && consumed > final_n) || idle_end)) {
    end_with("closed");
    return;
  }
  if (g.link->room_end() && (lag == 0 || idle_end)) {
    end_with("room_end");
    return;
  }
  std::string why;
  if (g.link->failed(&why) && (lag == 0 || g.idle_frames >= kEndIdle)) {
    end_with("link: " + why);
    return;
  }
  if (g.peer->opened() && g.idle_frames >= kStallFrames && lag > 0) {
    end_with("diverged: the game took no set for " + std::to_string(g.idle_frames) + " frames while sets were waiting");
    return;
  }
  g.last_scene = scene;
  report_file();
}

// [G-SUNUCU-NOKTA] the stored replay's round point: the chain goes to the core once, then its load is awaited; true = the
// hold is over (the state attached, or released: from set 0)
static bool jump_hold_step() {
  auto release = [&](const std::string& why) {
    g.seed_state = 3;
    g.seed_why = why;
    for (char& ch : g.seed_why)   // it goes into the debug JSON as it is
      if (ch == '"' || ch == '\\' || uint8_t(ch) < 0x20) ch = '\'';
    g.jump_failed = true;
    g.peer->release_hold();
    std::fprintf(stderr, "[spect] replay: the round point did not load (%s): the view plays from set 0\n", why.c_str());
    report_file();
    return true;
  };
  if (g.seed_state == 0) {
    g.seed_state = 1;
    g.t_hold = clk::now();
    if (!durum_rt::offer_chain(*g.jump_chain)) return release("offer");
  }
  uint32_t e = 0, n = 0;
  if (durum_rt::rebuild_load(&e, &n)) {
    if (e != g.jump_e || n != g.jump_n)
      std::fprintf(stderr, "[spect] replay: the point loaded %u/%u, the app asked for %u/%u\n", e, n, g.jump_e, g.jump_n);
    g.seed_state = 2;
    g.seed_e = e;
    g.seed_n = n;
    g.t_attach = clk::now();
    g.applied = "point " + std::to_string(e) + "/" + std::to_string(n);
    g.peer->state_attach(n + 1u, e);
    g.seed_first_n = n + 1u;
    g.idle_frames = 0;
    g.round = g.jump_round - 1;   // the loaded state is at the round start: the next frame_end counts this round
    g.rscene = 0;
    std::fprintf(stderr, "[spect] replay: round %d's point %u/%u LOADED after %.1f s of hold\n", g.jump_round, e, n,
                 secs(g.t_attach) - secs(g.t_hold));
    report_file();
    return true;
  }
  durum_rt::Progress p;
  if (!durum_rt::progress(&p)) return release("no_core");
  if (p.refused > 0 || p.load_fail > 0) return release("refused: " + p.last_refusal);
  if (secs(clk::now()) - secs(g.t_hold) > 60.0) return release("timeout");
  return false;
}

// [DURUM-YOLLAR] one look while the open is held (emulation thread, before the present's frames): the agent's outcome, the
// core's load. true = the hold is over (attached or released): the frames run again.
static bool seed_hold_step() {
  if (!g.seed) return jump_hold_step();   // [G-SUNUCU-NOKTA] a stored replay's round point
  if (g.seed_state == 0) {
    g.seed_state = 1;
    g.t_hold = clk::now();
  }
  const SeedStatus ss = g.seed->seed_status();
  auto release = [&](const std::string& why) {
    g.seed_state = 3;
    g.seed_why = why;
    if (g.round_only) {   // [3.7 T-CILA6] never the replay from set 0 on this build: the view ends, the app waits for the next match
      std::fprintf(stderr, "[spect] state transfer: %s after %.1f s: this build waits for the next match\n", why.c_str(),
                   secs(clk::now()) - secs(g.t_hold));
      end_with("seed_next");
      return false;   // (no frame: the ended view is paused from the next plan() on)
    }
    g.peer->release_hold();
    std::fprintf(stderr, "[spect] state transfer: %s after %.1f s: the rebuild plays from set 0\n", why.c_str(), secs(clk::now()) - secs(g.t_hold));
    return true;
  };
  if (ss.phase == "refused") {   // the host said no: the newcomer's view ends with its card (T13); never the old path round it
    g.seed_state = 3;
    g.seed_why = "refused";
    end_with("take_host_no");
    return true;
  }
  if (ss.phase == "failed" || ss.phase == "match_end" || ss.phase == "host_gone" || ss.phase == "link") return release(ss.phase);
  uint32_t e = 0, n = 0;
  if (durum_rt::rebuild_load(&e, &n)) {
    g.seed_state = 2;
    g.seed_e = e;
    g.seed_n = n;
    g.t_attach = clk::now();
    g.applied = "state " + std::to_string(e) + "/" + std::to_string(n);
    g.peer->state_attach(n + 1u, g.open.ds_epoch);
    g.seed_first_n = n + 1u;
    g.idle_frames = 0;
    // the room is a few sets past J (Results runs): unpaced until the edge. Without this a lag inside (kTarget, kCatchUp]
    // never starts the catch-up, and the rebuild trails the live edge at 1x for good (rj_keep3: 6 min, 1 set per frame)
    g.catching = true;
    ++g.catchups;
    // a spectator takes no seat, a returning player's seat is its own (never asked): READY at once (the relay's done at the
    // next round start). Waiting for REJOIN_LIVE would hold the host's OK for the whole catch-up from J to the moving edge
    // (the room runs on Results), up to the 1-minute cap on a device that catches up near 1x (rj_keep1: MISSED after 57 s)
    if (!g.take) {
      g.seed_ready_said = true;
      durum_rt::allow_ready(e, n);
    }
    std::fprintf(stderr, "[spect] state transfer: the room host's J %u/%u LOADED after %.1f s of hold\n", e, n, secs(g.t_attach) - secs(g.t_hold));
    return true;
  }
  durum_rt::Progress p;
  if (durum_rt::progress(&p) && p.load_fail > g.seed_fail0) return release("load_failed: " + p.last_refusal);
  if (!durum_rt::progress(&p)) return release("no_core");   // the core is off (BLT2_DURUM=0): nothing can load
  return false;
}

replay_rt::StepPlan plan() {
  replay_rt::StepPlan p;
  if (g.on && g.last_seek && g.pres_frames >= 4 && g.last_ms > 0 && g.peer && g.peer->opened()) {   // this machine's unpaced speed
    g.f_frames += g.pres_frames;
    g.f_secs += g.last_ms / 1000.0;
    if (g.f_secs >= 1.0) g.f_est = double(g.f_frames) / g.f_secs;
  }
  g.last_seek = g.plan_seeking;
  g.pres_frames = 0;
  g.last_ms = 0;
  g.plan_seeking = false;
  if (!g.on) return p;
  // [B5-FMT2] a stored replay: the app's controls (a press of "Sonraki tur" is a change of next_round; the first value seen
  // is the baseline)
  if (g.file_mode && g.link) {
    const ReplayControls ctl = g.link->replay_controls();
    if (!g.ctl_seen) {
      g.ctl_seen = true;
      g.next_seen = ctl.next_round;
    } else if (ctl.next_round != g.next_seen) {
      g.next_seen = ctl.next_round;
      if (!g.ended && !g.rseek && g.rscene != kSceneTheResult) {
        g.rseek = true;
        ++g.jumps;
        g.seek_from_n = g.peer ? g.peer->last_handed_n() : 0;
        std::fprintf(stderr, "[spect] replay: \"Sonraki tur\" at set %u (round %d)\n", g.seek_from_n, g.round);
      }
    }
    if (ctl.jump != g.jump_seen) {   // [G-ONE-CIKAN-2] a highlight row ahead of the view: run to it
      g.jump_seen = ctl.jump;
      const uint32_t at = g.peer ? g.peer->last_handed_n() : 0;
      if (!g.ended && ctl.jump_n > at) {
        g.rseek = false;
        g.tseek = true;
        g.tseek_n = ctl.jump_n;
        ++g.tjumps;
        std::fprintf(stderr, "[spect] replay: highlight jump from set %u to set %u (round %d)\n", at, ctl.jump_n, g.round);
      }
    }
    g.ctl = ctl;
    report_file();
  }
  if (!g.end_pending.empty() && !g.ended) end_with(g.end_pending);   // [3.7 T-CILA6] "seed_next" decided at install()
  if (g.ended) {
    p.frames = 0;
    p.paused = true;
    return p;
  }
  if (g.peer && g.peer->holding() && !seed_hold_step()) {   // [DURUM-YOLLAR] waiting for the room host's state: no frame
    p.frames = 0;
    p.paused = true;
    return p;
  }
  if (!g.peer || !g.peer->opened()) {
    // boot, walk, room, MB, re-association: nothing to wait for, unpaced under the seek budget (the sound is dropped)
    p.frames = 100000;
    p.fast = true;
    p.seeking = true;
    g.plan_seeking = true;
    return p;
  }
  g.lag = lag_now();
  g.lag_max = std::max(g.lag_max, g.lag);
  const uint64_t lag = lag_pace();   // [3.7 N-DONUS] a playing returner's pad lookahead is not its buffer
  uint32_t fin = 0;
  const bool closing = g.link->current_closed(&fin) || g.link->room_end();
  // [REJOIN-1] a returning station at the edge keeps a member-like buffer (kRjTarget), not the spectator's 0.4 s
  const bool rj = (g.rj_aid >= 0 || g.take) && g.edge;   // [BOT-1] a newcomer too
  // [3.7 N-DONUS] until the first live edge every backlog above kTarget is played off unpaced: after a state load the game idles
  // for a second before its first set, the catch-up had ended by then and the backlog (76 sets in the gate, inside
  // (kTarget, kCatchUp]) stayed at 1x for good: no edge, so a returner / newcomer never asked for its seat
  const uint64_t target = rj ? kRjTarget : kTarget, catch_up = rj ? kRjCatchUp : g.edge ? kCatchUp : kTarget;
  // [3.7 X-GIRIS H-187] the L + 1 sets a pad-waiting rebuild holds beyond the one it plays (pad_horizon) are not playable: with no
  // playable set it waits (no frame), so a silent stream is not counted as a game that takes no set
  const bool dry = lag == 0 || g.lag <= g.peer->pad_horizon();
  // [3.7 Q-ARKAPLAN H-509] a returned player / a newcomer in its own seat waits for a late set as every member of the room does: its
  // frames run on and the game's own lockstep waits inside them (picture, sound and keys go on). A room whose round trip is longer
  // than its L sets advances in bursts (L = 5 at 130 ms: ~33 sets a second), and stopping the whole console between two bursts gave
  // that player half the pictures and a sound gap each time. Not while it waits for the host's pad (the pad belongs to a frame), and
  // only for a moment: a stream that is really silent pauses the view as before, long before the game's own ~4 s limit.
  if (!dry) {
    g.dry_from = clk::time_point{};
  } else {
    if (g.dry_from == clk::time_point{}) g.dry_from = clk::now();
    if (rj && g.rj_state == 2 && !g.starving && !g.peer->wait_pad() && !closing && !g.peer->stream_ending() &&
        std::chrono::duration<double>(clk::now() - g.dry_from).count() < kRjDryS) {
      ++g.seat_dry;
      g.catching = false;
      return p;
    }
    g.starving = true;
  }
  // [3.7 X-GIRIS2] a live stream that is ending (CLOSE with sets still in the link, a dead link) is played out: a frame has to
  // run for the peer to take those sets and for frame_end to say how the view ended
  if (g.starving && ((lag >= target && !dry) || (lag > 0 && (closing || (!g.file_mode && g.peer->stream_ending()))))) g.starving = false;
  // [3.7 X-GIRIS2] a server that is gone for good never makes the link fail (it binds again and stays unanswered), and a view
  // that waits runs no frame: after kSilentEndS of that the view ends on the link (not "diverged", not paused for ever)
  if (!g.file_mode && g.starving && g.link->status().link == "hello") {
    if (g.silent_from == clk::time_point{}) g.silent_from = clk::now();
    else if (std::chrono::duration<double>(clk::now() - g.silent_from).count() >= kSilentEndS)
      end_with("link: no answer from the server");
  } else {
    g.silent_from = clk::time_point{};
  }
  if (g.starving) {   // the jitter buffer refills (never a frame without a set)
    ++g.wait_presents;
    g.catching = false;
    p.frames = 0;
    p.paused = true;
    return p;
  }
  // [B5-FMT2] a stored replay's player: "Sonraki tur" runs unpaced (no present, no sound) to the next round start, as the
  // device player's fast-forward; pause = no frame; 2x / 4x = that many frames per present, the sound dropped (as a device
  // replay above 1x). The digests do not depend on any of it (the sets are the input).
  if (g.file_mode && (g.rseek || g.tseek)) {
    g.catching = false;
    p.frames = 100000;   // bounded by stop_early (budget, the round start, the end of the file)
    p.fast = true;
    p.seeking = true;
    g.plan_seeking = true;
    ++g.fast_presents;
    return p;
  }
  if (g.file_mode && g.ctl.paused) {
    g.catching = false;
    ++g.paused_presents;
    p.frames = 0;
    p.paused = true;
    return p;
  }
  if (g.file_mode && g.ctl.speed > 1) {
    g.catching = false;
    p.frames = g.ctl.speed >= 4 ? 4u : 2u;
    p.fast = true;
    return p;
  }
  // [B5-2] a stored replay (the link's file mode) plays from its first set at 1x: no catch-up. BLT2_SPECT_FILE_FAST=1 (gates)
  // keeps the catch-up, so the whole file runs unpaced under the same seek budget (the digests do not depend on the pace)
  static const bool file_fast = [] { const char* e = std::getenv("BLT2_SPECT_FILE_FAST"); return e && *e == '1'; }();
  const bool file_slow = g.file_mode && !file_fast;
  if (!g.catching && lag > catch_up && !file_slow) {
    g.catching = true;
    ++g.catchups;
  }
  if (g.catching) {
    p.frames = 100000;   // bounded by stop_early (budget, or close to the edge again); the sound is dropped
    p.fast = true;
    p.seeking = true;
    g.plan_seeking = true;
  }
  return p;   // 1x: one frame per present, paced by the sound device as every party session; the game sound plays
}

bool stop_early(double elapsed_ms) {
  if (!g.on) return false;
  if (g.ended) return true;
  if (!g.plan_seeking) return false;
  const uint64_t lag = lag_pace();   // [3.7 N-DONUS] as plan()
  g.last_ms = elapsed_ms;
  if (elapsed_ms >= kSeekBudgetMs) return true;
  if (!g.peer || !g.peer->opened()) return false;
  if (g.file_mode && (g.rseek || g.tseek)) return lag == 0;   // [B5-FMT2] "Sonraki tur" / a highlight row: until the target (frame_end) or no set is left
  if (g.file_mode && !g.rseek && !g.catching) return true;   // the round start was reached inside this present
  if (g.catching && lag <= (((g.rj_aid >= 0 || g.take) && g.edge) ? kRjTarget : kTarget)) g.catching = false;
  return !g.catching || lag == 0;
}

bool take_end(std::string* why) {
  if (!g.on || !g.ended || g.end_taken) return false;
  g.end_taken = true;
  *why = g.end_why;
  return true;
}

uint32_t digest_epoch(uint32_t local) {
  return (g.on && g.peer && local == g.peer->local_epoch()) ? g.peer->rec_epoch() : local;
}

std::string debug_json() {
  if (!g.on) return "{\"on\":false}";
  const SpectatorStatus ls = g.link_hold ? g.link_hold->status() : SpectatorStatus{};
  char b[3400];
  std::snprintf(b, sizeof b,
                "{\"on\":true,\"session\":%u,\"players\":%d,\"engine\":%u,\"opened\":%s,\"local_epoch\":%u,\"consumed\":%llu,"
                "\"delivered\":%llu,\"last_n\":%u,\"live_n\":%u,\"lag\":%llu,\"lag_max\":%llu,\"catching\":%s,\"starving\":%s,"
                "\"catchups\":%llu,\"wait_presents\":%llu,\"seat_dry\":%llu,\"edge\":%s,\"eta_s\":%.1f,\"f_est\":%.1f,\"checks\":%llu,\"relay_skipped\":%llu,\"cold_skipped\":%llu,"
                "\"macs\":%llu,\"names\":%llu,\"swallowed\":%llu,\"lefts\":%llu,\"k1\":%llu,\"host_gone_n\":%lld,"
                "\"host_presses\":%llu,\"restores\":%llu,\"restore_missed\":%llu,\"press_mode\":\"%s\",\"presses\":%d,\"setup_writes\":%llu,\"applied\":\"%s\","
                "\"frames\":{\"recruit\":%u,\"full\":%u,\"open\":%u,\"setup\":%u,\"p7\":%u,\"first\":%u},"
                "\"t\":{\"open\":%.2f,\"first\":%.2f,\"edge\":%.2f,\"now\":%.2f},\"phase\":%d,\"idle_frames\":%u,"
                "\"ended\":%s,\"end\":\"%s\",\"link\":{\"state\":\"%s\",\"error\":\"%s\",\"records\":%llu,\"sets\":%llu,"
                "\"dgrams\":%llu,\"rebinds\":%llu,\"sessions\":%u,\"buffered\":%llu},\"rejoin\":{\"aid\":%d,\"state\":%d,\"d\":%u,"
                "\"edge_lag\":%u,\"rtt_us\":%u,\"asked\":%u,\"from\":%u,\"last_t\":%u,\"sent\":%llu,\"pressed\":%llu,\"touched\":%llu,\"touch_sent\":%llu,\"filled\":%llu,\"frames_live\":%llu,\"t_live\":%.2f,"
                "\"view_writes\":%llu,\"view_frames\":%llu,\"view_first_n\":%u,\"view_skipped\":%llu,\"d_avg\":%.2f,\"d_max\":%u},"
                "\"take\":{\"on\":%s,\"state\":%d,\"mask\":%u,\"set\":%u,\"free\":%u}}",
                g.open.ds_epoch, g.players, g.open.host_engine, g.peer && g.peer->opened() ? "true" : "false",
                g.peer ? g.peer->local_epoch() : 0u, g.peer ? (unsigned long long)g.peer->consumed() : 0ull,
                g.peer ? (unsigned long long)g.peer->delivered() : 0ull, g.peer ? g.peer->last_handed_n() : 0u,
                g.link ? g.link->live_n() : 0u, (unsigned long long)g.lag, (unsigned long long)g.lag_max,
                g.catching ? "true" : "false", g.starving ? "true" : "false", (unsigned long long)g.catchups,
                (unsigned long long)g.wait_presents, (unsigned long long)g.seat_dry, g.edge ? "true" : "false", eta_s(), g.f_est,
                g.peer ? (unsigned long long)g.peer->checks() : 0ull,
                g.peer ? (unsigned long long)g.peer->relay_skipped() : 0ull,
                g.peer ? (unsigned long long)g.peer->cold_skipped() : 0ull, g.peer ? (unsigned long long)g.peer->macs() : 0ull,
                g.peer ? (unsigned long long)g.peer->names() : 0ull, g.peer ? (unsigned long long)g.peer->swallowed() : 0ull,
                g.peer ? (unsigned long long)g.peer->lefts() : 0ull, g.peer ? (unsigned long long)g.peer->k1s() : 0ull,
                g.peer && g.peer->host_gone_n() != UINT32_MAX ? (long long)g.peer->host_gone_n() : -1ll,
                g.peer ? (unsigned long long)g.peer->host_presses() : 0ull, (unsigned long long)g.restores,
                (unsigned long long)g.restore_missed, g.press_mode.c_str(), g.presses, (unsigned long long)g.setup_writes,
                g.applied.c_str(), g.f_recruit, g.f_full, g.f_open, g.f_setup, g.f_p7, g.f_first, secs(g.t_open),
                secs(g.t_first), secs(g.t_edge), secs(clk::now()), g.last_phase, g.idle_frames, g.ended ? "true" : "false",
                g.end_why.c_str(), ls.link.c_str(), ls.error.c_str(), (unsigned long long)ls.records,
                (unsigned long long)ls.sets, (unsigned long long)ls.dgrams_rx, (unsigned long long)ls.rebinds, ls.sessions,
                (unsigned long long)ls.buffered, g.rj_aid, g.rj_state, g.rj_d, g.rj_edge_lag, g.rj_rtt_us, g.rj_asked, g.rj_from, g.rj_last_t,
                (unsigned long long)g.rj_sent, (unsigned long long)g.rj_pressed, (unsigned long long)g.rj_touched,
                (unsigned long long)g.rj_touch_sent, (unsigned long long)g.rj_filled,
                (unsigned long long)g.rj_frames_live,
                secs(g.t_rj_live), (unsigned long long)g.view_writes, (unsigned long long)g.view_frames, g.view_first_n,
                g.peer ? (unsigned long long)g.peer->view_skipped() : 0ull, g.rj_d_n ? double(g.rj_d_sum) / double(g.rj_d_n) : 0.0,
                g.rj_d_max, g.take ? "true" : "false", g.tk_state, unsigned(g.tk_mask), g.tk_set, unsigned(g.tk_free));
  std::string out(b);
  if (g.file_mode && out.size() > 1) {   // [B5-FMT2] the stored replay's player
    std::string rn;
    for (uint32_t n : g.round_n) rn += (rn.empty() ? "" : ",") + std::to_string(n);
    char q[600];
    std::snprintf(q, sizeof q,
                  ",\"player\":{\"format\":%d,\"paused\":%s,\"speed\":%d,\"seeking\":%s,\"round\":%d,\"jumps\":%llu,"
                  "\"jumps_done\":%llu,\"paused_presents\":%llu,\"fast_presents\":%llu,\"hl_jumps\":%llu,\"hl_jumps_done\":%llu,"
                  "\"hl_target\":%u,\"hl_landed\":%u,\"round_n\":[",
                  g.link ? g.link->file_format() : 0, g.ctl.paused ? "true" : "false", g.ctl.speed, (g.rseek || g.tseek) ? "true" : "false", g.round,
                  (unsigned long long)g.jumps, (unsigned long long)g.jumps_done, (unsigned long long)g.paused_presents,
                  (unsigned long long)g.fast_presents, (unsigned long long)g.tjumps, (unsigned long long)g.tjumps_done, g.tseek_n, g.tlanded);
    out.insert(out.size() - 1, std::string(q) + rn + "]}");
  }
  if (g.jump_chain && out.size() > 1) {   // [G-SUNUCU-NOKTA] the round point this stored view started at
    char q[300];
    std::snprintf(q, sizeof q, ",\"jump\":{\"round\":%d,\"e\":%u,\"n\":%u,\"chain\":%zu,\"state\":%d,\"why\":\"%s\",\"failed\":%s,"
                  "\"first_n\":%u,\"hold_s\":%.2f}",
                  g.jump_round, g.jump_e, g.jump_n, g.jump_chain->size(), g.seed_state, g.seed_why.c_str(), g.jump_failed ? "true" : "false",
                  g.seed_first_n, g.t_attach != clk::time_point{} && g.t_hold != clk::time_point{} ? secs(g.t_attach) - secs(g.t_hold) : -1.0);
    out.insert(out.size() - 1, q);
  }
  if (g.seed && out.size() > 1) {   // [DURUM-YOLLAR] the state transfer of this rebuild
    char q[400];
    std::snprintf(q, sizeof q, ",\"seed\":{\"state\":%d,\"why\":\"%s\",\"e\":%u,\"n\":%u,\"first_n\":%u,\"skipped\":%llu,\"ready\":%s,\"hold_s\":%.2f,\"attach_t\":%.2f}",
                  g.seed_state, g.seed_why.c_str(), g.seed_e, g.seed_n, g.seed_first_n, g.peer ? (unsigned long long)g.peer->skipped() : 0ull,
                  g.seed_ready_said ? "true" : "false",
                  g.t_attach != clk::time_point{} && g.t_hold != clk::time_point{} ? secs(g.t_attach) - secs(g.t_hold) : -1.0, secs(g.t_attach));
    out.insert(out.size() - 1, q);
  }
  if (g.peer && out.size() > 1) {   // [TEKRAR-KOK] the host seat's pad: frames fed a non-zero pad, frames whose pad was not in
    char q[240];
    std::snprintf(q, sizeof q, ",\"host_pad\":{\"wait\":%s,\"fed\":%llu,\"miss\":%llu,\"looked\":%llu,\"wait_on\":%llu,\"wait_off\":%llu}",
                  g.peer->wait_pad() ? "true" : "false", (unsigned long long)g.peer->pad_fed(),
                  (unsigned long long)g.peer->pad_misses(), (unsigned long long)g.peer->looked(),
                  (unsigned long long)g.pad_wait_on, (unsigned long long)g.pad_wait_off);   // [3.7 N-DONUS] wait_on / wait_off
    out.insert(out.size() - 1, q);
  }
  return out;
}

bool rejoin_active() { return g.on && (g.rj_aid >= 0 || g.take); }   // [REJOIN-1] [BOT-1] a newcomer too
int take_state() { return g.on && g.take ? g.tk_state : -1; }   // [BOT-1]
int take_aid() { return g.on && g.take && g.tk_state >= 1 ? g.rj_aid : -1; }
int rejoin_seat() { return !g.on ? -1 : g.take ? take_aid() : g.rj_aid; }   // [3.7 T-CILA6]
int take_free() { return g.on && g.take ? int(g.tk_free) : 0; }   // [GEC-1]
bool seed_session() { return g.on && (g.seed != nullptr || g.jump_chain != nullptr); }   // [DURUM-YOLLAR] [G-SUNUCU-NOKTA]
int seed_state() { return g.on ? g.seed_state : 0; }
int own_rtt_ms() {   // [3.6 A-YERINE-GEC H-120]
  if (!g.on || !g.link || g.rj_state != 2) return -1;
  const SpectatorStatus ls = g.link->status();
  return ls.rtt_us ? int((ls.rtt_us + 500u) / 1000u) : -1;
}
void rejoin_local_keys(uint16_t pressed) { g.rj_local = pressed; }
void rejoin_local_touch(bool down, uint16_t x, uint16_t y) {   // [3.7 M-DONUS RJ-TOUCH]
  g.rj_touch = (down && x < 256 && y < 192) ? uint16_t(x | (y << 8)) : spect::kRejoinTouchNone;
}

void reset() {
  // [3.7 N-CILA] the match's end can reach the game first (the last players' LEFT: the game leaves the match by itself): the end's log
  // lines are written here then
  if (g.on && !g.ended && g.peer && g.peer->opened()) end_with("the game left the match");
  if (g.on && g.peer) wmnet::set_local_peer(nullptr);   // party_reset frees the party peer
  if (g.on && g.link) g.link->finish_current();   // the link moves on to the next session it holds (or will receive)
  g = St{};
}

}  // namespace blt2::session::spect_rt
