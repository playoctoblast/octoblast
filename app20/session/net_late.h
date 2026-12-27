// app20/session/net_late.h -- B15 late fill, the client side (PLAN 8.1 ruling 103, "Geç kalanı bekleme";
// blt2-2.0 docs/v31/w1_B15_design.md 2.3). Header only, std only (app_tests includes it).
//
// A relay with late fill (blt2-server --late-fill on) closes a DataSharing set at its deadline and puts a substitute
// record in the slot of a station whose input is late. Every station, the late one included, plays its own keys from the
// set, so the late station's consumed set then differs from the record it sent for it: layer C counts that as
// own_lag_bad (nds_wm_ds_stats_json). That rise is the relay's signal here; nothing on the wire changed.
//
// Tracker, fed once per frame (or every few frames while nothing has been substituted) with layer C's counters:
//   * icon(): the late player's own network icon -- own_lag_bad rose within kIconHoldS, or (once substituted in this
//     DataSharing session) at least L sets are queued.
//   * catchup(): the frame pacer runs the next frame early (period / factor), rule "Replaced" of the design: armed once
//     a substitute was seen in this session (so a lockstep room, where own_lag_bad never rises, paces exactly as
//     before), a later set is queued, and the own slot was replaced in one of the last L + 2 consumed sets or at least
//     L sets are queued; only while the debt -- frames lost to this station's own stalls (cap kDebtMax) plus
//     kDebtStart at the DS open -- lasts, so a station that never stalled never runs faster than real time (no
//     faster-than-real-time ratchet). Pacing only: the game state, the lockstep input and the identity never see it.
//     [C-AKIS-2] This is now debt_catchup(); catchup() also runs the lag rule without debt, bounded by the queue (below).
//
// L26-FIX (3.5, docs/v35/L26-FIX.md; L26-INCELEME option O2): a player who stands still or holds a direction gets
// byte-identical substitutes, so own_lag_bad never rises and the catch-up above never armed (B15 F2): he stayed 4-9
// sets behind for the whole game. Two additions, both only once the session is armed:
//   * arming by lag: more than L sets queued, seen again after at least L + 1 further consumptions in the same session.
//     A lockstep room cannot produce it: layer C sends the input for set m only when it consumes set m - L, so after
//     consuming n at most n + L exist (queued <= L). The second sighting rules out the one moment where sets of two
//     sessions can sit in the queue together (the old one's last <= L sets and the new one's first L).
//   * the lag rule: run early also while at least lag_q sets are queued, lag_q = clamp(floor(L - srtt / F) + 2, 1, L)
//     with the station's own RTT to the relay. A station is on time for set n + L only while (sets it holds) * F +
//     RTT <= L * F, so an on-time station never holds lag_q sets (one set of margin for the jitter around srtt: with
//     none, the simulation gave the late player twice the one-frame stalls for 0.4 frame less input delay); without an
//     RTT sample lag_q = L (as before).
//   lagging() is that state: the frame pacer then also stops layer C's starve nudge (+0.2 % slower), which would
//   otherwise rebuild the lag that has no stall debt behind it.
//
// C-AKIS-2 (3.6, P2 of docs/v36/C-AKIS-1.md; owner 6 Dec 2026): the debt bound above left a station behind whenever its
// lag had no stall debt behind it: frames dropped by the pacer's resync after a long hitch, a device whose clock runs a
// little slow, a stall that was not layer C's. It then held lag_q or more sets for the rest of the session, its records
// were substituted and, more than `stale` inputs behind, the relay made the whole room wait at its pace. Two changes:
//   * arming by lag after max(1, L / 2) further consumptions instead of L + 1 (the station starts catching up sooner);
//   * the lag catch-up (lag_catchup()): armed and at least lag_floor() sets queued at every poll of the last
//     kLagHoldPolls: run early WITHOUT debt. lag_floor() is lag_q without its clamp to L, within [min_q, L + 1] (L + 1
//     without an RTT sample), so an on-time station never holds it. It stops at the first poll below lag_floor(), so it never takes the
//     queue below lag_floor() - 1 (the most an on-time station holds): a station can never run more than
//     queued - (lag_floor() - 1) frames ahead, and only on sets it already holds, i.e. never ahead of the room. The hold
//     keeps a one- or two-poll queue spike (sets released together after a short delay) from starting it.
//   Pacing only, as before: the same sets are consumed in the same order (ruling 133); the audio surplus of the early
//   frames leaves through the SkipPlanner below. A lockstep room (no late fill) never arms, so nothing changes there.
//
// N-KENAR (3.7, docs/v37/N-KENAR.md; ruling 443): a station with a steady link could sit a few ms BEHIND the deadline for
// minutes, most of its inputs filled. The game itself puts it there: at a screen change a child's game takes one frame more
// than the host's (no set asked for, so no stall is counted), and the catch-up after a late start ends up to a frame short.
// It is then the last one: everybody else waits for it, so it never stalls and has no debt; and less than a frame late it
// holds one set too few for lag_floor(). Nothing above moves it. The edge rule does: kEdgeHits own inputs were filled visibly
// (own_lag_bad; hits closer than L + 2 sets count once) within kEdgeWinS, in which the station did not stall once and its
// sets came evenly: gain ONE FRAME, once. Then the hits are counted anew, so a second step needs new proof that it is still
// behind; at most kEdgeSteps steps per kEdgePerS.
//   * A whole frame, not less: the pacer locks a child's frame phase to the parent's rounds (emu_session.cpp net_pace_frame,
//     child_round_phase): a station moves by whole frames against the others, and a part of one would be pulled back.
//   * It cannot run ahead of the room: a station that is on time is not filled, so nothing fires.
//   * Not for a spiky link: there the player's own stalls (sets that come late) clear the hits; what is left is capped.
//   * Not when L is really too low (less than kEdgeSlack frames between L and the round trip), not while there is stall debt
//     (the debt rule repays that), not in lockstep (never armed), not outside a room (never polled).
//   * What it cannot see: a filled input equal to the real one (the player holds the same keys) leaves own_lag_bad as it is.
#pragma once

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>
#include <vector>

