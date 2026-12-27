// app20/tests/fuzz/guest_cases.h -- [3.7 X-GUVENLIK] one regression case per finding of the guest audit (docs/v37/
// X-GUVENLIK.md, the table's case names). Included by fuzz_guest.cpp with -DGUEST_CASES_MAIN=1.
// Each case sets the registers or fields of one path to values outside the path's array, runs it, and passes when no
// sanitizer reports, no constant changed and the console still runs.
#pragma once

struct Case {
  const char* name;
  bool jit;   // needs the recompiler
  void (*fn)();
};

// ── Wifi ──
constexpr u32 kWifi = 0x04800000, kWifiMirror = 0x04801000, kWifiRam = 0x04804000;
void wreg(u32 r, u32 v) { w7(kWifi + r, v, 2); }
void wram(u32 a, u32 v) { w7(kWifiRam + a, v, 2); }
void wifi_on() {
  wreg(0x036, 0);        // W_PowerUS
  wreg(0x004, 1);        // W_ModeReset
  wreg(0x050, 0x4000);   // the receive ring
  wreg(0x052, 0x4800);
  wreg(0x030, 0x8000);   // W_RXCnt
}
void wifi_channel(int n) {   // the RF registers of a channel, from the console's own firmware table
  g->Wifi.RFRegs[g->Wifi.RFChannelIndex[0]] = g->Wifi.RFChannelData[n - 1][0];
  g->Wifi.RFRegs[g->Wifi.RFChannelIndex[1]] = g->Wifi.RFChannelData[n - 1][1];
  g->Wifi.ChangeChannel();
}
void wifi_send(u32 slot, u32 halfaddr) {
  wreg(slot, 0x8000 | halfaddr);
  wreg(0x0AE, 0x000F);   // W_TXReqSet
}
void c_wifi_tx_wep() {
  wifi_on();
  wreg(0x032, 0x8000);   // W_WEPCnt
  for (u32 len : {0x0000u, 0x0006u, 0x1FF0u, 0x3FFFu}) {
    wram(0x100 + 0x4, 0);
    wram(0x100 + 0xA, len);
    wram(0x100 + 0xC, 0x4008);
    wifi_send(0x0A0, 0x100 / 2);
    frames(2);
  }
}
void c_wifi_tx_slot_end() {
  wifi_on();
  for (u32 slot : {0x0A0u, 0x090u, 0x0A4u, 0x0A8u})
    for (u32 a : {0xFFFu, 0xFFAu, 0xFF4u}) {
      w7(kWifi + 0x118, 0xFFFF, 2);   // W_CmdCount
      wifi_send(slot, a);
      frames(2);
    }
  wreg(0x0E8, 1);        // W_USCountCnt, W_USCompareCnt, the beacon interval
  wreg(0x0EA, 1);
  wreg(0x08C, 2);
  wreg(0x080, 0x8FFF);   // W_TXSlotBeacon
  frames(4);
  g->Wifi.IO[0x098 >> 1] = 0x8FFF;   // W_TXSlotReply2
  g->Wifi.IO[0x094 >> 1] = 0x8FFF;
  g->Wifi.SendMPReply(0xFFFF, 0xFFFF);
  frames(1);
}
void c_wifi_port_mirror() {   // the data ports with an address that did not go through the address ports' own mask
  wifi_on();
  for (u32 m : {0x1000u, 0x6000u, 0x7000u}) {
    w7(kWifi + m + 0x058, 0xFFFE, 2);
    r7(kWifi + 0x060, 2);
    w7(kWifi + m + 0x068, 0xFFFE, 2);
    w7(kWifi + 0x070, 0x5555, 2);
    w7(kWifi + m + 0x068, 0x2001, 2);
    w7(kWifi + 0x070, 0x5555, 2);
  }
}
void c_wifi_rx_cursor() {
  wifi_on();
  wreg(0x0D0, 0xFFFF);
  wifi_channel(6);
  w7(kWifiMirror + 0x054, 0xFFFF, 2);   // W_RXBufWriteCursor
  g->Wifi.WifiAP->BeaconDue = true;
  frames(3);
  w7(kWifiMirror + 0x054, 0x7FFF, 2);
  g->Wifi.WifiAP->BeaconDue = true;
  frames(3);
}
void c_wifi_busy_no_slot() {
  wifi_on();
  w7(kWifiMirror + 0x0B6, 0x0020, 2);   // W_TXBusy with none of the known slots
  frames(2);
  g->Wifi.TXCurSlot = 0xFFFFFFFF;
  g->Wifi.ComStatus = 2;
  frames(1);
}
void c_wifi_ap_length() {
  wifi_on();
  auto send = [](u32 fc, u32 len, bool snap) {
    const u32 a = 0x200;
    wram(a + 4, 0);
    wram(a + 8, 0x0014);
    wram(a + 0xA, len);
    wram(a + 0xC, fc);
    wram(a + 0xE, 0);
    for (u32 i = 4; i < 24; i += 2) wram(a + 0xC + i, 0);
    // the access point's own address as the first and third address
    const u8 mac[6] = {0x00, 0xF0, 0x77, 0x77, 0x77, 0x77};
    for (u32 i = 0; i < 6; i += 2) {
      wram(a + 0xC + 4 + i, u32(mac[i]) | u32(mac[i + 1]) << 8);
      wram(a + 0xC + 16 + i, u32(mac[i]) | u32(mac[i + 1]) << 8);
    }
    if (snap) {
      wram(a + 0xC + 24, 0xAAAA);
      wram(a + 0xC + 26, 0x0003);
      wram(a + 0xC + 28, 0);
    }
    wifi_send(0x0A0, a / 2);
    frames(3);
  };
  wifi_channel(6);
  g->Wifi.WifiAP->ClientStatus = 2;   // associated (the association frames lead here)
  for (u32 len : {4u, 20u, 33u, 0x700u, 0x900u, 0x1DE0u, 0x3FFFu}) {
    g->Wifi.WifiAP->ClientStatus = 2;
    send(0x0108, len, true);
  }
}
void c_wifi_reply_length() {
  wifi_on();
  Wifi& w = g->Wifi;
  for (int client : {1, 15}) {
    for (u32 len : {0xFFFFu, 0x7F0u, 0x400u, 0u}) {
      for (u32 fc : {0x0158u, 0x4158u}) {
        std::memset(w.MPClientReplies, 0x11, sizeof w.MPClientReplies);
        u8* r = &w.MPClientReplies[(client - 1) * 1024];
        r[10] = u8(len);
        r[11] = u8(len >> 8);
        r[12] = u8(fc);
        r[13] = u8(fc >> 8);
        w.MPClientReplyRX(client);
        if (w.RXBufferPtr > sizeof w.RXBuffer) die("the receive position left its buffer");
        frames(1);
      }
    }
  }
}
void c_wifi_rx_time() {
  wifi_on();
  Wifi& w = g->Wifi;
  w.ComStatus = 1;
  w.RXTime = 0x00400000;
  w.RXHalfwordTimeMask = 0;
  w.RXBufferPtr = 2040;
  w.IO[0x268 >> 1] = 0;
  w.IO[0x05A >> 1] = 0xFFF;
  frames(2);
}

