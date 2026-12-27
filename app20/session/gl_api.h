// app20/session/gl_api.h -- the OpenGL entry points app20's own GL code calls (SW-2D S2, docs/SW2D_DESIGN.md 5):
// the desktop presenter (host/desktop/gl_present.*), ui_host's GL mode and the readback helper (session/gl_readback.*).
// BLT2_RENDERER=gl builds, and [v3-upscale] the display filters of soft builds (app20/present/).
//
// One table, loaded with SDL_GL_GetProcAddress from the context current on the calling thread. app20 has exactly one
// GL context per process: the host's window context (app mode), or the session's own hidden one when no host made a
// context (CLI mode, the session tests). The melonDS core loads its own glad from that context; imgui_impl_opengl3 has
// its own embedded loader. Every entry point here exists in desktop GL 3.3 core AND in OpenGL ES 3.0, so a GLES
// presenter (the Switch, S3) can use the same table.
//
// This header includes no GL header (the core's glad.h refuses a gl.h included before it, and the system headers
// differ per platform): the signatures use plain C types that match GLenum/GLuint/GLint/GLsizei/GLfloat/GLboolean/
// GLbitfield on every target. The enum values are in session/gl_consts.h (no system GL header either).
#pragma once

#include <cstddef>

#if defined(_WIN32) && !defined(_WIN64)
#define BLT2_GL_CALL __stdcall
#else
#define BLT2_GL_CALL
#endif

namespace blt2::glapi {

struct Api {
  // state
  unsigned int(BLT2_GL_CALL* GetError)(void) = nullptr;
  const unsigned char*(BLT2_GL_CALL* GetString)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* GetIntegerv)(unsigned int, int*) = nullptr;
  void(BLT2_GL_CALL* Enable)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* Disable)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* BlendFuncSeparate)(unsigned int, unsigned int, unsigned int, unsigned int) = nullptr;
  void(BLT2_GL_CALL* BlendEquation)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* Viewport)(int, int, int, int) = nullptr;
  void(BLT2_GL_CALL* Scissor)(int, int, int, int) = nullptr;
  void(BLT2_GL_CALL* ColorMask)(unsigned char, unsigned char, unsigned char, unsigned char) = nullptr;
  void(BLT2_GL_CALL* ClearColor)(float, float, float, float) = nullptr;
  void(BLT2_GL_CALL* Clear)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* PixelStorei)(unsigned int, int) = nullptr;
  void(BLT2_GL_CALL* ReadPixels)(int, int, int, int, unsigned int, unsigned int, void*) = nullptr;
  void(BLT2_GL_CALL* ReadBuffer)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* Finish)(void) = nullptr;
  // textures
  void(BLT2_GL_CALL* GenTextures)(int, unsigned int*) = nullptr;
  void(BLT2_GL_CALL* DeleteTextures)(int, const unsigned int*) = nullptr;
  void(BLT2_GL_CALL* BindTexture)(unsigned int, unsigned int) = nullptr;
  void(BLT2_GL_CALL* ActiveTexture)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* TexParameteri)(unsigned int, unsigned int, int) = nullptr;
  void(BLT2_GL_CALL* TexImage3D)(unsigned int, int, int, int, int, int, int, unsigned int, unsigned int, const void*) = nullptr;
  void(BLT2_GL_CALL* TexSubImage3D)(unsigned int, int, int, int, int, int, int, int, unsigned int, unsigned int,
                                    const void*) = nullptr;
  void(BLT2_GL_CALL* BindSampler)(unsigned int, unsigned int) = nullptr;
  // framebuffers
  void(BLT2_GL_CALL* GenFramebuffers)(int, unsigned int*) = nullptr;
  void(BLT2_GL_CALL* DeleteFramebuffers)(int, const unsigned int*) = nullptr;
  void(BLT2_GL_CALL* BindFramebuffer)(unsigned int, unsigned int) = nullptr;
  void(BLT2_GL_CALL* FramebufferTextureLayer)(unsigned int, unsigned int, unsigned int, int, int) = nullptr;
  unsigned int(BLT2_GL_CALL* CheckFramebufferStatus)(unsigned int) = nullptr;
  // programs
  unsigned int(BLT2_GL_CALL* CreateShader)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* ShaderSource)(unsigned int, int, const char* const*, const int*) = nullptr;
  void(BLT2_GL_CALL* CompileShader)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* GetShaderiv)(unsigned int, unsigned int, int*) = nullptr;
  void(BLT2_GL_CALL* GetShaderInfoLog)(unsigned int, int, int*, char*) = nullptr;
  void(BLT2_GL_CALL* DeleteShader)(unsigned int) = nullptr;
  unsigned int(BLT2_GL_CALL* CreateProgram)(void) = nullptr;
  void(BLT2_GL_CALL* AttachShader)(unsigned int, unsigned int) = nullptr;
  void(BLT2_GL_CALL* LinkProgram)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* GetProgramiv)(unsigned int, unsigned int, int*) = nullptr;
  void(BLT2_GL_CALL* GetProgramInfoLog)(unsigned int, int, int*, char*) = nullptr;
  void(BLT2_GL_CALL* DeleteProgram)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* UseProgram)(unsigned int) = nullptr;
  int(BLT2_GL_CALL* GetUniformLocation)(unsigned int, const char*) = nullptr;
  void(BLT2_GL_CALL* Uniform1i)(int, int) = nullptr;
  void(BLT2_GL_CALL* Uniform4i)(int, int, int, int, int) = nullptr;
  void(BLT2_GL_CALL* Uniform4f)(int, float, float, float, float) = nullptr;
  // drawing
  void(BLT2_GL_CALL* GenVertexArrays)(int, unsigned int*) = nullptr;
  void(BLT2_GL_CALL* DeleteVertexArrays)(int, const unsigned int*) = nullptr;
  void(BLT2_GL_CALL* BindVertexArray)(unsigned int) = nullptr;
  void(BLT2_GL_CALL* DrawArrays)(unsigned int, int, int) = nullptr;
};

// The table for the context current on this thread; nullptr (with one message on stderr) when no context is current
// or an entry point is missing. Loaded on the first call and kept: one context per process (see above).
const Api* get();

// glGetString(name) of the current context, for logs ("" when there is none).
const char* string(unsigned int name);

// [v3-upscale] Forget the table: the next get() loads it again from the context current then. The soft desktop host
// calls it whenever it makes a new GL context (the display filters rebuild the window: host/desktop/sdl_host.cpp), so
// no entry point outlives the GL library SDL unloads with the old window.
void reset();

}  // namespace blt2::glapi
