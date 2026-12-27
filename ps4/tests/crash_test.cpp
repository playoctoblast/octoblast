// ps4/tests/crash_test.cpp -- [3.5 PS4-9] host unit test of ps4/src/ps4_crash.{h,cpp}: the record line, the run marker and the pick-up
// at the next start (an in-memory file system with injected failures, then real files), the log rotation, and the signal handlers
// (a child process takes a SIGSEGV and a real null read). Build (from the repo root):
//   c++ -std=c++20 -O1 -Wall -Wextra -Ips4/src ps4/tests/crash_test.cpp ps4/src/ps4_crash.cpp -o crash_test && ./crash_test
#include "ps4_crash.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace blt2::ps4crash;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);                      \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

bool contains(const std::string& s, const std::string& t) { return s.find(t) != std::string::npos; }

// an in-memory file system with switches for the failures the rules must survive
struct MemFs {
    std::map<std::string, std::string> files;
    bool fail_append = false, fail_write = false, fail_rename = false, fail_remove = false;   // fail_remove [3.5 PS4-KOL]
    int renames = 0;
    Fs fs() {
        Fs f;
        f.exists = [this](const std::string& p) { return files.count(p) > 0; };
        f.size = [this](const std::string& p) -> uint64_t { return files.count(p) ? files[p].size() : 0; };
        f.read_tail = [this](const std::string& p, std::string* out, size_t max) {
            auto it = files.find(p);
            if (it == files.end()) return false;
            std::string s = it->second;
            if (s.size() > max) {
                s = s.substr(s.size() - max);
                const size_t nl = s.find('\n');
                s = nl == std::string::npos ? std::string() : s.substr(nl + 1);
            }
            *out = s;
            return true;
        };
        f.write_file = [this](const std::string& p, const std::string& d) {
            if (fail_write) return false;
            files[p] = d;
            return true;
        };
        f.append = [this](const std::string& p, const std::string& d) {
            if (fail_append) return false;
            files[p] += d;
            return true;
        };
        f.rename = [this](const std::string& a, const std::string& b) {
            if (fail_rename || !files.count(a)) return false;
            files[b] = files[a];
            files.erase(a);
            ++renames;
            return true;
        };
        f.remove = [this](const std::string& p) { return !fail_remove && files.erase(p) > 0; };
        return f;
    }
};

void test_format() {
    char b[kRecordMax];
    Record r;
    r.kind = "sigsegv";
    r.sig = 11;
    r.thread = "oct3@worker";
    r.has_addr = true;
    r.addr = 0x1c;
    r.session_live = true;
    r.stage = "app";
    r.frame = 42;
    r.uptime_ms = 1920;
    r.detail = "bad\tthing\nsecond line";
    const size_t n = format_record(b, sizeof b, "Octoblast 3.5 PS4 TEST", "a1b2-1f", r);
    const std::string s(b, n);
    CHECK(n == std::strlen(b));
    CHECK(s.rfind("=== Octoblast 3.5 PS4 TEST crash: kind=sigsegv run=a1b2-1f sig=11 thread=oct3@worker addr=0x1c rc=0 session=1 "
                  "stage=app frame=42 uptime_ms=1920 detail=bad_thing_second line\n", 0) == 0);
    CHECK(s.back() == '\n' && std::count(s.begin(), s.end(), '\n') == 1);
    // exit record, no address, empty strings
    Record e;
    e.kind = "exit";
    e.rc = 1;
    const size_t m = format_record(b, sizeof b, nullptr, nullptr, e);
    const std::string t(b, m);
    CHECK(contains(t, "kind=exit run=- sig=0 thread=- addr=- rc=1 session=0 stage=- frame=0 uptime_ms=0 detail=-\n"));
    CHECK(t.rfind("=== Octoblast PS4 crash:", 0) == 0);
    // a negative exit code and a huge value
    e.rc = -7;
    e.frame = 18446744073709551615ull;
    format_record(b, sizeof b, "x", "r", e);
    CHECK(contains(b, "rc=-7") && contains(b, "frame=18446744073709551615"));
    // every capacity: never writes past it, always terminated, ends with a line break once there is room for one
    Record big;
    big.kind = "terminate";
    std::string longd(1000, 'z');
    big.detail = longd.c_str();
    big.thread = "t";
    for (size_t cap = 0; cap <= 300; ++cap) {
        std::string buf(cap + 8, '\x55');   // guard bytes after cap
        const size_t k = format_record(&buf[0], cap, "B", "R", big);
        if (cap == 0) {
            CHECK(k == 0);
        } else {
            CHECK(k <= cap - 1);
            CHECK(buf[k] == '\0');
            if (cap > 1 && k > 0) CHECK(buf[k - 1] == '\n');
        }
        for (size_t i = cap; i < buf.size(); ++i) CHECK(buf[i] == '\x55');
    }
    // the largest line fits the record buffer
    const size_t k = format_record(b, sizeof b, std::string(200, 'B').c_str(), std::string(100, 'R').c_str(), big);
    CHECK(k < kRecordMax && b[k - 1] == '\n');
    CHECK(format_record(nullptr, 10, "B", "R", big) == 0);
}

