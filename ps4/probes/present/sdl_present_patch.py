#!/usr/bin/env python3
# sdl_present_patch.py <SDL-source-copy>: PS4-5 addition on top of ps4/patches/sdl_piglet_config.py (run that one first, on
# the same COPY; the downloaded source is never modified). Adds the Piglet configuration "sample-1080": the console-proven
# "sample" values (flags COMPOSITE_EXT|FLEXIBLE|0x60, processOrder 1, 250/512 MB, flex 170 MB) with a 1920x1080 output
# instead of 1280x720, so the 1080p GL phase of the present spike renders a real 1080p surface.
import sys
p = sys.argv[1] + "/src/video/ps4/SDL_ps4piglet.c"
s = open(p).read()
if '"sample-1080"' in s:
    print("already patched"); sys.exit(0)
anchor = """        } else {
            variant = "sample";
"""
assert "SDL_PS4_PIGLET_CONFIG" in s, "run ps4/patches/sdl_piglet_config.py first"
assert anchor in s, "SDL_ps4piglet.c: variant table tail not found"
add = """        } else if (SDL_strcmp(variant, "sample-1080") == 0) {
            /* PS4-5 patch: the sample values with a 1920x1080 output */
            vflags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
            vpo = 1; vsys = 250; vvid = 512; vflex = 170; vw = 1920; vh = 1080;
"""
open(p, "w").write(s.replace(anchor, add + anchor, 1))
print("patched", p, "(sample-1080)")
