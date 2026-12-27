#!/usr/bin/env python3
# sdl_ps4pad_patch.py <SDL-source-copy>: [3.5 PS4-KOL] replaces PacBrew SDL 2.0.18's src/joystick/ps4/SDL_sysjoystick.c in a COPY of the
# unpacked source (ps4/tools/build_sdl.sh applies it after the other patches; the downloaded folder is never modified) with
# ps4/patches/sdl_ps4_joystick.c: hot-plug (SDL_JOYDEVICEADDED / REMOVED), a pad table keyed by login user, the `connected` flag, a
# neutral state while a pad is away, PS4_PadInfo() for the host. Why and what: the header of that file, docs/v35/PS4-KOL.md.
# Refuses (exit 1) when the file it replaces is not the one it was written against.
import hashlib
import os
import sys

STOCK_SHA256 = "5e9b39f75d938ce2f078ed3d6992f5b9dd64c939fd4f22c4036506db75772fae"   # PacBrew SDL bf797a5 src/joystick/ps4/SDL_sysjoystick.c
here = os.path.dirname(os.path.abspath(__file__))
dst = os.path.join(sys.argv[1], "src/joystick/ps4/SDL_sysjoystick.c")
new = open(os.path.join(here, "sdl_ps4_joystick.c"), "rb").read()
old = open(dst, "rb").read()
if old == new:
    print("already patched", dst)
    sys.exit(0)
if hashlib.sha256(old).hexdigest() != STOCK_SHA256:
    sys.stderr.write("sdl_ps4pad_patch: %s is not the stock file this patch was written against (sha256 %s)\n" % (dst, hashlib.sha256(old).hexdigest()))
    sys.exit(1)
open(dst, "wb").write(new)
print("patched", dst)
