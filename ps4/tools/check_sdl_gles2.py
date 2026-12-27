#!/usr/bin/env python3
# check_sdl_gles2.py <SDL-source> [--expect-unpatched]: PS4-8 round 5 static checks of the SDL copy build_sdl.sh compiles.
#
# 1. NULLTEX (0105 crashed in GLES2_SetTextureScaleMode on a wrapper texture without driverdata): every call in SDL_render.c
#    that hands a texture to the driver (renderer->X(renderer, texture ...)) must be reached only for a texture that carries
#    driverdata: the enclosing function tests texture->native BEFORE the call (forward or swap to the native texture), or the
#    call is on the documented allow list (CreateTexture on the native-format branch; DestroyTexture, whose GLES2 driver checks
#    its driverdata, verified below). With --expect-unpatched the pristine source must fail exactly on SDL_SetTextureScaleMode
#    (proves the check sees the 0105 crash path).
# 2. Shader paths without the Orbis shader compiler (PacBrew's precompiled binaries, src/video/ps4/shaders): the GCN code of
#    each fragment binary is decoded (Sea Islands encoding: VINTRP, MIMG, VOP1/VOP2, EXP; anything else = unknown = FAIL) into
#    what it exports per channel. Then, for every texture format the patched renderer advertises and for RGBA32 (ImGui's atlas,
#    converted by SDL to the closest advertised format with alpha), the shader that SetCopyState picks for a draw to the WINDOW
#    must sample the texture, keep its alpha and multiply every channel by the vertex colour (alpha formats), or sample it with
#    alpha 1 (no-alpha formats). The TEXTURE_ABGR binary must still decode as the solid shader (else the r4 premise changed).
import os, re, struct, sys

src = sys.argv[1]
expect_unpatched = "--expect-unpatched" in sys.argv
fails, notes = [], []

# ---------- 1. driver calls with a texture ----------
R = open(os.path.join(src, "src/render/SDL_render.c")).read()
funcs = [(m.start(), m.group(1)) for m in re.finditer(r"^(?:static\s+)?(?:[A-Za-z_][\w \*]*\n)?(\w+)\s*\([^;{]*\)\s*\n\{", R, re.M)]
def enclosing(pos):
    name, start = "?", 0
    for s, n in funcs:
        if s <= pos: name, start = n, s
    return name, start
ALLOW = {("SDL_CreateTexture", "CreateTexture"), ("SDL_DestroyTextureInternal", "DestroyTexture"),
         ("SDL_DestroyTexture", "DestroyTexture")}
bad = []
for m in re.finditer(r"renderer->(\w+)\(renderer,\s*texture\b", R):
    fn, start = enclosing(m.start())
    body = R[start:m.start()]
    if (fn, m.group(1)) in ALLOW: continue
    if "texture->native" in body or "texture = texture->native" in body: continue
    bad.append("%s -> renderer->%s" % (fn, m.group(1)))
# (body = the text BEFORE the call: SDL 2.0.18's SDL_SetTextureScaleMode tests texture->native only after it, so it fails)
bad = sorted(set(bad))
G = open(os.path.join(src, "src/render/opengles2/SDL_render_gles2.c")).read()
d = re.search(r"\nGLES2_DestroyTexture\(SDL_Renderer \*renderer, SDL_Texture \*texture\)\n\{(.*?)\n\}", G, re.S)
if not d or "if (tdata) {" not in d.group(1): fails.append("GLES2_DestroyTexture no longer checks its driverdata")
sm = re.search(r"\nGLES2_SetTextureScaleMode\(.*?\)\n\{(.*?)\n\}", G, re.S)
sm_guard = bool(sm and "if (!data) {" in sm.group(1) and sm.group(1).find("if (!data) {") < sm.group(1).find("data->"))
if expect_unpatched:
    if bad != ["SDL_SetTextureScaleMode -> renderer->SetTextureScaleMode"]:
        fails.append("pristine source: expected exactly the SDL_SetTextureScaleMode finding, got %s" % bad)
    if sm_guard: fails.append("pristine source unexpectedly has the GLES2_SetTextureScaleMode guard")
else:
    if bad: fails.append("driver reached with a wrapper texture: " + "; ".join(bad))
    if not sm_guard: fails.append("GLES2_SetTextureScaleMode has no NULL-driverdata guard before its first use")
