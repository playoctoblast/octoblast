// app20/host/desktop/window_presence.cpp -- see window_presence.h ([v3-voice2] review V5R-P1). The probe and the Windows
// part; macOS lives in window_presence_macos.mm; other systems have SDL's flags only.
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "host/desktop/window_presence.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS] TARGET_OS_OSX / TARGET_OS_IOS
#endif

#if defined(_WIN32)
#include <SDL_syswm.h>
#endif

namespace blt2::host {

WindowPresence WindowPresenceProbe::probe(SDL_Window* w, double now_s) {
  WindowPresence p;
  if (w == nullptr) return WindowPresence{false, "no_window"};
  const Uint32 f = SDL_GetWindowFlags(w);
  if ((f & SDL_WINDOW_HIDDEN) != 0) return WindowPresence{false, "hidden"};
  if ((f & SDL_WINDOW_MINIMIZED) != 0) return WindowPresence{false, "minimized"};
  if (now_s - session_at_ >= kSessionEveryS || now_s < session_at_) {
    session_at_ = now_s;
    session_ = presence_detail::session_state();
  }
  if (session_ == 1) return WindowPresence{false, "locked"};
  if (session_ == 2) return WindowPresence{false, "other_session"};
  const char* why = "";
  if (presence_detail::window_hidden_by_os(w, &why)) return WindowPresence{false, why};
  return p;
}

namespace presence_detail {

#if defined(__APPLE__) && TARGET_OS_OSX   // [IOS-OS] iOS takes the plain "never hidden by the OS" stub below
// window_presence_macos.mm
#elif defined(_WIN32)

namespace {
HWND hwnd_of(SDL_Window* w) {
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if (!SDL_GetWindowWMInfo(w, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return nullptr;
  return info.info.win.window;
}
bool desktop_name(HDESK d, wchar_t* out, DWORD bytes) {
  DWORD need = 0;
  return d != nullptr && GetUserObjectInformationW(d, UOI_NAME, out, bytes, &need) != 0;
}
using DwmGetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
DwmGetWindowAttributeFn dwm_get_window_attribute() {
  // dwmapi from System32 only (no search of the app's folder); Windows 7 without KB2533623 refuses the flag: no cloak
  // check there (Windows 7 has no virtual desktops)
  static const DwmGetWindowAttributeFn fn = []() -> DwmGetWindowAttributeFn {
    HMODULE m = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (m == nullptr) return nullptr;
    return reinterpret_cast<DwmGetWindowAttributeFn>(reinterpret_cast<void (*)()>(GetProcAddress(m, "DwmGetWindowAttribute")));
  }();
  return fn;
}
}  // namespace

bool window_hidden_by_os(SDL_Window* w, const char** why) {
  const HWND h = hwnd_of(w);
  if (h == nullptr) return false;
  if (IsIconic(h)) {
    *why = "minimized";
    return true;
  }
  // another virtual desktop (Windows 10+): DWM cloaks the window
  constexpr DWORD kDwmwaCloaked = 14;   // DWMWA_CLOAKED (dwmapi.h, Windows 8+)
  DWORD cloaked = 0;
  const DwmGetWindowAttributeFn get = dwm_get_window_attribute();
  if (get != nullptr && SUCCEEDED(get(h, kDwmwaCloaked, &cloaked, DWORD(sizeof cloaked))) && cloaked != 0) {
    *why = "cloaked";
    return true;
  }
  return false;
}

void window_order_front(SDL_Window*) {}   // [MAC-60SLOW] test verb: nothing to do here

int session_state() {
  // Win+L and the UAC prompt switch the input desktop to Winlogon, which a user process may not open; a desktop that is
  // not this thread's (another desktop of a desktops tool) is not where our window is either
  HDESK in = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
  if (in == nullptr) return GetLastError() == ERROR_ACCESS_DENIED ? 1 : 0;   // other errors: cannot tell
  wchar_t a[256] = {0}, b[256] = {0};
  const bool named = desktop_name(in, a, DWORD(sizeof a)) && desktop_name(GetThreadDesktop(GetCurrentThreadId()), b, DWORD(sizeof b));
  CloseDesktop(in);
  return named && lstrcmpiW(a, b) != 0 ? 1 : 0;
}

#else

bool window_hidden_by_os(SDL_Window*, const char**) { return false; }
void window_order_front(SDL_Window*) {}
int session_state() { return 0; }

#endif

}  // namespace presence_detail

}  // namespace blt2::host
