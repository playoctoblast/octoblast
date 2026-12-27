// ps4/tests/stdio_lock_test.cpp -- [3.5 PS4-COKME-1] host test of ps4/src/ps4_stdio_lock.c (the console's stdio locks).
//
// The wraps are compiled unchanged; the __real_* functions they call are this file's MODELS:
//   * a model of musl's UNBUFFERED stream (stderr on the console): the call lends the FILE an 80-byte buffer on its own stack,
//     writes the text in small pieces bounded by the FILE's wend, and gives the buffer back at the end. Without a lock two
//     threads mix the pointers of two stacks; with the wraps every call runs alone. Mode --unlocked-model calls the model
//     directly (no wrap): under -fsanitize=address it is expected to die with a stack-buffer-overflow (the 03.58 crash, on the
//     desk); host_tests.sh does not run that mode, the job report does.
//   * overlap detectors for the other functions (an "inside" count per FILE, a list count for fopen / fclose / fflush(NULL)),
//   * recursion like musl's: fclose calls fflush, puts calls fputs (cross-object calls the link wraps).
// Usage: stdio_lock_test [--unlocked-model] [--rounds N] [--seed S]
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "ps4_stdio_lock.h"

extern "C" {
int __wrap_vfprintf(FILE* f, const char* fmt, va_list ap);
int __wrap_fprintf(FILE* f, const char* fmt, ...);
int __wrap_printf(const char* fmt, ...);
int __wrap_fputs(const char* s, FILE* f);
int __wrap_puts(const char* s);
int __wrap_fputc(int c, FILE* f);
int __wrap_putchar(int c);
size_t __wrap_fwrite(const void* p, size_t sz, size_t n, FILE* f);
int __wrap_fflush(FILE* f);
FILE* __wrap_fopen(const char* path, const char* mode);
FILE* __wrap_fdopen(int fd, const char* mode);
int __wrap_fclose(FILE* f);
int __wrap_setvbuf(FILE* f, char* buf, int mode, size_t size);
}

namespace {

int g_fail = 0;
#define CHECK(c)                                                                         \
    do {                                                                                 \
        if (!(c)) {                                                                      \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);           \
            ++g_fail;                                                                    \
        }                                                                                \
    } while (0)

std::atomic<unsigned> g_jitter_seed{1};
void jitter() {   // a short, random pause inside a "real" function: widens every race window
    thread_local std::minstd_rand r(g_jitter_seed.fetch_add(7919));
    const unsigned k = r() % 8;
    if (k == 0) std::this_thread::yield();
    else if (k == 1) std::this_thread::sleep_for(std::chrono::microseconds(r() % 30));
}

// ---- the model FILE ---------------------------------------------------------------------------------------------------
struct MFile {
    // musl-like write state (the unbuffered model uses buf_size 0 at rest)
    unsigned char* buf = nullptr;
    size_t buf_size = 0;
    unsigned char* wpos = nullptr;
    unsigned char* wend = nullptr;
    unsigned char* wbase = nullptr;
    std::string sink;              // what reached the "fd" (only touched while the model holds the stream)
    std::atomic<int> inside{0};    // calls running on this FILE now
    std::atomic<int> overlaps{0};  // a call found another one inside
    bool open = true;
};

std::mutex g_reg_m;                        // the test's own registry lock (never held while a model runs)
std::map<const void*, MFile*> g_reg;       // FILE* -> model
std::atomic<int> g_list_inside{0}, g_list_overlaps{0};
std::vector<MFile*> g_open_list;           // the model of musl's open-file list: edited WITHOUT a lock (the wraps must serialise)

MFile* model_of(FILE* f) {
    std::lock_guard<std::mutex> g(g_reg_m);
    auto it = g_reg.find(f);
    if (it != g_reg.end()) return it->second;
    MFile* m = new MFile();
    g_reg[f] = m;
    return m;
}

struct Inside {   // overlap detector of one FILE
    MFile* m;
    explicit Inside(MFile* x) : m(x) {
        if (m->inside.fetch_add(1) != 0) m->overlaps.fetch_add(1);
    }
    ~Inside() { m->inside.fetch_sub(1); }
};