// [3.5 PS4-COKME-1] the registers of the faulting thread and the words at its rsp (the 03.58 SIGBUS: a "ret" with a bad return
// address); a record with them is still found by the pick-up, and the stack line is not mistaken for a record
void test_context() {
    char b[kRecordMax];
    Record r;
    r.kind = "sigbus";
    r.sig = 10;
    r.thread = "main or unnamed";
    r.has_addr = true;
    r.addr = 0xc8ac9b;
    r.stage = "app";
    r.uptime_ms = 3395;
    r.has_ctx = true;
    r.rip = 0xc8ac9b;
    r.rsp = 0x7ffffd1c48;
    r.rbp = 0x6d61726620;
    r.trapno = 9;
    r.err = 0;
    r.cs = 0x43;
    r.mc_addr = 0;
    r.anchor = 0x45a3f0;
    const size_t n = format_record(b, sizeof b, "Octoblast 3.5 PS4 TEST (OCTT00030)", "6b0f5280-215", r);
    const std::string s(b, n);
    CHECK(contains(s, " crash: kind=sigbus run=6b0f5280-215 sig=10 thread=main or unnamed addr=0xc8ac9b rc=0 session=0 stage=app frame=0 "
                      "uptime_ms=3395 rip=0xc8ac9b rsp=0x7ffffd1c48 rbp=0x6d61726620 trap=9 err=0x0 cs=0x43 mcaddr=0x0 anchor=0x45a3f0 "
                      "detail=-\n"));
    CHECK(s.back() == '\n' && std::count(s.begin(), s.end(), '\n') == 1);
    // the largest line with the registers still fits and ends with its line break
    Record big = r;
    std::string longd(1000, 'z');
    big.detail = longd.c_str();
    big.rip = big.rsp = big.rbp = big.err = big.cs = big.mc_addr = big.anchor = ~0ull;
    big.trapno = ~0u;
    const size_t k = format_record(b, sizeof b, std::string(200, 'B').c_str(), std::string(100, 'R').c_str(), big);
    CHECK(k < kRecordMax && b[k - 1] == '\n' && contains(std::string(b, k), "anchor=0xffffffffffffffff detail=zzz"));
    // the stack line
    const uint64_t w[8] = {0x2064657265746e65, 0x6c696e6573, 0, 1, 2, 3, 4, 0xffffffffffffffff};
    const size_t m = format_stack_line(b, sizeof b, "Octoblast", "6b0f5280-215", 0x7ffffd1c48, w, 8);
    const std::string t(b, m);
    CHECK(t == "=== Octoblast crash stack: run=6b0f5280-215 rsp=0x7ffffd1c48 words=0x2064657265746e65 0x6c696e6573 0x0 0x1 0x2 0x3 "
               "0x4 0xffffffffffffffff\n");
    CHECK(format_stack_line(b, sizeof b, nullptr, nullptr, 0, nullptr, 0) > 0 && contains(b, "words=-\n"));
    for (size_t cap = 0; cap <= 120; ++cap) {   // every capacity: never past it, always terminated
        std::string buf(cap + 8, '\x55');
        const size_t q = format_stack_line(&buf[0], cap, "B", "R", 1, w, 8);
        if (cap == 0) {
            CHECK(q == 0);
        } else {
            CHECK(q <= cap - 1 && buf[q] == '\0');
            if (cap > 1 && q > 0) CHECK(buf[q - 1] == '\n');
        }
        for (size_t i = cap; i < buf.size(); ++i) CHECK(buf[i] == '\x55');
    }
    // the pick-up finds the record with registers; a stack line alone is not a record
    MemFs mf;
    Fs fs = mf.fs();
    Names nm{"/data/c"};
    CHECK(begin_run(fs, nm, "6b0f5280-215", 1, "b"));
    mf.files[nm.crash_log()] = t;
    CHECK(!pickup_previous(fs, nm, "O", 2).handler_record);
    CHECK(begin_run(fs, nm, "6b0f5280-215", 3, "b"));
    mf.files[nm.crash_log()] = s + t;
    CHECK(pickup_previous(fs, nm, "O", 4).handler_record);
}

