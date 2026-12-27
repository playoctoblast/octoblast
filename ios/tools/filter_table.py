#!/usr/bin/env python3
"""filter_table.py FILE -- Q-IOS5: the lines of filter_measure.jsonl (app20/host/desktop/filter_measure.h) as a table, times in ms."""
import json
import sys


def main():
    rows = [json.loads(x) for x in open(sys.argv[1]) if x.strip()]
    for r in rows:
        if "device" in r:
            print("device:", json.dumps(r["device"]), "seconds per filter:", r.get("seconds"))
    print("%-12s %2s %6s %6s | cost %6s %6s %6s %6s | >16.7 of n     | gpu frame %6s %6s | late" % ("filter", "K", "fps", "game", "p50", "p95", "p99", "max", "p50", "p95"))
    for r in rows:
        if "cost_ms" not in r:
            continue
        c, g = r["cost_ms"] or {}, r["gpu_frame_ms"] or r["gpu_ms"] or {}
        print("%-12s %2d %6.1f %6.1f |      %6s %6s %6s %6s | %5d of %5d |           %6s %6s | %d" % (
            r["step"], r["k"], r["fps"], r["ds_fps"], *(c.get(k, "-") for k in ("p50", "p95", "p99", "max")), r["over_16_7"], r["frames"],
            g.get("p50", "-"), g.get("p95", "-"), r["late"]))
    ok = bool(rows) and rows[-1].get("done") and rows[-1].get("complete")
    print("complete" if ok else "NOT COMPLETE: do not use these numbers")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