void flush_model(MFile* m) {   // the buffered bytes go to the sink, the buffer is empty again
    if (m->wbase && m->wpos > m->wbase) m->sink.append(reinterpret_cast<char*>(m->wbase), size_t(m->wpos - m->wbase));
    m->wpos = m->wbase = m->buf;
    m->wend = m->buf ? m->buf + m->buf_size : nullptr;
}

// write len bytes the way an unlocked musl stream does: room is judged by wend - wpos, then copied at wpos
void model_write(MFile* m, const char* s, size_t len) {
    if (!m->buf) {   // unbuffered and no buffer lent (fputs / fwrite / fputc on the model): straight to the "fd"
        jitter();
        m->sink.append(s, len);
        return;
    }
    while (len) {
        const size_t piece = len < 7 ? len : 7;
        jitter();
        if (!m->wend || static_cast<ptrdiff_t>(piece) > m->wend - m->wpos) flush_model(m);
        jitter();
        std::memcpy(m->wpos, s, piece);   // the stack-buffer-overflow of the unlocked model happens HERE
        m->wpos += piece;
        s += piece;
        len -= piece;
    }
}

// the unbuffered vfprintf model: an 80-byte buffer on THIS call's stack lent to the FILE for the call
__attribute__((noinline)) int model_vfprintf_unbuffered(MFile* m, const char* fmt, va_list ap) {
    unsigned char internal_buf[80];
    char text[400];
    const int n = std::vsnprintf(text, sizeof text, fmt, ap);
    unsigned char* saved = nullptr;
    const bool lend = m->buf_size == 0;
    if (lend) {
        saved = m->buf;
        m->buf = internal_buf;
        m->buf_size = sizeof internal_buf;
        m->wpos = m->wbase = m->wend = nullptr;
    }
    model_write(m, text, n > 0 ? size_t(n) < sizeof text ? size_t(n) : sizeof text - 1 : 0);
    if (lend) {
        flush_model(m);
        m->buf = saved;
        m->buf_size = 0;
        m->wpos = m->wbase = m->wend = nullptr;
    }
    return n;
}

}  // namespace

// ---- the __real_* models the wraps call ---------------------------------------------------------------------------------
extern "C" {
int __real_vfprintf(FILE* f, const char* fmt, va_list ap) {
    MFile* m = model_of(f);
    Inside in(m);
    return model_vfprintf_unbuffered(m, fmt, ap);
}
int __real_fputs(const char* s, FILE* f) {
    MFile* m = model_of(f);
    Inside in(m);
    model_write(m, s, std::strlen(s));
    return 0;
}
int __real_fwrite_bytes(FILE* f, const void* p, size_t n) {   // helper (not a wrap target)
    MFile* m = model_of(f);
    Inside in(m);
    model_write(m, static_cast<const char*>(p), n);
    return int(n);
}
int __real_puts(const char* s) {   // musl: puts -> fputs (another object: wrapped -> same stripe, recursion) + '\n'
    __wrap_fputs(s, stdout);
    return __wrap_fputc('\n', stdout) == '\n' ? 0 : -1;
}
int __real_fputc(int c, FILE* f) {
    const char ch = static_cast<char>(c);
    __real_fwrite_bytes(f, &ch, 1);
    return c;
}
int __real_putchar(int c) { return __real_fputc(c, stdout); }
size_t __real_fwrite(const void* p, size_t sz, size_t n, FILE* f) {
    __real_fwrite_bytes(f, p, sz * n);
    return n;
}
int __real_fflush(FILE* f) {
    if (!f) {   // every open FILE: no call may be inside any of them, and nobody may edit the list
        if (g_list_inside.fetch_add(1) != 0) g_list_overlaps.fetch_add(1);
        std::vector<MFile*> all;
        {
            std::lock_guard<std::mutex> g(g_reg_m);
            for (auto& kv : g_reg) all.push_back(kv.second);
        }
        for (MFile* m : all) {
            if (m->inside.load() != 0) m->overlaps.fetch_add(1);
            jitter();
        }
        g_list_inside.fetch_sub(1);
        return 0;
    }
    MFile* m = model_of(f);
    Inside in(m);
    jitter();
    return 0;
}
wint_t __real_fputwc(wchar_t c, FILE* f) {
    __real_fputc(int(c & 0x7f), f);
    return wint_t(c);
}
int __real_vfwprintf(FILE* f, const wchar_t*, va_list) {
    MFile* m = model_of(f);
    Inside in(m);
    return 0;
}
static std::atomic<uintptr_t> g_next_fake{0x10000};
FILE* __real_fopen(const char*, const char*) {   // adds to the unlocked open-file list
    if (g_list_inside.fetch_add(1) != 0) g_list_overlaps.fetch_add(1);
    FILE* f = reinterpret_cast<FILE*>(g_next_fake.fetch_add(0x40));
    MFile* m = model_of(f);
    jitter();
    g_open_list.push_back(m);
    g_list_inside.fetch_sub(1);
    return f;
}
FILE* __real_fdopen(int, const char* mode) { return __real_fopen("fd", mode); }
int __real_fclose(FILE* f) {   // musl: fclose -> fflush(f) (wrapped: stripe recursion), then unlink from the list
    __wrap_fflush(f);
    if (g_list_inside.fetch_add(1) != 0) g_list_overlaps.fetch_add(1);
    MFile* m = model_of(f);
    jitter();
    for (size_t i = 0; i < g_open_list.size(); ++i)
        if (g_open_list[i] == m) {
            g_open_list.erase(g_open_list.begin() + long(i));
            break;
        }
    m->open = false;
    g_list_inside.fetch_sub(1);
    return 0;
}
int __real_setvbuf(FILE* f, char*, int, size_t) {
    MFile* m = model_of(f);
    Inside in(m);
    return 0;
}
}

