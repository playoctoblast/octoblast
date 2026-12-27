// app20/tests/fuzz/fuzz_guest.cpp -- [3.7 X-GUVENLIK] the guest side of the core: what an emulated program can do to the
// emulator through registers and memory contents (docs/v37/X-GUVENLIK.md). A state received from another player brings its
// own guest program with it, so every value a guest program can store has to stay inside the emulator's own arrays.
//
// One console per process (FreeBIOS, generated firmware, a synthetic cartridge image made here; nothing of a ROM or a
// dump is read). Two programs come out of this file:
//   fuzz_guest    libFuzzer: the input is a list of bus operations (register writes, DMA set-ups, geometry commands,
//                 memory fills), CP15 writes, short ARM / THUMB programs and slices of run time, always from the same
//                 start state;
//   guest_cases   -DGUEST_CASES_MAIN=1: fixed regression cases, one per finding (`guest_cases <name>`, no argument =
//                 the list). A case ends the process with a sanitizer report or a failed check on a core without the bound.
// BLT2_GUEST_JIT=1 runs the recompiler (a build with -DBLT2_FUZZ_JIT=ON), else the interpreter.
//
// Most of the core's arrays are members of one big object, where AddressSanitizer sees nothing: the core is built with
// -fsanitize=bounds as well, and check_constants() compares the members no guest may ever change (table pointers, the
// firmware's channel tables) after every input. This file reads private members (-fno-access-control).
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string>
#include <vector>

#include <unistd.h>

#include "ARMJIT.h"
#include "GPU3D_Soft.h"
#include "GPU_Soft.h"
#include "NDS.h"
#include "NDSCart.h"
#include "SPI_Firmware.h"
#include "Savestate.h"
#include "WifiAP.h"
#include "durum_box.h"
#include "state_guard.h"

using namespace melonDS;

