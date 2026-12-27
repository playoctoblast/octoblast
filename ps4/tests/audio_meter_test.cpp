// ps4/tests/audio_meter_test.cpp -- host unit test and model check of the PS4 pacing (PS4-8 round 8, docs/v35/PS4-8.md 0g).
//
//   c++ -std=c++17 -O2 -Wall -Wextra -Ips4/src ps4/tests/audio_meter_test.cpp ps4/tests/real_stream.cpp \
//       $(sdl2-config --cflags --libs) -o audio_meter_test
//   ./audio_meter_test [0106 frames.csv] [0107 frames.csv]
//
// What is real here: the meter's code (ps4/src/sdl_ps4_meter.c, the exact file the SDL copy compiles; and round 7's file as
// package 0107 shipped it, ps4/tests/meter_r7_ref.cpp), SDL's resampling stream for the stock loop and round 7
// (ps4/tests/real_stream.cpp: the Mac's SDL2, checked for the 2.0.18 traits that broke round 7; round 8 does not use it),
// the pacing verdict and the present pacer (ps4/src/pace_rules.h, the console's code). What is modelled, on a VIRTUAL clock
// (no sleeping, no thread, no timing measurement):
//  * the session's audio queue (sdl_io.cpp audio_callback: take min(requested, count), an underrun when short) and the
//    single-player wait of emu_session.cpp drain_audio (push the frame's samples, then poll the queue SDL_Delay(1) apart until
//    it is back at 2048 frames; every push and poll locks the device: the round-8 app tick);
//  * the CONSOLE'S MEASURED SLEEP (the input round 7 lacked): SDL_Delay(n) returns on the first point of a 2 ms grid at least
//    n ms later. Evidence: the 0107 run's 18.7 s pause (the session's paused loop: due += 16,715 us, SDL_Delay(1) until due)
//    presented at 15.9 / 17.9 ms (63 % / 34 %; 16.9 ms only 5 %): only a 2 ms grid gives that; a 1 ms grid gives 16 / 17 ms.
//    The test reproduces that histogram from the model first (the grid is the input of everything after it);
//  * sceAudioOutOutput handing over one 1024-frame grain every 21.333 ms (48 kHz);
//  * the frame's own work from a recorded frames.csv (step_us + draw_us + 0.66 ms of events and app tick), or synthetic.
// Checks: (1) the sleep grid reproduces the 0107 pause histogram; (2) the stock SDL loop reproduces 0106 (FAIL, lumps);
// (3) round 7's meter (thread ticking on the 2 ms grid) with SDL's real stream reproduces 0107: PACING FAIL, catch-ups on
// most grains carrying most of the sound, meter pulls about once per grain, and short grains (round 7 silenced a short grain:
// the crackle); (4) round 8 (app ticks + device tick, present pacer) PASSES the verdict on the same work at the DS rate, with
// no catch-up after the start, no short grain, no queue underrun, the pulled frames following the port's clock, and stays
// PASS with a 4 ms grid and with up to 3 ms of extra wake-up delay; (5) the verdict's stall rule (REV-R7-STALL-RUN);
// (6) round 8's resampler: a 1 kHz sine through it comes out as that sine (cubic error only, no step at any grain or tick
// boundary) at exactly 48000 / 32728 port frames per source frame; (7) paused: silence, no callback; lock order.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "pace_rules.h"

// ---- the real stream (real_stream.cpp) ----
extern "C" {
void* rs_new(int src_hz, int dst_hz);
void rs_free(void* s);
int rs_put(void* s, const void* buf, int len);
int rs_get(void* s, void* buf, int len);
int rs_available(void* s);
void rs_traits(int src_hz, int dst_hz, int out[4]);
}

