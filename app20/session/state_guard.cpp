// app20/session/state_guard.cpp -- [SEC-4] the savestate validator; see state_guard.h and docs/v35/SEC-4.md.
//
// Layout source: the pinned core's DoSavestate functions (melonDS-2.0/src: NDS.cpp, FIFO.h, DMA.cpp, ARM.cpp, CP15.cpp,
// NDSCart.cpp, NDSCart/CartCommon.cpp, NDSCart/CartRetail.cpp, GBACart.cpp, GPU.cpp, GPU2D.cpp, GPU3D.cpp, SPU.cpp,
// Mic.cpp, SPI.cpp, RTC.cpp, Wifi.cpp). Every section is walked to its exact length: a walker that disagrees with the
// core by one byte refuses every state (fail closed), and the app_tests/replay gates load real seeds through it.
// Container: "MELN", u16 major, u16 minor, u32 length, u32 reserved; then sections [magic][u32 length incl. the 16-byte
// header][8 reserved][data]. Var8/16/32/64 are little-endian copies; VarBool is 1 byte, Bool32 4 bytes.
#include "state_guard.h"

#include <cstring>
#include <map>
#include <vector>

#include "NDS.h"
#include "NDSCart.h"
#include "GBACart.h"
#include "RTC.h"
#include "Savestate.h"
#include "durum_box.h"   // sha256

namespace blt2::state_guard {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;

struct Sec {
  const uint8_t* p = nullptr;
  uint32_t len = 0;
};

// Bounds-checked cursor over one section's data.
class Cur {
 public:
  Cur(const Sec& s, const char* name) : p_(s.p), n_(s.len), name_(name) {}
  bool ok() const { return ok_; }
  bool done() const { return ok_ && at_ == n_; }
  uint32_t at() const { return at_; }
  const char* name() const { return name_; }
  void skip(uint32_t k) {
    if (!ok_ || k > n_ - at_) {
      ok_ = false;
      return;
    }
    at_ += k;
  }
  const uint8_t* bytes(uint32_t k) {
    const uint8_t* b = p_ + at_;
    skip(k);
    return ok_ ? b : nullptr;
  }
  uint64_t le(uint32_t k) {
    const uint8_t* b = bytes(k);
    uint64_t v = 0;
    if (b)
      for (uint32_t i = 0; i < k; ++i) v |= uint64_t(b[i]) << (8 * i);
    return v;
  }
  uint8_t u8() { return uint8_t(le(1)); }
  uint16_t u16() { return uint16_t(le(2)); }
  uint32_t u32() { return uint32_t(le(4)); }
  int32_t s32() { return int32_t(u32()); }
  uint64_t u64() { return le(8); }
  bool b8() { return u8() != 0; }
  bool b32() { return u32() != 0; }

