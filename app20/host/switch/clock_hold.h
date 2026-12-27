#pragma once

#include <cstdint>

namespace blt2::switch_host {

inline constexpr uint32_t kTargetPlayHz      = 1785000000u; // 1785 MHz
inline constexpr uint32_t kFallbackRestoreHz = 1020000000u; // 1020 MHz
inline constexpr uint64_t kReapplyCooldownMs = 200u;
// G06 fix F1: how many consecutive monitor samples (250 ms each) of a low battery voltage pause the re-apply.
inline constexpr uint32_t kLowPowerSustainSamples = 8u;   // 2 s

// psm's PsmBatteryVoltageState, mirrored so the policy builds and is tested on the host. Unknown = not read.
enum class BatteryVoltage : int {
    Unknown = -1,
    NeedsShutdown = 0,
    NeedsSleep = 1,
    NoPerformanceBoost = 2,   // "performance boost modes cannot be entered" (libnx psm.h)
    Normal = 3,
};

// Pure policy helpers (unit-tested on host and used on Switch):

// Returns read_start_hz if non-zero; otherwise falls back to 1020 MHz.
constexpr uint32_t choose_restore_hz(uint32_t read_start_hz) noexcept {
    return read_start_hz != 0u ? read_start_hz : kFallbackRestoreHz;
}

// G06 fix F1: the INITIAL 1785 MHz set at hold start is never gated by power. psm's "enough power supplied" is false in
// every handheld battery run (E10 r06: charger=0, enough_power=0 in all 1051 samples) while that run held 1785 MHz at
// 59.9 FPS; gating on it left the battery case at 1020 MHz (45-53 FPS, crackle). Only the periodic re-apply pauses,
// and only while the battery itself says boost clocks are not allowed (below), sustained for kLowPowerSustainSamples.
constexpr bool is_low_power_sample(BatteryVoltage v) noexcept {
    return v != BatteryVoltage::Unknown &&
           static_cast<int>(v) <= static_cast<int>(BatteryVoltage::NoPerformanceBoost);
}

// Consecutive low-power samples: +1 on a low sample (saturating), 0 on any other.
constexpr uint32_t next_low_power_run(uint32_t run, bool low_sample) noexcept {
    return low_sample ? (run < 0xFFFFu ? run + 1u : run) : 0u;
}

constexpr bool low_power_sustained(uint32_t run) noexcept {
    return run >= kLowPowerSustainSamples;
}

// Returns true iff the clock dropped below 97% of target_hz, no sustained low-power condition holds, and at least
// kReapplyCooldownMs has elapsed since the last re-apply.
// [3.5 CILA-SWPERF F12] in_focus (default true): out of focus (the HOME menu, the Capture overlay, a system applet) nothing is
// re-applied: the focus-loss hook has just given the clock back, and the monitor used to write the game's clock again within
// 250 ms, under the HOME menu. Focus regain sets the target by itself (the hook).
constexpr bool should_reapply_clock(uint32_t current_hz,
                                    uint32_t target_hz,
                                    bool low_power_is_sustained,
                                    uint64_t since_last_reapply_ms,
                                    bool in_focus = true) noexcept {
    if (!in_focus) {
        return false;
    }
    if (low_power_is_sustained) {
        return false;
    }
    if (target_hz == 0u || current_hz == 0u) {
        return false;
    }
    if (since_last_reapply_ms < kReapplyCooldownMs) {
        return false;
    }
    return static_cast<uint64_t>(current_hz) * 100ull <
           static_cast<uint64_t>(target_hz) * 97ull;
}

// [3.5 CILA-SWPERF F12] clock contention: the monitor re-applies the target whenever the clock reads under 97 % of it. A
// second clock manager (sys-clk, a homebrew overlay) that keeps writing its own value makes those re-applies come again and
// again; one that sets the clock ABOVE the target is never noticed (nothing is under 97 %). This only DETECTS the first
// kind (a log line and a counter, no back-off: the design needs a console trial with sys-clk, see docs/v35/CILA-SWPERF.md).
// kContentionReapplies re-applies inside kContentionWindowMs is an episode; one episode is reported once, and a new one
// can start only after the window has run empty (no re-apply for kContentionWindowMs). Pure arithmetic, host-tested.
inline constexpr uint32_t kContentionReapplies = 6u;
inline constexpr uint64_t kContentionWindowMs = 10000u;

class ReapplyChurn {
 public:
    // A re-apply happened at now_ms (monotonic, non-decreasing). True exactly when this one starts a new episode.
    bool note(uint64_t now_ms) noexcept {
        if (n_ != 0u) {
            const uint64_t last = t_[(head_ + kContentionReapplies - 1u) % kContentionReapplies];
            if (now_ms >= last && now_ms - last >= kContentionWindowMs) reported_ = false;   // the window ran empty
        }
        t_[head_] = now_ms;
        head_ = (head_ + 1u) % kContentionReapplies;
        if (n_ < kContentionReapplies) ++n_;
        if (reported_ || n_ < kContentionReapplies) return false;
        const uint64_t oldest = t_[head_];   // the slot the next note overwrites: the oldest of the last kContentionReapplies
        if (now_ms < oldest || now_ms - oldest > kContentionWindowMs) return false;
        reported_ = true;
        return true;
    }
    void reset() noexcept { n_ = 0u; head_ = 0u; reported_ = false; }

