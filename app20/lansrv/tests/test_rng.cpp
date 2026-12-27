// app20/lansrv/tests/test_rng.cpp -- ctest lansrv_rng: rng.h against vectors/rng.txt (Rust rng.rs, set_hash).
#include <cstring>

#include "lan_limits.h"
#include "rng.h"
#include "test_main.h"

using namespace lansrv;

namespace {
uint64_t bits(double d) {
  uint64_t u;
  std::memcpy(&u, &d, 8);
  return u;
}
double from_bits(uint64_t u) {
  double d;
  std::memcpy(&d, &u, 8);
  return d;
}
}  // namespace

TEST(rng, vectors) {
  int n = 0;
  for (const auto& l : lt::vector_lines("rng.txt")) {
    auto [lhs, rhs] = lt::arrow(l);
    auto a = lt::split(lhs);
    auto e = lt::split(rhs);
    std::vector<std::string> got;
    const std::string& op = a[0];
    if (op == "new") {
      Rng r(lt::u64(a[1]));
      for (int i = 0; i < std::stoi(a[2]); ++i) got.push_back(std::to_string(r.next_u64()));
    } else if (op == "derive") {
      Rng r = Rng::derive(lt::u64(a[1]), lt::u64(a[2]));
      for (int i = 0; i < std::stoi(a[3]); ++i) got.push_back(std::to_string(r.next_u64()));
    } else if (op == "f64") {
      Rng r(lt::u64(a[1]));
      for (int i = 0; i < std::stoi(a[2]); ++i) got.push_back(std::to_string(bits(r.f64())));
    } else if (op == "below") {
      Rng r(lt::u64(a[1]));
      for (int i = 0; i < std::stoi(a[3]); ++i) got.push_back(std::to_string(r.below(lt::u64(a[2]))));
    } else if (op == "uniform") {
      Rng r(lt::u64(a[1]));
      const double lo = from_bits(lt::u64(a[2])), hi = from_bits(lt::u64(a[3]));
      for (int i = 0; i < std::stoi(a[4]); ++i) got.push_back(std::to_string(bits(r.uniform(lo, hi))));
    } else if (op == "fill") {
      Rng r(lt::u64(a[1]));
      std::vector<uint8_t> b(std::stoul(a[2]));
      r.fill(b.data(), b.size());
      got.push_back(hex(b.data(), b.size()));
    } else if (op == "hash64") {
      auto b = lt::unhex(a[1]);
      got.push_back(std::to_string(hash64(b.data(), b.size())));
    } else if (op == "set_hash") {
      auto b = lt::unhex(a[3]);
      got.push_back(std::to_string(set_hash(lt::u64(a[1]), static_cast<uint16_t>(std::stoul(a[2])), b.data(), b.size())));
    } else {
      CHECK_MSG(false, "unknown op " + op);
      continue;
    }
    CHECK_MSG(got == e, "rng vector mismatch: " + l);
    ++n;
  }
  CHECK(n > 40);
}

TEST(rng, os_random_differs) {
  std::string a, b;
  CHECK(random_token(&a) && random_token(&b));
  CHECK_EQ(a.size(), size_t(32));
  CHECK(a != b);
  wmnet::Ticket t;
  CHECK(random_ticket(&t));
  CHECK_EQ(t.encode().size(), size_t(5 + 32 + 1 + 64));
}

// R-2 (stage 2 review): a failing OS random source is reported, never fatal. Before the fix os_random called
// std::abort(), which in the Switch's in-process server would have killed the host's game (csrngGetRandomBytes
// fails every time when csrngInitialize was skipped). Reaching the end of this test is the regression check.
TEST(rng, os_random_failure_is_reported_not_fatal) {
  testing::force_os_random_failure(true);
  uint8_t buf[40];
  std::memset(buf, 0xAA, sizeof buf);
  CHECK(!os_random(buf, sizeof buf));
  bool zero = true;
  for (uint8_t x : buf) zero = zero && x == 0;
  CHECK(zero);  // nothing half-random leaves os_random
  uint64_t v = 7;
  CHECK(!os_random_u64(&v));
  CHECK_EQ(v, uint64_t(0));
  std::string tok = "x";
  CHECK(!random_token(&tok));
  CHECK(tok.empty());
  wmnet::Ticket t;
  t.id[0] = 1;
  CHECK(!random_ticket(&t));
  CHECK(t.id == wmnet::Ticket{}.id && t.secret == wmnet::Ticket{}.secret);
  // the rate tables still build (their slot key falls back to clock and address) and still limit
  RateTable rt(16, 2, 0.0);
  CHECK(rt.allow(1, 0x0A000001) && rt.allow(2, 0x0A000001) && !rt.allow(3, 0x0A000001));
  StrikeTable st(16, 2, 60000000, 60000000);
  CHECK(!st.strike(1, 0x0A000002) && st.strike(2, 0x0A000002) && st.banned(3, 0x0A000002));
  testing::force_os_random_failure(false);
  CHECK(random_token(&tok) && tok.size() == 32);
}
