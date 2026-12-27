// app20/host/desktop/display_clock.cpp -- see display_clock.h: Windows and Android (macOS and iOS have their own files), nothing elsewhere.
// Both systems show whole pictures: the compositor takes the newest one at its refresh, so a frame only has to be there just before. Asked
// once per present. Built only so far, not measured on a device (docs/v37/X-60HZ2.md): BLT2_XD_LOCK=1 or watch.
#if defined(__APPLE__)
#include <TargetConditionals.h>
#else
#include "host/desktop/display_clock.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "session/xd_lock.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
#elif defined(__ANDROID__)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <SDL.h>
#include <dlfcn.h>
#include <time.h>
#endif

namespace blt2::host {
namespace {

#if defined(_WIN32)

// The refresh the desktop compositor was last at, on the session's clock.
bool last_refresh(double* at) {
  using TimingInfo = HRESULT(WINAPI*)(HWND, DWM_TIMING_INFO*);
  static const TimingInfo timing_info = [] {
    HMODULE m = LoadLibraryA("dwmapi.dll");
    return m != nullptr ? reinterpret_cast<TimingInfo>(reinterpret_cast<void*>(GetProcAddress(m, "DwmGetCompositionTimingInfo"))) : nullptr;
  }();
  if (timing_info == nullptr) return false;
  DWM_TIMING_INFO ti{};
  ti.cbSize = sizeof ti;
  LARGE_INTEGER now, per_s;
  if (FAILED(timing_info(nullptr, &ti)) || ti.qpcVBlank == 0 || !QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&per_s)) return false;
  *at = session::xd::now_s() + (double(ti.qpcVBlank) - double(now.QuadPart)) / double(per_s.QuadPart);
  return true;
}

#elif defined(__ANDROID__)

// The compositor's next deadline: what is there by then is in its next picture. EGL_ANDROID_get_frame_timestamps, Android 8 and newer.
bool last_refresh(double* at) {
  struct Egl {
    decltype(&eglGetCurrentDisplay) display = nullptr;
    decltype(&eglGetCurrentSurface) surface = nullptr;
    decltype(&eglSurfaceAttrib) attrib = nullptr;
    PFNEGLGETCOMPOSITORTIMINGANDROIDPROC timing = nullptr;
    EGLSurface on = EGL_NO_SURFACE;   // the surface the timestamps are turned on for
  };
  static Egl e = [] {
    Egl r;
    if (void* lib = dlopen("libEGL.so", RTLD_NOW)) {
      r.display = reinterpret_cast<decltype(r.display)>(dlsym(lib, "eglGetCurrentDisplay"));
      r.surface = reinterpret_cast<decltype(r.surface)>(dlsym(lib, "eglGetCurrentSurface"));
      r.attrib = reinterpret_cast<decltype(r.attrib)>(dlsym(lib, "eglSurfaceAttrib"));
      const auto ext = reinterpret_cast<decltype(&eglQueryString)>(dlsym(lib, "eglQueryString"));
      const auto proc = reinterpret_cast<decltype(&eglGetProcAddress)>(dlsym(lib, "eglGetProcAddress"));
      const char* list = ext != nullptr && r.display != nullptr ? ext(r.display(), EGL_EXTENSIONS) : nullptr;
      if (proc != nullptr && list != nullptr && std::strstr(list, "EGL_ANDROID_get_frame_timestamps") != nullptr)
        r.timing = reinterpret_cast<PFNEGLGETCOMPOSITORTIMINGANDROIDPROC>(proc("eglGetCompositorTimingANDROID"));
    }
    return r;
  }();
  if (e.timing == nullptr || e.surface == nullptr || e.attrib == nullptr) return false;
  const EGLDisplay d = e.display();
  const EGLSurface s = e.surface(EGL_DRAW);
  if (d == EGL_NO_DISPLAY || s == EGL_NO_SURFACE) return false;
  if (s != e.on) {
    if (e.attrib(d, s, EGL_TIMESTAMPS_ANDROID, EGL_TRUE) != EGL_TRUE) return false;
    e.on = s;
  }
  const EGLint name = EGL_COMPOSITE_DEADLINE_ANDROID;
  EGLnsecsANDROID deadline = 0;
  timespec now{};
  if (e.timing(d, s, 1, &name, &deadline) != EGL_TRUE || deadline <= 0 || clock_gettime(CLOCK_MONOTONIC, &now) != 0) return false;
  *at = session::xd::now_s() + (double(deadline) - (double(now.tv_sec) * 1e9 + double(now.tv_nsec))) * 1e-9;
  return true;
}

#else
bool last_refresh(double*) { return false; }
#endif

}  // namespace

double DisplayClock::frame(const Frame& f) {
  double at = 0;
  if (!failed_ && !last_refresh(&at)) {
    failed_ = true;   // once is enough
    std::fprintf(stderr, "[xd] no display clock on this device: the game keeps its own pace\n");
  }
  if (!failed_) session::xd::g_hub.refresh(at);
  return std::max(0.0, f.gpu_s);
}

void DisplayClock::stop() {
  failed_ = false;
  session::xd::g_hub.display_changed();
}

}  // namespace blt2::host
#endif  // not Apple
