// android/src/android_lan_host.cpp -- AND-9: the phone hosts Wi-Fi (LAN) rooms (docs/v35/AND-9.md).
//
// The Switch's way (ruling 69 F4, host/switch/lan_host_switch.h): the C++ LAN server app20/lansrv (lobby, discovery, relay
// with K1, party, automatic L, the voice hub) runs INSIDE the app on its own thread over POSIX sockets, because an Android app
// cannot spawn the desktop's blt2-server child. This file is the app's relay child on Android:
//   * RelayChild::supported() is false here (no child process) and make_relay_child() returns lan_host_switch's in-process
//     server object (portable apart from its __SWITCH__ parts: on Android it uses a std::thread, getentropy and
//     CLOCK_BOOTTIME). The app then sees available() = true, so the LAN screen offers "Oda Kur" (AppMachine::can_host_lan,
//     AND-OS) and host_lan() starts the server with the desktop child's options (port, advertise IP, K1 + hostmig, party,
//     idle exit 60 s).
//   * android/CMakeLists.txt leaves app/relay_child.cpp (the desktop child process) out of this app's blt2_app library and
//     builds this file and the server instead. The room identity's file list is unchanged (app20/lansrv and host/switch are
//     outside it, as for the Switch, whose room class is the desktop static too).
//   * android_lan_hosting() says whether the server runs: android_net.cpp then reports "host" to OctoblastActivity, which holds
//     the Wi-Fi low-latency lock and the MulticastLock (the discovery's broadcast probes must reach the phone's server).
// TEST channel only (octoblast_test_env.txt): BLT2_ANDROID_LAN_HOST=off gives the null object (join only, no "Oda Kur").
#include <android/log.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include "app/app_api.h"
#include "host/switch/lan_host_switch.h"

namespace {

std::mutex g_mu;
blt2::app::RelayChild* g_live = nullptr;   // the app's relay child while it exists (one per process: host_loop.cpp)

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
bool host_test_off() { return false; }
#else
bool host_test_off() {
  const char* v = std::getenv("BLT2_ANDROID_LAN_HOST");
  return v != nullptr && std::strcmp(v, "off") == 0;
}
#endif

class NoHost final : public blt2::app::RelayChild {
 public:
  bool available() const override { return false; }
  bool ensure_local_server(const blt2::app::RelayChildOptions&, const std::function<void(const std::string&)>&,
                           std::string* error) override {
    if (error) *error = "LAN hosting is off (test: BLT2_ANDROID_LAN_HOST=off)";
    return false;
  }
  bool running() const override { return false; }
  void stop() override {}
};

// the in-process server, registered for android_lan_hosting() while it lives
class AndroidLanHost final : public blt2::app::RelayChild {
 public:
  explicit AndroidLanHost(std::unique_ptr<blt2::app::RelayChild> in) : in_(std::move(in)) {
    std::lock_guard<std::mutex> g(g_mu);
    g_live = this;
  }
  ~AndroidLanHost() override {
    {
      std::lock_guard<std::mutex> g(g_mu);
      if (g_live == this) g_live = nullptr;
    }
    in_.reset();   // stops a running server (lan_host_switch: stop() in its destructor)
  }
  bool available() const override { return in_->available(); }
  std::string connect_host() const override { return in_->connect_host(); }
  bool ensure_local_server(const blt2::app::RelayChildOptions& opt, const std::function<void(const std::string&)>& log,
                           std::string* error) override {
    return in_->ensure_local_server(opt, log, error);
  }
  bool running() const override { return in_->running(); }
  void stop() override { in_->stop(); }

 private:
  std::unique_ptr<blt2::app::RelayChild> in_;
};

}  // namespace

namespace blt2::app {

bool RelayChild::supported() { return false; }   // no blt2-server child process on Android

std::unique_ptr<RelayChild> make_relay_child() {
  if (host_test_off()) {
    __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] lanhost: off (test: BLT2_ANDROID_LAN_HOST=off), joins only");
    return std::make_unique<NoHost>();
  }
  switch_host::lan_host::Options o;
  o.bind_ip = "0.0.0.0";
  o.loopback_probe = true;   // the own lobby connection by 127.0.0.1 when it works, else the phone's LAN address
  o.core = -2;               // no core pinning off the Switch
  // [3.6 H-095] o.voice_talkers stays 0 = lansrv::kDefaultVoiceTalkers (7, ruling 153): the one default of every host type
  o.build_note = "android in-process LAN server (AND-9)";
  return std::make_unique<AndroidLanHost>(switch_host::lan_host::make_relay_child(o));
}

}  // namespace blt2::app

// android_net.cpp: the server runs (a hosted room, or its idle minute after the room closed)
bool android_lan_hosting() {
  std::lock_guard<std::mutex> g(g_mu);
  return g_live != nullptr && g_live->running();
}
