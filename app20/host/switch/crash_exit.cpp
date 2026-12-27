// app20/host/switch/crash_exit.cpp -- G06 fix F4 (see crash_exit.h).
#include "crash_exit.h"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <exception>

#ifdef __SWITCH__
#include <switch.h>
// [V3-SWFILTER] the NRO's first byte (libnx crt0, a .text symbol, so the PIE relocation gives its run-time address).
// Until 4 Nov this read __start__, which switch.ld defines as the ABSOLUTE symbol 0: every record said base=0x0.
extern "C" char _start;
#endif

namespace blt2::switch_host::crash {
namespace {

struct Out {
    char* p;
    size_t cap;
    size_t n;
};

void put_char(Out& o, char c) noexcept {
    if (o.n + 1 < o.cap) {
        o.p[o.n++] = c;
    }
}

void put(Out& o, const char* s) noexcept {
    if (s == nullptr) {
        return;
    }
    for (; *s != '\0'; ++s) {
        put_char(o, *s);
    }
}

// Printable ASCII only, at most `max` characters, so one record stays one line.
void put_clean(Out& o, const char* s, size_t max) noexcept {
    if (s == nullptr) {
        return;
    }
    for (size_t i = 0; s[i] != '\0' && i < max; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        put_char(o, (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?');
    }
}

void put_hex(Out& o, uint64_t v) noexcept {
    char b[16];
    int n = 0;
    do {
        const unsigned d = static_cast<unsigned>(v & 0xFu);
        b[n++] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
        v >>= 4;
    } while (v != 0 && n < 16);
    put(o, "0x");
    while (n > 0) {
        put_char(o, b[--n]);
    }
}

void put_dec(Out& o, int64_t sv) noexcept {
    uint64_t v = sv < 0 ? static_cast<uint64_t>(-(sv + 1)) + 1u : static_cast<uint64_t>(sv);
    if (sv < 0) {
        put_char(o, '-');
    }
    char b[20];
    int n = 0;
    do {
        b[n++] = static_cast<char>('0' + (v % 10u));
        v /= 10u;
    } while (v != 0 && n < 20);
    while (n > 0) {
        put_char(o, b[--n]);
    }
}

// " name=0x... (elf+0x...)": the ELF address when the value lies above the load address
void put_addr(Out& o, const char* name, uint64_t v, uint64_t base) noexcept {
    put(o, name);
    put_hex(o, v);
    if (base != 0 && v >= base) {
        put(o, " (elf+");
        put_hex(o, v - base);
        put(o, ")");
    }
}

std::atomic<bool> g_session_live{false};
std::atomic<const char*> g_build{nullptr};

#ifdef __SWITCH__
std::atomic<int> g_dying{0};
std::atomic<uint64_t> g_main_tid{0};
char g_line[1024];   // static: the exception stack is small
// libnx sends FS_MAX_PATH bytes of every path, so the path lives in a buffer of that size (as switch20's handler)
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP && defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
const char kCrashPath[FS_MAX_PATH] = "/switch/octoblast/crash.log";   // [v3 polish 1] the v3 channel's own folder (F9)
#elif defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
const char kCrashPath[FS_MAX_PATH] = "/switch/octoblast_test/crash.log";   // [v3 r-host] the v3 TEST NRO's folder (ruling 85)
#else
const char kCrashPath[FS_MAX_PATH] = "/switch/blt2_20/crash.log";
#endif
constexpr s64 kMaxLogBytes = 64 * 1024;   // bounded: no 48 MB crash file again (E10 SW-1e)

uint64_t current_thread_id() noexcept {
    u64 id = 0;
    svcGetThreadId(&id, CUR_THREAD_HANDLE);
    return id;
}

// The FS service directly: no newlib FILE (its locks may be held by the thread that crashed).
void fs_append(const char* data, size_t n) noexcept {
    if (n == 0) {
        return;
    }
    FsFileSystem* fs = fsdevGetDeviceFileSystem("sdmc");
    if (fs == nullptr) {
        return;
    }
    fsFsCreateFile(fs, kCrashPath, 0, 0);   // fails when it exists: fine
    FsFile f;
    if (R_FAILED(fsFsOpenFile(fs, kCrashPath, FsOpenMode_Write | FsOpenMode_Append, &f))) {
        return;
    }
    s64 size = 0;
    if (R_SUCCEEDED(fsFileGetSize(&f, &size)) && size < kMaxLogBytes) {
        fsFileWrite(&f, size, data, static_cast<u64>(n), FsWriteOption_Flush);
    }
    fsFileClose(&f);
}
#endif

void on_sigabrt(int) {
    Record r;
    r.kind = "sigabrt";
    r.caller = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    die(r);
}

[[noreturn]] void on_terminate() noexcept {
    Record r;
    r.kind = "terminate";
    try {
        if (std::exception_ptr e = std::current_exception()) {
            std::rethrow_exception(e);
        }
        r.detail = "std::terminate without an active exception";
    } catch (const std::exception& e) {
        r.detail = e.what();
        die(r);   // inside the handler: e.what() stays valid
    } catch (...) {
        r.detail = "exception of a non-std type";
    }
    die(r);
}

}  // namespace

const char* banner() noexcept {
#if defined(BLT2_V3_SETUP) && BLT2_V3_SETUP && defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
    return "=== Octoblast 3.7 Switch crash: ";        // the friends' (live) NRO
#elif defined(BLT2_V3_SETUP) && BLT2_V3_SETUP
    return "=== Octoblast 3.7 Switch TEST crash: ";   // the TEST NRO (sdmc:/switch/octoblast_test/)
#else
    return "=== BLT2 2.2 Switch crash: ";
#endif
}

size_t format_record(char* out, size_t cap, const Record& r) noexcept {
    if (out == nullptr || cap == 0) {
        return 0;
    }
    Out o{out, cap, 0};
    put(o, banner());
    put_clean(o, r.kind, 32);
    put(o, " thread=");
    put_hex(o, r.thread_id);
    put(o, r.main_thread ? " (main)" : " (worker)");
    put(o, " session_live=");
    put(o, r.session_live ? "1" : "0");
    if (r.kind != nullptr && r.kind[0] == 'e' && r.kind[1] == 'x' && r.kind[2] == 'i' && r.kind[3] == 't' &&
        r.kind[4] == '\0') {
        put(o, " rc=");
        put_dec(o, r.rc);
    }
    if (r.caller != 0) {
        put_addr(o, " caller=", r.caller, r.base);
    }
    if (r.has_regs) {
        put(o, " error_desc=");
        put_hex(o, r.error_desc);
        put_addr(o, " pc=", r.pc, r.base);
        put_addr(o, " lr=", r.lr, r.base);
        put(o, " sp=");
        put_hex(o, r.sp);
        put(o, " far=");
        put_hex(o, r.far);
    }
    if (r.detail != nullptr) {
        put(o, " detail='");
        put_clean(o, r.detail, 200);
        put(o, "'");
    }
    put(o, " base=");
    put_hex(o, r.base);
    if (r.build != nullptr && r.build[0] != '\0') {
        put(o, " build=");
        put_clean(o, r.build, 16);   // the identity's first 16 hex digits
    }
    put_char(o, '\n');
    o.p[o.n] = '\0';
    return o.n;
}

void set_session_live(bool live) noexcept {
    g_session_live.store(live, std::memory_order_release);
}

bool session_live() noexcept {
    return g_session_live.load(std::memory_order_acquire);
}

void install(const char* build) noexcept {
    g_build.store(build, std::memory_order_release);
#ifdef __SWITCH__
    g_main_tid.store(current_thread_id(), std::memory_order_release);
#endif
    std::signal(SIGABRT, on_sigabrt);
    std::set_terminate(on_terminate);
}

void die(Record& r) noexcept {
#ifdef __SWITCH__
    if (g_dying.fetch_add(1, std::memory_order_acq_rel) != 0) {
        for (int i = 0; i < 100; ++i) {
            svcSleepThread(10'000'000LL);   // the first record is being written; the process ends with it
        }
        svcExitProcess();
    }
    r.thread_id = current_thread_id();
    r.main_thread = r.thread_id == g_main_tid.load(std::memory_order_acquire);
    r.session_live = g_session_live.load(std::memory_order_acquire);
    r.base = reinterpret_cast<uint64_t>(&_start);
    r.build = g_build.load(std::memory_order_acquire);
    const size_t n = format_record(g_line, sizeof g_line, r);
    fs_append(g_line, n);
    svcExitProcess();
#else
    (void)r;
    std::_Exit(70);
#endif
}

void on_cpu_exception(const void* dump) noexcept {
    Record r;
    r.kind = "cpu_exception";
#ifdef __SWITCH__
    if (dump != nullptr) {
        const auto* ctx = static_cast<const ThreadExceptionDump*>(dump);
        r.has_regs = true;
        r.error_desc = ctx->error_desc;
        r.pc = ctx->pc.x;
        r.lr = ctx->lr.x;
        r.sp = ctx->sp.x;
        r.far = ctx->far.x;
    }
#else
    (void)dump;
#endif
    die(r);
}

}  // namespace blt2::switch_host::crash

#ifdef __SWITCH__
// The link wraps (host/switch/CMakeLists.txt): every reference to abort / _exit in the program (libc, libstdc++, the
// core, session/) lands here; __real__exit is libc's _exit (libnx's exit back to hbloader).
extern "C" {

[[noreturn]] void __real__exit(int rc);

[[noreturn]] void __wrap_abort(void) {
    blt2::switch_host::crash::Record r;
    r.kind = "abort";
    r.caller = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    blt2::switch_host::crash::die(r);
}

[[noreturn]] void __wrap__exit(int rc) {
    using namespace blt2::switch_host::crash;
    if (!session_live() && current_thread_id() == g_main_tid.load(std::memory_order_acquire)) {
        __real__exit(rc);   // the normal way out: main thread, no JIT mapping -> hbmenu
    }
    Record r;
    r.kind = "exit";
    r.rc = rc;
    r.caller = reinterpret_cast<uint64_t>(__builtin_return_address(0));
    die(r);
}

}  // extern "C"
#endif
