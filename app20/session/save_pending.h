// app20/session/save_pending.h -- [v3.1 SAVEWRITE, PLAN 8.1 ruling 128] the pending-save state of save_file.h.
// Included by EXACTLY the two files that implement it: session/save_file.cpp (desktop) and session/switch/save_file_switch.cpp
// (the Switch fork, whose blt2_save_write_atomic differs). Everything here is independent of how the file is replaced; it
// calls blt2_save_write_atomic() (save_file.h) for that, on the calling thread (sync mode, flush_sync) or on the writer
// thread (async mode). Header-only on purpose: one copy of the debounce / coalescing logic for both builds.
//
// State machine (all under g_mu):
//   note_write     the core finished a save transaction: the newest image replaces the pending one (dirty).
//   tick / flush   dirty and (quiet for quiet_ms, or older than max_age_ms): submit. Async: copy the image into the single
//                  writer slot (a slot still waiting is replaced: coalescing), dirty = false. Sync: write now.
//   writer thread  takes the slot, writes it atomically without the lock, counts the write; a failure sets g_failed.
//   g_failed       the frame loop's next tick / flush_sync turns it back into dirty: the retry, after another quiet period.
//   flush_sync     drain the writer, then write what is still dirty on the calling thread (3 tries). The barrier.
#pragma once
#include "save_file.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

std::mutex g_mu;
std::string g_path;
bool g_read_only = true;
bool g_detached = false, g_detached_warned = false;
bool g_write_through = true;
bool g_async = false;
std::vector<uint8_t> g_pending;   // the newest image noted (kept after a hand-over: a failed write is retried from it)
bool g_dirty = false;             // g_pending is not yet in the file and not yet handed to the writer
uint64_t g_last_change_ms = 0, g_first_dirty_ms = 0;
bool g_have_change_time = false, g_have_first = false;   // stamped by the next flush / tick call (note_write has no clock)
std::atomic<uint64_t> g_writes{0}, g_errors{0};
uint64_t g_pieces = 0;   // BLT2_SAVE_TRACE only

// the writer thread (started by the first async hand-over, joined by blt2_save_reset / process exit)
std::thread g_thread;
std::condition_variable g_cv_work, g_cv_idle;
std::vector<uint8_t> g_slot;
std::string g_slot_path;
bool g_slot_full = false, g_inflight = false, g_stop = false;
bool g_hold = false;     // unit tests only: the writer leaves a handed-over image in the slot (deterministic coalescing)
bool g_failed = false;   // the writer's last write failed (and no later write succeeded)

using Lock = std::unique_lock<std::mutex>;

void log_written(const std::string& path, size_t bytes) {
    std::fprintf(stderr, "[blt2] save written: %s (%zu bytes)\n", path.c_str(), bytes);
}
void log_failed(const std::string& path, const std::string& err) {
    std::fprintf(stderr, "[blt2] save write FAILED: %s: %s\n", path.c_str(), err.c_str());
}

void writer_main() {
    Lock l(g_mu);
    for (;;) {
        g_cv_work.wait(l, [] { return (g_slot_full && !g_hold) || g_stop; });
        if (!g_slot_full) break;   // stopping and nothing handed over (a handed-over image is always written first)
        std::vector<uint8_t> image;
        image.swap(g_slot);
        const std::string path = g_slot_path;
        g_slot_full = false;
        g_inflight = true;
        l.unlock();
        std::string err;
        const bool ok = blt2_save_write_atomic(path, image.data(), image.size(), &err);
        if (ok) log_written(path, image.size());
        else log_failed(path, err);
        l.lock();
        g_inflight = false;
        if (ok) {
            ++g_writes;
            g_failed = false;
        } else {
            ++g_errors;
            g_failed = true;
        }
        g_cv_idle.notify_all();
    }
}

bool start_writer_locked() {
    if (g_thread.joinable()) return true;
    g_stop = false;
    try {
        g_thread = std::thread(writer_main);
    } catch (...) {
        return false;   // no thread: the caller writes synchronously
    }
    return true;
}

// stop and join the writer (an image already in the slot is written first). Not under g_mu while joining.
void stop_writer() {
    std::thread t;
    {
        Lock l(g_mu);
        if (!g_thread.joinable()) return;
        g_hold = false;
        g_stop = true;
        g_cv_work.notify_all();
        t = std::move(g_thread);
    }
    t.join();
    Lock l(g_mu);
    g_stop = false;
}

// a process exit with the writer still running (the CLI never starts one; the app's sessions join it in blt2_save_reset)
struct WriterGuard {
    ~WriterGuard() { stop_writer(); }
} g_writer_guard;

// everything handed over is in the file (or failed): the writer is idle
void drain_locked(Lock& l) {
    if (!g_thread.joinable()) return;
    g_cv_idle.wait(l, [] { return !g_slot_full && !g_inflight; });
}

// the writer's failure comes back as a dirty image to retry (never over a newer pending one, never when detached)
void take_failure_locked() {
    if (!g_failed) return;
    g_failed = false;
    if (!g_dirty && !g_detached && !g_read_only && !g_pending.empty()) {
        g_dirty = true;
        g_have_change_time = false;   // retry after another quiet period: the next tick / flush stamps its own clock
        g_have_first = false;
    }
}

