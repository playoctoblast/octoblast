// ps4/src/ps4_room_meter.h -- 3.5 PS4-10: the numbers of DUR-4 (V31_PS4_PLAN.md section 6, STOP-4) from a room match on the console.
//
// The console sessions S4/S5 read, for the PS4 in a room: emulation p90 <= 14 ms, >= 59.5 FPS, no REJECT 4, no desync, the room does
// not slow down. The unattended measurement (ps4_auto.h) covers Tek Oyunculu only and takes the pad away; a room is played by people.
// So the PS4 program meters every ROOM session (RoomHost / RoomClient) itself and writes one plain line to ps4_host.log every 10 s
// and one summary line when the session ends (never to klog: one klog line costs ~7 ms). Two views of the emulation time:
//   * "step": the session step's time divided by the DS frames it emulated (a step that emulated none is not a sample). The step
//     may also hold a pacing wait, so its p90 is an UPPER BOUND of the emulation p90;
//   * "core": the session's own per-second emulation numbers (SessionStats::emu_ms_avg / emu_ms_p99, RunSlice only), one sample
//     per second; their worst p99 bounds the emulation p90 from above as well (p90 <= p99).
// DUR-4's p90 <= 14 ms holds when either bound is <= 14 ms. FPS = DS frames per wall second over the window.
// Header-only and free of SDL/libkernel, so ps4/tests/room_meter_test.cpp runs it on the Mac.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace blt2::ps4meter {

class RoomMeter {
public:
    static constexpr double kWindowS = 10.0;
    static constexpr double kBucketMs = 0.1;   // whole-session histogram: 0.1 ms buckets up to 100 ms (the last holds the rest)
    static constexpr int kBuckets = 1000;

    void begin(double now, uint64_t frames, uint32_t underruns) {
        on_ = true;
        t0_ = tw_ = now;
        f0_ = fw_ = frames;
        u0_ = uw_ = underruns;
        win_.clear();
        hist_.fill(0);
        n_ = 0;
        windows_ = 0;
        min_fps_ = 1e9;
        slow_windows_ = 0;
        core_p99_.clear();
        core_win_max_ = 0;
        core_avg_sum_ = 0;
        last_core_ = -1;
    }
    bool on() const { return on_; }
    // one session step: its time in ms and the DS frames it emulated
    // `core_avg` / `core_p99`: the session's emu_ms_avg / emu_ms_p99 now (a new value once a second)
    void step(double ms, uint64_t ds_frames, double core_avg = -1, double core_p99 = -1) {
        if (!on_) return;
        if (core_p99 >= 0 && core_p99 != last_core_) {
            last_core_ = core_p99;
            core_p99_.push_back(core_p99);
            core_avg_sum_ += std::max(0.0, core_avg);
            core_win_max_ = std::max(core_win_max_, core_p99);
        }
        if (ds_frames == 0) return;
        const double per = ms / double(ds_frames);
        for (uint64_t i = 0; i < ds_frames && i < 8; ++i) {
            win_.push_back(per);
            const int b = std::min(kBuckets - 1, std::max(0, int(per / kBucketMs)));
            ++hist_[size_t(b)];
            ++n_;
        }
    }
    bool due(double now) const { return on_ && now - tw_ >= kWindowS; }
    // the window line; `stats` = L, rtt, reject, relay state, the session's own timer ratio (text the host prepares)
    std::string window_line(double now, uint64_t frames, uint32_t underruns, const std::string& stats) {
        const double dt = std::max(1e-6, now - tw_);
        const double fps = double(frames - fw_) / dt;
        std::vector<double> v = win_;
        char b[600];
        std::snprintf(b, sizeof b, "room meter: %.1f s, %.2f FPS, step ms/DS frame p50 %.2f p90 %.2f p99 %.2f max %.2f (%zu frames), "
                                   "core p99 worst second %.2f, underruns +%u; %s", dt, fps, pct(v, 0.50), pct(v, 0.90), pct(v, 0.99),
                      v.empty() ? 0.0 : *std::max_element(v.begin(), v.end()), v.size(), core_win_max_, underruns - uw_, stats.c_str());
        core_win_max_ = 0;
        ++windows_;
        if (fps < min_fps_) min_fps_ = fps;
        if (fps < 59.5) ++slow_windows_;
        tw_ = now;
        fw_ = frames;
        uw_ = underruns;
        win_.clear();
        return b;
    }
    // the session's whole room time; DUR-4 says PASS only on its own two numbers (p90 <= 14 ms, FPS >= 59.5): REJECT, desync and
    // "the room slows" are read from the other lines and stations
    std::string summary_line(double now, uint64_t frames, uint32_t underruns, const std::string& stats) {
        const double dt = std::max(1e-6, now - t0_);
        const double fps = double(frames - f0_) / dt;
        const double p90 = hist_pct(0.90);
        std::vector<double> cp = core_p99_;
        const double core_worst = cp.empty() ? -1.0 : *std::max_element(cp.begin(), cp.end());
        const double core_p90_of_p99 = pct(cp, 0.90);
        const double core_avg = cp.empty() ? -1.0 : core_avg_sum_ / double(cp.size());
        const bool p90_ok = p90 <= 14.0 || (core_worst >= 0 && core_worst <= 14.0);
        char b[700];
        std::snprintf(b, sizeof b, "room meter SUMMARY: %.1f s, %llu DS frames, %.2f FPS (lowest 10 s window %.2f, %d of %d windows below 59.5), "
                                   "step ms/DS frame p50 %.2f p90 %.2f p99 %.2f (upper bounds), core avg %.2f, core p99 per second: p90 %.2f worst %.2f "
                                   "(%zu s), underruns +%u; DUR-4 own numbers %s (emulation p90 <= 14 ms by either bound, FPS >= 59.5); %s",
                      dt, (unsigned long long)(frames - f0_), fps, windows_ ? min_fps_ : fps, slow_windows_, windows_, hist_pct(0.50), p90,
                      hist_pct(0.99), core_avg, core_p90_of_p99, core_worst, cp.size(), underruns - u0_, (p90_ok && fps >= 59.5) ? "PASS" : "FAIL",
                      stats.c_str());
        on_ = false;
        return b;
    }

private:
    static double pct(std::vector<double>& v, double q) {
        if (v.empty()) return 0.0;
        const size_t k = std::min(v.size() - 1, size_t(q * double(v.size() - 1) + 0.5));
        std::nth_element(v.begin(), v.begin() + long(k), v.end());
        return v[k];
    }
    double hist_pct(double q) const {
        if (n_ == 0) return 0.0;
        const uint64_t want = uint64_t(q * double(n_ - 1)) + 1;
        uint64_t seen = 0;
        for (int i = 0; i < kBuckets; ++i) {
            seen += hist_[size_t(i)];
            if (seen >= want) return (i + 1) * kBucketMs;   // the bucket's upper edge: never better than measured
        }
        return kBuckets * kBucketMs;
    }
    bool on_ = false;
    double t0_ = 0, tw_ = 0;
    uint64_t f0_ = 0, fw_ = 0;
    uint32_t u0_ = 0, uw_ = 0;
    std::vector<double> win_;
    std::array<uint64_t, kBuckets> hist_{};
    uint64_t n_ = 0;
    int windows_ = 0, slow_windows_ = 0;
    double min_fps_ = 1e9;
    std::vector<double> core_p99_;
    double core_win_max_ = 0, core_avg_sum_ = 0, last_core_ = -1;
};

}  // namespace blt2::ps4meter
