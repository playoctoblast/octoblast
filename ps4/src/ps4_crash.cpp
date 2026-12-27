// ps4/src/ps4_crash.cpp -- see ps4_crash.h ([3.5 PS4-9]).
#include "ps4_crash.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

namespace blt2::ps4crash {

namespace {

// ---- formatting without stdio (async-signal-safe) ----------------------------------------------------------------------
struct Out {
    char* p;
    size_t cap;
    size_t n = 0;
    void ch(char c) {
        if (n + 1 < cap) p[n] = c;
        ++n;
    }
    void str(const char* s, size_t max = 160) {   // one text field: control characters become '_' ('-' when empty)
        if (!s || !*s) {
            ch('-');
            return;
        }
        for (size_t i = 0; s[i] && i < max; ++i) {
            const unsigned char c = static_cast<unsigned char>(s[i]);
            ch(c < 0x20 || c == 0x7f ? '_' : static_cast<char>(c));
        }
    }
    void lit(const char* s) {
        for (; *s; ++s) ch(*s);
    }
    void dec(uint64_t v) {
        char t[24];
        int k = 0;
        do {
            t[k++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v && k < 24);
        while (k) ch(t[--k]);
    }
    void sdec(int64_t v) {
        if (v < 0) {
            ch('-');
            dec(static_cast<uint64_t>(-(v + 1)) + 1);   // INT64_MIN safe
        } else {
            dec(static_cast<uint64_t>(v));
        }
    }
    void hex(uint64_t v) {
        lit("0x");
        char t[17];
        int k = 0;
        do {
            const unsigned d = static_cast<unsigned>(v & 15);
            t[k++] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
            v >>= 4;
        } while (v && k < 17);
        while (k) ch(t[--k]);
    }
};

// ---- the handlers' state ------------------------------------------------------------------------------------------------
char g_path[512];
char g_banner[96];
char g_run[48];
int (*g_thread_name)(char*, size_t) = nullptr;
std::atomic<const char*> g_stage{nullptr};
std::atomic<bool> g_session_live{false};
std::atomic<uint64_t> g_frame{0};
std::atomic<bool> g_busy{false};
std::atomic<bool> g_installed{false};
std::chrono::steady_clock::time_point g_start;

void copy_to(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < cap; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

// one append to the installed crash log: open, write, close (async-signal-safe)
bool append_raw(const char* buf, size_t len) {
    if (g_path[0] == '\0') return false;
    const int fd = ::open(g_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
    bool ok = false;
    if (fd >= 0) {
        size_t done = 0;
        ok = true;
        while (ok && done < len) {
            const ssize_t w = ::write(fd, buf + done, len - done);
            ok = w > 0;
            if (ok) done += static_cast<size_t>(w);
        }
        ::close(fd);
    }
    return ok;
}

// FreeBSD's signal numbers on the console (the toolchain's header carries Linux's SIGBUS 7 and SIGSYS 31); BSD's on the Mac.
constexpr int kSigIll = 4, kSigFpe = 8, kSigBus = 10, kSigSegv = 11, kSigAbrt = 6;

const char* kind_of(int sig) {
    switch (sig) {
        case kSigSegv: return "sigsegv";
        case kSigBus: return "sigbus";
        case kSigIll: return "sigill";
        case kSigFpe: return "sigfpe";
        case kSigAbrt: return "sigabrt";
        default: return "signal";
    }
}

// The handler. FreeBSD calls a signal() handler as (sig, code, ucontext*, ksi_addr) on amd64 (old-style arguments: rsi =
// si_code, rdx = &ucontext, rcx = ksi_addr). The kernel's trap() sets ksi_addr to the faulting ADDRESS for a page fault and to
// the faulting INSTRUCTION (tf_rip) for every other trap. [3.5 PS4-COKME-1] Console-proven by the 03.58 crash: SIGBUS (a general
// protection fault, T_PROTFLT, which FreeBSD reports as SIGBUS) with addr = 0x400000 + 0x88ac9b = the "ret" of musl's vfprintf.
// The core's own JIT handler (not on the PS4: __ORBIS__ has no fastmem) would chain here with (sig, siginfo*, ctx): the extra
// arguments are never dereferenced there.
//
// [3.5 PS4-COKME-1] the registers from the ucontext (FreeBSD amd64: sigset_t uc_sigmask (16 bytes), then mcontext_t with
// register_t mc_onstack, rdi, rsi, rdx, rcx, r8, r9, rax, rbx, rbp, r10..r15, uint32 mc_trapno, uint16 fs, gs, register_t mc_addr,
// uint32 mc_flags, uint16 es, ds, register_t mc_err, mc_rip, mc_cs, mc_rflags, mc_rsp, mc_ss). cs reads 0x43 for user code on
// FreeBSD amd64: the record carries it so the reader can see the layout was right. Offsets from the ucontext start:
constexpr size_t kUcRbp = 16 + 72, kUcTrapno = 16 + 128, kUcAddr = 16 + 136, kUcErr = 16 + 152, kUcRip = 16 + 160,
                 kUcCs = 16 + 168, kUcRsp = 16 + 184;

uint64_t uc_word(const void* uc, size_t off) {
    uint64_t v = 0;
    std::memcpy(&v, static_cast<const unsigned char*>(uc) + off, sizeof v);
    return v;
}

extern "C" void on_fault_signal(int sig, long code, void* a3, void* a4) {
    (void)code;
    Record r;
    r.kind = kind_of(sig);
    r.sig = sig;
#ifdef __ORBIS__
    r.has_addr = sig == kSigSegv || sig == kSigBus;
    r.addr = reinterpret_cast<uint64_t>(a4);
    if (a3 && (reinterpret_cast<uintptr_t>(a3) & 7u) == 0) {
        r.has_ctx = true;
        r.rip = uc_word(a3, kUcRip);
        r.rsp = uc_word(a3, kUcRsp);
        r.rbp = uc_word(a3, kUcRbp);
        r.err = uc_word(a3, kUcErr);
        r.cs = uc_word(a3, kUcCs);
        r.mc_addr = uc_word(a3, kUcAddr);
        uint32_t t = 0;
        std::memcpy(&t, static_cast<const unsigned char*>(a3) + kUcTrapno, sizeof t);
        r.trapno = t;
    }
#else
    (void)a3;
    (void)a4;
#endif
    r.anchor = reinterpret_cast<uint64_t>(reinterpret_cast<void*>(&on_fault_signal));
    const bool wrote = write_now(r);
#ifdef __ORBIS__
    // second line, AFTER the record is safe on disk: the words at the faulting rsp (a fault on a "ret" pops the first one).
    // Only a user-space, 8-byte aligned, non-null rsp is read; a second fault here only loses this extra line.
    if (wrote && r.has_ctx && r.rsp >= 0x10000 && (r.rsp & 7u) == 0 && r.rsp < (uint64_t(1) << 47) - 64) {
        uint64_t w[8];
        for (int i = 0; i < 8; ++i) w[i] = reinterpret_cast<const volatile uint64_t*>(r.rsp)[i];
        char buf[kRecordMax];
        const size_t len = format_stack_line(buf, sizeof buf, g_banner, g_run, r.rsp, w, 8);
        append_raw(buf, len);
    }
#else
    (void)wrote;
#endif
    signal(sig, SIG_DFL);   // the fault runs again and ends the process as before (the kernel's own report follows)
}

}  // namespace

size_t format_record(char* out, size_t cap, const char* banner, const char* run_id, const Record& r) noexcept {
    if (!out || cap == 0) return 0;
    Out o{out, cap};
    o.lit("=== ");
    o.str(banner && *banner ? banner : "Octoblast PS4", 90);
    o.lit(" crash: kind=");
    o.str(r.kind, 16);
    o.lit(" run=");
    o.str(run_id, 40);
    o.lit(" sig=");
    o.sdec(r.sig);
    o.lit(" thread=");
    o.str(r.thread, 48);
    o.lit(" addr=");
    if (r.has_addr) o.hex(r.addr);
    else o.ch('-');
    o.lit(" rc=");
    o.sdec(r.rc);
    o.lit(" session=");
    o.ch(r.session_live ? '1' : '0');
    o.lit(" stage=");
    o.str(r.stage, 40);
    o.lit(" frame=");
    o.dec(r.frame);
    o.lit(" uptime_ms=");
    o.dec(r.uptime_ms);
    if (r.has_ctx) {   // [3.5 PS4-COKME-1]
        o.lit(" rip=");
        o.hex(r.rip);
        o.lit(" rsp=");
        o.hex(r.rsp);
        o.lit(" rbp=");
        o.hex(r.rbp);
        o.lit(" trap=");
        o.dec(r.trapno);
        o.lit(" err=");
        o.hex(r.err);
        o.lit(" cs=");
        o.hex(r.cs);
        o.lit(" mcaddr=");
        o.hex(r.mc_addr);
        o.lit(" anchor=");
        o.hex(r.anchor);
    }
    o.lit(" detail=");
    o.str(r.detail, 300);
    o.ch('\n');
    if (cap == 1) {
        out[0] = '\0';
        return 0;
    }
    if (o.n >= cap) {   // cut: keep the line break
        out[cap - 2] = '\n';
        out[cap - 1] = '\0';
        return cap - 1;
    }
    if (o.n < cap) out[o.n] = '\0';
    return o.n < cap ? o.n : cap - 1;
}

size_t format_stack_line(char* out, size_t cap, const char* banner, const char* run_id, uint64_t rsp, const uint64_t* words,
                         size_t n) noexcept {
    if (!out || cap == 0) return 0;
    Out o{out, cap};
    o.lit("=== ");
    o.str(banner && *banner ? banner : "Octoblast PS4", 90);
    o.lit(" crash stack: run=");
    o.str(run_id, 40);
    o.lit(" rsp=");
    o.hex(rsp);
    o.lit(" words=");
    if (!words || n == 0) o.ch('-');
    for (size_t i = 0; words && i < n && i < 16; ++i) {
        if (i) o.ch(' ');
        o.hex(words[i]);
    }
    o.ch('\n');
    if (cap == 1) {
        out[0] = '\0';
        return 0;
    }
    if (o.n >= cap) {
        out[cap - 2] = '\n';
        out[cap - 1] = '\0';
        return cap - 1;
    }
    out[o.n] = '\0';
    return o.n;
}

// ---- real files -----------------------------------------------------------------------------------------------------------
Fs real_fs() {
    Fs f;
    f.exists = [](const std::string& p) {
        struct stat st {};
        return ::stat(p.c_str(), &st) == 0;
    };
    f.size = [](const std::string& p) -> uint64_t {
        struct stat st {};
        return ::stat(p.c_str(), &st) == 0 && st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0;
    };
    f.read_tail = [](const std::string& p, std::string* out, size_t max) {
        std::FILE* fp = std::fopen(p.c_str(), "rb");
        if (!fp) return false;
        std::fseek(fp, 0, SEEK_END);
        const long end = std::ftell(fp);
        long from = end > static_cast<long>(max) ? end - static_cast<long>(max) : 0;
        std::fseek(fp, from, SEEK_SET);
        std::string s(static_cast<size_t>(end - from), '\0');
        const size_t got = s.empty() ? 0 : std::fread(&s[0], 1, s.size(), fp);
        std::fclose(fp);
        s.resize(got);
        if (from > 0) {   // started in the middle of a line: drop the part line
            const size_t nl = s.find('\n');
            s = nl == std::string::npos ? std::string() : s.substr(nl + 1);
        }
        *out = std::move(s);
        return true;
    };
    f.write_file = [](const std::string& p, const std::string& data) {
        const std::string tmp = p + ".tmp";
        std::FILE* fp = std::fopen(tmp.c_str(), "wb");
        if (!fp) return false;
        bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), fp) == data.size();
        ok = std::fflush(fp) == 0 && ok;
        ok = ::fsync(::fileno(fp)) == 0 && ok;
        ok = std::fclose(fp) == 0 && ok;
        if (ok) ok = std::rename(tmp.c_str(), p.c_str()) == 0;
        if (!ok) std::remove(tmp.c_str());
        return ok;
    };
    f.append = [](const std::string& p, const std::string& data) {
        std::FILE* fp = std::fopen(p.c_str(), "ab");
        if (!fp) return false;
        bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), fp) == data.size();
        ok = std::fclose(fp) == 0 && ok;
        return ok;
    };
    f.rename = [](const std::string& a, const std::string& b) { return std::rename(a.c_str(), b.c_str()) == 0; };
    f.remove = [](const std::string& p) { return std::remove(p.c_str()) == 0; };
    return f;
}

