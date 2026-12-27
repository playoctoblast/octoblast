// app20/tests/app_tests/test_util.h -- scratch folders, a mock environment and repo paths for app_tests.
#pragma once

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#else
#include <process.h>
#endif

#include "app/app_api.h"

namespace blt2::test {

namespace fs = std::filesystem;

inline std::string S(const fs::path& p) { return p.u8string(); }

inline unsigned long test_pid() {
#if defined(_WIN32)
  return static_cast<unsigned long>(_getpid());
#else
  return static_cast<unsigned long>(getpid());
#endif
}

// storage.rs tests' Scratch: a fresh folder under the temp dir, removed (permissions restored) on scope exit.
struct Scratch {
  fs::path dir;
  explicit Scratch(const std::string& name) {
    dir = fs::temp_directory_path() / ("blt2-storage-" + std::to_string(test_pid()) + "-" + name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
  }
  ~Scratch() {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
      fs::permissions(it->path(), fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec, ec);
    }
    fs::permissions(dir, fs::perms::owner_all, ec);
    fs::remove_all(dir, ec);
  }
};

inline void write_file(const fs::path& p, const std::string& text) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f << text;
}

inline std::string read_file(const fs::path& p) {
  std::ifstream f(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

inline std::vector<std::string> entries(const fs::path& d) {
  std::vector<std::string> v;
  std::error_code ec;
  for (auto it = fs::directory_iterator(d, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) v.push_back(S(it->path().filename()));
  std::sort(v.begin(), v.end());
  return v;
}

inline app::EnvFn env_of(std::map<std::string, std::string> m) {
  return [m](const std::string& k) -> std::optional<std::string> {
    auto it = m.find(k);
    if (it == m.end()) return std::nullopt;
    return it->second;
  };
}

// SYNTHETIC test bytes (repeated ASCII text of the asked size; never a real dump).
inline std::string synthetic_bytes(const std::string& tag, size_t n) {
  std::string out;
  out.reserve(n);
  while (out.size() < n) out += "BLT2 SYNTHETIC TEST FILE " + tag + " ";
  out.resize(n);
  return out;
}
// The repository root, from this source file's path (CMake compiles with absolute paths).
inline fs::path repo_root() { return fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path(); }

}  // namespace blt2::test
