// app20/host/switch/tests/test_cila_swnet.cpp -- [3.5 CILA-SWNET] the small rules of host_small.h and the wiring of them in
// main_switch.cpp (read as text: main_switch.cpp does not link on the desk).
#include "host_small.h"

#include <cstdio>
#include <fstream>
#include <iterator>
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

using namespace blt2::switch_host::small;

// W9 V2: a '-' hold counts only on the screen kind where it was pressed
void chord_origin() {
  CHECK(chord_counts(ChordWhere::Match, ChordWhere::Match));
  CHECK(chord_counts(ChordWhere::Home, ChordWhere::Home));
  CHECK(!chord_counts(ChordWhere::Match, ChordWhere::Home));   // the match ended under a held '-': no quit card by itself
  CHECK(!chord_counts(ChordWhere::Home, ChordWhere::Match));   // a solo game started under a held '-': no Tab menu by itself
  CHECK(!chord_counts(ChordWhere::Other, ChordWhere::Other));
  CHECK(!chord_counts(ChordWhere::Match, ChordWhere::Other));
}

// W9 V3: a pad that cannot be opened is tried again later and later, and logged on the first failure and every tenth
void pad_retry() {
  PadOpenRetry r;
  CHECK(r.may_try(7, 100.0));                  // never failed: try
  CHECK(r.failed(7, 100.0));                   // the first failure is logged
  CHECK(!r.may_try(7, 101.9));                 // 2 s wait
  CHECK(r.may_try(7, 102.0));
  CHECK(!r.failed(7, 102.0));                  // 2nd: not logged; next wait 4 s
  CHECK(!r.may_try(7, 105.9) && r.may_try(7, 106.0));
  CHECK(!r.failed(7, 106.0));                  // 3rd: 8 s
  CHECK(!r.may_try(7, 113.9) && r.may_try(7, 114.0));
  double t = 114.0;
  int logged = 0;
  for (int i = 4; i <= 30; ++i) {
    CHECK(r.may_try(7, t));
    if (r.failed(7, t)) ++logged;
    if (i >= 5) CHECK(!r.may_try(7, t + 29.9));   // from the 5th failure on the wait is the 30 s cap (2, 4, 8, 16, 30)
    CHECK(r.may_try(7, t + 30.0));             // never longer than 30 s
    t += 30.0;
  }
  CHECK(logged == 3);                          // the 10th, 20th and 30th failures
  CHECK(r.fails(7) == 30);
  CHECK(r.may_try(8, 0.0));                    // another pad is not held back
  r.opened(7);
  CHECK(r.may_try(7, t) && r.fails(7) == 0);   // it opened: the series is forgotten
}

// B1-1: the menu sounds' device: the first open at once, 0.5 / 1 / 2 / 5 s after failures
void sfx_reopen() {
  SfxReopen s;
  CHECK(s.may_try(0));                         // right after a session: at once, whatever the uptime
  CHECK(s.failed(10000));                      // logged
  CHECK(!s.may_try(10499) && s.may_try(10500));
  CHECK(!s.failed(10500));
  CHECK(!s.may_try(11499) && s.may_try(11500));   // 1 s
  CHECK(!s.failed(11500));
  CHECK(!s.may_try(13499) && s.may_try(13500));   // 2 s
  CHECK(!s.failed(13500));
  CHECK(!s.may_try(18499) && s.may_try(18500));   // 5 s from here on
  s.opened();
  CHECK(s.may_try(18501) && s.fails() == 0);
  s.failed(20000);
  s.reset();                                   // a session starts: the series does not carry over
  CHECK(s.may_try(20001));
  // the clock wraps (uint32 ms, about 49 days): the comparison is a signed difference
  SfxReopen w;
  w.failed(0xFFFFFF00u);
  CHECK(!w.may_try(0xFFFFFF10u));
  CHECK(w.may_try(0x00000200u));
}

std::string slurp(const char* path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
bool has(const std::string& hay, const char* needle) { return hay.find(needle) != std::string::npos; }

// the helpers are really used where the records said (main_switch.cpp cannot run here)
void wiring() {
  const std::string m = slurp(BLT2_TEST_MAIN_SWITCH);
  CHECK(!m.empty());
  CHECK(has(m, "switch_host::small::chord_counts(chord_origin_, now_where)"));
  CHECK(has(m, "chord_origin_ = in_match_play ?"));
  CHECK(has(m, "pad_open_retry_.may_try(int(id), t_now)"));
  CHECK(has(m, "if (!open_pad(i))"));
  CHECK(has(m, "sfx_reopen_.may_try(now)"));
  CHECK(has(m, "sfx_reopen_.reset();"));
  CHECK(!has(m, "now - sfx_retry_ms_ > 5000u"));   // the flat 5 s gate is gone
  // F17: the exit path is told whether the exit lock is held
  CHECK(has(m, "choose_exit(g_system_exit_requested.load(), fastmem_was_active, exit_guard.held())"));
}

}  // namespace

int main() {
  chord_origin();
  pad_retry();
  sfx_reopen();
  wiring();
  if (g_fail) {
    std::fprintf(stderr, "test_cila_swnet: %d failure(s)\n", g_fail);
    return 1;
  }
  std::printf("test_cila_swnet: OK\n");
  return 0;
}