// ---- fakes of the SDL pieces the meter uses ----
typedef uint8_t Uint8;
typedef uint16_t Uint16;
typedef uint32_t Uint32;
typedef uint64_t Uint64;
typedef int64_t Sint64;
typedef int16_t Sint16;
typedef uint16_t SDL_AudioFormat;
#define AUDIO_S16SYS 0x8010
#define DECLSPEC
#define SDLCALL
#define SDL_AUDIO_BITSIZE(x) ((x) & 0xFF)
struct SDL_atomic_t { int value; };
static int SDL_AtomicGet(SDL_atomic_t* a) { return a->value; }
static void SDL_AtomicSet(SDL_atomic_t* a, int v) { a->value = v; }
typedef int SDL_SpinLock;
static int g_lock_violations = 0;
static void SDL_AtomicLock(SDL_SpinLock* l) { if (*l) ++g_lock_violations; *l = 1; }
static void SDL_AtomicUnlock(SDL_SpinLock* l) { *l = 0; }
struct SDL_mutex { int depth; };
static SDL_mutex* g_meter_lock = nullptr;
static SDL_mutex* g_mixer = nullptr;
static int SDL_LockMutex(SDL_mutex* m) {
    if (m->depth) ++g_lock_violations;   // never taken twice
    if (m == g_mixer && g_meter_lock && !g_meter_lock->depth) ++g_lock_violations;   // order: meter lock, then mixer lock
    ++m->depth;
    return 0;
}
static int SDL_TryLockMutex(SDL_mutex* m) {
    if (m->depth) return 1;   // SDL_MUTEX_TIMEDOUT
    ++m->depth;
    return 0;
}
static int SDL_UnlockMutex(SDL_mutex* m) { --m->depth; return 0; }
static SDL_mutex* SDL_CreateMutex() { return new SDL_mutex{0}; }
static void SDL_DestroyMutex(SDL_mutex* m) { delete m; }
typedef void (*SDL_AudioCallback)(void*, Uint8*, int);
struct SDL_AudioSpec {
    int freq;
    SDL_AudioFormat format;
    Uint8 channels, silence;
    Uint16 samples;
    Uint32 size;
    SDL_AudioCallback callback;
    void* userdata;
};
struct SDL_AudioStream { void* rs; };   // SDL's real stream behind the fake handle
static int SDL_AudioStreamPut(SDL_AudioStream* s, const void* b, int len) { return rs_put(s->rs, b, len); }
static int SDL_AudioStreamAvailable(SDL_AudioStream* s) { return rs_available(s->rs); }
static int SDL_AudioStreamGet(SDL_AudioStream* s, void* b, int len) { return rs_get(s->rs, b, len); }
struct SDL_AudioDevice {
    unsigned id = 2;
    SDL_AudioSpec spec{}, callbackspec{};
    SDL_AudioStream* stream = nullptr;
    SDL_mutex* mixer_lock = nullptr;
    SDL_atomic_t paused{0}, enabled{1}, shutdown{0};
    Uint8* work_buffer = nullptr;
    int iscapture = 0;
};
static struct {
    struct {
        void (*BeginLoopIteration)(SDL_AudioDevice*);
        Uint8* (*GetDeviceBuf)(SDL_AudioDevice*);
        void (*PlayDevice)(SDL_AudioDevice*);
        void (*WaitDevice)(SDL_AudioDevice*);
    } impl;
} current_audio;
static Uint64 g_now = 0;   // virtual clock, microseconds
static Uint64 SDL_GetPerformanceCounter() { return g_now; }
static Uint64 SDL_GetPerformanceFrequency() { return 1000000; }
static void SDL_Delay(Uint32) {}
static const char* SDL_GetHint(const char*) { return nullptr; }
static void SDL_Log(const char*, ...) {}
static void* SDL_malloc(size_t n) { return std::malloc(n); }
static void SDL_free(void* p) { std::free(p); }
static void* SDL_memset(void* p, int c, size_t n) { return std::memset(p, c, n); }

namespace r8 {
#include "../src/sdl_ps4_meter.c"
}
// round 7 exactly as package 0107 shipped it (its meter thread is driven by the model below, not created)
struct SDL_Thread {};
#define SDL_THREAD_PRIORITY_HIGH 2
static int SDL_SetThreadPriority(int) { return 0; }
static const char* SDL_GetError() { return ""; }
static SDL_Thread* SDL_CreateThreadInternal(int (*)(void*), const char*, size_t, void*) { return nullptr; }
static void SDL_WaitThread(SDL_Thread*, int*) {}
namespace r7 {
#include "meter_r7_ref.cpp"   // C code, kept as .cpp: included only here, never compiled on its own
}