void test_run_marker_and_pickup() {
    MemFs m;
    Fs fs = m.fs();
    Names n{"/data/x"};
    // a clean previous run (no marker): nothing happens
    Pickup p0 = pickup_previous(fs, n, "Octoblast", 1000);
    CHECK(!p0.unclean && !p0.wrote && m.files.empty());
    // run 1 starts, ends cleanly
    CHECK(begin_run(fs, n, "r1", 1001, "build-1"));
    CHECK(contains(m.files[n.run_marker()], "run=r1 start=1001 build=build-1"));
    end_run_clean(fs, n);
    CHECK(!m.files.count(n.run_marker()));
    CHECK(!pickup_previous(fs, n, "Octoblast", 1002).unclean);
    // run 2 starts and is cut off (the host log of it was rotated to ps4_host.prev.log by the start)
    CHECK(begin_run(fs, n, "r2", 1010, nullptr));
    std::string log;
    for (int i = 1; i <= 200; ++i) log += "123.456 line " + std::to_string(i) + "\n";
    m.files[n.host_prev()] = log;
    Pickup p = pickup_previous(fs, n, "Octoblast 3.5 PS4 TEST", 1020);
    CHECK(p.unclean && p.prev_run == "r2" && p.wrote && !p.handler_record && !p.session_marker);
    CHECK(!m.files.count(n.run_marker()));   // consumed: the next start finds nothing
    const std::string& cl = m.files[n.crash_log()];
    CHECK(contains(cl, "=== Octoblast 3.5 PS4 TEST previous run ended without a clean exit: run=r2 found_at=1020 (no crash record"));
    CHECK(contains(cl, "game running: no"));
    CHECK(contains(cl, "line 200\n") && contains(cl, "line 141\n") && !contains(cl, "line 140\n"));   // 60 lines
    CHECK(contains(cl, "=== end of the pick-up\n"));
    CHECK(contains(p.summary, "no crash record of it") && contains(p.summary, "written to crash.log"));
    CHECK(!pickup_previous(fs, n, "x", 1030).unclean);   // not twice
    // run 3: a handler record of its own run exists, a game was running
    m.files.erase(n.host_prev());
    CHECK(begin_run(fs, n, "r3", 1040, "b"));
    Record r;
    r.kind = "sigsegv";
    char b[kRecordMax];
    format_record(b, sizeof b, "Octoblast", "r3", r);
    m.files[n.crash_log()] += b;
    m.files[n.session_marker()] = "session started 1\n";
    Pickup p3 = pickup_previous(fs, n, "Octoblast", 1050);
    CHECK(p3.unclean && p3.handler_record && p3.session_marker);
    CHECK(contains(m.files[n.crash_log()], "run=r3 found_at=1050 (a crash record of that run is above); game running: yes"));
    CHECK(contains(p3.summary, "its crash record is in crash.log") && contains(p3.summary, "the crash card shows"));
    CHECK(p3.card_shows && !p3.card_dropped);   // [3.5 PS4-KOL] a real crash during a game: the card shows
    CHECK(contains(m.files[n.crash_log()], "--- no ps4_host.prev.log to copy"));
    CHECK(m.files.count(n.session_marker()));   // with a crash record the marker is left for the app: the card shows
    // a record of ANOTHER run does not count ([3.5 PS4-KOL] and the session marker of the game that was running is removed: no card)
    CHECK(begin_run(fs, n, "r4", 1060, "b"));
    Pickup p4 = pickup_previous(fs, n, "Octoblast", 1070);
    CHECK(p4.unclean && !p4.handler_record && p4.session_marker && p4.card_dropped && !p4.card_shows);
    CHECK(!m.files.count(n.session_marker()));
    // an unreadable marker (empty file): still a pick-up, run "?"
    m.files[n.run_marker()] = "";
    Pickup p5 = pickup_previous(fs, n, "Octoblast", 1080);
    CHECK(p5.unclean && p5.prev_run.empty() && contains(m.files[n.crash_log()], "run=? found_at=1080"));
}

