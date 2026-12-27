// app20/host/switch/tests/test_swboot.cpp -- [v3.1 SWBOOT] (swboot.h, docs/v31/w1_SWBOOT.md) on the host: the ROM cache
// (background fill with large reads, the stamp check, release), the SHA-1 memo (only byte-identical data gets the cached
// digest), the "blt2rom:" device's file functions under the read pattern of session/emu_session.cpp read_file (fseek END,
// ftell, fseek SET, fread), the boot meter's draw throttle (never a gap the voice heartbeat would notice) and the lines.
// The newlib devoptab shell and the link wrap are Switch-only (the console log checks them).
#include "swboot.h"

#include "sha1.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#define CHECK(cond, msg)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

namespace sb = blt2::switch_host::swboot;
namespace za = blt2::switch_host::zero_alloc;

namespace {

std::vector<uint8_t> random_bytes(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<uint8_t> v(n);
  for (auto& b : v) b = uint8_t(rng());
  return v;
}

void write_file(const std::string& path, const std::vector<uint8_t>& v) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  CHECK(f != nullptr, "temp file");
  CHECK(std::fwrite(v.data(), 1, v.size(), f) == v.size(), "temp write");
  std::fclose(f);
}

int sha1_calls = 0;
sb::Digest counting_sha1(const void* d, size_t n) {
  ++sha1_calls;
  return sb::real_sha1(d, n);
}

// session/emu_session.cpp read_file, against the device's file functions instead of a FILE
std::vector<uint8_t> read_file_pattern(const sb::RomCache& c, size_t piece) {
  sb::RomFile f;
  CHECK(sb::rom_open(f, c), "rom_open on a ready cache");
  const int64_t end = sb::rom_seek(f, 0, SEEK_END);
  CHECK(end == int64_t(c.size()), "seek END = size");
  CHECK(sb::rom_seek(f, 0, SEEK_CUR) == end, "tell");
  CHECK(sb::rom_seek(f, 0, SEEK_SET) == 0, "seek SET");
  std::vector<uint8_t> out(static_cast<size_t>(end));
  size_t off = 0;
  while (off < out.size()) {
    const int64_t got = sb::rom_read(f, out.data() + off, std::min(piece, out.size() - off));
    CHECK(got > 0, "read progresses");
    off += size_t(got);
  }
  uint8_t extra = 0;
  CHECK(sb::rom_read(f, &extra, 1) == 0, "read at the end = 0");
  return out;
}

}  // namespace

