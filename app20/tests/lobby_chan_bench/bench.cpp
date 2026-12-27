// app20/tests/lobby_chan_bench/bench.cpp -- SEC-2: rough CPU cost of the B2L/3 lobby channel on the C++ side (Monocypher).
// Not a ctest (timings are not checks). Build and run by hand, e.g. on the Mac:
//   c++ -std=c++17 -O2 -I app20 app20/tests/lobby_chan_bench/bench.cpp app20/app/lobby_chan.cpp app20/app/lobby_chan_mono.cpp -o bench
//   ./bench
// For the Switch: the same three files in an NRO's main (devkitA64, -O2), output to the nxlink console.
#include <chrono>
#include <cstdio>
#include <string>

#include "app/lobby_chan.h"

namespace lc = blt2::app::lchan;

template <class F>
double us_per(int n, F f) {
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < n; ++i) f();
  const auto t1 = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::micro>(t1 - t0).count() / n;
}

int main() {
  lc::Key32 s{}, e{}, se{};
  for (int i = 0; i < 32; ++i) {
    s[i] = uint8_t(i + 1);
    e[i] = uint8_t(i + 33);
    se[i] = uint8_t(i + 65);
  }
  const lc::Key32 sp = lc::public_of(s);
  lc::Sid sid{};
  volatile uint8_t sink = 0;
  const double x = us_per(200, [&] { sink ^= lc::public_of(e)[0]; });
  std::string hs1, hs2;
  lc::ClientHs hs;
  lc::SessionKeys keys;
  const double c1 = us_per(200, [&] { lc::client_hs1(sp, e, &hs1, &hs); });
  const double srv = us_per(200, [&] { lc::server_hs(s, sp, hs1, se, sid, 600, &hs2, &keys); });
  lc::ClientSession cs;
  const double c2 = us_per(200, [&] { lc::client_hs2(hs, hs2, &cs); });
  for (size_t len : {size_t(64), size_t(300), size_t(1200), size_t(4096), size_t(32768)}) {
    const std::string plain(len, 'x');
    std::string f, out;
    uint64_t ctr = 0;
    const double seal = us_per(2000, [&] {
      cs.next_ctr = 1;
      lc::seal_request(cs, plain, &f, &ctr);
    });
    lc::Sid got;
    uint64_t c = 0;
    const std::string body = f.substr(lc::kHdr);
    const double open = us_per(2000, [&] { lc::open_record(lc::kReq, cs.keys.c2s, body, &got, &c, &out); });
    std::printf("record %6zu B: seal %8.2f us, open %8.2f us\n", len, seal, open);
  }
  std::printf("x25519 public key: %8.1f us\nclient HS1 (1 X25519 + key gen): %8.1f us\nserver HS (3 X25519): %8.1f us\nclient HS2 (1 X25519): %8.1f us\n",
              x, c1, srv, c2);
  return sink == 255 ? 1 : 0;
}