 private:
  const uint8_t* p_;
  uint32_t n_;
  uint32_t at_ = 0;
  bool ok_ = true;
  const char* name_;
};

struct Ctx {
  const Env& env;
  std::string* why;
  bool fail(const std::string& w) {
    if (why && why->empty()) *why = w;
    return false;
  }
};

#define G_REQ(cond, msg)                                                   \
  do {                                                                     \
    if (!(cond)) return x.fail(std::string(c.name()) + ": " + (msg));      \
  } while (0)
#define G_END()                                                            \
  do {                                                                     \
    if (!c.done())                                                         \
      return x.fail(std::string(c.name()) + ": the section length does not match this build (" + \
                    std::to_string(c.at()) + " bytes walked)");             \
  } while (0)

// FIFO<T, N>::DoSavestate: NumOccupied, ReadPos, WritePos, then the entries. Write() stores at WritePos when not full;
// Read() reads at ReadPos (or ReadPos-1 when empty); Peek(offset) wraps once. All three stay below N and agree.
bool fifo(Ctx& x, Cur& c, uint32_t n, uint32_t entry, const char* what) {
  const uint32_t occ = c.u32(), rd = c.u32(), wr = c.u32();
  c.skip(n * entry);
  G_REQ(c.ok(), std::string(what) + " is cut short");
  G_REQ(occ <= n && rd < n && wr < n && (rd + occ) % n == wr, std::string(what) + " indices are not valid");
  return true;
}

// NDS::DoSavestate, section "NDSG" (the console part up to RunningGame).
bool sec_ndsg(Ctx& x, const Sec& s) {
  Cur c(s, "NDSG");
  c.skip(4);   // config word (the core compares it first and loads nothing on a mismatch)
  c.skip(x.env.main_ram);
  c.skip(x.env.shared_wram);
  c.skip(x.env.arm7_wram);
  c.skip(4 + 2);              // ExMemCnt[2], WifiWaitCnt
  c.skip(8 + 8 + 8 + 4 + 4);  // IME, IE, IF, IE2, IF2
  c.skip(1 + 1 + 2 + 2 + 2);  // PostFlag9/7, PowerControl9/7, ARM7BIOSProt
  c.skip(2 + 2 + 2 + 2);      // IPCSync9/7, IPCFIFOCnt9/7
  if (!fifo(x, c, 16, 4, "IPCFIFO9") || !fifo(x, c, 16, 4, "IPCFIFO7")) return false;
  c.skip(2 + 2);  // DivCnt, SqrtCnt
  const uint32_t cpustop = c.u32();   // CPUStop
  for (int i = 0; i < 8; ++i) {
    c.skip(2 + 2 + 4);   // Reload, Cnt, Counter
    const uint32_t shift = c.u32();   // CycleShift = 10 - TimerPrescaler[cnt & 3] (NDS.cpp)
    G_REQ(shift == 10 || shift == 4 || shift == 2 || shift == 0, "a timer prescaler is not valid");
  }
  c.skip(2 + 16);   // TimerCheckMask, TimerTimestamp
  c.skip(16);       // DMA9Fill
  const int ne = x.env.num_events;
  std::vector<uint64_t> ts(ne);
  std::vector<uint32_t> fid(ne), par(ne);
  for (int i = 0; i < ne; ++i) {
    ts[i] = c.u64();
    fid[i] = c.u32();
    par[i] = c.u32();
  }
  const uint32_t mask = c.u32();
  const uint64_t arm9ts = c.u64(), arm9tg = c.u64(), arm7ts = c.u64(), arm7tg = c.u64(), sys = c.u64();
  c.skip(8 + 8);           // LastSysClockCycles, FrameStartTimestamp
  c.skip(4 + 4 + 4);       // NumFrames, NumLagFrames, LagFrameFlag
  c.skip(4 + 2 + 1 + 4);   // KeyCnt, RCnt, WRAMCnt, RunningGame
  G_END();
  // the scheduler (NDS::RunSystem calls SchedList[i].Funcs[FuncID] for every set bit, unchecked)
  G_REQ(ne >= 32 || (mask >> ne) == 0, "the scheduler is not valid (an unknown event)");
  // Events and CPU clocks far from the system clock stall RunFrame for that long (a freeze). 2^28 cycles is several
  // seconds; real states are within a frame. [SEC-4 r1] The LCD event is NOT required: a state is taken between frames,
  // after the line-263 event ended the frame (its bit is clear in every real seed); the next RunFrame's StartFrame
  // schedules it again.
  constexpr uint64_t kWin = uint64_t(1) << 28;
  // not "near": MinGW windows.h defines it as an empty macro
  auto near_sys = [&](uint64_t t) { return (t > sys ? t - sys : sys - t) <= kWin; };
  // without the LCD event only StartFrame ends a frame; a set Wakeup bit makes RunFrame skip it (NDS::RunFrame): a freeze
  G_REQ((x.env.event_lcd >= 0 && x.env.event_lcd < 32 && (mask & (1u << x.env.event_lcd))) || !(cpustop & melonDS::CPUStop_Wakeup),
        "the scheduler has no display event while the console wakes up");
  const uint32_t sh = x.env.arm9_shift < 4 ? x.env.arm9_shift : 0;   // ARM9 clocks count ARM9 cycles (NDS::RunFrame)
  G_REQ(near_sys(arm9ts >> sh) && near_sys(arm9tg >> sh) && near_sys(arm7ts) && near_sys(arm7tg), "the CPU clocks are not near the system clock");
  for (int i = 0; i < ne && i < 32; ++i) {
    if (!(mask & (1u << i))) continue;
    const std::string ev = "event " + std::to_string(i);
    G_REQ(fid[i] < 3 && x.env.func_ok[i][fid[i]], "the scheduler is not valid (" + ev + " has no function)");
    G_REQ(near_sys(ts[i]), ev + " is not near the system clock");
    if (i == x.env.event_lcd) G_REQ(par[i] <= 1024, ev + " has a line out of range");                       // GPU line
    if (i == x.env.event_display_fifo) G_REQ(par[i] <= 256 && par[i] % 8 == 0, ev + " has a pixel out of range");  // GPU::DisplayFIFO
    if (i == x.env.event_spu) G_REQ(par[i] <= 1024, ev + " has a cycle count out of range");                // SPU::Mix
  }
  return true;
}

// DMA::DoSavestate ("DMA0".."DMA7").
bool sec_dma(Ctx& x, const Sec& s, const char* name) {
  Cur c(s, name);
  c.skip(4 * 3);   // SrcAddr, DstAddr, Cnt
  c.skip(4);       // StartMode
  c.skip(4 * 2);   // CurSrcAddr, CurDstAddr
  const uint32_t rem = c.u32(), iter = c.u32();
  c.skip(4 * 2);   // SrcAddrInc, DstAddrInc (address steps; the bus masks every access)
  const uint32_t running = c.u32();
  c.skip(4 + 4);   // InProgress, IsGXFIFODMA
  const uint32_t burst = c.u32();
  c.skip(4 + 4);   // Executing, Stall
  const uint8_t* table = c.bytes(256);
  G_END();
  G_REQ(running <= 2, "the run state is not valid");
  G_REQ(rem <= 0x200000 && iter <= 0x200000, "the transfer count is out of range");
  // DMA.cpp: table[count++] until table[count] == 0 resets it, so a zero must follow the restored count
  bool zero = false;
  for (uint32_t j = burst; j < 256 && !zero; ++j) zero = table[j] == 0;
  G_REQ(burst < 256 && zero, "the main RAM burst position is out of range");
  return true;
}

// ARM::DoSavestate ("ARM9", "ARM7").
bool sec_arm(Ctx& x, const Sec& s, const char* name) {
  Cur c(s, name);
  c.skip(4 + 4);   // Cycles, Halted
  c.skip(15 * 4);  // R0..R14
  const uint32_t pc = c.u32(), cpsr = c.u32();
  c.skip(8 * 4 + 3 * 4 * 4);   // R_FIQ, R_SVC, R_ABT, R_IRQ, R_UND
  c.skip(4 + 8 + 4);           // CurInstr, NextInstr[2], ExceptionBase
  G_END();
  const uint32_t m = (cpsr | 0x10) & 0x1F;   // the load forces bit 4
  G_REQ(m == 0x10 || m == 0x11 || m == 0x12 || m == 0x13 || m == 0x17 || m == 0x1B || m == 0x1F, "the CPU mode is not valid");
  // [3.7 X-GUVENLIK] every jump aligns the program counter; the interpreter fetches a word at it
  G_REQ((pc & ((cpsr & 0x20) ? 1u : 3u)) == 0, "the program counter is not aligned");
  return true;
}

// ARMv5::CP15DoSavestate ("CP15"): guest registers (the update functions mask them) and the TCM contents.
bool sec_cp15(Ctx& x, const Sec& s) {
  Cur c(s, "CP15");
  c.skip(4 * 3);
  c.skip(melonDS::ITCMPhysicalSize + melonDS::DTCMPhysicalSize);
  c.skip(4 * 5 + 8 * 4);
  G_END();
  return true;
}

// NDSCartSlot::DoSavestate ("NDSC") with its two Interfaces; returns the cart type/checksum words.
bool sec_ndsc(Ctx& x, const Sec& s) {
  Cur c(s, "NDSC");
  const uint8_t logical = c.u8();
  c.skip(8 + 8);   // Key2_X, Key2_Y
  const uint8_t cpusel = c.u8();
  c.skip(1 + 1);   // PowerState, CartActive
  for (int i = 0; i < 2; ++i) {
    c.skip(2 + 1 + 4 + 8 + 8 + 8);   // SPICnt, SPIData, ROMCnt, ROMCommand, Key2_Seed0/1
    c.skip(4 + 4);                   // ROMTransferPos, ROMTransferLen (counters)
    c.skip(8);                       // ROMData[2]
    const uint32_t pcpu = c.u32(), pcart = c.u32(), cnt = c.u32();
    c.skip(1 + 1);                   // ROMDataLate, SPISelected
    G_REQ(c.ok(), "cut short");
    G_REQ(pcpu <= 1 && pcart <= 1 && cnt <= 2, "the ROM data position is out of range");   // ROMData[2], toggled ^= 1
  }
  const uint32_t type = c.u32(), chk = c.u32();
  G_END();
  G_REQ(logical == 0, "the slot number is not a DS slot");   // SetLogicalNum(!= 0) is DSi only
  G_REQ(cpusel <= 1, "the CPU select is out of range");
  if (x.env.cart) {
    G_REQ(type == x.env.cart_type && chk == x.env.cart_checksum, "the state is of another cartridge");
  } else {
    G_REQ(type == 0 && chk == 0, "the state has a cartridge, this console has none");
  }
  return true;
}

// CartCommon::DoSavestate + CartRetail::DoSavestate ("NDCS").
bool sec_ndcs(Ctx& x, const Sec& s) {
  Cur c(s, "NDCS");
  c.skip(1);   // ResetState
  const uint32_t cmdenc = c.u32(), dataenc = c.u32();
  const bool dsi = c.b8();
  c.skip(8 + 4 + 1);   // ROMCmd, ROMAddr (masked by ROMMask on use), SPISelected
  const uint32_t sram = c.u32();
  G_REQ(c.ok(), "cut short");
  // CartRetail reallocates SRAM to the file's length when it differs: only this cart's own length is accepted
  G_REQ(sram == x.env.sram_length, "the save memory size does not match this cartridge");
  c.skip(sram);
  c.skip(4 + 1 + 4 + 1 + 4 + 4);   // SRAMPos, SRAMCmd, SRAMAddr (masked by SRAMLength-1), SRAMStatus, SRAMSaveAddr/Len
  G_END();
  G_REQ(cmdenc <= 2 && dataenc <= 2, "the cartridge encryption mode is not valid");
  G_REQ(!dsi, "the cartridge is in DSi mode");
  return true;
}

// GBACartSlot::DoSavestate ("GBAC") without a GBA cartridge: the type and checksum words only.
bool sec_gbac(Ctx& x, const Sec& s) {
  Cur c(s, "GBAC");
  const uint32_t type = c.u32(), chk = c.u32();
  G_END();
  G_REQ(!x.env.gba_cart && type == 0 && chk == 0, "the state has a GBA cartridge");
  return true;
}

// GPU::DoSavestate ("GPUG").
bool sec_gpug(Ctx& x, const Sec& s) {
  Cur c(s, "GPUG");
  c.skip(1 + 1);   // ScreensEnabled, ScreenSwap
  const uint16_t vcount = c.u16();
  c.skip(1);       // VCountOverride
  const uint16_t nextv = c.u16();
  c.skip(2 + 2 * 4);   // TotalScanlines, DispStat[2], VMatch[2]
  c.skip(16 * 2);      // DispFIFO
  const uint8_t rd = c.u8(), wr = c.u8();
  c.skip(256 * 2);     // DispFIFOBuffer
  c.skip(2 + 2 + 4 + 1);   // MasterBrightnessA/B, CaptureCnt, CaptureEnable
  c.skip(2048 + 2048);     // Palette, OAM
  c.skip(4 * 128 * 1024 + 64 * 1024 + 16 * 1024 + 16 * 1024 + 32 * 1024 + 16 * 1024);   // VRAM A..I
  // [3.7 X-GUVENLIK] VRAMCNT: MapVRAM_* takes the old mapping's place from the stored byte (bits no write can set would
  // index past VRAMMap_ABG)
  static const uint8_t kCntBits[9] = {0x9B, 0x9B, 0x9F, 0x9F, 0x87, 0x9F, 0x9F, 0x83, 0x83};
  bool cnt_ok = true;
  for (uint8_t bits : kCntBits) cnt_ok = (c.u8() & ~bits & 0xFF) == 0 && cnt_ok;
  c.skip(1);               // VRAMSTAT
  // VRAMMap_*: bank masks. GetUniqueBankPtr indexes VRAM[ctz(mask)] (9 banks), so no bit above bank I may be set.
  const uint32_t nmaps = 1 + 0x20 + 0x10 + 8 + 8 + 4 + 1 + 4 + 1 + 4 + 8 + 2;
  uint32_t bad = 0;
  for (uint32_t i = 0; i < nmaps; ++i) bad |= c.u32() & ~0x1FFu;
  G_END();
  G_REQ(vcount <= 0x1FF && nextv <= 0x1FF, "the scanline counter is out of range");
  G_REQ(rd < 16 && wr < 16 && wr % 2 == 0, "the display FIFO position is out of range");   // DispFIFO[wr], [wr+1]
  G_REQ(bad == 0, "a VRAM bank map is not valid");
  G_REQ(cnt_ok, "a VRAM bank control byte is not valid");
  return true;
}

// GPU2D::DoSavestate ("GP2A", "GP2B").
bool sec_gp2(Ctx& x, const Sec& s, const char* name) {
  Cur c(s, name);
  c.skip(4 + 3 * 4 + 1 + 1 + 1);   // DispCnt, DispCntLatch[3], LayerEnable, OBJEnable, ForcedBlank
  c.skip(8 * 9);                   // BGCnt, BGXPos, BGYPos, BGXRef, BGYRef, ..Internal, ..Reload
  c.skip(4 * 4);                   // BGRotA..D
  c.skip(4 + 4 + 4);               // Win0Coords, Win1Coords, WinCnt
  const uint8_t bgm0 = c.u8(), bgm1 = c.u8(), objm0 = c.u8(), objm1 = c.u8();
  c.skip(1 + 1 + 1 + 1 + 1);       // BGMosaicY, BGMosaicYMax, OBJMosaicY, the two latches
  c.skip(4 + 4);                   // BGMosaicLine, OBJMosaicLine
  c.skip(2 + 2);                   // BlendCnt, BlendAlpha
  const uint8_t eva = c.u8(), evb = c.u8(), evy = c.u8();
  c.skip(1 + 1);                   // Win0Active, Win1Active
  G_END();
  G_REQ(bgm0 <= 15 && bgm1 <= 15 && objm0 <= 15 && objm1 <= 15, "a mosaic size is out of range");   // MosaicTable[16]
  G_REQ(eva <= 16 && evb <= 16 && evy <= 16, "a blend factor is out of range");                     // clamped on write
  return true;
}

constexpr uint32_t kVertexBytes = 16 + 12 + 4 + 4 + 8 + 12 + 8;   // Vertex::DoSavestate
constexpr uint32_t kVertexRAM = 6144 * 2;
constexpr uint32_t kPolygonRAM = 2048 * 2;

struct Poly {
  uint32_t v[10];
  int32_t z[10], w[10];
  uint32_t n, vtop, vbottom;
  int32_t ytop, ybottom;
  bool translucent;
};

// GPU3D::DoSavestate ("GP3D").
bool sec_gp3d(Ctx& x, const Sec& s) {
  Cur c(s, "GP3D");
  if (!fifo(x, c, 256, 8, "CmdFIFO") || !fifo(x, c, 4, 8, "CmdPIPE")) return false;
  const uint32_t numcmds = c.u32();
  c.skip(4 * 5);   // CurCommand, ParamCount, TotalParams, NumPushPopCommands, NumTestCommands
  c.skip(4 + 1 + 1 + 64 + 16 + 4 + 4 + 32 + 4 + 4);   // DispCnt .. ClearAttr2
  c.skip(4 + 1 + 64 + 16 + 4 + 4);                    // RenderDispCnt .. RenderFogOffset
  const uint32_t fogshift = c.u32();                  // RenderDispCnt >> 8 & 15
  c.skip(34 + 4 + 4);                                 // RenderFogDensityTable, RenderClearAttr1/2
  c.skip(2 + 4 + 4);                                  // RenderXPos, ZeroDotWLimit, GXStat
  c.skip(32 * 4);                                     // ExecParams
  const uint32_t execn = c.u32();
  c.skip(4 + 8);                                      // CycleCount, Timestamp
  const uint32_t mmode = c.u32();
  c.skip(4 * 64);                                     // Proj/Pos/Vec/TexMatrix
  c.skip(64 + 32 * 64 + 32 * 64 + 64);                // the matrix stacks
  const uint32_t projsp = c.u32(), possp = c.u32(), texsp = c.u32();
  c.skip(24 + 16 + 6);                                // Viewport, PosTestResult, VecTestResult
  c.skip(4);                                          // VertexNum
  const uint32_t vinpoly = c.u32();
  c.skip(4);                                          // NumConsecutivePolygons
  c.skip(4 * kVertexBytes);                           // TempVertexBuffer[4]
  const uint32_t laststrip = c.u32();
  const uint32_t bank = c.u32(), nvert = c.u32(), npoly = c.u32(), nopaque = c.u32();
  c.skip(4 + 4);                                      // FlushRequest, FlushAttributes
  const uint8_t* vram = c.bytes(kVertexRAM * kVertexBytes);   // VertexRAM
  G_REQ(c.ok(), "cut short");
  auto vfield = [&](uint32_t v, uint32_t off) {   // a 32-bit field of vertex v (Vertex::DoSavestate)
    const uint8_t* b = vram + size_t(v) * kVertexBytes + off;
    return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 | uint32_t(b[3]) << 24;
  };
  std::vector<Poly> polys(kPolygonRAM);
  for (uint32_t i = 0; i < kPolygonRAM; ++i) {
    Poly& p = polys[i];
    for (uint32_t& v : p.v) v = c.u32();
    p.n = c.u32();
    for (int32_t& z : p.z) z = c.s32();
    for (int32_t& w : p.w) w = c.s32();
    c.skip(4 + 12 + 4);                  // WBuffer, Attr/TexParam/TexPalette, FacingView
    p.translucent = c.b32();
    c.skip(4 + 4 + 4);                   // IsShadowMask, IsShadow, Type
    p.vtop = c.u32();
    p.vbottom = c.u32();
    p.ytop = c.s32();
    p.ybottom = c.s32();
    c.skip(4 * 2 + 4);                   // XTop, XBottom, SortKey
    if (!c.ok()) break;
    // the load itself reads Vertices[j]->Position[3] for j < NumVertices (GPU3D.cpp): bound and non-null
    G_REQ(p.n <= 10, "polygon " + std::to_string(i) + " has too many vertices");
    // clipping yields 0 or at least 3 vertices (GPU3D.cpp); the soft renderer's SetupPolygon reads
    // Vertices[1] for a flat polygon, so a 1- or 2-vertex polygon would dereference a null vertex
    G_REQ(p.n == 0 || p.n >= 3, "polygon " + std::to_string(i) + " has too few vertices");
    for (uint32_t j = 0; j < 10; ++j) {
      G_REQ(p.v[j] == kNone || p.v[j] < kVertexRAM, "polygon " + std::to_string(i) + " has a vertex out of range");
      G_REQ(j >= p.n || p.v[j] != kNone, "polygon " + std::to_string(i) + " has a missing vertex");
    }
  }
  if (!fifo(x, c, 64, 8, "CmdStallQueue")) return false;
  const uint32_t vpipe = c.u32(), npipe = c.u32(), ppipe = c.u32(), slotcnt = c.u32(), slotsfree = c.u32();
  const uint32_t nrender = c.u32();
  std::vector<uint32_t> render(2048);
  for (uint32_t& r : render) r = c.u32();
  c.skip(6 + 3 + 4 + 4 + 6);       // CurVertex, VertexColor, TexCoords, RawTexCoords, Normal
  c.skip(24 + 12 + 3 * 4);         // LightDirection, LightColor, MatDiffuse/Ambient/Specular/Emission
  c.skip(4 + 128);                 // UseShininessTable, ShininessTable
  c.skip(4 * 3);                   // AbortFrame, GeometryEnabled, RenderingEnabled
  const uint32_t pmode = c.u32();
  c.skip(4 * 4);                   // PolygonAttr, CurPolygonAttr, TexParam, TexPalette
  G_END();
  G_REQ(numcmds <= 4, "the packed command count is out of range");   // WriteToGXFIFO
  G_REQ(execn < 32, "the parameter count is out of range");          // ExecParams[ExecParamCount]
  G_REQ(mmode <= 3 && pmode <= 3, "the matrix or polygon mode is not valid");
  G_REQ(projsp <= 1 && texsp <= 1 && possp <= 63, "a matrix stack pointer is out of range");
  G_REQ(vinpoly < 4, "the vertex position in the polygon is out of range");   // TempVertexBuffer[4]
  G_REQ(bank <= 1, "the RAM bank is not valid");
  G_REQ(nvert <= 6144 && npoly <= 2048 && nopaque <= npoly, "the vertex or polygon count is out of range");
  G_REQ(nrender <= 2048, "the render polygon count is out of range");
  G_REQ(fogshift <= 15, "the fog shift is out of range");
  // [3.7 X-GUVENLIK] the vertex pipeline: NextVertexSlot waits for the polygon pipeline to free a slot, for ever when that
  // is not running
  G_REQ(vpipe <= 64 && npipe <= 64 && ppipe <= 64 && slotcnt <= 64, "a geometry pipeline counter is out of range");
  G_REQ((slotsfree & 1) || ppipe > 0, "the vertex slots are not valid");
  // polygons the renderer and the strip logic use: every vertex present, the top/bottom indices among them
  auto used = [&](uint32_t idx, const char* what) -> bool {
    const Poly& p = polys[idx];
    if (p.n < 3 || p.vtop >= p.n || p.vbottom >= p.n)
      return x.fail(std::string("GP3D: ") + what + " polygon " + std::to_string(idx) + " is not valid");
    // [3.7 X-GUVENLIK] what SubmitPolygon derives and the soft renderer's edges walk along: screen positions of 9 and 8
    // bits, colours of 9, W of 16, Z of 24, and the top and bottom of exactly these vertices
    int32_t ytop = 192, ybot = 0;
    for (uint32_t j = 0; j < p.n; ++j) {
      const uint32_t px = vfield(p.v[j], 36), py = vfield(p.v[j], 40);
      bool ok = px <= 0x1FF && py <= 0xFF && p.z[j] >= 0 && p.z[j] <= 0xFFFFFF && p.w[j] >= 0 && p.w[j] <= 0xFFFF;
      for (uint32_t k = 0; k < 3; ++k) ok = ok && vfield(p.v[j], 44 + 4 * k) <= 0x1FF;
      if (!ok) return x.fail(std::string("GP3D: ") + what + " polygon " + std::to_string(idx) + " has a vertex out of range");
      if (int32_t(py) < ytop) ytop = int32_t(py);
      if (int32_t(py) > ybot) ybot = int32_t(py);
    }
    const int32_t vtop_y = int32_t(vfield(p.v[p.vtop], 40)), vbot_y = int32_t(vfield(p.v[p.vbottom], 40));
    if (p.ytop != ytop || p.ybottom != ybot || (ytop < 192 && vtop_y != ytop) || vbot_y != ybot)
      return x.fail(std::string("GP3D: ") + what + " polygon " + std::to_string(idx) + " has bounds that are not its vertices'");
    return true;
  };
  G_REQ(laststrip == kNone || laststrip < kPolygonRAM, "the strip polygon is out of range");
  if (laststrip != kNone && !used(laststrip, "the strip")) return false;
  for (uint32_t i = 0; i < 2048; ++i) {
    G_REQ(render[i] == kNone || render[i] < kPolygonRAM, "a render polygon is out of range");
    if (i < nrender) {
      G_REQ(render[i] != kNone, "a render polygon is missing");
      if (!used(render[i], "a render")) return false;
    }
  }
  uint32_t opaque = 0;
  for (uint32_t i = 0; i < npoly; ++i) {
    if (!used((bank ? 2048 : 0) + i, "a current")) return false;
    opaque += polys[(bank ? 2048 : 0) + i].translucent ? 0 : 1;
  }
  // GPU3D::VBlank sorts the opaque ones from 0 and the others from nopaque into RenderPolygonRAM[2048]
  G_REQ(opaque == nopaque, "the opaque polygon count is not the polygons'");
  return true;
}

// SPU::DoSavestate ("SPU."), the 16 channels and the 2 capture units.
bool sec_spu(Ctx& x, const Sec& s) {
  Cur c(s, "SPU.");
  c.skip(2 + 1 + 2 + 4);   // Cnt, MasterVolume, Bias, OutputLastSamples[2]
  const uint32_t mix = c.u32();
  c.skip(4);               // Mute
  for (int i = 0; i < 16; ++i) {
    const uint32_t cnt = c.u32();
    c.skip(4 + 2 + 4 + 4);   // SrcAddr, TimerReload, LoopPos, Length
    c.skip(1);               // Volume
    const uint8_t vshift = c.u8();
    c.skip(1 + 1);           // Pan, KeyOn
    const uint32_t timer = c.u32();
    const int32_t pos = c.s32();
    c.skip(6 + 2 + 2);       // PrevSample[3], CurSample, NoiseVal
    c.skip(4);               // ADPCMVal
    const int32_t aidx = c.s32();
    c.skip(4);               // ADPCMValLoop
    const int32_t aidxl = c.s32();
    c.skip(1);               // ADPCMCurByte
    const uint32_t frd = c.u32(), fwr = c.u32();
    c.skip(4 + 4 + 32);      // FIFOReadOffset, FIFOLevel, FIFO[8]
    G_REQ(c.ok(), "cut short");
    const std::string ch = "channel " + std::to_string(i);
    // [3.7 X-GUVENLIK] a running channel's timer is below 0x10000 between two mixes; the loop that runs it down takes a step
    // per sample. (A channel that ended inside that loop keeps the rest, and starts from its reload value again.)
    G_REQ(!(cnt >> 31) || timer <= 0xFFFF, ch + " timer is out of range");
    G_REQ(vshift <= 4, ch + " volume shift is out of range");   // {0,1,2,4}; val <<= VolumeShift
    G_REQ(aidx >= 0 && aidx <= 88 && aidxl >= 0 && aidxl <= 88, ch + " ADPCM index is out of range");   // ADPCMTable[89]
    G_REQ(fwr < 8 && frd < 32, ch + " FIFO position is out of range");
    // FIFO_ReadData<T> reads sizeof(T) bytes at FIFOReadPos: PCM16 reads s16; ADPCM reads its u32 header at the start
    const uint32_t fmt = (cnt >> 29) & 3;
    if (fmt == 1) G_REQ(frd % 2 == 0, ch + " FIFO position is not aligned");
    if (fmt == 2 && pos < 0) G_REQ(frd % 4 == 0, ch + " FIFO position is not aligned");
  }
  for (int i = 0; i < 2; ++i) {
    const uint8_t cnt = c.u8();
    c.skip(4 + 2 + 4);           // DstAddr, TimerReload, Length
    const uint32_t timer = c.u32();
    c.skip(4);                   // Pos
    const uint32_t frd = c.u32(), fwr = c.u32();
    c.skip(4 + 4 + 16);          // FIFOWriteOffset, FIFOLevel, FIFO[4]
    G_REQ(c.ok(), "cut short");
    const std::string cu = "capture " + std::to_string(i);
    G_REQ(frd < 4 && fwr < 16, cu + " FIFO position is out of range");
    G_REQ(!(cnt & 0x80) || timer <= 0xFFFF, cu + " timer is out of range");
    if (!(cnt & 0x08)) G_REQ(fwr % 2 == 0, cu + " FIFO position is not aligned");   // 16-bit capture
  }
  G_END();
  G_REQ(mix == 704 || mix == 1024, "the mix interval is not valid");   // SPU::SetPowerCnt / SetDegrade10Bit
  return true;
}

bool sec_fixed(Ctx& x, const Sec& s, const char* name, uint32_t len) {
  Cur c(s, name);
  c.skip(len);
  G_END();
  return true;
}

// RTC::DoSavestate ("RTC.").
bool sec_rtc(Ctx& x, const Sec& s) {
  Cur c(s, "RTC.");
  c.skip(2 + 1);   // IO, Input
  const uint32_t inbit = c.u32();
  c.skip(4);       // InputPos (compared only)
  c.skip(8);       // Output[8]
  const uint32_t outbit = c.u32(), outpos = c.u32();
  c.skip(1);       // CurCmd
  c.skip(uint32_t(sizeof(melonDS::RTC::StateData)));
  c.skip(4 + 4);   // TimerError, ClockCount
  G_END();
  G_REQ(inbit < 8 && outbit < 8 && outpos <= 7, "the serial position is out of range");   // Output[OutputPos], 1 << bit
  return true;
}

// Wifi::DoSavestate ("WIFI").
bool sec_wifi(Ctx& x, const Sec& s) {
  Cur c(s, "WIFI");
  c.skip(0x2000 + 0x1000);   // RAM, IO
  c.skip(4 + 4 + 2 + 4);     // Enabled, PowerOn, Random, TimerError
  c.skip(0x100 + 0x100 + 1 + 4 * 0x40);   // BBRegs, BBRegsRO, RFVersion, RFRegs
  c.skip(4 + 8 + 8 + 4 + 4 + 8);          // CurChannel, USCounter, USCompare, BlockBeaconIRQ14, CmdCounter, USTimestamp
  for (int i = 0; i < 6; ++i) {
    c.skip(4);
    const uint16_t addr = c.u16(), len = c.u16();
    c.skip(1 + 1 + 4 + 4);   // Rate, CurPhase, CurPhaseTime, HalfwordTimeMask
    G_REQ(c.ok(), "cut short");
    G_REQ(addr % 2 == 0 && addr <= 0x1FFE && len <= 0x3FFF, "a transmit slot is out of range");   // (loc & 0xFFF) << 1
  }
  c.skip(0x2000 + 2048);   // TXBuffer, RXBuffer
  const uint32_t rxptr = c.u32();
  c.skip(4 + 4 + 4);       // RXTime, RXHalfwordTimeMask, ComStatus
  const uint32_t txslot = c.u32();
  c.skip(4 + 4);           // RXCounter, MPReplyTimer
  const uint16_t mpmask = c.u16();
  c.skip(2);               // MPClientFail
  c.skip(15 * 1024);       // MPClientReplies
  c.skip(2 + 4 + 4 + 4 + 8 + 8);   // MPLastSeqno, USUntilPowerOn, IsMP, IsMPClient, NextSync, RXTimestamp
  G_END();
  G_REQ(rxptr <= 2046, "the receive position is out of range");   // *(u16*)&RXBuffer[RXBufferPtr]
  // [3.7 X-GUVENLIK] clients are 1..15 (ProcessTX looks for the first set bit from 1 on)
  G_REQ((mpmask & 1) == 0, "the client mask names client 0");
  G_REQ(txslot < 6 || txslot == kNone, "the transmit slot is out of range");   // TXSlots[TXCurSlot]
  return true;
}

}  // namespace

