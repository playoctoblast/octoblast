// app20/tests/fuzz/fuzz_state.cpp -- [SEC-4] harness a: a replay seed's melonDS state (SEC-1 report section 6).
//
// The same steps as playback's load_seed (session/replay.cpp) on one console built once per process like
// emu_session.cpp's make_console: the validator (state_guard::check, as wp2_state_load_mem calls it), DoSavestate,
// the scheduler check (replay.cpp scheduler_ok, copied), then BLT2_FUZZ_FRAMES frames (default 60). After each accepted
// input the console goes back to the base state (a real seed) so inputs do not depend on each other.
//
// Environment (all local files; none of them enters git):
//   BLT2_FUZZ_ROM    the game ROM            BLT2_FUZZ_BIOS  a folder with bios7.bin, bios9.bin, firmware.bin
//   BLT2_FUZZ_SAVE   the cart save (optional; the seeds' save length must equal it)
//   BLT2_FUZZ_BASE   one raw state (a real seed's "melonds_state" blob) to reset to
//   BLT2_FUZZ_FRAMES frames per accepted input
//   BLT2_FUZZ_MODE   "whole" (default): the input is a whole state (corpus = real seeds, -max_len 20000000);
//                    "patch": the input is a list of small patches to the base state, spread over its sections so the
//                    small emulator sections (FIFOs, DMA, scheduler, 3D, SPU ...) get mutated as often as the RAM:
//                    records [u8 section][u8 flags][u32 position][u8 n] + (n % 8 + 1) bytes; section 0xFF = the raw
//                    container (section headers included); flags & 1 = position counted from the section's end
// Corpus: raw state blobs extracted from local recordings (fuzz_seed_extract): ROM-derived, outside git.
// [SEC-4 r3] Synthetic mode (no BLT2_FUZZ_ROM): FreeBIOS (in melonDS), a generated firmware, no cartridge; the base
// state is the console's own after BLT2_FUZZ_SYNTH_FRAMES frames (default 120). Nothing of a ROM or a dump is read,
// so this mode can run anywhere (patch mode recommended).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include "NDS.h"
#include "NDSCart.h"
#include "Savestate.h"
#include "SPI_Firmware.h"
#include "state_guard.h"

using namespace melonDS;

namespace {

std::vector<u8> read_all(const char* path) {
  std::vector<u8> v;
  if (!path) return v;
  std::ifstream f(path, std::ios::binary);
  if (!f) return v;
  v.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return v;
}

struct SchedPeek : NDS {
  static uint32_t mask(const NDS& n) { return n.*(&SchedPeek::SchedListMask); }
};
bool scheduler_ok(const NDS& n) {
  const uint32_t mask = SchedPeek::mask(n);
  if (Event_MAX < 32 && (mask >> Event_MAX) != 0) return false;
  for (int i = 0; i < Event_MAX; ++i) {
    if (!(mask & (1u << i))) continue;
    const SchedEvent& e = n.SchedList[i];
    if (e.FuncID >= MaxEventFunctions || e.Funcs[e.FuncID] == nullptr) return false;
  }
  return true;
}

NDS* g_nds = nullptr;
std::vector<u8> g_base;
blt2::state_guard::Env g_env;
int g_frames = 60;
bool g_patch = false;
unsigned long g_runs = 0, g_accepted = 0, g_loaded = 0;
std::vector<std::pair<uint32_t, uint32_t>> g_secs;   // (data offset, data length) of each section of the base

void index_sections() {
  uint32_t off = 0x10;
  while (off + 16 <= g_base.size()) {
    uint32_t len = 0;
    std::memcpy(&len, g_base.data() + off + 4, 4);
    if (len < 16 || len > g_base.size() - off) break;
    if (len > 16) g_secs.emplace_back(off + 16, len - 16);
    off += len;
  }
}

std::vector<u8> patched(const uint8_t* data, size_t size) {
  std::vector<u8> st = g_base;
  size_t i = 0;
  while (i + 7 <= size) {
    const uint8_t sec = data[i], flags = data[i + 1];
    uint32_t pos = 0;
    std::memcpy(&pos, data + i + 2, 4);
    const size_t n = size_t(data[i + 6] % 8) + 1;
    i += 7;
    if (i + n > size) break;
    uint32_t base = 0, len = uint32_t(st.size());
    if (sec != 0xFF && !g_secs.empty()) {
      base = g_secs[sec % g_secs.size()].first;
      len = g_secs[sec % g_secs.size()].second;
    }
    uint32_t at = (flags & 1) ? len - 1 - pos % (len < 4096 ? len : 4096) : pos % len;
    for (size_t k = 0; k < n && at + k < len; ++k) st[base + at + k] = data[i + k];
    i += n;
  }
  return st;
}

bool load(const u8* data, size_t size) {
  std::vector<u8> buf(data, data + size);   // melonDS reads in place (non-const)
  Savestate st(buf.data(), u32(buf.size()), false);
  return !st.Error && g_nds->DoSavestate(&st) && !st.Error;
}

[[noreturn]] void die(const char* m) {
  std::fprintf(stderr, "fuzz_state: %s\n", m);
  std::exit(2);
}

}  // namespace

