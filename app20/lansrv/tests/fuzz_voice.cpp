// app20/lansrv/tests/fuzz_voice.cpp -- libFuzzer target lansrv_voice_fuzzer (plan review R4; docs/V3_LANSRV.md §17.4):
// every input is a sequence of operations on one VoiceFuzz (voice_fuzz_driver.h: raw datagrams, datagrams sealed
// with the driver's seat keys after fuzzed edits, genuine HELLOs and FRAMEs, time, polls, directory changes, the
// decoders alone), checked against the driver's invariants. Built with -DLANSRV_FUZZ=ON by a clang that has
// libFuzzer, with ASan + UBSan:
//   lansrv_voice_fuzzer -runs=1000000 -seed=1 -max_len=4096 <corpus dir>
#include <cstdio>
#include <cstdlib>

#include "voice_fuzz_driver.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  lansrv::fuzz::VoiceFuzz f([](const std::string& what) {
    std::fprintf(stderr, "voice fuzz invariant: %s\n", what.c_str());
    std::abort();
  });
  lansrv::fuzz::run_ops(f, data, size);
  return 0;
}
