#!/usr/bin/env python3
# sdl_gles2_vbo_patch.py <SDL-source-copy>: [3.5 PS4-CIZIM, PS4-CIZIM-2] patch for PacBrew SDL's
# src/render/opengles2/SDL_render_gles2.c (applied by ps4/tools/build_sdl.sh to a COPY of the unpacked source; the downloaded
# folder is never modified).
#
# History. PS4-CIZIM (03.55): rows of the Tab menu missing and Parti board pieces over the quit card were vertices of an OLDER
# frame: SDL 2.0.18 uploads the queued frame into one of 8 cycled buffers with glBufferSubData into storage last sized by a
# bigger frame. 03.55 made every upload a glBufferData (fresh storage) into a ring of 64. That fixed the rows, but (console,
# 1 Dec 2026 evening) the room board then failed with "GL error 0x505" (out of memory) whenever one upload passed ~880 KB,
# and with the 4 MiB Piglet buffers after one game already at 790 KB: the driver's free memory shrank during the session.
# 64 buffers re-allocated by glBufferData every frame (orphaned storage the driver frees only when it likes) have no fixed
# footprint (reviewer REV-3).
#
# PS4-CIZIM-2 scheme (this patch, together with ps4/src/ps4_draw.h, which never queues more than 192 KiB of ImGui vertices
# between two flushes and splits a single big ImGui command by index range):
#   * a ring of PS4_VBO_RING (16) buffers of PS4_VBO_SLOT (256 KiB) each, allocated ONCE (the first time a slot is used,
#     glBufferData with the slot size) and never resized: 4 MiB of GL buffer storage for the whole session, whatever the UI
#     draws;
#   * every upload that fits rewrites the WHOLE slot: the vertices are copied into a 256 KiB CPU staging block whose tail
#     beyond them is zero, and the whole block goes up with glBufferSubData(0, 256 KiB). No byte of an older upload stays in
#     a slot the draws read, so no older frame can show (draws only read [0, vertsize) of the upload that just went in);
#   * the hint SDL_PS4_VBO_UPLOAD=data (TEST file vbo_upload.txt, the console's second try) uses glBufferData with the same
#     slot size instead of glBufferSubData (the driver may then swap storage, but always of the same size);
#   * an upload bigger than a slot (only possible if something other than ps4_draw.h queues > 64 KiB) goes into ONE extra
#     buffer sized to that upload (glBufferData, exact size) and is counted as "oversize";
#   * SDL_PS4_VboStats() gives the host the ring size, the bytes held, uploads, oversize count and the largest upload, for
#     the ps4_host.log "draw:" lines;
#   * with the hint SDL_PS4_GL_CHECK=1 (the TEST app sets it) a GL error after the upload or the draws makes
#     SDL_RenderFlush return -1 with the GL error code in SDL_GetError(), so ps4_host.log can count it and ps4_draw.h can
#     retry the piece.
# Desktop, Switch, Android and iOS do not use this SDL.
import sys

p = sys.argv[1] + "/src/render/opengles2/SDL_render_gles2.c"
s = open(p).read()
if "PS4-CIZIM-2 VBO" in s:
    print("already patched", p)
    sys.exit(0)

