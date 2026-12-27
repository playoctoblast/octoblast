// ps4/src/ps4_crash.h -- [3.5 PS4-9] the PS4 crash log: what a crash or an unexpected exit leaves behind for the next start.
//
// The Switch host writes one text line per crash to <data>/crash.log (app20/host/switch/crash_exit.*). The PS4 does the same, in
// the same place (<data>/crash.log, FTP: /data/octoblast_test/crash.log) and adds what the Switch does not need:
//   * a RUN MARKER <data>/ps4_run.marker, written at the start and removed only by an orderly exit (ps4_exit_now(0)). A marker
//     found at the next start means the last run ended without one: a crash (the kernel's report is in the console log, not in
//     any file the app can read), a close from the system menu, a power cut. The next start then copies the tail of the previous
//     host log (ps4_host.prev.log, which the start rotates) into crash.log, so the evidence survives a third start (the rotation
//     keeps one previous log only).
//   * the records the handlers write: SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, std::terminate, a non-zero exit. A record is
//     one line without stdio or allocation (async-signal-safe: open, write, close), so it works inside a fault.
//   * the app's own crash card is the shared one: AppMachine shows "Oyun beklenmedik şekilde kapandı" when the session marker
//     (blt2-session.marker, written when a game starts and removed when it ends) is found at the start (app20/app/app_state.cpp).
//     [3.5 PS4-KOL] On the PS4 closing the app from the PS menu is the NORMAL way out (the app gets no orderly-exit event), so a run
//     that ended without a clean exit and left NO crash record (no signal, no terminate, no non-zero exit written by the hooks) is
//     not a crash: the pick-up removes the session marker before the app starts, so no card shows (the pick-up block still goes to
//     crash.log). With a crash record of that run the marker stays and the card shows.
// crash.log grows by appended records; above kLogCapBytes the next write moves it to crash.prev.log first (one older file).
//
// Portable (no SDL, no Orbis header): the host test (ps4/tests/crash_test.cpp) runs the formatting, the file rules and the
// pick-up against an in-memory file system; the handlers' own installation is checked by raising the signals in a child process.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace blt2::ps4crash {

constexpr size_t kRecordMax = 768;              // one record line (format_record cuts to this)
constexpr uint64_t kLogCapBytes = 256 * 1024;   // crash.log rotates to crash.prev.log before it would pass this
constexpr size_t kTailBytes = 6144;             // the previous host log's tail that the pick-up copies (whole lines)
constexpr size_t kTailLines = 60;

// One crash record. Strings are not owned (literals or a buffer that outlives the call).
struct Record {
    const char* kind = "";          // sigsegv | sigbus | sigill | sigfpe | sigabrt | terminate | exit
    const char* detail = nullptr;   // e.g. what() of the uncaught exception
    const char* thread = nullptr;   // the console's thread name (oct<n>@<start routine>)
    int sig = 0;
    bool has_addr = false;          // the handler's fourth argument on FreeBSD (ksi_addr): the faulting ADDRESS for a page fault
    uint64_t addr = 0;              // (SIGSEGV), the faulting INSTRUCTION (rip) for a protection fault (SIGBUS); see ps4_crash.cpp
    // [3.5 PS4-COKME-1] the registers of the faulting thread from the handler's ucontext (FreeBSD amd64 mcontext layout) and
    // the run-time address of the handler itself (anchor: its link address from llvm-nm gives the load base). Printed between
    // uptime_ms and detail only when has_ctx; records without them keep the old text.
    bool has_ctx = false;
    uint64_t rip = 0, rsp = 0, rbp = 0, err = 0, cs = 0, mc_addr = 0, anchor = 0;
    uint32_t trapno = 0;
    int rc = 0;                     // kind "exit": the exit code
    bool session_live = false;      // an EngineSession (the JIT) exists
    uint64_t uptime_ms = 0;
    uint64_t frame = 0;             // the host's frame counter at the end
    const char* stage = nullptr;    // the last startup stage the host named
};

// "=== <banner> crash: kind=<k> run=<id> sig=<n> thread=<t> addr=0x.. rc=<n> session=<0|1> stage=<s> frame=<n> uptime_ms=<n>
// [rip=0x.. rsp=0x.. rbp=0x.. trap=<n> err=0x.. cs=0x.. mcaddr=0x.. anchor=0x..] detail=<d>\n" (the bracketed part only with has_ctx). No stdio, no allocation. Writes at most cap-1 bytes, always NUL-terminates when cap > 0, returns the length.
// Control characters in the strings become spaces; the line always ends with "\n" when cap > 1.
size_t format_record(char* out, size_t cap, const char* banner, const char* run_id, const Record& r) noexcept;