 private:
    uint64_t t_[kContentionReapplies] = {};
    uint32_t n_ = 0u, head_ = 0u;
    bool reported_ = false;
};

const char* battery_voltage_name(BatteryVoltage v) noexcept;

// v3.1 SW-1200 (owner rulings 96/97: 1224 and 1428 MHz besides 1785): the CPU steps clkrst/pcv report
// (GetPossibleClockRates, read once at init and logged). A target that is a listed discrete step is used as it is; one
// that is not goes UP to the next listed step (so the monitor's 97 % re-apply never chases a rate the system rounds
// down); none above it, a range list, an empty or implausible list (no step of 1020 MHz or more): the target unchanged.
// Never lowers a target.
inline constexpr int kMaxCpuSteps = 64;
constexpr uint32_t snap_to_listed_hz(uint32_t target_hz, const uint32_t* rates, int count, bool discrete) noexcept {
    if (!discrete || rates == nullptr || count <= 0 || target_hz == 0u) {
        return target_hz;
    }
    bool plausible = false;
    uint32_t above = 0u;
    for (int i = 0; i < count && i < kMaxCpuSteps; ++i) {
        const uint32_t r = rates[i];
        if (r == target_hz) {
            return target_hz;
        }
        if (r >= 1020000000u) {
            plausible = true;
        }
        if (r > target_hz && (above == 0u || r < above)) {
            above = r;
        }
    }
    return (plausible && above != 0u) ? above : target_hz;
}

// ── [v3.1 GPU] (docs/v31/w1_GPU.md; PLAN 8.1 rulings 91 (1) and 98): the GPU clock next to the CPU hold ──
// The play policy (which filter, which mode, which knob) is gpu_policy.h; here are the hardware rules ClockHold enforces
// whatever it is asked. Erista GPU steps: 76.8 153.6 230.4 307.2 384 460.8 537.6 614.4 691.2 768 844.8 921.6 MHz (Mariko
// lists more above 921.6); the console logs its own list at launch ("[blt2][switch][gpu] gpu steps ...").
inline constexpr uint32_t kGpuMaxHz = 921600000u;              // never above the official maximum (owner, ruling 91)
inline constexpr uint32_t kGpuHandheldDefaultHz = 384000000u;  // the system's handheld GPU clock (the restore fallback)
inline constexpr uint32_t kGpuHandheldStockMaxHz = 460800000u; // the highest official handheld GPU clock
inline constexpr uint32_t kGpuDockedStockHz = 768000000u;      // [v3.1 XBRZPERF] the system's docked GPU clock
inline constexpr int kMaxGpuSteps = 32;

// A GPU target as ClockHold sets it: capped at kGpuMaxHz; a listed discrete step as it is; one that is not goes up to the
// next listed step at or under the cap, else down to the highest listed one under it; no list, a range list or an
// implausible one (no step of 384 MHz or more): the capped target. 0 stays 0 (no target).
constexpr uint32_t snap_gpu_hz(uint32_t target_hz, const uint32_t* rates, int count, bool discrete) noexcept {
    if (target_hz == 0u) {
        return 0u;
    }
    if (target_hz > kGpuMaxHz) {
        target_hz = kGpuMaxHz;
    }
    if (!discrete || rates == nullptr || count <= 0) {
        return target_hz;
    }
    bool plausible = false;
    uint32_t above = 0u, below = 0u;
    for (int i = 0; i < count && i < kMaxGpuSteps; ++i) {
        const uint32_t r = rates[i];
        if (r == target_hz) {
            return target_hz;
        }
        if (r >= kGpuHandheldDefaultHz) {
            plausible = true;
        }
        if (r > target_hz && r <= kGpuMaxHz && (above == 0u || r < above)) {
            above = r;
        }
        if (r < target_hz && r > below) {
            below = r;
        }
    }
    if (!plausible) {
        return target_hz;
    }
    return above != 0u ? above : (below != 0u ? below : target_hz);
}

// The GPU clock a GPU hold gives back when it ends. Docked now: 0 = set nothing (the system's docked clock applies; the
// system sets it at every dock change). Handheld: the clock read when the hold began, when that read was in handheld and
// is a stock handheld clock (0 < hz <= 460.8 MHz; a read just after an undock can still show the docked 768), else
// kGpuHandheldDefaultHz.
// [v3.1 XBRZPERF] Docked with a target above the docked clock (the "gpu921dock" test boost): the docked clock read when the
// hold began (docked, 460.8 < hz <= 768 MHz), else kGpuDockedStockHz. Nothing set would leave the boost until the next
// dock change. target_hz = the hold's target when it ends (0 / omitted: the rules above).
constexpr uint32_t choose_gpu_restore_hz(uint32_t start_read_hz, bool start_docked, bool now_docked,
                                         uint32_t target_hz = 0u) noexcept {
    if (now_docked) {
        if (target_hz > kGpuDockedStockHz) {
            return (start_docked && start_read_hz > kGpuHandheldStockMaxHz && start_read_hz <= kGpuDockedStockHz)
                       ? start_read_hz
                       : kGpuDockedStockHz;
        }
        return 0u;
    }
    if (!start_docked && start_read_hz != 0u && start_read_hz <= kGpuHandheldStockMaxHz) {
        return start_read_hz;
    }
    return kGpuHandheldDefaultHz;
}

// The GPU boost is entered and re-applied only while the battery allows boost clocks: any sample of "no performance
// boost" (or worse) pauses it (stricter than the CPU's sustained rule; Unknown = allowed, as the CPU's).
constexpr bool gpu_boost_allowed(BatteryVoltage v) noexcept {
    return !is_low_power_sample(v);
}

class ClockHold {
public:
    static ClockHold& instance() noexcept;

