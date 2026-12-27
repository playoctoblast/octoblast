// app20/tests/fuzz/fuzz_seed_extract.cpp -- [SEC-4] writes each seed's raw "melonds_state" blob of local .blt2rep files
// into a folder: the corpus and the base state of harness a. The output is ROM-derived: keep it outside git.
//   fuzz_seed_extract OUTDIR FILE.blt2rep...
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#include "app/replay/replay_seam.h"

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: fuzz_seed_extract OUTDIR FILE.blt2rep...\n");
    return 2;
  }
  int written = 0;
  for (int a = 2; a < argc; ++a) {
    blt2::replay::Reader r;
    std::string detail;
    if (!r.open(argv[a], nullptr, &detail)) {
      std::fprintf(stderr, "%s: %s\n", argv[a], detail.c_str());
      continue;
    }
    for (size_t k = 0; k < r.seeds().size(); ++k) {
      std::vector<blt2::replay::SeedBlob> blobs;
      if (!r.load_seed(k, &blobs)) continue;
      for (const auto& b : blobs) {
        if (b.tag != "melonds_state") continue;
        const std::string out = std::string(argv[1]) + "/f" + std::to_string(a - 1) + "_s" + std::to_string(k) + ".state";
        std::ofstream(out, std::ios::binary).write(reinterpret_cast<const char*>(b.bytes.data()), std::streamsize(b.bytes.size()));
        ++written;
      }
    }
  }
  std::printf("%d states written\n", written);
  return written > 0 ? 0 : 1;
}