// ── 3D ──
u32 g_rng = 0x1234567;
u32 rnd() {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 17;
  g_rng ^= g_rng << 5;
  return g_rng;
}
void quad(const s32 p[4][4], u32 mode, u32 attr) {
  GPU3D& d = g->GPU.GPU3D;
  d.PolygonMode = mode;
  d.CurPolygonAttr = attr;
  d.LastStripPolygon = nullptr;
  for (int i = 0; i < 4; ++i) {
    std::memset(&d.TempVertexBuffer[i], 0, sizeof(Vertex));
    std::memcpy(d.TempVertexBuffer[i].Position, p[i], 16);
  }
  d.SubmitPolygon();
}
void render3d() {   // the frame that shows what was submitted
  GPU3D& d = g->GPU.GPU3D;
  d.FlushRequest = 1;
  frames(2);
}
void c_clip_vertex_count() {   // four corners in general position against six planes
  for (int t = 0; t < 400000; ++t) {
    s32 p[4][4];
    for (int i = 0; i < 4; ++i) {
      for (int k = 0; k < 3; ++k) p[i][k] = s32(rnd() % 0x20000) - 0x10000;
      p[i][3] = s32(rnd() % 0x9000) - 0x1000;
    }
    quad(p, 1, 0x001F10C0);
    if (g->GPU.GPU3D.NumPolygons > 1900) render3d();
  }
  render3d();
}
void c_clip_divider() {
  // the difference of the two distances is zero in 32 bits
  const s32 p[4][4] = {{0x40000000, 0, 0, -0x40000000}, {-0x40000000, 0, 0, 0x40000000}, {0, 0, 0, 0x1000}, {0x100, 0x100, 0, 0x1000}};
  const s32 q[4][4] = {{0x7FFFFFFF, 0, 0, 0}, {0, 0, 0, s32(0x80000001u) + 0}, {0, 0x7FFFFFFF, 0, 0}, {0, 0, 0, 0x1000}};
  quad(p, 1, 0x001F10C0);
  quad(q, 1, 0x001F10C0);
  for (int t = 0; t < 400000; ++t) {
    static const s32 v[] = {0x7FFFFFFF, s32(0x80000000u), s32(0x80000001u), 0x40000000, -0x40000000, 0, 1, -1, 0x1000, -0x1000};
    s32 r[4][4];
    for (auto& row : r)
      for (s32& x : row) x = v[rnd() % 10];
    quad(r, 1 + (rnd() & 2), 0x001F10C0);
    if (g->GPU.GPU3D.NumPolygons > 1900) render3d();
  }
}
void c_toon_index() {
  GPU3D& d = g->GPU.GPU3D;
  Polygon poly;
  std::memset(&poly, 0, sizeof poly);
  auto* r = dynamic_cast<SoftRenderer3D*>(g->GPU.Rend->Rend3D.get());
  if (!r) die("no soft 3D renderer");
  for (u32 hl : {0u, 2u}) {
    d.RenderDispCnt = hl;
    poly.Attr = 0x001F0020;   // toon / highlight
    for (int v = 0; v < 256; ++v) r->RenderPixel(&poly, u8(v), u8(v), u8(v), 0, 0);
  }
}

