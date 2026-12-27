// app20/host/switch/xbrz_tune.cpp -- see xbrz_tune.h ([v3.1 XBRZDEF]).
#include "xbrz_tune.h"

#include "sw2d_perf.h"   // name_has_token

namespace blt2::switch_host::xbrz_tune {

Tune from_nro(const char* nro_path) {
  auto has = [nro_path](const char* t) { return perf::name_has_token(nro_path, t); };
  Tune t;
  t.xbrz31 = has("xbrz31");
  const bool all = has("xbrzall");
  t.lut = (!t.xbrz31 && kDefaultLut) || all || has("xbrzlut");
  t.sync = (!t.xbrz31 && kDefaultSync) || all || has("xbrzsync");
  t.fuse = all || has("xbrzfuse");
  // [v3.1 CILA2-SW] ruling 146: sync is HQx's default; hqx31 = the 3.1 passes; hqxsync alone is a no-op, on hqx31 an add
  t.hqx31 = has("hqx31");
  t.hqxsync_token = has("hqxsync");
  t.hqx_sync = (!t.hqx31 && kDefaultHqxSync) || t.hqxsync_token;
  return t;
}

std::string describe(const Tune& t) {
  std::string x;
  if (t.lut) x += " lut";
  if (t.fuse) x += " fuse";
  if (t.sync) x += " sync";
  const bool is_default = !t.xbrz31 && t.lut == kDefaultLut && t.sync == kDefaultSync && !t.fuse;
  std::string s = "xBRZ" + (x.empty() ? std::string(" 3.1") : x);
  s += is_default ? " (default)" : (t.xbrz31 ? " (xbrz31" + std::string(x.empty() ? ")" : " + tokens)") : " (tokens)");
  if (!t.hqx31) s += t.hqx_sync == kDefaultHqxSync ? (t.hqx_sync ? ", HQx sync (default)" : ", HQx 3.1 (default)")
                                                     : (t.hqx_sync ? ", HQx sync (hqxsync)" : ", HQx 3.1");
  else s += t.hqx_sync ? ", HQx sync (hqx31 + hqxsync)" : ", HQx 3.1 (hqx31)";
  return s;
}

}  // namespace blt2::switch_host::xbrz_tune
