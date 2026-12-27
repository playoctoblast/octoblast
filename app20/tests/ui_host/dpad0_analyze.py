#!/usr/bin/env python3
"""[DPAD-0] analysis of the focus graphs written by dpad0_map.py (OUT/walk/*.json, OUT/probe/*.json).

  dpad0_analyze.py OUT            prints one line per finding class and writes OUT/findings.json

Library use: load(out) -> {(state,size): {"g": walk, "probe": [...]}}; analyze(entry) -> list of findings.
Finding kinds (what each means, in the order of how often a pad player feels it):
  touch_only   a match screen's own button the pad never reaches (by design: the pad plays the game)
  focus_disabled  the focus landed on an item that is disabled / behind a card
  orphan       an enabled item that no D-pad path from the starting focus reaches
  start_none   the screen starts with no focus (or no visible cursor): the first press only wakes the cursor
  stuck        a direction stays on the item although another enabled item lies straight that way
  wrong_way    the focus moved the opposite way to the key (e.g. right lands to the left)
  sideways     up/down landed in the same row, or left/right in the same column
  not_back     key d goes a -> b but the opposite key on b does not come back to a
  no_ring      the focused item shows no yellow focus ring (pixel check) although the cursor is visible
  dead_end     the walk ended on an item from which no key leaves
  aborted      the walk stopped early (board changed, budget used)
  a_nothing    A on an item emits no action and changes no screen
  b_differs    B gives different results from different items of the same screen
"""
import collections
import json
import math
import os
import sys

DIRS = ["up", "down", "left", "right"]
OPP = {"up": "down", "down": "up", "left": "right", "right": "left"}
ARROW = {"up": "↑", "down": "↓", "left": "←", "right": "→"}


def load(out):
    res = {}
    wd = os.path.join(out, "walk")
    for f in sorted(os.listdir(wd)):
        if not f.endswith(".json"):
            continue
        g = json.load(open(os.path.join(wd, f)))
        key = (g["state"], "%dx%d" % tuple(g["size"]))
        pf = os.path.join(out, "probe", f)
        pr = json.load(open(pf))["probes"] if os.path.exists(pf) else []
        res[key] = {"g": g, "probe": pr}
    return res


def reading_order(items):
    """the numbers of the overlay: rows of 12 px, then x (same rule as focus_map.h)"""
    seen, uniq = set(), []
    for it in items:
        if it["id"] not in seen:
            seen.add(it["id"])
            uniq.append(it)
    uniq.sort(key=lambda i: (math.floor(i["rect"][1] / 12.0), i["rect"][0]))
    return {it["id"]: n + 1 for n, it in enumerate(uniq)}


def center(r):
    return ((r[0] + r[2]) / 2.0, (r[1] + r[3]) / 2.0)


def overlap(a0, a1, b0, b1):
    return max(0.0, min(a1, b1) - max(a0, b0))


def move_class(d, a, b):
    """how the move a -> b (rects) relates to key d: ok | wrong_way | sideways"""
    ca, cb = center(a), center(b)
    dx, dy = cb[0] - ca[0], cb[1] - ca[1]
    prim = {"up": -dy, "down": dy, "left": -dx, "right": dx}[d]
    if prim > 2:
        return "ok"
    if prim < -2:
        return "wrong_way"
    return "sideways"