    // Initializes clkrst/pcv + psm services and registers the HOME menu
    // AppletHookType_OnExitRequest hook and atexit fallback.
    void init() noexcept;

    // Starts holding target_hz during play. Safe to call repeatedly; only
    // transitions when not already holding.
    void start(uint32_t target_hz = kTargetPlayHz) noexcept;

    // v3.1 SW-1200 (sw1200_policy.h): while holding, move the held clock to target_hz at once, down or up (start()
    // does nothing while holding and the monitor only raises). The monitor's re-apply and the focus hook then use the
    // new target. Not holding: nothing (the next start() names its own target). Returns true when the clock was set.
    bool set_target(uint32_t target_hz) noexcept;

    // Stops holding and restores the starting CPU clock (or 1020 MHz if the
    // start-up read returned 0). Safe to call repeatedly. [v3.1 CILA2-SW] SW12-T1: it wakes the monitor's 250 ms wait
    // (a libnx UEvent) and joins it, so it waits for at most the monitor's current sample, not for its sleep.
    void stop() noexcept;

    // Restores clock if holding, unhooks applet callback, and closes services.
    void shutdown() noexcept;

    bool is_holding() const noexcept;
    uint32_t target_hz() const noexcept;
    uint32_t start_hz() const noexcept;
    uint32_t restore_hz() const noexcept;
    uint32_t reapply_count() const noexcept;
    uint32_t contention_episodes() const noexcept;   // [3.5 CILA-SWPERF F12] ReapplyChurn episodes of the CPU clock since the hold began
    uint32_t read_cpu_hz() const noexcept;
    bool read_enough_power() const noexcept;
    BatteryVoltage read_battery_voltage() const noexcept;
    // v3.1 SW-1200: the CPU steps read at init (0 when the list could not be read) and whether hz is one of them
    int cpu_step_count() const noexcept;
    bool cpu_step_listed(uint32_t hz) const noexcept;

