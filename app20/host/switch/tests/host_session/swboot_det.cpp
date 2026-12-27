// app20/host/switch/tests/host_session/swboot_det.cpp -- [v3.1 SWBOOT] (docs/v31/w1_SWBOOT.md) the Switch session code on
// the desk: what a match start costs and whether a second session of a run is the very session a fresh process gets.
//
//   blt2_switch_swboot_det --rom ROM --save SAV --out DIR [--kind party|single] [--sessions N] [--hashes H]
//                          [--extra F] [--dirty MiB] [--no-zero] [--recycle] [--t2d N] [--rom-cache] [--alloc-list]
//                          [--skip2d] [--state]
//
// Like the console host (main_switch.cpp start_session), every session is built inside a zero_alloc::Window
// (host/switch/session_zero_alloc.h): this program replaces the global operator new forms so that every block the main
// thread gets during EngineSession::create is zero-filled and timed, as the NRO's link wraps do. --no-zero leaves the
// blocks as the allocator hands them out (the negative control). --dirty fills and frees that many MiB of heap before every
// session after the first. --recycle makes this program's allocator behave like newlib's on the console: a freed block of
// >= 1 MiB is kept and handed back, as it is (the previous session's bytes), to the next request of the same size and
// alignment -- macOS's own allocator returns fresh pages for blocks this large, so without it the negative control could
// not fail. --recycle is also what keeping the construct's large blocks across matches would do (docs/v31/w1_SWBOOT.md). The save file is reset from SAV before every
// session (the game writes it during the boot). --rom-cache: sessions after the first read the ROM bytes the RomCache
// (host/switch/swboot.h) filled, written to DIR/rom_cached.nds (the bytes a console session reads through blt2rom:).
//
// Per session one JSON line: construct ms (create), boot ms (create to phase InGame), DS frames, the FNV-1a of the first H
// per-frame screen hashes (SessionConfig::frame_hashes, the boot fast-forward included), the FNV-1a of the main RAM after
// --extra DS frames past InGame, rom_known, the zero window's numbers and its construct timeline. Run once with
// --sessions 1 (the fresh-process reference) and once with --sessions 2+ --dirty: equal digests = the second match is
// the fresh one. Defaults --hashes 1400 --extra 0 (the boot golden: the screens through InGame and the RAM AT InGame;
// docs/v31/w1_SWBOOTC2.md C2-5): since C2 the party is ~980 frames into its WM session by frame 2400 (the in-process
// relay runs in real time), and the RAM there took a second value in 3 of 18 C2 sessions on a loaded machine; the old
// --hashes 2400 --extra 120 is no longer a boot-only golden (pass it explicitly for that measurement).
// [CORE-35 SWBOOT-1] --skip2d: the console's boot skip (main_switch.cpp: no 2D pictures while the phase is Booting);
// the screen digest then changes, the RAM digest must not. --state: also a savestate of the console at the end
// (DIR/state_<i>.mst, its FNV-1a as "state_digest").
#include "session/session_api.h"
#include "session/switch/switch_session_ext.h"
#include "session_zero_alloc.h"
#include "swboot.h"

#define SDL_MAIN_HANDLED
#include <SDL.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <vector>

namespace za = blt2::switch_host::zero_alloc;
namespace sb = blt2::switch_host::swboot;
using namespace blt2::session;