// [SEC-4 r3] the synthetic base: FreeBIOS, generated firmware, no cartridge (nothing ROM-derived)
void synth_init() {
  NDSArgs args;   // ARM9BIOS / ARM7BIOS default to FreeBIOS
  args.Firmware = Firmware(0);
  args.JIT = std::nullopt;
  args.Interpolation = AudioInterpolation::None;
  args.BitDepth = AudioBitDepth::Auto;
  args.GDB = std::nullopt;
  args.Renderer = nullptr;
  void* mem = ::operator new(sizeof(NDS), std::align_val_t(alignof(NDS)));
  std::memset(mem, 0, sizeof(NDS));
  g_nds = new (mem) NDS(std::move(args), nullptr);
  g_nds->NumFrames = 0;
  g_nds->NumLagFrames = 0;
  g_nds->Reset();
  g_nds->RTC.SetDateTime(2026, 1, 1, 12, 0, 0);
  g_nds->SetKeyMask(0xFFF);
  g_nds->Start();
  g_nds->RegisterEventFuncs(Event_WMHLE, nullptr, {[](void*, u32) {}});
  int n = 120;
  if (const char* f = std::getenv("BLT2_FUZZ_SYNTH_FRAMES")) n = std::atoi(f);
  for (int i = 0; i < n; ++i) g_nds->RunFrame();
  Savestate out;
  if (out.Error || !g_nds->DoSavestate(&out) || out.Error) die("the synthetic base state could not be written");
  out.Finish();
  g_base.assign(static_cast<const u8*>(out.Buffer()), static_cast<const u8*>(out.Buffer()) + out.Length());
}

