// app20/session/gl_readback.h -- the one GL -> CPU pixel helper of BLT2_RENDERER=gl builds (SW-2D S2,
// docs/SW2D_DESIGN.md 5 "FrameView change"). It serves:
//   * the session's screen hashes (hash_screens: SessionConfig::frame_hashes, BLT2_SCREEN_HASH_LOG) and the debug
//     "framebuffer" command: read_ds_screens on the GL renderer's output texture array;
//   * the host's --shot / `shot` verb / AppRequests::screenshot_name: read_window on the back buffer before the swap.
// Off the play path: a readback is a synchronous GPU round trip. Both use an FBO + glReadPixels, which desktop GL 3.3
// core and OpenGL ES 3.0 both have (no glGetTexImage). Main/emulation thread only, with the context current.
// No GL header here (see session/gl_api.h).
#pragma once

#include <cstdint>
#include <vector>

namespace blt2::glrb {

// The two DS screens of a GL_TEXTURE_2D_ARRAY (RGBA8, 256x192, layer 0 = top, layer 1 = bottom; the core's
// GLRenderer::GetOutputTexture) as the software renderer's words: 0xFFRRGGBB, row 0 = the top line of the screen
// (the core renders line y into texture row y). `top` and `bottom` hold 256*192 words each. The current framebuffer
// bindings and pack state are restored. False: no context / entry points, or the texture is not a complete
// attachment.
bool read_ds_screens(uint32_t tex_array, uint32_t* top, uint32_t* bottom);

// The default framebuffer's back buffer (w x h pixels, the drawable size) as RGBA bytes with row 0 = the top of the
// window (GL's origin is bottom-left: rows are flipped) and alpha forced to 255, like SDL_RenderReadPixels into
// SDL_PIXELFORMAT_RGBA32 of the SDL_Renderer host. Call after drawing and before SDL_GL_SwapWindow.
bool read_window(int w, int h, std::vector<uint8_t>* rgba);

// Readbacks done so far in this process (the session logs the first one during a room session: slow path).
uint64_t readback_count();

}  // namespace blt2::glrb
