#!/usr/bin/env python3
# sdl_piglet_config.py <SDL-source-dir>: patch for PacBrew SDL's src/video/ps4/SDL_ps4piglet.c (applied to a COPY of the
# unpacked source by build_sdl.sh; the downloaded folder is never modified).
#
# History: PS4-1b added the variants "sdl" (original PacBrew values) and "sample" (OpenOrbis samples/piglet values).
# Both failed on the console (PS4 Pro, FW 9.00, GoldHEN 2.4b18.9, package category gd = BIG_APP):
#   sample: "sceCompositorInit failure SystemShared 0x0fa00000 VideoShared 0x20000000 VideoPrivate 0 ProcessOrder 1",
#           then "[PIG]C-pglInitializeLibrary:229 - Failed to initialize platform layer!" and "eglGetDisplay: Out of memory!"
#   sdl:    "[PIG]C-pglPlatformInitialize:320 - Load libSceComposite failed -2147352574" (0x80020002, ENOENT), same tail.
# The "Out of memory!" text is only eglGetDisplay's generic message for any failure of pglDisplayCreate.
# PS4-1c: a hint-selected TABLE of configurations (hint SDL_PS4_PIGLET_CONFIG; default "sample"), so one launch can try
# them one after the other, and the configuration Piglet reports back (scePigletGetConfigurationVSH) is logged:
#   sdl         flags 0, processOrder 0, 256/256 MB (PacBrew original)
#   sample      flags COMPOSITE_EXT|FLEXIBLE|0x60, processOrder 1, 250/512 MB, flex 170 MB, 1280x720 (OpenOrbis sample)
#   sample-po0  sample with processOrder 0
#   comp-small  COMPOSITE_EXT|0x60 (no flexible memory), processOrder 1, 64/64 MB
#   sdl-small   sdl with 64/64 MB
#   sample-skip sample | SKIP_APP_INITIALIZATION (0x10)
#   sdl-skip    flags 0x10 only, 256/256 MB
import sys
p = sys.argv[1] + "/src/video/ps4/SDL_ps4piglet.c"
s = open(p).read()
old = """    ps4_pgl_config.systemSharedMemorySize = 256 * 1024 * 1024;
    ps4_pgl_config.videoSharedMemorySize = 256 * 1024 * 1024;
    ps4_pgl_config.drawCommandBufferSize = 1 * 1024 * 1024;
    ps4_pgl_config.lcueResourceBufferSize = 1 * 1024 * 1024;
    ps4_pgl_config.dbgPosCmd_0x40 = 1920;
    ps4_pgl_config.dbgPosCmd_0x44 = 1080;
    ps4_pgl_config.unk_0x5C = 2;
"""
new = """    {
        /* PS4-1c patch: table of Piglet configurations, selected by the hint SDL_PS4_PIGLET_CONFIG */
        const char *variant = SDL_GetHint("SDL_PS4_PIGLET_CONFIG");
        Uint32 vflags = 0;
        Uint32 vpo = 0;
        Uint64 vsys = 256, vvid = 256, vflex = 0;
        int vw = 1920, vh = 1080;
        if (!variant || !*variant) variant = "sample";
        if (SDL_strcmp(variant, "sdl") == 0) {
        } else if (SDL_strcmp(variant, "sample-po0") == 0) {
            vflags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
            vsys = 250; vvid = 512; vflex = 170; vw = 1280; vh = 720;
        } else if (SDL_strcmp(variant, "comp-small") == 0) {
            vflags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | 0x60;
            vpo = 1; vsys = 64; vvid = 64; vw = 1280; vh = 720;
        } else if (SDL_strcmp(variant, "sdl-small") == 0) {
            vsys = 64; vvid = 64;
        } else if (SDL_strcmp(variant, "sample-skip") == 0) {
            vflags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60 | ORBIS_PGL_FLAGS_SKIP_APP_INITIALIZATION;
            vpo = 1; vsys = 250; vvid = 512; vflex = 170; vw = 1280; vh = 720;
        } else if (SDL_strcmp(variant, "sdl-skip") == 0) {
            vflags = ORBIS_PGL_FLAGS_SKIP_APP_INITIALIZATION;
        } else {
            variant = "sample";
            vflags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
            vpo = 1; vsys = 250; vvid = 512; vflex = 170; vw = 1280; vh = 720;
        }
        if (SDL_strcmp(variant, "sample-po0") == 0) vpo = 0;
        SDL_Log("PS4_PigletInit: config variant %s: flags 0x%x processOrder %u system %lluMB video %lluMB flex %lluMB window %dx%d\\n",
                variant, (unsigned)vflags, (unsigned)vpo, (unsigned long long)vsys, (unsigned long long)vvid,
                (unsigned long long)vflex, vw, vh);
        ps4_pgl_config.flags = vflags;
        ps4_pgl_config.processOrder = (uint8_t)vpo;
        ps4_pgl_config.systemSharedMemorySize = vsys * 1024 * 1024;
        ps4_pgl_config.videoSharedMemorySize = vvid * 1024 * 1024;
        ps4_pgl_config.maxMappedFlexibleMemory = vflex * 1024 * 1024;
        ps4_pgl_config.drawCommandBufferSize = 1 * 1024 * 1024;
        ps4_pgl_config.lcueResourceBufferSize = 1 * 1024 * 1024;
        ps4_pgl_config.dbgPosCmd_0x40 = vw;
        ps4_pgl_config.dbgPosCmd_0x44 = vh;
        ps4_pgl_config.dbgPosCmd_0x48 = 0;
        ps4_pgl_config.dbgPosCmd_0x4C = 0;
        ps4_pgl_config.unk_0x5C = 2;
    }
"""
tail_old = """    SDL_Log("PS4_PigletInit: Ok\\n");
"""
tail_new = """    {
        OrbisPglConfig rb;
        SDL_memset(&rb, 0, sizeof(rb));
        rb.size = sizeof(rb);
        if (scePigletGetConfigurationVSH(&rb)) {
            SDL_Log("PS4_PigletInit: Piglet reports flags 0x%x processOrder %u system %lluMB video %lluMB flex %lluMB\\n",
                    (unsigned)rb.flags, (unsigned)rb.processOrder, (unsigned long long)(rb.systemSharedMemorySize >> 20),
                    (unsigned long long)(rb.videoSharedMemorySize >> 20), (unsigned long long)(rb.maxMappedFlexibleMemory >> 20));
        } else {
            SDL_Log("PS4_PigletInit: scePigletGetConfigurationVSH failed\\n");
        }
    }
    SDL_Log("PS4_PigletInit: Ok\\n");
"""
if "SDL_PS4_PIGLET_CONFIG" in s:
    print("already patched"); sys.exit(0)
assert old in s, "SDL_ps4piglet.c config block not found"
assert tail_old in s, "SDL_ps4piglet.c tail not found"
s = s.replace(old, new, 1).replace(tail_old, tail_new, 1)
open(p, "w").write(s)
print("patched", p)

# SDL's own log goes to klog only (PS4_PigletInit lines, config read-back). Mirror it to the file named by the hint
# SDL_PS4_LOGFILE (the probes pass their log path) so the data folder log carries it too.
pv = sys.argv[1] + "/src/video/ps4/SDL_ps4video.c"
v = open(pv).read()
vold = """    sceKernelDebugOutText(0, log_buffer);
    return NULL;
"""
vnew = """    sceKernelDebugOutText(0, log_buffer);
    {   /* PS4-1c patch: mirror to SDL_PS4_LOGFILE */
        const char *lf = SDL_GetHint("SDL_PS4_LOGFILE");
        if (lf && *lf) {
            FILE *f = fopen(lf, "a");
            if (f) { fputs(log_buffer, f); fclose(f); }
        }
    }
    return NULL;
"""
assert vold in v, "SDL_ps4video.c PS4_logCb not found"
open(pv, "w").write(v.replace(vold, vnew, 1))
print("patched", pv)