Env env_from(const melonDS::NDS& nds) {
  Env e;
  e.main_ram = nds.MainRAMMaxSize;
  e.shared_wram = nds.SharedWRAMSize;
  e.arm7_wram = nds.ARM7WRAMSize;
  e.arm9_shift = nds.ARM9ClockShift;
  e.num_events = melonDS::Event_MAX < Env::kMaxEvents ? int(melonDS::Event_MAX) : Env::kMaxEvents;
  for (int i = 0; i < e.num_events; ++i)
    for (int f = 0; f < 3 && f < int(melonDS::MaxEventFunctions); ++f) e.func_ok[i][f] = nds.SchedList[i].Funcs[f] != nullptr;
  e.event_lcd = melonDS::Event_LCD;
  e.event_display_fifo = melonDS::Event_DisplayFIFO;
  e.event_spu = melonDS::Event_SPU;
  e.console_type = nds.ConsoleType;
  if (const melonDS::NDSCart::CartCommon* cart = nds.GetNDSCart()) {
    e.cart = true;
    e.cart_type = cart->Type();
    e.cart_checksum = cart->Checksum();
    e.sram_length = nds.GetNDSSaveLength();
  }
  e.gba_cart = nds.GetGBACart() != nullptr;
  return e;
}

// ── the game's own code ([3.7 X-GUVENLIK], state_guard.h) ──
const CodeMap& game_code() {
  static const CodeRange r[] = {
      {Mem::Main, 0x000000, 0x37000, "e72cce8a861003de7729ad89aa41c5f729807a2776b30c7ce18acd6698cbb62c"},   // the ARM9 program up to its data
      {Mem::Itcm, 0x0000, 0x580, "f6946785ef290fc512ad321fe5f0a145ef04a65c827c2fbf3bba6d1c1741c5e5"},
      {Mem::SharedWram, 0x0000, 0x8000, "3a408a681efcd437b8ff7ad754fa3e09a1afd440d984cd84daf8e2cfafb44853"},   // the ARM7 program
      {Mem::Arm7Wram, 0x0000, 0x7060, "afcb5322b4e229a353ad74fd5d4d0abe89c8b1f28ff171e6942b0caf3652f867"},
  };
  static const CodeWord w[] = {{0x12A38, 0xE92D4FF0u, 0xE7F000F0u}, {0x12C8C, 0xE92D4010u, 0xE7F000F0u}, {0x12CD4, 0xE92D4FF0u, 0xE7F000F0u}};
  static const CodeMap m{0xC8967AACu, r, sizeof r / sizeof r[0], w, sizeof w / sizeof w[0]};
  return m;
}

