// app20/host/desktop/own_key_host.h -- [3.7 Z-ANAHTAR] the system's half of the player's own Claude key (app/own_key.h; docs/v37/Z-ANAHTAR.md):
//
//   | platform | the store                                                             | HTTPS                | file                       |
//   | macOS    | the login keychain, a generic password only this copy of the app reads | NSURLSession         | own_key_apple.mm           |
//   | iOS      | Keychain, "when unlocked, this device only" (in no backup of another)  | NSURLSession         | own_key_apple.mm           |
//   | Windows  | Credential Manager, a generic credential of this user on this computer | WinHTTP              | host/windows/own_key_win.cpp |
//   | Android  | a file only AndroidKeyStore's key opens (AES-GCM, the key stays there) | HttpsURLConnection   | android/src/android_own_key.cpp, OwnKey.java |
//   Linux, Switch, PS4: none, so the page is not there.
//
// The address: https://api.anthropic.com. Only a build that is not a release looks at BLT2_OWN_KEY_API, and takes nothing but http(s)://127.0.0.1:PORT
// from it (the tests' own fake Claude); anything else there means no address at all. A release build does not even have the variable's name in it.
#pragma once

#include <memory>
#include <string>

#include "app/own_key.h"

namespace blt2::host {

std::string own_key_api();                                   // "" = no address (a wrong BLT2_OWN_KEY_API)
const char* own_key_istem();                                 // net/spiker/istem.json (cmake/blt2_istem.cmake puts the file in as it is)
std::string own_key_clipboard();                             // SDL's
// The host for this system, null where there is none. On Android its entry point gives it before the host starts (own_key_give), as with the gallery
std::shared_ptr<app::OwnKeyHost> own_key_host();
void own_key_give(std::shared_ptr<app::OwnKeyHost> h);
#if defined(__APPLE__) || defined(_WIN32)
std::shared_ptr<app::OwnKeyHost> make_system_own_key();
#endif

}  // namespace blt2::host
