// app20/host/desktop/platform_desktop.h -- app::PlatformServices for macOS, Windows and Linux (track A; C's §9 list).
//
//   now_s          monotonic seconds (SDL performance counter)
//   local_ip       app::detect_local_ip() (default-route trick, no packet sent)
//   open_folder    macOS `open`, Windows ShellExecuteW "open", Linux `xdg-open` -- through SDL_OpenURL(file://...)
//   open_fix       Local Network:  x-apple.systempreferences:com.apple.preference.security?Privacy_LocalNetwork
//                  Firewall:       control.exe firewall.cpl (Windows)
//   set_clipboard  SDL_SetClipboardText
//   display_path   app::display_path_for ("~/..." on macOS/Linux, unchanged on Windows)
//   share_file     [EVT-2] the phone entry points' hook (Android intent / iOS share sheet); false on the desktops
//
// BLT2_NO_EXTERNAL_OPEN=1 (flows, tests, the cloud): folder/URL/firewall requests are only logged and reported to
// the host's `on_external` callback (automation events), nothing is launched.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include "app/app_api.h"

namespace blt2::host {

app::Os current_os();

class DesktopPlatform final : public app::PlatformServices {
 public:
  // `on_external(kind, target)` is told every external open ("folder", "url", "firewall") and clipboard write.
  explicit DesktopPlatform(std::function<void(const std::string&, const std::string&)> on_external = {});
  app::Os os() const override;
  double now_s() const override;
  std::string local_ip() const override;
  void open_folder(const std::string& path) override;
  void open_fix(FixKind fix) override;
  void set_clipboard(const std::string& text) override;
  std::string display_path(const std::string& path) const override;
  // [3.5 EVT-2] the phones' hand-off (Android: android_main.cpp, a content provider and an intent; iOS: ios_main.mm, the share sheet).
  // The entry point of the phone sets it before the host starts; with none set (the desktops) share_file() is false.
  bool share_file(const std::string& path, const std::string& mime) override;
  using ShareFileHook = std::function<bool(const std::string& path, const std::string& mime)>;
  static void set_share_file_hook(ShareFileHook hook);

  static std::string local_network_settings_url();
  // [3.7 P-GALERI] the phone's gallery / photo library (app/video_shelf.h): its entry point sets it before the host starts, main_desktop.cpp
  // puts it into AppConfig; null on the desktops
  static std::shared_ptr<app::VideoShelf>& video_shelf();

 private:
  void open_url(const std::string& kind, const std::string& url);
  std::function<void(const std::string&, const std::string&)> on_external_;
  bool dry_ = false;
};

}  // namespace blt2::host
