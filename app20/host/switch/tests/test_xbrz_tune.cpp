// app20/host/switch/tests/test_xbrz_tune.cpp -- [v3.1 XBRZDEF] (docs/v31/w1_XBRZDEF.md): the Switch's display-filter pass
// tune from the NRO name (xbrz_tune.h): the default (xBRZ lut + sync, HQx sync since ruling 146), xbrz31, hqx31, the add
// tokens, hqxsync, whole words only, and the boot line's text.
#include "xbrz_tune.h"

#include <cstdio>
#include <string>

namespace {

int g_fail = 0;
#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
      ++g_fail;                                                              \
    }                                                                        \
  } while (0)

namespace xt = blt2::switch_host::xbrz_tune;

bool is(const xt::Tune& t, bool lut, bool fuse, bool sync, bool hqx_sync) {
  return t.lut == lut && t.fuse == fuse && t.sync == sync && t.hqx_sync == hqx_sync;
}

}  // namespace

int main() {
  // the build default is lut + sync (KONSOL-XBRZ); [v3.1 CILA2-SW] HQx sync too (ruling 146)
  CHECK(xt::kDefaultLut && xt::kDefaultSync && xt::kDefaultHqxSync);
  // no tokens (a release NRO, or no argv[0]): xBRZ lut + sync, HQx sync
  CHECK(is(xt::from_nro(nullptr), true, false, true, true));
  CHECK(is(xt::from_nro("sdmc:/switch/octoblast/octoblast.nro"), true, false, true, true));
  CHECK(is(xt::from_nro("sdmc:/switch/octoblast_test/octoblast_test_xd_perf.nro"), true, false, true, true));
  CHECK(xt::describe(xt::from_nro(nullptr)) == "xBRZ lut sync (default), HQx sync (default)");
  // xbrz31: the 3.1 xBRZ passes (HQx keeps its default)
  const xt::Tune t31 = xt::from_nro("sdmc:/switch/octoblast_test/octoblast_test_xd_xbrz31_perf.nro");
  CHECK(is(t31, false, false, false, true) && t31.xbrz31 && !t31.hqx31);
  CHECK(xt::describe(t31) == "xBRZ 3.1 (xbrz31), HQx sync (default)");
  // xbrz31 + one candidate (XBRZPERF's single-candidate A/B)
  CHECK(is(xt::from_nro("x_xbrz31_xbrzlut.nro"), true, false, false, true));
  CHECK(is(xt::from_nro("x_xbrz31_xbrzsync.nro"), false, false, true, true));
  CHECK(xt::describe(xt::from_nro("x_xbrz31_xbrzsync.nro")) == "xBRZ sync (xbrz31 + tokens), HQx sync (default)");
  // the fused pass stays a test token, on top of the default or of xbrz31
  CHECK(is(xt::from_nro("x_xbrzfuse.nro"), true, true, true, true));
  CHECK(is(xt::from_nro("x_xbrz31_xbrzfuse.nro"), false, true, false, true));
  CHECK(xt::describe(xt::from_nro("x_xbrzfuse.nro")) == "xBRZ lut fuse sync (tokens), HQx sync (default)");
  CHECK(is(xt::from_nro("x_xbrz31_xbrzall.nro"), true, true, true, true));
  // [v3.1 CILA2-SW] hqx31: the 3.1 HQx passes (the way back), xBRZ unchanged
  const xt::Tune h31 = xt::from_nro("octoblast_test_xd_hqx31_perf.nro");
  CHECK(is(h31, true, false, true, false) && h31.hqx31 && !h31.xbrz31);
  CHECK(xt::describe(h31) == "xBRZ lut sync (default), HQx 3.1 (hqx31)");
  CHECK(is(xt::from_nro("x_xbrz31_hqx31.nro"), false, false, false, false));
  CHECK(xt::describe(xt::from_nro("x_xbrz31_hqx31.nro")) == "xBRZ 3.1 (xbrz31), HQx 3.1 (hqx31)");
  // hqxsync is still accepted: alone it is the default (no change), on hqx31 it adds sync back
  CHECK(is(xt::from_nro("octoblast_test_xd_hqxsync_perf.nro"), true, false, true, true));
  CHECK(xt::describe(xt::from_nro("octoblast_test_xd_hqxsync.nro")) == "xBRZ lut sync (default), HQx sync (default)");
  CHECK(is(xt::from_nro("x_xbrz31_hqxsync.nro"), false, false, false, true));
  CHECK(is(xt::from_nro("x_hqx31_hqxsync.nro"), true, false, true, true));
  CHECK(xt::describe(xt::from_nro("x_hqx31_hqxsync.nro")) == "xBRZ lut sync (default), HQx sync (hqx31 + hqxsync)");
  // whole words only: "xbrz" (the up-probe's taps token), "xbrz3", "xbrz311", "hqxsyncx", "hqx3", "hqx311", "hqx" change nothing
  CHECK(is(xt::from_nro("x_xbrz_up2x.nro"), true, false, true, true));
  CHECK(is(xt::from_nro("x_xbrz3_xbrz311.nro"), true, false, true, true));
  CHECK(is(xt::from_nro("x_hqxsyncx.nro"), true, false, true, true));
  CHECK(is(xt::from_nro("x_hqx3_hqx311_hqx.nro"), true, false, true, true));
  // the folder's name is not the file's ("xbrz31" / "hqx31" in a directory change nothing)
  CHECK(is(xt::from_nro("sdmc:/switch/xbrz31/octoblast.nro"), true, false, true, true));
  CHECK(is(xt::from_nro("sdmc:/switch/hqx31/octoblast.nro"), true, false, true, true));
  if (g_fail == 0) std::printf("test_xbrz_tune: OK\n");
  return g_fail == 0 ? 0 : 1;
}
