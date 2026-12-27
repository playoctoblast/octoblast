#include "clock_hold.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace blt2::switch_host {
namespace {

#ifdef __SWITCH__
uint64_t monotonic_ms() noexcept {
    using namespace std::chrono;
    return static_cast<uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}
#endif

struct ClockHoldState {
    std::mutex mu;
    std::atomic<bool> inited{false};
    std::atomic<bool> holding{false};
    std::atomic<bool> exit_requested{false};
    std::atomic<bool> monitor_stop{false};
    std::atomic<uint32_t> target_hz{kTargetPlayHz};
    std::atomic<uint32_t> start_hz{0u};
    std::atomic<uint32_t> restore_hz{kFallbackRestoreHz};
    std::atomic<uint32_t> reapply_count{0u};
    std::atomic<uint32_t> contention_episodes{0u};   // [3.5 CILA-SWPERF F12] (monitor writes, host reads)
    std::atomic<bool> in_focus{true};                // [3.5 CILA-SWPERF F12] the applet focus (the hook writes it, the monitor reads)
    std::atomic<uint32_t> low_power_run{0u};   // G06 fix F1: consecutive low battery-voltage samples (monitor)
    // v3.1 SW-1200: the CPU steps GetPossibleClockRates reported at init (written once under mu before any start)
    uint32_t steps[kMaxCpuSteps] = {};
    int step_count = 0;
    bool steps_discrete = false;
    // [v3.1 GPU] the GPU hold. gpu_mu serialises every GPU set / re-apply / restore (set_gpu_target, the monitor thread,
    // the applet hook), so a re-apply can never land after the restore that ended the hold.
    std::mutex gpu_mu;
    std::atomic<uint32_t> gpu_target_hz{0u};      // 0 = no GPU hold (the system's GPU clock)
    std::atomic<uint32_t> gpu_asked_hz{0u};       // what set_gpu_target was asked (the host compares with it)
    std::atomic<uint32_t> gpu_start_hz{0u};       // read when the GPU hold began
    std::atomic<bool> gpu_start_docked{false};
    std::atomic<uint32_t> gpu_reapply_count{0u};
    uint32_t gpu_steps[kMaxGpuSteps] = {};        // GetPossibleClockRates of the GPU at init (written once under mu)
    int gpu_step_count = 0;
    bool gpu_steps_discrete = false;

#ifdef __SWITCH__
    bool use_clkrst = false;
    bool clkrst_ok = false;
    bool pcv_ok = false;
    bool psm_ok = false;
    bool hook_registered = false;
    bool monitor_running = false;
    bool gpu_ok = false;   // [v3.1 GPU] clkrst GPU session (8.0.0+) or pcv
    bool emc_ok = false;   // [v3.1 GPU] clkrst EMC session or pcv: the memory clock, read only (the log)
    ClkrstSession cpu_sess{};
    ClkrstSession gpu_sess{};
    ClkrstSession emc_sess{};
    AppletHookCookie hook_cookie{};
    Thread monitor_thread{};
    // [v3.1 CILA2-SW] SW12-T1 / CHK-1: the monitor's 250 ms wait; stop() signals it, so ending a hold (a session end, the
    // end of a filter check outside a session) no longer blocks the main thread for up to 250 ms. Auto-clear: only
    // stop() signals, so every other wait still runs its full 250 ms (the monitor's cadence is unchanged).
    UEvent monitor_wake{};
#endif
};

ClockHoldState& state() noexcept {
    static ClockHoldState s;
    return s;
}

#ifndef __SWITCH__
// host unit tests: the stubbed power reads and the clock sets
std::atomic<bool> g_host_enough_power{true};
std::atomic<int> g_host_voltage{static_cast<int>(BatteryVoltage::Normal)};
std::atomic<uint32_t> g_host_set_calls{0u};
std::atomic<uint32_t> g_host_last_set_hz{0u};
uint32_t g_host_steps[kMaxCpuSteps] = {};
int g_host_step_count = 0;
bool g_host_steps_discrete = false;
// [v3.1 GPU] the stubbed GPU (the system's clock, changed by a set) and the operation mode
std::atomic<uint32_t> g_host_gpu_hz{kGpuHandheldDefaultHz};
std::atomic<bool> g_host_docked{false};
std::atomic<uint32_t> g_host_gpu_set_calls{0u};
std::atomic<uint32_t> g_host_gpu_last_set_hz{0u};
uint32_t g_host_gpu_steps[kMaxGpuSteps] = {};
int g_host_gpu_step_count = 0;
bool g_host_gpu_steps_discrete = false;
#endif

// [v3.1 GPU] "768", "921.6", "?" (0): a clock for the log
struct MhzText {
    char s[16];
};
MhzText mhz_text(uint32_t hz) noexcept {
    MhzText t{};
    if (hz == 0u) {
        std::snprintf(t.s, sizeof t.s, "?");
    } else if (hz % 1000000u == 0u) {
        std::snprintf(t.s, sizeof t.s, "%u", hz / 1000000u);
    } else {
        std::snprintf(t.s, sizeof t.s, "%u.%u", hz / 1000000u, (hz / 100000u) % 10u);
    }
    return t;
}

// v3.1 SW-1200: the CPU steps the system reports (clkrst on 8.0.0+, pcv before), into s.steps; logged once
void read_cpu_steps(ClockHoldState& s) noexcept {
    s.step_count = 0;
    s.steps_discrete = false;
#ifdef __SWITCH__
    s32 n = 0;
    PcvClockRatesListType type = PcvClockRatesListType_Invalid;
    Result rc = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    const char* api = "none";
    if (s.use_clkrst && s.clkrst_ok) {
        api = "clkrst";
        rc = clkrstGetPossibleClockRates(&s.cpu_sess, s.steps, kMaxCpuSteps, &type, &n);
    } else if (!s.use_clkrst && s.pcv_ok) {
        api = "pcv";
        rc = pcvGetPossibleClockRates(PcvModule_CpuBus, s.steps, kMaxCpuSteps, &type, &n);
    }
    if (R_SUCCEEDED(rc) && n > 0) {
        s.step_count = n < kMaxCpuSteps ? int(n) : kMaxCpuSteps;
        s.steps_discrete = type == PcvClockRatesListType_Discrete;
    }
    char list[kMaxCpuSteps * 6 + 8] = "";
    size_t off = 0;
    for (int i = 0; i < s.step_count && off + 8 < sizeof list; ++i) {
        off += size_t(std::snprintf(list + off, sizeof list - off, "%s%u", i ? " " : "", s.steps[i] / 1000000u));
    }
    const auto listed = [&s](uint32_t hz) {
        for (int i = 0; i < s.step_count; ++i) if (s.steps[i] == hz) return "yes";
        return "NO";
    };
    std::fprintf(stderr,
        "[blt2][clock] cpu steps (%s rc=0x%x, %s, %d): %s MHz; play clocks listed: 1224 %s, 1428 %s, 1785 %s%s\n",
        api, unsigned(rc), type == PcvClockRatesListType_Discrete ? "discrete" :
                           (type == PcvClockRatesListType_Range ? "range" : "invalid"),
        s.step_count, s.step_count ? list : "-", listed(1224000000u), listed(1428000000u), listed(1785000000u),
        s.steps_discrete ? "" : " (no discrete list: targets are set as asked)");
    std::fflush(stderr);
#else
    for (int i = 0; i < g_host_step_count && i < kMaxCpuSteps; ++i) s.steps[i] = g_host_steps[i];
    s.step_count = g_host_step_count;
    s.steps_discrete = g_host_steps_discrete;
#endif
}

// the target ClockHold sets: a listed step (snap_to_listed_hz), logged when it differs from the asked one
uint32_t snap_target(ClockHoldState& s, uint32_t hz) noexcept {
    const uint32_t snapped = snap_to_listed_hz(hz, s.steps, s.step_count, s.steps_discrete);
    if (snapped != hz) {
        std::fprintf(stderr, "[blt2][clock] %u MHz is not a listed cpu step: %u MHz (the next step above) instead\n",
                     hz / 1000000u, snapped / 1000000u);
        std::fflush(stderr);
    }
    return snapped;
}

uint32_t hw_read_cpu_hz(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    uint32_t hz = 0u;
    if (s.use_clkrst && s.clkrst_ok) {
        if (R_SUCCEEDED(clkrstGetClockRate(&s.cpu_sess, &hz))) {
            return hz;
        }
    } else if (!s.use_clkrst && s.pcv_ok) {
        if (R_SUCCEEDED(pcvGetClockRate(PcvModule_CpuBus, &hz))) {
            return hz;
        }
    }
    return 0u;
#else
    (void)s;
    return kFallbackRestoreHz;
#endif
}

bool hw_set_cpu_hz(ClockHoldState& s, uint32_t hz) noexcept {
    if (hz == 0u) {
        return false;
    }
#ifdef __SWITCH__
    if (s.use_clkrst && s.clkrst_ok) {
        return R_SUCCEEDED(clkrstSetClockRate(&s.cpu_sess, hz));
    }
    if (!s.use_clkrst && s.pcv_ok) {
        return R_SUCCEEDED(pcvSetClockRate(PcvModule_CpuBus, hz));
    }
    return false;
#else
    (void)s;
    g_host_set_calls.fetch_add(1u, std::memory_order_relaxed);
    g_host_last_set_hz.store(hz, std::memory_order_relaxed);
    return true;
#endif
}

bool hw_read_enough_power(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    if (!s.psm_ok) {
        return true;
    }
    bool enough = true;
    if (R_FAILED(psmIsEnoughPowerSupplied(&enough))) {
        return true;
    }
    return enough;
#else
    (void)s;
    return g_host_enough_power.load(std::memory_order_relaxed);
#endif
}

BatteryVoltage hw_read_battery_voltage(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    if (!s.psm_ok) {
        return BatteryVoltage::Unknown;
    }
    PsmBatteryVoltageState v = PsmBatteryVoltageState_Normal;
    if (R_FAILED(psmGetBatteryVoltageState(&v))) {
        return BatteryVoltage::Unknown;
    }
    return static_cast<BatteryVoltage>(static_cast<int>(v));
#else
    (void)s;
    return static_cast<BatteryVoltage>(g_host_voltage.load(std::memory_order_relaxed));
#endif
}

// ── [v3.1 GPU] the GPU and memory clocks, the operation mode, the battery (log) ──
uint32_t hw_read_gpu_hz(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    uint32_t hz = 0u;
    if (s.use_clkrst && s.gpu_ok) {
        if (R_SUCCEEDED(clkrstGetClockRate(&s.gpu_sess, &hz))) {
            return hz;
        }
    } else if (!s.use_clkrst && s.pcv_ok) {
        if (R_SUCCEEDED(pcvGetClockRate(PcvModule_GPU, &hz))) {
            return hz;
        }
    }
    return 0u;
#else
    (void)s;
    return g_host_gpu_hz.load(std::memory_order_relaxed);
#endif
}

// never above kGpuMaxHz, whoever asks
bool hw_set_gpu_hz(ClockHoldState& s, uint32_t hz) noexcept {
    if (hz == 0u || hz > kGpuMaxHz) {
        return false;
    }
#ifdef __SWITCH__
    if (s.use_clkrst && s.gpu_ok) {
        return R_SUCCEEDED(clkrstSetClockRate(&s.gpu_sess, hz));
    }
    if (!s.use_clkrst && s.pcv_ok) {
        return R_SUCCEEDED(pcvSetClockRate(PcvModule_GPU, hz));
    }
    return false;
#else
    (void)s;
    g_host_gpu_set_calls.fetch_add(1u, std::memory_order_relaxed);
    g_host_gpu_last_set_hz.store(hz, std::memory_order_relaxed);
    g_host_gpu_hz.store(hz, std::memory_order_relaxed);
    return true;
#endif
}

uint32_t hw_read_emc_hz(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    uint32_t hz = 0u;
    if (s.use_clkrst && s.emc_ok) {
        if (R_SUCCEEDED(clkrstGetClockRate(&s.emc_sess, &hz))) {
            return hz;
        }
    } else if (!s.use_clkrst && s.pcv_ok) {
        if (R_SUCCEEDED(pcvGetClockRate(PcvModule_EMC, &hz))) {
            return hz;
        }
    }
    return 0u;
#else
    (void)s;
    return 0u;
#endif
}

bool hw_docked(ClockHoldState& s) noexcept {
    (void)s;
#ifdef __SWITCH__
    return appletGetOperationMode() == AppletOperationMode_Console;
#else
    return g_host_docked.load(std::memory_order_relaxed);
#endif
}

int hw_battery_percent(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    u32 pct = 0;
    if (s.psm_ok && R_SUCCEEDED(psmGetBatteryChargePercentage(&pct))) {
        return int(pct);
    }
    return -1;
#else
    (void)s;
    return -1;
#endif
}

int hw_charger(ClockHoldState& s) noexcept {
#ifdef __SWITCH__
    PsmChargerType t = PsmChargerType_Unconnected;
    if (s.psm_ok && R_SUCCEEDED(psmGetChargerType(&t))) {
        return int(t);
    }
    return -1;
#else
    (void)s;
    return -1;
#endif
}

// [v3.1 GPU] the GPU steps the system reports (clkrst on 8.0.0+, pcv before), into s.gpu_steps; logged once with the
// clocks of now (the console's own answer to "what does the system run the GPU at, handheld and docked")
void read_gpu_steps(ClockHoldState& s) noexcept {
    s.gpu_step_count = 0;
    s.gpu_steps_discrete = false;
#ifdef __SWITCH__
    s32 n = 0;
    PcvClockRatesListType type = PcvClockRatesListType_Invalid;
    Result rc = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    const char* api = "none";
    if (s.use_clkrst && s.gpu_ok) {
        api = "clkrst";
        rc = clkrstGetPossibleClockRates(&s.gpu_sess, s.gpu_steps, kMaxGpuSteps, &type, &n);
    } else if (!s.use_clkrst && s.pcv_ok) {
        api = "pcv";
        rc = pcvGetPossibleClockRates(PcvModule_GPU, s.gpu_steps, kMaxGpuSteps, &type, &n);
    }
    if (R_SUCCEEDED(rc) && n > 0) {
        s.gpu_step_count = n < kMaxGpuSteps ? int(n) : kMaxGpuSteps;
        s.gpu_steps_discrete = type == PcvClockRatesListType_Discrete;
    }
    char list[kMaxGpuSteps * 8 + 8] = "";
    size_t off = 0;
    for (int i = 0; i < s.gpu_step_count && off + 10 < sizeof list; ++i) {
        off += size_t(std::snprintf(list + off, sizeof list - off, "%s%s", i ? " " : "", mhz_text(s.gpu_steps[i]).s));
    }
    const auto listed = [&s](uint32_t hz) {
        for (int i = 0; i < s.gpu_step_count; ++i) if (s.gpu_steps[i] == hz) return "yes";
        return "NO";
    };
    std::fprintf(stderr,
        "[blt2][switch][gpu] gpu steps (%s rc=0x%x, %s, %d): %s MHz; boost clocks listed: 768 %s, 921.6 %s; now gpu %s MHz, "
        "memory %s MHz, %s (session gpu=%d emc=%d)\n",
        api, unsigned(rc), type == PcvClockRatesListType_Discrete ? "discrete" :
                           (type == PcvClockRatesListType_Range ? "range" : "invalid"),
        s.gpu_step_count, s.gpu_step_count ? list : "-", listed(768000000u), listed(921600000u),
        mhz_text(hw_read_gpu_hz(s)).s, mhz_text(hw_read_emc_hz(s)).s, hw_docked(s) ? "docked" : "handheld",
        s.gpu_ok ? 1 : 0, s.emc_ok ? 1 : 0);
    std::fflush(stderr);
#else
    for (int i = 0; i < g_host_gpu_step_count && i < kMaxGpuSteps; ++i) s.gpu_steps[i] = g_host_gpu_steps[i];
    s.gpu_step_count = g_host_gpu_step_count;
    s.gpu_steps_discrete = g_host_gpu_steps_discrete;
#endif
}

// [v3.1 GPU] ends the GPU hold (the caller holds gpu_mu): back to choose_gpu_restore_hz (nothing docked); logged
bool restore_gpu_locked(ClockHoldState& s, const char* reason) noexcept {
    s.gpu_asked_hz.store(0u, std::memory_order_release);
    const uint32_t tgt = s.gpu_target_hz.exchange(0u, std::memory_order_acq_rel);
    if (tgt == 0u) {
        return false;
    }
    const bool docked = hw_docked(s);
    const uint32_t start = s.gpu_start_hz.load(std::memory_order_acquire);
    const uint32_t back = choose_gpu_restore_hz(start, s.gpu_start_docked.load(std::memory_order_acquire), docked, tgt);
    const bool ok = back != 0u && hw_set_gpu_hz(s, back);
    const uint32_t after = hw_read_gpu_hz(s);
    char backs[64];
    if (back != 0u) {
        std::snprintf(backs, sizeof backs, "%s MHz", mhz_text(back).s);
    } else {
        std::snprintf(backs, sizeof backs, "nothing set (docked: the system's docked clock)");
    }
    std::fprintf(stderr,
        "[blt2][switch][gpu] restore (%s): target %s MHz -> %s (start %s MHz, %s now); gpu now %s MHz, re-applies %u, "
        "status %s\n",
        reason ? reason : "stop", mhz_text(tgt).s, backs, mhz_text(start).s, docked ? "docked" : "handheld",
        mhz_text(after).s,
        s.gpu_reapply_count.load(std::memory_order_relaxed), back == 0u ? "OK (nothing to set)" : (ok ? "OK" : "ERR"));
    std::fflush(stderr);
    s.gpu_start_hz.store(0u, std::memory_order_release);
    return ok;
}

void restore_clock_unlocked(ClockHoldState& s, const char* reason) noexcept {
    const uint32_t start = s.start_hz.load(std::memory_order_acquire);
    const uint32_t target_restore = choose_restore_hz(start);
    s.restore_hz.store(target_restore, std::memory_order_release);
    const bool ok = hw_set_cpu_hz(s, target_restore);
    const uint32_t after = hw_read_cpu_hz(s);
    std::fprintf(stderr,
        "[blt2][clock] restore (%s) start_hz=%u restore_hz=%u after_hz=%u reapplied=%u status=%s\n",
        reason ? reason : "stop",
        start,
        target_restore,
        after,
        s.reapply_count.load(std::memory_order_relaxed),
        ok ? "OK" : "ERR");
    std::fflush(stderr);
}

#ifdef __SWITCH__
// The monitor only logs on changes (gate on/off, the first re-applies), so app20.log stays small.
bool log_reapply(uint32_t n) noexcept {
    return n <= 16u || (n % 64u) == 0u;
}

void monitor_thread_entry(void* arg) {
    auto* s = static_cast<ClockHoldState*>(arg);
    uint64_t last_reapply_ms = monotonic_ms();
    uint64_t last_gpu_reapply_ms = last_reapply_ms;   // [v3.1 GPU]
    bool gate_logged_low = false;
    bool gpu_gate_logged_closed = false;              // [v3.1 GPU]
    ReapplyChurn churn;                               // [3.5 CILA-SWPERF F12]
    bool was_holding = false;
    while (!s->monitor_stop.load(std::memory_order_acquire) &&
           !s->exit_requested.load(std::memory_order_acquire)) {
        const bool holding_now = s->holding.load(std::memory_order_acquire);
        if (holding_now != was_holding) {   // a new hold starts with an empty history
            was_holding = holding_now;
            churn.reset();
        }
        if (holding_now) {
            const uint32_t cur = hw_read_cpu_hz(*s);
            const uint32_t tgt = s->target_hz.load(std::memory_order_relaxed);
            const BatteryVoltage volt = hw_read_battery_voltage(*s);
            const uint32_t run = next_low_power_run(s->low_power_run.load(std::memory_order_relaxed),
                                                    is_low_power_sample(volt));
            s->low_power_run.store(run, std::memory_order_relaxed);
            const bool low = low_power_sustained(run);
            if (low != gate_logged_low) {
                gate_logged_low = low;
                std::fprintf(stderr,
                    "[blt2][clock] reapply gate: %s (battery voltage %s, %u samples of 250 ms) cpu_hz=%u\n",
                    low ? "PAUSED, low power sustained" : "resumed", battery_voltage_name(volt), run, cur);
                std::fflush(stderr);
            }
            const uint64_t now_ms = monotonic_ms();
            const uint64_t elapsed = now_ms >= last_reapply_ms ? (now_ms - last_reapply_ms) : 0u;
            const bool focused = s->in_focus.load(std::memory_order_acquire);   // [3.5 CILA-SWPERF F12]
            if (should_reapply_clock(cur, tgt, low, elapsed, focused)) {
                const bool ok = hw_set_cpu_hz(*s, tgt);
                last_reapply_ms = now_ms;
                const uint32_t n = s->reapply_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
                if (log_reapply(n)) {
                    std::fprintf(stderr,
                        "[blt2][clock] reapply #%u: cpu_hz=%u < 97%% of %u -> set %s (enough_power=%d voltage=%s)\n",
                        n, cur, tgt, ok ? "OK" : "ERR", hw_read_enough_power(*s) ? 1 : 0,
                        battery_voltage_name(volt));
                    std::fflush(stderr);
                }
                if (churn.note(now_ms)) {   // [3.5 CILA-SWPERF F12] detection only (see clock_hold.h ReapplyChurn)
                    const uint32_t ep = s->contention_episodes.fetch_add(1u, std::memory_order_relaxed) + 1u;
                    std::fprintf(stderr,
                        "[blt2][clock] contention #%u: %u re-applies within %u s (cpu_hz=%u, target %u): another clock manager "
                        "(sys-clk or an overlay) is probably writing the CPU clock too; this app keeps asking, no back-off\n",
                        ep, kContentionReapplies, unsigned(kContentionWindowMs / 1000u), cur, tgt);
                    std::fflush(stderr);
                }
            }
            // [v3.1 GPU] the GPU target, the same way (the system's own clock changes: a dock / undock, HOME, sleep and
            // resume, a profile change), paused on any low-battery sample (gpu_boost_allowed); under gpu_mu, so it never
            // lands after the restore that ended the GPU hold
            std::lock_guard<std::mutex> glock(s->gpu_mu);
            const uint32_t gtgt = s->gpu_target_hz.load(std::memory_order_acquire);
            if (gtgt != 0u) {
                const uint32_t gcur = hw_read_gpu_hz(*s);
                const bool allowed = gpu_boost_allowed(volt);
                if (allowed == gpu_gate_logged_closed) {
                    gpu_gate_logged_closed = !allowed;
                    std::fprintf(stderr, "[blt2][switch][gpu] boost gate: %s (battery voltage %s) gpu now %s MHz, target %s MHz\n",
                                 allowed ? "open again" : "PAUSED, the battery says no boost", battery_voltage_name(volt),
                                 mhz_text(gcur).s, mhz_text(gtgt).s);
                    std::fflush(stderr);
                }
                const uint64_t gel = now_ms >= last_gpu_reapply_ms ? (now_ms - last_gpu_reapply_ms) : 0u;
                if (should_reapply_clock(gcur, gtgt, !allowed, gel, focused)) {
                    const bool ok = hw_set_gpu_hz(*s, gtgt);
                    last_gpu_reapply_ms = now_ms;
                    const uint32_t n = s->gpu_reapply_count.fetch_add(1u, std::memory_order_relaxed) + 1u;
                    if (log_reapply(n)) {
                        std::fprintf(stderr, "[blt2][switch][gpu] reapply #%u: gpu %s MHz < 97%% of %s MHz -> set %s, now "
                                     "%s MHz (%s, voltage %s)\n", n, mhz_text(gcur).s, mhz_text(gtgt).s, ok ? "OK" : "ERR",
                                     mhz_text(hw_read_gpu_hz(*s)).s, hw_docked(*s) ? "docked" : "handheld",
                                     battery_voltage_name(volt));
                        std::fflush(stderr);
                    }
                }
            } else {
                gpu_gate_logged_closed = false;
            }
        }
        // 250 ms, or until stop() wakes it ([v3.1 CILA2-SW] SW12-T1; the loop condition then sees monitor_stop)
        waitSingle(waiterForUEvent(&s->monitor_wake), 250'000'000ULL);
    }
}

void on_applet_hook(AppletHookType hook, void* /*param*/) {
    auto& s = state();
    if (hook == AppletHookType_OnExitRequest) {
        s.exit_requested.store(true, std::memory_order_release);
        {   // [v3.1 GPU] the GPU clock goes back first
            std::lock_guard<std::mutex> glock(s.gpu_mu);
            restore_gpu_locked(s, "applet_exit_request");
        }
        if (s.holding.exchange(false, std::memory_order_acq_rel)) {
            restore_clock_unlocked(s, "applet_exit_request");
        }
    } else if (hook == AppletHookType_OnFocusState) {
        const AppletFocusState focus = appletGetFocusState();
        s.in_focus.store(focus == AppletFocusState_InFocus, std::memory_order_release);   // [3.5 CILA-SWPERF F12]
        if (focus != AppletFocusState_InFocus) {
            if (s.holding.load(std::memory_order_acquire)) {
                const uint32_t target_restore = choose_restore_hz(
                    s.start_hz.load(std::memory_order_acquire));
                hw_set_cpu_hz(s, target_restore);
            }
            // [v3.1 GPU] out of focus: the GPU clock goes back (the hold stays; focus regain sets the target again)
            std::lock_guard<std::mutex> glock(s.gpu_mu);
            if (const uint32_t gtgt = s.gpu_target_hz.load(std::memory_order_acquire); gtgt != 0u) {
                const uint32_t back = choose_gpu_restore_hz(s.gpu_start_hz.load(std::memory_order_acquire),
                                                            s.gpu_start_docked.load(std::memory_order_acquire), hw_docked(s),
                                                            gtgt);
                if (back != 0u) hw_set_gpu_hz(s, back);
            }
        } else {
            // back in focus: the same gate as the monitor's re-apply (G06 fix F1), never enough_power
            if (s.holding.load(std::memory_order_acquire) &&
                !s.exit_requested.load(std::memory_order_acquire) &&
                !low_power_sustained(s.low_power_run.load(std::memory_order_relaxed))) {
                hw_set_cpu_hz(s, s.target_hz.load(std::memory_order_relaxed));
            }
            // [v3.1 GPU] and the GPU target, with the GPU's own battery gate
            std::lock_guard<std::mutex> glock(s.gpu_mu);
            const uint32_t gtgt = s.gpu_target_hz.load(std::memory_order_acquire);
            if (gtgt != 0u && s.holding.load(std::memory_order_acquire) &&
                !s.exit_requested.load(std::memory_order_acquire) && gpu_boost_allowed(hw_read_battery_voltage(s))) {
                hw_set_gpu_hz(s, gtgt);
            }
        }
    }
}
#endif

void atexit_handler() {
    ClockHold::instance().shutdown();
}

} // namespace