// ── sound ──
void c_spu_fifo_format() {   // the sample format changes while the channel plays: a 16-bit read at an odd position
  SPUChannel& c = g->SPU.Channels[0];
  for (u32 pos : {30u, 31u}) {
    std::memset(c.FIFO, 0xAA, sizeof c.FIFO);
    c.Cnt = 0xA800007F;   // 16-bit, repeat, on
    c.LoopPos = 0;
    c.Length = 0x1000;
    c.Pos = 0x100;
    c.FIFOReadPos = pos;
    c.FIFOLevel = 32;
    c.FIFOReadOffset = 0;
    c.SrcAddr = 0x02000000;
    c.NextSample_PCM16();
    if (c.CurSample != s16(0xAAAA)) die("a sample came from outside the channel's buffer");
    if (c.FIFOReadPos >= 32) die("the read position left the buffer");
  }
  w7(0x04000500, 0x807F, 2);   // and through the registers
  for (int t = 0; t < 600; ++t) {
    for (u32 b = 0x04000400; b < 0x04000440; b += 16) {
      if (t == 0) {
        w7(b + 4, 0x02000000, 4);
        w7(b + 8, 0xFE00, 2);
        w7(b + 0xC, 0x1000, 4);
      }
      w7(b, (t % 7 == 0 ? 0 : 0x88000000u | u32((t + (b >> 4)) & 1) << 29) | 0x40007F, 4);
    }
    slice(512u * u32(rnd() % 9 + 1));
  }
}
void c_spu_capture_format() {
  w7(0x04000500, 0x807F, 2);
  w7(0x04000488, 0xF000, 2);   // a loud square wave: what is captured is not silence
  w7(0x04000480, 0xE340007F, 4);
  for (int u = 0; u < 2; ++u) {
    w7(0x04000510 + u32(u) * 8, 0x02200000, 4);
    w7(0x04000514 + u32(u) * 8, 0x100, 2);
    w7(0x04000418 + u32(u) * 0x20, 0xFE00, 2);
  }
  for (int t = 0; t < 3000; ++t) {
    w7(0x04000508, (rnd() & 4) ? 0x8888 : 0x8080, 2);
    slice(1024u * u32(rnd() % 5 + 1));
    for (const SPUCaptureUnit& c : g->SPU.Capture)
      if (c.FIFOReadPos >= 4 || c.FIFOWritePos >= 16) die("a capture position left its buffer");
  }
}

