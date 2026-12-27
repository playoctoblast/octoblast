// app20/host/switch/session_zero_alloc.cpp -- RC 2.2 console fix (see session_zero_alloc.h).
#include "session_zero_alloc.h"

#include <chrono>
#include <cstring>
#include <new>

namespace blt2::switch_host::zero_alloc {
namespace {

// Per thread: only the thread that opened the window (the main thread, building the session) gets zeroed blocks; the
// audio, network and pad threads keep allocating as before.
thread_local Stats* t_window = nullptr;
thread_local int t_nest = 0;
// [v3.1 SWBOOT] the window's opening and its last allocation (steady clock, ns): the timeline's time base
thread_local int64_t t_open_ns = 0;
thread_local int64_t t_last_ns = 0;

int64_t now_ns() noexcept {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint32_t clamp_us(int64_t ns) noexcept {
    if (ns <= 0) return 0;
    const int64_t us = ns / 1000;
    return us > int64_t(UINT32_MAX) ? UINT32_MAX : uint32_t(us);
}

}  // namespace

Window::Window() noexcept {
    t0_ns_ = now_ns();
    t_open_ns = t0_ns_;
    t_last_ns = t0_ns_;
    t_window = &stats_;
}
Window::~Window() { t_window = nullptr; }

uint32_t Window::elapsed_us() const noexcept { return clamp_us(now_ns() - t0_ns_); }

Nest::Nest() noexcept { ++t_nest; }
Nest::~Nest() { --t_nest; }

void* on_alloc(void* p, std::size_t n) noexcept {
    Stats* w = t_window;
    if (p != nullptr && w != nullptr && t_nest == 0) {
        const int64_t t0 = now_ns();
        std::memset(p, 0, n);   // in its own function: the caller's lifetime DSE cannot remove it
        const int64_t t1 = now_ns();
        ++w->allocations;
        w->bytes += n;
        // [v3.1 SWBOOT] measurement only: the zero-fill's time and the construct's timeline
        w->zero_ns += uint64_t(t1 - t0);
        const uint32_t gap_us = clamp_us(t0 - t_last_ns);
        if (n >= kBigBlock || gap_us >= kGapUs) {
            if (w->events < kMaxEvents) {
                Event& e = w->timeline[w->events++];
                e.t_us = clamp_us(t0 - t_open_ns);
                e.gap_us = gap_us;
                e.bytes = n;
                e.zero_us = clamp_us(t1 - t0);
            } else {
                ++w->events_dropped;
            }
        }
        t_last_ns = t1;
        w->last_us = clamp_us(t1 - t_open_ns);
    }
    return p;
}

}  // namespace blt2::switch_host::zero_alloc

#ifdef __SWITCH__
// The link wraps (host/switch/CMakeLists.txt): every reference to these operator new forms in the program (the core,
// session/, app/, libstdc++ itself) lands here; __real_X is libsupc++'s X. The forms are the ones the RC ELF links
// (nm: new, new[], new(nothrow), new[](nothrow), new(align_val_t)); the NDS comes from new(align_val_t)
// (session/emu_session.cpp new_console_zeroed). A form the program starts to use later is not zeroed until it is added
// here and in CMakeLists.txt (check: nm -C of the ELF lists every operator new it links).
using blt2::switch_host::zero_alloc::Nest;
using blt2::switch_host::zero_alloc::on_alloc;

extern "C" {

void* __real__Znwm(std::size_t n);
void* __real__Znam(std::size_t n);
void* __real__ZnwmRKSt9nothrow_t(std::size_t n, const std::nothrow_t& nt) noexcept;
void* __real__ZnamRKSt9nothrow_t(std::size_t n, const std::nothrow_t& nt) noexcept;
void* __real__ZnwmSt11align_val_t(std::size_t n, std::align_val_t al);

void* __wrap__Znwm(std::size_t n) {
    void* p;
    {
        Nest nest;
        p = __real__Znwm(n);
    }
    return on_alloc(p, n);
}

void* __wrap__Znam(std::size_t n) {
    void* p;
    {
        Nest nest;
        p = __real__Znam(n);
    }
    return on_alloc(p, n);
}

void* __wrap__ZnwmRKSt9nothrow_t(std::size_t n, const std::nothrow_t& nt) noexcept {
    void* p;
    {
        Nest nest;
        p = __real__ZnwmRKSt9nothrow_t(n, nt);
    }
    return on_alloc(p, n);
}

void* __wrap__ZnamRKSt9nothrow_t(std::size_t n, const std::nothrow_t& nt) noexcept {
    void* p;
    {
        Nest nest;
        p = __real__ZnamRKSt9nothrow_t(n, nt);
    }
    return on_alloc(p, n);
}

void* __wrap__ZnwmSt11align_val_t(std::size_t n, std::align_val_t al) {
    void* p;
    {
        Nest nest;
        p = __real__ZnwmSt11align_val_t(n, al);
    }
    return on_alloc(p, n);
}

}  // extern "C"
#endif
