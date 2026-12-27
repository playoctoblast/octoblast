#!/usr/bin/env python3
"""[DPAD-0] second look at the robot's findings, by an independent route (test tooling).

  dpad0_verify.py --host ui_host --out OUT [--jobs 4] [--sizes 1280x720,1920x1080,800x600] [--states a,b|reps]

ImGui's d-pad scoring remembers where a vertical or horizontal run started, so one walk (one history) can miss an item that
another history reaches, or see a key do nothing that works from elsewhere. For every `orphan` and `stuck` finding of
dpad0_analyze.py this runs fresh ui_host processes that use `seek NAME` (greedy d-pad presses towards the item) instead of the
walker's history:
  orphan  -> confirmed when `seek` cannot reach the item in 90 presses, "false positive" when it can
  stuck   -> seek to the item, press the key: confirmed when the focus stays, "history dependent" when it moves
Writes OUT/verify.json: {"state@size": {"orphan:<name>": "confirmed|reachable", "stuck:<name>:<dir>": "confirmed|moves(<name>)"}}.
"""
import argparse
import concurrent.futures as cf
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dpad0_analyze as A  # noqa: E402


def run(host, state, size, script):
    env = dict(os.environ)
    env["SDL_VIDEODRIVER"] = "dummy"
    try:
        r = subprocess.run([host, "--headless", "--quiet", "--state", state, "--size", size, "--pad", script], capture_output=True, text=True, env=env, timeout=180)
        return r.stdout
    except subprocess.TimeoutExpired:
        return ""


def job(args):
    host, state, size, kind, name, d = args
    if kind == "orphan":
        out = run(host, state, size, "wait 2,seek %s,wait 2,focus" % name)
        ok = re.search(r"\[seek\] \S+ ok", out) is not None
        return state, size, "orphan:%s" % name, "reachable" if ok else "confirmed"
    out = run(host, state, size, "wait 2,seek %s,wait 2,focus,%s,wait 4,focus" % (name, d))
    foci = re.findall(r"\[focus\] (.*)", out)
    arrived = re.search(r"\[seek\] \S+ ok", out) is not None
    if not arrived or len(foci) < 2:
        return state, size, "stuck:%s:%s" % (name, d), "unverified"
    return state, size, "stuck:%s:%s" % (name, d), "confirmed" if foci[-1] == foci[-2] else "moves(%s)" % foci[-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--sizes", default="1280x720,1920x1080,800x600")
    ap.add_argument("--states", default="")
    a = ap.parse_args()
    data = A.load(a.out)
    sizes = set(a.sizes.split(","))
    only = set(a.states.split(",")) if a.states else None
    jobs = []
    for (st, sz), e in sorted(data.items()):
        if sz not in sizes or (only and st not in only):
            continue
        g = e["g"]
        items = {i["id"]: i for i in g["items"]}
        for x in A.analyze(e):
            if x["kind"] == "orphan":
                jobs.append((a.host, st, sz, "orphan", items[x["item"]]["name"], ""))
            elif x["kind"] == "stuck":
                jobs.append((a.host, st, sz, "stuck", items[x["item"]]["name"], x["dir"]))
    res = {}
    with cf.ThreadPoolExecutor(a.jobs) as ex:
        for st, sz, key, verdict in ex.map(job, jobs):
            res.setdefault("%s@%s" % (st, sz), {})[key] = verdict
    json.dump(res, open(os.path.join(a.out, "verify.json"), "w"), ensure_ascii=False, indent=1)
    tot = [v for d in res.values() for v in d.values()]
    print("verified %d findings: %d confirmed, %d other" % (len(tot), sum(1 for v in tot if v == "confirmed"), sum(1 for v in tot if v != "confirmed")))


if __name__ == "__main__":
    main()
