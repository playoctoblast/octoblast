// app20/lansrv/tests/test_main.h -- a tiny test registry for the lansrv_* ctest suites (no third-party code).
//
//   TEST(suite, name) { CHECK(cond); CHECK_EQ(a, b); }
// `lansrv_tests <suite>` runs the tests of one suite (ctest registers one entry per suite: lansrv_rng,
// lansrv_link, ...); `lansrv_tests` alone runs all of them.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace lt {

struct Case {
  const char* suite;
  const char* name;
  std::function<void()> fn;
};

inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}
inline int& failures() {
  static int f = 0;
  return f;
}
struct Reg {
  Reg(const char* s, const char* n, std::function<void()> f) { registry().push_back({s, n, std::move(f)}); }
};

inline void fail(const char* file, int line, const std::string& what) {
  ++failures();
  if (failures() <= 40) std::fprintf(stderr, "  FAIL %s:%d: %s\n", file, line, what.c_str());
}

template <class A, class B>
std::string show2(const A& a, const B& b) {
  std::ostringstream o;
  o << a << " != " << b;
  return o.str();
}

// The vectors folder (app20/lansrv/vectors), set by CMake.
inline std::string vectors_dir() {
#ifdef LANSRV_VECTORS_DIR
  return LANSRV_VECTORS_DIR;
#else
  return "vectors";
#endif
}

// Stage 2's golden vectors (net/blt2-net/tests/golden/lansrv, the F4 drift contract), set by CMake.
inline std::string golden_dir() {
#ifdef LANSRV_GOLDEN_DIR
  return LANSRV_GOLDEN_DIR;
#else
  return "../../net/blt2-net/tests/golden/lansrv";
#endif
}

// A whole file ("" + a failure when it cannot be read).
inline std::string read_file(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    fail(__FILE__, __LINE__, "cannot open " + path);
    return std::string();
  }
  std::ostringstream o;
  o << f.rdbuf();
  return o.str();
}

// The lines of a vector file without comments and blank lines.
inline std::vector<std::string> vector_lines(const std::string& name) {
  std::vector<std::string> out;
  std::ifstream f(vectors_dir() + "/" + name);
  if (!f) {
    fail(__FILE__, __LINE__, "cannot open vector file " + vectors_dir() + "/" + name);
    return out;
  }
  std::string l;
  while (std::getline(f, l)) {
    if (!l.empty() && l.back() == '\r') l.pop_back();
    if (l.empty() || l[0] == '#') continue;
    out.push_back(l);
  }
  return out;
}

inline std::vector<std::string> split(const std::string& s, char sep = ' ') {
  std::vector<std::string> v;
  std::string cur;
  for (char c : s) {
    if (c == sep) {
      if (!cur.empty() || sep != ' ') v.push_back(cur);
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  if (!cur.empty() || (sep != ' ' && !s.empty())) v.push_back(cur);
  return v;
}

// "lhs -> rhs" split at the first " -> ".
inline std::pair<std::string, std::string> arrow(const std::string& l) {
  size_t p = l.find(" -> ");
  if (p == std::string::npos) return {l, ""};
  return {l.substr(0, p), l.substr(p + 4)};
}

inline std::vector<uint8_t> unhex(const std::string& s) {
  std::vector<uint8_t> v;
  if (s == "-") return v;
  auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
  };
  for (size_t i = 0; i + 1 < s.size(); i += 2) v.push_back(static_cast<uint8_t>(nib(s[i]) * 16 + nib(s[i + 1])));
  return v;
}

inline uint64_t u64(const std::string& s) { return std::stoull(s); }

}  // namespace lt

#define LT_CAT2(a, b) a##b
#define LT_CAT(a, b) LT_CAT2(a, b)
#define TEST(suite, name)                                                  \
  static void LT_CAT(test_, LT_CAT(suite, LT_CAT(_, name)))();             \
  static lt::Reg LT_CAT(reg_, LT_CAT(suite, LT_CAT(_, name)))(#suite, #name, \
                                                              LT_CAT(test_, LT_CAT(suite, LT_CAT(_, name)))); \
  static void LT_CAT(test_, LT_CAT(suite, LT_CAT(_, name)))()
#define CHECK(c)                                   \
  do {                                             \
    if (!(c)) lt::fail(__FILE__, __LINE__, #c);    \
  } while (0)
#define CHECK_EQ(a, b)                                                          \
  do {                                                                          \
    const auto& lt_a_ = (a);                                                    \
    const auto& lt_b_ = (b);                                                    \
    if (!(lt_a_ == lt_b_)) lt::fail(__FILE__, __LINE__, #a " == " #b ": " + lt::show2(lt_a_, lt_b_)); \
  } while (0)
#define CHECK_MSG(c, msg)                                \
  do {                                                   \
    if (!(c)) lt::fail(__FILE__, __LINE__, (msg));       \
  } while (0)
