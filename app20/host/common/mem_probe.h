// app20/host/common/mem_probe.h -- [3.6 DURUM-CIHAZ] the process memory reader the main programs install for the [perf]
// lines of app/perf_line.h (docs/v36/DURUM-CIHAZ.md §5).
//
// Included by the main programs only (host/desktop/main_desktop.cpp for Mac, Windows, Android and iOS;
// host/switch/main_switch.cpp), never by a session or app translation unit, so the OS headers stay here. The PS4's main
// program installs its own reader (getrusage taken by name from libkernel: no new import).
//
//   macOS / iOS : mach_task_basic_info resident_size / resident_size_max
//   Linux / Android : /proc/self/status VmRSS / VmHWM
//   Windows : the working set and its peak (K32GetProcessMemoryInfo, kernel32)
//   Switch : the malloc heap in use (mallinfo uordblks; the whole heap is reserved at start, so this is the number that
//            moves) and the highest value this reader has seen (read at each [perf] line, not continuously)
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstring>

#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifndef PSAPI_VERSION
#define PSAPI_VERSION 2   // GetProcessMemoryInfo = kernel32's K32GetProcessMemoryInfo (no psapi.dll import)
#endif
#include <psapi.h>
#elif defined(__SWITCH__)
#include <malloc.h>
#include <atomic>
#endif

namespace blt2::host::common {

inline bool mem_read(uint64_t* now_bytes, uint64_t* peak_bytes) {
  *now_bytes = 0;
  *peak_bytes = 0;
#if defined(__APPLE__)
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t n = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &n) != KERN_SUCCESS) return false;
  *now_bytes = info.resident_size;
  *peak_bytes = info.resident_size_max;
  return true;
#elif defined(_WIN32)
  PROCESS_MEMORY_COUNTERS pmc;
  std::memset(&pmc, 0, sizeof pmc);
  pmc.cb = sizeof pmc;
  if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return false;
  *now_bytes = pmc.WorkingSetSize;
  *peak_bytes = pmc.PeakWorkingSetSize;
  return true;
#elif defined(__SWITCH__)
  static std::atomic<uint64_t> seen_max{0};
  const struct mallinfo mi = mallinfo();
  const uint64_t now = static_cast<uint64_t>(mi.uordblks);
  uint64_t m = seen_max.load();
  while (now > m && !seen_max.compare_exchange_weak(m, now)) {
  }
  *now_bytes = now;
  *peak_bytes = now > m ? now : m;
  return true;
#elif defined(__linux__)
  FILE* f = std::fopen("/proc/self/status", "r");
  if (!f) return false;
  char ln[256];
  unsigned long long rss_kb = 0, hwm_kb = 0;
  while (std::fgets(ln, sizeof ln, f)) {
    if (std::strncmp(ln, "VmRSS:", 6) == 0) std::sscanf(ln + 6, "%llu", &rss_kb);
    else if (std::strncmp(ln, "VmHWM:", 6) == 0) std::sscanf(ln + 6, "%llu", &hwm_kb);
  }
  std::fclose(f);
  *now_bytes = rss_kb * 1024ull;
  *peak_bytes = hwm_kb * 1024ull;
  return rss_kb != 0 || hwm_kb != 0;
#else
  return false;
#endif
}

}  // namespace blt2::host::common