ClockHold& ClockHold::instance() noexcept {
    static ClockHold inst;
    return inst;
}

void ClockHold::init() noexcept {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.inited.load(std::memory_order_acquire)) {
        return;
    }

#ifdef __SWITCH__
    s.use_clkrst = !hosversionBefore(8, 0, 0);
    if (s.use_clkrst) {
        if (R_SUCCEEDED(clkrstInitialize())) {
            if (R_SUCCEEDED(clkrstOpenSession(&s.cpu_sess, PcvModuleId_CpuBus, 3))) {
                s.clkrst_ok = true;
                // [v3.1 GPU] the GPU (set only by set_gpu_target) and the memory clock (read only)
                s.gpu_ok = R_SUCCEEDED(clkrstOpenSession(&s.gpu_sess, PcvModuleId_GPU, 3));
                s.emc_ok = R_SUCCEEDED(clkrstOpenSession(&s.emc_sess, PcvModuleId_EMC, 3));
            } else {
                clkrstExit();
            }
        }
    } else {
        if (R_SUCCEEDED(pcvInitialize())) {
            s.pcv_ok = true;
            s.gpu_ok = true;   // [v3.1 GPU] pcv takes the module per call
            s.emc_ok = true;
        }
    }
    if (R_SUCCEEDED(psmInitialize())) {
        s.psm_ok = true;
    }

    read_cpu_steps(s);   // v3.1 SW-1200: logged once (the console run's proof that 1224 / 1428 / 1785 are steps)
    read_gpu_steps(s);   // [v3.1 GPU] logged once, with the GPU and memory clocks of now and the operation mode

    const uint32_t boot_hz = hw_read_cpu_hz(s);
    if (boot_hz != 0u) {
        s.start_hz.store(boot_hz, std::memory_order_release);
    }
    s.restore_hz.store(choose_restore_hz(boot_hz), std::memory_order_release);

    appletHook(&s.hook_cookie, on_applet_hook, nullptr);
    s.hook_registered = true;