def analyze(entry):
    g = entry["g"]
    items = {i["id"]: i for i in g["items"]}
    nodes = {n["id"]: n for n in g["nodes"]}
    num = reading_order(g["items"])
    F = []

    def name(i):
        it = items.get(i)
        if it is None:
            return "(none)" if i == 0 else "(other)"
        return "#%d %s" % (num[i], it.get("label") or it["name"])

    enabled = [i for i in g["items"] if i["enabled"]]
    st = g["state"]
    # a match screen's own buttons (bomb, pause, "hold - for the menu") are for touch and mouse: the pad plays the game
    touch_only = ("match" in st and "menu" not in st and "guard" not in st) or st == "booting"
    for i in enabled:
        if not i["reached"]:
            F.append({"kind": "touch_only" if touch_only else "orphan", "item": i["id"],
                      "text": "%s is never reached by the D-pad%s" % (name(i["id"]), " (match screen: the pad plays the game)" if touch_only else "")})
    for n in g["nodes"]:
        it = items.get(n["id"])
        if it is not None and not it["enabled"]:
            F.append({"kind": "focus_disabled", "item": n["id"], "text": "the focus reached the disabled item %s" % name(n["id"])})
    if touch_only:
        pass   # a match screen: the DS pad belongs to the game, so no item has the focus
    elif g["initial"] == 0 or g["initial"] not in items:
        F.append({"kind": "start_none", "text": "the screen starts with no focus on an item"})
    elif not g["initial_cursor_visible"]:
        F.append({"kind": "start_none", "text": "the starting focus has no visible cursor"})
    if g["aborted"]:
        F.append({"kind": "aborted", "text": g["aborted"]})
    for n in g["nodes"]:
        a = items.get(n["id"])
        if a is None:
            continue
        stays_all = True
        for d in DIRS:
            e = n["edges"].get(d)
            if e is None:
                stays_all = False
                continue
            if e["to"] != n["id"]:
                stays_all = False
            b = items.get(e["to"])
            if e["to"] == n["id"]:
                if e["actions"]:
                    continue   # a slider / segmented value change: the key is the item's own
                best = None
                for o in enabled:
                    if o["id"] == n["id"]:
                        continue
                    ca, co = center(a["rect"]), center(o["rect"])
                    dx, dy = co[0] - ca[0], co[1] - ca[1]
                    prim = {"up": -dy, "down": dy, "left": -dx, "right": dx}[d]
                    if prim <= 4:
                        continue
                    if d in ("up", "down"):
                        ov = overlap(a["rect"][0], a["rect"][2], o["rect"][0], o["rect"][2])
                        need = 0.3 * min(a["rect"][2] - a["rect"][0], o["rect"][2] - o["rect"][0])
                    else:
                        ov = overlap(a["rect"][1], a["rect"][3], o["rect"][1], o["rect"][3])
                        need = 0.3 * min(a["rect"][3] - a["rect"][1], o["rect"][3] - o["rect"][1])
                    if ov >= need and (best is None or prim < best[0]):
                        best = (prim, o)
                if best is not None:
                    F.append({"kind": "stuck", "item": n["id"], "dir": d, "target": best[1]["id"],
                              "text": "%s %s stays, but %s lies straight %s" % (name(n["id"]), ARROW[d], name(best[1]["id"]), d)})
                continue
            if b is None:
                continue
            mc = move_class(d, a["rect"], b["rect"])
            if mc != "ok":
                F.append({"kind": mc, "item": n["id"], "dir": d, "target": e["to"],
                          "text": "%s %s goes to %s (%s)" % (name(n["id"]), ARROW[d], name(e["to"]), "the opposite way" if mc == "wrong_way" else "the same row/column")})
            back = nodes.get(e["to"], {}).get("edges", {}).get(OPP[d])
            if back is not None and back["to"] != n["id"] and mc == "ok":
                F.append({"kind": "not_back", "item": n["id"], "dir": d, "target": e["to"],
                          "text": "%s %s -> %s, but %s %s -> %s" % (name(n["id"]), ARROW[d], name(e["to"]), name(e["to"]), ARROW[OPP[d]], name(back["to"]))})
        if stays_all and all(n["edges"].get(d) for d in DIRS) and len(enabled) > 1:   # one enabled item (a card, a greyed board) cannot lead anywhere
            F.append({"kind": "dead_end", "item": n["id"], "text": "no key leaves %s" % name(n["id"])})
        # focus ring
        if n["in_registry"] and items.get(n["id"], {}).get("enabled") and n.get("ring_focused", -1) >= 0:
            idle = max(0, n.get("ring_idle", 0))
            if n["ring_focused"] - idle < 100 and n["cursor_visible"]:
                F.append({"kind": "no_ring", "item": n["id"], "text": "%s shows no focus ring (yellow pixels %d focused vs %d idle)" % (name(n["id"]), n["ring_focused"], idle)})
    # probes
    bres = collections.defaultdict(list)
    for p in entry["probe"]:
        if p.get("focus_before") != p["name"]:
            continue   # "seek" did not arrive on the item (the run is not evidence for it)
        if p["key"] == "a":
            if not p["actions"] and p["state_after"] == p.get("state_before") and p["focus_after"] == p["focus_before"]:
                F.append({"kind": "a_nothing", "item": p["node"], "text": "A on %s does nothing (no action, same screen, same focus)" % name(p["node"])})
        else:
            bres[(tuple(p["actions"]), p["state_after"])].append(p)
    if len(bres) > 1:
        F.append({"kind": "b_differs", "text": "B gives %d different results: %s" % (len(bres), "; ".join(
            "%s -> %s from %s" % ("+".join(k[0]) or "no action", k[1], ", ".join(name(x["node"]) for x in v)) for k, v in bres.items()))})
    return F


def main():
    out = sys.argv[1]
    data = load(out)
    allf = {}
    kinds = collections.Counter()
    for (st, sz), e in data.items():
        f = analyze(e)
        allf["%s@%s" % (st, sz)] = f
        for x in f:
            kinds[x["kind"]] += 1
    json.dump(allf, open(os.path.join(out, "findings.json"), "w"), ensure_ascii=False, indent=1)
    for k, v in kinds.most_common():
        print("%-10s %d" % (k, v))
    print("screens:", len(data))


if __name__ == "__main__":
    main()
