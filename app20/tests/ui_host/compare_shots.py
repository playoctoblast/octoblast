#!/usr/bin/env python3
"""compare_shots.py -- the ui_host screenshot matrix of a BLT2_RENDERER=gl build against a soft build (SW-2D S2).

  python3 app20/tests/ui_host/compare_shots.py --soft BUILD_SOFT/ui_host --gl BUILD_GL/ui_host --out DIR
          [--sizes 1280x720,1920x1080,...] [--states home,match,...] [--keep]

Every state file of tests/ui_host/states (or the named ones) at every size (shots.sh's six by default) is rendered by both
binaries with `--headless --shot STATE WxH FILE` (fixed UI time 2.0 s: spinners and fades are frame-exact) and compared
pixel by pixel on RGB. The GL side is OpenGL (imgui_impl_opengl3 + the host's DS presenter) on a hidden 1x window. The
soft side is, by default (--soft-ref accel), the soft build's ACCELERATED SDL_Renderer on a hidden 1x window
(UI_HOST_ACCEL=1; Metal on macOS = what the soft app shows the player); --soft-ref software compares with the dummy
driver's software renderer (what shots.sh makes in CI), whose own rasteriser puts every edge and the bilinear background
half a pixel elsewhere, so it is outside any useful tolerance (numbers below).

Tolerance (SW-2D S2, documented here and in docs/SW2D_DESIGN.md "S2 status"), per screenshot, RGB:
  * the DS rect (the placeholder test pattern, both screens): a pixel may differ only
      - by at most MAX_FLAT_DELTA (a translucent UI layer over the DS picture, e.g. the Tab menu: blend rounding), or
      - on a texel-edge tie line: a pixel column (row) whose centre falls exactly on a texel edge at a non-integer
        scale, i.e. (2*px + 1) * 256 % (2*w) == 0 (rows: 192 and the screen's height). The GL presenter picks the texel
        floor((p + 0.5) * 256 / w) in integer arithmetic (host/desktop/gl_present.cpp), the same on every GPU; the
        SDL_Renderer interpolates float coordinates and lands on either side of such an edge. Every other DS pixel
        must be identical: anything else is a presenter bug, not antialiasing.
  * the UI (everything else): at most MAX_UI_PCT percent of its pixels may differ at all; a differing pixel inside an
    antialiased edge (some neighbour within 1 px differs from it by more than 8 in the soft image) may differ by up
    to MAX_UI_DELTA (GPU rasterisation of ImGui's triangles by two backends), every other ("flat") one by at most
    MAX_FLAT_DELTA (blend rounding).
Measured 2026-10-21 on the M1 Pro (OpenGL 4.1 Metal vs the SDL Metal renderer), all 100 state files x 6 sizes = 600
screenshots: worst UI 0.026 % of the pixels differ, by at most 2 on an edge and 1 on a flat pixel; DS rect: 0 bad
pixels, tie lines only (up to 6,367 pixels at 2560x1440). The limits leave headroom for other GPUs (the Windows VM,
the Air) without hiding a layout change: a moved widget changes far more than 2 % of the pixels, or flat pixels by
far more than 3. Against the software renderer (--soft-ref software) 58-84 % of the pixels differ (flat pixels by up
to 234): that reference is for looking, not for a gate.
Exit status 0 = every screenshot within the tolerance; the per-image numbers go to DIR/compare.json and stdout.
Never commit the PNGs (CLAUDE.md rule 3): they show the UI only (no game pixels), but they are build output.
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SIZES = ["1280x720", "1920x1080", "2560x1440", "1280x800", "960x720", "1366x690"]
MAX_UI_PCT = 2.0        # percent of the image's pixels outside the DS rect that may differ at all
MAX_UI_DELTA = 255      # edge pixels: any difference (coverage)
MAX_FLAT_DELTA = 3      # flat pixels (and DS pixels under a translucent UI layer): blend rounding only
EDGE_NEIGHBOUR = 8


def read_png(path):
    """RGBA8 non-interlaced PNG (any filter, any deflate) -> (w, h, bytes of w*h*4)."""
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(path + ": not a PNG")
    pos, idat, w = 8, b"", 0
    h = bitdepth = ctype = 0
    while pos < len(data):
        n = struct.unpack(">I", data[pos:pos + 4])[0]
        t = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h, bitdepth, ctype = struct.unpack(">IIBB", body[:10])
        elif t == b"IDAT":
            idat += body
        pos += 12 + n
    if bitdepth != 8 or ctype != 6:
        raise ValueError(path + ": not RGBA8")
    raw = zlib.decompress(idat)
    stride = w * 4
    out = bytearray(h * stride)
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        ft = raw[p]
        line = bytearray(raw[p + 1:p + 1 + stride])
        p += 1 + stride
        if ft == 1:
            for i in range(4, stride):
                line[i] = (line[i] + line[i - 4]) & 255
        elif ft == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 255
        elif ft == 3:
            for i in range(stride):
                a = line[i - 4] if i >= 4 else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(stride):
                a = line[i - 4] if i >= 4 else 0
                b = prev[i]
                c = prev[i - 4] if i >= 4 else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 255
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return w, h, bytes(out)


def compare(a_path, b_path, ds):
    wa, ha, a = read_png(a_path)
    wb, hb, b = read_png(b_path)
    if (wa, ha) != (wb, hb):
        return {"error": "size %dx%d vs %dx%d" % (wa, ha, wb, hb)}
    w, h = wa, ha
    ds_diff = ds_tie = ds_bad = ui_diff = ui_edge = ui_flat = 0
    flat_max = edge_max = 0
    stride = w * 4
    x0, y0, x1, y1 = ds if ds else (0, 0, 0, 0)
    for y in range(h):
        row = y * stride
        ra = a[row:row + stride]
        rb = b[row:row + stride]
        if ra == rb:
            continue
        for x in range(w):
            i = x * 4
            d = max(abs(ra[i] - rb[i]), abs(ra[i + 1] - rb[i + 1]), abs(ra[i + 2] - rb[i + 2]))
            if d == 0:
                continue
            if ds and x0 <= x < x1 and y0 <= y < y1:
                ds_diff += 1
                dw, half = x1 - x0, (y1 - y0) // 2
                top = y < y0 + half
                sh = half if top else (y1 - y0) - half
                py = (y - y0) if top else (y - y0 - half)
                px = x - x0
                if ((2 * px + 1) * 256) % (2 * dw) == 0 or ((2 * py + 1) * 192) % (2 * sh) == 0:
                    ds_tie += 1          # a texel-edge tie line: the neighbouring texel, any delta
                elif d > MAX_FLAT_DELTA:
                    ds_bad += 1          # (d <= MAX_FLAT_DELTA: a translucent UI layer over the picture)
                continue
            ui_diff += 1
            edge = False
            for dy in (-1, 0, 1):
                yy = y + dy
                if yy < 0 or yy >= h:
                    continue
                for dx in (-1, 0, 1):
                    xx = x + dx
                    if (dx == 0 and dy == 0) or xx < 0 or xx >= w:
                        continue
                    j = yy * stride + xx * 4
                    k = row + i
                    if max(abs(a[j] - a[k]), abs(a[j + 1] - a[k + 1]), abs(a[j + 2] - a[k + 2])) > EDGE_NEIGHBOUR:
                        edge = True
                        break
                if edge:
                    break
            if edge:
                ui_edge += 1
                edge_max = max(edge_max, d)
            else:
                ui_flat += 1
                flat_max = max(flat_max, d)
    ui_pixels = w * h - ((x1 - x0) * (y1 - y0) if ds else 0)
    pct = 100.0 * ui_diff / max(1, ui_pixels)
    ok = ds_bad == 0 and pct <= MAX_UI_PCT and flat_max <= MAX_FLAT_DELTA and edge_max <= MAX_UI_DELTA
    return {"size": [w, h], "ds_rect": list(ds) if ds else None, "ds_diff": ds_diff, "ds_tie": ds_tie, "ds_bad": ds_bad,
            "ui_diff": ui_diff,
            "ui_diff_pct": round(pct, 4), "ui_edge": ui_edge, "ui_edge_max": edge_max, "ui_flat": ui_flat,
            "ui_flat_max": flat_max, "ok": ok}


def run_shot(binary, state, size, path, env):
    r = subprocess.run([binary, "--headless", "--quiet", "--shot", state, size, path, "--print-ds-rect"],
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    out = r.stdout.decode("utf-8", "replace")
    ds = None
    for line in out.splitlines():
        if line.startswith("[ds_rect] "):
            v = [int(t) for t in line.split()[1:5]]
            ds = (v[0], v[1], v[0] + v[2], v[1] + v[3]) if v[2] > 0 else None
    if r.returncode != 0 or not os.path.exists(path):
        raise RuntimeError("%s %s %s failed (%d): %s" % (binary, state, size, r.returncode, out[-400:]))
    return ds


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--soft", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--sizes", default=",".join(SIZES))
    ap.add_argument("--states", default="")
    ap.add_argument("--keep", action="store_true", help="keep the PNGs (default: only the failing ones)")
    ap.add_argument("--soft-ref", choices=["accel", "software"], default="accel")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    states = [s for s in args.states.split(",") if s] or sorted(
        f[:-5] for f in os.listdir(os.path.join(HERE, "states")) if f.endswith(".json"))
    env_soft = dict(os.environ, SDL_VIDEODRIVER="dummy")
    if args.soft_ref == "accel":
        env_soft = dict(os.environ, UI_HOST_ACCEL="1")
        env_soft.pop("SDL_VIDEODRIVER", None)
    env_gl = dict(os.environ)
    env_gl.pop("SDL_VIDEODRIVER", None)
    results, bad = [], 0
    for st in states:
        for size in args.sizes.split(","):
            pa = os.path.join(args.out, "%s_%s_soft.png" % (st, size))
            pb = os.path.join(args.out, "%s_%s_gl.png" % (st, size))
            ds_a = run_shot(args.soft, st, size, pa, env_soft)
            ds_b = run_shot(args.gl, st, size, pb, env_gl)
            r = compare(pa, pb, ds_b if ds_b == ds_a else None)
            if ds_a != ds_b:
                r["ok"] = False
                r["error"] = "DS rect differs: %s vs %s" % (ds_a, ds_b)
            r.update({"state": st, "shot": size})
            results.append(r)
            if not r.get("ok"):
                bad += 1
            elif not args.keep:
                os.remove(pa)
                os.remove(pb)
            print("%s %-28s %-9s ds_diff=%s(tie %s, bad %s) ui_diff=%.3f%% edge=%s(max %s) flat=%s(max %s)%s" % (
                "ok  " if r.get("ok") else "FAIL", st, size, r.get("ds_diff"), r.get("ds_tie"), r.get("ds_bad"),
                r.get("ui_diff_pct", -1), r.get("ui_edge"),
                r.get("ui_edge_max"), r.get("ui_flat"), r.get("ui_flat_max"), (" " + r["error"]) if "error" in r else ""),
                flush=True)
    worst = {k: max((r.get(k, 0) or 0) for r in results)
             for k in ("ds_diff", "ds_tie", "ds_bad", "ui_diff_pct", "ui_flat_max", "ui_edge_max")}
    summary = {"images": len(results), "failed": bad, "worst": worst,
               "tolerance": {"ds": 0, "ui_pct": MAX_UI_PCT, "flat_delta": MAX_FLAT_DELTA, "edge_delta": MAX_UI_DELTA}}
    with open(os.path.join(args.out, "compare.json"), "w") as f:
        json.dump({"summary": summary, "results": results}, f, indent=1)
    print(json.dumps(summary))
    return 0 if bad == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