namespace blt2::session::netlate {

// Layer C's counters (cumulative in the process; the tracker works on deltas from the session's DS open).
struct LayerC {
  long long ds_epoch = -1;
  long long L = -1;
  long long sets_rx = 0;
  long long sets_consumed = 0;
  long long sets_stale = 0;
  long long sets_dropped_full = 0;
  long long own_lag_bad = 0;
  long long stall_frames = 0;
  double srtt_ms = -1.0;   // L26-FIX: this station's smoothed RTT to the relay (ms); < 0 = no sample
};

constexpr double kIconHoldS = 0.5;
constexpr double kDebtMax = 60.0;
constexpr double kDebtStart = 2.0;
constexpr double kFrameMs = 1000.0 / 59.8261;   // the DS frame (L26-FIX lag rule)
// [C-AKIS-2] the lag catch-up starts once lag_floor() sets were queued at this many consecutive polls (armed: one poll a
// frame, so ~100 ms)
constexpr int kLagHoldPolls = 6;
// [N-KENAR] the edge rule (header comment)
constexpr int kEdgeHits = 2;          // visible fills of the own input ...
constexpr double kEdgeWinS = 10.0;    // ... within this long, without an own stall
constexpr double kEdgeStep = 1.0;     // frames gained per step (two early frames at factor 2, five at 1.25)
constexpr double kEdgeSettleS = 0.5;  // after a step: the sets on their way still show the old state
constexpr int kEdgeSteps = 3;         // at most this many steps ...
constexpr double kEdgePerS = 60.0;    // ... per this long
constexpr double kEdgeSlack = 1.25;   // L - round trip, in frames: below it running early would only starve the station
// catch-up factor: 2 on Mac / PC, 1.25 on the Switch (design 2.3: 1.25x already gives the full benefit; the Switch's
// room frame is ~10.7 ms of 16.7). BLT2_LATE_CATCHUP overrides it (1 = off; tests).
#if defined(__SWITCH__)
constexpr double kCatchupDefault = 1.25;
#else
constexpr double kCatchupDefault = 2.0;
#endif

// L26-FIX option O1: catch-up without audio surplus. An early frame (period / factor) still produces a full frame of
// samples, so each one leaves (1 - 1/factor) of a frame more in the audio queue; the audio-depth trim of the frame pacer
// then slowed the timer until that audio had drained, which put the lag back. The pacer books that surplus, its trim
// does not count it, and drain_audio takes it out of the audio.
//
// L26-YASTIK-SES (3.5, rulings 223 / 224, docs/v35/L26-YASTIK-SES.md): L26-FIX took it out by time compression (a
// crossfaded cut in nearly every block, ~1700 per minute while catching up: heard as warble). Now the surplus leaves in
// FEW, SMALL skips (SkipPlanner): a cut of at most kSkipMax (40 ms), joined by a kSkipFade (2.9 ms) raised-cosine
// crossfade, placed at the quietest point of the newest audio (up to kSkipWindow held back for the search), at most one
// planned cut per kSkipSpacing (250 ms) and only once kSkipMax + kSkipSearch of surplus has built up (a smaller rest after
// kSkipResidualWait). A forced cut (no spacing, still at the quietest point of what is held) comes before the queue can
// reach the cap where drain_audio drops whole blocks. Every frame outside [cut start - fade, cut end) is passed on bit
// for bit. While audio is held back the device queue stays near its target (held <= surplus + kSkipHoldBelow) and never
// below kSkipLowFloor (the cut is then made with what is held); the pacer counts the held frames as queued.
constexpr uint32_t kSkipMax = 1309;            // 40 ms of the 32728 Hz output: the largest single cut
constexpr uint32_t kSkipMin = 327;             // 10 ms: a smaller rest of surplus is never cut
constexpr uint32_t kSkipFade = 96;             // the join's crossfade (2.9 ms)
constexpr uint32_t kSkipAlign = 64;            // a cut may be up to this much shorter for the best phase match at the join
constexpr uint32_t kSkipSearch = 655;          // 20 ms: a planned cut waits for kSkipMax + this much surplus (search room)
constexpr uint32_t kSkipWindow = 4096;         // at most this much is held back for the search (125 ms)
constexpr uint32_t kSkipSpacing = 8182;        // 250 ms of audio between two planned cuts
constexpr uint32_t kSkipResidualWait = 49092;  // 1.5 s: a rest below kSkipMax + kSkipSearch (>= kSkipMin) waits this long
constexpr uint32_t kSkipHoldBelow = 256;       // held may exceed the surplus by this much (search room for a small surplus)
constexpr uint32_t kSkipLowFloor = 1280;       // the device queue never waits below this for a search (the pacer's low-water
                                               // mark; SDL asks for 1024 frames per callback)
constexpr uint32_t kSkipCapGuard = 256;        // forced cut: the queue plus the next block would come this close to the cap
constexpr uint32_t kSkipStep = 16;             // the quiet-point search step (frames)
constexpr uint32_t kSkipEnergyFrames = 32728;  // "the surrounding second" for the cut's energy ratio
constexpr double kSkipQuietDb = -6.0;          // a cut at least this far below its surrounding second counts as quiet

struct SkipStats {
  uint64_t cuts = 0;         // cuts made
  uint64_t frames = 0;       // frames removed
  uint64_t forced = 0;       // cuts forced by the cap guard (no spacing)
  uint64_t quiet = 0;        // cuts whose energy is <= kSkipQuietDb against the surrounding second
  uint64_t low_flush = 0;    // planned cuts made early because the device queue ran low
  uint32_t max_cut = 0;      // largest cut (frames)
  uint32_t held_max = 0;     // most frames held back at once
  double db_sum = 0.0;       // sum over the cuts of 10 log10(cut energy / surrounding second energy)
  double db_max = -1e9;      // the loudest cut relative to its second
};

struct SkipCut {             // the last cut of a step (for the test dump / cut log)
  bool made = false;
  uint32_t out_pos = 0;      // where the join's crossfade starts, as an offset into the frames this step returned
  uint32_t len = 0;          // frames removed
  bool forced = false;
  double db = 0.0;
};

class SkipPlanner {
 public:
  // One SPU block in (n interleaved stereo frames); the frames to queue now are appended to `out`. Returns the frames cut.
  // surplus: the catch-up's surplus (frames); device: frames in the device queue now; target: its pace floor; cap: the
  // depth above which drain_audio drops a block.
  uint32_t step(const int16_t* s, uint32_t n, double surplus, uint32_t device, uint32_t target, uint32_t cap,
                std::vector<int16_t>& out, SkipCut* cut_out = nullptr) {
    if (cut_out) *cut_out = SkipCut{};
    h_.insert(h_.end(), s, s + 2 * size_t(n));
    double e = 0.0;
    for (uint32_t i = 0; i < 2 * n; ++i) e += double(s[i]) * double(s[i]);
    energy_push(e, n);
    since_ += n;
    const uint32_t held = this->held();
    st_.held_max = std::max(st_.held_max, held);
    const double sp = std::max(0.0, surplus);
    // the queue a block or a full cut away from the forced cut: hold a full cut's worth whatever the surplus books, so the
    // forced cut is a whole one at a quiet point instead of a few short ones (the queue is far above target then)
    const bool near_cap = uint64_t(device) + held + n + kSkipCapGuard + kSkipMax + kSkipFade > uint64_t(cap);
    const double room = near_cap ? std::max(sp, double(kSkipMax + kSkipFade + kSkipSearch)) : sp;
    const uint32_t hold_ok = uint32_t(std::min<double>(kSkipWindow, room + kSkipHoldBelow));
    // a large surplus keeps the newest hold_ok frames back even while the spacing runs, so a cut (planned or forced)
    // always has its full search window
    const bool big = sp >= double(kSkipMax + kSkipSearch);
    const bool want_hold = big || near_cap || (since_ >= kSkipResidualWait && sp >= double(kSkipMin));
    const bool planned = (big || (since_ >= kSkipResidualWait && sp >= double(kSkipMin))) && (since_ >= kSkipSpacing || !big);
    const bool forced = uint64_t(device) + held + n + kSkipCapGuard > uint64_t(cap);
    const bool low = device < std::min(kSkipLowFloor, target);
    uint32_t cut = 0;
    auto slide = [&] {   // the window slides: its oldest frames go out uncut
      if (held > hold_ok) {
        const size_t k = 2 * size_t(held - hold_ok);
        out.insert(out.end(), h_.begin(), h_.begin() + ptrdiff_t(k));
        h_.erase(h_.begin(), h_.begin() + ptrdiff_t(k));
        emitted_ += k / 2;
      }
    };
    if (forced || (planned && (held >= hold_ok || low))) {
      const uint32_t want = forced ? kSkipMax : std::min<uint32_t>(uint32_t(sp), kSkipMax);
      // a planned cut keeps kSkipSpacing of OUTPUT from the last one (the search window moves the join inside it)
      uint64_t pmin = kSkipFade;
      if (!forced && any_cut_ && last_join_ + kSkipSpacing > emitted_) pmin = kSkipFade + (last_join_ + kSkipSpacing - emitted_);
      cut = cut_at_quietest(want, forced, cut_out, uint32_t(std::min<uint64_t>(pmin, UINT32_MAX)));
      if (cut) {
        since_ = 0;
        any_cut_ = true;
        last_join_ = emitted_ + (cut_out ? cut_out->out_pos : last_pos_);
        if (low && !forced && held < hold_ok) ++st_.low_flush;
      } else if (!forced && !low) {
        slide();   // too close to the last cut yet: keep searching as the window moves
        return 0;
      }
    } else if (want_hold && !low) {
      slide();
      return 0;
    }
    out.insert(out.end(), h_.begin(), h_.end());
    emitted_ += h_.size() / 2;
    h_.clear();
    return cut;
  }
  uint32_t held() const { return uint32_t(h_.size() / 2); }
  void flush(std::vector<int16_t>& out) {   // everything held, uncut
    out.insert(out.end(), h_.begin(), h_.end());
    emitted_ += h_.size() / 2;
    h_.clear();
  }
  void clear() { *this = SkipPlanner{}; }   // the queue is gone (a reset or a lost device)
  void hold(const int16_t* s, uint32_t n) {   // tests: frames into the held buffer without a decision
    h_.insert(h_.end(), s, s + 2 * size_t(n));
    double e = 0.0;
    for (uint32_t i = 0; i < 2 * n; ++i) e += double(s[i]) * double(s[i]);
    energy_push(e, n);
  }
  const SkipStats& stats() const { return st_; }