#else
    read_cpu_steps(s);
    read_gpu_steps(s);
    s.start_hz.store(kFallbackRestoreHz, std::memory_order_release);
    s.restore_hz.store(kFallbackRestoreHz, std::memory_order_release);
#endif

    std::atexit(atexit_handler);
    s.inited.store(true, std::memory_order_release);
}

void ClockHold::start(uint32_t target_hz) noexcept {
    init();
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (s.exit_requested.load(std::memory_order_acquire)) {
        return;
    }
    if (s.holding.load(std::memory_order_acquire)) {
        return;
    }
    target_hz = snap_target(s, target_hz);   // v3.1 SW-1200: a listed cpu step

    const uint32_t read_hz = hw_read_cpu_hz(s);
    // Keep a valid non-zero start clock if read_hz succeeded; if read_hz == 0,
    // choose_restore_hz(0) guarantees the 1020 MHz fallback.
    s.start_hz.store(read_hz, std::memory_order_release);
    const uint32_t chosen_restore = choose_restore_hz(read_hz);
    s.restore_hz.store(chosen_restore, std::memory_order_release);
    s.target_hz.store(target_hz, std::memory_order_release);
    s.reapply_count.store(0u, std::memory_order_relaxed);
    s.contention_episodes.store(0u, std::memory_order_relaxed);
    s.low_power_run.store(0u, std::memory_order_relaxed);

    // G06 fix F1: the initial set is unconditional; enough_power and the battery voltage are only logged here
    const bool enough_power = hw_read_enough_power(s);
    const BatteryVoltage volt = hw_read_battery_voltage(s);
    const bool set_ok = hw_set_cpu_hz(s, target_hz);
    const uint32_t after_hz = hw_read_cpu_hz(s);
#ifdef __SWITCH__
    s.in_focus.store(appletGetFocusState() == AppletFocusState_InFocus, std::memory_order_release);   // [3.5 CILA-SWPERF F12]
#endif
    s.holding.store(true, std::memory_order_release);

#ifdef __SWITCH__
    if (!s.monitor_running) {
        s.monitor_stop.store(false, std::memory_order_release);
        ueventCreate(&s.monitor_wake, true);   // [v3.1 CILA2-SW] SW12-T1: unsignalled, auto-clear
        Result rc = threadCreate(&s.monitor_thread,
                                 monitor_thread_entry,
                                 &s,
                                 nullptr,
                                 0x8000,
                                 0x2C,
                                 2);
        if (R_FAILED(rc)) {
            rc = threadCreate(&s.monitor_thread,
                              monitor_thread_entry,
                              &s,
                              nullptr,
                              0x8000,
                              0x2C,
                              -2);
        }
        if (R_SUCCEEDED(rc)) {
            if (R_SUCCEEDED(threadStart(&s.monitor_thread))) {
                s.monitor_running = true;
            } else {
                threadClose(&s.monitor_thread);
            }
        }
    }
#endif

    std::fprintf(stderr,
        "[blt2][clock] hold start start_hz=%u restore_hz=%u target_hz=%u after_hz=%u enough_power=%d "
        "voltage=%s initial_set=always (re-apply paused only after %u low-voltage samples) status=%s\n",
        read_hz,
        chosen_restore,
        target_hz,
        after_hz,
        enough_power ? 1 : 0,
        battery_voltage_name(volt),
        kLowPowerSustainSamples,
        set_ok ? "OK" : "ERR");
    std::fflush(stderr);
}