// ---- the NRO's operator new wraps, as replaced global allocation functions (macOS has no --wrap) ----
static bool g_zero = true;
static bool g_recycle = false;
namespace {
struct BigBlock {
  void* p;
  std::size_t n, al;
};
constexpr std::size_t kRecycleMin = std::size_t(1) << 20;
constexpr int kSlots = 512;
BigBlock g_live[kSlots];   // >= 1 MiB blocks handed out (--recycle)
BigBlock g_pool[kSlots];   // freed ones, kept for the next request of their size
int g_nlive = 0, g_npool = 0;
std::mutex g_mx;
uint64_t g_reused = 0;
void* pool_take(std::size_t n, std::size_t al) {
  std::lock_guard<std::mutex> lk(g_mx);
  for (int i = 0; i < g_npool; ++i) {
    if (g_pool[i].n == n && g_pool[i].al == al) {
      void* p = g_pool[i].p;
      g_pool[i] = g_pool[--g_npool];
      ++g_reused;
      return p;
    }
  }
  return nullptr;
}
void track(void* p, std::size_t n, std::size_t al) {
  std::lock_guard<std::mutex> lk(g_mx);
  if (g_nlive < kSlots) g_live[g_nlive++] = BigBlock{p, n, al};
}
bool untrack_to_pool(void* p) {
  std::lock_guard<std::mutex> lk(g_mx);
  for (int i = 0; i < g_nlive; ++i) {
    if (g_live[i].p == p) {
      if (g_npool < kSlots) g_pool[g_npool++] = g_live[i];
      else std::free(p);
      g_live[i] = g_live[--g_nlive];
      return true;
    }
  }
  return false;
}
void* raw_alloc(std::size_t n, std::size_t al) {
  if (g_recycle && n >= kRecycleMin) {
    if (void* p = pool_take(n, al)) {
      track(p, n, al);
      return p;
    }
  }
  void* p = nullptr;
  if (al == 0) p = std::malloc(n ? n : 1);
  else if (posix_memalign(&p, al < sizeof(void*) ? sizeof(void*) : al, n ? n : 1) != 0) p = nullptr;
  if (p && g_recycle && n >= kRecycleMin) track(p, n, al);
  return p;
}
void raw_free(void* p) {
  if (!p) return;
  if (g_recycle && untrack_to_pool(p)) return;
  std::free(p);
}
}  // namespace
static void* zalloc(std::size_t n, std::size_t al = 0) {
  void* p = raw_alloc(n, al);
  if (!p) throw std::bad_alloc();
  return g_zero ? za::on_alloc(p, n) : p;
}
void* operator new(std::size_t n) { return zalloc(n); }
void* operator new[](std::size_t n) { return zalloc(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
  try { return zalloc(n); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
  try { return zalloc(n); } catch (...) { return nullptr; }
}
void* operator new(std::size_t n, std::align_val_t al) { return zalloc(n, std::size_t(al)); }
void* operator new[](std::size_t n, std::align_val_t al) { return zalloc(n, std::size_t(al)); }
void operator delete(void* p) noexcept { raw_free(p); }
void operator delete[](void* p) noexcept { raw_free(p); }
void operator delete(void* p, std::size_t) noexcept { raw_free(p); }
void operator delete[](void* p, std::size_t) noexcept { raw_free(p); }
void operator delete(void* p, std::align_val_t) noexcept { raw_free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { raw_free(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { raw_free(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { raw_free(p); }

namespace {

uint64_t fnv(const void* d, std::size_t n, uint64_t h = 1469598103934665603ull) {
  const auto* b = static_cast<const uint8_t*>(d);
  for (std::size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
  return h;
}

bool copy_file(const std::string& from, const std::string& to) {
  std::FILE* in = std::fopen(from.c_str(), "rb");
  if (!in) return false;
  std::FILE* out = std::fopen(to.c_str(), "wb");
  if (!out) { std::fclose(in); return false; }
  char buf[65536];
  size_t n;
  bool ok = true;
  while ((n = std::fread(buf, 1, sizeof buf, in)) > 0) ok = ok && std::fwrite(buf, 1, n, out) == n;
  std::fclose(in);
  return std::fclose(out) == 0 && ok;
}

// a recycled heap: blocks of the construct's sizes filled with a pattern and freed again
void dirty_heap(std::size_t mib) {
  const std::size_t sizes[] = {94130984, 67108864, 67108864, 8u << 20, 1u << 20, 256u << 10, 4096, 512};
  std::vector<void*> v;
  std::size_t total = 0;
  for (int round = 0; total < (mib << 20) && round < 64; ++round) {
    for (std::size_t s : sizes) {
      void* p = std::malloc(s);
      if (!p) continue;
      std::memset(p, 0xA5, s);
      v.push_back(p);
      total += s;
      if (total >= (mib << 20)) break;
    }
  }
  for (void* p : v) std::free(p);
}

sb::Digest sha1_fn(const void* d, std::size_t n) { return sb::real_sha1(d, n); }

}  // namespace

int main(int argc, char** argv) {
  std::string rom, save, out = ".", kind = "party";
  int sessions = 2, hashes = 1400, extra = 0, t2d = -99;   // the boot golden (C2-5): see the header
  std::size_t dirty = 0;
  bool rom_cache = false, alloc_list = false, skip2d = false, state = false;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--rom") rom = next();
    else if (a == "--save") save = next();
    else if (a == "--out") out = next();
    else if (a == "--kind") kind = next();
    else if (a == "--sessions") sessions = std::atoi(next().c_str());
    else if (a == "--hashes") hashes = std::atoi(next().c_str());
    else if (a == "--extra") extra = std::atoi(next().c_str());
    else if (a == "--dirty") dirty = std::size_t(std::atoll(next().c_str()));
    else if (a == "--no-zero") g_zero = false;
    else if (a == "--recycle") g_recycle = true;
    else if (a == "--t2d") t2d = std::atoi(next().c_str());
    else if (a == "--rom-cache") rom_cache = true;
    else if (a == "--alloc-list") alloc_list = true;
    else if (a == "--skip2d") skip2d = true;
    else if (a == "--state") state = true;
    else { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
  }
  if (rom.empty() || save.empty()) { std::fprintf(stderr, "--rom and --save are required\n"); return 2; }
  setvbuf(stdout, nullptr, _IOLBF, 0);
  sdl_hints_before_init();
  SDL_SetMainReady();
  if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_TIMER) != 0) { std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError()); return 1; }

  sb::RomCache cache;
  std::string cached_rom;
  if (rom_cache) {
    cache.start(rom, sha1_fn, std::size_t(4) << 20);
    if (!cache.ready_for(rom)) { std::fprintf(stderr, "rom cache fill failed: %s\n", cache.fill_line().c_str()); return 1; }
    std::fprintf(stderr, "%s\n", cache.fill_line().c_str());
    cached_rom = out + "/rom_cached.nds";
    std::FILE* f = std::fopen(cached_rom.c_str(), "wb");
    if (!f || std::fwrite(cache.data(), 1, cache.size(), f) != cache.size()) { std::fprintf(stderr, "write %s\n", cached_rom.c_str()); return 1; }
    std::fclose(f);
  }
  const uint64_t rom_size = sb::stamp_of(rom).size;
  const std::string sav = out + "/session.sav";
  int failures = 0;
  for (int i = 0; i < sessions; ++i) {
    if (i > 0 && dirty) dirty_heap(dirty);
    if (!copy_file(save, sav)) { std::fprintf(stderr, "cannot reset the save %s\n", sav.c_str()); return 1; }
    SessionConfig cfg;
    cfg.rom_path = (rom_cache && i > 0) ? cached_rom : rom;
    cfg.save_path = sav;
    cfg.player_name = "Soak";
    cfg.audio_device = false;
    cfg.audio_mute = true;
    cfg.frame_hashes = hashes;
    if (kind == "party") { cfg.kind = SessionKind::Party; cfg.party_players = 2; }
    else if (kind == "single") cfg.kind = SessionKind::Single;
    else { std::fprintf(stderr, "unknown kind %s\n", kind.c_str()); return 2; }
    if (t2d != -99) switch_ext::set_soft2d_threads(t2d);
    std::string err;
    std::unique_ptr<EngineSession> s;
    za::Stats z;
    uint32_t create_us = 0;
    {
      za::Window w;
      s = EngineSession::create(cfg, &err);
      create_us = w.elapsed_us();
      z = w.stats();
    }
    if (!s) { std::printf("{\"i\":%d,\"error\":\"%s\"}\n", i, err.c_str()); ++failures; continue; }
    const auto t_boot0 = std::chrono::steady_clock::now();
    double boot_ms = -1;
    uint64_t steps = 0, ingame_nds = 0;
    for (;;) {
      switch_ext::set_soft2d_skip_pictures(skip2d && s->phase() == SessionPhase::Booting);   // [CORE-35 SWBOOT-1]
      s->step();
      s->after_present();
      ++steps;
      const SessionPhase ph = s->phase();
      if (ph == SessionPhase::Ended || ph == SessionPhase::Crashed) break;
      const std::string js = (steps % 8 == 0 || ph == SessionPhase::InGame) ? s->debug_command("{\"cmd\":\"frontend_stats\"}") : "";
      if (ph == SessionPhase::InGame && boot_ms < 0) {
        boot_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t_boot0).count();
        ingame_nds = sb::json_number(js, "nds_frames");
      }
      if (boot_ms >= 0) {
        const uint64_t nds = sb::json_number(js, "nds_frames");
        if (nds >= ingame_nds + uint64_t(extra) && int(s->frame_hashes().size()) >= hashes) break;
      }
      if (steps > 200000) break;
    }
    const std::string js = s->debug_command("{\"cmd\":\"frontend_stats\"}");
    uint64_t hh = 1469598103934665603ull;
    for (uint64_t v : s->frame_hashes()) hh = fnv(&v, sizeof v, hh);
    const uint64_t ram = s->main_ram() ? fnv(s->main_ram(), s->main_ram_size()) : 0;
    switch_ext::set_soft2d_skip_pictures(false);
    uint64_t st = 0;
    if (state) {   // [CORE-35 SWBOOT-1] the whole console, as a savestate
      char path[512];
      std::snprintf(path, sizeof path, "%s/state_%d.mst", out.c_str(), i);
      const std::string r = s->debug_command(std::string("{\"cmd\":\"state_save\",\"path\":\"") + path + "\"}");
      std::vector<unsigned char> b;
      if (std::FILE* f = std::fopen(path, "rb")) {
        unsigned char buf[65536];
        std::size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
        std::fclose(f);
      }
      if (b.empty()) std::fprintf(stderr, "state_save failed: %s\n", r.c_str());
      else st = fnv(b.data(), b.size());
    }
    std::printf("{\"i\":%d,\"kind\":\"%s\",\"rom\":\"%s\",\"zero\":%s,\"dirty_mib\":%zu,\"create_ms\":%.1f,\"boot_ms\":%.1f,"
                "\"nds_frames\":%llu,\"turbo_frames\":%llu,\"ingame_at\":%llu,\"hashes\":%zu,\"hash_digest\":\"%016llx\","
                "\"ram_digest\":\"%016llx\",\"rom_known\":%s,\"zeroed_blocks\":%llu,\"zeroed_mib\":%.1f,\"zero_ms\":%.2f,"
                "\"recycle\":%s,\"reused_blocks\":%llu,\"skip2d\":%s,\"state_digest\":\"%016llx\"}\n",
                i, kind.c_str(), (rom_cache && i > 0) ? "cache" : "file", g_zero ? "true" : "false", i > 0 ? dirty : 0,
                create_us / 1e3, boot_ms, (unsigned long long)sb::json_number(js, "nds_frames"),
                (unsigned long long)sb::json_number(js, "turbo_frames"), (unsigned long long)ingame_nds,
                s->frame_hashes().size(), (unsigned long long)hh, (unsigned long long)ram, s->rom_known() ? "true" : "false",
                (unsigned long long)z.allocations, double(z.bytes) / double(1 << 20), double(z.zero_ns) / 1e6,
                g_recycle ? "true" : "false", (unsigned long long)g_reused, skip2d ? "true" : "false",
                (unsigned long long)st);
    std::printf("%s\n", sb::timeline_line(z, rom_size, switch_ext::nds_object_size()).c_str());
    if (alloc_list && i == 0) std::printf("{\"nds_object_size\":%zu}\n", switch_ext::nds_object_size());
    {
      // the per-frame screen hashes, for a diff when the digests differ
      char path[512];
      std::snprintf(path, sizeof path, "%s/hashes_%d.txt", out.c_str(), i);
      if (std::FILE* f = std::fopen(path, "w")) {
        uint64_t n = 0;
        for (uint64_t v : s->frame_hashes()) std::fprintf(f, "%llu %016llx\n", (unsigned long long)n++, (unsigned long long)v);
        std::fclose(f);
      }
    }
    s.reset();
  }
  SDL_Quit();
  return failures ? 1 : 0;
}
