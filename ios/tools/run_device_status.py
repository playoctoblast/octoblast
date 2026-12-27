#!/usr/bin/env python3
"""run_device_status.py -- [3.7 Q-CILA2 A-143] what ios/app/run_device.sh reads in the app's status file (one JSON event a line).

  row FILE NAME          the path of the recording NAME in the newest `replay_list` event -> rc 0 and the path; rc 1 = no list yet;
                         rc 2 = the list has no such recording or it does not play here (the reason is printed)
  job FILE KIND PATH N   KIND analysis: the analysis of PATH ended; KIND summary: the N-th «Maç özeti» of PATH ended (its video too)
                         rc 0 = done; rc 1 = not yet; rc 2 = failed or cancelled (the reason is printed)
"""
import json
import os
import sys


def events(path):
    out = []
    try:
        lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    except OSError:
        return out
    for x in lines:
        try:
            e = json.loads(x)
        except ValueError:
            continue   # a line half written
        if isinstance(e, dict) and isinstance(e.get("detail", {}), dict):
            out.append((e.get("event", ""), e.get("detail", {})))
    return out


def same(a, b):   # /private/var is /var on the device
    return a.replace("/private/var/", "/var/") == b.replace("/private/var/", "/var/")


def row(ev, name):
    lists = [d.get("entries") for n, d in ev if n == "replay_list"]
    if not lists:
        return 1, ""
    for r in lists[-1] or []:
        if os.path.basename(r.get("path", "")) == name:
            return (0, r["path"]) if r.get("compat") == "ok" else (2, "the app lists it as '%s'" % r.get("compat"))
    return 2, "the app does not list it (%d recordings)" % len(lists[-1] or [])


def job(ev, kind, path, n):
    begun = 0
    for name, d in ev:
        if kind == "analysis":
            if name == "replay_analysis_failed" and same(d.get("target", ""), path):
                return 2, d.get("error") or "failed"
            if name == "replay_analysis_end" and (same(d.get("target", ""), path) or not d.get("target")):
                return (0, "") if d.get("state") == "done" else (2, "%s %s" % (d.get("state"), d.get("error") or d.get("why") or ""))
        else:
            if name == "replay_summary_failed" and same(d.get("target", ""), path) and begun == n - 1:
                return 2, d.get("error") or "failed"
            if name == "replay_summary" and same(d.get("path", ""), path):
                begun += 1
            if name == "replay_clip_end" and begun == n:
                return (0, "") if d.get("state") == "done" else (2, "%s %s" % (d.get("state"), d.get("error") or ""))
    return 1, ""


def main(a):
    if len(a) == 3 and a[0] == "row":
        rc, s = row(events(a[1]), a[2])
    elif len(a) == 5 and a[0] == "job" and a[2] in ("analysis", "summary"):
        rc, s = job(events(a[1]), a[2], a[3], int(a[4]))
    else:
        print(__doc__)
        return 64
    if s:
        print(s)
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