bool ClockHold::set_target(uint32_t target_hz) noexcept {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (target_hz == 0u || !s.holding.load(std::memory_order_acquire) ||
        s.exit_requested.load(std::memory_order_acquire)) {
        return false;
    }
    target_hz = snap_target(s, target_hz);   // v3.1 SW-1200: a listed cpu step
    const uint32_t before = s.target_hz.exchange(target_hz, std::memory_order_acq_rel);
    if (before == target_hz) {
        return false;
    }
    const bool ok = hw_set_cpu_hz(s, target_hz);
    const uint32_t after = hw_read_cpu_hz(s);
    std::fprintf(stderr, "[blt2][clock] target %u -> %u MHz after_hz=%u status=%s\n", before / 1000000u,
                 target_hz / 1000000u, after, ok ? "OK" : "ERR");
    std::fflush(stderr);
    return ok;
}

bool ClockHold::set_gpu_target(uint32_t hz) noexcept {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (!s.holding.load(std::memory_order_acquire) || s.exit_requested.load(std::memory_order_acquire)) {
        return false;
    }
    std::lock_guard<std::mutex> glock(s.gpu_mu);
    if (hz == 0u) {
        return restore_gpu_locked(s, "target 0: the system's GPU clock");
    }
    const uint32_t asked = hz;
    s.gpu_asked_hz.store(asked, std::memory_order_release);
    hz = snap_gpu_hz(hz, s.gpu_steps, s.gpu_step_count, s.gpu_steps_discrete);   // capped at 921.6 MHz, a listed step
    const uint32_t before = s.gpu_target_hz.load(std::memory_order_acquire);
    if (before == hz) {
        return false;
    }
    if (before == 0u) {   // a new GPU hold: what to give back when it ends
        s.gpu_start_hz.store(hw_read_gpu_hz(s), std::memory_order_release);
        s.gpu_start_docked.store(hw_docked(s), std::memory_order_release);
        s.gpu_reapply_count.store(0u, std::memory_order_relaxed);
    }
    s.gpu_target_hz.store(hz, std::memory_order_release);
    const BatteryVoltage volt = hw_read_battery_voltage(s);
    const bool allowed = gpu_boost_allowed(volt);
    const bool ok = allowed && hw_set_gpu_hz(s, hz);
    const uint32_t after = hw_read_gpu_hz(s);
    char asked_note[64] = "";
    if (asked != hz) {
        std::snprintf(asked_note, sizeof asked_note, " (asked %s MHz: capped / the listed step)", mhz_text(asked).s);
    }
    std::fprintf(stderr,
        "[blt2][switch][gpu] target %s -> %s MHz%s: gpu now %s MHz (start %s MHz, %s), memory %s MHz, battery %d %% "
        "(voltage %s, charger %d), status %s\n",
        before != 0u ? mhz_text(before).s : "system", mhz_text(hz).s, asked_note, mhz_text(after).s,
        mhz_text(s.gpu_start_hz.load(std::memory_order_acquire)).s, hw_docked(s) ? "docked" : "handheld",
        mhz_text(hw_read_emc_hz(s)).s, hw_battery_percent(s), battery_voltage_name(volt), hw_charger(s),
        !allowed ? "NOT SET (the battery says no boost; the monitor sets it once it allows)" : (ok ? "OK" : "ERR"));
    std::fflush(stderr);
    return ok;
}