// [3.5 PS4-KOL] the crash CARD on the PS4: closing from the PS menu in a game is the normal way out and shows no card; a crash record of
// the run (signal, terminate, non-zero exit) keeps it; nothing that happens here may leave the marker behind for the next start
void test_card_rules() {
    const char* kinds[] = {"sigsegv", "sigbus", "sigill", "sigfpe", "sigabrt", "terminate", "exit"};
    for (const char* kind : kinds) {   // every record kind of the hooks counts as a real crash
        MemFs m;
        Fs fs = m.fs();
        Names n{"/data/x"};
        CHECK(begin_run(fs, n, "rk", 2000, "b"));
        m.files[n.session_marker()] = "session started 1\n";
        Record r;
        r.kind = kind;
        char b[kRecordMax];
        format_record(b, sizeof b, "Octoblast", "rk", r);
        m.files[n.crash_log()] += b;
        const Pickup p = pickup_previous(fs, n, "Octoblast", 2010);
        CHECK(p.unclean && p.handler_record && p.session_marker && p.card_shows && !p.card_dropped);
        CHECK(m.files.count(n.session_marker()));
        CHECK(contains(m.files[n.crash_log()], "game running: yes, with a crash record (the app shows its crash card)"));
    }
    {   // closed from the PS menu while a game ran: no record, the marker goes, no card, the pick-up is still written
        MemFs m;
        Fs fs = m.fs();
        Names n{"/data/x"};
        CHECK(begin_run(fs, n, "rm", 2100, "b"));
        m.files[n.session_marker()] = "session started 1\n";
        m.files[n.host_prev()] = "1.0 a line\n2.0 another\n";
        const Pickup p = pickup_previous(fs, n, "Octoblast", 2110);
        CHECK(p.unclean && !p.handler_record && p.session_marker && p.card_dropped && !p.card_shows && p.wrote);
        CHECK(!m.files.count(n.session_marker()) && !m.files.count(n.run_marker()));
        CHECK(contains(m.files[n.crash_log()], "game running: yes, closed from the system menu or power lost (no crash record): the app shows NO crash card"));
        CHECK(contains(m.files[n.crash_log()], "2.0 another"));
        CHECK(contains(p.summary, "no crash card") && !contains(p.summary, "the crash card shows"));
        // the start after that is normal: nothing to pick up, no marker
        const Pickup q = pickup_previous(fs, n, "Octoblast", 2120);
        CHECK(!q.unclean && !q.card_dropped && !q.card_shows);
    }
    {   // closed from the menu outside a game: nothing to drop
        MemFs m;
        Fs fs = m.fs();
        Names n{"/data/x"};
        CHECK(begin_run(fs, n, "ro", 2200, "b"));
        const Pickup p = pickup_previous(fs, n, "Octoblast", 2210);
        CHECK(p.unclean && !p.session_marker && !p.card_dropped && !p.card_shows);
        CHECK(contains(m.files[n.crash_log()], "game running: no"));
    }
    {   // a crash record of an EARLIER run does not keep the card of this one
        MemFs m;
        Fs fs = m.fs();
        Names n{"/data/x"};
        Record r;
        r.kind = "sigsegv";
        char b[kRecordMax];
        format_record(b, sizeof b, "Octoblast", "older", r);
        m.files[n.crash_log()] = b;
        CHECK(begin_run(fs, n, "rn", 2300, "b"));
        m.files[n.session_marker()] = "x\n";
        const Pickup p = pickup_previous(fs, n, "Octoblast", 2310);
        CHECK(!p.handler_record && p.card_dropped && !m.files.count(n.session_marker()));
    }
    {   // the marker cannot be removed: the app shows its card (said in the log), nothing else breaks
        MemFs m;
        Fs fs = m.fs();
        Names n{"/data/x"};
        CHECK(begin_run(fs, n, "rf", 2400, "b"));
        m.files[n.session_marker()] = "x\n";
        m.fail_remove = true;
        const Pickup p = pickup_previous(fs, n, "Octoblast", 2410);
        CHECK(p.unclean && p.session_marker && !p.card_dropped && p.card_shows && p.wrote);
        CHECK(contains(m.files[n.crash_log()], "the session marker could not be removed"));
        CHECK(contains(p.summary, "marker could not be removed") && !contains(m.files[n.crash_log()], "with a crash record"));
    }
    {   // an unreadable (empty) run marker and a game: the run id is unknown, so no record can match: the card is dropped
        MemFs m;
        Fs fs = m.fs();
        Names n{"/data/x"};
        m.files[n.run_marker()] = "";
        m.files[n.session_marker()] = "x\n";
        const Pickup p = pickup_previous(fs, n, "Octoblast", 2500);
        CHECK(p.unclean && p.prev_run.empty() && p.card_dropped);
    }
}

