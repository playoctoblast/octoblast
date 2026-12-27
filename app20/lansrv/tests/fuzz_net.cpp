// app20/lansrv/tests/fuzz_net.cpp -- [SEC-4 r3] libFuzzer targets lansrv_relay_fuzzer / lansrv_lobby_fuzzer: the same
// programs as ctests lansrv_relay_fuzz / lansrv_lobby_fuzz (net_fuzz_driver.h) on the LAN host's relay (LANSRV_FZ_RELAY)
// or its lobby, checked against the drivers' invariants. Built with -DLANSRV_FUZZ=ON by a clang that has libFuzzer:
//   lansrv_relay_fuzzer -runs=200000 -seed=1 -max_len=4096 <corpus dir>
#include <cstdio>
#include <cstdlib>

#include "net_fuzz_driver.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  auto fail = [](const std::string& what) {
    std::fprintf(stderr, "net fuzz invariant: %s\n", what.c_str());
    std::abort();
  };
#ifdef LANSRV_FZ_RELAY
  lansrv::fuzz::RelayFuzz f(fail);
  lansrv::fuzz::run_relay_ops(f, data, size);
#else
  lansrv::fuzz::LobbyFuzz f(fail);
  lansrv::fuzz::run_lobby_ops(f, data, size);
#endif
  return 0;
}
