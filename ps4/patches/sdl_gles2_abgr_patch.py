#!/usr/bin/env python3
# sdl_gles2_abgr_patch.py <SDL-source-copy>: PS4-8 round 4 patch for PacBrew SDL's src/render/opengles2/SDL_render_gles2.c
# (applied by ps4/tools/build_sdl.sh to a COPY of the unpacked source; the downloaded folder is never modified).
#
# Why (K-FONT, the owner's TV picture of package 0104: every glyph of the app's own UI a solid block): without the Orbis shader
# compiler (libSceShaccVSH is not loaded on a retail console: no "loading shacc module" line in sdl_log.txt), SDL's GLES2
# renderer uses PacBrew's precompiled shader binaries (src/video/ps4/shaders/). The binary for
# GLES2_SHADER_FRAGMENT_TEXTURE_ABGR is byte for byte the SOLID shader (456 bytes, its embedded source reads
# "void main() { gl_FragColor = v_color; }"): an ABGR8888 texture is never sampled. ImGui's font atlas is SDL_PIXELFORMAT_RGBA32
# (= ABGR8888 on this little-endian CPU; imgui_impl_sdlrenderer2.cpp), so every glyph quad was filled with the text colour,
# while the DS screens (ARGB8888: the ARGB binary samples correctly) and ImGui's shapes (the atlas' white pixel) looked right.
# Fix: when the precompiled binaries are in use, the renderer does not advertise ABGR8888. SDL_CreateTexture then picks the
# closest advertised format (ARGB8888) and converts on every upload (SDL's own non-native texture path: SDL_UpdateTexture with
# or without a rectangle, Lock/Unlock), and the ARGB binary samples it with its alpha. One SDL_Log line says so.
# With the shader compiler present nothing changes.
import sys

p = sys.argv[1] + "/src/render/opengles2/SDL_render_gles2.c"
s = open(p).read()
if "PS4-8 r4 ABGR" in s:
    print("already patched", p)
    sys.exit(0)
old = """    value = 0;
    data->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &value);
    renderer->info.max_texture_width = value;
"""
new = """#if SDL_VIDEO_DRIVER_PS4
    if (!PS4_PigletShaccAvailable()) {   /* PS4-8 r4 ABGR: PacBrew's precompiled TEXTURE_ABGR binary is the SOLID shader */
        Uint32 i, n = 0;
        for (i = 0; i < renderer->info.num_texture_formats; ++i) {
            if (renderer->info.texture_formats[i] != SDL_PIXELFORMAT_ABGR8888) {
                renderer->info.texture_formats[n++] = renderer->info.texture_formats[i];
            }
        }
        renderer->info.num_texture_formats = n;
        SDL_Log("GLES2_CreateRenderer: precompiled shaders (no shacc): ABGR8888 textures are converted to ARGB8888 "
                "(the TEXTURE_ABGR binary is the solid shader)\\n");
    }
#endif
    value = 0;
    data->glGetIntegerv(GL_MAX_TEXTURE_SIZE, &value);
    renderer->info.max_texture_width = value;
"""
assert s.count(old) == 1, "SDL_render_gles2.c: GL_MAX_TEXTURE_SIZE block not found exactly once"
s = s.replace(old, new, 1)
inc = '#include "SDL_hints.h"\n'
assert inc in s, "SDL_render_gles2.c: SDL_hints.h include not found"
s = s.replace(inc, inc + '#include "SDL_log.h" /* PS4-8 r4 */\n', 1)