void test_failures() {
    MemFs m;
    Fs fs = m.fs();
    Names n{"/data/x"};
    // the marker cannot be written: begin_run says so, nothing else breaks
    m.fail_write = true;
    CHECK(!begin_run(fs, n, "r1", 1, "b"));
    m.fail_write = false;
    // crash.log cannot be written at the pick-up: reported, the marker is still consumed (no loop at every start)
    CHECK(begin_run(fs, n, "r2", 2, "b"));
    m.fail_append = true;
    Pickup p = pickup_previous(fs, n, "B", 3);
    CHECK(p.unclean && !p.wrote && contains(p.summary, "NOT written"));
    CHECK(!m.files.count(n.run_marker()));
    m.fail_append = false;
    // a rename that fails at the rotation: the append still goes to the old file, nothing is lost or thrown
    m.files[n.crash_log()] = std::string(static_cast<size_t>(kLogCapBytes) - 10, 'x') + "\n";
    CHECK(begin_run(fs, n, "r3", 4, "b"));
    m.fail_rename = true;
    Pickup q = pickup_previous(fs, n, "B", 5);
    CHECK(q.unclean && q.wrote && contains(m.files[n.crash_log()], "run=r3"));
}

void test_rotation() {
    MemFs m;
    Fs fs = m.fs();
    Names n{"/d"};
    m.files[n.crash_log()] = std::string(static_cast<size_t>(kLogCapBytes) - 100, 'o') + "\n";
    m.files[n.crash_prev()] = "older\n";
    CHECK(begin_run(fs, n, "r1", 1, "b"));
    Pickup p = pickup_previous(fs, n, "B", 2);
    CHECK(p.wrote && m.renames == 1);
    CHECK(m.files[n.crash_prev()].size() > 1000 && m.files[n.crash_prev()][0] == 'o');   // the big one became .prev, "older" went
    CHECK(contains(m.files[n.crash_log()], "run=r1 found_at=2") && m.files[n.crash_log()].find("ooo") == std::string::npos);
    CHECK(m.files[n.crash_log()].size() < kLogCapBytes);
    // below the cap: no rotation
    CHECK(begin_run(fs, n, "r2", 3, "b"));
    pickup_previous(fs, n, "B", 4);
    CHECK(m.renames == 1);
}

void test_run_id() {
    CHECK(make_run_id(0x6000, 0x1f) == "6000-1f");
    CHECK(make_run_id(1, 2) != make_run_id(1, 3));
}

std::string slurp(const std::string& p) {
    std::string s;
    if (std::FILE* f = std::fopen(p.c_str(), "rb")) {
        char c[512];
        size_t k;
        while ((k = std::fread(c, 1, sizeof c, f)) > 0) s.append(c, k);
        std::fclose(f);
    }
    return s;
}