extern "C" int LLVMFuzzerInitialize(int*, char***) {
  if (const char* f = std::getenv("BLT2_FUZZ_FRAMES")) g_frames = std::atoi(f);
  if (const char* m = std::getenv("BLT2_FUZZ_MODE")) g_patch = std::strcmp(m, "patch") == 0;
  if (!std::getenv("BLT2_FUZZ_ROM")) {
    synth_init();
    index_sections();
    g_env = blt2::state_guard::env_from(*g_nds);
    std::string why;
    if (!blt2::state_guard::check(g_base.data(), g_base.size(), g_env, &why)) {
      std::fprintf(stderr, "fuzz_state: the synthetic base state is refused: %s\n", why.c_str());
      std::exit(3);
    }
    if (!load(g_base.data(), g_base.size()) || !scheduler_ok(*g_nds)) die("the synthetic base state does not load");
    std::atexit([] { std::fprintf(stderr, "fuzz_state: %lu inputs, %lu accepted by the validator, %lu loaded and run\n", g_runs, g_accepted, g_loaded); });
    std::fprintf(stderr, "fuzz_state: synthetic base state ok (%zu bytes, %zu sections), %d frames per accepted input, mode %s\n",
                 g_base.size(), g_secs.size(), g_frames, g_patch ? "patch" : "whole");
    return 0;
  }
  const std::vector<u8> rom = read_all(std::getenv("BLT2_FUZZ_ROM"));
  if (rom.empty()) die("BLT2_FUZZ_ROM not readable");
  const char* bdir = std::getenv("BLT2_FUZZ_BIOS");
  if (!bdir) die("BLT2_FUZZ_BIOS not set");
  const std::string d = bdir;
  const auto b9 = read_all((d + "/bios9.bin").c_str());
  const auto b7 = read_all((d + "/bios7.bin").c_str());
  const auto fw = read_all((d + "/firmware.bin").c_str());
  if (b9.size() != ARM9BIOSSize || b7.size() != ARM7BIOSSize || fw.empty()) die("BIOS folder incomplete");
  g_base = read_all(std::getenv("BLT2_FUZZ_BASE"));
  if (g_base.empty()) die("BLT2_FUZZ_BASE not readable");
  if (const char* f = std::getenv("BLT2_FUZZ_FRAMES")) g_frames = std::atoi(f);
  if (const char* m = std::getenv("BLT2_FUZZ_MODE")) g_patch = std::strcmp(m, "patch") == 0;
  index_sections();

  NDSArgs args;
  args.ARM9BIOS = std::make_unique<ARM9BIOSImage>();
  std::memcpy(args.ARM9BIOS->data(), b9.data(), ARM9BIOSSize);
  args.ARM7BIOS = std::make_unique<ARM7BIOSImage>();
  std::memcpy(args.ARM7BIOS->data(), b7.data(), ARM7BIOSSize);
  args.Firmware = Firmware(fw.data(), u32(fw.size()));
  args.JIT = std::nullopt;
  args.Interpolation = AudioInterpolation::None;
  args.BitDepth = AudioBitDepth::Auto;
  args.GDB = std::nullopt;
  args.Renderer = nullptr;
  // emu_session.cpp new_console_zeroed: zeroed memory, frame counters 0
  void* mem = ::operator new(sizeof(NDS), std::align_val_t(alignof(NDS)));
  std::memset(mem, 0, sizeof(NDS));
  g_nds = new (mem) NDS(std::move(args), nullptr);
  g_nds->NumFrames = 0;
  g_nds->NumLagFrames = 0;

  const std::vector<u8> sav = read_all(std::getenv("BLT2_FUZZ_SAVE"));
  NDSCart::NDSCartArgs cartargs;
  if (!sav.empty()) {
    cartargs.SRAM = std::make_unique<u8[]>(sav.size());
    std::memcpy(cartargs.SRAM.get(), sav.data(), sav.size());
  }
  cartargs.SRAMLength = u32(sav.size());
  auto cart = NDSCart::ParseROM(rom.data(), u32(rom.size()), nullptr, std::move(cartargs));
  if (!cart) die("ParseROM failed");
  g_nds->SetNDSCart(std::move(cart));
  g_nds->Reset();
  g_nds->SetupDirectBoot("blt2.nds");
  g_nds->RTC.SetDateTime(2026, 1, 1, 12, 0, 0);
  g_nds->SetKeyMask(0xFFF);
  g_nds->Start();
  // layer A's deadline event (session/adapter.cpp e6_attach registers its handler): a no-op stand-in here, so the env
  // and the scheduler see the same registered functions as the app (layer A itself is not in this harness)
  g_nds->RegisterEventFuncs(Event_WMHLE, nullptr, {[](void*, u32) {}});
  g_env = blt2::state_guard::env_from(*g_nds);

  std::string why;
  if (!blt2::state_guard::check(g_base.data(), g_base.size(), g_env, &why)) {
    std::fprintf(stderr, "fuzz_state: the base state is refused: %s\n", why.c_str());
    std::exit(3);
  }
  if (!load(g_base.data(), g_base.size()) || !scheduler_ok(*g_nds)) die("the base state does not load");
  for (int i = 0; i < 2; ++i) g_nds->RunFrame();
  std::atexit([] { std::fprintf(stderr, "fuzz_state: %lu inputs, %lu accepted by the validator, %lu loaded and run\n", g_runs, g_accepted, g_loaded); });
  std::fprintf(stderr, "fuzz_state: base state ok (%zu bytes, %zu sections), %d frames per accepted input, mode %s\n", g_base.size(),
               g_secs.size(), g_frames, g_patch ? "patch" : "whole");
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  std::vector<u8> st;
  if (g_patch) {
    st = patched(data, size);
    data = st.data();
    size = st.size();
  }
  std::string why;
  ++g_runs;
  if (!blt2::state_guard::check(data, size, g_env, &why)) return 0;   // refused: nothing of it is loaded
  ++g_accepted;
  if (load(data, size) && scheduler_ok(*g_nds)) {
    ++g_loaded;
    for (int i = 0; i < g_frames; ++i) g_nds->RunFrame();
  }
  if (!load(g_base.data(), g_base.size())) std::abort();   // the base state is valid: this must load
  return 0;
}