reps = [
    ("""    GLuint vertex_buffers[8];
    size_t vertex_buffer_size[8];
""", """    GLuint vertex_buffers[16];   /* PS4-CIZIM-2 VBO: PS4_VBO_RING fixed-size slots (was 8 grown on demand) */
    size_t vertex_buffer_size[16];
    Uint8 *ps4_vbo_stage;        /* PS4-CIZIM-2 VBO: PS4_VBO_SLOT bytes, zero beyond the last upload */
    size_t ps4_vbo_stage_hw;     /* bytes of the stage that may be non-zero */
    GLuint ps4_vbo_big;          /* the one extra buffer for an upload bigger than a slot (0 = never needed) */
    size_t ps4_vbo_big_size;
"""),
    ("""    if (data->vertex_buffer_size[vboidx] < vertsize) {
        data->glBufferData(GL_ARRAY_BUFFER, vertsize, vertices, GL_STREAM_DRAW);
        data->vertex_buffer_size[vboidx] = vertsize;
    } else {
        data->glBufferSubData(GL_ARRAY_BUFFER, 0, vertsize, vertices);
    }
""", """    /* PS4-CIZIM-2 VBO: fixed slots, every upload rewrites its whole slot (see ps4/patches/sdl_gles2_vbo_patch.py) */
    if (ps4_vbo_mode < 0) {
        const char *m = SDL_GetHint("SDL_PS4_VBO_UPLOAD");
        ps4_vbo_mode = (m && SDL_strcmp(m, "data") == 0) ? 1 : 0;
    }
    ++ps4_vbo_uploads;
    if (vertsize > ps4_vbo_max_upload) ps4_vbo_max_upload = vertsize;
    if (vertsize <= PS4_VBO_SLOT && !data->ps4_vbo_stage) {
        data->ps4_vbo_stage = (Uint8 *) SDL_calloc(1, PS4_VBO_SLOT);
        data->ps4_vbo_stage_hw = 0;
    }
    if (vertsize <= PS4_VBO_SLOT && data->ps4_vbo_stage) {
        SDL_memcpy(data->ps4_vbo_stage, vertices, vertsize);
        if (data->ps4_vbo_stage_hw > vertsize) {
            SDL_memset(data->ps4_vbo_stage + vertsize, 0, data->ps4_vbo_stage_hw - vertsize);
        }
        data->ps4_vbo_stage_hw = vertsize;
        if (data->vertex_buffer_size[vboidx] != PS4_VBO_SLOT || ps4_vbo_mode == 1) {
            if (data->vertex_buffer_size[vboidx] != PS4_VBO_SLOT) {
                ps4_vbo_held += PS4_VBO_SLOT - data->vertex_buffer_size[vboidx];
            }
            data->glBufferData(GL_ARRAY_BUFFER, PS4_VBO_SLOT, data->ps4_vbo_stage, GL_STREAM_DRAW);
            data->vertex_buffer_size[vboidx] = PS4_VBO_SLOT;
        } else {
            data->glBufferSubData(GL_ARRAY_BUFFER, 0, PS4_VBO_SLOT, data->ps4_vbo_stage);
        }
    } else {
        /* bigger than a slot (or no staging memory): the one extra buffer, exact size, fresh storage */
        ++ps4_vbo_oversize;
        if (!data->ps4_vbo_big) {
            data->glGenBuffers(1, &data->ps4_vbo_big);
        }
        data->glBindBuffer(GL_ARRAY_BUFFER, data->ps4_vbo_big);
        data->glBufferData(GL_ARRAY_BUFFER, vertsize, vertices, GL_STREAM_DRAW);
        ps4_vbo_held = ps4_vbo_held - data->ps4_vbo_big_size + vertsize;
        data->ps4_vbo_big_size = vertsize;
    }
"""),
    ("""            data->glDeleteBuffers(SDL_arraysize(data->vertex_buffers), data->vertex_buffers);
            GL_CheckError("", renderer);
""", """            data->glDeleteBuffers(SDL_arraysize(data->vertex_buffers), data->vertex_buffers);
            GL_CheckError("", renderer);
            if (data->ps4_vbo_big) {   /* PS4-CIZIM-2 VBO */
                data->glDeleteBuffers(1, &data->ps4_vbo_big);
            }
            SDL_free(data->ps4_vbo_stage);
            data->ps4_vbo_stage = NULL;
            ps4_vbo_held = 0;
"""),
]
for old, new in reps:
    assert s.count(old) == 1, "SDL_render_gles2.c: block not found once: " + old.splitlines()[0]
    s = s.replace(old, new, 1)

# the counters and the host's read-out, before GLES2_RunCommandQueue
fn_old = """static int
GLES2_RunCommandQueue(SDL_Renderer * renderer, SDL_RenderCommand *cmd, void *vertices, size_t vertsize)
"""
fn_new = """/* PS4-CIZIM-2 VBO: ring geometry and counters (one renderer per process on the PS4) */
#define PS4_VBO_RING 16
#define PS4_VBO_SLOT (256u * 1024u)
static int ps4_vbo_mode = -1;            /* 0 = glBufferSubData of the whole slot, 1 = glBufferData of the slot size */
static size_t ps4_vbo_held = 0;          /* GL buffer bytes allocated by the ring and the extra buffer */
static unsigned ps4_vbo_uploads = 0, ps4_vbo_oversize = 0;
static size_t ps4_vbo_max_upload = 0;
void SDL_PS4_VboStats(int *ring, unsigned *slot_bytes, unsigned *held_bytes, unsigned *uploads, unsigned *oversize,
                      unsigned *max_upload, int *mode);
void SDL_PS4_VboStats(int *ring, unsigned *slot_bytes, unsigned *held_bytes, unsigned *uploads, unsigned *oversize,
                      unsigned *max_upload, int *mode)
{
    if (ring) *ring = PS4_VBO_RING;
    if (slot_bytes) *slot_bytes = PS4_VBO_SLOT;
    if (held_bytes) *held_bytes = (unsigned) ps4_vbo_held;
    if (uploads) *uploads = ps4_vbo_uploads;
    if (oversize) *oversize = ps4_vbo_oversize;
    if (max_upload) *max_upload = (unsigned) ps4_vbo_max_upload;
    if (mode) *mode = ps4_vbo_mode;
}

""" + fn_old
assert s.count(fn_old) == 1, "SDL_render_gles2.c: GLES2_RunCommandQueue not found once"
s = s.replace(fn_old, fn_new, 1)
assert "vertex_buffers[16]" in s and "PS4_VBO_RING 16" in s

