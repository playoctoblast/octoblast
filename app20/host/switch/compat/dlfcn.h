// app20/host/switch/compat/dlfcn.h -- build shim for the core tree's frontend/glad/glad.c on the Switch (SW-2D S2;
// BLT2_RENDERER=gl builds only, on glad.c's include path only).
//
// devkitA64's newlib has no <dlfcn.h>. glad.c includes it for gladLoadGL(), which opens libGL by name; app20 never
// calls gladLoadGL: the session and the host load glad with gladLoadGLLoader(SDL_GL_GetProcAddress). These stand-ins
// only let glad.c compile and link unchanged: were gladLoadGL ever called, dlopen fails and it returns 0.
#pragma once

#define RTLD_LAZY 0x1
#define RTLD_NOW 0x2
#define RTLD_GLOBAL 0x100
#define RTLD_LOCAL 0

static inline void* dlopen(const char* file, int mode) {
  (void)file;
  (void)mode;
  return 0;
}

static inline void* dlsym(void* handle, const char* name) {
  (void)handle;
  (void)name;
  return 0;
}

static inline int dlclose(void* handle) {
  (void)handle;
  return 0;
}
