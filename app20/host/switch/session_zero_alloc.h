// app20/host/switch/session_zero_alloc.h -- RC 2.2 console fix: every session of a launch is built from zeroed memory.
//
// Bug (owner's console, 1 Nov; docs/evidence/console_rc22/t2crash, P5 x I5): the first session of a launch plays; after
// "Oyundan çık" the second session start crashes every time in melonDS::GPU::SyncAllVRAMCaptures() (GPU::GPU ->
// SetRenderer -> Rend->SyncVRAMCapture with Rend still null, far 0). GPU.h declares "u16 VRAMCaptureBlockFlags[16];"
// without an initialiser and the constructor reads it before any Reset. session/emu_session.cpp new_console_zeroed
// (U3 A1) zero-fills the NDS memory before the placement new, but devkitA64's GCC 16 deletes that memset: the object's
// lifetime starts at the placement new, so a store before it is dead to GCC (-flifetime-dse, on by default; the RC ELF
// calls operator new and then NDS::NDS with nothing in between; clang on macOS keeps the memset). On macOS and Windows the
// 94 MB block is fresh zero pages anyway; on the Switch newlib's malloc hands back the first session's freed block with
// its capture flags still set (bit 15 IsCapture, bit 13 Synced clear). Reproduced on the desktop core:
// docs/evidence/console_rc22/repro.
//
// Fix, in the Switch host only (no core patch, session or desktop identity file changes, so the room class stays): the
// program's operator new forms are link-wrapped (host/switch/CMakeLists.txt) and, while a Window is open on the calling
// thread (main_switch.cpp start_session: around EngineSession::create), every block they return to that thread is
// zero-filled, as the launch's first session (fresh heap) and the desktop OSes (fresh pages) get it. The NDS, its
// separately allocated parts and everything else the construction allocates included. Other threads are not touched.
//
// [v3.1 SWBOOT] (docs/v31/w1_SWBOOT.md) the window also times what it sees: the time spent zero-filling, and a timeline
// of the construct (the blocks of at least 1 MiB, and every block that comes after a gap of at least 5 ms without any
// allocation: the gaps are where the construct reads files, hashes the ROM or calls the kernel). Logged by
// main_switch.cpp start_session ("[blt2][switch][swboot] construct timeline"). Measurement only: the zeroing itself
// is unchanged.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace blt2::switch_host::zero_alloc {

// one timeline entry: a block of >= kBigBlock bytes, or a block after a gap of >= kGapUs without any allocation
struct Event {
    uint32_t t_us = 0;      // when the block was handed out, from the window's opening
    uint32_t gap_us = 0;    // time since the previous allocation of the window (or since its opening)
    uint64_t bytes = 0;     // the block's requested size
    uint32_t zero_us = 0;   // its zero-fill
};

inline constexpr uint64_t kBigBlock = 1u << 20;
inline constexpr uint32_t kGapUs = 5000;
inline constexpr size_t kMaxEvents = 48;

struct Stats {
    uint64_t allocations = 0;   // blocks zero-filled
    uint64_t bytes = 0;         // their requested sizes
    // [v3.1 SWBOOT] timing (measurement only)
    uint64_t zero_ns = 0;               // total time in the zero-fill
    uint32_t last_us = 0;               // the last allocation, from the window's opening
    uint32_t events = 0;                // timeline entries recorded (at most kMaxEvents kept)
    uint32_t events_dropped = 0;        // entries that did not fit
    std::array<Event, kMaxEvents> timeline{};
};

// Opens the zeroing window on the calling thread for its lifetime. Not nestable (one session is built at a time).
class Window {
public:
    Window() noexcept;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    const Stats& stats() const noexcept { return stats_; }
    // [v3.1 SWBOOT] microseconds since the window opened (the construct's length when read just before closing it)
    uint32_t elapsed_us() const noexcept;

private:
    Stats stats_;
    int64_t t0_ns_ = 0;
};

// The two halves of each wrapper (session_zero_alloc.cpp), public for the host unit test, which has no link wraps.
// Nest marks a call into the real allocation function: libsupc++'s new[] and nothrow forms call operator new(size_t)
// themselves, which is wrapped too, and the block must be zeroed and counted once. on_alloc zero-fills and counts p
// (n bytes) when this thread has an open window and no Nest is active, and returns p.
struct Nest {
    Nest() noexcept;
    ~Nest();
};
void* on_alloc(void* p, std::size_t n) noexcept;

}  // namespace blt2::switch_host::zero_alloc