void test_real_files(const std::string& dir) {
    Fs fs = real_fs();
    Names n{dir};
    CHECK(!fs.exists(n.run_marker()));
    CHECK(begin_run(fs, n, "real-1", 5, "b"));
    CHECK(fs.exists(n.run_marker()) && slurp(n.run_marker()) == "run=real-1 start=5 build=b\n");
    CHECK(!fs.exists(n.run_marker() + ".tmp"));   // the temp name is gone after the replace
    // the previous host log is longer than the tail: a part line at the cut is dropped
    std::string hl;
    for (int i = 1; i <= 2000; ++i) hl += "t=" + std::to_string(i) + " host log line\n";
    CHECK(fs.write_file(n.host_prev(), hl));
    Pickup p = pickup_previous(fs, n, "Octoblast", 9);
    CHECK(p.unclean && p.wrote && p.prev_run == "real-1");
    const std::string cl = slurp(n.crash_log());
    CHECK(contains(cl, "t=2000 host log line\n") && contains(cl, "t=1941 host log line\n") && !contains(cl, "t=1940 host log line\n"));
    CHECK(cl.size() < kTailBytes + 1024);
    CHECK(!fs.exists(n.run_marker()));
    end_run_clean(fs, n);   // a missing marker is not an error
    std::string t;
    CHECK(fs.read_tail(n.host_prev(), &t, 100) && !t.empty() && t.size() <= 100 && t.back() == '\n' && t.rfind("t=", 0) == 0);
    CHECK(!fs.read_tail(dir + "/nope", &t, 100));
    CHECK(fs.size(dir + "/nope") == 0 && fs.size(n.host_prev()) == hl.size());
    CHECK(fs.rename(n.host_prev(), n.crash_prev()) && !fs.exists(n.host_prev()) && fs.exists(n.crash_prev()));
    CHECK(fs.remove(n.crash_prev()) && !fs.remove(n.crash_prev()));
}

int fake_thread_name(char* out, size_t n) {
    std::snprintf(out, n, "oct9@test");
    return 0;
}

// a child takes the signals; the parent reads what it wrote
int run_child(const std::string& log, int mode) {
    const pid_t pid = fork();
    if (pid == 0) {
        install(log.c_str(), "Octoblast TEST", "child-run", fake_thread_name);
        set_stage("app");
        set_session_live(true);
        set_frame(77);
        if (mode == 0) {   // a signal sent to itself: the handler writes, the program goes on
            raise(sig_segv());
            Record r;
            r.kind = "exit";
            r.rc = 3;
            const bool second = write_now(r);   // the record slot is taken: a crash in a crash writes nothing more
            _exit(second ? 40 : 0);
        }
        if (mode == 1) {   // a real null read: the handler writes, the fault runs again and kills the process
            volatile int* nothing = nullptr;
            const int v = *nothing;
            _exit(v == 12345 ? 1 : 2);
        }
        _exit(9);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return st;
}

void test_handlers(const std::string& dir) {
    CHECK(sig_segv() == 11 && sig_bus() == 10 && sig_ill() == 4 && sig_fpe() == 8);
    // before install nothing is written
    Record r;
    r.kind = "exit";
    CHECK(!write_now(r));
    const std::string log0 = dir + "/h0.log";
    int st = run_child(log0, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    std::string s = slurp(log0);
    CHECK(contains(s, "=== Octoblast TEST crash: kind=sigsegv run=child-run sig=11 thread=oct9@test"));
    CHECK(contains(s, "session=1 stage=app frame=77 uptime_ms="));
    CHECK(std::count(s.begin(), s.end(), '\n') == 1);
    const std::string log1 = dir + "/h1.log";
    st = run_child(log1, 1);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);   // the default action ended it, as without the handler
    s = slurp(log1);
    CHECK(contains(s, "kind=sigsegv run=child-run sig=11") && contains(s, "frame=77"));
    CHECK(std::count(s.begin(), s.end(), '\n') == 1);
    // an unwritable place: false, no crash of its own
    install("/nonexistent-dir-ps4-crash/x.log", "B", "r", nullptr);
    CHECK(!write_now(r));
}

}  // namespace

int main() {
    char tmpl[] = "/tmp/ps4_crash_test.XXXXXX";
    const char* d = mkdtemp(tmpl);
    if (!d) {
        std::printf("crash_test: mkdtemp failed\n");
        return 2;
    }
    test_format();
    test_context();   // [3.5 PS4-COKME-1]
    test_run_marker_and_pickup();
    test_card_rules();   // [3.5 PS4-KOL]
    test_failures();
    test_rotation();
    test_run_id();
    test_real_files(d);
    test_handlers(d);
    const std::string rm = std::string("rm -rf '") + d + "'";
    if (std::strncmp(d, "/tmp/ps4_crash_test.", 20) == 0) (void)!std::system(rm.c_str());
    if (g_fail) {
        std::printf("crash_test: %d FAILURES\n", g_fail);
        return 1;
    }
    std::printf("crash_test: OK (0 failures)\n");
    return 0;
}
