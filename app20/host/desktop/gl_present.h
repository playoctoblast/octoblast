// app20/host/desktop/gl_present.h -- the GL presenter of the DS screens (SW-2D S2, docs/SW2D_DESIGN.md 5 "Presenter";
// BLT2_RENDERER=gl builds, and [v3-upscale] the GL present mode of soft builds while a display filter is on).
//
// Two textured quads sampling a GL_TEXTURE_2D_ARRAY (layer 0 = top screen, layer 1 = bottom), the nearest texel chosen
// in integer arithmetic (the same picture on every GPU, see kFs), opaque, into the host's DS rect: the GL counterpart
// of SdlHost's two SDL_RenderCopy calls. The texture is the GL renderer's output (session::FrameView::Kind::
// GlTextureArray: no CPU pixels, no upload) or the presenter's own array filled from CPU pixels (the stub session's
// test patterns, ui_host's placeholder). Every draw sets the state it needs (framebuffer 0, viewport = the drawable,
// its program and vertex array, texture unit 0, no blend/scissor) and leaves program, vertex array and texture
// unbound: the core sets its own state for each of its passes, and imgui_impl_opengl3 saves and restores what it
// changes.
//
// Shared by the desktop host (host/desktop/sdl_host.cpp) and the Switch host (host/switch/main_switch.cpp,
// docs/SW2D_S2_SWITCH.md). The GLSL version line follows the current context: desktop GL 3.3 core or OpenGL ES 3.x
// (es(); the same shader bodies, the same integer texel picking, so both give the same pixels).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ui/ui_input.h"   // UiRect

namespace blt2::host {

class GlDsPresenter {
 public:
  // Program, vertex array and the CPU-pixel texture array. The context must be current. False + `error` on failure.
  bool init(std::string* error);
  void shutdown();   // the context must still be current
  bool ready() const { return program_ != 0; }
  bool es() const { return es_; }   // the context is OpenGL ES (known after init)

  // CPU pixels (0xAARRGGBB words, 256x192 each) into the presenter's own texture array (texture 0 in draw()).
  void upload(const uint32_t* top, const uint32_t* bottom);
  // Layer 0 of `tex_array` into `a`, layer 1 into `b` (framebuffer pixels, y down); tex_array 0 = the uploaded array.
  void draw(uint32_t tex_array, const UiRect& a, const UiRect& b, int fb_w, int fb_h);
  // A solid rectangle blended over the frame (src-alpha / one-minus-src-alpha, like SDL_BLENDMODE_BLEND).
  void fill(const UiRect& r, uint32_t rgb, uint8_t alpha, int fb_w, int fb_h);
  // [v3-upscale] the texture draw(0, ...) samples: the presenter's own array (the display filters read it too)
  uint32_t own_texture() const { return own_tex_; }

 private:
  void quad(const UiRect& r, int fb_w, int fb_h);
  uint32_t program_ = 0, vao_ = 0, own_tex_ = 0;
  bool es_ = false;
  std::vector<uint32_t> swizzle_;   // ES uploads: 0xAARRGGBB words as R,G,B,A bytes
  int u_rect_ = -1, u_tex_ = -1, u_layer_ = -1, u_color_ = -1, u_solid_ = -1, u_dst_ = -1, u_fbh_ = -1;
};

}  // namespace blt2::host