bool check_code(const uint8_t* data, size_t size, const Env& env, const CodeMap& map, std::string* why) {
  Ctx x{env, why};
  if (why) why->clear();
  Sec ndsg, cp15;
  for (size_t at = 16; data && at + 16 <= size;) {
    const uint32_t len = uint32_t(data[at + 4]) | uint32_t(data[at + 5]) << 8 | uint32_t(data[at + 6]) << 16 | uint32_t(data[at + 7]) << 24;
    if (len < 16 || len > size - at) break;
    if (std::memcmp(data + at, "NDSG", 4) == 0) ndsg = Sec{data + at + 16, len - 16};
    if (std::memcmp(data + at, "CP15", 4) == 0) cp15 = Sec{data + at + 16, len - 16};
    at += len;
  }
  Cur n(ndsg, "NDSG"), p(cp15, "CP15");
  n.skip(4);
  p.skip(4 * 3);
  const uint8_t* mem[4] = {};
  const uint32_t len[4] = {env.main_ram, uint32_t(melonDS::ITCMPhysicalSize), env.shared_wram, env.arm7_wram};
  mem[0] = n.bytes(len[0]);
  mem[2] = n.bytes(len[2]);
  mem[3] = n.bytes(len[3]);
  mem[1] = p.bytes(len[1]);
  if (!n.ok() || !p.ok()) return x.fail("the state has no memory to compare");
  for (size_t i = 0; i < map.num_ranges; ++i) {
    const CodeRange& r = map.ranges[i];
    const size_t m = size_t(r.mem);
    if (r.at > len[m] || r.len > len[m] - r.at) return x.fail("a code range is outside the memory");
    std::vector<uint8_t> b(mem[m] + r.at, mem[m] + r.at + r.len);
    if (r.mem == Mem::Main)
      for (size_t k = 0; k < map.num_words; ++k) {
        const CodeWord& w = map.words[k];
        if (w.at < r.at || w.at - r.at > r.len - 4 || r.len < 4) continue;
        uint8_t* q = &b[w.at - r.at];
        const uint32_t v = uint32_t(q[0]) | uint32_t(q[1]) << 8 | uint32_t(q[2]) << 16 | uint32_t(q[3]) << 24;
        if (v == w.ours)
          for (int j = 0; j < 4; ++j) q[j] = uint8_t(w.game >> (8 * j));
      }
    if (blt2::session::durum::hex(blt2::session::durum::sha256(b.data(), b.size())) != r.sha256)
      return x.fail("the program in the state is not the game's (part " + std::to_string(i + 1) + ")");
  }
  return true;
}

