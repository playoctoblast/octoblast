// app20/host/switch/swboot.cpp -- [v3.1 SWBOOT] see swboot.h.
#include "swboot.h"

#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__SWITCH__)
#include <errno.h>
#include <fcntl.h>
#include <new>
#include <switch.h>
#include <sys/iosupport.h>
#endif

#if BLT2_SWBOOT_SHA1
#include "sha1.h"   // wp2/net_src (frozen; read only): gba::sha1, the function the session and layer A call
#endif

namespace blt2::switch_host::swboot {

namespace {

double now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::atomic<RomCache*> g_installed{nullptr};

std::string mib(uint64_t bytes) {
    char b[32];
    if (bytes >= (uint64_t(1) << 20)) std::snprintf(b, sizeof b, "%.1f MiB", double(bytes) / double(1 << 20));
    else std::snprintf(b, sizeof b, "%.1f KiB", double(bytes) / 1024.0);
    return b;
}

}  // namespace

FileStamp stamp_of(const std::string& path) {
    FileStamp s;
    struct stat st{};
    if (path.empty() || ::stat(path.c_str(), &st) != 0) return s;
    s.ok = true;
    s.size = uint64_t(st.st_size);
    s.mtime = int64_t(st.st_mtime);
    return s;
}

// ------------------------------------------------------------------------------------------------- RomCache

void RomCache::FreeDeleter::operator()(uint8_t* p) const { std::free(p); }

RomCache::~RomCache() {
    if (installed() == this) install(nullptr);
    release();
}

void RomCache::install(RomCache* c) { g_installed.store(c, std::memory_order_release); }
RomCache* RomCache::installed() { return g_installed.load(std::memory_order_acquire); }
RomCache& RomCache::process() {
    static RomCache* c = new RomCache();   // never destroyed: see swboot.h
    return *c;
}

void RomCache::join() {
    if (thread_.joinable()) thread_.join();
}

void RomCache::start(const std::string& path, Sha1Fn sha1, std::size_t chunk, int core) {
    const int st = state_.load(std::memory_order_acquire);
    if ((st == kFilling || st == kReady) && path == path_) return;
    release();
    path_ = path;
    sha1_ = sha1;
    chunk_ = std::max<std::size_t>(chunk, 64 * 1024);
    core_ = core;
    fs_ = FillStats{};
    stop_.store(false, std::memory_order_relaxed);
    state_.store(kFilling, std::memory_order_release);
    thread_ = std::thread([this] { fill_body(); });
}

// The background fill: stat, one unbuffered read per chunk (newlib then hands each chunk to the device driver whole; a
// buffered FILE reads in BUFSIZ pieces), the SHA-1, the stamp checked again (a file replaced during the read is dropped).
void RomCache::fill_body() {
#if defined(__SWITCH__)
    if (core_ >= 0) {   // off the main thread's core (0); priority below the main thread (0x2C) and the 2D worker
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, core_, 1u << unsigned(core_));
        svcSetThreadPriority(CUR_THREAD_HANDLE, 0x30);
        svcSleepThread(0);
    }
#endif
    FillStats fs;
    fs.chunk = chunk_;
    auto fail = [&](const char* why) {
        fs.ok = false;
        fs.error = why;
        fs_ = fs;
        state_.store(kFailed, std::memory_order_release);
    };
    const double t0 = now_s();
    const FileStamp before = stamp_of(path_);
    if (!before.ok) return fail("stat failed");
    if (before.size == 0 || before.size > (uint64_t(1) << 30)) return fail("size out of range");
    std::unique_ptr<uint8_t, FreeDeleter> buf(static_cast<uint8_t*>(std::malloc(std::size_t(before.size))));
    if (!buf) return fail("out of memory");
    std::FILE* f = std::fopen(path_.c_str(), "rb");
    if (!f) return fail("open failed");
    std::setvbuf(f, nullptr, _IONBF, 0);
    uint64_t off = 0;
    while (off < before.size) {
        if (stop_.load(std::memory_order_relaxed)) {
            std::fclose(f);
            return fail("stopped");
        }
        const std::size_t want = std::size_t(std::min<uint64_t>(chunk_, before.size - off));
        const std::size_t got = std::fread(buf.get() + off, 1, want, f);
        ++fs.reads;
        if (got == 0) break;
        off += got;
    }
    std::fclose(f);
    fs.bytes = off;
    fs.read_ms = (now_s() - t0) * 1e3;
    if (off != before.size) return fail("short read");
    if (sha1_) {
        const double t1 = now_s();
        digest_ = sha1_(buf.get(), std::size_t(off));
        fs.sha1_ms = (now_s() - t1) * 1e3;
    }
    if (stamp_of(path_) != before) return fail("the file changed while it was read");
    image_ = std::move(buf);
    size_ = std::size_t(off);
    stamp_ = before;
    fs.ok = true;
    fs_ = fs;
    state_.store(kReady, std::memory_order_release);
}