// ── 2D ──
void c_capture_wrap() {
  w9(0x04000240, 0x80808080, 4);   // banks A-D as plain memory
  for (u32 bank = 0; bank < 4; ++bank)
    for (u32 off = 0; off < 4; ++off) {
      w9(0x04000064, 0x80300010u | bank << 16 | off << 18, 4);
      frames(2);
    }
}
// ── fields only a state can set (session/state_guard.cpp): the validator refuses them ──
struct Section {
  uint32_t off = 0, len = 0;
};
Section section(const char* magic) {
  uint32_t off = 0x10;
  while (off + 16 <= g_base.size()) {
    uint32_t len = 0;
    std::memcpy(&len, g_base.data() + off + 4, 4);
    if (std::memcmp(g_base.data() + off, magic, 4) == 0) return {off + 16, len - 16};
    if (len < 16) break;
    off += len;
  }
  die("no such section");
}
void c_spu_empty_frame() {   // [fuzz] a frame that ends before the next mix hands over no sample
  g->SPU.BufferAudio();
  g->SPU.BufferAudio();
}
void c_frame_never_ends() {   // [fuzz] the line counter set back on every line: RunFrame has to return
  std::signal(SIGALRM, [](int) { die("the frame does not end"); });
  alarm(120);
  w9(0x02200000, 100, 4);
  w9(0x040000B0, 0x02200000, 4);
  w9(0x040000B4, 0x04000006, 4);
  w9(0x040000B8, 0x93400001, 4);   // HBlank, repeat, both addresses fixed, one halfword
  frames(3);
  alarm(0);
}
void c_state_fields() {
  blt2::state_guard::Env env = blt2::state_guard::env_from(*g);
  std::string why;
  if (!blt2::state_guard::check(g_base.data(), g_base.size(), env, &why)) {
    std::fprintf(stderr, "%s\n", why.c_str());
    die("the start state is refused");
  }
  auto refused = [&](const char* what, uint32_t at, uint32_t v, int n) {
    std::vector<u8> st = g_base;
    for (int i = 0; i < n; ++i) st[at + i] = u8(v >> (8 * i));
    if (blt2::state_guard::check(st.data(), st.size(), env, &why)) die(what);
    std::fprintf(stderr, "refused (%s): %s\n", what, why.c_str());
  };
  const Section gpug = section("GPUG"), spu = section("SPU."), a9 = section("ARM9");
  const uint32_t maps = 4 * (1 + 0x20 + 0x10 + 8 + 8 + 4 + 1 + 4 + 1 + 4 + 8 + 2);
  const uint32_t cnt = gpug.off + gpug.len - maps - 10;
  for (uint32_t b = 0; b < 9; ++b) refused("a VRAM control byte", cnt + b, 0xE1, 1);
  refused("the program counter", a9.off + 8 + 15 * 4, kIdle9 + 6, 4);
  {   // a running channel's timer; the rest a stopped channel keeps is fine (seen in real recordings)
    std::vector<u8> st = g_base;
    const u32 rest = 0x10200;
    std::memcpy(&st[spu.off + 17 + 22], &rest, 4);
    st[spu.off + 17 + 3] &= 0x7F;
    if (!blt2::state_guard::check(st.data(), st.size(), env, &why)) die("a stopped channel's timer is refused");
    st[spu.off + 17 + 3] |= 0x80;
    if (blt2::state_guard::check(st.data(), st.size(), env, &why)) die("a running channel's timer");
  }
  g->GPU.GPU3D.VertexSlotsFree = 0x1E;
  g->GPU.GPU3D.PolygonPipeline = 0;
  Savestate out;
  if (!g->DoSavestate(&out)) die("no state");
  out.Finish();
  std::vector<u8> st(static_cast<const u8*>(out.Buffer()), static_cast<const u8*>(out.Buffer()) + out.Length());
  if (blt2::state_guard::check(st.data(), st.size(), env, &why)) die("vertex slots that never come free");
  to_start();
  // the opaque polygon count against the polygons' own flags; a polygon whose bounds are not its vertices'
  const s32 tri[4][4] = {{-0x800, -0x800, 0, 0x1000}, {0x800, -0x800, 0, 0x1000}, {0x700, 0x800, 0, 0x1000}, {-0x800, 0x800, 0, 0x1000}};
  GPU3D& d = g->GPU.GPU3D;
  d.Viewport[4] = 256;
  d.Viewport[5] = 192;
  quad(tri, 1, 0x001F10C0);
  if (d.NumPolygons != 1) die("the test polygon was not taken");
  auto check_now = [&]() {
    Savestate o2;
    if (!g->DoSavestate(&o2)) die("no state");
    o2.Finish();
    return blt2::state_guard::check(static_cast<const u8*>(o2.Buffer()), o2.Length(), env, &why);
  };
  if (!check_now()) {
    std::fprintf(stderr, "%s\n", why.c_str());
    die("a polygon the console made is refused");
  }
  d.NumOpaquePolygons = 0;
  if (check_now()) die("a wrong opaque count");
  d.NumOpaquePolygons = 1;
  Polygon& p = d.CurPolygonRAM[0];
  p.YBottom += 1;
  if (check_now()) die("a bottom line that is not a vertex's");
  p.YBottom -= 1;
  p.Vertices[0]->FinalPosition[0] = -5;
  if (check_now()) die("a vertex left of the screen");
  p.Vertices[0]->FinalPosition[0] = 5;
  g->Wifi.MPClientMask = 1;
  if (check_now()) die("client 0");
  g->Wifi.MPClientMask = 0;
  if (!check_now()) die("the console's own state is refused");
  to_start();
}
void c_state_code() {   // check_code: a changed program is refused, this port's own patch word is not
  using namespace blt2::state_guard;
  const Env env = env_from(*g);
  const uint32_t ram = section("NDSG").off + 4, shared = ram + env.main_ram;
  auto digest = [&](uint32_t at, uint32_t n) { return blt2::session::durum::hex(blt2::session::durum::sha256(g_base.data() + at, n)); };
  u32 word = 0;
  std::memcpy(&word, &g_base[ram + 0x840], 4);
  const std::string d0 = digest(ram + 0x800, 0x400), d1 = digest(shared + 0x40, 0x100);
  const CodeRange ranges[] = {{Mem::Main, 0x800, 0x400, d0.c_str()}, {Mem::SharedWram, 0x40, 0x100, d1.c_str()}};
  const CodeWord words[] = {{0x840, word, 0xE7F000F0u}};
  const CodeMap map{0, ranges, 2, words, 1};
  std::string why;
  auto passes = [&](uint32_t at, u32 v) {
    std::vector<u8> st = g_base;
    std::memcpy(&st[at], &v, 4);
    return check_code(st.data(), st.size(), env, map, &why);
  };
  if (!passes(ram + 0x840, word)) die("the start state's own program is refused");
  if (!passes(ram + 0x840, 0xE7F000F0u)) die("this port's patch word is refused");
  if (passes(ram + 0x840, 0xE7F000F1u)) die("another word at the patch's place");
  if (passes(ram + 0x900, 0x12345678)) die("a changed program word");
  if (passes(shared + 0x40, 0x12345678)) die("a changed ARM7 word");
  if (!passes(ram + 0xC00, 0x12345678)) die("a word outside the ranges");
  if (check_code(g_base.data(), 4096, env, map, &why)) die("a cut state");
}

