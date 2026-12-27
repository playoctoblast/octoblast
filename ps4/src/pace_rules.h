// ps4/src/pace_rules.h -- PS4-8 round 8 (docs/v35/PS4-8.md 0g): the pacing verdict and the present pacer, header-only so
// that main_ps4.cpp / ps4_auto.cpp (the console) and ps4/tests/audio_meter_test.cpp (the virtual-clock model) run the SAME
// code. ps4/tools/pacing_model.py `verdict` implements the same rule for any frames.csv.
#pragma once

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace blt2::ps4 {

constexpr double kDsPeriodUs = 1e6 * 560190.0 / 33513982.0;   // one DS frame, 16,715 us (59.8261 Hz)
constexpr double kDsRateHz = 33513982.0 / 560190.0;

// The pacing verdict of a run (round 7, rule of the longest run changed in round 8 for REV-R7-STALL-RUN).
// irregular = a presentation interval outside 16.715 ms +- 4 ms; late = over 25 ms.
// A STALL RUN = a run of consecutive irregular intervals that starts with ONE long interval (> 16.715 + 4 ms: the stall)
// followed only by short ones (< 16.715 - 4 ms: the frames catching up), at most kStallRecoveryMax of them. A stall run is
// counted in `stalls` and is not a run for the longest-run rule; every other run is.
// PASS: irregular <= 1 % of the intervals, late <= 0.1 %, stalls <= 0.1 %, longest other run <= 4.
struct PacingVerdict {
    bool pass = false;
    uint64_t intervals = 0, irregular = 0, late = 0, longest_run = 0, stalls = 0;
    std::string line;        // "PACING PASS: ..." / "PACING FAIL: ..."
};
constexpr uint64_t kStallRecoveryMax = 12;

inline PacingVerdict pacing_verdict(const std::vector<uint32_t>& iv) {
    constexpr double kTolUs = 4000.0;
    PacingVerdict v;
    v.intervals = iv.size();
    auto irr = [&](uint32_t x) { return std::fabs(double(x) - kDsPeriodUs) > kTolUs; };
    size_t i = 0;
    while (i < iv.size()) {
        if (iv[i] > 25000) ++v.late;
        if (!irr(iv[i])) { ++i; continue; }
        size_t j = i;   // the run [i, j)
        while (j < iv.size() && irr(iv[j])) {
            if (j > i && iv[j] > 25000) ++v.late;
            ++j;
        }
        v.irregular += j - i;
        bool stall = double(iv[i]) > kDsPeriodUs + kTolUs && j - i - 1 <= kStallRecoveryMax;
        for (size_t k = i + 1; stall && k < j; ++k) stall = double(iv[k]) < kDsPeriodUs - kTolUs;
        if (stall) ++v.stalls;
        else v.longest_run = std::max<uint64_t>(v.longest_run, j - i);
        i = j;
    }
    const uint64_t max_irr = v.intervals / 100, max_late = v.intervals / 1000, max_stalls = v.intervals / 1000, max_run = 4;
    v.pass = v.intervals > 0 && v.irregular <= max_irr && v.late <= max_late && v.stalls <= max_stalls && v.longest_run <= max_run;
    char b[480];
    std::snprintf(b, sizeof b,
                  "PACING %s: intervals %" PRIu64 ", outside 16.7+-4 ms %" PRIu64 " (%.2f %%, max %" PRIu64 " = 1 %%), late_over_25ms %"
                  PRIu64 " (max %" PRIu64 " = 0.1 %%), stalls %" PRIu64 " (one long interval + <= %" PRIu64 " short ones; max %" PRIu64
                  " = 0.1 %%), longest other irregular run %" PRIu64 " (max %" PRIu64 ")",
                  v.pass ? "PASS" : "FAIL", v.intervals, v.irregular, v.intervals ? 100.0 * double(v.irregular) / double(v.intervals) : 0.0,
                  max_irr, v.late, max_late, v.stalls, kStallRecoveryMax, max_stalls, v.longest_run, max_run);
    v.line = b;
    return v;
}

// The present pacer (round 8; replaces round 7's "14 ms after the frame start"). The session starts a frame when its pacing
// wait ends; on the console that wait polls on a 2 ms sleep grid (0107 pause intervals: 15.9 / 17.9 ms), so frame starts
// carry up to 2 ms of jitter. The pacer presents each frame at a target that follows start + kHoldS through a slow
// phase-locked step (gain 1/8), so the presents keep the DS period instead of the start jitter. Clamped to
// [start + kMinS, start + kMaxS] (the next frame must start in time; the values were chosen on the model of
// ps4/tests/audio_meter_test.cpp: the measured 2 ms grid passes with any value from 10 to 13 ms, 12.5 ms also keeps a 4 ms
// grid and 1.5 ms of extra wake-up delay under 1 % irregular); a frame whose work ends after its target presents at once.
// After a frame that did not wait for its pacer (the session is behind: a stall is being caught up) the target is
// start + kCatchUpS and the lock restarts. All times in seconds.
struct PresentPacer {
    static constexpr double kHoldS = 0.014, kMinS = 0.0125, kMaxS = 0.0155, kGain = 0.125, kResetS = 0.004;
    static constexpr double kCatchUpS = 0.013;   // behind: frames 13 ms apart, inside 16.7 - 4 ms (3.7 ms made up per frame)
    double last = -1.0;   // the previous target, < 0 = none
    double target(double frame_start, bool behind) {
        const double want = frame_start + kHoldS;
        double t;
        if (behind) {
            t = frame_start + kCatchUpS;
            last = -1.0;
            return t;
        }
        if (last < 0.0) {
            t = want;
        } else {
            const double pred = last + kDsPeriodUs * 1e-6, err = want - pred;
            t = std::fabs(err) > kResetS ? want : pred + kGain * err;
        }
        t = std::clamp(t, frame_start + kMinS, frame_start + kMaxS);
        last = t;
        return t;
    }
    void reset() { last = -1.0; }
};

}  // namespace blt2::ps4