  // Removes up to `want` frames from the held audio at its quietest point (exposed for the tests). 0: too short.
  // pmin: the earliest join (frames into the held audio, >= the fade).
  uint32_t cut_at_quietest(uint32_t want, bool forced, SkipCut* cut_out = nullptr, uint32_t pmin = kSkipFade) {
    constexpr uint32_t F = kSkipFade;
    const uint32_t n = held();
    pmin = std::max(pmin, F);
    if (n < pmin + 32 || want < 32) return 0;
    want = std::min(want, kSkipMax);
    const uint32_t c = std::min(want, n - pmin);
    if (c < 32) return 0;
    std::vector<double> P(size_t(n) + 1, 0.0);   // prefix energy per frame
    for (uint32_t f = 0; f < n; ++f) P[f + 1] = P[f] + double(h_[2 * f]) * h_[2 * f] + double(h_[2 * f + 1]) * h_[2 * f + 1];
    uint32_t best_p = pmin;
    double best = 1e300;
    for (uint32_t p = pmin;; p += kSkipStep) {
      const uint32_t q = std::min(p, n - c);
      const double ce = P[q + c] - P[q - F];
      if (ce < best - 1e-6) { best = ce; best_p = q; }
      if (q >= n - c) break;
    }
    const uint32_t p = best_p;
    // the cut length: of [c - A, c] the one whose two crossfade segments match best (a tie keeps the longer)
    auto at = [&](uint32_t f, int ch) { return double(h_[2 * f + uint32_t(ch)]); };
    const uint32_t A = std::min(kSkipAlign, c / 4);
    double ea = 0.0;
    for (uint32_t i = 0; i < F; ++i) ea += at(p - F + i, 0) * at(p - F + i, 0) + at(p - F + i, 1) * at(p - F + i, 1);
    uint32_t k = c;
    double kbest = -2.0;
    for (uint32_t kk = c + 1; kk-- > c - A;) {
      double x = 0.0, eb = 0.0;
      for (uint32_t i = 0; i < F; ++i) {
        const double l = at(p + kk - F + i, 0), r = at(p + kk - F + i, 1);
        x += at(p - F + i, 0) * l + at(p - F + i, 1) * r;
        eb += l * l + r * r;
      }
      const double sc = (ea > 0.0 && eb > 0.0) ? x / std::sqrt(ea * eb) : (ea == eb ? 1.0 : 0.0);
      if (sc > kbest + 1e-9) { kbest = sc; k = kk; }
    }
    const double cut_e = (P[p + k] - P[p - F]) / (2.0 * double(k + F));
    const double sec_e = e_frames_ ? e_sum_ / (2.0 * double(e_frames_)) : 0.0;
    const double db = 10.0 * std::log10((cut_e + 1.0) / (sec_e + 1.0));
    for (uint32_t i = 0; i < F; ++i) {
      const double w = 0.5 - 0.5 * std::cos(3.14159265358979323846 * (double(i) + 0.5) / double(F));
      for (int ch = 0; ch < 2; ++ch) {
        const double v = at(p - F + i, ch) * (1.0 - w) + at(p + k - F + i, ch) * w;
        h_[2 * (p - F + i) + uint32_t(ch)] = int16_t(std::clamp(std::lround(v), -32768L, 32767L));
      }
    }
    h_.erase(h_.begin() + 2 * ptrdiff_t(p), h_.begin() + 2 * ptrdiff_t(p + k));
    ++st_.cuts;
    st_.frames += k;
    if (forced) ++st_.forced;
    if (db <= kSkipQuietDb) ++st_.quiet;
    st_.max_cut = std::max(st_.max_cut, k);
    st_.db_sum += db;
    st_.db_max = std::max(st_.db_max, db);
    last_pos_ = p - F;
    if (cut_out) *cut_out = SkipCut{true, p - F, k, forced, db};
    return k;
  }