void ClockHold::stop() noexcept {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);

#ifdef __SWITCH__
    if (s.monitor_running) {
        s.monitor_stop.store(true, std::memory_order_release);
        ueventSignal(&s.monitor_wake);   // [v3.1 CILA2-SW] SW12-T1: end its 250 ms wait now (a signal before the wait stays set)
        threadWaitForExit(&s.monitor_thread);
        threadClose(&s.monitor_thread);
        s.monitor_running = false;
    }
#endif

    {   // [v3.1 GPU] the GPU clock goes back first (the monitor has stopped)
        std::lock_guard<std::mutex> glock(s.gpu_mu);
        restore_gpu_locked(s, "match_leave_or_stop");
    }
    if (s.holding.exchange(false, std::memory_order_acq_rel)) {
        restore_clock_unlocked(s, "match_leave_or_stop");
    }
}

void ClockHold::shutdown() noexcept {
    stop();
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mu);
    if (!s.inited.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

#ifdef __SWITCH__
    if (s.hook_registered) {
        appletUnhook(&s.hook_cookie);
        s.hook_registered = false;
    }
    if (s.psm_ok) {
        psmExit();
        s.psm_ok = false;
    }
    if (s.use_clkrst && s.clkrst_ok) {
        if (s.gpu_ok) clkrstCloseSession(&s.gpu_sess);   // [v3.1 GPU]
        if (s.emc_ok) clkrstCloseSession(&s.emc_sess);
        clkrstCloseSession(&s.cpu_sess);
        clkrstExit();
        s.clkrst_ok = false;
    } else if (!s.use_clkrst && s.pcv_ok) {
        pcvExit();
        s.pcv_ok = false;
    }
    s.gpu_ok = false;
    s.emc_ok = false;
#endif
}

