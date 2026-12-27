#!/usr/bin/env python3
# check_elf_nulltex.py < objdump -d --no-show-raw-insn <eboot ELF>: PS4-8 round 5 check on the LINKED program (build_app.sh).
# Package 0105 crashed in GLES2_SetTextureScaleMode reading NULL+0x1c: SDL_SetTextureScaleMode called the driver for a wrapper
# texture (no driverdata) before forwarding to its native texture. ps4/patches/sdl_gles2_abgr_patch.py fixes both functions;
# this proves the fix is what got linked (SDL_Texture: renderer at 0x28, native at 0x30, driverdata at 0x70 in SDL 2.0.18):
#   * SDL_SetTextureScaleMode reads texture->native (0x30) before its indirect call of renderer->SetTextureScaleMode (0x98);
#   * GLES2_SetTextureScaleMode tests the register it loads texture->driverdata (0x70(%rsi)) into before any use of it.
# With --expect-crash it must FAIL on both (run on the 0105 ELF's disassembly to prove the check sees the crash).
import re, sys

expect_crash = "--expect-crash" in sys.argv
funcs, cur = {}, None
for line in sys.stdin:
    m = re.match(r"^[0-9a-f]+ <([^>]+)>:", line)
    if m:
        cur = m.group(1); funcs[cur] = []; continue
    if cur and line.strip(): funcs[cur].append(line.rstrip())
fails = []
f = funcs.get("SDL_SetTextureScaleMode")
if not f: fails.append("SDL_SetTextureScaleMode not found")
else:
    call = next((i for i, l in enumerate(f) if re.search(r"(call|jmp)q?\s+\*0x98\(%r\w+\)", l)), None)
    nat = next((i for i, l in enumerate(f) if "0x30(%r" in l), None)
    if call is None: fails.append("SDL_SetTextureScaleMode: no indirect call through 0x98 (renderer->SetTextureScaleMode)")
    elif nat is None or nat > call:
        fails.append("SDL_SetTextureScaleMode calls the driver before it reads texture->native (the 0105 crash path)")
g = funcs.get("GLES2_SetTextureScaleMode")
if not g: fails.append("GLES2_SetTextureScaleMode not found")
else:
    ld = next(((i, m.group(1)) for i, l in enumerate(g) for m in [re.search(r"movq?\s+0x70\(%rsi\),\s*%(r\w+)", l)] if m), None)
    if not ld: fails.append("GLES2_SetTextureScaleMode: no load of texture->driverdata (0x70(%rsi))")
    else:
        i0, reg = ld
        use = next((i for i in range(i0 + 1, len(g)) if re.search(r"\(%%%s[,)]" % reg, g[i])), None)
        test = next((i for i in range(i0 + 1, len(g)) if re.search(r"test\w*\s+%%%s,\s*%%%s\b" % (reg, reg), g[i])), None)
        if use is not None and (test is None or test > use):
            fails.append("GLES2_SetTextureScaleMode uses texture->driverdata (%%%s) before testing it for NULL" % reg)
if expect_crash:
    if len(fails) != 2:
        print("check_elf_nulltex: FAIL: expected both findings on the crashing ELF, got %s" % fails); sys.exit(1)
    print("check_elf_nulltex: the crashing ELF shows both NULL-driverdata paths: OK"); sys.exit(0)
if fails:
    for x in fails: print("check_elf_nulltex: FAIL: " + x)
    sys.exit(1)
print("NULL-driverdata check: SDL_SetTextureScaleMode forwards wrappers before the driver call, "
      "GLES2_SetTextureScaleMode tests its driverdata: OK")
