// android/src/android_inet_host.cpp -- [3.7 Y-ANDKUR] AppConfig::console_inet_host on Android (see android_inet_host.h).
//
// host/desktop/main_desktop.cpp calls blt2_android_inet_host() once at start (Android only) and puts the answer into
// AppConfig::console_inet_host: AppMachine::can_host_internet() then enables the internet screen's "Oda Kur" and the seat's
// `parent` capability, as on the Switch and the PS4. The build default is the CMake option BLT2_ANDROID_INET_HOST (ON);
// TEST channel only: BLT2_ANDROID_INET_HOST=off|on in octoblast_test_env.txt overrides it (the join-only control of the gates).
#include <android/log.h>

#include <cstdlib>

#include "android_inet_host.h"

#ifndef BLT2_ANDROID_INET_HOST
#define BLT2_ANDROID_INET_HOST 1
#endif

bool blt2_android_inet_host() {
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  const char* env = nullptr;   // the live app reads no test variable
#else
  const char* env = std::getenv("BLT2_ANDROID_INET_HOST");
#endif
  const bool on = octo::android_inet_host_knob(BLT2_ANDROID_INET_HOST != 0, env);
  __android_log_print(ANDROID_LOG_INFO, "octoblast", "[android] inethost: %s (build default %s%s)", on ? "on, the phone creates internet rooms" : "off, joins only",
                      BLT2_ANDROID_INET_HOST != 0 ? "on" : "off", env != nullptr && *env != '\0' ? ", test: BLT2_ANDROID_INET_HOST" : "");
  return on;
}
