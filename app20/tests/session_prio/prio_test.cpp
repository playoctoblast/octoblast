// app20/tests/session_prio/prio_test.cpp -- session/emu_thread_prio.cpp on this machine (V22-PRIO, docs/V22_PRIO.md).
// Each case runs on a fresh thread (a thread that once had a fixed priority can never take a QoS class again).
//   macOS: the default never leaves the thread below the old fixed 45 (a shell launch has no application role: the QoS
//          is clamped and the fallback keeps SDL HIGH); rt gives the real-time band (97) and reverts to 45; sdl = 45.
//   Windows: the default puts the process at ABOVE_NORMAL and the thread into MMCSS "Games"; revert undoes both.
//   others: SDL HIGH, as before.
#include "session/emu_thread_prio.h"

#include <SDL.h>   // Windows: SDL2main supplies the entry point and calls this main (SDL_main)

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#if defined(__APPLE__)
#include <sys/resource.h>   // [CILA-TOOLS INT-2] getpriority: the process nice value moves the scheduler base priority
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace prio = blt2::session::emu_prio;

namespace {

int failures = 0;

void check(const char* what, bool ok, const std::string& detail) {
  std::printf("%s  %s  %s\n", ok ? "ok  " : "FAIL", what, detail.c_str());
  if (!ok) ++failures;
}

long field(const std::string& j, const char* key) {
  const std::string k = std::string("\"") + key + "\":";
  const size_t at = j.find(k);
  if (at == std::string::npos) return -9999;
  const char* p = j.c_str() + at + k.size();
  if (!std::strncmp(p, "true", 4)) return 1;
  if (!std::strncmp(p, "false", 5)) return 0;
  return std::strtol(p, nullptr, 10);
}

std::string mode_of(const std::string& j) {
  const size_t at = j.find("\"mode\":\"");
  return at == std::string::npos ? "" : j.substr(at + 8, j.find('"', at + 8) - at - 8);
}

void set_mode(const char* m) {
#ifdef _WIN32
  _putenv_s("BLT2_EMU_PRIO", m);
#else
  if (*m) setenv("BLT2_EMU_PRIO", m, 1);
  else unsetenv("BLT2_EMU_PRIO");
#endif
}

template <class F>
void on_fresh_thread(F f) {
  std::thread t(f);
  t.join();
}

}  // namespace

int main(int, char**) {
#if defined(__APPLE__)
  // the old SDL HIGH first: fixed 45, or less when the whole process runs under a QoS clamp (taskpolicy -c utility,
  // as the agents' CPU protocol runs tests): the other cases are judged against that ceiling
  static long fixed_high = -1;
  // [CILA-TOOLS INT-2] the CPU protocol runs tests under `nice -n 10`: nice lowers the timeshare base priority by the nice
  // value (45 -> 35; floor 31), so the old SDL HIGH reads 45 - nice there. That is the same fixed priority, not a regression.
  errno = 0;
  const int nice_now = getpriority(PRIO_PROCESS, 0);
  long nice_high = 45 - (nice_now > 0 ? nice_now : 0);
  if (nice_high < 31) nice_high = 31;   // the timeshare band floors at 31 (seen at nice 19)
  on_fresh_thread([nice_high] {
    set_mode("sdl");
    prio::apply();
    const std::string j = prio::json();
    fixed_high = field(j, "base_after");
    check("macOS sdl: SDL HIGH = fixed 45 (the pre-2.2 behaviour; 45 - nice under `nice`; less only under a process QoS clamp)",
          mode_of(j) == "sdl" && (fixed_high == 45 || fixed_high == nice_high || (fixed_high > 0 && fixed_high < 31)), j);
    prio::revert();
  });
  on_fresh_thread([] {
    set_mode("");
    prio::apply();
    const std::string j = prio::json();
    check("macOS default: mode qos", mode_of(j) == "qos", j);
    check("macOS default: never below the old SDL HIGH", field(j, "base_after") >= fixed_high, j);
    prio::revert();
  });
  on_fresh_thread([] {
    set_mode("rt");
    prio::apply();
    prio::frame_check();
    const std::string j = prio::json();
    check("macOS rt: time constraint set (kr 0), real-time band 97", field(j, "rt_kr") == 0 && field(j, "base_after") == 97, j);
    check("macOS rt: frame_check sees no drop", field(j, "checks") == 1 && field(j, "dropped") == 0, j);
    prio::revert();
    const std::string r = prio::json();
    check("macOS rt: revert -> the old SDL HIGH", field(r, "base") == fixed_high, r);
  });
#elif defined(_WIN32)
  on_fresh_thread([] {
    set_mode("");
    prio::apply();
    const std::string j = prio::json();
    const DWORD cls = GetPriorityClass(GetCurrentProcess());
    check("Windows default: mode mmcss", mode_of(j) == "mmcss", j);
    check("Windows default: process ABOVE_NORMAL", cls == ABOVE_NORMAL_PRIORITY_CLASS, j + " class=" + std::to_string(cls));
    check("Windows default: thread in MMCSS Games", field(j, "mmcss") == 1, j);
    prio::revert();
    const DWORD back = GetPriorityClass(GetCurrentProcess());
    check("Windows revert: process class back to NORMAL", back == NORMAL_PRIORITY_CLASS, std::to_string(back));
  });
  on_fresh_thread([] {
    set_mode("sdl");
    prio::apply();
    const std::string j = prio::json();
    check("Windows sdl: no class change, no MMCSS", field(j, "class_set") == 0 && field(j, "mmcss") == 0, j);
    prio::revert();
  });
#else
  on_fresh_thread([] {
    set_mode("");
    prio::apply();
    const std::string j = prio::json();
    check("default: SDL HIGH as before", mode_of(j) == "sdl" && field(j, "sdl_called") == 1, j);
    prio::revert();
  });
#endif
  std::printf("session_prio: %s\n", failures ? "FAILED" : "OK");
  return failures ? 1 : 0;
}