notes.append("driver calls with a texture: %d, unguarded %d (%s)" % (len(re.findall(r"renderer->\w+\(renderer,\s*texture\b", R)),
             len(bad), "; ".join(bad) or "none"))

# ---------- 2. precompiled shader binaries ----------
SH = os.path.join(src, "src/video/ps4/shaders")
def load(name):
    t = open(os.path.join(SH, "ps4_shader_fragment_%s.c" % name)).read()
    m = re.search(r"\[(\d+)\]\s*=\s*\{(.*?)\};", t, re.S)
    b = bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", m.group(2)))
    assert len(b) == int(m.group(1)), name
    return b
def decode(b):
    n = struct.unpack_from("<I", b, 12)[0]
    c = b[16 + n:]
    i = c.find(b"Shdr")
    assert i >= 0, "no Shdr"
    pos, end = i + 0x58, c.find(b"\x00\x00\x81\xbf", i + 0x58)
    assert end > 0, "no s_endpgm"
    w = [struct.unpack_from("<I", c, k)[0] for k in range(pos, end, 4)]
    v, out, k, unknown = {}, None, 0, []
    CONST = {0xF0: "0.5", 0xF2: "1", 0x80: "0"}
    def opnd(x, lit=None):
        if x >= 256: return v.get(x - 256, "v%d?" % (x - 256))
        if x == 0xFF: return "lit%08x" % lit
        return CONST.get(x, "s%d" % x)
    while k < len(w):
        x = w[k]
        if x >> 23 in (0x17D, 0x17F):                    # SOP1 / SOPP (scalar setup, waitcnt)
            k += 2 if (x >> 23 == 0x17D and x & 0xFF == 0xFF) else 1; continue
        if x >> 26 == 0x32:                              # VINTRP
            vd, op, at, ch = (x >> 18) & 0xFF, (x >> 16) & 3, (x >> 10) & 0x3F, (x >> 8) & 3
            if op in (0, 1): v[vd] = "attr%d.%s" % (at, "xyzw"[ch])
            else: unknown.append("vintrp op %d" % op)
            k += 1; continue
        if x >> 26 == 0x3C:                              # MIMG
            op, dmask, y = (x >> 18) & 0x7F, (x >> 8) & 0xF, w[k + 1]
            if op != 0x20 or dmask not in (0x7, 0xF): unknown.append("mimg op %#x dmask %#x" % (op, dmask))
            vaddr, vdata = y & 0xFF, (y >> 8) & 0xFF
            coord = v.get(vaddr, "?").split(".")[0]
            chans = [j for j in range(4) if dmask >> j & 1]   # IMAGE_SAMPLE writes the enabled channels to consecutive VGPRs
            for n, j in enumerate(chans): v[vdata + n] = "tex.%s" % "rgba"[j]
            notes_coord.append(coord)
            k += 2; continue
        if x >> 25 == 0x3F:                              # VOP1
            vd, op, s0 = (x >> 17) & 0xFF, (x >> 9) & 0xFF, x & 0x1FF
            lit = w[k + 1] if s0 == 0xFF else None
            if op == 1: v[vd] = opnd(s0, lit)            # V_MOV_B32
            else: unknown.append("vop1 op %d" % op)
            k += 2 if s0 == 0xFF else 1; continue
        if x >> 31 == 0:                                 # VOP2
            op, vd, s1, s0 = (x >> 25) & 0x3F, (x >> 17) & 0xFF, (x >> 9) & 0xFF, x & 0x1FF
            lit = w[k + 1] if s0 == 0xFF else None
            a, bb = opnd(s0, lit), v.get(s1, "v%d?" % s1)
            if op == 8: v[vd] = "%s*%s" % (a, bb)        # V_MUL_F32
            elif op == 0x2F: v[vd] = (a, bb)             # V_CVT_PKRTZ_F16_F32
            else: unknown.append("vop2 op %d" % op)
            k += 2 if s0 == 0xFF else 1; continue
        if x >> 26 == 0x3E:                              # EXP
            en, tgt, compr, y = x & 0xF, (x >> 4) & 0x3F, (x >> 10) & 1, w[k + 1]
            if tgt != 0 or en != 0xF: unknown.append("exp target %d en %#x" % (tgt, en))
            r = [v.get(y & 0xFF), v.get((y >> 8) & 0xFF), v.get((y >> 16) & 0xFF), v.get((y >> 24) & 0xFF)]
            out = list(r[0]) + list(r[1]) if compr else r
            k += 2; continue
        unknown.append("word %08x" % x); k += 1
    return out, unknown