// ---- files ----------------------------------------------------------------------------------------------------------
// The file operations the run rules need; the test gives an in-memory set, the app the real one (real_fs()).
struct Fs {
    std::function<bool(const std::string&)> exists;
    std::function<uint64_t(const std::string&)> size;                         // 0 when missing
    std::function<bool(const std::string&, std::string*, size_t)> read_tail;   // the last `max` bytes (cut to whole lines)
    std::function<bool(const std::string&, const std::string&)> write_file;    // replace the file's content (temp + rename)
    std::function<bool(const std::string&, const std::string&)> append;        // add to the file, creating it
    std::function<bool(const std::string&, const std::string&)> rename;        // onto an existing name
    std::function<bool(const std::string&)> remove;
};
Fs real_fs();

struct Names {
    std::string dir;
    std::string crash_log() const { return dir + "/crash.log"; }
    std::string crash_prev() const { return dir + "/crash.prev.log"; }
    std::string run_marker() const { return dir + "/ps4_run.marker"; }
    std::string host_prev() const { return dir + "/ps4_host.prev.log"; }
    std::string session_marker() const { return dir + "/blt2-session.marker"; }
};

struct Pickup {
    bool unclean = false;           // a run marker was found: the previous run did not end through ps4_exit_now(0)
    std::string prev_run;           // its run id ("" when the marker could not be read)
    bool handler_record = false;    // crash.log already holds a record of that run (a handler wrote it)
    bool session_marker = false;    // blt2-session.marker was there at the start (a game was running when the run ended)
    bool card_dropped = false;      // [3.5 PS4-KOL] no crash record: the marker was removed, the app shows NO crash card
    bool card_shows = false;        // [3.5 PS4-KOL] a game was running AND a crash record exists: the app's crash card shows
    bool wrote = false;             // a block went into crash.log
    std::string summary;            // one line for the host log
};

// At the start, AFTER the host log was rotated: when a run marker exists, append the pick-up block to crash.log (rotating it
// first when it would pass the cap), remove the marker, report. No marker: nothing happens.
// [3.5 PS4-KOL] A run marker without a crash record of that run (closed from the PS menu, a power cut) also removes a leftover
// blt2-session.marker (Pickup::card_dropped); with a record the session marker is left for the app (Pickup::card_shows).
Pickup pickup_previous(Fs& fs, const Names& n, const char* banner, uint64_t now_epoch_s);

// Write the run marker of this run (replaces any). false = it could not be written (the crash log still works).
bool begin_run(Fs& fs, const Names& n, const std::string& run_id, uint64_t now_epoch_s, const char* build);

// The orderly end: remove the marker.
void end_run_clean(Fs& fs, const Names& n);

// A run id for this start: <epoch seconds in hex>-<pid in hex>.
std::string make_run_id(uint64_t now_epoch_s, uint64_t pid);

// ---- the handlers ---------------------------------------------------------------------------------------------------
// install: remembers the path and the strings (copied), notes the start time, and takes SIGSEGV, SIGBUS, SIGILL, SIGFPE with
// signal() (FreeBSD numbers on the console). SIGABRT and std::terminate stay the host's own hooks (main_ps4.cpp), which call
// write_now() too. `thread_name` fills the current thread's name (nullptr: none).
void install(const char* crash_log_path, const char* banner, const char* run_id, int (*thread_name)(char*, size_t));
void set_stage(const char* literal) noexcept;   // a string with static storage (the stage names are literals)
void set_session_live(bool live) noexcept;
void set_frame(uint64_t frame) noexcept;

// Format and append one record to the installed path. Async-signal-safe (open, write, close; no stdio, no allocation). The
// first caller writes; a second call from another thread while one is writing is dropped (a crash in a crash).
// Returns true when the record was written.
bool write_now(Record r) noexcept;

// [3.5 PS4-COKME-1] The second line of a fault record: up to 8 words read at the faulting rsp (for a fault on a "ret" the first
// one is the return address that could not be used). "=== <banner> crash stack: run=<id> rsp=0x.. words=0x.. 0x.. ...\n".
// No stdio, no allocation. Same contract as format_record.
size_t format_stack_line(char* out, size_t cap, const char* banner, const char* run_id, uint64_t rsp, const uint64_t* words,
                         size_t n) noexcept;

// The signal numbers the handlers use (FreeBSD's on the console, the host's elsewhere), for the tests and the log.
int sig_segv() noexcept;
int sig_bus() noexcept;
int sig_ill() noexcept;
int sig_fpe() noexcept;

}  // namespace blt2::ps4crash