bool ClockHold::is_holding() const noexcept {
    return state().holding.load(std::memory_order_acquire);
}

uint32_t ClockHold::target_hz() const noexcept {
    return state().target_hz.load(std::memory_order_relaxed);
}

uint32_t ClockHold::start_hz() const noexcept {
    return state().start_hz.load(std::memory_order_acquire);
}

uint32_t ClockHold::restore_hz() const noexcept {
    return state().restore_hz.load(std::memory_order_acquire);
}

uint32_t ClockHold::reapply_count() const noexcept {
    return state().reapply_count.load(std::memory_order_relaxed);
}

uint32_t ClockHold::contention_episodes() const noexcept {
    return state().contention_episodes.load(std::memory_order_relaxed);
}

uint32_t ClockHold::read_cpu_hz() const noexcept {
    return hw_read_cpu_hz(state());
}

bool ClockHold::read_enough_power() const noexcept {
    return hw_read_enough_power(state());
}

BatteryVoltage ClockHold::read_battery_voltage() const noexcept {
    return hw_read_battery_voltage(state());
}

int ClockHold::cpu_step_count() const noexcept {
    return state().step_count;
}

bool ClockHold::cpu_step_listed(uint32_t hz) const noexcept {
    const auto& s = state();
    for (int i = 0; i < s.step_count; ++i) {
        if (s.steps[i] == hz) {
            return true;
        }
    }
    return false;
}

