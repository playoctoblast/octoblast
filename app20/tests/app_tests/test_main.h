// app20/tests/app_tests/test_main.h -- the tiny test runner of app_tests (no framework, no network).
//   TEST(name) { CHECK(cond); CHECK_EQ(a, b); }      ./app_tests [substring-filter]
// Track C ports the 35 Rust launcher tests (docs/U3_PLAN.md 5, box U3-1 C) into this runner, one file per
// area (test_storage.cpp, test_addr.cpp, test_classify.cpp, ...); add the file to tests/app_tests/CMakeLists
// glob -- it is a GLOB, so a new test_*.cpp is picked up at the next cmake run.
#pragma once

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace blt2::test {

struct Case {
  const char* name;
  void (*fn)();
};

inline std::vector<Case>& registry() {
  static std::vector<Case> r;
  return r;
}
inline int& failures() {
  static int n = 0;
  return n;
}
struct Registrar {
  Registrar(const char* name, void (*fn)()) { registry().push_back(Case{name, fn}); }
};

template <class A, class B>
inline void check_eq(const A& a, const B& b, const char* ea, const char* eb, const char* file, int line) {
  if (!(a == b)) {
    ++failures();
    std::ostringstream os;
    os << file << ":" << line << ": CHECK_EQ(" << ea << ", " << eb << ") failed: " << a << " != " << b << "\n";
    std::fputs(os.str().c_str(), stderr);
  }
}

}  // namespace blt2::test

#define TEST(name)                                                                \
  static void test_##name();                                                      \
  static ::blt2::test::Registrar registrar_##name(#name, &test_##name);           \
  static void test_##name()

#define CHECK(cond)                                                                                      \
  do {                                                                                                   \
    if (!(cond)) {                                                                                       \
      ++::blt2::test::failures();                                                                        \
      std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond);                      \
    }                                                                                                    \
  } while (0)

#define CHECK_EQ(a, b) ::blt2::test::check_eq((a), (b), #a, #b, __FILE__, __LINE__)