namespace {

int total_overlaps() {
    int n = 0;
    std::lock_guard<std::mutex> g(g_reg_m);
    for (auto& kv : g_reg) n += kv.second->overlaps.load();
    return n;
}

// lines written by many threads at once must come out whole: "<tag>:<thread>:<i>:<padding>\n"
bool lines_whole(const std::string& sink, int threads, int per_thread, int* lines_out) {
    int lines = 0;
    size_t at = 0;
    while (at < sink.size()) {
        const size_t nl = sink.find('\n', at);
        if (nl == std::string::npos) return false;
        const std::string l = sink.substr(at, nl - at);
        int t = -1, i = -1;
        char pad[300];
        if (std::sscanf(l.c_str(), "L:%d:%d:%299s", &t, &i, pad) != 3) return false;
        if (t < 0 || t >= threads || i < 0 || i >= per_thread || std::strlen(pad) != size_t(40 + (i % 50))) return false;
        ++lines;
        at = nl + 1;
    }
    *lines_out = lines;
    return true;
}

void stderr_like_round(bool through_wraps, int threads, int per_thread) {
    FILE* f = reinterpret_cast<FILE*>(uintptr_t(0x7000));   // a FILE used ONLY as the unbuffered model (like stderr)
    MFile* m = model_of(f);
    m->sink.clear();
    std::vector<std::thread> ts;
    for (int t = 0; t < threads; ++t)
        ts.emplace_back([=] {
            for (int i = 0; i < per_thread; ++i) {
                const std::string pad(size_t(40 + (i % 50)), char('a' + (t % 26)));
                if (through_wraps) {
                    __wrap_fprintf(f, "L:%d:%d:%s\n", t, i, pad.c_str());
                } else {   // the console before the fix: the "real" function with no lock at all
                    va_list dummy;
                    auto call = [&](const char* fmt, ...) {
                        va_list ap;
                        va_start(ap, fmt);
                        model_vfprintf_unbuffered(m, fmt, ap);
                        va_end(ap);
                    };
                    (void)dummy;
                    call("L:%d:%d:%s\n", t, i, pad.c_str());
                }
            }
        });
    for (auto& x : ts) x.join();
}

}  // namespace

