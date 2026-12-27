// app20/host/switch/swboot.h -- [v3.1 SWBOOT] the Switch's room -> match time (docs/v31/w1_SWBOOT.md).
//
// On the console a match start took ~14 s (Mac/Windows 1-2 s): ~5.2 s in the session construct, the main loop blocked,
// then ~9.2 s of boot fast-forward. Three parts, all in the Switch host (host/switch; no session, core or desktop
// identity file changes, so the room identity and the emulated state are the same as before):
//
//  (1) Measurement. start_session times its own steps and the construct's timeline (session_zero_alloc.h), the boot
//      window is metered from the end of the construct to the session's InGame phase (BootMeter below). Both lines are
//      printed with the NRO's knob (on / "noswboot") so the console A/B reads them side by side.
//  (2) The ROM image is read once per app run (RomCache): on a background thread at app start, with large reads, and
//      its SHA-1 computed there once. A session then reads the image through the "blt2rom:" device (a newlib devoptab
//      over the cached bytes, no SD access), and the two SHA-1s of every room construct (rom_known in core_start, the
//      relay's ROM SHA-1 in layer A) are answered from the cache when the bytes are the cached image byte for byte
//      (the link-wrapped gba::sha1, host/switch/CMakeLists.txt). The bytes and the digest are those of the file: the
//      session sees the same ROM, so the emulation is the same (rom_known and the relay's ROM check would refuse
//      anything else). The large blocks of the construct are not kept: newlib hands the freed blocks back anyway and a
//      kept block would need the very same zero-fill (session_zero_alloc.h); the costly mappings (JIT code memory, the
//      DS memory) are made by the core itself (docs/v31/w1_SWBOOT.md §3).
//  (3) During the boot fast-forward (a step that ran many DS frames) the room screen is drawn and presented at most
//      every other step, never so rarely that the voice heartbeat (voice/ui_heartbeat.h, 250 ms) lapses. The DS
//      screens are not uploaded while booting anyway (only Match / MatchMenu show them). The core's 2D renderer keeps
//      drawing: skipping it needs a core change (§4 of the report).
//
// The NRO name token "noswboot" turns (2) and (3) off (the console A/B, the way back); (1) is logged either way.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#include "session_zero_alloc.h"

namespace blt2::switch_host::swboot {

using Digest = std::array<uint8_t, 20>;
using Sha1Fn = Digest (*)(const void* data, std::size_t len);

// What the cache trusts a file by: its size and modification time (stat). ok = the file exists.
struct FileStamp {
    bool ok = false;
    uint64_t size = 0;
    int64_t mtime = 0;
    bool operator==(const FileStamp& o) const { return ok == o.ok && size == o.size && mtime == o.mtime; }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};
FileStamp stamp_of(const std::string& path);

// The ROM image of this app run, filled on a background thread. One instance (the host's), a process-wide pointer for
// the gba::sha1 wrapper and the device (install()).
class RomCache {
public:
    struct FillStats {
        bool ok = false;
        std::string error;
        uint64_t bytes = 0;
        uint32_t reads = 0;
        std::size_t chunk = 0;
        double read_ms = 0;    // the file read (open to close)
        double sha1_ms = 0;    // the SHA-1 of the image
    };

    RomCache() = default;
    ~RomCache();
    RomCache(const RomCache&) = delete;
    RomCache& operator=(const RomCache&) = delete;

    // Starts filling `path` on a background thread (reads of `chunk` bytes; the digest with `sha1`). A no-op while it
    // holds or fills that same path; another path drops the old image first.
    void start(const std::string& path, Sha1Fn sha1, std::size_t chunk = std::size_t(4) << 20, int core = -1);
    // Waits for a running fill. True = the image of `path` is ready and the file still has the stamp it was read with
    // (size, time); a changed file drops the image (false; the session then reads the file itself, as before).
    bool ready_for(const std::string& path, double* waited_ms = nullptr);
    // Frees the image (joins a running fill first): app exit, another ROM.
    void release();

    bool ready() const { return state_.load(std::memory_order_acquire) == kReady; }
    const uint8_t* data() const { return ready() ? image_.get() : nullptr; }
    std::size_t size() const { return ready() ? size_ : 0; }
    const std::string& path() const { return path_; }
    const Digest& digest() const { return digest_; }
    const FillStats& fill_stats() const { return fs_; }   // complete once ready_for() returned (or the fill failed)

    // The SHA-1 of (data, len) when it is the cached image byte for byte (len equal, memcmp equal); false otherwise
    // (also while filling). Thread-safe against the fill (reads only a ready image).
    bool memo(const void* data, std::size_t len, Digest* out) const;
    uint64_t memo_hits() const { return memo_hits_.load(std::memory_order_relaxed); }
    uint64_t memo_misses() const { return memo_misses_.load(std::memory_order_relaxed); }

    // "[blt2][switch][swboot] ROM cache: ..." (after the fill)
    std::string fill_line() const;

