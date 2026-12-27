// app20/lansrv/tests/test_net_fuzz.cpp -- [SEC-4 r3] ctests lansrv_relay_fuzz and lansrv_lobby_fuzz: seeded random
// programs over the LAN host's relay and lobby with the app's own configuration (tests/net_fuzz_driver.h). Fixed seed;
// LANSRV_FUZZ_ITERS programs per suite (default 3000; the long mode sets more). Pass: no crash, no sanitizer report
// (in a sanitizer build), the drivers' invariants hold. The libFuzzer targets (tests/fuzz_net.cpp, -DLANSRV_FUZZ=ON)
// run the same programs.
#include <cstdlib>
#include <string>
#include <vector>

#include "net_fuzz_driver.h"
#include "rng.h"
#include "test_main.h"

using namespace lansrv;

namespace {

uint64_t iters() {
  const char* v = std::getenv("LANSRV_FUZZ_ITERS");
  return v && *v ? std::strtoull(v, nullptr, 10) : 3000;
}

// a program of mostly small bytes (operations and short operands), now and then any byte
std::vector<uint8_t> random_program(Rng& r, size_t max_len) {
  std::vector<uint8_t> p(r.below(max_len + 1));
  for (auto& b : p) b = r.chance(0.85) ? uint8_t(r.below(48)) : uint8_t(r.next_u32());
  return p;
}

void mutate(Rng& r, std::vector<uint8_t>& d) {
  const int n = 1 + int(r.below(4));
  for (int k = 0; k < n && !d.empty(); ++k) {
    switch (r.below(5)) {
      case 0: d[r.below(d.size())] ^= uint8_t(1u << r.below(8)); break;
      case 1: d[r.below(d.size())] = uint8_t(r.next_u32()); break;
      case 2: d.resize(r.below(d.size() + 1)); break;
      case 3: d.insert(d.begin() + long(r.below(d.size() + 1)), uint8_t(r.below(128))); break;
      default: {
        const size_t a = r.below(d.size());
        d.erase(d.begin() + long(a), d.begin() + long(std::min<size_t>(d.size(), a + 1 + size_t(r.below(8)))));
        break;
      }
    }
  }
}

// a relay program with genuine traffic: eight HELLOs, then DATA of well-formed records, time and polls
std::vector<uint8_t> genuine_relay_program(Rng& r) {
  std::vector<uint8_t> p;
  for (uint8_t s = 0; s < 8; ++s) p.insert(p.end(), {1, 0, s, 0, s, 0, uint8_t(r.below(256))});
  p.insert(p.end(), {5, 4, 0x10, 0x00, 1, 5});
  const int n = 20 + int(r.below(40));
  for (int k = 0; k < n; ++k) {
    const uint8_t s = uint8_t(r.below(8));
    switch (r.below(4)) {
      case 0: {   // op 3: one record of a random type and a short body
        p.insert(p.end(), {3, 0, s, 0, s, 0, uint8_t(r.below(40))});
        const uint16_t len = uint16_t(r.below(40));
        p.push_back(uint8_t(len));
        p.push_back(uint8_t(len >> 8));
        for (uint16_t i = 0; i < len; ++i) p.push_back(uint8_t(r.next_u32()));
        p.push_back(uint8_t(r.below(4)));
        p.push_back(uint8_t(r.below(8)));
        break;
      }
      case 1: p.insert(p.end(), {4, uint8_t(r.below(200)), 0, 1}); break;
      case 2: p.push_back(5); break;
      default: {   // op 2: an empty record area (keepalive)
        p.insert(p.end(), {2, 0, s, 0, s, 0, 0});
        break;
      }
    }
  }
  return p;
}

std::vector<std::vector<uint8_t>> lobby_programs() {
  std::vector<std::vector<uint8_t>> out;
  for (const char* f : {"lobby.txt", "lobby_rejoin.txt", "lobby_take.txt", "lobby_take_free.txt", "lobby_private.txt"}) {
    std::vector<uint8_t> p;
    for (const std::string& l : lt::vector_lines(f)) {
      if (l.compare(0, 4, "req ") != 0) {
        if (l.compare(0, 4, "cfg ") == 0 && !p.empty()) {
          out.push_back(p);
          p.clear();
        }
        continue;
      }
      const size_t sp = l.find(' ', 4);
      if (sp == std::string::npos) continue;
      const std::string ip = l.substr(4, sp - 4), json = l.substr(sp + 1);
      const uint8_t who = uint8_t(ip == "127.0.0.1" ? 0x80 : (std::atoi(ip.substr(ip.rfind('.') + 1).c_str()) - 20) & 15);
      p.push_back(0);
      p.push_back(who);
      p.push_back(uint8_t(json.size()));
      p.push_back(uint8_t(json.size() >> 8));
      p.insert(p.end(), json.begin(), json.end());
      p.push_back(1);   // a tick after every request
    }
    if (!p.empty()) out.push_back(p);
  }
  return out;
}

// one program's lines mutated in place (the line bytes, not the framing)
std::vector<uint8_t> mutate_lines(Rng& r, const std::vector<uint8_t>& prog) {
  std::vector<uint8_t> out;
  size_t i = 0;
  while (i < prog.size()) {
    const uint8_t op = prog[i];
    if (op % 4 != 0 || i + 4 > prog.size()) {
      out.push_back(op);
      ++i;
      continue;
    }
    const uint8_t who = prog[i + 1];
    const size_t len = size_t(prog[i + 2]) | size_t(prog[i + 3]) << 8;
    std::vector<uint8_t> line(prog.begin() + long(i + 4), prog.begin() + long(std::min(prog.size(), i + 4 + len)));
    i += 4 + len;
    if (r.chance(0.3)) mutate(r, line);
    if (r.chance(0.02)) continue;   // a request left out
    out.push_back(0);
    out.push_back(r.chance(0.05) ? uint8_t(r.next_u32()) : who);
    out.push_back(uint8_t(line.size()));
    out.push_back(uint8_t(line.size() >> 8));
    out.insert(out.end(), line.begin(), line.end());
    if (r.chance(0.05)) {   // a clock jump or a pause between requests
      out.push_back(r.chance(0.5) ? 2 : 3);
      out.push_back(uint8_t(r.next_u32()));
      out.push_back(uint8_t(r.below(4)));
    }
  }
  return out;
}

}  // namespace