# PS4-8 round 5 (package 0105 crashed right after Ana ekran: SIGSEGV reading NULL+0x1c, rbx = GL_LINEAR, rip
# GLES2_SetTextureScaleMode, called from SDL_SetTextureScaleMode <- ImGui_ImplSDLRenderer2_UpdateTexture). With ABGR8888 no
# longer advertised, an RGBA32 texture is a WRAPPER (no driverdata) around a native ARGB8888 texture, and SDL 2.0.18's
# SDL_SetTextureScaleMode calls the driver for the wrapper first. GLES2_SetTextureScaleMode then reads data->yuv (offset 0x1c)
# of a NULL GLES2_TextureData. Two changes, both in this copy only:
#   * SDL_SetTextureScaleMode (SDL_render.c): the driver is called only for a texture without a native one (upstream SDL's
#     later form); a wrapper forwards to its native texture.
#   * GLES2_SetTextureScaleMode: returns at once for a texture without driverdata (defence in depth, one SDL_Log line), and
#     marks the bound-texture state as trashed (it binds the texture on unit 0 behind the draw state's back).
# Every other SDL_render.c entry that reaches the driver with a texture already uses the native one or tolerates a NULL
# driverdata (GLES2_DestroyTexture checks it): ps4/tools/check_sdl_gles2.py audits that on every build.
# Also (diagnostics): the first textured draw that SetCopyState sends to the TEXTURE_ABGR binary (= the solid shader) while the
# precompiled binaries are in use logs one line (texture and target formats). On the screen this cannot happen any more
# (no ABGR8888 texture exists); a draw into a render target of the SAME format picks it ("formats match") and would be solid.
old_sm = """    GLES2_RenderData *renderdata = (GLES2_RenderData *) renderer->driverdata;
    GLES2_TextureData *data = (GLES2_TextureData *) texture->driverdata;
    GLenum glScaleMode = (scaleMode == SDL_ScaleModeNearest) ? GL_NEAREST : GL_LINEAR;
"""
new_sm = """    GLES2_RenderData *renderdata = (GLES2_RenderData *) renderer->driverdata;
    GLES2_TextureData *data = (GLES2_TextureData *) texture->driverdata;
    GLenum glScaleMode = (scaleMode == SDL_ScaleModeNearest) ? GL_NEAREST : GL_LINEAR;

    if (!data) {   /* PS4-8 r5 NULLTEX: a wrapper texture (its native one carries the GL texture); 0105 crashed here */
        static int logged;
        if (!logged++) {
            SDL_Log("GLES2_SetTextureScaleMode: texture without driverdata (format 0x%x, native %p): ignored\\n",
                    (unsigned)texture->format, (void *)texture->native);
        }
        return;
    }
    renderdata->drawstate.texture = NULL;  /* PS4-8 r5: glBindTexture below trashes the bound-texture state */
"""
assert s.count(old_sm) == 1, "SDL_render_gles2.c: GLES2_SetTextureScaleMode prologue not found exactly once"
s = s.replace(old_sm, new_sm, 1)
old_cs = """    return SetDrawState(data, cmd, sourceType);
}

static int
GLES2_RunCommandQueue("""
new_cs = """#if SDL_VIDEO_DRIVER_PS4
    if (sourceType == GLES2_IMAGESOURCE_TEXTURE_ABGR && !PS4_PigletShaccAvailable()) {   /* PS4-8 r5 diagnostics */
        static int logged;
        if (!logged++) {
            SDL_Log("GLES2 SetCopyState: a textured draw uses the precompiled TEXTURE_ABGR binary (= the SOLID shader): texture "
                    "format 0x%x, target %s 0x%x\\n", (unsigned)texture->format, renderer->target ? "texture" : "window",
                    renderer->target ? (unsigned)renderer->target->format : 0u);
        }
    }
#endif
    return SetDrawState(data, cmd, sourceType);
}

static int
GLES2_RunCommandQueue("""
assert s.count(old_cs) == 1, "SDL_render_gles2.c: end of SetCopyState not found exactly once"
s = s.replace(old_cs, new_cs, 1)
open(p, "w").write(s)
print("patched", p)

r = sys.argv[1] + "/src/render/SDL_render.c"
t = open(r).read()
old_r = """    renderer = texture->renderer;
    renderer->SetTextureScaleMode(renderer, texture, scaleMode);
    texture->scaleMode = scaleMode;
    if (texture->native) {
        return SDL_SetTextureScaleMode(texture->native, scaleMode);
    }
    return 0;
"""
new_r = """    renderer = texture->renderer;
    texture->scaleMode = scaleMode;
    if (texture->native) {   /* PS4-8 r5 NULLTEX: a wrapper has no driverdata; only its native texture reaches the driver */
        return SDL_SetTextureScaleMode(texture->native, scaleMode);
    }
    renderer->SetTextureScaleMode(renderer, texture, scaleMode);
    return 0;
"""
assert "PS4-8 r5 NULLTEX" not in t, "SDL_render.c: already patched"
assert t.count(old_r) == 1, "SDL_render.c: SDL_SetTextureScaleMode body not found exactly once"
open(r, "w").write(t.replace(old_r, new_r, 1))
print("patched", r)