notes_coord = []
SHADERS = ["solid", "texture_abgr", "texture_argb", "texture_rgb", "texture_bgr"]
dec = {}
for s in SHADERS:
    notes_coord.clear()
    try:
        out, unk = decode(load(s))
    except Exception as e:
        out, unk = None, ["decode error %s" % e]
    if unk or not out: fails.append("shader %s: cannot decode (%s)" % (s, "; ".join(unk) or "no export"))
    # name the varyings: the attribute that feeds the sampler is the texture coordinate, the other one the vertex colour
    coord = notes_coord[0] if notes_coord else None
    if out:
        out = [str(o).replace(coord + ".", "uv.") if coord else str(o) for o in out]
        out = [re.sub(r"attr\d+\.", "col.", o) for o in out]
    dec[s] = out
    notes.append("shader %-12s exports %s" % (s, out))
col = ["col.x", "col.y", "col.z", "col.w"]
def is_solid(o): return o == col
def samples(o, swap, alpha_one):
    want = ["tex.b", "tex.g", "tex.r"] if swap else ["tex.r", "tex.g", "tex.b"]
    want = ["%s*%s" % (t, c) for t, c in zip(want, col[:3])]
    want.append(col[3] if alpha_one else "tex.a*col.w")
    norm = lambda e: "*".join(sorted(e.split("*")))
    return o is not None and [norm(e) for e in o] == [norm(e) for e in want]
if dec.get("solid") and not is_solid(dec["solid"]): fails.append("the SOLID binary does not export the vertex colour")
abgr_solid = dec.get("texture_abgr") is not None and is_solid(dec["texture_abgr"])
if not abgr_solid: notes.append("NOTE: the TEXTURE_ABGR binary is no longer the solid shader (the r4 premise changed)")
# what SetCopyState picks for a draw to the window (renderer->target == NULL), per texture format
cs = re.search(r"static int\nSetCopyState\(.*?\n\}\n", G, re.S).group(0)
win = cs[cs.find("    } else {\n        switch (texture->format)"):]
pick = dict(re.findall(r"case SDL_PIXELFORMAT_(\w+):\s*\n\s*sourceType = GLES2_IMAGESOURCE_(\w+);", win))
drv = re.search(r"GLES2_RenderDriver = \{.*?\{(.*?)\}", G, re.S).group(1)
fmts = re.findall(r"SDL_PIXELFORMAT_(\w+)", drv)
patched_drop = "PS4-8 r4 ABGR" in G
adv = [f for f in fmts if not (patched_drop and f == "ABGR8888")]
ALPHA = {"ARGB8888", "ABGR8888"}
def check_format(f, label):
    st = pick.get(f)
    sh = {"TEXTURE_ABGR": "texture_abgr", "TEXTURE_ARGB": "texture_argb", "TEXTURE_RGB": "texture_rgb",
          "TEXTURE_BGR": "texture_bgr"}.get(st or "")
    o = dec.get(sh) if sh else None
    swap = sh in ("texture_argb", "texture_rgb")
    ok = o is not None and samples(o, swap, f not in ALPHA)
    notes.append("window draw of %-8s %s -> %s: %s" % (f, label, st, "OK" if ok else "WRONG (%s)" % o))
    return ok
bad_fmt = [f for f in adv if not check_format(f, "(advertised)")]
# RGBA32 (= ABGR8888 here): native if advertised, else SDL's closest advertised format with alpha
rgba_native = "ABGR8888" if "ABGR8888" in adv else next((f for f in adv if f in ALPHA), None)
if not rgba_native or not check_format(rgba_native, "(RGBA32 -> %s)" % rgba_native): bad_fmt.append("RGBA32")
if expect_unpatched:
    if "ABGR8888" not in bad_fmt: fails.append("pristine source: expected the ABGR8888 window path to be WRONG")
elif bad_fmt:
    fails.append("textured window draws that do not sample correctly: %s" % ", ".join(bad_fmt))

for n in notes: print("  " + n)
if fails:
    for f in fails: print("check_sdl_gles2: FAIL: " + f)
    sys.exit(1)
print("check_sdl_gles2: %s: OK" % ("pristine source shows the 0105 crash path and the K-FONT shader path" if expect_unpatched
                                   else "no wrapper texture reaches the driver; every window textured draw samples correctly"))
