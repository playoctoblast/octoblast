// app20/host/desktop/own_key_host.cpp -- see own_key_host.h ([3.7 Z-ANAHTAR]).
#include "host/desktop/own_key_host.h"

#include <SDL.h>

#include <cstdlib>
#include <cstring>

#include "app/app_api.h"

namespace blt2::host {

namespace {
constexpr const char* kClaude = "https://api.anthropic.com";

std::shared_ptr<app::OwnKeyHost>& given() {
  static std::shared_ptr<app::OwnKeyHost> h;
  return h;
}

#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
bool loopback(const std::string& s) {   // http(s)://127.0.0.1:PORT and nothing behind it
  for (const char* head : {"http://127.0.0.1:", "https://127.0.0.1:"}) {
    const size_t n = std::strlen(head);
    if (s.compare(0, n, head) == 0) return s.size() > n && s.size() <= n + 5 && s.find_first_not_of("0123456789", n) == std::string::npos;
  }
  return false;
}
#endif
}  // namespace

std::string own_key_api() {
#if !(defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE)
  if (const char* t = std::getenv("BLT2_OWN_KEY_API"); t != nullptr && *t != '\0') return loopback(t) ? std::string(t) : std::string();
#endif
  return kClaude;
}

std::string own_key_clipboard() {
  char* t = SDL_GetClipboardText();
  if (t == nullptr) return {};
  std::string s(t);
  std::memset(t, 0, s.size());
  SDL_free(t);
  return s;
}

void own_key_give(std::shared_ptr<app::OwnKeyHost> h) { given() = std::move(h); }

std::shared_ptr<app::OwnKeyHost> own_key_host() {
#if defined(__APPLE__) || defined(_WIN32)
  if (!given()) given() = make_system_own_key();
#endif
  return given();
}

}  // namespace blt2::host
