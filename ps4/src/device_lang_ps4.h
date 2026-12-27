// ps4/src/device_lang_ps4.h -- [3.7 S-DIL] the PS4's system language for the first start (app/device_lang.h). The PS4's SDL has no locale
// answer; the system service gives a number (sceSystemServiceParamGetInt, ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG = 1; the values are
// ORBIS_SYSTEM_PARAM_LANG_* of OpenOrbis' orbis/_types/sys_service.h: 19 = Turkish). main_ps4.cpp calls it the way it reads the time zone.
#pragma once

#include <cstdint>

namespace blt2::ps4lang {

constexpr int32_t kParamLang = 1;
constexpr int32_t kLangTurkish = 19;

// The call's result (0 = success) and value -> a tag for app::first_language; "" = no answer. The app has two languages, so every other
// value reads "en".
inline const char* tag(int32_t rc, int32_t value) { return rc != 0 ? "" : value == kLangTurkish ? "tr" : "en"; }

}  // namespace blt2::ps4lang
