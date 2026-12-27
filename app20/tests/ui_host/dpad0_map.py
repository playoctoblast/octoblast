#!/usr/bin/env python3
"""[DPAD-0] drives ui_host --focus-map over a matrix of states and sizes and probes A / B on every focusable item.

  dpad0_map.py --host build/ui_host --out OUT [--states a,b,c|all] [--sizes 1280x720,1920x1080,800x600]
               [--jobs 4] [--probe-states a,b|all|none] [--keep-png a,b]

Phase 1 (walk): OUT/walk/<state>_<size>.json (+ .plain.png / .map.png, deleted unless the state is in --keep-png).
Phase 2 (probe): for every reachable, enabled item of a walk, a fresh ui_host run replays the shortest d-pad path from the
  starting focus and presses A; for the starting item and up to three others it presses B instead. Result:
  OUT/probe/<state>_<size>.json. Test tooling only; nothing here touches product code or any network.
Run with `nice -n 10`; --jobs 4 keeps it inside one CPU slot (CPU_PROTOCOL.md).
"""
import argparse
import collections
import concurrent.futures as cf
import json
import os
import re
import subprocess
import sys

DIRS = ["up", "down", "left", "right"]


def list_states(host):
    here = os.path.dirname(os.path.abspath(__file__))
    names = [f[:-5] for f in sorted(os.listdir(os.path.join(here, "states"))) if f.endswith(".json")]
    base = subprocess.run([host, "--list-states"], capture_output=True, text=True).stdout.split()
    return base + names


def run(cmd, env=None, timeout=120):
    e = dict(os.environ)
    e["SDL_VIDEODRIVER"] = "dummy"
    if env:
        e.update(env)
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, env=e, timeout=timeout)
        return r.returncode, r.stdout, r.stderr
    except subprocess.TimeoutExpired:
        return 124, "", "timeout"


def walk_one(args):
    host, out, state, size, keep = args
    prefix = os.path.join(out, "walk", f"{state}_{size}")
    rc, so, se = run([host, "--headless", "--quiet", "--state", state, "--size", size, "--focus-map", prefix])
    ok = os.path.exists(prefix + ".json")
    for suf in (".plain", ".map", ".arrows"):
        png = prefix + suf + ".png"
        if keep and os.path.exists(png):
            # the raw PNG is uncompressed (3.7 MB at 1280x720): macOS' own sips makes a ~100 KB JPEG of it
            subprocess.run(["sips", "-s", "format", "jpeg", "-s", "formatOptions", "72", "--resampleWidth",
                            str(min(int(size.split("x")[0]), 1400)), png, "--out", prefix + suf + ".jpg"],
                           capture_output=True)
        try:
            os.remove(png)
        except OSError:
            pass
    return state, size, ok, rc, se.strip()[-300:]


def shortest_path(g, start, goal):
    """d-pad path start -> goal over the walked edges (list of dir names) or None"""
    if start == goal:
        return []
    nodes = {n["id"]: n for n in g["nodes"]}
    prev = {start: None}
    q = collections.deque([start])
    while q:
        a = q.popleft()
        for d in DIRS:
            e = nodes.get(a, {}).get("edges", {}).get(d)
            if not e or e["to"] in prev:
                continue
            prev[e["to"]] = (a, d)
            if e["to"] == goal:
                path = []
                cur = goal
                while prev[cur] is not None:
                    cur, dd = prev[cur][0], prev[cur][1]
                    path.append(dd)
                return path[::-1]
            q.append(e["to"])
    return None


def probe_script(name, key):
    # "seek NAME": ui_host presses the d-pad towards the item (greedy by position, next direction when the focus did not move);
    # replaying the shortest walked path is not exact because ImGui's d-pad scoring remembers where a vertical run started
    return ",".join(["wait 2", "seek " + name, "wait 2", "focus", "state", key, "wait 10", "state", "focus"])


