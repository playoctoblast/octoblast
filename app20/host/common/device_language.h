// app20/host/common/device_language.h -- [3.7 S-DIL] the device's first preferred language for AppConfig::device_language, through SDL: Mac,
// iPhone / iPad (NSLocale.preferredLanguages), Windows (GetUserPreferredUILanguages), Android (the app's configuration). SDL's Switch and PS4
// ports have no answer: those hosts ask the system themselves (host/switch/main_switch.cpp, ps4/src/main_ps4.cpp).
// Tests: SDL's own hint, SDL_PREFERRED_LOCALES=tr in the environment, answers instead of the device.
// Header only, for the SDL hosts (not app_config_fill.h, which stays free of SDL).
#pragma once

#include <SDL.h>

#include <string>

namespace blt2::host::common {

// "tr", "en", "sv", ... ; "" = the device gives no answer. Needs no SDL_Init.
inline std::string device_language() {
  std::string first;
  if (SDL_Locale* l = SDL_GetPreferredLocales()) {
    if (l[0].language != nullptr) first = l[0].language;
    SDL_free(l);
  }
  return first;
}

}  // namespace blt2::host::common
