// app20/host/switch/xbrz_tune.h -- [v3.1 XBRZDEF] (docs/v31/w1_XBRZDEF.md): which display-filter passes the Switch runs,
// from the build default and the NRO name tokens. Pure, host-tested (tests/test_xbrz_tune.cpp); main_switch.cpp copies the
// result into present::FilterTune (present/filter_chain.h). host/switch only: no room identity input (the passes give the
// same pixels either way; present_tests --gl checks every combination against xbrz_cpu, hqx_cpu and the 3.1 passes).
//
// Why: the 9 Nov 2026 console run (ACIK_ISLER KONSOL-XBRZ; evidence docs/evidence/console31b_20261109/xbrzperf/): the 3.1
// xBRZ passes were refused by the filter check at every GPU clock in the hand (19 / 30 / 30 FPS at 307 / 768 / 921.6 MHz:
// the k-times scaler alone costs 16.2 ms at 768 MHz, glFinish brackets); XBRZPERF's (a) "lut" passed, (c) "sync" alone was
// refused, and lut + sync ("ac") passed at 60.00 FPS with a GPU span of ~4.3 ms against 12.3 ms, and played 1-minute
// battles with 2.5 % (hand) / 1.9 % (docked, 0 underruns) of match frames over 16.7 ms, against 21.3 % / 19.7 % for lut
// alone and 25.5 % for HQx. So lut + sync is the default xBRZ path, in the hand and docked (the GPU clocks of ruling 127).
//
// [v3.1 CILA2-SW] ruling 146 (console session 31e, 10 Nov 2026, docs/evidence/console31e_20261110/NOTES.md): HQx sync is
// the HQx default too: frames over the vsync 19.3 % -> 1.6 % in the hand and 20.0 % -> 1.9 % docked, 0 underruns,
// identical pixels (XBRZDEF present_tests). The desktop does not change (its present::FilterTune defaults stay off).
//
// Tokens (whole words of the NRO file name, perf::name_has_token):
//   (none)      xBRZ: lut + sync. HQx: sync (ruling 146).
//   xbrz31      xBRZ: the 3.1 passes (lut and sync off): the A/B and the way back. The add tokens below still apply.
//   xbrzlut / xbrzsync / xbrzfuse   add that xBRZ candidate (on top of the default or of xbrz31); xbrzall = the three.
//               xbrzfuse is a test token (on the M1 ~8x slower than passes 1 + 2; never a default).
//   hqx31       HQx: the 3.1 passes (sync off): the way back and the A/B.
//   hqxsync     HQx with sync (fixed framebuffers + the early off-screen passes, FilterChain::prepare): the default now,
//               so alone it changes nothing (still accepted: older TEST NRO names); with hqx31 it adds sync back.
#pragma once

#include <string>

namespace blt2::switch_host::xbrz_tune {

// the build default of the xBRZ path (KONSOL-XBRZ): a constant, not a CMake option (a cached option in a reused build
// directory would keep an old value: XBRZPERF's XR-CACHE)
inline constexpr bool kDefaultLut = true;
inline constexpr bool kDefaultSync = true;
inline constexpr bool kDefaultHqxSync = true;   // [v3.1 CILA2-SW] ruling 146

struct Tune {
  bool lut = false;        // xBRZ (a): the table scaler
  bool fuse = false;       // xBRZ (b): passes 1 + 2 fused (test only)
  bool sync = false;       // xBRZ (c): fixed framebuffers + prepare()
  bool hqx_sync = false;   // HQx (c): the same for HQx (the default since ruling 146)
  bool xbrz31 = false;     // the token xbrz31 was given (for the log)
  bool hqx31 = false;      // the token hqx31 was given (for the log)
  bool hqxsync_token = false;   // the token hqxsync was given (for the log)
};

// the tune for this NRO (nro_path = argv[0]; nullptr = no tokens: the default)
Tune from_nro(const char* nro_path);
// for the boot line: "xBRZ lut sync (default), HQx sync (default)" / "xBRZ 3.1 (xbrz31), HQx 3.1 (hqx31)" ...
std::string describe(const Tune& t);

}  // namespace blt2::switch_host::xbrz_tune
