// ps4/src/ps4_safe_io.cpp -- see ps4_safe_io.h ([3.5 PS4-9]).
#include "ps4_safe_io.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PS4IO_NO_REAL
extern "C" int __real_rename(const char* from, const char* to);   // the link's --wrap=rename (ps4_app.cmake)
#endif

namespace blt2::ps4io {

namespace {

const char* base_of(const char* p) {
    const char* s = std::strrchr(p, '/');
    return s ? s + 1 : p;
}

// where ".tmp" starts in the file name when the name is "<stem>.tmp" or "<stem>.tmp.<digits>"; nullptr otherwise
const char* tmp_mark(const char* path) {
    if (!path) return nullptr;
    const char* name = base_of(path);
    const char* at = nullptr;
    for (const char* q = std::strstr(name, ".tmp"); q; q = std::strstr(q + 1, ".tmp")) at = q;
    if (!at || at == name) return nullptr;
    const char* after = at + 4;
    if (*after == '\0') return at;
    if (*after != '.' || after[1] == '\0') return nullptr;
    for (const char* d = after + 1; *d; ++d) {
        if (*d < '0' || *d > '9') return nullptr;
    }
    return at;
}

}  // namespace

bool is_temp_name(const char* path) { return tmp_mark(path) != nullptr; }

bool is_save_temp_name(const char* path) {
    const char* at = tmp_mark(path);
    if (!at) return false;
    const char* name = base_of(path);
    return at - name > 4 && std::strncmp(at - 4, ".sav", 4) == 0;
}

bool hard_sync_errno(int e) { return e == 5 /*EIO*/ || e == 28 /*ENOSPC*/ || e == 69 /*FreeBSD EDQUOT*/ || e == 122 /*musl EDQUOT*/; }

int safe_rename(const Ops& ops, const char* from, const char* to, Result* out, int* err) {
    Result local;
    Result& r = out ? *out : local;
    r = Result{};
    int e_local = 0;
    int& e = err ? *err : e_local;
    e = 0;
    if (!from || !to) {
        e = 22;   // EINVAL
        return -1;
    }
    if (is_temp_name(from)) {
        const double t0 = ops.now_s();
        const int fd = ops.open_ro(from);
        if (fd < 0) {
            r.sync = Sync::OpenFailed;
            r.sync_errno = -fd;
        } else {
            const int s = ops.fsync_fd(fd);
            ops.close_fd(fd);
            if (s == 0) {
                r.sync = Sync::Synced;
            } else {
                r.sync_errno = s;
                r.sync = hard_sync_errno(s) ? Sync::HardFail : Sync::SoftFail;
            }
        }
        r.sync_ms = (ops.now_s() - t0) * 1e3;
        if (r.sync == Sync::HardFail && is_save_temp_name(from)) {
            r.refused = true;
            e = r.sync_errno;
            return -1;   // the old save stays; the writer sees a failed replace and tries again
        }
    }
    const double t1 = ops.now_s();
    const int rc = ops.rename_fn(from, to);
    r.rename_ms = (ops.now_s() - t1) * 1e3;
    if (rc != 0) {
        r.rename_errno = rc;
        e = rc;
        return -1;
    }
    r.renamed = true;
    return 0;
}

std::string format_line(const char* to, long long bytes, const Result& r, double total_ms) {
    char b[400];
    char size[32] = "? B";
    if (bytes >= 0) std::snprintf(size, sizeof size, "%lld B", bytes);
    char total[64] = "from create not seen";
    if (total_ms >= 0) std::snprintf(total, sizeof total, "%.1f ms from create to done", total_ms);
    char flush[96];
    switch (r.sync) {
        case Sync::Synced: std::snprintf(flush, sizeof flush, "flush %.1f ms", r.sync_ms); break;
        case Sync::OpenFailed: std::snprintf(flush, sizeof flush, "flush skipped: open errno %d", r.sync_errno); break;
        case Sync::SoftFail: std::snprintf(flush, sizeof flush, "flush unsupported: errno %d, renamed anyway", r.sync_errno); break;
        case Sync::HardFail:
            std::snprintf(flush, sizeof flush, r.refused ? "flush FAILED errno %d: the old file stays" : "flush FAILED errno %d, renamed anyway",
                          r.sync_errno);
            break;
        default: std::snprintf(flush, sizeof flush, "no flush"); break;
    }
    if (r.renamed) std::snprintf(b, sizeof b, "disk write: %s %s: %s (%s, rename %.1f ms)", base_of(to), size, total, flush, r.rename_ms);
    else std::snprintf(b, sizeof b, "disk write FAILED: %s %s: %s (%s, rename errno %d)", base_of(to), size, total, flush, r.rename_errno);
    return b;
}

}  // namespace blt2::ps4io