bool check(const uint8_t* data, size_t size, const Env& env, std::string* why) {
  Ctx x{env, why};
  if (why) why->clear();
  if (!data || size < 16 || size >= (64u << 20)) return x.fail("the state size is not valid");
  if (std::memcmp(data, "MELN", 4) != 0) return x.fail("the state has no savestate header");
  const uint32_t n = uint32_t(size);
  auto rd16 = [&](uint32_t o) { return uint32_t(data[o]) | uint32_t(data[o + 1]) << 8; };
  auto rd32 = [&](uint32_t o) { return rd16(o) | rd16(o + 2) << 16; };
  if (rd16(4) != SAVESTATE_MAJOR || rd16(6) != SAVESTATE_MINOR) return x.fail("the savestate version is not this build's");
  if (rd32(8) != n) return x.fail("the savestate length is not valid");
  // this validator knows the DS console (ConsoleType 0) of the app; a DSi state has more sections
  if (env.console_type != 0) return x.fail("the console is not a DS");
  if (env.cart && env.cart_type != melonDS::NDSCart::CartType::Retail)
    return x.fail("the cartridge type is not supported by the validator");
  // the section chain (Savestate::FindSection: a zero length loops forever, a length past the end reads past it)
  std::map<std::string, Sec> secs;
  uint32_t off = 0x10;
  while (off < n) {
    if (n - off < 16) return x.fail("a section header is cut short");
    const uint32_t len = rd32(off + 4);
    if (len < 16 || len > n - off) return x.fail("a section length is not valid");
    const std::string magic(reinterpret_cast<const char*>(data + off), 4);
    if (!secs.emplace(magic, Sec{data + off + 16, len - 16}).second) return x.fail("a section appears twice");
    off += len;
  }
  static const char* const kDma[8] = {"DMA0", "DMA1", "DMA2", "DMA3", "DMA4", "DMA5", "DMA6", "DMA7"};
  std::vector<std::string> want = {"NDSG", "ARM9", "CP15", "ARM7", "NDSC", "GBAC", "GPUG", "GP2A", "GP2B", "GP3D",
                                   "SPU.", "MIC.", "SPIG", "SPFW", "SPPW", "SPTS", "RTC.", "WIFI"};
  for (const char* d : kDma) want.emplace_back(d);
  if (env.cart) want.emplace_back("NDCS");
  if (secs.size() != want.size()) return x.fail("the state has unknown or missing sections");
  for (const std::string& w : want)
    if (!secs.count(w)) return x.fail("the state has no " + w + " section");
  bool ok = sec_ndsg(x, secs["NDSG"]);
  for (int i = 0; ok && i < 8; ++i) ok = sec_dma(x, secs[kDma[i]], kDma[i]);
  ok = ok && sec_arm(x, secs["ARM9"], "ARM9") && sec_cp15(x, secs["CP15"]) && sec_arm(x, secs["ARM7"], "ARM7");
  ok = ok && sec_ndsc(x, secs["NDSC"]) && (!env.cart || sec_ndcs(x, secs["NDCS"])) && sec_gbac(x, secs["GBAC"]);
  ok = ok && sec_gpug(x, secs["GPUG"]) && sec_gp2(x, secs["GP2A"], "GP2A") && sec_gp2(x, secs["GP2B"], "GP2B");
  ok = ok && sec_gp3d(x, secs["GP3D"]) && sec_spu(x, secs["SPU."]);
  ok = ok && sec_fixed(x, secs["MIC."], "MIC.", 1 + 4 + 2 + 1 + 3 * 4);   // OpenMask, CycleCount, CurSample, StopMask, StopCount
  ok = ok && sec_fixed(x, secs["SPIG"], "SPIG", 2);                       // Cnt
  ok = ok && sec_fixed(x, secs["SPFW"], "SPFW", 4 + 1 + 4 + 1 + 1 + 4);   // Addr is masked by the firmware mask on use
  ok = ok && sec_fixed(x, secs["SPPW"], "SPPW", 4 + 4 + 1 + 1 + 8 + 8);   // Index is masked & 7 on use
  ok = ok && sec_fixed(x, secs["SPTS"], "SPTS", 4 + 1 + 1 + 2);
  ok = ok && sec_rtc(x, secs["RTC."]) && sec_wifi(x, secs["WIFI"]);
  if (ok && env.cart && env.cart_checksum == game_code().cart) ok = check_code(data, size, env, game_code(), why);
  return ok;
}

}  // namespace blt2::state_guard