def parse_probe(stdout):
    actions, states, foci = [], [], []
    for ln in stdout.splitlines():
        if ln.startswith("[action] "):
            m = re.match(r"\[action\] (\S+) text='(.*?)' text2='(.*?)' index=(-?\d+) value=(-?\d+)", ln)
            if m:
                a = m.group(1)
                if m.group(4) != "-1":
                    a += f"[{m.group(4)}]"
                if m.group(5) != "0":
                    a += f"={m.group(5)}"
                actions.append(a)
        elif ln.startswith("[state] "):
            states.append(ln[8:].strip())
        elif ln.startswith("[focus] "):
            foci.append(ln[8:].strip())
    return actions, states, foci


def probe_one(args):
    host, out, state, size, node_id, name, path, key = args
    rc, so, se = run([host, "--headless", "--state", state, "--size", size, "--pad", probe_script(name, key)])
    actions, states, foci = parse_probe(so)
    return {"node": node_id, "name": name, "key": key, "path": path, "rc": rc, "actions": actions,
            "state_before": states[0] if states else None, "state_after": states[-1] if states else None,
            "focus_before": foci[-2] if len(foci) >= 2 else None, "focus_after": foci[-1] if foci else None}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--states", default="all")
    ap.add_argument("--sizes", default="1280x720")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--probe-states", default="none")
    ap.add_argument("--keep-png", default="")
    ap.add_argument("--skip-walk", action="store_true")
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "walk"), exist_ok=True)
    os.makedirs(os.path.join(a.out, "probe"), exist_ok=True)
    states = list_states(a.host) if a.states == "all" else a.states.split(",")
    sizes = a.sizes.split(",")
    keep = set(a.keep_png.split(",")) if a.keep_png else set()
    keep_all = "all" in keep
    if not a.skip_walk:
        jobs = [(a.host, a.out, s, z, keep_all or s in keep) for s in states for z in sizes]
        with cf.ThreadPoolExecutor(a.jobs) as ex:
            for state, size, ok, rc, err in ex.map(walk_one, jobs):
                print(f"walk {state} {size}: {'ok' if ok else 'FAILED rc=%d %s' % (rc, err)}", flush=True)
    if a.probe_states != "none":
        ps = states if a.probe_states == "all" else a.probe_states.split(",")
        pjobs, meta = [], []
        for s in ps:
            for z in sizes:
                jp = os.path.join(a.out, "walk", f"{s}_{z}.json")
                if not os.path.exists(jp):
                    continue
                g = json.load(open(jp))
                nodes = [n for n in g["nodes"] if n["in_registry"] and n["id"] != 0]
                for n in nodes:
                    p = shortest_path(g, g["initial"], n["id"])
                    if p is None:
                        continue
                    pjobs.append((a.host, a.out, s, z, n["id"], n["name"], p, "a"))
                # B: the starting item and up to three others
                bn = [n for n in nodes]
                pick = [g["initial"]] + [bn[i]["id"] for i in sorted({0, len(bn) // 2, len(bn) - 1}) if bn]
                seen = set()
                for nid in pick:
                    if nid in seen or nid not in {n["id"] for n in nodes}:
                        continue
                    seen.add(nid)
                    p = shortest_path(g, g["initial"], nid)
                    nm = next(n["name"] for n in nodes if n["id"] == nid)
                    if p is not None:
                        pjobs.append((a.host, a.out, s, z, nid, nm, p, "b"))
                meta.append((s, z))
        res = collections.defaultdict(list)
        with cf.ThreadPoolExecutor(a.jobs) as ex:
            futs = {ex.submit(probe_one, j): j for j in pjobs}
            for f in cf.as_completed(futs):
                j = futs[f]
                res[(j[2], j[3])].append(f.result())
        for (s, z), lst in res.items():
            lst.sort(key=lambda r: (r["key"], r["name"]))
            json.dump({"state": s, "size": z, "probes": lst}, open(os.path.join(a.out, "probe", f"{s}_{z}.json"), "w"), ensure_ascii=False, indent=1)
            print(f"probe {s} {z}: {len(lst)} runs", flush=True)


if __name__ == "__main__":
    sys.exit(main())
