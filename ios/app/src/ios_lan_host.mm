// ios/app/src/ios_lan_host.mm -- Q-IOS2: the iPhone and the iPad create rooms (docs/v37/Q-IOS2.md); the iOS twin of
// android/src/android_lan_host.cpp and android_inet_host.cpp.
//
//   LAN: an iOS app cannot start a second program, so the C++ LAN server app20/lansrv runs inside the app on its own thread, as on the
//     Switch, the PS4 and Android (host/switch/lan_host_switch.h). ios/app/CMakeLists.txt leaves app/relay_child.cpp out of this app and
//     this file defines RelayChild::supported() / make_relay_child() instead. The room closes when the app stays away (ui/bg_policy.h,
//     ruling 148): the server is stopped before iOS would freeze it.
//   Internet: the room lives on the server; only AppConfig::console_inet_host is needed (host/desktop/main_desktop.cpp asks here).
//   The link: ui/net_activity.h ui_lan_link() says whether a Wi-Fi (or Ethernet) address is up, so the LAN screen says "Wi-Fi bağlı değil"
//     at once. Reading the interfaces needs no permission and sends nothing.
//
// TEST channel only: BLT2_IOS_LAN_HOST=off / BLT2_IOS_INET_HOST=off (joins only, the controls of the gate), BLT2_IOS_LAN_BIND=<ip> (the
// gate's server listens on 127.0.0.1 alone), BLT2_IOS_LAN_LINK=off (the link reported as down).
#include "ios_host.h"

#include "app/app_api.h"
#include "app/net_sock.h"
#include "host/switch/lan_host_switch.h"
#include "ui/net_activity.h"

#import <Foundation/Foundation.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace {

const char* test_env(const char* name) {
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  (void)name;
  return "";
#else
  const char* v = std::getenv(name);
  return v != nullptr ? v : "";
#endif
}
bool test_off(const char* name) { return std::strcmp(test_env(name), "off") == 0; }

class NoHost final : public blt2::app::RelayChild {
 public:
  bool available() const override { return false; }
  bool ensure_local_server(const blt2::app::RelayChildOptions&, const std::function<void(const std::string&)>&, std::string* error) override {
    if (error) *error = "LAN hosting is off (test: BLT2_IOS_LAN_HOST=off)";
    return false;
  }
  bool running() const override { return false; }
  void stop() override {}
};

dispatch_source_t g_link_timer;

}  // namespace

namespace blt2::app {

bool RelayChild::supported() { return false; }   // no blt2-server child process on iOS

std::unique_ptr<RelayChild> make_relay_child() {
  if (test_off("BLT2_IOS_LAN_HOST")) {
    std::fprintf(stderr, "[ios] lanhost: off (test: BLT2_IOS_LAN_HOST=off), joins only\n");
    return std::make_unique<NoHost>();
  }
  switch_host::lan_host::Options o;
  const char* bind = test_env("BLT2_IOS_LAN_BIND");
  o.bind_ip = *bind != '\0' ? bind : "0.0.0.0";
  o.loopback_probe = true;   // loopback needs no Local Network permission
  o.core = -2;               // no core pinning off the Switch
  o.build_note = "ios in-process LAN server (Q-IOS2)";
  return switch_host::lan_host::make_relay_child(o);
}

}  // namespace blt2::app

bool octo_ios_inet_host() {
  const bool on = !test_off("BLT2_IOS_INET_HOST");
  std::fprintf(stderr, "[ios] inethost: %s\n", on ? "on, this device creates internet rooms" : "off (test), joins only");
  return on;
}

namespace octo_ios {

void net_start() {
  g_link_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
  dispatch_source_set_timer(g_link_timer, dispatch_time(DISPATCH_TIME_NOW, 0), 2 * NSEC_PER_SEC, NSEC_PER_SEC / 2);
  dispatch_source_set_event_handler(g_link_timer, ^{
    const int up = blt2::app::net::local_ipv4().empty() || test_off("BLT2_IOS_LAN_LINK") ? 0 : 1;   // "" = no en* / bridge* address (net_sock.cpp)
    if (blt2::ui::ui_lan_link().exchange(up) != up) std::fprintf(stderr, "[ios] net: LAN link %s\n", up ? "up" : "down");
  });
  dispatch_resume(g_link_timer);
}

}  // namespace octo_ios
