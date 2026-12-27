// app20/session copy of wp2/src/frame_logs.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// frame_logs.cpp -- WP2 port of the 1.0 frame log and hitch log (see
// frame_logs.h). Logic unchanged from ndsrecomp/runner/src/frontend.cpp
// (frame_log_write, hitch_note); the time base is microseconds already.
#include "frame_logs.h"

#include "state.h"   // bus_debug_copy (shim; adapter.cpp)

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#define blt2_getpid _getpid
#else
#include <unistd.h>
#define blt2_getpid getpid
#endif

namespace {
constexpr double kPeriodUs = 560190.0 / 33513982.0 * 1e6;   // one DS frame

std::string expand_path(const char* p, uint32_t instance) {
    std::string path;
    for (const char* c = p; *c; ++c) {
        if (c[0] == '%' && c[1] == 'i') { path += std::to_string(instance); ++c; }
        else if (c[0] == '%' && c[1] == 'p') { path += std::to_string(long(blt2_getpid())); ++c; }
        else if (c[0] == '%' && c[1] == '%') { path += '%'; ++c; }
        else path += *c;
    }
    return path;
}

// ── frame log ─────────────────────────────────────────────────────────────
struct Probe {
    bool indirect = false;
    uint32_t addr = 0, off = 0, len = 0;
};
std::vector<Probe> g_probes;
std::FILE* g_flog = nullptr;
int g_flog_state = -1;

bool main_ram(uint32_t addr, uint32_t len) {
    return addr >= 0x02000000u && len <= 0x00400000u && addr <= 0x02400000u - len;
}

void parse_probes(const char* spec) {
    while (spec && *spec) {
        Probe pr{};
        const char* c = spec;
        if (*c == '*') { pr.indirect = true; ++c; }
        char* end = nullptr;
        pr.addr = uint32_t(std::strtoul(c, &end, 16));
        c = end;
        if (*c == '+') { pr.off = uint32_t(std::strtoul(c + 1, &end, 16)); c = end; }
        if (*c == ':') { pr.len = uint32_t(std::strtoul(c + 1, &end, 16)); c = end; }
        if (pr.len == 0 || pr.len > 64) pr.len = pr.len ? 64 : 4;
        g_probes.push_back(pr);
        const char* comma = std::strchr(c, ',');
        spec = comma ? comma + 1 : nullptr;
    }
}

// ── hitch log ─────────────────────────────────────────────────────────────
struct Hitch {
    int state = -1;   // -1 unchecked, 0 off, 1 on
    std::FILE* f = nullptr;
    uint64_t prev_end = 0, last_ur = 0;
    bool ur_init = false;
    uint64_t frames = 0, over = 0, max_busy_us = 0, ur_events = 0, ur_tied = 0, last_over_frame = 0;
    bool any_over = false;
    std::array<uint32_t, 30> excess{};
    uint32_t excess_at = 0;
    // [3.6 H-IZ-GUNLUK, W2-6] the time this process spent writing its own logs (the hitch lines and the per-frame log, each
    // with its fflush) since the previous net frame's hitch_note: the H line's logs= (the previous frame's writes)
    uint64_t logs_acc_us = 0, max_logs_us = 0;
} g_h;

uint64_t steady_us() {
    return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
}

void hitch_open(uint32_t instance) {
    g_h.state = 0;
    const char* p = std::getenv("NDS_HITCH_LOG");
    if (p && (!std::strcmp(p, "0") || !std::strcmp(p, "off"))) return;
    g_h.state = 1;
    if (!p || !*p || !std::strcmp(p, "stderr")) return;
    const std::string path = expand_path(p, instance);
    g_h.f = std::fopen(path.c_str(), "w");
    if (!g_h.f) {
        std::fprintf(stderr, "[hitch] cannot open '%s'; using stderr\n", path.c_str());
        return;
    }
    std::fprintf(g_h.f, "# hitch_log v1 inst=%u period_us=%.0f\n", instance, kPeriodUs);
}

void hitch_line(const char* fmt, ...) {
    const uint64_t t0 = steady_us();
    std::FILE* out = g_h.f ? g_h.f : stderr;
    if (!g_h.f) std::fputs("[hitch] ", out);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(out, fmt, ap);
    va_end(ap);
    std::fputc('\n', out);
    if (g_h.f) std::fflush(g_h.f);
    g_h.logs_acc_us += steady_us() - t0;
}
}  // namespace

void blt2_frame_log_write(uint32_t instance, uint64_t frame, uint64_t vblank9, uint64_t t_us,
                          uint64_t emu_us, uint64_t drain_us) {
    if (g_flog_state == 0) return;
    const uint64_t log_t0 = steady_us();   // [W2-6] counted into the next H line's logs=
    if (g_flog_state < 0) {
        g_flog_state = 0;
        const char* p = std::getenv("NDS_FRAME_LOG");
        if (!p || !*p) return;
        const std::string path = expand_path(p, instance);
        g_flog = std::fopen(path.c_str(), "w");
        if (!g_flog) {
            std::fprintf(stderr, "[frame_log] cannot open '%s'\n", path.c_str());
            return;
        }
        const char* probes = std::getenv("NDS_FRAME_LOG_PROBE");
        parse_probes(probes);
        std::fprintf(g_flog, "# frame_log v1 inst=%u freq=1000000 probe=%s\n", instance,
                     probes && *probes ? probes : "-");
        g_flog_state = 1;
    }
    std::fprintf(g_flog, "F %llu %llu %llu %llu %llu", (unsigned long long)frame, (unsigned long long)vblank9,
                 (unsigned long long)t_us, (unsigned long long)emu_us, (unsigned long long)drain_us);
    if (!g_probes.empty()) {
        std::fputs(" P", g_flog);
        for (const Probe& pr : g_probes) {
            uint32_t at = pr.addr;
            bool ok = true;
            if (pr.indirect) {
                uint8_t w[4] = {};
                ok = main_ram(at, 4) && bus_debug_copy(0, at, w, 4);
                at = (uint32_t(w[0]) | (uint32_t(w[1]) << 8) | (uint32_t(w[2]) << 16) | (uint32_t(w[3]) << 24)) +
                     pr.off;
            } else {
                at += pr.off;
            }
            uint8_t b[64] = {};
            ok = ok && main_ram(at, pr.len) && bus_debug_copy(0, at, b, pr.len);
            std::fputc(' ', g_flog);
            if (!ok) { std::fputc('-', g_flog); continue; }
            for (uint32_t i = 0; i < pr.len; ++i) std::fprintf(g_flog, "%02X", b[i]);
        }
    }
    std::fputc('\n', g_flog);
    std::fflush(g_flog);
    g_h.logs_acc_us += steady_us() - log_t0;
}