int main() {
  char tmpl[] = "/tmp/swboot_test_XXXXXX";
  const char* dir = mkdtemp(tmpl);
  CHECK(dir != nullptr, "mkdtemp");
  const std::string rom = std::string(dir) + "/blt2.nds";

  {   // the fill: large reads, the real digest, the bytes of the file
    const auto bytes = random_bytes((5u << 20) + 123, 1);
    write_file(rom, bytes);
    sb::RomCache c;
    sha1_calls = 0;
    c.start(rom, counting_sha1, size_t(1) << 20);
    c.start(rom, counting_sha1, size_t(1) << 20);   // same path: a no-op (no second thread, no second read)
    double waited = -1;
    CHECK(c.ready_for(rom, &waited), "ready_for after the fill");
    CHECK(waited >= 0, "waited reported");
    CHECK(sha1_calls == 1, "one SHA-1 per fill");
    CHECK(c.size() == bytes.size() && std::memcmp(c.data(), bytes.data(), bytes.size()) == 0, "cached bytes = file");
    CHECK(c.digest() == gba::sha1(bytes.data(), bytes.size()).bytes, "cached digest = gba::sha1 of the file");
    CHECK(c.fill_stats().ok && c.fill_stats().reads == 6 && c.fill_stats().bytes == bytes.size(), "6 reads of 1 MiB");
    CHECK(c.fill_line().find("ROM cache: 5.0 MiB read") != std::string::npos, "fill line");
    CHECK(!c.ready_for(rom + ".other"), "another path: not this cache");

    // the device under read_file's pattern, in small and large pieces
    CHECK(read_file_pattern(c, 1024) == bytes, "device read 1 KiB pieces");
    CHECK(read_file_pattern(c, 64 * 1024) == bytes, "device read 64 KiB pieces");
    CHECK(read_file_pattern(c, 8u << 20) == bytes, "device read one piece");
    sb::RomFile f;
    CHECK(sb::rom_open(f, c), "open");
    CHECK(sb::rom_seek(f, -1, SEEK_SET) == -1, "negative position refused");
    CHECK(sb::rom_seek(f, 7, 99) == -1, "unknown whence refused");
    CHECK(sb::rom_seek(f, int64_t(bytes.size()) + 10, SEEK_SET) == int64_t(bytes.size()) + 10, "past the end allowed");
    uint8_t one = 0;
    CHECK(sb::rom_read(f, &one, 1) == 0, "past the end reads 0");
    CHECK(sb::rom_seek(f, -int64_t(bytes.size()), SEEK_END) == 0 && sb::rom_read(f, &one, 1) == 1 && one == bytes[0],
          "seek from the end");

    // the memo: only the cached image byte for byte
    sb::RomCache::install(&c);
    CHECK(sb::RomCache::installed() == &c, "installed");
    std::vector<uint8_t> copy = bytes;
    sb::Digest d{};
    CHECK(c.memo(copy.data(), copy.size(), &d) && d == c.digest(), "memo: an identical copy hits");
    CHECK(c.memo(c.data(), c.size(), &d) && d == c.digest(), "memo: the image itself hits");
    copy[copy.size() / 2] ^= 1;
    CHECK(!c.memo(copy.data(), copy.size(), &d), "memo: one byte different misses");
    copy[copy.size() / 2] ^= 1;
    copy.back() ^= 0x80;
    CHECK(!c.memo(copy.data(), copy.size(), &d), "memo: the last byte different misses");
    CHECK(!c.memo(copy.data(), copy.size() - 1, &d), "memo: another length misses");
    CHECK(!c.memo(nullptr, copy.size(), &d), "memo: null misses");
    CHECK(c.memo_hits() == 2 && c.memo_misses() == 2, "memo counters (length / null refusals not counted)");

    // a replaced file (other size): dropped at the next session start, filled again on request
    const auto bytes2 = random_bytes((3u << 20) + 7, 2);
    write_file(rom, bytes2);
    CHECK(!c.ready_for(rom), "changed file: not used");
    CHECK(!c.ready() && c.data() == nullptr && c.size() == 0, "changed file: image dropped");
    CHECK(!c.memo(bytes.data(), bytes.size(), &d), "dropped image: no memo");
    c.start(rom, counting_sha1, size_t(4) << 20);
    CHECK(c.ready_for(rom) && c.size() == bytes2.size() && std::memcmp(c.data(), bytes2.data(), bytes2.size()) == 0,
          "refilled with the new file");
    CHECK(c.fill_stats().reads == 1, "one 4 MiB read");
    c.release();
    CHECK(!c.ready() && !c.ready_for(rom), "released");
    CHECK(!sb::rom_open(f, c), "no device file without an image");
    sb::RomCache::install(nullptr);
  }
  {   // a missing file: the fill fails, sessions read the file themselves
    sb::RomCache c;
    c.start(std::string(dir) + "/missing.nds", counting_sha1);
    CHECK(!c.ready_for(std::string(dir) + "/missing.nds"), "missing file: not ready");
    CHECK(c.fill_line().find("not filled (stat failed") != std::string::npos, "fill line names the failure");
  }
  {   // release while a fill runs (app exit right after start): joins, no image
    const auto big = random_bytes(16u << 20, 3);
    write_file(rom, big);
    sb::RomCache c;
    c.start(rom, counting_sha1, 64 * 1024);
    c.release();
    CHECK(!c.ready() && c.data() == nullptr, "release during the fill");
  }
  {   // stamp_of
    CHECK(!sb::stamp_of(std::string(dir) + "/missing.nds").ok, "missing: no stamp");
    const sb::FileStamp s = sb::stamp_of(rom);
    CHECK(s.ok && s.size == (16u << 20), "stamp size");
  }

  {   // the boot meter: the throttle never leaves the screen undrawn for longer than the heartbeat window
    std::mt19937 rng(7);
    // the console's boot ticks: 24 DS frames each (~96 ms at 1785 MHz); neighbouring ticks within +-10 %
    std::uniform_real_distribution<double> tick(0.090, 0.110);
    for (int run = 0; run < 50; ++run) {
      sb::BootMeter m;
      double t = 100.0;
      m.begin(t, 5.0, true);
      double last_draw = t, worst = 0;
      for (int i = 0; i < 400; ++i) {
        const double step = tick(rng) - 0.004;
        t += step;
        m.on_step(step);
        if (m.skip_draw(t)) {
          m.on_skipped();
        } else {
          t += 0.004;   // UI + present
          m.on_drawn(t, 0.002, 0.002);
          worst = std::max(worst, t - last_draw);
          last_draw = t;
        }
        m.on_tick_end(t);
      }
      CHECK(worst <= 0.25, "throttle: every draw within the 250 ms heartbeat window");
      CHECK(m.skipped() > 0 && m.drawn() > 0 && m.turbo_steps() == 400 && m.ticks() == 400, "throttle: some skipped");
      CHECK(m.skipped() <= m.drawn() + 1, "throttle: at most every other tick skipped");
    }
    {   // throttle off (noswboot), or 1x steps: every tick drawn
      sb::BootMeter m;
      m.begin(0, 1.0, false);
      double t = 0;
      for (int i = 0; i < 20; ++i) { t += 0.096; m.on_step(0.096); CHECK(!m.skip_draw(t), "throttle off"); m.on_drawn(t, 0, 0); m.on_tick_end(t); }
      sb::BootMeter m1;
      m1.begin(0, 1.0, true);
      t = 0;
      for (int i = 0; i < 20; ++i) { t += 0.016; m1.on_step(0.010); CHECK(!m1.skip_draw(t), "1x steps"); m1.on_drawn(t, 0, 0); m1.on_tick_end(t); }
      const std::string line = m1.finish(t, "InGame", 2320, 2300);
      CHECK(line.find("boot 0.32 s (InGame, throttle on): 2320 DS frames (2300 fast-forward") != std::string::npos, "finish line");
      CHECK(line.find("match start = construct 1.00 s + boot 0.32 s = 1.32 s") != std::string::npos, "match start sum");
      CHECK(!m1.active() && !m1.skip_draw(t), "finished: inactive");
    }
    {   // before begin: inert
      sb::BootMeter m;
      m.on_step(0.1);
      CHECK(!m.active() && !m.skip_draw(1.0) && m.ticks() == 0, "inactive meter");
    }
  }

  {   // json_number, the lines
    const std::string js = "{\"frames\":177,\"nds_frames\":2400,\"turbo_frames\":2320,\"x\":1}";
    CHECK(sb::json_number(js, "nds_frames") == 2400 && sb::json_number(js, "turbo_frames") == 2320, "json numbers");
    CHECK(sb::json_number(js, "missing") == 0, "json missing");
    za::Stats z;
    z.allocations = 253;
    z.bytes = 241313791;
    z.zero_ns = 47'000'000;
    z.events = 3;
    z.timeline[0] = {12, 12, 67108864, 9000};
    z.timeline[1] = {3100000, 3088000, 8192, 1};
    z.timeline[2] = {3150000, 50000, 94130984, 15000};
    z.last_us = 5190000;
    sb::ConstructTimes ct;
    ct.create_ms = 5190;
    const std::string cl = sb::construct_line(ct, z, true, true, 67108864);
    CHECK(cl.find("construct 5.19 s (swboot on, ROM from the cache (64.0 MiB))") != std::string::npos, "construct line");
    CHECK(cl.find("zero-filled 253 blocks, 230.1 MiB, in 47.0 ms") != std::string::npos, "construct line zeroing");
    const std::string tl = sb::timeline_line(z, 67108864, 94130984);
    CHECK(tl.find("+0.0 (gap 0.0) rom 64.0 MiB z9.0") != std::string::npos, "timeline rom");
    CHECK(tl.find("+3100.0 (gap 3088.0) 8.0 KiB") != std::string::npos, "timeline gap");
    CHECK(tl.find(" nds 89.8 MiB z15.0") != std::string::npos, "timeline nds");
    CHECK(tl.find("last block +5190.0") != std::string::npos, "timeline end");
    const std::string off = sb::construct_line(ct, z, false, false, 67108864);
    CHECK(off.find("swboot off (noswboot), ROM read by the session from the card)") != std::string::npos, "noswboot line");
  }
  {   // the zero window's timeline (session_zero_alloc.h): big blocks and blocks after a gap, the zero-fill's time
    // the buffers first, the window after them: filling 2 MiB takes ~8 ms at -O0, which inside the window would put the
    // first small block after a gap of >= kGapUs (a third timeline entry; V31-SWBOOT-T)
    std::vector<unsigned char> small(64, 0x80), big(2u << 20, 0x80), after(32, 0x80), quick(16, 0x80);
    za::Window w;
    za::on_alloc(small.data(), small.size());     // first block: gap from the opening (tiny): not a timeline entry
    za::on_alloc(big.data(), big.size());         // >= 1 MiB: an entry
    std::this_thread::sleep_for(std::chrono::milliseconds(12));
    za::on_alloc(after.data(), after.size());     // after a 12 ms gap: an entry
    za::on_alloc(quick.data(), quick.size());     // right after: not
    const za::Stats& s = w.stats();
    CHECK(s.allocations == 4 && s.events == 2, "two timeline entries");
    CHECK(s.timeline[0].bytes == big.size() && s.timeline[1].bytes == after.size(), "entries: the big one, the late one");
    CHECK(s.timeline[1].gap_us >= 10000 && s.timeline[1].t_us >= s.timeline[0].t_us + 10000, "gap measured");
    CHECK(s.zero_ns > 0 && s.last_us >= s.timeline[1].t_us && w.elapsed_us() >= s.last_us, "times");
    CHECK(big[0] == 0 && big.back() == 0 && quick[0] == 0, "still zero-filled");
  }
  unlink(rom.c_str());
  rmdir(dir);
  std::printf("swboot tests passed\n");
  return 0;
}
