// android/src/android_inet_host.h -- [3.7 Y-ANDKUR] whether the phone may create internet rooms (AppConfig::console_inet_host).
//
// The Switch and the PS4 have the same switch (BLT2_SWITCH_INET_HOST, PS4_INET_HOST; ruling 69 F3), on by default since 3.5. Android
// never set it, so the "İnternetten Oyna" screen kept "Oda Kur" greyed with "Bir bilgisayarın kurduğu odaya katılabilirsin." (owner,
// 2 Dec and 16 Dec 2026; Açık İşler O-024 AND-NET-KUR). With it set the phone hosts an internet room on the dedicated server like
// every other host: it is the room's owner (start, kick, "Odayı kapat", "Sahipliği devret" where the server offers them), its seat
// may be elected the match's parent, and host migration hands the room on when it leaves (K1). Nothing runs on the phone for this:
// the room lives on the server, so no thread or server object is added (the LAN room's in-process server is android_lan_host.cpp).
//
// Pure and header-only, so android/tests/inet_host_knob_test.cpp runs it on the desk (android/tools/andkur_hosttest.sh).
#pragma once

#include <cstring>

namespace octo {

// build_default: the CMake option BLT2_ANDROID_INET_HOST (ON in the shipped builds). test_env: the TEST channel's
// BLT2_ANDROID_INET_HOST value (octoblast_test_env.txt or an `am start -e` extra), nullptr when unset and always nullptr in the
// live channel. "off" / "0" turns hosting off, "on" / "1" turns it on; anything else keeps the build default.
inline bool android_inet_host_knob(bool build_default, const char* test_env) {
  if (test_env == nullptr || *test_env == '\0') return build_default;
  if (std::strcmp(test_env, "off") == 0 || std::strcmp(test_env, "0") == 0) return false;
  if (std::strcmp(test_env, "on") == 0 || std::strcmp(test_env, "1") == 0) return true;
  return build_default;
}

}  // namespace octo