bool RomCache::ready_for(const std::string& path, double* waited_ms) {
    if (waited_ms) *waited_ms = 0;
    if (path.empty() || path != path_) return false;
    const int st = state_.load(std::memory_order_acquire);
    if (st == kEmpty) return false;
    const double t0 = now_s();
    join();   // a running fill ends first (the session would read the same file otherwise)
    if (waited_ms && st == kFilling) *waited_ms = (now_s() - t0) * 1e3;
    if (state_.load(std::memory_order_acquire) != kReady) return false;
    if (stamp_of(path) != stamp_) {   // replaced since (another copy put on the card): read it again next time
        release();
        return false;
    }
    return true;
}

void RomCache::release() {
    stop_.store(true, std::memory_order_relaxed);
    join();
    state_.store(kEmpty, std::memory_order_seq_cst);
    while (readers_.load(std::memory_order_seq_cst) != 0) std::this_thread::yield();   // a memo() on another thread
    image_.reset();
    size_ = 0;
    digest_ = Digest{};
    stamp_ = FileStamp{};
    path_.clear();
}

bool RomCache::memo(const void* data, std::size_t len, Digest* out) const {
    if (data == nullptr || out == nullptr || len == 0) return false;
    struct Reader {   // release() frees the image only after the state left kReady and no reader is inside
        const RomCache& c;
        explicit Reader(const RomCache& rc) : c(rc) { c.readers_.fetch_add(1, std::memory_order_seq_cst); }
        ~Reader() { c.readers_.fetch_sub(1, std::memory_order_seq_cst); }
    } reader(*this);
    if (state_.load(std::memory_order_seq_cst) != kReady || sha1_ == nullptr || len != size_) return false;
    if (data != image_.get() && std::memcmp(data, image_.get(), len) != 0) {
        memo_misses_.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    *out = digest_;
    memo_hits_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

std::string RomCache::fill_line() const {
    char b[512];
    if (!fs_.ok) {
        std::snprintf(b, sizeof b, "[blt2][switch][swboot] ROM cache: not filled (%s; %s): sessions read the file "
                      "themselves", fs_.error.empty() ? "no fill" : fs_.error.c_str(), path_.c_str());
        return b;
    }
    const double mbs = fs_.read_ms > 0 ? double(fs_.bytes) / double(1 << 20) / (fs_.read_ms / 1e3) : 0.0;
    std::snprintf(b, sizeof b, "[blt2][switch][swboot] ROM cache: %s read in %.0f ms (%.1f MiB/s, %u reads of %s, "
                  "background thread) and its SHA-1 in %.0f ms (%02x%02x%02x%02x…); sessions read it through %s",
                  mib(fs_.bytes).c_str(), fs_.read_ms, mbs, fs_.reads, mib(fs_.chunk).c_str(), fs_.sha1_ms,
                  digest_[0], digest_[1], digest_[2], digest_[3], kDevicePath);
    return b;
}

// ------------------------------------------------------------------------------------------------- the device

bool rom_open(RomFile& f, const RomCache& c) {
    f = RomFile{};
    if (!c.ready()) return false;
    f.data = c.data();
    f.size = c.size();
    f.pos = 0;
    return f.data != nullptr;
}

int64_t rom_read(RomFile& f, void* dst, std::size_t len) {
    if (f.data == nullptr || dst == nullptr || f.pos >= f.size) return 0;
    const uint64_t n = std::min<uint64_t>(len, f.size - f.pos);
    std::memcpy(dst, f.data + f.pos, std::size_t(n));
    f.pos += n;
    return int64_t(n);
}

int64_t rom_seek(RomFile& f, int64_t off, int whence) {
    int64_t base = 0;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = int64_t(f.pos);
    else if (whence == SEEK_END) base = int64_t(f.size);
    else return -1;
    const int64_t p = base + off;
    if (p < 0) return -1;
    f.pos = uint64_t(p);   // past the end is allowed (reads return 0), as for a regular file
    return p;
}

#if defined(__SWITCH__)
namespace {

int dev_open(struct _reent* r, void* fs, const char* /*path*/, int flags, int /*mode*/) {
    RomFile* f = new (fs) RomFile();
    if ((flags & O_ACCMODE) != O_RDONLY) {
        r->_errno = EROFS;
        return -1;
    }
    RomCache* c = RomCache::installed();
    if (c == nullptr || !rom_open(*f, *c)) {
        r->_errno = ENOENT;
        return -1;
    }
    return 0;
}

int dev_close(struct _reent* /*r*/, void* /*fd*/) { return 0; }

ssize_t dev_read(struct _reent* /*r*/, void* fd, char* ptr, size_t len) {
    return ssize_t(rom_read(*static_cast<RomFile*>(fd), ptr, len));
}

off_t dev_seek(struct _reent* r, void* fd, off_t pos, int dir) {
    const int64_t p = rom_seek(*static_cast<RomFile*>(fd), int64_t(pos), dir);
    if (p < 0) {
        r->_errno = EINVAL;
        return -1;
    }
    return off_t(p);
}

void fill_stat(struct stat* st, uint64_t size) {
    std::memset(st, 0, sizeof *st);
    st->st_mode = S_IFREG | 0444;
    st->st_nlink = 1;
    st->st_size = off_t(size);
    st->st_blksize = kDeviceBlock;
}

int dev_fstat(struct _reent* /*r*/, void* fd, struct stat* st) {
    fill_stat(st, static_cast<RomFile*>(fd)->size);
    return 0;
}

int dev_stat(struct _reent* r, const char* /*file*/, struct stat* st) {
    RomCache* c = RomCache::installed();
    if (c == nullptr || !c->ready()) {
        r->_errno = ENOENT;
        return -1;
    }
    fill_stat(st, c->size());
    return 0;
}

devoptab_t g_dev{};

}  // namespace

bool install_device() {
    static int done = -1;
    if (done < 0) {
        g_dev.name = kDevice;
        g_dev.structSize = sizeof(RomFile);
        g_dev.open_r = dev_open;
        g_dev.close_r = dev_close;
        g_dev.read_r = dev_read;
        g_dev.seek_r = dev_seek;
        g_dev.fstat_r = dev_fstat;
        g_dev.stat_r = dev_stat;
        done = AddDevice(&g_dev) >= 0 ? 1 : 0;
    }
    return done == 1;
}
#else
bool install_device() { return false; }
#endif

// ------------------------------------------------------------------------------------------------- (1) lines

std::string construct_line(const ConstructTimes& t, const zero_alloc::Stats& z, bool swboot, bool rom_cached,
                           uint64_t rom_size) {
    char b[640];
    const double total = t.stop_ms + t.prep_ms + t.rom_wait_ms + t.create_ms + t.after_ms;
    std::snprintf(b, sizeof b, "[blt2][switch][swboot] construct %.2f s (swboot %s, ROM %s%s): stop %.0f ms, prep %.0f ms, "
                  "ROM wait %.0f ms, create %.0f ms (zero-filled %" PRIu64 " blocks, %s, in %.1f ms), after %.0f ms",
                  total / 1e3, swboot ? "on" : "off (noswboot)",
                  rom_cached ? "from the cache " : "read by the session from the card",
                  rom_cached ? (std::string("(") + mib(rom_size) + ")").c_str() : "",
                  t.stop_ms, t.prep_ms, t.rom_wait_ms, t.create_ms, z.allocations, mib(z.bytes).c_str(),
                  double(z.zero_ns) / 1e6, t.after_ms);
    return b;
}

std::string timeline_line(const zero_alloc::Stats& z, uint64_t rom_size, uint64_t nds_size) {
    std::string s = "[blt2][switch][swboot] construct timeline (ms from the create; blocks >= 1 MiB and blocks after a "
                    "gap >= 5 ms; rom = a ROM-sized block, nds = the NDS object):";
    char b[160];
    const uint32_t n = std::min<uint32_t>(z.events, uint32_t(zero_alloc::kMaxEvents));
    for (uint32_t i = 0; i < n; ++i) {
        const zero_alloc::Event& e = z.timeline[i];
        const char* tag = (rom_size && e.bytes == rom_size) ? " rom" : (nds_size && e.bytes == nds_size) ? " nds" : "";
        std::snprintf(b, sizeof b, "%s +%.1f (gap %.1f)%s %s z%.1f", i ? " |" : "", e.t_us / 1e3, e.gap_us / 1e3, tag,
                      mib(e.bytes).c_str(), e.zero_us / 1e3);
        s += b;
    }
    if (z.events_dropped) {
        std::snprintf(b, sizeof b, " | (%u more not kept)", z.events_dropped);
        s += b;
    }
    std::snprintf(b, sizeof b, " | last block +%.1f", z.last_us / 1e3);
    s += b;
    return s;
}

// ------------------------------------------------------------------------------------------------- BootMeter

void BootMeter::begin(double now, double construct_s, bool throttle) {
    *this = BootMeter{};
    active_ = true;
    throttle_ = throttle;
    t_begin_ = now;
    construct_s_ = construct_s;
    last_draw_ = now;
    last_tick_end_ = now;
}

void BootMeter::on_step(double step_s) {
    if (!active_) return;
    step_s_ += step_s;
    last_step_turbo_ = step_s >= kTurboStepS;
    if (last_step_turbo_) {
        ++turbo_steps_;
        turbo_step_s_ += step_s;
    }
}

bool BootMeter::skip_draw(double now) const {
    if (!active_ || !throttle_ || !last_step_turbo_ || last_tick_s_ <= 0) return false;
    // the next tick's draw would end about one tick from now: skip this one only when that one still comes in time
    return (now + last_tick_s_) - last_draw_ <= kDrawWindowS;
}

void BootMeter::on_drawn(double now, double ui_s, double present_s) {
    if (!active_) return;
    ++drawn_;
    ui_s_ += ui_s;
    present_s_ += present_s;
    last_draw_ = now;
}

void BootMeter::on_skipped() {
    if (active_) ++skipped_;
}

void BootMeter::on_tick_end(double now) {
    if (!active_) return;
    ++ticks_;
    last_tick_s_ = now - last_tick_end_;
    last_tick_end_ = now;
}

std::string BootMeter::finish(double now, const char* why, uint64_t nds_frames, uint64_t turbo_frames) {
    const double total = now - t_begin_;
    const double other = std::max(0.0, total - step_s_ - ui_s_ - present_s_);
    char b[900];
    char fr[200] = "DS frames unknown";
    if (nds_frames) {
        const double fps = total > 0 ? double(nds_frames) / total : 0.0;
        const double per_ff = turbo_frames && turbo_step_s_ > 0 ? turbo_step_s_ * 1e3 / double(turbo_frames) : 0.0;
        std::snprintf(fr, sizeof fr, "%" PRIu64 " DS frames (%" PRIu64 " fast-forward, %.2f ms each) = %.0f frames/s "
                      "(%.1fx real time)", nds_frames, turbo_frames, per_ff, fps, fps / 59.8261);
    }
    std::snprintf(b, sizeof b, "[blt2][switch][swboot] boot %.2f s (%s, throttle %s): %s; %u ticks: steps %.2f s "
                  "(%u fast-forward steps %.2f s), room screen drawn %u times (UI %.2f s, present %.2f s), skipped %u; "
                  "other %.2f s; match start = construct %.2f s + boot %.2f s = %.2f s",
                  total, why, throttle_ ? "on" : "off", fr, ticks_, step_s_, turbo_steps_, turbo_step_s_, drawn_, ui_s_,
                  present_s_, skipped_, other, construct_s_, total, construct_s_ + total);
    active_ = false;
    return b;
}

uint64_t json_number(const std::string& json, const char* key) {
    const std::string k = std::string("\"") + key + "\":";
    const size_t p = json.find(k);
    if (p == std::string::npos) return 0;
    return std::strtoull(json.c_str() + p + k.size(), nullptr, 10);
}

}  // namespace blt2::switch_host::swboot

// ------------------------------------------------------------------------------------------------- gba::sha1 wrap
#if BLT2_SWBOOT_SHA1
#if defined(__SWITCH__)
// The link wrap (host/switch/CMakeLists.txt, -Wl,--wrap=_ZN3gba4sha1EPKvm): every call of gba::sha1 in the program
// (session/emu_session.cpp core_start's rom_known, wp2/net_src/wm_hle.cpp's relay ROM SHA-1) lands
// here; __real_X is the frozen gba::sha1 itself. The cached image's digest answers a call whose bytes are that image
// byte for byte (RomCache::memo); every other call is the real function.
extern "C" {
gba::Sha1Digest __real__ZN3gba4sha1EPKvm(const void* data, std::size_t len);
gba::Sha1Digest __wrap__ZN3gba4sha1EPKvm(const void* data, std::size_t len) {
    if (blt2::switch_host::swboot::RomCache* c = blt2::switch_host::swboot::RomCache::installed()) {
        blt2::switch_host::swboot::Digest d;
        if (c->memo(data, len, &d)) {
            gba::Sha1Digest r;
            r.bytes = d;
            return r;
        }
    }
    return __real__ZN3gba4sha1EPKvm(data, len);
}
}  // extern "C"
blt2::switch_host::swboot::Digest blt2::switch_host::swboot::real_sha1(const void* data, std::size_t len) {
    return __real__ZN3gba4sha1EPKvm(data, len).bytes;
}
#else
// host tests: no wrap; the real function directly
blt2::switch_host::swboot::Digest blt2::switch_host::swboot::real_sha1(const void* data, std::size_t len) {
    return gba::sha1(data, len).bytes;
}
#endif
#endif
