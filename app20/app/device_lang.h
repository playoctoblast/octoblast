// app20/app/device_lang.h -- [3.7 S-DIL] ruling 489: the app's language at the very first start.
//
// The app speaks Turkish and English. A new install (no settings file yet) follows the device's FIRST preferred language: Turkish -> "tr",
// anything else, or a device that gives no answer -> "en". The host fills AppConfig::device_language (host/common/device_language.h, and the
// Switch's and the PS4's own system call); AppMachine writes the result into the settings file like a language the player chose, so a later
// change of the device's language changes nothing. A settings file that is there is never touched by this rule (no key = "tr", as before).
#pragma once

#include <string>
#include <string_view>

namespace blt2::app {

// `device`: a language tag ("tr", "tr-TR", "tr_TR.UTF-8") or a list, the most preferred first ("sv,tr"); "" = no answer.
inline std::string first_language(std::string_view device) {
  size_t i = 0;
  while (i < device.size() && device[i] == ' ') ++i;
  size_t n = i;
  while (n < device.size() && ((device[n] >= 'a' && device[n] <= 'z') || (device[n] >= 'A' && device[n] <= 'Z'))) ++n;
  const std::string_view w = device.substr(i, n - i);   // the language subtag of the first entry
  return w.size() == 2 && (w[0] == 't' || w[0] == 'T') && (w[1] == 'r' || w[1] == 'R') ? "tr" : "en";
}

}  // namespace blt2::app