 private:
  void energy_push(double e, uint32_t n) {
    ering_[ehead_] = {e, n};
    ehead_ = (ehead_ + 1) % kRing;
    if (ecount_ < kRing) ++ecount_;
    e_sum_ = 0.0;
    e_frames_ = 0;
    for (int i = 0, j = (ehead_ + kRing - 1) % kRing; i < ecount_ && e_frames_ < kSkipEnergyFrames; ++i, j = (j + kRing - 1) % kRing) {
      e_sum_ += ering_[j].first;
      e_frames_ += ering_[j].second;
    }
  }
  static constexpr int kRing = 128;
  std::vector<int16_t> h_;
  uint32_t since_ = kSkipResidualWait;   // frames passed on since the last cut (the first one may come at once)
  uint64_t emitted_ = 0;                 // frames returned so far
  uint64_t last_join_ = 0;               // output frame where the last cut's join starts
  uint32_t last_pos_ = 0;
  bool any_cut_ = false;
  SkipStats st_;
  std::pair<double, uint32_t> ering_[kRing] = {};
  int ehead_ = 0, ecount_ = 0;
  double e_sum_ = 0.0;
  uint32_t e_frames_ = 0;
};

// L26-YASTIK-SES (B, ruling 215; L26F-1): the dynamic cushion. A late player whose catch-up drains his queue to the
// arrival edge stalls one frame whenever a set comes a little late (~400 one-frame stalls a minute on the L26 link). The
// cushion is the number of sets the catch-up leaves in hand (it runs early only while at least 1 + cushion sets are
// queued, and the lag rule's lag_q moves up by it), chosen from the measured jitter of set arrival on this station:
//   * J = the spread (p75 - p25) of the arrival offsets t_i - i * F of the last kJitN sets, taken in two halves and the
//     smaller half kept: a level shift (a room pause) or a burst of up to a quarter of a half window (a 60-150 ms outage
//     releasing its sets together) does not read as jitter, the spread of every set's arrival does;
//   * J >= kCushT1Ms: +1 set, J >= kCushT2Ms: +2 (the hard maximum); a rise is taken at once (fast attack: the window is
//     one second), a fall only after kCushReleaseS of J below kCushHyst times the level's threshold (slow release, no
//     flapping). The thresholds were chosen in the simulation (docs/v35/L26-YASTIK-SES.md): a calm or lightly noisy link
//     stays at 0 (its J is the poll quantum, one frame, 16.7 ms: kCushT1Ms * kCushHyst lies above it), the L26 link sits
//     mostly at +1, a harsher one at +2.
// Fed only while the tracker is armed (polled every frame); an on-time station (never armed) never uses it: its
// catchup() and lagging() are false as before. Pure pacing: nothing of it reaches the game, the input or the wire.
constexpr int kJitN = 60;                 // one second of sets
constexpr double kCushT1Ms = 22.0;        // +1 set from this spread on
constexpr double kCushT2Ms = 35.0;        // +2 sets
// [KUCUK-2, ruling 243] the optional levels of Gelişmiş "Yetişme payı: 4 kare": +3 from 50 ms, +4 from 65 ms (the same 15 ms step
// again; simulation in docs/v35/KUCUK-2.md: calm / noisy / L26 links hardly reach them, a harsh link sits at +2..+3, one worse still
// at +4). A device setting only: with the default maximum (kCushMax = 2) these two are never read.
constexpr double kCushT3Ms = 50.0;
constexpr double kCushT4Ms = 65.0;
constexpr double kCushHyst = 0.8;         // a level holds while J >= this x its threshold
constexpr double kCushReleaseS = 5.0;     // one level down after this long below it ([C-AKIS-2] P3: was 10 s, H-151)
constexpr int kCushMax = 2;                // the default maximum (today's behaviour)
constexpr int kCushMaxOptional = 4;        // [KUCUK-2] the highest maximum a player may choose in Gelişmiş
// the maximum in force for a stored / requested value: [KUCUK-3] one of the four choices 0, 1, 2, 4 (0 = the cushion never rises, 1 = at
// most +1); everything else is the default 2
constexpr int cushion_max_of(int setting) {
  return (setting == 0 || setting == 1 || setting == kCushMaxOptional) ? setting : kCushMax;
}
// The device setting (Settings::late_cushion_max): a process-wide value the host stores at start and whenever the player changes it (any thread:
// an atomic). Every Tracker reads it each poll unless a test pinned its own (set_cushion_max). Pacing only; the default 2 is today's behaviour.
inline std::atomic<int>& cushion_max_setting() {
  static std::atomic<int> v{kCushMax};
  return v;
}
inline void set_cushion_max_setting(int setting) { cushion_max_setting().store(cushion_max_of(setting), std::memory_order_relaxed); }

class Cushion {
 public:
  void reset() { *this = Cushion{}; }
  void arrival(double t_ms, long long i) {
    ring_[head_] = t_ms - double(i) * kFrameMs;
    head_ = (head_ + 1) % kJitN;
    if (n_ < kJitN) ++n_;
  }
  // `max_level`: the highest level in force (2 = the default; 4 with Gelişmiş's "4 kare", KUCUK-2; [KUCUK-3] 1 = only +1, 0 = the level
  // stays 0). With 2 every decision below is the one before KUCUK-2 (the two extra thresholds are not looked at).
  void update(double now_s, int max_level = kCushMax) {
    j_ = spread_ms();
    const double th[4] = {kCushT1Ms, kCushT2Ms, kCushT3Ms, kCushT4Ms};
    const int top = cushion_max_of(max_level);
    int want = 0, keep = 0;
    for (int i = 0; i < top; ++i) {
      if (j_ >= th[i]) want = i + 1;
      if (j_ >= th[i] * kCushHyst) keep = i + 1;
    }
    if (level_ > top) level_ = top;   // the maximum was lowered while a higher level was held
    if (want > level_) {
      level_ = std::min(want, top);
      calm_since_ = -1.0;
    } else if (keep < level_) {
      if (calm_since_ < 0.0) calm_since_ = now_s;
      else if (now_s - calm_since_ >= kCushReleaseS) {
        --level_;
        calm_since_ = now_s;
      }
    } else {
      calm_since_ = -1.0;
    }
  }
  int level() const { return level_; }
  double jitter_ms() const { return j_; }

