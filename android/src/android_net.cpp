// android/src/android_net.cpp -- AND-8: the network side of the phone (docs/v35/AND-8.md).
//
// OctoblastActivity polls nativeNetActivity() twice a second and holds
//   * a Wi-Fi low-latency lock (WIFI_MODE_FULL_LOW_LATENCY, API 29+; high-performance before) while the UI is in a network room:
//     the phone's Wi-Fi power saving otherwise holds incoming packets for up to a beacon interval or more, which the lockstep
//     turns into a late frame for every station;
//   * a MulticastLock while the LAN list is open (LAN discovery; some Wi-Fi chips drop broadcast frames without one).
// What the UI does comes from app20/ui/net_activity.h (ui::draw sets it every frame). The activity's network callback reports
// whether a Wi-Fi or Ethernet link is up (nativeLanLink); the mobile LAN screen then says "Wi-Fi bağlı değil" at once.
//
// AND-9: while the phone's own LAN server runs (android_lan_host.cpp) and the phone is in a room, the value is 3 = host: both locks
// (the room's low latency, and the MulticastLock so the discovery's broadcast probes of the other devices reach the server).
// AND-11: not in the server's idle minute after its room closed (AND9-3), and the activity takes no lock in the background (AND8-4).
//
// TEST channel only (octoblast_test_env.txt): BLT2_ANDROID_NET_LOCKS=off takes no lock at all (the lock-off side of the RTT
// comparison), BLT2_ANDROID_LAN_LINK=off reports the link as down (the Wi-Fi-off screen without switching the phone's Wi-Fi off:
// the test phone is reached by adb over that Wi-Fi). The live channel never reads them.
#include <android/log.h>
#include <jni.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string>

#include "app/net_sock.h"
#include "ui/net_activity.h"

bool android_lan_hosting();   // android_lan_host.cpp

namespace {

std::atomic<int> g_link_real{-1};   // what the activity's callback said last (-1: nothing yet)

#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
bool test_off(const char*) { return false; }
#else
bool test_off(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr && std::strcmp(v, "off") == 0;
}
#endif

// the name of the interface that holds `ip` ("" when none): for the log line only (no address is logged)
std::string iface_of(const std::string& ip) {
  std::string out;
  ifaddrs* list = nullptr;
  if (ip.empty() || getifaddrs(&list) != 0) return out;
  for (const ifaddrs* a = list; a != nullptr; a = a->ifa_next) {
    if (a->ifa_addr == nullptr || a->ifa_addr->sa_family != AF_INET || a->ifa_name == nullptr) continue;
    char buf[INET_ADDRSTRLEN] = {};
    const auto* sa = reinterpret_cast<const sockaddr_in*>(a->ifa_addr);
    if (inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof buf) != nullptr && ip == buf) {
      out = a->ifa_name;
      break;
    }
  }
  freeifaddrs(list);
  return out;
}

void publish_link() {
  const int real = g_link_real.load();
  const int shown = (real >= 0 && test_off("BLT2_ANDROID_LAN_LINK")) ? 0 : real;
  if (blt2::ui::ui_lan_link().exchange(shown) != shown) {
    const std::string ip = blt2::app::net::local_ipv4();
    const std::string ifn = iface_of(ip);
    // logcat directly: the first callback can come before android_main.cpp has sent stderr to the log
    __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] net: LAN link %s%s; local_ipv4 is on %s", shown == 1 ? "up" : shown == 0 ? "down" : "unknown",
                 shown != real ? " (test: BLT2_ANDROID_LAN_LINK=off)" : "", ip.empty() ? "no interface" : (ifn.empty() ? "?" : ifn.c_str()));
  }
}

}  // namespace

extern "C" JNIEXPORT jint JNICALL Java_com_octoblast_app_OctoblastActivity_nativeNetActivity(JNIEnv*, jclass) {
  publish_link();   // a test variable read from the env file after the first callback still applies
  if (test_off("BLT2_ANDROID_NET_LOCKS")) return -1;
  const int ui = blt2::ui::ui_net_activity().load(std::memory_order_relaxed);
  // AND-9: this phone's server runs. AND-11 (AND9-3): only while the phone is in a room; the server's idle minute after its room
  // closed holds no lock (the UI's own value: the LAN list's MulticastLock, or none)
  if (ui == int(blt2::ui::NetActivity::Room) && android_lan_hosting()) return 3;
  return ui;
}

extern "C" JNIEXPORT void JNICALL Java_com_octoblast_app_OctoblastActivity_nativeLanLink(JNIEnv*, jclass, jboolean up) {
  g_link_real.store(up ? 1 : 0);
  publish_link();
}