// ── the processors' own reads ──
constexpr u32 kAt = 0x02100000;
void c_code_word_end() {   // [review 1] a PC that is not on a word, at the end of the ITCM and of the main RAM
  g->CurCPU = 0;
  g->ARM9.CP15Write(0x911, 0x20);
  g->ARM9.CP15Write(0x100, g->ARM9.CP15Control | 1u << 18);
  g->ARM9.DataWrite32(0x01FFFFFC, 0x11223344);
  g->ARM9.DataWrite32(0x023FFFFC, 0x55667788);
  g->ARM9.SetupCodeMem(0x02000000);
  for (u32 low = 0; low < 4; ++low) {
    if (g->ARM9.CodeRead32(0x01FFFFFC + low, false) != 0x11223344) die("a code word is read past the ITCM");
    if (g->ARM9.CodeRead32(0x023FFFFC + low, false) != 0x55667788) die("a code word is read past the main RAM");
  }
}
void c_abort_value() {   // [review 1] a load the protection unit refuses: the register must not get what was on our stack
  g->CurCPU = 0;
  g->ARM9.CP15Write(0x600, 0x0000003F);   // everything allowed, one page refused
  g->ARM9.CP15Write(0x610, 0x02300000 | 11 << 1 | 1);
  for (u32 id : {0x620u, 0x630u, 0x640u, 0x650u, 0x660u, 0x670u}) g->ARM9.CP15Write(id, 0);
  g->ARM9.CP15Write(0x502, 0x00000003);
  g->ARM9.CP15Write(0x503, 0x00000003);
  g->ARM9.CP15Write(0x100, g->ARM9.CP15Control | 1);
  struct { u32 op; bool thumb; } ops[] = {{0xE5914000, false} /* ldr r4,[r1] */, {0xE4914004, false} /* post */, {0xE5D14000, false} /* ldrb */,
                                          {0xE4D14001, false}, {0xE1014092, false} /* swp r4,r2,[r1] */, {0xE7FE588C, true} /* ldr r4,[r1,r2] */,
                                          {0xE7FE680C, true} /* ldr r4,[r1] */};
  for (const auto& o : ops) {
    put_code(kAt, {o.op, 0xEAFFFFFE});
    jump(0, kAt | (o.thumb ? 1 : 0));
    g->ARM9.R[1] = 0x02300000;
    g->ARM9.R[2] = 0;
    g->ARM9.R[4] = 0;
    slice(16);
    if ((g->ARM9.CPSR & 0x1F) != 0x17) die("the load was not refused");
    if (g->ARM9.R[4]) {
      std::fprintf(stderr, "op %08x: r4 = %08x\n", o.op, g->ARM9.R[4]);
      die("a refused load left a value of ours in a register");
    }
  }
}

