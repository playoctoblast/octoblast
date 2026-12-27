// app20/session/emu_thread_prio.cpp -- see emu_thread_prio.h (V22-PRIO, docs/V22_PRIO.md).
#include "emu_thread_prio.h"

#include <SDL.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <pthread/qos.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#endif

namespace blt2::session::emu_prio {
namespace {

enum class Mode { Sdl, Qos, Rt, Mmcss };

const char* mode_name(Mode m) {
  switch (m) {
    case Mode::Sdl: return "sdl";
    case Mode::Qos: return "qos";
    case Mode::Rt: return "rt";
    case Mode::Mmcss: return "mmcss";
  }
  return "?";
}

Mode default_mode() {
#if defined(__APPLE__)
  return Mode::Qos;
#elif defined(_WIN32)
  return Mode::Mmcss;
#else
  return Mode::Sdl;
#endif
}

Mode pick_mode() {
  const char* e = std::getenv("BLT2_EMU_PRIO");
  if (!e || !*e) return default_mode();
  if (!std::strcmp(e, "sdl")) return Mode::Sdl;
#if defined(__APPLE__)
  if (!std::strcmp(e, "qos")) return Mode::Qos;
#if TARGET_OS_OSX
  if (!std::strcmp(e, "rt")) return Mode::Rt;   // [IOS-OS] a Mac test knob only
#endif
#elif defined(_WIN32)
  if (!std::strcmp(e, "mmcss")) return Mode::Mmcss;
#endif
  return default_mode();
}

struct State {
  bool applied = false;
  Mode mode = Mode::Sdl;
  int sdl_rc = 0;                  // SDL_SetThreadPriority result (0 ok), when it ran
  bool sdl_called = false;
  // macOS
  int qos_rc = -1;                 // pthread_set_qos_class_self_np result
  bool fallback = false;           // QoS clamped / refused -> SDL HIGH (fixed 45) as before
  int rt_kr = -1;                  // thread_policy_set(THREAD_TIME_CONSTRAINT_POLICY) result
  int base_before = -1, base_after = -1;
  uint64_t checks = 0, demoted = 0;   // frame_check samples / samples below the base priority apply() left
  int min_base = 1000;
  uint64_t demote_first = 0, demote_last = 0;   // the check index (~ frames since apply) of the first / last demotion
  int demote_base = -1, demote_cur = -1, demote_policy = -1;   // the first demoted sample
  // Windows
  void* mmcss = nullptr;
  unsigned long task_index = 0, prev_class = 0, mmcss_err = 0;
  bool class_set = false;
} g;

void sdl_high() {
  g.sdl_called = true;
  g.sdl_rc = SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
  if (g.sdl_rc != 0) std::fprintf(stderr, "[sdl] thread priority unchanged: %s\n", SDL_GetError());
}

#if defined(__APPLE__)
#if TARGET_OS_OSX   // [IOS-OS] the Mac-only fall-back value and the real-time knob (iOS uses neither)
constexpr int kFixedHigh = 45;   // what SDL_THREAD_PRIORITY_HIGH gives on macOS (SCHED_RR 45)
#endif

bool thread_pri(int* base, int* cur, int* policy) {
  thread_extended_info_data_t ei;
  mach_msg_type_number_t n = THREAD_EXTENDED_INFO_COUNT;
  if (thread_info(pthread_mach_thread_np(pthread_self()), THREAD_EXTENDED_INFO, (thread_info_t)&ei, &n) != KERN_SUCCESS)
    return false;
  if (base) *base = ei.pth_priority;
  if (cur) *cur = ei.pth_curpri;
  if (policy) *policy = ei.pth_policy;
  return true;
}

#if TARGET_OS_OSX
int time_constraint_on() {
  mach_timebase_info_data_t tb;
  mach_timebase_info(&tb);
  const double ns_to_abs = double(tb.denom) / double(tb.numer);
  const double period_ns = 560190.0 / 33513982.0 * 1e9;   // one DS frame, 16.715 ms
  thread_time_constraint_policy_data_t p;
  p.period = uint32_t(period_ns * ns_to_abs);
  p.computation = uint32_t(5.0e6 * ns_to_abs);             // ~5 ms of CPU per period (emulation p50 on the M1)
  p.constraint = uint32_t(period_ns * ns_to_abs);
  p.preemptible = 1;
  return int(thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                               (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT));
}
#endif
#endif

}  // namespace

void apply() {
  g = State{};
  g.mode = pick_mode();
#if defined(__APPLE__) && TARGET_OS_IOS
  // [IOS-OS] IOS-0 finding D1: the emulation thread ran at the default QoS on the iPad / iPhone (the soft-2D workers inherit
  // nothing: platform_runner.cpp raises them itself). User-interactive, nothing else: no SDL HIGH after it (SDL's pthread
  // priority call would drop the QoS for good, as on macOS) and no real-time policy. A refusal is logged and left as it is.
  thread_pri(&g.base_before, nullptr, nullptr);
  if (g.mode == Mode::Sdl) {   // BLT2_EMU_PRIO=sdl: the measurement knob for the old behaviour
    sdl_high();
  } else {
    g.qos_rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (g.qos_rc != 0) std::fprintf(stderr, "[blt2] emulation thread QoS user-interactive refused (%d): default QoS kept\n", g.qos_rc);
  }
  thread_pri(&g.base_after, nullptr, nullptr);
#elif defined(__APPLE__)
  thread_pri(&g.base_before, nullptr, nullptr);
  if (g.mode == Mode::Sdl) {
    sdl_high();
  } else {
    // SDL HIGH (pthread_setschedparam SCHED_RR 45) would drop the thread's QoS for good, so it is not called here.
    g.qos_rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    int base = -1;
    thread_pri(&base, nullptr, nullptr);
    if (g.qos_rc != 0 || base < kFixedHigh) {
      // no application role (shell / SSH launch, CLI mode: QoS clamped to 31) or a fixed priority from an earlier
      // SDL HIGH in this process (EPERM): keep the old fixed 45, never less than before
      g.fallback = true;
      sdl_high();
    }
    if (g.mode == Mode::Rt) g.rt_kr = time_constraint_on();
  }
  thread_pri(&g.base_after, nullptr, nullptr);
#elif defined(_WIN32)
  sdl_high();   // THREAD_PRIORITY_HIGHEST, as before
  if (g.mode == Mode::Mmcss) {
    HANDLE proc = GetCurrentProcess();
    g.prev_class = GetPriorityClass(proc);
    if (g.prev_class == NORMAL_PRIORITY_CLASS && SetPriorityClass(proc, ABOVE_NORMAL_PRIORITY_CLASS)) g.class_set = true;
    DWORD idx = 0;
    HANDLE h = AvSetMmThreadCharacteristicsW(L"Games", &idx);
    if (h) {
      g.mmcss = h;
      g.task_index = idx;
    } else {
      g.mmcss_err = GetLastError();
      std::fprintf(stderr, "[blt2] MMCSS \"Games\" unavailable (error %lu): thread priority HIGHEST only\n", g.mmcss_err);
    }
  }
#else
  sdl_high();
#endif
  g.applied = true;
}

void revert() {
  if (!g.applied) return;
#if defined(__APPLE__)
  if (g.mode == Mode::Rt && g.rt_kr == KERN_SUCCESS) {
    // the QoS cannot come back once the thread left it (measured: EPERM after THREAD_STANDARD_POLICY, which leaves 31),
    // so the menus get the old fixed 45. pthread_setschedparam refuses a thread under the real-time policy (session_prio
    // test), hence the standard policy first, then SDL HIGH.
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_STANDARD_POLICY, nullptr, 0);
    sdl_high();
  }
#elif defined(_WIN32)
  if (g.mmcss) AvRevertMmThreadCharacteristics(static_cast<HANDLE>(g.mmcss));
  if (g.class_set) SetPriorityClass(GetCurrentProcess(), g.prev_class);
#endif
  g.applied = false;
  g.mmcss = nullptr;
  g.class_set = false;
}