TEST(relay_fuzz, seeded_programs) {
  Rng r(0x5EC40001ull);
  const uint64_t n = iters();
  uint64_t in = 0, out = 0, sess = 0;
  for (uint64_t k = 0; k < n; ++k) {
    std::vector<uint8_t> p = (k % 3 == 0) ? genuine_relay_program(r) : random_program(r, 1500);
    if (k % 3 == 0 && r.chance(0.5)) mutate(r, p);
    lansrv::fuzz::RelayFuzz f([](const std::string& m) { lt::fail(__FILE__, __LINE__, m); });
    lansrv::fuzz::run_relay_ops(f, p.data(), p.size());
    in += f.inputs;
    out += f.outputs;
    sess = std::max(sess, f.max_sessions);
    if (lt::failures() > 0) break;
  }
  std::printf("  relay_fuzz: %llu programs, %llu datagrams in, %llu out, at most %llu sessions\n", (unsigned long long)n,
              (unsigned long long)in, (unsigned long long)out, (unsigned long long)sess);
  CHECK(in > 0);
  CHECK(out > 0);
  CHECK(sess >= 8);   // the genuine HELLOs were accepted: the paths behind them ran
}

TEST(lobby_fuzz, seeded_programs) {
  Rng r(0x5EC40002ull);
  const std::vector<std::vector<uint8_t>> base = lobby_programs();
  CHECK(!base.empty());
  const uint64_t n = iters();
  uint64_t reqs = 0, parsed = 0;
  for (uint64_t k = 0; k < n && !base.empty(); ++k) {
    std::vector<uint8_t> p = (k % 4 == 3) ? random_program(r, 2000) : mutate_lines(r, base[k % base.size()]);
    lansrv::fuzz::LobbyFuzz f([](const std::string& m) { lt::fail(__FILE__, __LINE__, m); });
    lansrv::fuzz::run_lobby_ops(f, p.data(), p.size());
    reqs += f.requests;
    parsed += f.parsed;
    if (lt::failures() > 0) break;
  }
  std::printf("  lobby_fuzz: %llu programs, %llu lines, %llu parsed requests\n", (unsigned long long)n, (unsigned long long)reqs,
              (unsigned long long)parsed);
  CHECK(parsed > 0);
}
