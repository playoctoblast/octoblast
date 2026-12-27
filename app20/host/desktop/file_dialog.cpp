// app20/host/desktop/file_dialog.cpp -- see file_dialog.h (track A). macOS lives in file_dialog_macos.mm.
#include "host/desktop/file_dialog.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#elif defined(__linux__)
#include <cstdio>
#include <unistd.h>
#endif

namespace blt2::host {

#if defined(__APPLE__) && TARGET_OS_OSX
// file_dialog_macos.mm
#elif defined(_WIN32)

namespace {
std::wstring widen(const std::string& s) {
  if (s.empty()) return std::wstring();
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n > 0 ? n : 0), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
  return w;
}
std::string narrow(const wchar_t* w) {
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1) return std::string();
  std::string s(size_t(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
  return s;
}
}  // namespace

bool file_dialog_available() { return true; }

std::optional<std::string> pick_open_file(const std::string& title, SDL_Window* /*parent*/) {
  wchar_t file[32768] = {0};   // long paths
  const std::wstring wtitle = widen(title);
  OPENFILENAMEW ofn;
  ZeroMemory(&ofn, sizeof ofn);
  ofn.lStructSize = sizeof ofn;
  ofn.hwndOwner = GetActiveWindow();
  ofn.lpstrFilter = L"*.nds; *.bin\0*.nds;*.bin\0*.*\0*.*\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = DWORD(sizeof file / sizeof file[0]);
  ofn.lpstrTitle = wtitle.empty() ? nullptr : wtitle.c_str();
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
  if (!GetOpenFileNameW(&ofn)) return std::nullopt;
  const std::string out = narrow(file);
  if (out.empty()) return std::nullopt;
  return out;
}

#elif defined(__linux__)

bool file_dialog_available() { return access("/usr/bin/zenity", X_OK) == 0; }

std::optional<std::string> pick_open_file(const std::string& /*title*/, SDL_Window* /*parent*/) {
  if (!file_dialog_available()) return std::nullopt;
  // a fixed command line: no text from the player or a file reaches the shell
  FILE* f = popen("/usr/bin/zenity --file-selection 2>/dev/null", "r");
  if (f == nullptr) return std::nullopt;
  char buf[4096];
  std::string out;
  while (std::fgets(buf, sizeof buf, f) != nullptr) out += buf;
  pclose(f);
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
  if (out.empty()) return std::nullopt;
  return out;
}

#else

bool file_dialog_available() { return false; }
std::optional<std::string> pick_open_file(const std::string&, SDL_Window*) { return std::nullopt; }

#endif

}  // namespace blt2::host