int main(int argc, char** argv) {
    bool unlocked = false;
    int rounds = 3;
    unsigned seed = 1;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--unlocked-model")) unlocked = true;
        else if (!std::strcmp(argv[i], "--rounds") && i + 1 < argc) rounds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) seed = unsigned(std::strtoul(argv[++i], nullptr, 10));
    }
    g_jitter_seed.store(seed * 104729u + 1u);
    if (unlocked) {   // the desk reproduction of the 03.58 crash: expected to die under ASan (stack-buffer-overflow)
        for (int r = 0; r < rounds; ++r) stderr_like_round(false, 6, 400);
        std::printf("unlocked model: %d rounds survived (no sanitizer report)\n", rounds);
        return 3;
    }
    // 1. the unbuffered stream through the wraps: every line whole, no overlap, no sanitizer report
    for (int r = 0; r < rounds; ++r) {
        stderr_like_round(true, 8, 300);
        int lines = 0;
        const bool whole = lines_whole(model_of(reinterpret_cast<FILE*>(uintptr_t(0x7000)))->sink, 8, 300, &lines);
        CHECK(whole);
        CHECK(lines == 8 * 300);
    }
    CHECK(total_overlaps() == 0);
    // 2. every wrap at once, on 5 FILEs (stdout / stderr included), with fopen / fclose / fflush(NULL) in between
    {
        FILE* files[3] = {reinterpret_cast<FILE*>(uintptr_t(0x8000)), reinterpret_cast<FILE*>(uintptr_t(0x8040)),
                          reinterpret_cast<FILE*>(uintptr_t(0x9010))};
        std::vector<std::thread> ts;
        for (int t = 0; t < 8; ++t)
            ts.emplace_back([&, t] {
                std::minstd_rand r(seed * 31u + unsigned(t));
                for (int i = 0; i < 400; ++i) {
                    FILE* f = files[r() % 3];
                    switch (r() % 12) {
                        case 0: __wrap_fprintf(f, "x%d\n", i); break;
                        case 1: __wrap_fputs("abc\n", f); break;
                        case 2: __wrap_fwrite("0123456789\n", 1, 11, f); break;
                        case 3: __wrap_fputc('z', f); break;
                        case 4: __wrap_fputc('y', f); break;
                        case 5: __wrap_puts("line"); break;
                        case 6: __wrap_printf("p%d\n", i); break;
                        case 7: __wrap_putchar('q'); break;
                        case 8: __wrap_fflush(f); break;
                        case 9: __wrap_fflush(nullptr); break;
                        case 10: {
                            FILE* g = __wrap_fopen("/x", "w");
                            __wrap_fprintf(g, "own %d\n", i);
                            __wrap_setvbuf(g, nullptr, _IOFBF, 0);
                            __wrap_fclose(g);
                            break;
                        }
                        default: __wrap_fputs("err\n", stderr); break;
                    }
                }
            });
        for (auto& x : ts) x.join();
        CHECK(total_overlaps() == 0);
        CHECK(g_list_overlaps.load() == 0);
        CHECK(g_open_list.empty());
    }
    // 3. recursion on one thread (fclose -> fflush, puts -> fputs): no deadlock, all came back
    {
        FILE* g = __wrap_fopen("/y", "w");
        CHECK(g != nullptr);
        CHECK(__wrap_fclose(g) == 0);
        CHECK(__wrap_puts("again") == 0);
        CHECK(__wrap_fdopen(3, "w") != nullptr);
    }
    // 4. stripes: an index below 16 for every address, and stdout / stderr / 64 FILE-like addresses use at least 8 stripes
    {
        bool seen[16] = {};
        int used = 0;
        for (int i = 0; i < 64; ++i) {
            const unsigned k = ps4_stdio_lock_stripe_index(reinterpret_cast<void*>(uintptr_t(0x100000 + 0xf0 * i)));
            CHECK(k < 16);
            if (k < 16 && !seen[k]) {
                seen[k] = true;
                ++used;
            }
        }
        CHECK(used >= 8);
        CHECK(ps4_stdio_lock_stripe_index(stdout) < 16 && ps4_stdio_lock_stripe_index(stderr) < 16);
    }
    std::printf("stdio_lock_test: %s (%d rounds, seed %u; waits seen by the locks: %lu)\n", g_fail ? "FAIL" : "PASS", rounds, seed,
                ps4_stdio_lock_waits());
    return g_fail ? 1 : 0;
}