// ── recompiler ──
#ifdef JIT_ENABLED
void run_jit(int cpu, u32 a) {
  if (!g_jit) die("BLT2_GUEST_JIT=1 is needed");
  for (int pass = 0; pass < 3; ++pass) {   // the first pass is interpreted while the block is compiled, the next ones run it
    jump(cpu, a);
    for (int i = 0; i < 4; ++i) slice(4000);
  }
}
void c_jit_static_address() {   // a store and a load through a literal address that is not aligned to its size
  static const u32 addrs[] = {0x068A3FFC, 0x0400033C, 0x0400037C, 0x040003BC, 0x068A3FF8, 0x05000FFC, 0x07000FFC, 0x0400106C};
  w9(0x04000248, 0x8080, 2);   // banks H and I as plain memory
  for (u32 a : addrs)
    for (u32 low = 0; low < 4; ++low)
      for (u32 op : {0xE5810000u /* str r0,[r1] */, 0xE1C100B0u /* strh */, 0xE5910000u /* ldr */, 0xE1D100B0u /* ldrh */}) {
        put_code(kAt, {0xE59F100C, 0xE59F000C, op, 0xEAFFFFFE, 0, a | low, 0x5A5A5A5A});
        run_jit(0, kAt);
        check_constants();
      }
}
void c_jit_address_ranges() {   // a block whose code and literals lie in many different 512-byte ranges
  for (int cpu = 0; cpu < 2; ++cpu) {
    const u32 step = 0x1000;
    for (u32 i = 0; i < 40; ++i) {
      const u32 a = kAt + i * step + 0x1F8;   // two loads across a range boundary, then a branch to the next group
      const u32 next = a + step, here = a + 8;
      put_code(a, {0xE59F0000u | 0x400u, 0xE59F1000u | 0x800u, 0xEA000000u | (((next - here - 8) >> 2) & 0xFFFFFF)});
    }
    put_code(kAt + 40 * step + 0x1F8, {0xEAFFFFFE});
    run_jit(cpu, kAt + 0x1F8);
  }
}
void c_jit_call_chain() {   // THUMB calls whose target is the next call
  for (int cpu = 0; cpu < 2; ++cpu) {
    const u32 bl = 0xF800F000u + (2u << 16);   // bl +4 (skips one word)
    std::vector<u32> code;
    for (int i = 0; i < 80; ++i) {
      code.push_back(bl);
      code.push_back(0x46C046C0);
    }
    code.push_back(0xE7FEE7FE);
    put_code(kAt, code);
    run_jit(cpu, kAt | 1);
  }
}
void c_jit_region_end() {   // code that runs off the end of the memory it is in, and branches out of it
  put_code(0x0380FFF0 + 0x7F0000, {0xE1A00000, 0xE1A00000, 0xE1A00000, 0xE1A00000});   // the last words before the I/O area
  run_jit(1, 0x03FFFFF0);
  put_code(0x02FFFFF0, {0xE1A00000, 0xE1A00000, 0xE1A00000, 0xE1A00000});
  g->CurCPU = 0;
  g->MapSharedWRAM(3);   // nothing of the shared RAM on the ARM9 side
  run_jit(0, 0x02FFFFF0);
  put_code(0x02FFFF00, {0xEA000000u | ((0x04000000u - 0x02FFFF08u) >> 2)});
  run_jit(0, 0x02FFFF00);
  put_code(0x02FFFF00, {0x1A000000u | ((0x04000000u - 0x02FFFF08u) >> 2), 0xEAFFFFFE});
  run_jit(1, 0x02FFFF00);
}
void c_jit_literal_elsewhere() {   // a pc-relative load that reaches memory code cannot run from
  g->CurCPU = 0;
  g->ARM9.CP15Write(0x910, 0x02200000 | 0x0A);
  g->ARM9.CP15Write(0x100, g->ARM9.CP15Control | 1u << 16);
  put_code(0x021FFFF0, {0xE59F0008, 0xE59F0008, 0xEAFFFFFE});
  run_jit(0, 0x021FFFF0);
  put_code(0x03FFFFE0, {0xE59F0018, 0xE59F0018, 0xEAFFFFFE});
  run_jit(1, 0x03FFFFE0);
}
void c_jit_block_list() {   // very many blocks that contain the same 512 bytes
  // R: add r0,r0,#4 ; cmp r0,r2 ; bxlo r0 ; b .      and a field of "b R"
  const u32 hub = 0x02200000, field = 0x02000000 + 0x10000, count = 100000;
  put_code(hub, {0xE2800004, 0xE1500002, 0x312FFF10, 0xEAFFFFFE});
  for (u32 i = 0; i < count; ++i) {
    const u32 a = field + i * 4;
    if (a >= hub) break;
    const u32 insn = 0xEA000000u | (((hub - a - 8) >> 2) & 0xFFFFFF);
    std::memcpy(g->MainRAM + (a & 0x3FFFFF), &insn, 4);
  }
  g->ARM9.R[0] = field;
  g->ARM9.R[2] = field + count * 4;
  jump(0, field);
  for (int i = 0; i < 400 && g->ARM9.R[0] < g->ARM9.R[2]; ++i) slice(200000);
  if (g->ARM9.R[0] < g->ARM9.R[2]) die("the field was not walked to its end");
}
void c_jit_block_size() {   // the largest blocks against the room CompileBlock keeps free in the code buffer (arm64: 16 KiB)
#if defined(__aarch64__)
  size_t worst = 0;
  for (u32 op : {0xC8D17FFDu /* ldmgtia r1,{..}^ */, 0xC8C17FFDu /* stmgtia ^ */, 0xC8B15FFDu /* ldm! */, 0xC8A15FFDu /* stm! */, 0xC1B1F0B2u,
                 0xC7B10112u /* ldrgt r0,[r1,r2,lsl r1]! */, 0xC0A10392u /* umull-like */, 0xC1100091u /* swp */}) {
    std::vector<u32> code(40, op);
    code.push_back(0xEAFFFFFE);
    g->ARM9.R[1] = 0x02180000;
    put_code(kAt, code);
    const ptrdiff_t before = g->JIT.JITCompiler.GetCodeOffset();
    g->ARM9.R[1] = 0x02180000;
    jump(0, kAt);
    slice(8);
    const size_t used = size_t(g->JIT.JITCompiler.GetCodeOffset() - before);
    std::fprintf(stderr, "op %08x: %zu bytes, %zu blocks\n", op, used, g->JIT.JitBlocks9.size());
    if (used > worst) worst = used;
    g->JIT.Reset();
  }
  std::fprintf(stderr, "largest: %zu bytes\n", worst);
  if (worst >= 1024 * 16) die("a block can be larger than the room kept for it");
#endif
}
// [review 1] A block that is not in use any more is kept and used again when the same words come back at the same address.
void rewrite(u32 a, const std::vector<u32>& code) {   // the block is retired by the first write, the words come back with the second
  put_code(a, {0xE1A00000});
  put_code(a, code);
}
void c_jit_restore_cpu() {   // the same words at the same address, first for one processor, then for the other one
  for (int first = 0; first < 2; ++first) {
    const u32 at = kAt + u32(first) * 0x1000;
    const std::vector<u32> code = {0xE5810000 /* str r0,[r1] */, 0xE2822001 /* add r2,r2,#1 */, 0xEAFFFFFE};
    put_code(at, code);
    g->ARM9.R[1] = g->ARM7.R[1] = 0x02310000;
    run_jit(first, at);
    g->ARM9.JumpTo(kIdle9);
    g->ARM7.JumpTo(kIdle7);
    slice(200);
    rewrite(at, code);
    const int second = first ^ 1;
    ARM& cpu = second ? static_cast<ARM&>(g->ARM7) : static_cast<ARM&>(g->ARM9);
    for (u32 target : {0x02310000u, 0x00000010u, 0x03800100u}) {
      jump(second, at);
      cpu.R[0] = 0xA5A5C3C3;
      cpu.R[1] = target;
      slice(400);
    }
    auto& map = second ? g->JIT.JitBlocks7 : g->JIT.JitBlocks9;
    auto it = map.find(at);
    if (it == map.end()) die("the second processor has no block");
    if (it->second->Num != second) die("a processor runs a block that was compiled for the other one");
  }
}
void c_jit_restore_state() {   // two words that are a whole block in THUMB state and in ARM state
  const std::vector<u32> code = {0xF80046C0, 0x0000F800, 0xEAFFFFFE, 0xEAFFFFFE};
  put_code(kAt, code);
  g->ARM9.R[14] = kAt + 0x100;   // where the THUMB block goes on
  put_code(kAt + 0x100, {0xE7FEE7FE});
  jump(0, kAt | 1);
  slice(64);
  auto it = g->JIT.JitBlocks9.find(kAt);
  if (it == g->JIT.JitBlocks9.end()) die("no THUMB block");
  const JitBlockEntry thumb = it->second->EntryPoint;
  g->ARM9.JumpTo(kIdle9);
  slice(64);
  rewrite(kAt, code);
  put_code(0x02000000, {0xEAFFFFFE});
  jump(0, kAt);
  g->ARM9.R[0] = 0;
  g->ARM9.CPSR |= 0x40000000;   // Z: the second word is carried out
  slice(8);
  it = g->JIT.JitBlocks9.find(kAt);
  if (it != g->JIT.JitBlocks9.end() && it->second->EntryPoint == thumb) die("a THUMB block runs in ARM state");
}
void c_jit_state_pc() {   // one address started in THUMB state, then in ARM state: the PC stays on a word there
  for (int cpu = 0; cpu < 2; ++cpu) {
    const u32 at = kAt + u32(cpu) * 0x1000;
    put_code(at - 8, {0xEAFFFFFE, 0xEAFFFFFE, 0xE7FEE7FE, 0xEAFFFFFE});
    run_jit(cpu, at | 1);
    jump(cpu, at);
    for (int i = 0; i < 4; ++i) slice(400);
    const ARM& c = cpu ? static_cast<const ARM&>(g->ARM7) : static_cast<const ARM&>(g->ARM9);
    if (!(c.CPSR & 0x20) && (c.R[15] & 3)) die("the PC is between two instructions");
    if ((cpu ? g->JIT.JitBlocks7 : g->JIT.JitBlocks9).count(at - 2)) die("a block starts between two instructions");
  }
}
void c_jit_odd_pc() {   // SWP writes R15 as it is: an odd PC of the ARM9 at a word the ARM7 runs as well
  put_code(kAt, {0xE5810000 /* str r0,[r1] */, 0xE2822001, 0xEAFFFFFE});
  put_code(kAt + 0x1000, {0xE103F092 /* swp pc,r2,[r3] */, 0xEAFFFFFE});
  for (u32 low = 1; low < 4; ++low) {
    put_code(0x02310010, {kAt + 4 + low});
    jump(0, kAt + 0x1000);
    g->ARM9.R[1] = 0x02310000;
    g->ARM9.R[2] = 0;
    g->ARM9.R[3] = 0x02310010;
    slice(40);
    const u32 pc9 = g->ARM9.R[15];
    g->ARM9.Halted = 1;
    g->ARM7.Halted = 0;
    g->CurCPU = 1;
    g->ARM7.JumpTo(kAt);
    g->ARM7.R[1] = 0x00000010;
    slice(400);
    if (!g->JIT.JitBlocks7.count(kAt)) die("the ARM7 runs without a block of its own");
    if (pc9 & 3) die("the ARM9's PC is not on a word");
  }
}
// Code goes on at an address that is in the look-up window but not (or no longer) in code memory.
void c_jit_itcm_off() {   // the ITCM switched off by the code that runs in it
  g->CurCPU = 0;
  g->ARM9.CP15Write(0x911, 0x20);
  g->ARM9.CP15Write(0x100, g->ARM9.CP15Control | 1u << 18);
  for (u32 i = 0; i < 0x400; i += 4) g->ARM9.DataWrite32(0x01FF8000 + i, 0xEAFFFFFE);
  const u32 c[] = {0xEE110F10 /* mrc p15,0,r0,c1,c0,0 */, 0xE3C00701 /* bic r0,r0,#0x40000 */, 0xEE010F10 /* mcr */, 0xEA00003F};
  for (u32 i = 0; i < 4; ++i) g->ARM9.DataWrite32(0x01FF8000 + i * 4, c[i]);
  run_jit(0, 0x01FF8000);
}
void c_jit_itcm_end() {   // an ITCM area smaller than the ITCM: its end lies inside the window
  g->CurCPU = 0;
  g->ARM9.CP15Write(0x911, 0x0A);   // 16 KiB from address 0
  g->ARM9.CP15Write(0x100, g->ARM9.CP15Control | 1u << 18);
  for (u32 a = 0x3FF0; a < 0x4000; a += 4) g->ARM9.DataWrite32(a, 0xE1A00000);
  run_jit(0, 0x3FF0);
}
void c_jit_dtcm_over_code() {   // the DTCM laid over the main RAM code runs in, and a branch to there
  g->CurCPU = 0;
  g->ARM9.CP15Write(0x910, 0x02108000 | 0x0A);
  g->ARM9.CP15Write(0x100, g->ARM9.CP15Control | 1u << 16);
  put_code(kAt, {0xE59F0000 /* ldr r0,[pc] */, 0xE12FFF10 /* bx r0 */, 0x02108100});
  run_jit(0, kAt);
}
constexpr u32 kShared = 0x03008000;   // the start state has its DTCM over 0x03000000
void c_jit_remap_retired() {   // shared RAM: the same address in one half, then in the other; the first block is deleted, then its RAM is written
  const std::vector<u32> one = {0xE2833001, 0xE2833002, 0xEAFFFFFE}, two = {0xE2833003, 0xEAFFFFFE};
  auto fill = [&](const std::vector<u32>& c) {
    g->CurCPU = 0;
    for (size_t i = 0; i < c.size(); ++i) g->ARM9Write32(kShared + u32(i) * 4, c[i]);
  };
  put_code(kAt, {0xEAFFFFFE});
  g->CurCPU = 0;
  g->MapSharedWRAM(1);
  fill(one);
  run_jit(0, kShared);
  run_jit(0, kAt);
  g->CurCPU = 0;
  g->MapSharedWRAM(2);
  fill(two);
  run_jit(0, kShared);
  put_code(kAt + 0x1000, one);   // the same words elsewhere take the kept block out and delete it
  run_jit(0, kAt + 0x1000);
  g->CurCPU = 0;
  g->MapSharedWRAM(1);
  fill(two);
  run_jit(0, kShared);
  g->CurCPU = 0;
  g->MapSharedWRAM(2);
  fill(one);
}
void c_jit_remap_window() {   // shared RAM remapped by the code that runs in it, then a branch to a block that exists already
  std::signal(SIGALRM, [](int) { die("the recompiler does not go on"); });
  alarm(60);
  // mov r1,#0x04000000 ; mov r0,#2 ; strb r0,[r1,#0x247] ; b +0xF0
  const u32 c[] = {0xE3A01301, 0xE3A00002, 0xE5C10247, 0xEA00003B};
  g->CurCPU = 0;
  for (u8 half : {1, 2}) {
    g->MapSharedWRAM(half);
    for (u32 i = 0; i < 0x200; i += 4) g->ARM9Write32(kShared + i, 0xEAFFFFFE);
    for (u32 i = 0; i < 4; ++i) g->ARM9Write32(kShared + i * 4, c[i]);
  }
  run_jit(0, kShared + 0x100);   // compiled in half 2
  put_code(kAt, {0xEAFFFFFE});
  run_jit(0, kAt);
  g->CurCPU = 0;
  g->MapSharedWRAM(1);
  run_jit(0, kShared);
  if (g->ARM9.R[15] != kShared + 0x104) die("the ARM9 is not in the loop");
  alarm(0);
}
#endif