 private:
  double half_spread(int from, int count) const {   // p75 - p25 of `count` offsets, oldest first from `from`
    double v[kJitN];
    for (int i = 0; i < count; ++i) v[i] = ring_[(head_ + kJitN - n_ + from + i) % kJitN];
    std::sort(v, v + count);
    const int lo = count / 4, hi = count - 1 - count / 4;
    return v[hi] - v[lo];
  }
  double spread_ms() const {
    if (n_ < kJitN / 2) return 0.0;
    if (n_ < kJitN) return half_spread(n_ - kJitN / 2, kJitN / 2);
    return std::min(half_spread(0, kJitN / 2), half_spread(kJitN / 2, kJitN / 2));
  }
  double ring_[kJitN] = {};
  int head_ = 0, n_ = 0;
  int level_ = 0;
  double calm_since_ = -1.0;
  double j_ = 0.0;
};

class Tracker {
 public:
  // A new DataSharing session (ds_epoch changed) starts from its own counters.
  void frame(double now_s, const LayerC& c) {
    if (c.ds_epoch < 0 || c.L <= 0) {
      in_session_ = false;
      return;
    }
    if (!in_session_ || c.ds_epoch != epoch_) {
      in_session_ = true;
      epoch_ = c.ds_epoch;
      base_ = c;
      prev_ = c;
      armed_ = false;
      debt_ = kDebtStart;
      last_sub_consumed_ = -1000000;
      last_bad_s_ = -1e9;
      substituted_ = 0;
      over_from_ = -1;
      lag_armed_ = false;
      cushion_.reset();   // [L26-YASTIK-SES]
      rx_fed_ = 0;
      lag_run_ = 0;   // [C-AKIS-2]
      lag_early_ = 0;
      edge_ = Edge{};   // [N-KENAR]
    }
    const bool fed = armed_;   // [L26-YASTIK-SES] the arrival clock: only while polled every frame (armed)
    L_ = c.L;
    const long long d_bad = c.own_lag_bad - prev_.own_lag_bad;
    const long long d_stall = c.stall_frames - prev_.stall_frames;
    consumed_ = c.sets_consumed - base_.sets_consumed;
    queued_ = std::max(0LL, (c.sets_rx - base_.sets_rx) - consumed_ - (c.sets_stale - base_.sets_stale) -
                                (c.sets_dropped_full - base_.sets_dropped_full));
    if (d_bad > 0) {
      armed_ = true;
      last_bad_s_ = now_s;
      last_sub_consumed_ = consumed_;
      substituted_ += d_bad;
    }
    if (d_stall > 0) debt_ = std::min(kDebtMax, debt_ + double(d_stall));
    // L26-FIX: arming by lag (header comment)
    if (queued_ > L_) {
      if (over_from_ < 0) over_from_ = consumed_;
      else if (!armed_ && consumed_ - over_from_ >= std::max(1LL, L_ / 2)) armed_ = lag_armed_ = true;   // [C-AKIS-2] was L + 1
    } else {
      over_from_ = -1;
    }
    // [L26-YASTIK-SES] the dynamic cushion (Cushion above): this poll's new sets, in session order
    const long long rx = c.sets_rx - base_.sets_rx;
    if (fed) {
      for (long long i = std::max(rx_fed_, rx - kJitN); i < rx; ++i) cushion_.arrival(now_s * 1000.0, i);
      cushion_.update(now_s, cushion_max());
    }
    rx_fed_ = rx;
    const int cu = cushion();
    lag_q_ = L_;
    min_q_ = std::clamp<long long>(1 + std::max(0, cu), 1, L_);
    lag_floor_ = L_ + 1;   // [C-AKIS-2] without an RTT sample: only a queue that lockstep cannot produce
    if (c.srtt_ms >= 0.0) {
      const long long q = (long long)std::floor(double(L_) - c.srtt_ms / kFrameMs) + 2 + cu;
      lag_q_ = std::clamp<long long>(q, 1, L_);
      lag_floor_ = std::clamp<long long>(q, min_q_, L_ + 1);
    }
    // [C-AKIS-2] consecutive polls with at least lag_floor() sets queued (the lag catch-up's hold)
    lag_run_ = (armed_ && queued_ >= lag_floor_) ? lag_run_ + 1 : 0;
    edge_poll(now_s, c.srtt_ms, d_bad > 0, d_stall > 0);   // [N-KENAR]
    prev_ = c;
  }