uint32_t ClockHold::gpu_target_hz() const noexcept {
    return state().gpu_target_hz.load(std::memory_order_acquire);
}

uint32_t ClockHold::gpu_asked_hz() const noexcept {
    return state().gpu_asked_hz.load(std::memory_order_acquire);
}

uint32_t ClockHold::gpu_start_hz() const noexcept {
    return state().gpu_start_hz.load(std::memory_order_acquire);
}

uint32_t ClockHold::gpu_reapply_count() const noexcept {
    return state().gpu_reapply_count.load(std::memory_order_relaxed);
}

uint32_t ClockHold::read_gpu_hz() const noexcept {
    return hw_read_gpu_hz(state());
}

uint32_t ClockHold::read_emc_hz() const noexcept {
    return hw_read_emc_hz(state());
}

int ClockHold::gpu_step_count() const noexcept {
    return state().gpu_step_count;
}

bool ClockHold::gpu_step_listed(uint32_t hz) const noexcept {
    const auto& s = state();
    for (int i = 0; i < s.gpu_step_count; ++i) {
        if (s.gpu_steps[i] == hz) {
            return true;
        }
    }
    return false;
}

bool ClockHold::read_docked() const noexcept {
    return hw_docked(state());
}

int ClockHold::read_battery_percent() const noexcept {
    return hw_battery_percent(state());
}