namespace {

// the text of the "run=<id>" field of a marker or a record line
std::string run_field(const std::string& text) {
    const size_t at = text.find("run=");
    if (at == std::string::npos) return std::string();
    size_t e = at + 4;
    while (e < text.size() && text[e] != ' ' && text[e] != '\n' && text[e] != '\r') ++e;
    return text.substr(at + 4, e - at - 4);
}

bool has_record_of(const std::string& crash_log, const std::string& run) {
    if (run.empty()) return false;
    const std::string needle = " crash: kind=";
    size_t pos = 0;
    while ((pos = crash_log.find("=== ", pos)) != std::string::npos) {
        size_t eol = crash_log.find('\n', pos);
        if (eol == std::string::npos) eol = crash_log.size();
        const std::string line = crash_log.substr(pos, eol - pos);
        if (line.find(needle) != std::string::npos && line.find(" run=" + run + " ") != std::string::npos) return true;
        pos = eol;
    }
    return false;
}

std::string last_lines(const std::string& s, size_t lines) {
    size_t n = 0, at = s.size();
    while (at > 0 && n < lines) {
        const size_t prev = s.rfind('\n', at >= 2 ? at - 2 : 0);
        if (at < 2 || prev == std::string::npos) {
            at = 0;
            break;
        }
        at = prev + 1;
        ++n;
    }
    return s.substr(at);
}

bool append_rotating(Fs& fs, const Names& n, const std::string& text) {
    const std::string log = n.crash_log();
    if (fs.exists(log) && fs.size(log) + text.size() > kLogCapBytes) {
        fs.remove(n.crash_prev());
        fs.rename(log, n.crash_prev());
    }
    return fs.append(log, text);
}

}  // namespace

