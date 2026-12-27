#!/usr/bin/env python3
# sdl_ps4_shaders_patch.py <SDL-source-copy>: 3.7 Y-SDLGOLGE (docs/v37/Y-SDLGOLGE.md, owner ruling 373) for PacBrew SDL's
# src/video/ps4/shaders/ (applied by ps4/tools/build_sdl.sh to a COPY of the unpacked source; the downloaded folder is never
# modified).
#
# Why: PacBrew SDL 2.0.18 ships 10 precompiled Piglet shader binaries (the default vertex shader and 9 fragment shaders) that
# SDL's GLES2 renderer loads with glShaderBinary on the PS4. They share author, date and header with blobs known to have come
# from Sony's shader compiler, so they are most likely Sony-compiler output (16 Dec 2026 research; ruling 368: no Sony SDK
# tool or its output by our hand). ps4/sdl_shaders/gen/ holds our own builds of the same 10 programs, compiled from SDL's own
# GLES2 text with no Sony tool (ps4/sdl_shaders/tools/gen_sdl_shaders.py). This script copies them over PacBrew's files: the
# same file names, symbols and declarations (`const char PS4_SHADER_X[N]`, `const int PS4_SHADER_X_LENGTH = N`), so
# SDL_ps4opengles_shaders.c and everything that links the symbols (ps4/src/ps4_gpu_filter.cpp) build unchanged.
# Checks: the generated set matches its SHA256SUMS, and PacBrew's folder holds exactly the files we replace (a different SDL
# drop stops the build instead of mixing blobs). ps4/tools/check_sdl_shaders.py then proves no PacBrew blob is linked.
import hashlib
import os
import sys

GEN = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'sdl_shaders', 'gen')
MARK = 'Y-SDLGOLGE'

sh = os.path.join(sys.argv[1], 'src', 'video', 'ps4', 'shaders')
have = sorted(x for x in os.listdir(sh) if x.startswith('ps4_shader_') and x.endswith(('.c', '.h')))
ours = sorted(x for x in os.listdir(GEN) if x.startswith('ps4_shader_') and x.endswith(('.c', '.h')))
if have != ours:
    sys.exit('sdl_ps4_shaders_patch: FAIL: PacBrew shaders/ holds %s, ps4/sdl_shaders/gen has %s' % (have, ours))
sums = {}
for ln in open(os.path.join(GEN, 'SHA256SUMS')):
    h, n = ln.split()
    sums[n] = h
for n in ours:
    if hashlib.sha256(open(os.path.join(GEN, n), 'rb').read()).hexdigest() != sums.get(n):
        sys.exit('sdl_ps4_shaders_patch: FAIL: ps4/sdl_shaders/gen/%s does not match its SHA256SUMS' % n)
if all(MARK in open(os.path.join(sh, n), encoding='latin-1').read() for n in have):
    print('already patched', sh)
    sys.exit(0)
for n in ours:
    with open(os.path.join(GEN, n), 'rb') as f, open(os.path.join(sh, n), 'wb') as g:
        g.write(f.read())
print('sdl_ps4_shaders_patch: %d PacBrew shader files replaced by ps4/sdl_shaders/gen (%d programs)' % (len(ours),
                                                                                                     len(ours) // 2))