// ---- the console's calls ---------------------------------------------------------------------------------------------------------
namespace {

using namespace blt2::ps4io;

double mono_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int real_open_ro(const char* p) {
    const int fd = ::open(p, O_RDONLY);
    return fd >= 0 ? fd : -(errno ? errno : 1);
}
int real_fsync(int fd) { return ::fsync(fd) == 0 ? 0 : (errno ? errno : 5); }
int real_close(int fd) { return ::close(fd); }
int real_rename(const char* a, const char* b) {
#ifdef PS4IO_NO_REAL
    return std::rename(a, b) == 0 ? 0 : (errno ? errno : 1);
#else
    return __real_rename(a, b) == 0 ? 0 : (errno ? errno : 1);
#endif
}

const Ops kReal{real_open_ro, real_fsync, real_close, real_rename, mono_s};

// the starts of the writes in flight (a writer creates, writes, closes and renames on one thread, so a few slots are plenty)
struct Pending {
    char path[300];
    double t0 = 0.0;
    bool used = false;
};
Pending g_pending[4];
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
void lock() {
    while (g_lock.test_and_set(std::memory_order_acquire)) {
    }
}
void unlock() { g_lock.clear(std::memory_order_release); }

void (*g_log)(const char*) = nullptr;
std::atomic<unsigned> g_writes{0}, g_failed{0}, g_synced{0}, g_soft{0}, g_hard{0}, g_refused{0}, g_logged{0};
std::atomic<double> g_total_ms{0.0}, g_max_ms{0.0};
char g_max_name[64] = "-";

}  // namespace

extern "C" void ps4io_set_log(void (*fn)(const char*)) { g_log = fn; }

extern "C" void ps4io_note_create(const char* path) {
    if (!path || !is_temp_name(path) || std::strlen(path) >= sizeof(Pending::path)) return;
    const double now = mono_s();
    lock();
    Pending* slot = nullptr;
    for (Pending& p : g_pending) {
        if (p.used && std::strcmp(p.path, path) == 0) {
            slot = &p;
            break;
        }
    }
    if (!slot) {
        for (Pending& p : g_pending) {
            if (!p.used) {
                slot = &p;
                break;
            }
        }
    }
    if (!slot) slot = &g_pending[0];   // all busy (nothing leaves a slot for long): the oldest slot goes
    std::strcpy(slot->path, path);
    slot->t0 = now;
    slot->used = true;
    unlock();
}

extern "C" int ps4io_rename(const char* from, const char* to) {
    if (!is_temp_name(from)) {
        const int rc = real_rename(from, to);
        if (rc != 0) errno = rc;
        return rc == 0 ? 0 : -1;
    }
    double t0 = -1.0;
    lock();
    for (Pending& p : g_pending) {
        if (p.used && std::strcmp(p.path, from) == 0) {
            t0 = p.t0;
            p.used = false;
            break;
        }
    }
    unlock();
    long long bytes = -1;
    struct stat st {};
    if (::stat(from, &st) == 0) bytes = static_cast<long long>(st.st_size);
    Result r;
    int err = 0;
    const int rc = safe_rename(kReal, from, to, &r, &err);
    const double total = t0 >= 0 ? (mono_s() - t0) * 1e3 : -1.0;
    ++g_writes;
    if (rc != 0) ++g_failed;
    if (r.sync == Sync::Synced) ++g_synced;
    if (r.sync == Sync::SoftFail || r.sync == Sync::OpenFailed) ++g_soft;
    if (r.sync == Sync::HardFail) ++g_hard;
    if (r.refused) ++g_refused;
    if (total >= 0) {
        g_total_ms.store(g_total_ms.load() + total);
        if (total > g_max_ms.load()) {
            g_max_ms.store(total);
            const char* b = std::strrchr(to, '/');
            std::snprintf(g_max_name, sizeof g_max_name, "%s", b ? b + 1 : to);
        }
    }
    // the first 64 writes are all logged, then the slow ones (> 25 ms) and every failure
    if (g_log && (g_logged.load() < 64 || rc != 0 || total > 25.0)) {
        ++g_logged;
        const std::string line = format_line(to, bytes, r, total);
        g_log(line.c_str());
    }
    if (rc != 0) errno = err ? err : 1;
    return rc == 0 ? 0 : -1;
}

extern "C" void ps4io_summary(char* out, size_t cap) {
    if (!out || cap == 0) return;
    std::snprintf(out, cap, "disk writes so far: %u (%u flushed, %u without a flush, %u hard flush errors, %u refused, %u failed), total %.1f ms, slowest %.1f ms (%s)",
                  g_writes.load(), g_synced.load(), g_soft.load(), g_hard.load(), g_refused.load(), g_failed.load(), g_total_ms.load(),
                  g_max_ms.load(), g_max_name);
}
