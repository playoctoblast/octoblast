// app20/host/switch/tests/test_lansrv_spike_off.cpp -- [3.5 CILA-SWPERF REL30-SPIKE] the Switch NRO's default: the console
// spike is compiled out (BLT2_SWITCH_LANSRV_SPIKE=0). Only the header is used (lansrv_spike.cpp is not linked, as in the NRO):
// every call a no-op, nothing listens, nothing is written.
#define BLT2_SWITCH_LANSRV_SPIKE 0
#include "lansrv_spike.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

int main() {
  namespace sp = blt2::switch_host::lansrv_spike;
  int fail = 0;
  sp::Config c;
  c.out_path = "/nonexistent/never_written.txt";
  c.listen_secs = 1;
  sp::start(c);                      // no thread, no socket
  if (sp::running()) { std::fprintf(stderr, "FAIL running\n"); ++fail; }
  if (sp::socket_init_probe() != 0u) { std::fprintf(stderr, "FAIL probe\n"); ++fail; }
  sp::note_main_gap(3.0);
  sp::note_applet(1, 2);
  if (sp::bound_port() != 0 || sp::probes_answered() != 0) { std::fprintf(stderr, "FAIL counters\n"); ++fail; }
  sp::stop();
  const auto slurp = [](const char* path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
  };
  // the shipped default: the option line ends in OFF, the spike source is added only under it, the definition is passed
  const std::string cm = slurp(BLT2_TEST_SWITCH_CMAKELISTS);
  const size_t o = cm.find("\noption(BLT2_SWITCH_LANSRV_SPIKE ");
  const size_t oe = o == std::string::npos ? o : cm.find('\n', o + 1);
  if (o == std::string::npos || (cm.compare(oe - 4, 4, " OFF") != 0 && cm.compare(oe - 5, 5, " OFF)") != 0)) {
    std::fprintf(stderr, "FAIL the shipped default of BLT2_SWITCH_LANSRV_SPIKE is not OFF\n");
    ++fail;
  }
  const size_t src = cm.find("lansrv_spike.cpp\"");
  const size_t guard = cm.find("if(BLT2_SWITCH_LANSRV_SPIKE)");
  if (src == std::string::npos || guard == std::string::npos || guard > src) {
    std::fprintf(stderr, "FAIL lansrv_spike.cpp is not behind if(BLT2_SWITCH_LANSRV_SPIKE)\n");
    ++fail;
  }
  if (cm.find("BLT2_SWITCH_LANSRV_SPIKE=$<BOOL:${BLT2_SWITCH_LANSRV_SPIKE}>") == std::string::npos) {
    std::fprintf(stderr, "FAIL the compile definition is missing\n");
    ++fail;
  }
  const std::string ms = slurp(BLT2_TEST_MAIN_SWITCH);
  if (ms.find("knobs.lansrv_spike = BLT2_SWITCH_LANSRV_SPIKE != 0 && ") == std::string::npos) {
    std::fprintf(stderr, "FAIL main_switch.cpp does not gate the token on the build option\n");
    ++fail;
  }
  if (fail) return 1;
  std::printf("PASS test_lansrv_spike_off\n");
  return 0;
}
