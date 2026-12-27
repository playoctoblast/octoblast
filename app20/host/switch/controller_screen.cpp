// app20/host/switch/controller_screen.cpp -- see controller_screen.h ([3.7 X-KONSOL H-118]).
#include "controller_screen.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <utility>

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace blt2::switch_host::controller_screen {
namespace {

using Clock = std::chrono::steady_clock;

std::atomic<bool> g_beside{false}, g_open{false};
std::atomic<double> g_closed_at{-1e9};

double now_s() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }

struct Job {
    std::function<int()> show;
#ifdef __SWITCH__
    Thread thread{};
#else
    std::thread thread;
#endif
    void run() {
        const double t0 = now_s();
        const int rc = show();
        const double t1 = now_s();
        g_closed_at.store(t1);
        g_open.store(false, std::memory_order_release);
        std::fprintf(stderr, "[blt2][switch][ctrl] the system's controller screen closed after %.1f s (rc 0x%x); the game went on behind it\n",
                     t1 - t0, unsigned(rc));
    }
};
std::unique_ptr<Job> g_job;   // the thread that calls request() and shutdown() only (the main loop)

void join() {
    if (!g_job) return;
#ifdef __SWITCH__
    threadWaitForExit(&g_job->thread);
    threadClose(&g_job->thread);
#else
    if (g_job->thread.joinable()) g_job->thread.join();
#endif
    g_job.reset();
}

bool start(std::function<int()> show) {
    join();   // the last one has ended (g_open was false)
    g_job = std::make_unique<Job>();
    g_job->show = std::move(show);
    g_open.store(true);
#ifdef __SWITCH__
    // core 2 below the voice and the in-app LAN server: it only waits for the applet
    const auto entry = [](void* p) { static_cast<Job*>(p)->run(); };
    Result rc = threadCreate(&g_job->thread, entry, g_job.get(), nullptr, 0x10000, 0x3B, 2);
    if (R_FAILED(rc)) rc = threadCreate(&g_job->thread, entry, g_job.get(), nullptr, 0x10000, 0x3B, -2);
    if (R_SUCCEEDED(rc) && R_FAILED(threadStart(&g_job->thread))) {
        threadClose(&g_job->thread);
        rc = MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen);
    }
    if (R_FAILED(rc)) {
        g_open.store(false);
        g_job.reset();
        return false;
    }
#else
    g_job->thread = std::thread([j = g_job.get()] { j->run(); });
#endif
    return true;
}

}  // namespace

void set_beside(bool on) { g_beside.store(on, std::memory_order_relaxed); }
bool open() { return g_open.load(std::memory_order_acquire); }

void shutdown() {
    if (open()) std::fprintf(stderr, "[blt2][switch][ctrl] the app ends: waiting for the system's controller screen to close\n");
    join();
}

int request(std::function<int()> show) {
    if (open()) return 0;                                     // one screen: a change made on it
    const double since = now_s() - g_closed_at.load();
    if (g_beside.load(std::memory_order_relaxed)) {
        if (since < kQuietAfterS) return 0;                   // ... or its result, read a moment later
        std::fprintf(stderr, "[blt2][switch][ctrl] a controller changed in a game that cannot pause: the system's controller screen opens, "
                             "the game goes on\n");
        if (start(show)) return 0;
        std::fprintf(stderr, "[blt2][switch][ctrl] no thread for it: the game stands still until it closes\n");
    }
    return show();
}

}  // namespace blt2::switch_host::controller_screen

#ifdef __SWITCH__
extern "C" {
Result __real_hidLaShowControllerSupportForSystem(HidLaControllerSupportResultInfo* info, const HidLaControllerSupportArg* arg, bool flag);

Result __wrap_hidLaShowControllerSupportForSystem(HidLaControllerSupportResultInfo* info, const HidLaControllerSupportArg* arg, bool flag) {
    if (info) *info = HidLaControllerSupportResultInfo{};
    // the caller's argument and result live on its stack: the thread works on copies
    auto a = std::make_shared<HidLaControllerSupportArg>(*arg);
    return Result(blt2::switch_host::controller_screen::request([a, flag] {
        HidLaControllerSupportResultInfo r{};
        return int(__real_hidLaShowControllerSupportForSystem(&r, a.get(), flag));
    }));
}
}
#endif
