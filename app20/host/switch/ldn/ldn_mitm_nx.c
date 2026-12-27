// app20/host/switch/ldn/ldn_mitm_nx.c -- [v3.1 LDN-5] item (7): is ldn_mitm installed? The LDN spike's detection
// (switch20/tools/ldn_spike/source/ldn_ctl.c, console-proven S0 on HOS 20.4 / 23.0: "ldn_mitm: yok"), in C like libnx's
// dispatch macros (as audin_client.c). Switch only.
#include <stdbool.h>
#include <sys/stat.h>
#include <switch.h>

static bool file_exists(const char* p) {
  struct stat st;
  return stat(p, &st) == 0;
}

// Atmosphère's sm extensions (AtmosphereHasService 65100, AtmosphereHasMitm 65004), TIPC on 12.0.0+ as libstratosphere
// calls them; only on Atmosphère. A refused command only returns an error Result (spike L1: not proven on a console).
static Result ams_sm_has(u32 cmd, const char* name, bool* out) {
  SmServiceName n = smEncodeName(name);
  u8 v = 0;
  Result rc;
  if (hosversionAtLeast(12, 0, 0))
    rc = tipcDispatchInOut(smGetServiceSessionTipc(), cmd, n, v);
  else
    rc = serviceDispatchInOut(smGetServiceSession(), cmd, n, v);
  *out = R_SUCCEEDED(rc) && v != 0;
  return rc;
}

// bit 0: exefs.nsp, bit 1: boot2.flag, bit 2: sm has "ldnmitm", bit 3: sm has a mitm on "ldn:u"; *rc_svc / *rc_mitm the
// Results of the sm queries (0 when not asked)
unsigned blt2_ldn_mitm_probe(unsigned* rc_svc, unsigned* rc_mitm) {
  unsigned bits = 0;
  if (file_exists("sdmc:/atmosphere/contents/4200000000000010/exefs.nsp")) bits |= 1u;
  if (file_exists("sdmc:/atmosphere/contents/4200000000000010/flags/boot2.flag")) bits |= 2u;
  *rc_svc = *rc_mitm = 0;
  if (hosversionIsAtmosphere()) {
    bool svc = false, mitm = false;
    *rc_svc = ams_sm_has(65100, "ldnmitm", &svc);
    *rc_mitm = ams_sm_has(65004, "ldn:u", &mitm);
    if (svc) bits |= 4u;
    if (mitm) bits |= 8u;
  }
  return bits;
}