// ---- the model around it ----
namespace {
using blt2::ps4::kDsPeriodUs;
constexpr double kSrcRate = 33513982.0 / 1024.0;
constexpr int kAppFreq = 33513982 / 1024;   // 32728 (sdl_io.h kAudioFrequency)
constexpr double kSrcPerFrame = kSrcRate * 560190.0 / 33513982.0;
constexpr int kGrain = 1024;
constexpr double kGrainUs = 1e6 * kGrain / 48000.0;
constexpr uint32_t kFloor = 2048;
constexpr double kOverheadUs = 659.0;   // events + app tick between back-to-back frames (0106 frames.csv)

struct Sleep {   // the console's SDL_Delay: the first point of a `grid_us` grid >= now + ms, plus `extra_us` (0..extra, LCG)
    double grid_us = 2000.0, extra_us = 0.0;
    uint32_t lcg = 99;
    double after(double now, double ms) {
        double t = std::ceil((now + ms * 1000.0) / grid_us) * grid_us;
        if (extra_us > 0) {
            lcg = lcg * 1664525u + 1013904223u;
            t += extra_us * double(lcg >> 8) / double(1u << 24);
        }
        return t;
    }
};

struct Queue {   // sdl_io.cpp AudioQueue as the callback sees it
    double count = kFloor;
    uint64_t underruns = 0, calls = 0, taken = 0;
};
Queue g_q;
bool g_started = true;
void app_callback(void*, Uint8* stream, int len) {
    const uint32_t req = uint32_t(len) / 4;
    std::memset(stream, 0, size_t(len));
    ++g_q.calls;
    const double take = std::min<double>(req, std::floor(g_q.count));
    if (take < req && g_started) ++g_q.underruns;
    g_q.count -= take;
    g_q.taken += uint64_t(take);
}

struct Work { double step_us, draw_us; };

enum class Mode { Stock, R7, R8 };
struct Result {
    std::vector<uint32_t> iv;
    uint64_t queue_underruns = 0, catchups = 0, catchup_src = 0, short_grains = 0, grains = 0, pulled = 0, pulls = 0, cb_calls = 0;
    double elapsed_us = 0;
};

Result run(const std::vector<Work>& work, Mode mode, Sleep sl, bool paused = false) {
    g_q = Queue{};
    SDL_AudioDevice dev;
    SDL_AudioStream st{rs_new(kAppFreq, 48000)};
    dev.stream = &st;
    dev.spec.freq = 48000;
    dev.spec.format = 0x8010;
    dev.spec.channels = 2;
    dev.spec.samples = kGrain;
    dev.spec.size = kGrain * 4;
    dev.callbackspec.freq = kAppFreq;
    dev.callbackspec.format = 0x8010;
    dev.callbackspec.channels = 2;
    dev.callbackspec.samples = 1024;
    dev.callbackspec.size = 1024 * 4;
    dev.callbackspec.callback = app_callback;
    dev.mixer_lock = SDL_CreateMutex();
    dev.paused.value = paused ? 1 : 0;
    g_mixer = dev.mixer_lock;
    std::vector<Uint8> grainbuf(kGrain * 4), cbbuf(1024 * 4);
    r8::PS4Meter m8;
    r7::PS4Meter m7;
    r8::ps4m_init(&m8, &dev);
    r7::ps4m_init(&m7, &dev);
    m8.lock = SDL_CreateMutex();
    m7.lock = SDL_CreateMutex();
    std::vector<Sint16> fifo8(size_t(PS4M_FIFO_FRAMES) * 2, 0), buf8(2048, 0);
    m8.buf = buf8.data();
    m8.fifo = fifo8.data();
    m7.buf = cbbuf.data();
    g_meter_lock = mode == Mode::R7 ? m7.lock : m8.lock;
    if (mode == Mode::R8) r8::ps4m_active = &m8;

    Result r;
    double next_take = 0.0, next_tick = 0.0;
    auto audio_until = [&](double t) {   // the device thread (and round 7's meter thread) up to time t
        for (;;) {
            const double nxt = mode == Mode::R7 ? std::min(next_take, next_tick) : next_take;
            if (nxt > t) return;
            g_now = Uint64(nxt);
            if (mode == Mode::R7 && next_tick < next_take) {
                SDL_LockMutex(m7.lock);
                r7::ps4m_tick(&m7, g_now);                           // counts its own pulls (m7.pulls)
                SDL_UnlockMutex(m7.lock);
                next_tick = sl.after(nxt, 1.0);                      // the meter thread's SDL_Delay(1)
                continue;
            }
            int got;
            if (mode == Mode::R7) {
                SDL_LockMutex(m7.lock);
                got = r7::ps4m_take(&m7, g_now, grainbuf.data());
                SDL_UnlockMutex(m7.lock);
            } else if (mode == Mode::R8) {
                SDL_LockMutex(m8.lock);
                got = r8::ps4m_take(&m8, g_now, grainbuf.data());
                SDL_UnlockMutex(m8.lock);
            } else {   // SDL_RunAudio stream path: callback, put, play every full grain
                while (SDL_AudioStreamAvailable(&st) < int(dev.spec.size)) {
                    if (paused) std::memset(cbbuf.data(), 0, cbbuf.size());
                    else app_callback(nullptr, cbbuf.data(), int(cbbuf.size()));
                    SDL_AudioStreamPut(&st, cbbuf.data(), int(cbbuf.size()));
                }
                got = SDL_AudioStreamGet(&st, grainbuf.data(), int(dev.spec.size));
            }
            if (got != int(dev.spec.size)) ++r.short_grains;
            ++r.grains;
            next_take += kGrainUs;
        }
    };
    auto app_lock = [&](double t) {   // sdl_audio_count / try_push: SDL_LockAudioDevice (round 8: the app tick first)
        audio_until(t);
        g_now = Uint64(t);
        if (mode == Mode::R8) r8::ps4m_app_tick(&dev);
    };
    blt2::ps4::PresentPacer pacer;
    double t = 0.0, frac = 0.0, last_present = -1.0, last_wait = 0.0;
    for (size_t i = 0; i < work.size(); ++i) {
        const double start = t;
        const double done = start + kOverheadUs + work[i].step_us + work[i].draw_us;
        double present = done;
        if (mode == Mode::R7 && last_wait >= 1000.0) present = std::max(done, start + 14000.0);   // round 7's hold
        if (mode == Mode::R8) present = std::max(done, 1e6 * pacer.target(start * 1e-6, last_wait < 500.0));
        if (last_present >= 0) r.iv.push_back(uint32_t(present - last_present));
        last_present = present;
        double tt = present + 50.0;
        // drain_audio: the frame's samples (one try_push), then the wait
        frac += kSrcPerFrame;
        const double k = std::floor(frac);
        frac -= k;
        app_lock(tt);
        g_q.count += k;
        app_lock(tt);
        const double w0 = tt;
        while (g_q.count > kFloor && !paused) {
            tt = sl.after(tt, 1.0);
            app_lock(tt);
        }
        last_wait = tt - w0;
        t = tt;
    }
    r.elapsed_us = t;
    r.queue_underruns = g_q.underruns;
    if (mode == Mode::R7) {
        r.catchups = m7.catchups;
        r.catchup_src = m7.catchup_src;
        r.pulled = m7.pulled_src;
        r.pulls = m7.pulls;
    } else {
        r.catchups = m8.catchups;
        r.catchup_src = m8.catchup_src;
        r.pulled = mode == Mode::Stock ? g_q.taken : m8.pulled_src;
        r.pulls = m8.app_pulls;
    }
    r.cb_calls = g_q.calls;
    r8::ps4m_active = nullptr;
    rs_free(st.rs);
    SDL_DestroyMutex(m8.lock);
    SDL_DestroyMutex(m7.lock);
    SDL_DestroyMutex(dev.mixer_lock);
    g_meter_lock = g_mixer = nullptr;
    return r;
}

// the session's paused loop (core_after_present: pause_due += 16,715 us; SDL_Delay(1) until due) with the 0107 pause rows'
// own work (step ~10 us, draw + present ~0.95 ms): the share of intervals near 16 / 17 / 18 ms
std::map<int, double> pause_histogram(Sleep sl, size_t n) {
    std::map<int, double> h;
    double t = 0.0, due = 0.0, last = -1.0;
    for (size_t i = 0; i < n; ++i) {
        const double present = t + 10.0 + 950.0;
        if (last >= 0) h[int(std::lround((present - last) / 1000.0))] += 1.0 / double(n - 1);
        last = present;
        double tt = present + 30.0;
        if (due < tt - 100000.0) due = tt;
        due += kDsPeriodUs;
        while (tt < due) tt = sl.after(tt, 1.0);
        t = tt;
    }
    return h;
}

int g_fail = 0;
void expect(bool c, const char* what) {
    std::printf("  %s: %s\n", c ? "ok  " : "FAIL", what);
    if (!c) ++g_fail;
}
blt2::ps4::PacingVerdict show(const char* name, const Result& r) {
    const auto v = blt2::ps4::pacing_verdict(r.iv);
    const double fps = 1e6 * double(r.iv.size()) / (r.elapsed_us > 0 ? r.elapsed_us : 1);
    std::vector<uint32_t> s = r.iv;
    std::sort(s.begin(), s.end());
    const auto q = [&](double p) { return s.empty() ? 0u : s[std::min(s.size() - 1, size_t(p * double(s.size())))]; };
    std::printf("%-46s %s: %zu intervals, irregular %llu (%.1f %%), late %llu, stalls %llu, run %llu; p50 %u p90 %u us; fps %.3f;\n"
                "%-46s grains %llu (short %llu), catch-ups %llu (%.0f %% of the sound), meter pulls %llu, queue underruns %llu\n",
                name, v.pass ? "PASS" : "FAIL", r.iv.size(), (unsigned long long)v.irregular,
                100.0 * double(v.irregular) / double(std::max<size_t>(1, r.iv.size())), (unsigned long long)v.late,
                (unsigned long long)v.stalls, (unsigned long long)v.longest_run, q(0.5), q(0.9), fps, "",
                (unsigned long long)r.grains, (unsigned long long)r.short_grains, (unsigned long long)r.catchups,
                r.pulled ? 100.0 * double(r.catchup_src) / double(r.pulled) : 0.0, (unsigned long long)r.pulls,
                (unsigned long long)r.queue_underruns);
    return v;
}

std::vector<Work> read_csv(const char* path, std::vector<uint32_t>* recorded) {
    std::vector<Work> w;
    std::ifstream f(path);
    std::string line;
    std::getline(f, line);
    while (std::getline(f, line)) {
        std::stringstream ss(line);
        std::string c[7];
        for (auto& x : c) std::getline(ss, x, ',');
        if (c[4] != "1") continue;   // a paused present (0107: 1,119 rows of ds_frames 0) is not a frame's work
        w.push_back({std::stod(c[2]), std::stod(c[3])});
        if (recorded) recorded->push_back(uint32_t(std::stoul(c[1])));
    }
    return w;
}

std::vector<Work> synthetic(size_t n) {
    std::vector<Work> w;
    uint32_t s = 12345;
    for (size_t i = 0; i < n; ++i) {
        s = s * 1103515245u + 12345u;
        double b = 9000.0 + double((s >> 8) % 4500);   // 9.0 .. 13.5 ms
        if (i % 3000 == 2999) b = 40000.0;              // a slow step (JIT compile, save)
        w.push_back({b, 650.0});
    }
    return w;
}
}  // namespace