  bool in_session() const { return in_session_; }
  bool armed() const { return in_session_ && armed_; }
  bool icon(double now_s) const {
    if (!in_session_) return false;
    return now_s - last_bad_s_ < kIconHoldS || (armed_ && queued_ >= L_);
  }
  bool catchup() const { return debt_catchup() || lag_catchup() || edge_catchup(); }
  // the debt rule (B15 / L26-FIX): repays this station's own stalls (plus kDebtStart)
  bool debt_catchup() const {
    if (!armed() || debt_ <= 0.0 || queued_ < min_q_) return false;   // [L26-YASTIK-SES] min_q_ = 1 + cushion
    const bool recent = consumed_ <= last_sub_consumed_ + L_ + 2;
    return recent || queued_ >= L_ || queued_ >= lag_q_;
  }
  // [C-AKIS-2] P2, the lag rule without debt (header comment): lag_floor() sets queued at each of the last kLagHoldPolls
  // polls. One early frame consumes one set, so it never takes the queue below lag_floor() - 1.
  bool lag_catchup() const { return armed() && lag_run_ >= kLagHoldPolls && queued_ >= lag_floor_; }
  // [N-KENAR] the edge rule (header comment): a step is being taken, on a set that is already here
  bool edge_catchup() const { return armed() && edge_.credit > 0.0 && queued_ >= min_q_; }
  long long edge_steps() const { return edge_.steps; }   // steps taken in this session (tests)
  // the lag catch-up's threshold: lag_q before its clamp to L, kept within [min_q, L + 1]. An on-time station holds at most
  // floor(L - srtt / F) + 1 + cushion sets (lag rule above) and, in lockstep, never more than L: it never holds lag_floor()
  // sets. Below min_q never (no RTT budget left: the cushion is still kept); L + 1 without an RTT sample.
  long long lag_floor() const { return lag_floor_; }
  // L26-FIX: armed and at least lag_q sets queued (behind the room by the station's own RTT budget)
  bool lagging() const { return armed() && queued_ >= 1 && queued_ >= lag_q_; }
  bool lag_armed() const { return lag_armed_; }
  long long lag_q() const { return lag_q_; }
  // [L26-YASTIK-SES] the cushion in sets: the dynamic one (0..kCushMax), or the test knob BLT2_LATE_LAG_MARGIN when set
  // (it then shifts lag_q by m sets as in L26-FIX, and a positive m also keeps m sets in hand)
  void set_cushion_override(bool on, int m) { override_ = on; lag_margin_ = m; }
  // [KUCUK-2] the highest level of the dynamic cushion: the device setting (cushion_max_setting(), 2 default, 4 optional), or the value a test
  // pinned with set_cushion_max (the setting is then ignored)
  void set_cushion_max(int setting) { cush_max_ = cushion_max_of(setting), cush_max_pinned_ = true; }
  int cushion_max() const { return cush_max_pinned_ ? cush_max_ : cushion_max_of(cushion_max_setting().load(std::memory_order_relaxed)); }
  int cushion() const { return override_ ? lag_margin_ : cushion_.level(); }
  double jitter_ms() const { return cushion_.jitter_ms(); }
  long long min_q() const { return min_q_; }
  // The pacer ran one frame at period / factor.
  void took_early(double factor) {
    if (factor <= 1.0) return;
    if (!debt_catchup() && lag_catchup()) ++lag_early_;   // [C-AKIS-2] an early frame the debt rule alone would not have run
    debt_ = std::max(0.0, debt_ - (1.0 - 1.0 / factor));
    edge_.credit -= 1.0 - 1.0 / factor;   // [N-KENAR]
    if (edge_.credit < 1e-6) edge_.credit = 0.0;
  }
  long long lag_early() const { return lag_early_; }   // [C-AKIS-2] (tests)
  long long queued() const { return queued_; }
  long long substituted() const { return substituted_; }
  double debt() const { return debt_; }

