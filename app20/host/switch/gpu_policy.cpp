// app20/host/switch/gpu_policy.cpp -- see gpu_policy.h ([v3.1 GPU]: the GPU clock while HQx or xBRZ is on screen).
#include "gpu_policy.h"

#include <cstdio>

#include "clock_hold.h"   // kGpuMaxHz
#include "sw2d_perf.h"    // name_has_token

namespace blt2::switch_host::gpu {

Knob knob(bool build_default_on, const char* nro_path) {
  if (perf::name_has_token(nro_path, "nogpu")) return Knob::Off;
  if (perf::name_has_token(nro_path, "gpu768")) return Knob::Boost768;
  if (perf::name_has_token(nro_path, "gpu921")) return Knob::Test921;
  return build_default_on ? Knob::Boost768 : Knob::Off;
}

const char* to_string(Knob k) {
  switch (k) {
    case Knob::Boost768: return "gpu768";
    case Knob::Test921: return "gpu921 (test)";
    case Knob::Off: break;
  }
  return "off";
}

uint32_t knob_hz(Knob k) {
  switch (k) {
    case Knob::Boost768: return kBoostHz;
    case Knob::Test921: return kTestHz;
    case Knob::Off: break;
  }
  return 0;
}

namespace {
bool gpu_bound_filter(DisplayFilter f) { return f == DisplayFilter::Hqx || f == DisplayFilter::Xbrz; }
}  // namespace

bool dock_boost(const char* nro_path) {
  return !perf::name_has_token(nro_path, "nogpu") && perf::name_has_token(nro_path, "gpu921dock");
}

uint32_t choose_hz(const Inputs& in) {
  if (in.docked && in.dock921 && in.in_game && gpu_bound_filter(in.filter)) {   // [v3.1 XBRZPERF] the docked TEST boost
    return kDockTestHz > kGpuMaxHz ? kGpuMaxHz : kDockTestHz;
  }
  if (in.knob == Knob::Off || in.docked || !in.in_game || !gpu_bound_filter(in.filter)) return 0;
  const uint32_t hz = knob_hz(in.knob);
  return hz > kGpuMaxHz ? kGpuMaxHz : hz;
}

const char* reason(const Inputs& in) {
  if (in.docked && in.dock921) {   // [v3.1 XBRZPERF]
    if (!gpu_bound_filter(in.filter)) return "Standart/CRT (the system's GPU clock)";
    if (!in.in_game) return "not in game (the system's GPU clock)";
    return "HQx/xBRZ docked, gpu921dock TEST";
  }
  if (in.knob == Knob::Off) return "boost off (the system's GPU clock)";
  if (in.docked) return "docked (the system's docked GPU clock)";
  if (!gpu_bound_filter(in.filter)) return "Standart/CRT (the system's GPU clock)";
  if (!in.in_game) return "not in game (the system's GPU clock)";
  return in.knob == Knob::Test921 ? "HQx/xBRZ in the hand, gpu921 TEST" : "HQx/xBRZ in the hand";
}

uint32_t check_hz(Knob k, DisplayFilter f, bool docked, bool dock921) {
  Inputs in;
  in.knob = k;
  in.docked = docked;
  in.filter = f;
  in.in_game = true;
  in.dock921 = dock921;
  return choose_hz(in);
}

std::string mhz(uint32_t hz) {
  char b[16];
  if (hz == 0u) {
    std::snprintf(b, sizeof b, "?");
  } else if (hz % 1000000u == 0u) {
    std::snprintf(b, sizeof b, "%u", hz / 1000000u);
  } else {
    std::snprintf(b, sizeof b, "%u.%u", hz / 1000000u, (hz / 100000u) % 10u);
  }
  return b;
}

}  // namespace blt2::switch_host::gpu