void frame_check() {
#if defined(__APPLE__)
  // every frame: the base priority against the one apply() left (a real-time fail-safe demotion, a policy change by
  // someone else). One thread_info call, ~1 us.
  if (!g.applied || g.base_after < 0) return;
  int base = -1, cur = -1, policy = -1;
  if (!thread_pri(&base, &cur, &policy)) return;
  ++g.checks;
  if (base < g.min_base) g.min_base = base;
  if (base < g.base_after) {
    if (!g.demoted++) {
      g.demote_first = g.checks;
      g.demote_base = base;
      g.demote_cur = cur;
      g.demote_policy = policy;
    }
    g.demote_last = g.checks;
  }
#endif
}

std::string json() {
  char b[768];
  int base = -1, cur = -1, policy = -1;
#if defined(__APPLE__)
  thread_pri(&base, &cur, &policy);
#endif
  std::snprintf(b, sizeof b,
                "{\"mode\":\"%s\",\"applied\":%s,\"sdl_called\":%s,\"sdl_rc\":%d,\"qos_rc\":%d,\"fallback\":%s,"
                "\"rt_kr\":%d,\"base_before\":%d,\"base_after\":%d,\"base\":%d,\"cur\":%d,\"policy\":%d,"
                "\"checks\":%llu,\"dropped\":%llu,\"min_base\":%d,\"drop_first\":%llu,\"drop_last\":%llu,"
                "\"drop_sample\":[%d,%d,%d],"
                "\"mmcss\":%s,\"mmcss_task_index\":%lu,\"mmcss_err\":%lu,\"class_set\":%s,\"prev_class\":%lu}",
                mode_name(g.mode), g.applied ? "true" : "false", g.sdl_called ? "true" : "false", g.sdl_rc, g.qos_rc,
                g.fallback ? "true" : "false", g.rt_kr, g.base_before, g.base_after, base, cur, policy,
                (unsigned long long)g.checks, (unsigned long long)g.demoted, g.min_base == 1000 ? -1 : g.min_base,
                (unsigned long long)g.demote_first, (unsigned long long)g.demote_last, g.demote_base, g.demote_cur,
                g.demote_policy,
                g.mmcss ? "true" : "false", g.task_index, g.mmcss_err, g.class_set ? "true" : "false", g.prev_class);
  return b;
}

}  // namespace blt2::session::emu_prio