 private:
  // [N-KENAR] the edge rule's state in one session
  struct Edge {
    double hit_s[kEdgeHits] = {};     // the last visible fills (ring)
    int hits = 0;                     // of them since the last own stall / uneven moment / step
    long long hit_consumed = -1000000;
    double step_s[kEdgeSteps] = {};   // the last steps (ring)
    long long steps = 0;
    double credit = 0.0;              // frames still to gain in the running step
  };
  void edge_poll(double now_s, double srtt_ms, bool bad, bool stalled) {
    Edge& e = edge_;
    const bool can = armed_ && srtt_ms >= 0.0 && double(L_) - srtt_ms / kFrameMs >= kEdgeSlack;
    if (!can || stalled || debt_ > 0.0 || cushion_.jitter_ms() >= kCushT1Ms) {
      e.hits = 0;
      e.credit = 0.0;
      return;
    }
    if (e.credit > 0.0 || (e.steps > 0 && now_s - e.step_s[(e.steps - 1) % kEdgeSteps] < kEdgeSettleS)) return;
    if (!bad || consumed_ < e.hit_consumed + L_ + 2) return;
    e.hit_consumed = consumed_;
    e.hit_s[e.hits % kEdgeHits] = now_s;
    if (++e.hits < kEdgeHits || now_s - e.hit_s[e.hits % kEdgeHits] > kEdgeWinS) return;   // the oldest of the last kEdgeHits
    if (e.steps >= kEdgeSteps && now_s - e.step_s[e.steps % kEdgeSteps] < kEdgePerS) return;
    e.step_s[e.steps % kEdgeSteps] = now_s;
    ++e.steps;
    e.credit = kEdgeStep;
    e.hits = 0;
  }
  bool in_session_ = false;
  bool armed_ = false;
  long long epoch_ = -1;
  LayerC base_, prev_;
  long long L_ = 0;
  long long consumed_ = 0;
  long long queued_ = 0;
  long long last_sub_consumed_ = -1000000;
  long long substituted_ = 0;
  double debt_ = kDebtStart;
  double last_bad_s_ = -1e9;
  long long over_from_ = -1;   // L26-FIX: consumed_ when queued_ > L was first seen in the current run of sightings
  bool lag_armed_ = false;
  long long lag_q_ = 0;
  int lag_margin_ = 0;
  bool override_ = false;     // [L26-YASTIK-SES]
  int cush_max_ = kCushMax;   // [KUCUK-2] (a test's pin)
  bool cush_max_pinned_ = false;
  Cushion cushion_;
  long long rx_fed_ = 0;
  long long min_q_ = 1;
  long long lag_floor_ = 1;   // [C-AKIS-2]
  long long lag_run_ = 0;     // [C-AKIS-2] consecutive polls at or above lag_floor()
  long long lag_early_ = 0;   // [C-AKIS-2] early frames of the lag rule alone in this session
  Edge edge_;                 // [N-KENAR]
};

}  // namespace blt2::session::netlate