    // The process-wide instance the wrapper and the device use (nullptr = none: the wrapper calls the real gba::sha1)
    static void install(RomCache* c);
    static RomCache* installed();
    // The host's instance: never destroyed (a gba::sha1 call on another thread can never meet a dead object; release()
    // frees the image only once no memo() reads it)
    static RomCache& process();

private:
    enum : int { kEmpty = 0, kFilling = 1, kReady = 2, kFailed = 3 };
    struct FreeDeleter { void operator()(uint8_t* p) const; };
    void fill_body();
    void join();

    std::thread thread_;
    std::atomic<int> state_{kEmpty};
    std::atomic<bool> stop_{false};
    std::string path_;
    FileStamp stamp_;
    std::unique_ptr<uint8_t, FreeDeleter> image_;
    std::size_t size_ = 0;
    Digest digest_{};
    FillStats fs_;
    Sha1Fn sha1_ = nullptr;
    std::size_t chunk_ = 0;
    int core_ = -1;
    mutable std::atomic<uint64_t> memo_hits_{0};
    mutable std::atomic<uint64_t> memo_misses_{0};
    mutable std::atomic<int> readers_{0};   // memo() calls inside the image (release() waits for them)
};

// The "blt2rom:" device's file (host-tested; the newlib devoptab in swboot.cpp is a thin shell over these)
struct RomFile {
    const uint8_t* data = nullptr;
    uint64_t size = 0;
    uint64_t pos = 0;
};
inline constexpr const char* kDevice = "blt2rom";
inline constexpr const char* kDevicePath = "blt2rom:/blt2.nds";   // what a session gets as its rom_path
inline constexpr uint32_t kDeviceBlock = 64u * 1024u;            // st_blksize: newlib's FILE buffer for the device
bool rom_open(RomFile& f, const RomCache& c);                     // false: no ready image
int64_t rom_read(RomFile& f, void* dst, std::size_t len);         // bytes copied (0 at the end)
int64_t rom_seek(RomFile& f, int64_t off, int whence);            // the new position, -1 = invalid
// Registers the device once (Switch; false elsewhere or when newlib refused it)
bool install_device();

// (1) The construct: start_session's own steps and the zero window's timeline, as two log lines.
struct ConstructTimes {
    double stop_ms = 0;      // the previous session's teardown
    double prep_ms = 0;      // save recovery, clock hold, voice/sfx hand-over (before create)
    double rom_wait_ms = 0;  // waiting for a running ROM fill
    double create_ms = 0;    // EngineSession::create (the window)
    double after_ms = 0;     // after create (logs, vsync, present path)
};
std::string construct_line(const ConstructTimes& t, const zero_alloc::Stats& z, bool swboot, bool rom_cached,
                           uint64_t rom_size);
std::string timeline_line(const zero_alloc::Stats& z, uint64_t rom_size, uint64_t nds_size);

// (1) + (3) The boot window: from the end of the construct to the session's InGame phase.
class BootMeter {
public:
    static constexpr double kTurboStepS = 0.025;   // a step this long ran the fast-forward (24 DS frames, not 1)
    static constexpr double kDrawWindowS = 0.22;   // (3): the next draw comes no later than this after the last one

    void begin(double now, double construct_s, bool throttle);
    bool active() const { return active_; }
    // one tick: the step's time (the session stepped this tick)
    void on_step(double step_s);
    // (3): may this tick skip the room screen's draw and present? (a fast-forward step, the throttle on, and the next
    // tick is still due inside the heartbeat window)
    bool skip_draw(double now) const;
    void on_drawn(double now, double ui_s, double present_s);
    void on_skipped();
    void on_tick_end(double now);
    // the window ended (InGame, or the session went away): the summary line; nds/turbo frames from the session's
    // frontend stats (0 = unknown)
    std::string finish(double now, const char* why, uint64_t nds_frames, uint64_t turbo_frames);

    // read-outs (tests)
    uint32_t ticks() const { return ticks_; }
    uint32_t drawn() const { return drawn_; }
    uint32_t skipped() const { return skipped_; }
    uint32_t turbo_steps() const { return turbo_steps_; }

private:
    bool active_ = false;
    bool throttle_ = false;
    double t_begin_ = 0, construct_s_ = 0;
    double last_draw_ = 0, last_tick_end_ = 0, last_tick_s_ = 0;
    bool last_step_turbo_ = false;
    double step_s_ = 0, turbo_step_s_ = 0, ui_s_ = 0, present_s_ = 0;
    uint32_t ticks_ = 0, drawn_ = 0, skipped_ = 0, turbo_steps_ = 0;
};

// The number after "\"key\":" in a frontend_stats JSON line (0 when absent)
uint64_t json_number(const std::string& json, const char* key);

#if BLT2_SWBOOT_SHA1
// The frozen gba::sha1 itself (on the Switch: past the link wrap, __real_): the fill's digest
Digest real_sha1(const void* data, std::size_t len);
#endif

}  // namespace blt2::switch_host::swboot