int main(int argc, char** argv) {
    int tr[4];
    rs_traits(kAppFreq, 48000, tr);
    std::printf("SDL stream (linked SDL %d.%d.%d): 100-frame put -> %d out, 512 staged -> %d out, fresh 1024-frame put -> %d out\n",
                tr[3] / 10000, tr[3] / 100 % 100, tr[3] % 100, tr[0], tr[1], tr[2]);
    expect(tr[0] == 0 && tr[1] == 0, "the stream stages puts shorter than 512 source frames (SDL 2.0.18 SDL_AudioStreamPut)");
    expect(tr[2] > 700 && tr[2] < 800, "the stream holds back ~512 source frames of resampler padding (1024 in -> ~750 out)");

    std::printf("\n(1) the console's sleep, from the 0107 pause (15.9 / 17.9 ms = 63 / 34 %%, 16.9 ms 5 %%):\n");
    Sleep grid2, grid1;
    grid1.grid_us = 1000.0;
    const auto h2 = pause_histogram(grid2, 1119), h1 = pause_histogram(grid1, 1119);
    auto get = [](const std::map<int, double>& h, int k) { const auto it = h.find(k); return it == h.end() ? 0.0 : it->second; };
    std::printf("  2 ms grid: 16 ms %.0f %%, 17 ms %.0f %%, 18 ms %.0f %%; 1 ms grid: 16 ms %.0f %%, 17 ms %.0f %%, 18 ms %.0f %%\n",
                100 * get(h2, 16), 100 * get(h2, 17), 100 * get(h2, 18), 100 * get(h1, 16), 100 * get(h1, 17), 100 * get(h1, 18));
    expect(std::fabs(get(h2, 16) - 0.63) < 0.08 && std::fabs(get(h2, 18) - 0.34) < 0.08 && get(h2, 17) < 0.1,
           "a 2 ms sleep grid reproduces the 0107 pause intervals");
    expect(get(h1, 17) > 0.5, "a 1 ms grid (round 7's assumption) does not");

    std::vector<Work> w6, w7;
    std::vector<uint32_t> rec6, rec7;
    if (argc > 2) {
        w6 = read_csv(argv[1], &rec6);
        w7 = read_csv(argv[2], &rec7);
        std::printf("\nframe work: 0106 %zu frames (%s), 0107 %zu frames (%s)\n", w6.size(), argv[1], w7.size(), argv[2]);
    } else {
        w6 = w7 = synthetic(36000);
        std::printf("\nframe work: synthetic, %zu frames (pass the 0106 and 0107 frames.csv for the model check)\n", w6.size());
    }

    std::printf("\n(2) SDL's stock loop on the 0106 work:\n");
    auto recorded = [](const std::vector<uint32_t>& iv) {
        Result r{iv};
        for (uint32_t x : iv) r.elapsed_us += x;
        return r;
    };
    if (!rec6.empty()) show("recorded 0106", recorded(rec6));
    const Result stock = run(w6, Mode::Stock, grid2);
    const auto vs = show("model: stock loop", stock);
    expect(!vs.pass && vs.late * 10 > stock.iv.size(), "the stock loop reproduces the 0106 FAIL (recorded: 81 % irregular, 22 % late)");

    std::printf("\n(3) round 7 (meter thread on the 2 ms grid, lead 256, real stream) on the 0107 work:\n");
    if (!rec7.empty()) show("recorded 0107 (playing frames)", recorded(rec7));
    const Result old = run(w7, Mode::R7, grid2);
    const auto vo = show("model: round 7", old);
    expect(!vo.pass && vo.irregular * 4 > old.iv.size(), "round 7 reproduces the 0107 PACING FAIL (recorded: 64 % irregular)");
    expect(old.catchups > old.grains, "round 7: more catch-ups than grains (recorded 67,422 for 28,363)");
    expect(old.catchup_src * 10 > old.pulled * 7, "round 7: catch-ups carry most of the sound (recorded 92 %)");
    expect(old.pulls < old.grains * 2, "round 7: meter pulls about once per grain (recorded 31,875 for 28,363) although it woke every 2 ms");
    std::printf("  round 7 short grains (silenced whole by round 7: the crackle): %llu\n", (unsigned long long)old.short_grains);

    std::printf("\n(4) round 8 (app ticks + device tick, present pacer):\n");
    const char* names[2] = {"model: round 8 on the 0106 work", "model: round 8 on the 0107 work"};
    const std::vector<Work>* ws[2] = {&w6, &w7};
    for (int k = 0; k < 2; ++k) {
        const Result n = run(*ws[k], Mode::R8, grid2);
        const auto v = show(names[k], n);
        expect(v.pass, "round 8: pacing verdict PASS");
        expect(n.queue_underruns == 0, "round 8: no queue underrun");
        expect(n.short_grains == 0, "round 8: every grain full");
        expect(n.catchups == 0, "round 8: no catch-up after the first grain");
        const double fps = 1e6 * double(n.iv.size()) / n.elapsed_us;
        expect(std::fabs(fps - blt2::ps4::kDsRateHz) < 0.05, "round 8: the DS rate (59.83)");
        const double port_src = double(n.grains) * kGrain * kAppFreq / 48000.0;
        expect(std::fabs(double(n.pulled) - port_src) < (kGrain + 2048 + 1100) * kAppFreq / 48000.0,
               "round 8: pulled source frames follow the port's grains (no drift)");
    }
    Sleep grid4, late15, late3;
    grid4.grid_us = 4000.0;
    late15.extra_us = 1500.0;
    late3.extra_us = 3000.0;
    const Result g4 = run(w7, Mode::R8, grid4), l15 = run(w7, Mode::R8, late15), l3 = run(w7, Mode::R8, late3);
    const auto v4 = show("model: round 8, 4 ms sleep grid", g4);
    const auto v15 = show("model: round 8, 2 ms grid + 0..1.5 ms late wake", l15);
    const auto v3 = show("model: round 8, 2 ms grid + 0..3 ms late wake", l3);
    expect(v4.irregular * 100 <= g4.iv.size() && v4.longest_run <= 4 && g4.short_grains == 0 && g4.queue_underruns == 0,
           "round 8 with a 4 ms grid (twice the measured): irregular <= 1 %, no run, no short grain, no underrun");
    expect(v15.irregular * 100 <= l15.iv.size() && v15.longest_run <= 4 && l15.short_grains == 0 && l15.queue_underruns == 0,
           "round 8 with every wake-up up to 1.5 ms late (beyond the measured grid): irregular <= 1 %, no run, no short grain");
    std::printf("  (information: with every wake-up up to 3 ms late the verdict is %s; sound stays whole: short grains %llu, "
                "underruns %llu)\n", v3.pass ? "PASS" : "FAIL", (unsigned long long)l3.short_grains,
                (unsigned long long)l3.queue_underruns);
    Sleep grid1b;
    grid1b.grid_us = 1000.0;
    const Result g1 = run(w7, Mode::R8, grid1b);
    show("model: round 8, 1 ms grid", g1);

    std::printf("\n(5) the stall rule (REV-R7-STALL-RUN):\n");
    {
        std::vector<uint32_t> iv(30000, 16715);
        iv[1000] = 60000;   // one stall, then frames catching up at 13 ms
        for (int k = 1; k <= 10; ++k) iv[size_t(1000 + k)] = 12000;
        const auto a = blt2::ps4::pacing_verdict(iv);
        expect(a.pass && a.stalls == 1 && a.longest_run == 0, "one stall + 10 catch-up frames: PASS (stalls 1, no other run)");
        std::vector<uint32_t> b(30000, 16715);
        for (int k = 0; k < 5; ++k) b[size_t(2000 + k)] = (k % 2) ? 11000 : 23000;   // a 5-long lumpy run
        expect(!blt2::ps4::pacing_verdict(b).pass, "a lumpy run of 5 (long, short, long ...) still FAILS");
        std::vector<uint32_t> c(30000, 16715);
        for (int s = 0; s < 31; ++s) c[size_t(500 + 900 * s)] = 40000;
        expect(!blt2::ps4::pacing_verdict(c).pass, "31 stalls in 30,000 intervals (> 0.1 %) FAIL");
    }

    std::printf("\n(6) round 8's resampler (1 kHz sine, ticks at random times between the grains):\n");
    {
        SDL_AudioDevice dev;
        dev.spec.freq = 48000;
        dev.spec.format = AUDIO_S16SYS;
        dev.spec.channels = 2;
        dev.spec.samples = kGrain;
        dev.spec.size = kGrain * 4;
        dev.callbackspec.freq = kAppFreq;
        dev.callbackspec.format = AUDIO_S16SYS;
        dev.callbackspec.channels = 2;
        dev.callbackspec.samples = 1024;
        dev.callbackspec.size = 4096;
        static uint64_t n_src = 0;
        dev.callbackspec.callback = [](void*, Uint8* b, int len) {
            int16_t* p = reinterpret_cast<int16_t*>(b);
            for (int i = 0; i < len / 4; ++i, ++n_src) {
                const int16_t v = int16_t(std::lround(12000.0 * std::sin(2.0 * M_PI * 1000.0 * double(n_src) / kAppFreq)));
                p[2 * i] = v;
                p[2 * i + 1] = int16_t(-v);
            }
        };
        dev.mixer_lock = SDL_CreateMutex();
        g_mixer = dev.mixer_lock;
        r8::PS4Meter m;
        r8::ps4m_init(&m, &dev);
        m.lock = SDL_CreateMutex();
        g_meter_lock = m.lock;
        std::vector<Sint16> fifo(size_t(PS4M_FIFO_FRAMES) * 2, 0), buf(2048, 0), grain(size_t(kGrain) * 2, 0);
        m.buf = buf.data();
        m.fifo = fifo.data();
        r8::ps4m_active = &m;
        double worst = 0.0, t = 0.0;
        uint64_t out_n = 0, skipped = 0;
        uint32_t lcg = 7;
        const size_t grains = 3000;
        for (size_t g = 0; g < grains; ++g) {
            for (int k = 0; k < 6; ++k) {   // app ticks at random points inside the grain
                lcg = lcg * 1664525u + 1013904223u;
                g_now = Uint64(t + kGrainUs * double(lcg >> 8) / double(1u << 24));
                r8::ps4m_app_tick(&dev);
            }
            t += kGrainUs;
            g_now = Uint64(t);
            SDL_LockMutex(m.lock);
            const int got = r8::ps4m_take(&m, g_now, reinterpret_cast<Uint8*>(grain.data()));
            SDL_UnlockMutex(m.lock);
            if (got != kGrain * 4) ++skipped;
            for (int i = 0; i < kGrain; ++i, ++out_n) {
                // output frame j sits on source frame j * 32728 / 48000 (source frame 0 is the meter's silent frame,
                // the app's first frame is source frame 1)
                const double src = double(out_n) * double(m.step) / 4294967296.0 - 1.0;
                if (src < 2.0) continue;
                const double want = 12000.0 * std::sin(2.0 * M_PI * 1000.0 * src / kAppFreq);
                worst = std::max(worst, std::fabs(double(grain[size_t(2 * i)]) - want));
                worst = std::max(worst, std::fabs(double(grain[size_t(2 * i + 1)]) + want));
            }
        }
        const double used = double(m.used_src), expect_src = double(grains) * kGrain * kAppFreq / 48000.0;
        std::printf("  %zu grains: worst error %.1f of 12000 (cubic), short grains %llu, catch-ups %llu, source used %.0f "
                    "(exact %.1f), app ticks %llu\n", grains, worst, (unsigned long long)skipped, (unsigned long long)m.catchups,
                    used, expect_src, (unsigned long long)m.app_ticks);
        expect(worst < 60.0, "the sine comes through within the cubic's error (no step at a grain or tick boundary)");
        expect(skipped == 0 && m.catchups == 0, "every grain full, no catch-up");
        expect(std::fabs(used - expect_src) < 3.0, "source frames used = port frames * 32728 / 48000 exactly (no drift)");
        r8::ps4m_active = nullptr;
        SDL_DestroyMutex(m.lock);
        SDL_DestroyMutex(dev.mixer_lock);
        g_meter_lock = g_mixer = nullptr;
    }

    std::printf("\n(7) paused device, locks:\n");
    std::vector<Work> few(w7.begin(), w7.begin() + std::min<size_t>(w7.size(), 600));
    const Result pz = run(few, Mode::R8, grid2, true);
    expect(g_q.calls == 0, "paused: the app callback is never called (silence is pulled)");
    expect(pz.short_grains == 0, "paused: every grain full");
    expect(g_lock_violations == 0, "lock order: spin lock, meter lock, mixer lock; never recursive");
    std::printf("audio_meter_test: %s\n", g_fail ? "FAIL" : "OK");
    return g_fail ? 1 : 0;
}