std::string make_run_id(uint64_t now_epoch_s, uint64_t pid) {
    char b[48];
    std::snprintf(b, sizeof b, "%llx-%llx", static_cast<unsigned long long>(now_epoch_s), static_cast<unsigned long long>(pid));
    return b;
}

bool begin_run(Fs& fs, const Names& n, const std::string& run_id, uint64_t now_epoch_s, const char* build) {
    char b[256];
    std::snprintf(b, sizeof b, "run=%s start=%llu build=%s\n", run_id.c_str(), static_cast<unsigned long long>(now_epoch_s),
                  build && *build ? build : "-");
    return fs.write_file(n.run_marker(), b);
}

void end_run_clean(Fs& fs, const Names& n) { fs.remove(n.run_marker()); }

Pickup pickup_previous(Fs& fs, const Names& n, const char* banner, uint64_t now_epoch_s) {
    Pickup p;
    if (!fs.exists(n.run_marker())) return p;
    p.unclean = true;
    std::string marker;
    fs.read_tail(n.run_marker(), &marker, 512);
    p.prev_run = run_field(marker);
    std::string log;
    if (fs.exists(n.crash_log())) fs.read_tail(n.crash_log(), &log, static_cast<size_t>(kLogCapBytes));
    p.handler_record = has_record_of(log, p.prev_run);
    p.session_marker = fs.exists(n.session_marker());
    // [3.5 PS4-KOL] the card is for a real crash only: the PS menu's "close the application" is the normal way out on the PS4
    if (p.session_marker && !p.handler_record) p.card_dropped = fs.remove(n.session_marker());
    p.card_shows = p.session_marker && !p.card_dropped;
    std::string tail;
    if (fs.exists(n.host_prev())) {
        fs.read_tail(n.host_prev(), &tail, kTailBytes);
        tail = last_lines(tail, kTailLines);
    }
    std::string block = std::string("=== ") + (banner && *banner ? banner : "Octoblast PS4") +
                        " previous run ended without a clean exit: run=" + (p.prev_run.empty() ? std::string("?") : p.prev_run) +
                        " found_at=" + std::to_string(static_cast<unsigned long long>(now_epoch_s)) + " " +
                        (p.handler_record ? "(a crash record of that run is above)"
                                          : "(no crash record: closed from the system menu, a power cut, or a crash the app could "
                                            "not write; the kernel's own report is in the console log)") +
                        "; game running: " +
                        (!p.session_marker ? "no"
                         : p.card_dropped  ? "yes, closed from the system menu or power lost (no crash record): the app shows NO crash card"
                         : p.handler_record ? "yes, with a crash record (the app shows its crash card)"
                                            : "yes, no crash record, but the session marker could not be removed: the app shows its crash card") + "\n";
    if (!tail.empty()) {
        block += "--- last lines of ps4_host.prev.log:\n" + tail;
        if (tail.back() != '\n') block += "\n";
    } else {
        block += "--- no ps4_host.prev.log to copy\n";
    }
    block += "=== end of the pick-up\n";
    p.wrote = append_rotating(fs, n, block);
    fs.remove(n.run_marker());
    p.summary = std::string("previous run (") + (p.prev_run.empty() ? "?" : p.prev_run) + ") ended without a clean exit; " +
                (p.handler_record ? "its crash record is in crash.log" : "no crash record of it") + "; pick-up " +
                (p.wrote ? "written to crash.log" : "NOT written (crash.log not writable)") + "; game running: " +
                (!p.session_marker ? "no"
                 : p.card_dropped  ? "yes, but no crash record: closed from the system menu, no crash card"
                 : p.handler_record ? "yes, with a crash record: the crash card shows"
                                    : "yes, no crash record, but the marker could not be removed: the crash card shows");
    return p;
}