    // [v3.1 GPU] the GPU clock while the CPU hold runs (gpu_policy.h decides the target). hz = 0 ends the GPU hold: the
    // GPU clock goes back (choose_gpu_restore_hz: the start clock in handheld, nothing docked). hz > 0: capped and snapped
    // (snap_gpu_hz); the first target of a hold reads the start clock; set at once unless the battery says no boost
    // (gpu_boost_allowed: the monitor sets it once the battery allows). The monitor re-applies it like the CPU's (97 %,
    // 200 ms, battery gate); stop(), shutdown(), the exit request and a focus loss give the GPU clock back, focus regain
    // sets the target again. Not holding the CPU: nothing (returns false). Every change logs "[blt2][switch][gpu] ...".
    // Returns true when a GPU clock was set.
    bool set_gpu_target(uint32_t hz) noexcept;
    uint32_t gpu_target_hz() const noexcept;      // the GPU hold's target (0 = none: the system's GPU clock)
    uint32_t gpu_asked_hz() const noexcept;       // ... as set_gpu_target was asked (before the cap and the snap)
    uint32_t gpu_start_hz() const noexcept;       // the GPU clock read when the GPU hold began (0 = none / unknown)
    uint32_t gpu_reapply_count() const noexcept;  // the monitor's GPU re-applies in this hold
    uint32_t read_gpu_hz() const noexcept;        // the GPU clock now (0 = unknown)
    uint32_t read_emc_hz() const noexcept;        // the memory clock now, read only (0 = unknown)
    int gpu_step_count() const noexcept;
    bool gpu_step_listed(uint32_t hz) const noexcept;
    bool read_docked() const noexcept;            // the operation mode is Console (the dock)
    int read_battery_percent() const noexcept;    // psm's charge percentage (-1 = unknown)
    int read_charger() const noexcept;            // psm's PsmChargerType (0 none, 1 enough power, 2 low power, 3 not
                                                  // supported; -1 = unknown)

private:
    ClockHold() = default;
    ~ClockHold() = default;
    ClockHold(const ClockHold&) = delete;
    ClockHold& operator=(const ClockHold&) = delete;
};

#ifndef __SWITCH__
// Host unit tests only: what the stubbed power reads return, and how often the clock was set (G06 fix F1 test).
namespace testing {
void set_host_power(bool enough_power, BatteryVoltage voltage) noexcept;
uint32_t host_set_calls() noexcept;
uint32_t host_last_set_hz() noexcept;
// v3.1 SW-1200: the CPU step list the host stub reports (count 0 = none: no snapping), read by the next init()
void set_host_cpu_steps(const uint32_t* rates, int count, bool discrete) noexcept;
// [v3.1 GPU] the host stub's GPU: the clock the system has (a set changes it; set_host_gpu_hz models the system changing
// it, e.g. a dock), the operation mode, the GPU step list (read by the next init()), the GPU sets so far
void set_host_gpu_hz(uint32_t hz) noexcept;
void set_host_docked(bool docked) noexcept;
void set_host_gpu_steps(const uint32_t* rates, int count, bool discrete) noexcept;
uint32_t host_gpu_set_calls() noexcept;
uint32_t host_gpu_last_set_hz() noexcept;
uint32_t host_gpu_hz() noexcept;
}  // namespace testing
#endif

} // namespace blt2::switch_host