namespace {

NDS* g = nullptr;
bool g_jit = false;
std::vector<u8> g_base;
constexpr u32 kIdle9 = 0x02000800, kIdle7 = 0x02380000;   // "b ." (ARM) of the synthetic cartridge

[[noreturn]] void die(const char* m) {
  std::fprintf(stderr, "guest: %s\n", m);
  std::fflush(stderr);
  std::abort();
}

// ── what no guest program may change ──
struct Constants {
  u8* vram[9];
  u32 vmask[9];
  u32 rfidx[2];
  u32 rfdata[14][2];
  void* event_that[Event_MAX];
  const u8* dtcm;
  void take() {
    for (int i = 0; i < 9; ++i) {
      vram[i] = g->GPU.VRAM[i];
      vmask[i] = g->GPU.VRAMMask[i];
    }
    std::memcpy(rfidx, g->Wifi.RFChannelIndex, sizeof rfidx);
    std::memcpy(rfdata, g->Wifi.RFChannelData, sizeof rfdata);
    for (int i = 0; i < Event_MAX; ++i) event_that[i] = g->SchedList[i].That;
    dtcm = g->ARM9.DTCM;
  }
};
Constants g_const;
void check_constants() {
  // read through a volatile view: VRAM[] is const, a compiler may otherwise use the initial value
  Constants now;
  std::memset(&now, 0, sizeof now);
  now.take();
  u8* const volatile* v = g->GPU.VRAM;
  for (int i = 0; i < 9; ++i)
    if (v[i] != g_const.vram[i]) die("a VRAM bank pointer changed");
  if (std::memcmp(now.vmask, g_const.vmask, sizeof now.vmask)) die("a VRAM bank mask changed");
  if (std::memcmp(now.rfidx, g_const.rfidx, sizeof now.rfidx) || std::memcmp(now.rfdata, g_const.rfdata, sizeof now.rfdata))
    die("the Wifi channel tables changed");
  if (std::memcmp(now.event_that, g_const.event_that, sizeof now.event_that)) die("an event handler changed");
  if (now.dtcm != g_const.dtcm) die("the DTCM pointer changed");
}

std::unique_ptr<NDSCart::CartCommon> synth_cart() {
  // 128 KiB: a header, one ARM9 and one ARM7 block ("b ."), the rest a pattern
  std::vector<u8> rom(128 * 1024);
  for (size_t i = 0; i < rom.size(); ++i) rom[i] = u8(i * 7 + (i >> 9));
  std::memset(rom.data(), 0, 0x4000);
  NDSHeader h;
  std::memset(&h, 0, sizeof h);
  std::memcpy(h.GameTitle, "SYNTH", 5);
  std::memcpy(h.GameCode, "YSYN", 4);
  h.ARM9ROMOffset = 0x8000;
  h.ARM9RAMAddress = h.ARM9EntryAddress = kIdle9;
  h.ARM9Size = 0x200;
  h.ARM7ROMOffset = 0x8200;
  h.ARM7RAMAddress = h.ARM7EntryAddress = kIdle7;
  h.ARM7Size = 0x200;
  h.ROMSize = u32(rom.size());
  h.HeaderSize = 0x4000;
  std::memcpy(rom.data(), &h, sizeof h);
  const u32 loop = 0xEAFFFFFEu;
  for (u32 i = 0; i < 0x400; i += 4) std::memcpy(&rom[0x8000 + i], &loop, 4);
  NDSCart::NDSCartArgs a;
  a.SRAM = std::make_unique<u8[]>(8192);
  a.SRAMLength = 8192;
  return NDSCart::ParseROM(rom.data(), u32(rom.size()), nullptr, std::move(a));
}

bool load(std::vector<u8> buf) {
  Savestate st(buf.data(), u32(buf.size()), false);
  return !st.Error && g->DoSavestate(&st) && !st.Error;
}

void make_console() {
  if (const char* j = std::getenv("BLT2_GUEST_JIT")) g_jit = *j == '1';
  NDSArgs args;
  args.Firmware = Firmware(0);
  args.JIT = std::nullopt;
#ifdef JIT_ENABLED
  if (g_jit) args.JIT = JITArgs{};   // the app's settings: 32 instructions, literal and branch optimisations
#else
  if (g_jit) die("this build has no recompiler (BLT2_FUZZ_JIT)");
#endif
  args.Interpolation = AudioInterpolation::None;
  args.BitDepth = AudioBitDepth::Auto;
  args.GDB = std::nullopt;
  args.Renderer = nullptr;
  void* mem = ::operator new(sizeof(NDS), std::align_val_t(alignof(NDS)));
  std::memset(mem, 0, sizeof(NDS));
  g = new (mem) NDS(std::move(args), nullptr);
  g->NumFrames = 0;
  g->NumLagFrames = 0;
  auto cart = synth_cart();
  if (!cart) die("the synthetic cartridge was refused");
  g->SetNDSCart(std::move(cart));
  g->Reset();
  g->SetupDirectBoot("synth.nds");
  g->RTC.SetDateTime(2026, 1, 1, 12, 0, 0);
  g->SetKeyMask(0xFFF);
  g->Start();
  NDS::Current = g;
  // everything on: both 2D engines, geometry and rendering, sound, Wifi
  g->CurCPU = 0;
  g->ARM9Write16(0x04000304, 0x820F);
  g->CurCPU = 1;
  g->ARM7Write16(0x04000304, 3);
  g->CurCPU = 0;
  for (int i = 0; i < 3; ++i) g->RunFrame();
  Savestate out;
  if (out.Error || !g->DoSavestate(&out) || out.Error) die("the start state could not be written");
  out.Finish();
  g_base.assign(static_cast<const u8*>(out.Buffer()), static_cast<const u8*>(out.Buffer()) + out.Length());
  g_const.take();
}

void to_start() {
  NDS::Current = g;
  g->Start();
  if (!load(g_base)) die("the start state does not load");
  // (a load empties the recompiler's cache by itself)
  // both CPUs wait for an interrupt instead of running their loops: a run then costs what the input does, not two idle CPUs
  g->ARM9.Halted = g->ARM7.Halted = 1;
}

void w9(u32 a, u32 v, int size) {
  g->CurCPU = 0;
  if (size == 4) g->ARM9.DataWrite32(a, v);
  else if (size == 2) g->ARM9.DataWrite16(a, u16(v));
  else g->ARM9.DataWrite8(a, u8(v));
}
void w7(u32 a, u32 v, int size) {
  g->CurCPU = 1;
  if (size == 4) g->ARM7.DataWrite32(a, v);
  else if (size == 2) g->ARM7.DataWrite16(a, u16(v));
  else g->ARM7.DataWrite8(a, u8(v));
}
u32 r9(u32 a, int size) {
  g->CurCPU = 0;
  u32 v = 0;
  if (size == 4) g->ARM9.DataRead32(a, &v);
  else if (size == 2) g->ARM9.DataRead16(a, &v);
  else g->ARM9.DataRead8(a, &v);
  return v;
}
u32 r7(u32 a, int size) {
  g->CurCPU = 1;
  u32 v = 0;
  if (size == 4) g->ARM7.DataRead32(a, &v);
  else if (size == 2) g->ARM7.DataRead16(a, &v);
  else g->ARM7.DataRead8(a, &v);
  return v;
}

// a guest program at `a`, started on one CPU (the other one goes on with its loop)
void put_code(u32 a, const std::vector<u32>& words) {
  g->CurCPU = 1;
  for (u32 w : words) {
    g->ARM7Write32(a, w);
    a += 4;
  }
}
void jump(int cpu, u32 a) {
  g->CurCPU = u32(cpu);
  g->ARM9.Halted = g->ARM7.Halted = 0;
  if (cpu) g->ARM7.JumpTo(a);
  else g->ARM9.JumpTo(a);
}
void slice(u32 cycles) {
  g->CurCPU = 0;
  g->RunSlice(g->Blt2SysTimestamp() + cycles);
}
void frames(int n) {
  for (int i = 0; i < n && g->IsRunning(); ++i) {
    // a slice that stopped inside a frame: finish that frame first
    int guard = 0;
    while (g->Blt2FramePartial && g->IsRunning() && ++guard < 4) g->RunSlice(~u64(0));
    g->RunFrame();
  }
}

struct Block {
  u32 base, span;
  u8 cpu;   // 0 ARM9, 1 ARM7
};
const Block kBlocks[] = {
    {0x04000000, 0x70, 0},  {0x04001000, 0x70, 0},  {0x040000B0, 0x40, 0},  {0x04000100, 0x10, 0}, {0x04000180, 0x0C, 0},
    {0x040001A0, 0x1C, 0},  {0x04000204, 0x14, 0},  {0x04000240, 0x0A, 0},  {0x04000280, 0x40, 0}, {0x04000300, 0x08, 0},
    {0x04000320, 0xE0, 0},  {0x04000400, 0x40, 0},  {0x04000440, 0x18C, 0}, {0x04000600, 0xA4, 0}, {0x05000000, 0x800, 0},
    {0x06000000, 0x80000, 0}, {0x06200000, 0x20000, 0}, {0x06400000, 0x40000, 0}, {0x06600000, 0x20000, 0},
    {0x06800000, 0xA4000, 0}, {0x07000000, 0x800, 0}, {0x02000000, 0x400000, 0}, {0x03000000, 0x8000, 0},
    {0x04800000, 0x280, 1}, {0x04801000, 0x280, 1}, {0x04804000, 0x2000, 1}, {0x04806000, 0x280, 1}, {0x04808000, 0x280, 1},
    {0x04000400, 0x100, 1}, {0x04000500, 0x20, 1},  {0x040000B0, 0x30, 1},  {0x04000100, 0x10, 1}, {0x04000180, 0x0C, 1},
    {0x040001A0, 0x1C, 1},  {0x040001C0, 0x04, 1},  {0x04000204, 0x14, 1},  {0x04000300, 0x0C, 1}, {0x04000138, 0x02, 1},
    {0x06000000, 0x40000, 1}, {0x03800000, 0x10000, 1}, {0x02000000, 0x400000, 1}, {0x04000000, 0x08, 1},
    {0x04100000, 0x14, 0},  {0x04100000, 0x14, 1},
};
constexpr size_t kNumBlocks = sizeof kBlocks / sizeof kBlocks[0];

struct In {
  const u8* d;
  size_t n, p = 0;
  bool more() const { return p < n; }
  u8 b() { return p < n ? d[p++] : 0; }
  u16 h() { return u16(b() | (b() << 8)); }
  u32 w() { return u32(h()) | u32(h()) << 16; }
};
u32 interesting(In& in) {
  static const u32 t[] = {0, 1, 0xFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0xFFFF, 0x8000, 0x7FFF, 0x1FFE, 0x1FFF, 0x3FFF, 0x0FFF,
                          0x8FFF, 0xFFF, 0x80008000, 0xFFF0FFF0, 0x20003000, 0x00100010, 0xBF7F007F, 0x84400010, 0xF0000000,
                          0x80000001, 0x01000100, 0x3F3F3F3F, 0x00FF00FF, 0x1F1F1F1F, 0x81818181, 0x83838383, 0x9F9F9F9F};
  const u8 k = in.b();
  return k < 160 ? in.w() : t[k % (sizeof t / sizeof t[0])];
}

// one generated instruction (ARM); `pool` = where its literal goes
u32 gen_arm(In& in, u32 at, u32 lit) {
  const u8 k = in.b(), a = in.b(), c = in.b();
  const u32 rd = (a & 0x88) == 0x88 ? 14 + (a & 1) : a & 7, rn = (a >> 4) & 7;
  const u32 cond = (c & 0xC0) == 0xC0 ? u32(c & 0xF) % 14 << 28 : 0xE0000000u;
  const u32 off = (lit - (at + 8)) & 0xFFF;
  switch (k % 16) {
    case 0: case 1: case 2: return cond | 0x059F0000 | rd << 12 | off;                               // ldr rd, literal
    case 3: return cond | 0x05800000 | rn << 16 | rd << 12 | (c & 0x3F);                           // str
    case 4: return cond | 0x05900000 | rn << 16 | rd << 12 | (c & 0x3F);                           // ldr
    case 5: return cond | 0x01C000B0 | rn << 16 | rd << 12 | (c & 0xF);                            // strh
    case 6: return cond | 0x01D000B0 | rn << 16 | rd << 12 | (c & 0xF);                            // ldrh
    case 7: return cond | 0x08800000 | u32(c & 0x3A) << 18 | rn << 16 | (u32(in.b()) | u32(a) << 8 & 0x5F00);   // stm
    case 8: return cond | 0x08900000 | u32(c & 0x3A) << 18 | rn << 16 | (u32(in.b()) & 0xFE);        // ldm
    case 9: return cond | 0x0A000000 | (u32(s32(int8_t(in.b()))) & 0xFFFFFF);                       // b near
    case 10: return cond | 0x0B000000 | (u32(s32(int8_t(in.b())) * 32) & 0xFFFFFF);                  // bl far
    case 11: return cond | 0x012FFF10 | rn;                                                        // bx
    case 12: return cond | 0x0E000F10 | u32(c & 0xF) << 16 | rd << 12 | (in.b() & 0xEF);             // mcr p15
    case 13: return cond | 0x01000090 | u32(c & 1) << 22 | rn << 16 | rd << 12 | (rn ^ 1);          // swp
    case 14: return in.b() & 1 ? cond | 0x00000090 | u32(c & 7) << 21 | rd << 16 | rn << 12 | (a & 7) << 8 | (rn ^ 1)   // mul ..
                           : cond | 0x00800000 | rn << 16 | rd << 12 | (in.b() & 7);                        // add
    default: return in.w();
  }
}

void one(const u8* data, size_t size) {
  to_start();
  In in{data, size};
  u32 budget = 3 * 560190;   // at most three frames of run time per input
  int ops = 0;
  while (in.more() && ++ops < 400 && g->IsRunning()) {
    const u8 op = in.b();
    switch (op % 12) {
      case 0: case 1: case 2: case 3: case 4: {   // a register or memory write
        const Block& b = kBlocks[in.b() % kNumBlocks];
        const u32 a = b.base + in.w() % b.span;
        const u32 v = interesting(in);
        const int sz = (op / 12) % 4 == 3 ? 1 : (op / 12) % 2 ? 2 : 4;
        if (b.cpu) w7(a, v, sz);
        else w9(a, v, sz);
        break;
      }
      case 5: {   // a read
        const Block& b = kBlocks[in.b() % kNumBlocks];
        const u32 a = b.base + in.w() % b.span;
        const int sz = (op / 12) % 3 == 2 ? 1 : (op / 12) % 3 ? 2 : 4;
        if (b.cpu) r7(a, sz);
        else r9(a, sz);
        break;
      }
      case 6: {   // fill part of a memory block with a pattern
        const Block& b = kBlocks[in.b() % kNumBlocks];
        const u32 at = in.w() % b.span, len = in.h() % 2048;
        u32 v = in.w();
        const u32 step = in.b() & 1 ? 0x01010101u * in.b() : 1664525u;
        for (u32 i = 0; i < len; i += 4) {
          const u32 a = b.base + ((at & ~3u) + i) % b.span;
          if (b.cpu) w7(a, v, (op / 12) & 1 ? 2 : 4);
          else w9(a, v, 4);
          v = v * (step | 1) + 1013904223u;
        }
        break;
      }
      case 7: {   // geometry commands through their own ports
        const int n = in.b() % 40;
        for (int i = 0; i < n; ++i) {
          const u8 c = in.b();
          static const u8 cmds[] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x20, 0x21, 0x22,
                                    0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x30, 0x31, 0x32, 0x33, 0x34, 0x40, 0x41,
                                    0x50, 0x60, 0x70, 0x71, 0x72, 0x23, 0x23, 0x24, 0x25, 0x40, 0x23, 0x50};
          const u8 cmd = cmds[c % sizeof cmds];
          const int np = (cmd == 0x16 || cmd == 0x18) ? 16 : (cmd == 0x17 || cmd == 0x19) ? 12 : cmd == 0x1A ? 9
                         : (cmd == 0x1B || cmd == 0x1C || cmd == 0x70) ? 3 : (cmd == 0x23 || cmd == 0x71) ? 2 : cmd == 0x34 ? 32 : 1;
          for (int k = 0; k < np && !(g->CPUStop & CPUStop_GXStall); ++k) w9(0x04000400 + cmd * 4u, interesting(in), 4);
          if (g->CPUStop & CPUStop_GXStall) slice(20000);
        }
        break;
      }
      case 8: {   // a DMA channel
        const int ch = in.b() % 4, cpu = in.b() & 1;
        const u32 base = 0x040000B0 + u32(ch) * 12;
        const Block& s = kBlocks[in.b() % kNumBlocks];
        const Block& d = kBlocks[in.b() % kNumBlocks];
        const u32 sa = s.base + in.w() % s.span, da = d.base + in.w() % d.span;
        const u32 cnt = (in.w() & 0x7FE003FF) | 0x80000000;
        if (cpu) { w7(base, sa, 4); w7(base + 4, da, 4); w7(base + 8, cnt, 4); }
        else { w9(base, sa, 4); w9(base + 4, da, 4); w9(base + 8, cnt, 4); }
        break;
      }
      case 9: {   // run
        const u32 c = u32(in.h()) * 8 + 64;
        if (c > budget) return;
        budget -= c;
        slice(c);
        break;
      }
      case 10: {   // a program (ARM, or raw words as THUMB)
        const int cpu = in.b() & 1, n = in.b() % 60 + 1;
        const u8 how = in.b();
        const bool thumb = how & 1;
        const u32 places[] = {0x02100000, 0x021001F0, 0x02FFFF80, 0x03007F80, 0x0380FF80, 0x01FFFF80, 0x06017F80, 0x02101000};
        const u32 at = places[in.b() % 8];
        std::vector<u32> code;
        for (int i = 0; i < n; ++i) {
          if (thumb) code.push_back(in.w());
          else code.push_back(gen_arm(in, at + u32(i) * 4, at + u32(n) * 4 + u32(in.b() % 16) * 4));
        }
        for (int i = 0; i < 16; ++i) {
          if (in.b() & 1) {
            const Block& b = kBlocks[in.b() % kNumBlocks];
            code.push_back(b.base + in.h() % b.span + (in.b() & 1 ? b.span - 8 : 0));
          } else {
            code.push_back(interesting(in));
          }
        }
        u32 a = at;
        for (u32 w : code) {
          if (cpu) w7(a, w, 4);
          else w9(a, w, 4);
          a += 4;
        }
        jump(cpu, at | (thumb ? 1 : 0));
        slice(4000);
        if (how & 2) {   // the same place again after its first word was changed and written back, maybe by the other processor or in the other state
          if (cpu) { w7(at, ~code[0], 4); w7(at, code[0], 4); }
          else { w9(at, ~code[0], 4); w9(at, code[0], 4); }
          jump(cpu ^ ((how >> 2) & 1), at | ((how ^ (how >> 3)) & 1));
          slice(4000);
        }
        if (how & 16) {   // memory moved under it: the shared RAM, the ITCM or the DTCM
          if ((how >> 5) < 4) { g->CurCPU = 0; g->MapSharedWRAM((how >> 5) & 3); }
          else { g->CurCPU = 0; g->ARM9.CP15Write((how >> 5) & 1 ? 0x910 : 0x100, (how >> 5) & 1 ? (at & 0xFFFFC000) | 0x0A : g->ARM9.CP15Control ^ (how >> 5) << 16); }
          slice(4000);
          jump(cpu, at | (thumb ? 1 : 0));
          slice(4000);
        }
        break;
      }
      default:   // CP15
        g->CurCPU = 0;
        {
          static const u16 ids[] = {0x100, 0x200, 0x201, 0x300, 0x500, 0x501, 0x502, 0x503, 0x600, 0x610, 0x620, 0x670, 0x910, 0x911, 0x750, 0x704};
          g->ARM9.CP15Write(ids[in.b() % 16], interesting(in));
        }
        break;
    }
  }
  frames(1);
  check_constants();
}

}  // namespace

#if defined(GUEST_CASES_MAIN)
#include "guest_cases.h"
#else
extern "C" int LLVMFuzzerInitialize(int*, char***) {
  make_console();
  std::fprintf(stderr, "fuzz_guest: start state ok (%zu bytes), %s\n", g_base.size(), g_jit ? "recompiler" : "interpreter");
  return 0;
}
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  one(data, size);
  return 0;
}
#endif
