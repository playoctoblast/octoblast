#!/usr/bin/env python3
"""[DPAD-1] the acceptance measure of the owner's rule (16 Nov 2026, "gezinme dogal olsun"), run over many screens.

  dpad1_check.py --host build/ui_host --out OUT [--states a,b|all] [--sizes 1280x720,1920x1080,800x600,1280x720@switch]
                 [--jobs 3] [--no-return] [--verbose]

For every (state, size[@platform]) it runs the DPAD-0 robot twice: `ui_host --focus-map --nav-pure` (the pure geometry: the graph is exact)
and `--focus-map --nav-return` (the real engine; on the first visit of every item each D-pad key followed by its opposite key) and reports:
  unreachable   an enabled item no D-pad path reaches (touch-only match buttons excepted)
  lr_stay       Left / Right stays on an item although an enabled item lies on that side in the same row band (>= 30 % overlap) or in
                the neighbour panel (within 45 degrees); sliders keep their keys and are not counted
  stuck_ud      Up / Down stays although an enabled item lies straight (>= 30 % overlap) that way
  wrong_way     the focus moved the opposite way to the key
  no_return     key d went A -> B but the opposite key did not come back to A (history-aware: the robot presses it right after d)
  start_none    the screen starts without a visible focus
Exit code 1 when any of them is not zero. Test tooling only. Run with `nice -n 10`.
"""
import argparse
import concurrent.futures as cf
import json
import math
import os
import re
import subprocess
import sys

DIRS = ["up", "down", "left", "right"]
SLIDERS = ("volume", "voice_volume", "voice_mic_gain", "music_volume", "effects_volume")   # [3.5 SES-AYRI-1] + Müzik / Efektler
PANES = ("about_text",)   # a scrolling pane keeps Up / Down while it can scroll


def run(cmd, timeout=240):
    env = dict(os.environ)
    env["SDL_VIDEODRIVER"] = "dummy"
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=timeout)
        return r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        return 124, "", "timeout"


def center(r):
    return ((r[0] + r[2]) / 2.0, (r[1] + r[3]) / 2.0)


def overlap(a0, a1, b0, b1):
    return max(0.0, min(a1, b1) - max(a0, b0))


def analyze(g, stdout):
    W, H = (g.get("size") or [1 << 30, 1 << 30])[:2]

    def onscreen(it):   # an item of a scrolled list that lies wholly outside the window is reached by scrolling, not by a key towards it
        r = it["rect"]
        return r[2] > 0 and r[3] > 0 and r[0] < W and r[1] < H

    items = {i["id"]: i for i in g["items"]}
    nodes = {n["id"]: n for n in g["nodes"]}
    enabled = [i for i in g["items"] if i["enabled"]]
    st = g["state"]
    touch_only = ("match" in st and "menu" not in st and "guard" not in st) or st == "booting"
    out = {"unreachable": [], "lr_stay": [], "stuck_ud": [], "wrong_way": [], "no_return": [], "start_none": [], "aborted": []}
    if g.get("aborted"):
        out["aborted"].append(g["aborted"])
    if not touch_only:
        for i in enabled:
            if not i["reached"]:
                out["unreachable"].append(i["name"])
        if g["initial"] == 0 or g["initial"] not in items or not g["initial_cursor_visible"]:
            out["start_none"].append("no visible focus at the start")
    for n in g["nodes"]:
        a = items.get(n["id"])
        if a is None or not a["enabled"]:
            continue
        for d in DIRS:
            e = n["edges"].get(d)
            if e is None:
                continue
            if e["to"] == n["id"]:
                if e["actions"] or a["name"].split("/")[0] in SLIDERS or a["name"] in SLIDERS or a["name"] in PANES:
                    continue
                for o in enabled:
                    if o["id"] == n["id"] or not onscreen(o) or not onscreen(a) or (o.get("scrolled") and not a.get("scrolled")):
                        continue   # (a scrolled item above a header is hidden under it: not "straight up" for the header)
                    ca, co = center(a["rect"]), center(o["rect"])
                    dx, dy = co[0] - ca[0], co[1] - ca[1]
                    prim = {"up": -dy, "down": dy, "left": -dx, "right": dx}[d]
                    if prim <= 4:
                        continue
                    if d in ("up", "down"):
                        ov = overlap(a["rect"][0], a["rect"][2], o["rect"][0], o["rect"][2])
                        need = 0.3 * min(a["rect"][2] - a["rect"][0], o["rect"][2] - o["rect"][0])
                        if ov >= need:
                            out["stuck_ud"].append("%s %s stays, %s lies straight %s" % (a["name"], d, o["name"], d))
                            break
                    else:
                        ov = overlap(a["rect"][1], a["rect"][3], o["rect"][1], o["rect"][3])
                        need = 0.3 * min(a["rect"][3] - a["rect"][1], o["rect"][3] - o["rect"][1])
                        off = abs(dy)
                        # beyond the item's own edge (not an item over / under it)
                        beyond = (o["rect"][0] >= a["rect"][2] - 2) if d == "right" else (o["rect"][2] <= a["rect"][0] + 2)
                        if beyond and (ov >= need or off <= prim):
                            out["lr_stay"].append("%s %s stays, %s lies that way" % (a["name"], d, o["name"]))
                            break
                continue
            b = items.get(e["to"])
            if b is None or not onscreen(a) or not onscreen(b) or bool(a.get("scrolled")) != bool(b.get("scrolled")):
                continue   # a move between a list and a header outside it: the list's items sit where the scroll put them
            ca, cb = center(a["rect"]), center(b["rect"])
            dx, dy = cb[0] - ca[0], cb[1] - ca[1]
            prim = {"up": -dy, "down": dy, "left": -dx, "right": dx}[d]
            if prim < -2:
                out["wrong_way"].append("%s %s -> %s" % (a["name"], d, b["name"]))
    for ln in stdout.splitlines():
        if ln.startswith("[nav-return] FAIL"):
            m = re.match(r"\[nav-return\] FAIL \S+: (\S+) (\w+) -> (\S+), the opposite key", ln)
            if m and m.group(3).split("/")[0] in SLIDERS and m.group(2) in ("left", "right"):
                continue   # a slider keeps Left / Right for its value: the opposite key changes it, it does not leave
            out["no_return"].append(ln[len("[nav-return] FAIL "):])
    return out


