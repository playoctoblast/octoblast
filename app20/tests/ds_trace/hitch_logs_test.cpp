// app20/tests/ds_trace/hitch_logs_test.cpp -- [3.6 H-IZ-GUNLUK, W2-6] the hitch log's H line carries logs= (the time the previous frame
// spent writing the logs) and the summary max_logs_us; every earlier key keeps its place (the readers parse key=value pairs and
// the line starts as before). Synthetic frames through session/frame_logs.cpp; no emulator.
#include "session/frame_logs.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <unistd.h>

// frame_logs.cpp reads guest RAM for the per-frame log's probes; none are configured here
extern "C++" bool bus_debug_copy(int, uint32_t, uint8_t*, uint32_t) { return false; }

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::vector<std::string> lines(const std::string& p) {
  std::vector<std::string> out;
  std::ifstream f(p);
  for (std::string l; std::getline(f, l);) out.push_back(l);
  return out;
}

int main() {
  const std::string dir = std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp";
  const std::string hp = dir + "/hitch_logs_test_" + std::to_string(::getpid()) + ".hitch";
  const std::string fp = dir + "/hitch_logs_test_" + std::to_string(::getpid()) + ".frames";
  ::setenv("NDS_HITCH_LOG", hp.c_str(), 1);
  ::setenv("NDS_FRAME_LOG", fp.c_str(), 1);
  Blt2HitchWait w;
  w.valid = true;
  w.wait_s = 0.0;
  uint64_t t = 1000000;
  blt2_hitch_note(0, 1, t, 9000, 1000, 2000, w, 0, 3, 100);   // the first frame only starts the interval
  blt2_frame_log_write(0, 1, 1, t, 9000, 2000);
  t += 40000;                                                  // 40 ms: over budget
  blt2_hitch_note(0, 2, t, 9000, 1000, 2000, w, 0, 3, 100);
  blt2_frame_log_write(0, 2, 2, t, 9000, 2000);
  t += 40000;
  blt2_hitch_note(0, 3, t, 9000, 1000, 2000, w, 0, 3, 100);
  blt2_hitch_summary();
  const auto v = lines(hp);
  int hs = 0;
  std::vector<std::string> h;
  for (const auto& l : v) {
    if (l.rfind("H ", 0) == 0) h.push_back(l);
    if (l.rfind("# hitch summary", 0) == 0) ++hs;
  }
  CHECK(!v.empty() && v[0].rfind("# hitch_log v1", 0) == 0);
  CHECK(h.size() == 2);
  CHECK(hs == 1);
  if (h.size() == 2) {
    for (const auto& l : h) {
      // the old keys in the old order, then logs= last
      const size_t a = l.find(" int="), b = l.find(" busy="), c = l.find(" loop="), d = l.find(" logs=");
      CHECK(a != std::string::npos && b != std::string::npos && c != std::string::npos && d != std::string::npos);
      CHECK(a < b && b < c && c < d);
      CHECK(l.find(" ", d + 1) == std::string::npos);   // logs= is the last field
      CHECK(std::strtoull(l.c_str() + d + 6, nullptr, 10) < 1000000ull);   // a number of microseconds
    }
    // the first H line (frame 2) carries the write time of frame 1's per-frame log line: a number (maybe 0 on a very fast
    // disk), not a fixed value. The summary's max_logs_us is at least every H line's logs= (it covers every frame).
    unsigned long long mx = 0;
    for (const auto& l : h) mx = std::max<unsigned long long>(mx, std::strtoull(l.c_str() + l.find(" logs=") + 6, nullptr, 10));
    const size_t m = v.back().find("max_logs_us=");
    CHECK(m != std::string::npos && std::strtoull(v.back().c_str() + m + 12, nullptr, 10) >= mx);
  }
  CHECK(v.back().find("max_logs_us=") != std::string::npos && v.back().find("tied=") != std::string::npos);
  ::unlink(hp.c_str());
  ::unlink(fp.c_str());
  std::printf("hitch_logs_test: %d passed, %d failed\n", g_pass, g_fail);
  return g_fail ? 1 : 0;
}