int ClockHold::read_charger() const noexcept {
    return hw_charger(state());
}

const char* battery_voltage_name(BatteryVoltage v) noexcept {
    switch (v) {
        case BatteryVoltage::NeedsShutdown: return "needs_shutdown";
        case BatteryVoltage::NeedsSleep: return "needs_sleep";
        case BatteryVoltage::NoPerformanceBoost: return "no_boost";
        case BatteryVoltage::Normal: return "normal";
        case BatteryVoltage::Unknown: break;
    }
    return "unknown";
}

#ifndef __SWITCH__
namespace testing {
void set_host_power(bool enough_power, BatteryVoltage voltage) noexcept {
    g_host_enough_power.store(enough_power, std::memory_order_relaxed);
    g_host_voltage.store(static_cast<int>(voltage), std::memory_order_relaxed);
}
uint32_t host_set_calls() noexcept { return g_host_set_calls.load(std::memory_order_relaxed); }
uint32_t host_last_set_hz() noexcept { return g_host_last_set_hz.load(std::memory_order_relaxed); }
void set_host_cpu_steps(const uint32_t* rates, int count, bool discrete) noexcept {
    g_host_step_count = 0;
    for (int i = 0; rates != nullptr && i < count && i < kMaxCpuSteps; ++i) g_host_steps[g_host_step_count++] = rates[i];
    g_host_steps_discrete = discrete;
}
void set_host_gpu_hz(uint32_t hz) noexcept { g_host_gpu_hz.store(hz, std::memory_order_relaxed); }
void set_host_docked(bool docked) noexcept { g_host_docked.store(docked, std::memory_order_relaxed); }
void set_host_gpu_steps(const uint32_t* rates, int count, bool discrete) noexcept {
    g_host_gpu_step_count = 0;
    for (int i = 0; rates != nullptr && i < count && i < kMaxGpuSteps; ++i) g_host_gpu_steps[g_host_gpu_step_count++] = rates[i];
    g_host_gpu_steps_discrete = discrete;
}
uint32_t host_gpu_set_calls() noexcept { return g_host_gpu_set_calls.load(std::memory_order_relaxed); }
uint32_t host_gpu_last_set_hz() noexcept { return g_host_gpu_last_set_hz.load(std::memory_order_relaxed); }
uint32_t host_gpu_hz() noexcept { return g_host_gpu_hz.load(std::memory_order_relaxed); }
}  // namespace testing
#endif

} // namespace blt2::switch_host
