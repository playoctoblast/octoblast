// app20/ui/licences/licence_data.h -- [3.7 V-LISANS] the licences of everything inside this program, for the About (Hakkında) screen.
// licence_data.cpp is generated from tools/licences/components.json (tools/licences/licences.py generate), the one list that also
// makes THIRD_PARTY_NOTICES.md and the LICENSES folder of every package.
#pragma once

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

// the desktop packages carry the server program (blt2-server) as well: its licence (AGPL) and its Rust crates
#if defined(__SWITCH__) || defined(__PS4__) || defined(__ANDROID__) || (defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
#define BLT2_LICENCES_SERVER 0
#else
#define BLT2_LICENCES_SERVER 1
#endif

namespace blt2::ui::licences {

enum : unsigned {
  kProductMac = 1u << 0,
  kProductWindows = 1u << 1,
  kProductSwitch = 1u << 2,
  kProductPs4 = 1u << 3,
  kProductAndroid = 1u << 4,
  kProductIos = 1u << 5,
  kProductServer = 1u << 6,   // the server kit: no screen
};

struct Component {
  const char* id;        // "melonds"
  const char* title;     // name and version
  const char* licence;   // "MIT"
  const char* by;        // copyright holders, "" when none
  const char* where;     // what it does here
  const char* url;
  unsigned products;
  const char* text[3];   // the notice, then the full licence texts; nullptr when fewer
};

extern const Component kComponents[];
extern const int kComponentCount;
extern const char* const kSourceUrl;

// the product this program is (a Linux desk build shows the Mac's list)
constexpr unsigned this_product() {
#if defined(__SWITCH__)
  return kProductSwitch;
#elif defined(__PS4__)
  return kProductPs4;
#elif defined(__ANDROID__)
  return kProductAndroid;
#elif defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
  return kProductIos;
#elif defined(_WIN32)
  return kProductWindows;
#else
  return kProductMac;
#endif
}

}  // namespace blt2::ui::licences