def run_walk(host, prefix, state, size, plat, extra):
    cmd = [host, "--headless", "--state", state, "--size", size, "--focus-map", prefix] + extra
    if plat:
        cmd += ["--platform", plat]
    rc, so, se = run(cmd)
    jp = prefix + ".json"
    for suf in (".plain.png", ".map.png", ".arrows.png"):
        try:
            os.remove(prefix + suf)
        except OSError:
            pass
    return rc, so, se, jp


def one(args):
    """Two walks per screen: (A) the pure geometry (`--nav-pure`: the return memory off, so the graph is exact and a path that exists is found)
    gives unreachable / lr_stay / stuck_ud / wrong_way / start_none; (B) the real engine with the key / opposite-key probes (`--nav-return`)
    gives no_return. (One walk with the memory on colours the graph: the robot plans its paths over edges the memory bent.)"""
    host, outdir, state, spec, pure, no_ret = args
    size, _, plat = spec.partition("@")
    tag = "%s_%s" % (state, spec.replace("@", "-"))
    prefix = os.path.join(outdir, tag)
    rc, so, se, jp = run_walk(host, prefix, state, size, plat, ["--nav-pure"])
    if not os.path.exists(jp):
        return state, spec, None, "no json (rc=%d %s)" % (rc, se.strip()[-200:])
    g = json.load(open(jp))
    res = analyze(g, "")
    # the walk is greedy over what it saw: an item it never reached is looked for again from a fresh process, by pressing the D-pad towards it
    # (ui_host "seek": position by position, at most 90 presses), the way a player would; only an item that seek does not reach either is unreachable
    still = []
    for name in res["unreachable"]:
        pad = "wait 4,seek %s,wait 3,focus" % name
        cmd = [host, "--headless", "--quiet", "--state", state, "--size", size, "--nav-pure", "--pad", pad] + (["--platform", plat] if plat else [])
        rc, so, se = run(cmd)
        if not re.search(r"\[seek\] %s ok" % re.escape(name), so):
            still.append(name)
    res["unreachable"] = still
    if not (pure or no_ret):
        rc2, so2, se2, jp2 = run_walk(host, prefix + "_ret", state, size, plat, ["--nav-return"])
        res["no_return"] = analyze({"state": state, "items": [], "nodes": [], "initial": 1, "initial_cursor_visible": True, "aborted": ""}, so2)["no_return"]
    return state, spec, res, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--states", default="all")
    ap.add_argument("--sizes", default="1280x720,1920x1080,800x600,1280x720@switch")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--pure", action="store_true")
    ap.add_argument("--no-return", dest="no_return", action="store_true", help="skip the key / opposite-key pairs (about twice as fast)")
    ap.add_argument("--verbose", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    if a.states == "all":
        here = os.path.dirname(os.path.abspath(__file__))
        names = [f[:-5] for f in sorted(os.listdir(os.path.join(here, "states"))) if f.endswith(".json")]
        base = subprocess.run([a.host, "--list-states"], capture_output=True, text=True).stdout.split()
        states = base + names
    else:
        states = a.states.split(",")
    specs = a.sizes.split(",")
    jobs = [(a.host, a.out, s, z, a.pure, a.no_return) for s in states for z in specs]
    totals = {}
    bad = 0
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for state, spec, res, err in ex.map(one, jobs):
            if res is None:
                print("ERROR %s@%s: %s" % (state, spec, err), flush=True)
                bad += 1
                continue
            for k, v in res.items():
                totals[k] = totals.get(k, 0) + len(v)
                if v and (a.verbose or k not in ("aborted",)):
                    for x in v[:6]:
                        print("%s %s@%s: %s" % (k, state, spec, x), flush=True)
    print("runs: %d (errors %d)" % (len(jobs), bad))
    for k in ("unreachable", "lr_stay", "stuck_ud", "wrong_way", "no_return", "start_none", "aborted"):
        print("%-12s %d" % (k, totals.get(k, 0)))
    sys.exit(1 if bad or any(totals.get(k, 0) for k in ("unreachable", "lr_stay", "stuck_ud", "wrong_way", "no_return", "start_none")) else 0)


if __name__ == "__main__":
    main()
