// app20/host/desktop/platform_desktop.cpp -- see platform_desktop.h (track A).
#include "host/desktop/platform_desktop.h"

#include <SDL.h>

#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <optional>

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#endif

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace blt2::host {

app::Os current_os() {
#if defined(_WIN32)
  return app::Os::Windows;
#elif defined(__APPLE__) && TARGET_OS_IOS
  return app::Os::IOS;   // [IOS-OS] iPhone / iPad (checked before the generic Apple branch)
#elif defined(__APPLE__)
  return app::Os::MacOs;
#elif defined(__ANDROID__)
  return app::Os::Android;   // [AND-OS] (checked before the generic Linux: the NDK defines __linux__ too)
#else
  return app::Os::Linux;
#endif
}

DesktopPlatform::DesktopPlatform(std::function<void(const std::string&, const std::string&)> on_external)
    : on_external_(std::move(on_external)) {
  const char* d = std::getenv("BLT2_NO_EXTERNAL_OPEN");
  dry_ = d != nullptr && *d == '1';
}

app::Os DesktopPlatform::os() const { return current_os(); }

double DesktopPlatform::now_s() const {
  static const Uint64 t0 = SDL_GetPerformanceCounter();
  return double(SDL_GetPerformanceCounter() - t0) / double(SDL_GetPerformanceFrequency());
}

std::string DesktopPlatform::local_ip() const { return app::detect_local_ip(); }

std::string DesktopPlatform::local_network_settings_url() {
#if defined(__APPLE__) && TARGET_OS_IOS
  return "app-settings:";   // [3.7 Q-IOS2] UIApplicationOpenSettingsURLString: this app's own page in Settings (Local Network is there)
#else
  return "x-apple.systempreferences:com.apple.preference.security?Privacy_LocalNetwork";
#endif
}

void DesktopPlatform::open_url(const std::string& kind, const std::string& url) {
  if (on_external_) on_external_(kind, url);
  if (dry_) {
    std::fprintf(stderr, "[host] (dry) open %s: %s\n", kind.c_str(), url.c_str());
    return;
  }
  if (SDL_OpenURL(url.c_str()) != 0) std::fprintf(stderr, "[host] open %s failed: %s\n", url.c_str(), SDL_GetError());
}

void DesktopPlatform::open_folder(const std::string& path) {
  if (path.empty()) return;
  std::string url = "file://";
#if defined(_WIN32)
  url += "/";
#endif
  for (char c : path) {
    if (c == '\\') url += '/';
    else if (c == ' ') url += "%20";
    else if (c == '#') url += "%23";
    else if (c == '%') url += "%25";
    else url += c;
  }
  open_url("folder", url);
}

void DesktopPlatform::open_fix(FixKind fix) {
  switch (fix) {
    case FixKind::None: return;
    case FixKind::OpenBiosFolder: return;   // [track D] the app opens the BIOS folder itself (AppMachine::open_bios_folder -> open_folder)
    case FixKind::OpenLocalNetworkSettings:
      if (os() == app::Os::MacOs || os() == app::Os::IOS || dry_) open_url("url", local_network_settings_url());
      return;
    case FixKind::OpenFirewallSettings:
      if (on_external_) on_external_("firewall", "control.exe firewall.cpl");
#if defined(_WIN32)
      if (!dry_) ShellExecuteW(nullptr, L"open", L"control.exe", L"firewall.cpl", nullptr, SW_SHOWNORMAL);
#endif
      return;
  }
}

void DesktopPlatform::set_clipboard(const std::string& text) {
  if (on_external_) on_external_("clipboard", text);
  if (SDL_SetClipboardText(text.c_str()) != 0) std::fprintf(stderr, "[host] clipboard: %s\n", SDL_GetError());
}

namespace {
std::mutex g_share_mu;
DesktopPlatform::ShareFileHook g_share_hook;
}  // namespace

std::shared_ptr<app::VideoShelf>& DesktopPlatform::video_shelf() {   // [3.7 P-GALERI]
  static std::shared_ptr<app::VideoShelf> s;
  return s;
}

void DesktopPlatform::set_share_file_hook(ShareFileHook hook) {
  std::lock_guard<std::mutex> lk(g_share_mu);
  g_share_hook = std::move(hook);
}

bool DesktopPlatform::share_file(const std::string& path, const std::string& mime) {
  ShareFileHook h;
  {
    std::lock_guard<std::mutex> lk(g_share_mu);
    h = g_share_hook;
  }
  if (on_external_) on_external_("share", mime + " " + path);
  if (!h || dry_) return false;
  return h(path, mime);
}

std::string DesktopPlatform::display_path(const std::string& path) const {
  const app::EnvFn env = [](const std::string& k) -> std::optional<std::string> {
    const char* v = std::getenv(k.c_str());
    if (v == nullptr) return std::nullopt;
    return std::string(v);
  };
  return app::display_path_for(path, env, os() == app::Os::Windows);
}

}  // namespace blt2::host