// ---- the handlers ---------------------------------------------------------------------------------------------------------
void install(const char* crash_log_path, const char* banner, const char* run_id, int (*thread_name)(char*, size_t)) {
    copy_to(g_path, sizeof g_path, crash_log_path);
    copy_to(g_banner, sizeof g_banner, banner);
    copy_to(g_run, sizeof g_run, run_id);
    g_thread_name = thread_name;
    g_start = std::chrono::steady_clock::now();
    g_busy.store(false);
    g_installed.store(true);
    // the handler takes the FreeBSD argument list (see on_fault_signal); signal() is declared with one int argument
    void (*h)(int) = reinterpret_cast<void (*)(int)>(reinterpret_cast<void*>(&on_fault_signal));
    signal(kSigSegv, h);
    signal(kSigBus, h);
    signal(kSigIll, h);
    signal(kSigFpe, h);
}

void set_stage(const char* literal) noexcept { g_stage.store(literal); }
void set_session_live(bool live) noexcept { g_session_live.store(live); }
void set_frame(uint64_t frame) noexcept { g_frame.store(frame); }

bool write_now(Record r) noexcept {
    if (!g_installed.load() || g_path[0] == '\0') return false;
    if (g_busy.exchange(true)) return false;
    char tn[48];
    tn[0] = '\0';
    if (!r.thread && g_thread_name) {
        g_thread_name(tn, sizeof tn);
        r.thread = tn;
    }
    if (!r.stage) r.stage = g_stage.load();
    r.session_live = r.session_live || g_session_live.load();
    if (r.frame == 0) r.frame = g_frame.load();
    if (r.uptime_ms == 0) {
        r.uptime_ms = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - g_start).count());
    }
    char buf[kRecordMax];
    const size_t len = format_record(buf, sizeof buf, g_banner, g_run, r);
    return append_raw(buf, len);
}

int sig_segv() noexcept { return kSigSegv; }
int sig_bus() noexcept { return kSigBus; }
int sig_ill() noexcept { return kSigIll; }
int sig_fpe() noexcept { return kSigFpe; }

}  // namespace blt2::ps4crash