void blt2_hitch_note(uint32_t instance, uint64_t frame, uint64_t end_us, uint64_t emu_us,
                     uint64_t present_us, uint64_t drain_us, const Blt2HitchWait& w,
                     uint64_t underruns, uint32_t queued, uint64_t loop_us) {
    if (g_h.state == 0) return;
    if (!w.valid) {
        // not a net relay session frame: restart the interval
        g_h.prev_end = 0;
        g_h.last_ur = underruns;
        g_h.ur_init = true;
        return;
    }
    if (g_h.state < 0) hitch_open(instance);
    if (g_h.state == 0) return;
    const uint64_t logs_prev_us = g_h.logs_acc_us;   // [W2-6] the previous frame's log writes
    g_h.logs_acc_us = 0;
    g_h.max_logs_us = std::max(g_h.max_logs_us, logs_prev_us);
    // late: the part of this wait spent past its deadline
    const double slept_s = std::max(0.0, w.wait_s - w.svc_s);
    const double late_s = std::min(w.over_s, slept_s);
    const uint64_t sleep_us = uint64_t((slept_s - late_s) * 1e6);
    const uint64_t late_us = uint64_t(late_s * 1e6);
    const uint64_t svc_us = uint64_t(w.svc_s * 1e6);
    const uint64_t wait_us = uint64_t(w.wait_s * 1e6);
    const uint64_t push_us = drain_us > wait_us ? drain_us - wait_us : 0;
    if (!g_h.ur_init) { g_h.last_ur = underruns; g_h.ur_init = true; }
    ++g_h.frames;
    uint32_t excess = 0;
    if (g_h.prev_end && end_us > g_h.prev_end) {
        const uint64_t interval_us = end_us - g_h.prev_end;
        const uint64_t busy_us = interval_us > sleep_us ? interval_us - sleep_us : 0;
        g_h.max_busy_us = std::max(g_h.max_busy_us, busy_us);
        if (double(busy_us) > kPeriodUs) {
            excess = uint32_t(std::min<double>(double(busy_us) - kPeriodUs, 4e9));
            ++g_h.over;
            g_h.any_over = true;
            g_h.last_over_frame = frame;
            hitch_line("H %llu %llu int=%llu busy=%llu emu=%llu pres=%llu push=%llu svc=%llu sleep=%llu late=%llu q=%u "
                       "loop=%llu logs=%llu",
                       (unsigned long long)frame, (unsigned long long)end_us, (unsigned long long)interval_us,
                       (unsigned long long)busy_us, (unsigned long long)emu_us, (unsigned long long)present_us,
                       (unsigned long long)push_us, (unsigned long long)svc_us, (unsigned long long)sleep_us,
                       (unsigned long long)late_us, queued, (unsigned long long)loop_us,
                       (unsigned long long)logs_prev_us);
        }
    }
    g_h.excess[g_h.excess_at] = excess;
    g_h.excess_at = (g_h.excess_at + 1) % g_h.excess.size();
    g_h.prev_end = end_us;
    if (underruns != g_h.last_ur) {
        const uint64_t n = underruns - g_h.last_ur;
        g_h.last_ur = underruns;
        ++g_h.ur_events;
        uint64_t ex = 0;
        for (uint32_t e : g_h.excess) ex += e;
        const long long since = g_h.any_over ? (long long)(frame - g_h.last_over_frame) : -1;
        if (since >= 0 && since < (long long)g_h.excess.size()) ++g_h.ur_tied;
        hitch_line("U %llu %llu n=%llu total=%llu q=%u since_over=%lld excess500=%llu", (unsigned long long)frame,
                   (unsigned long long)end_us, (unsigned long long)n, (unsigned long long)underruns, queued, since,
                   (unsigned long long)ex);
    }
}

void blt2_hitch_summary() {
    if (g_h.state != 1) return;
    hitch_line("# hitch summary frames=%llu over=%llu max_busy_us=%llu underrun_events=%llu tied=%llu max_logs_us=%llu",
               (unsigned long long)g_h.frames, (unsigned long long)g_h.over, (unsigned long long)g_h.max_busy_us,
               (unsigned long long)g_h.ur_events, (unsigned long long)g_h.ur_tied, (unsigned long long)g_h.max_logs_us);
    if (g_h.f) { std::fclose(g_h.f); g_h.f = nullptr; }
    g_h.state = 0;
}

// U3 A1 (R1)
void blt2_frame_logs_reset() {
    if (g_flog) std::fclose(g_flog);
    g_flog = nullptr;
    g_flog_state = -1;
    g_probes.clear();
    if (g_h.f) std::fclose(g_h.f);
    g_h = Hitch{};
}