const Case kCases[] = {
    {"wifi_tx_wep", false, c_wifi_tx_wep},
    {"wifi_tx_slot_end", false, c_wifi_tx_slot_end},
    {"wifi_port_mirror", false, c_wifi_port_mirror},
    {"wifi_rx_cursor", false, c_wifi_rx_cursor},
    {"wifi_busy_no_slot", false, c_wifi_busy_no_slot},
    {"wifi_ap_length", false, c_wifi_ap_length},
    {"wifi_reply_length", false, c_wifi_reply_length},
    {"wifi_rx_time", false, c_wifi_rx_time},
    {"clip_vertex_count", false, c_clip_vertex_count},
    {"clip_divider", false, c_clip_divider},
    {"toon_index", false, c_toon_index},
    {"spu_fifo_format", false, c_spu_fifo_format},
    {"spu_capture_format", false, c_spu_capture_format},
    {"capture_wrap", false, c_capture_wrap},
    {"spu_empty_frame", false, c_spu_empty_frame},
    {"frame_never_ends", false, c_frame_never_ends},
    {"state_fields", false, c_state_fields},
    {"state_code", false, c_state_code},
    {"code_word_end", false, c_code_word_end},
    {"abort_value", false, c_abort_value},
#ifdef JIT_ENABLED
    {"jit_static_address", true, c_jit_static_address},
    {"jit_address_ranges", true, c_jit_address_ranges},
    {"jit_call_chain", true, c_jit_call_chain},
    {"jit_region_end", true, c_jit_region_end},
    {"jit_literal_elsewhere", true, c_jit_literal_elsewhere},
    {"jit_block_list", true, c_jit_block_list},
    {"jit_block_size", true, c_jit_block_size},
    {"jit_restore_cpu", true, c_jit_restore_cpu},
    {"jit_restore_state", true, c_jit_restore_state},
    {"jit_state_pc", true, c_jit_state_pc},
    {"jit_odd_pc", true, c_jit_odd_pc},
    {"jit_itcm_off", true, c_jit_itcm_off},
    {"jit_itcm_end", true, c_jit_itcm_end},
    {"jit_dtcm_over_code", true, c_jit_dtcm_over_code},
    {"jit_remap_retired", true, c_jit_remap_retired},
    {"jit_remap_window", true, c_jit_remap_window},
#endif
};

int main(int argc, char** argv) {
  if (argc < 2) {
    for (const Case& c : kCases) std::printf("%s%s\n", c.name, c.jit ? " (recompiler)" : "");
    return 0;
  }
  for (const Case& c : kCases) {
    if (std::strcmp(c.name, argv[1]) != 0) continue;
    if (c.jit) setenv("BLT2_GUEST_JIT", "1", 1);
    make_console();
    to_start();
    c.fn();
    check_constants();
    frames(2);
    check_constants();
    std::printf("PASS %s\n", c.name);
    return 0;
  }
  std::fprintf(stderr, "no such case: %s\n", argv[1]);
  return 2;
}