# GL error check at the end of GLES2_RunCommandQueue (hint SDL_PS4_GL_CHECK=1): the function's last statement before the
# success return is the end of the command loop; the error is reported through the return value (SDL_RenderFlush).
tail_old = """        cmd = cmd->next;
    }

    return GL_CheckError("", renderer);
}
"""
tail_new = """        cmd = cmd->next;
    }

#if SDL_VIDEO_DRIVER_PS4
    if (!data->debug_enabled && SDL_GetHintBoolean("SDL_PS4_GL_CHECK", SDL_FALSE)) {   /* PS4-CIZIM-2 VBO: report GL errors */
        GLenum e = data->glGetError();
        if (e != GL_NO_ERROR) {
            int guard = 16;
            while (data->glGetError() != GL_NO_ERROR && --guard > 0) {}
            return SDL_SetError("GLES2_RunCommandQueue: GL error 0x%X (vertex bytes %u)", (unsigned)e, (unsigned)vertsize);
        }
    }
#endif
    return GL_CheckError("", renderer);
}
"""
if s.count(tail_old) == 1:
    s = s.replace(tail_old, tail_new, 1)
else:
    raise SystemExit("SDL_render_gles2.c: end of GLES2_RunCommandQueue not found once")
open(p, "w").write(s)
print("patched", p, "(PS4-CIZIM-2 VBO: ring 16 x 256 KiB)")

# Piglet variant "sample-1080-big": sample-1080 with a 4 MiB draw command buffer and a 4 MiB LCUE resource buffer instead of
# 1 MiB each. PS4-CIZIM-2: the PS4 host's default (main_ps4.cpp; the TEST file piglet_config.txt = sample-1080 goes back).
pv = sys.argv[1] + "/src/video/ps4/SDL_ps4piglet.c"
v = open(pv).read()
if '"sample-1080-big"' not in v:
    anchor = """        } else if (SDL_strcmp(variant, "sample-1080") == 0) {
"""
    assert v.count(anchor) == 1, "SDL_ps4piglet.c: sample-1080 branch not found (run sdl_present_patch.py first)"
    add = """        } else if (SDL_strcmp(variant, "sample-1080-big") == 0) {
            /* PS4-CIZIM: sample-1080 with 4 MiB command / LCUE buffers (below) */
            vflags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
            vpo = 1; vsys = 250; vvid = 512; vflex = 170; vw = 1920; vh = 1080;
"""
    v = v.replace(anchor, add + anchor, 1)
    old = """        ps4_pgl_config.drawCommandBufferSize = 1 * 1024 * 1024;
        ps4_pgl_config.lcueResourceBufferSize = 1 * 1024 * 1024;
"""
    new = """        {   /* PS4-CIZIM: 4 MiB for sample-1080-big, 1 MiB (PacBrew / OpenOrbis sample value) otherwise */
            const Uint32 bufmb = (SDL_strcmp(variant, "sample-1080-big") == 0) ? 4 : 1;
            ps4_pgl_config.drawCommandBufferSize = bufmb * 1024 * 1024;
            ps4_pgl_config.lcueResourceBufferSize = bufmb * 1024 * 1024;
            SDL_Log("PS4_PigletInit: drawCommandBufferSize %u MiB, lcueResourceBufferSize %u MiB\\n", (unsigned)bufmb, (unsigned)bufmb);
        }
"""
    assert v.count(old) == 1, "SDL_ps4piglet.c: command buffer lines not found once"
    v = v.replace(old, new, 1)
    open(pv, "w").write(v)
    print("patched", pv, "(PS4-CIZIM sample-1080-big)")
