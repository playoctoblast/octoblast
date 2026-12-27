// app20/app/perf_line.h -- [3.6 DURUM-CIHAZ] one grep-able log line per costly state event, with the process memory
// (docs/v36/DURUM-CIHAZ.md §5; rows H-284, H-295, H-318, H-319, risks R5 / R9b).
//
// Every package writes stderr to its log file (desktop, Android and iOS: <data>/logs/app20.log through app_log; the Switch
// and the PS4: <data>/app20.log), so one `grep '^\[perf\]' app20.log` gives the device numbers of a trial:
//
//   [perf] durum_capture point=J key=5/14019 emu_ms=3.1 work_ms=14.2 bytes=81234 kind=delta rss_mb=412.5 peak_mb=455.0
//   [perf] durum_open point=J key=5/14019 open_ms=21.0 bytes=81234 rss_mb=... peak_mb=...
//   [perf] durum_load key=5/14019 load_ms=17.2 total_ms=31.0 refed=3 engine=jit rss_mb=... peak_mb=...
//   [perf] replay_point n=7 key=5/14020 encode_ms=40.3 delta_bytes=23456 base=prev rss_mb=... peak_mb=...
//
// rss_mb / peak_mb: the process's resident memory now and its peak, in MiB, from the reader the main program installed
// (host/common/mem_probe.h: macOS / iOS task info, Linux / Android /proc, Windows working set, the Switch's malloc heap;
// the PS4's main program its own). "?" = this platform has no reader (tests, a host that installed none). The reader runs
// on the thread that logs (a worker, or the emulation thread once per load), never per frame.
//
// Header only and std only (no OS header here: the session and app translation units that log stay free of windows.h and
// the like); the one reader slot is a function-local static of an inline function, one per program.
#pragma once

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>

namespace blt2::perf {

// The process's resident bytes now and its peak; false = unknown. Either output may be left 0 = unknown.
using MemReader = bool (*)(uint64_t* now_bytes, uint64_t* peak_bytes);

inline std::atomic<MemReader>& mem_reader_slot() {
  static std::atomic<MemReader> r{nullptr};
  return r;
}

// The main program installs its reader once at start (any thread may log afterwards).
inline void set_mem_reader(MemReader r) { mem_reader_slot().store(r); }

// "rss_mb=412.5 peak_mb=455.0" (or "?" for an unknown value) into `out`.
inline void mem_fields(char* out, size_t n) {
  uint64_t now = 0, peak = 0;
  const MemReader r = mem_reader_slot().load();
  const bool ok = r != nullptr && r(&now, &peak);
  char a[32] = "?", b[32] = "?";
  if (ok && now) std::snprintf(a, sizeof a, "%.1f", double(now) / 1048576.0);
  if (ok && peak) std::snprintf(b, sizeof b, "%.1f", double(peak) / 1048576.0);
  std::snprintf(out, n, "rss_mb=%s peak_mb=%s", a, b);
}

// One line: "[perf] <event> <fields> rss_mb=... peak_mb=...". `fields` is printf-style (space-separated key=value).
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
inline void line(const char* event, const char* fields, ...) {
  char f[384];
  va_list ap;
  va_start(ap, fields);
  std::vsnprintf(f, sizeof f, fields, ap);
  va_end(ap);
  char m[96];
  mem_fields(m, sizeof m);
  std::fprintf(stderr, "[perf] %s %s %s\n", event, f, m);
}

}  // namespace blt2::perf