bool write_sync_locked() {
    std::string err;
    if (blt2_save_write_atomic(g_path, g_pending.data(), g_pending.size(), &err)) {
        ++g_writes;
        g_dirty = false;
        log_written(g_path, g_pending.size());
        return true;
    }
    ++g_errors;
    g_have_change_time = false;   // retry after another quiet period (stamped by the next tick / flush)
    log_failed(g_path, err);
    return false;
}

bool submit_locked(Lock& l) {
    if (g_async && start_writer_locked()) {
        g_slot = g_pending;   // a copy: the emulation thread goes on noting the next image
        g_slot_path = g_path;
        g_slot_full = true;   // replaces an image still waiting there: the newest one is the one that matters
        g_dirty = false;
        g_cv_work.notify_one();
        return true;
    }
    drain_locked(l);   // sync mode after async: never two writers at once
    return write_sync_locked();
}

bool flush_locked(Lock& l, uint64_t now_ms, uint64_t quiet_ms, uint64_t max_age_ms) {
    take_failure_locked();
    if (!g_dirty) return false;
    if (!g_have_change_time) {
        g_last_change_ms = now_ms;
        g_have_change_time = true;
    }
    if (!g_have_first) {
        g_first_dirty_ms = now_ms;
        g_have_first = true;
    }
    const bool quiet = quiet_ms == 0 || now_ms < g_last_change_ms || now_ms - g_last_change_ms >= quiet_ms;
    const bool aged = max_age_ms != 0 && now_ms >= g_first_dirty_ms && now_ms - g_first_dirty_ms >= max_age_ms;
    if (!quiet && !aged) return false;
    return submit_locked(l);
}

}  // namespace

void blt2_save_set_write_through(bool on) {
    Lock l(g_mu);
    g_write_through = on;
}

void blt2_save_set_async(bool on) {
    Lock l(g_mu);
    g_async = on;
}

void blt2_save_test_hold_writer(bool hold) {
    Lock l(g_mu);
    g_hold = hold;
    g_cv_work.notify_all();
}

void blt2_save_detach() {
    Lock l(g_mu);
    g_detached = true;
    g_dirty = false;
    g_failed = false;
}

void blt2_save_note_write(const uint8_t* data, uint32_t size) {
    Lock l(g_mu);
    if (g_read_only || !data || size == 0) return;
    if (g_detached) {
        if (!g_detached_warned) {
            std::fprintf(stderr, "[save] historical savestate session is detached; canonical cartridge save "
                                 "was not replaced\n");
            g_detached_warned = true;
        }
        return;
    }
    g_pending.assign(data, data + size);
    static const bool trace = std::getenv("BLT2_SAVE_TRACE") != nullptr;   // test aid: one log line per piece (kill-in-a-burst gates)
    if (trace) std::fprintf(stderr, "[save] piece %llu (%u bytes)\n", (unsigned long long)++g_pieces, (unsigned)size);
    if (!g_dirty) g_have_first = false;   // a new unwritten stretch begins (stamped by the next flush / tick)
    g_dirty = true;
    g_have_change_time = false;
    // write-through (the 1.0 behaviour, and the default of the unit tests): inside the transaction's end, 1.0 io.cpp
    // cart_sram_spi_write; a failure stays pending and is retried by the frame loop's tick
    if (g_write_through) flush_locked(l, 0, 0, 0);
}

bool blt2_save_flush(uint64_t now_ms, uint64_t quiet_ms) {
    Lock l(g_mu);
    return flush_locked(l, now_ms, quiet_ms, 0);
}

bool blt2_save_tick(uint64_t now_ms) {
    Lock l(g_mu);
    if (g_write_through) return flush_locked(l, now_ms, 0, 0);   // as before: a failed write-through retries each frame
    return flush_locked(l, now_ms, kBlt2SaveQuietMs, kBlt2SaveMaxAgeMs);
}

bool blt2_save_flush_sync() {
    Lock l(g_mu);
    drain_locked(l);
    take_failure_locked();
    if (!g_dirty) return true;
    constexpr int kTries = 3;
    for (int i = 0; i < kTries; ++i) {
        if (write_sync_locked()) return true;
        if (i + 1 < kTries) {
            l.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            l.lock();
            if (!g_dirty) return true;   // someone else wrote it meanwhile
        }
    }
    return false;
}

bool blt2_save_pending() {
    Lock l(g_mu);
    return g_dirty || g_slot_full || g_inflight || g_failed;
}

uint64_t blt2_save_writes() { return g_writes.load(); }
uint64_t blt2_save_errors() { return g_errors.load(); }

// U3 A1 (R1)
void blt2_save_reset() {
    stop_writer();
    Lock l(g_mu);
    g_path.clear();
    g_read_only = true;
    g_detached = false;
    g_detached_warned = false;
    g_write_through = true;
    g_async = false;
    g_pending.clear();
    g_dirty = false;
    g_last_change_ms = g_first_dirty_ms = 0;
    g_have_change_time = g_have_first = false;
    g_slot.clear();
    g_slot_path.clear();
    g_slot_full = g_inflight = false;
    g_failed = false;
    g_hold = false;
    g_writes = 0;
    g_errors = 0;
    g_pieces = 0;
}
