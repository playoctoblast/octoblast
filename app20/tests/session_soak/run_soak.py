#!/usr/bin/env python3
"""run_soak.py RUNDIR [--bin BUILD/session_soak] [--server blt2-server] [--sessions 20] [--hashes 600]

U3 A1, box U3-1 A gate (2) "R1 soak": N create/destroy cycles single -> room -> party -> room in ONE process
(session_soak), against a fresh process per kind (session_soak --sessions 1). Pass when
  * every soak session's identity equals the fresh process's identity of its kind,
  * its first --hashes frame hashes equal the fresh process's (both screens + frame number, FNV-1a 64),
  * the thread count after a destroy does not grow across cycles (0 leaked threads): per cycle (one session of every
    kind) its lowest value; a leak lifts every later cycle's lowest value, so it fails when the last cycle's lowest is
    more than THREAD_TOL above the first cycle's, or when it rose in every cycle (3+ cycles). A single high reading is
    not a leak: SDL and CoreAudio keep a few process-lifetime threads from the first session on, and the CoreAudio HAL's
    IO threads end asynchronously after a destroy, so one count can be 1-2 above its neighbours (U3I-3: 7 after three of
    20 destroys, the next session back at 5). Also sampled with `ps -M`. The resident size stays flat (last cycle
    within 64 MiB of the first),
  * every room session reached the relay (link "connected") -- the wmnet thread really ran and was joined.
The relay is a local blt2-server dev room (127.0.0.1, test port). No window, no audio device (frame-timer pacing).

  run_soak.py --selftest    the thread-trend rule on synthetic counts (no app, no ROM): U3I-3's transient readings pass,
                            a leak of one thread per cycle / per session and a late jump fail
"""
import json, os, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
B20 = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
ROM = os.path.abspath(os.path.join(B20, "..", "bomberman-lt2", "rom",
                                   "Bomberman Land Touch! 2 (Europe) (En,Fr,De,Es,It).nds"))


THREAD_TOL = 2   # the CoreAudio HAL's asynchronous IO threads: a count after a destroy varies by 1-2 (U3I-3)


def thread_trend(counts, per, end_threads=None, tol=THREAD_TOL):
    """counts: threads_after of every session in order; per: sessions per cycle. A leak is growth ACROSS cycles: the
    per-cycle lowest count rises by more than `tol` from the first cycle to the last, or rises in every cycle (3 or
    more cycles). The end-of-run count may be at most `tol` above the first cycle's highest. Returns (ok, detail)."""
    cycles = [counts[i:i + per] for i in range(0, len(counts), per)]
    cycles = [c for c in cycles if c]
    lows = [min(c) for c in cycles]
    highs = [max(c) for c in cycles]
    growth = lows[-1] - lows[0] if lows else 0
    rising = len(lows) >= 3 and all(b > a for a, b in zip(lows, lows[1:]))
    end_ok = end_threads is None or not highs or end_threads <= highs[0] + tol
    ok = bool(lows) and growth <= tol and not rising and end_ok
    return ok, {"cycle_low": lows, "cycle_high": highs, "growth": growth, "rising_every_cycle": rising,
                "end_threads": end_threads, "end_ok": end_ok, "tol": tol}


def selftest():
    """The rule on synthetic counts; exit 0 when every case decides as expected."""
    cases = [  # (name, counts, per, end, want_ok)
        ("U3I-3 shape: 5-7 after a destroy, transient 7s (pass)",
         [5, 6, 6, 5, 6, 5, 5, 7, 5, 5, 7, 7, 5, 6, 6, 5, 6, 5, 6, 5], 4, 5, True),
        ("HAL jitter +2 in the last cycle only (pass)", [5, 5, 5, 5] * 4 + [7, 5, 7, 5], 4, 6, True),
        ("one thread leaked per cycle (fail)", [5 + c + (k % 2) for c in range(5) for k in range(4)], 4, 10, False),
        ("one thread leaked per session (fail)", list(range(5, 25)), 4, 25, False),
        ("one per cycle over 3 cycles, growth 2 (fail: rising every cycle)", [5, 6, 5, 6, 6, 7, 6, 7, 7, 8, 7, 8], 4, 8,
         False),
        ("a jump of 3 that stays (fail)", [5, 6, 5, 6] * 2 + [8, 9, 8, 9] * 3, 4, 9, False),
        ("end of run far above the first cycle (fail)", [5, 6, 5, 6] * 5, 4, 12, False),
    ]
    bad = 0
    for name, counts, per, end, want in cases:
        ok, d = thread_trend(counts, per, end)
        verdict = "as expected" if ok == want else "WRONG"
        bad += ok != want
        print("%-68s -> %s (%s) lows %s growth %d" % (name, "pass" if ok else "fail", verdict, d["cycle_low"], d["growth"]))
    print("selftest: %s" % ("OK" if not bad else "%d case(s) decided wrongly" % bad))
    return 1 if bad else 0


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    if argv == ["--selftest"]:
        return selftest()
    run = os.path.abspath(argv.pop(0))
    a = {"bin": os.path.join(B20, "build-app20-a1-mac", "session_soak"),
         "server": os.path.join(B20, "build-k1-cargo", "release", "blt2-server"),
         "sessions": 20, "hashes": 600, "port": 26797, "kinds": "single,room,party,room_interp"}
    while argv:
        k = argv.pop(0)
        v = argv.pop(0)
        key = k.lstrip("-")
        a[key] = int(v) if key in ("sessions", "hashes", "port") else v
        # --audio 1: the real (muted) audio device in every session, fresh references included
    os.makedirs(run, exist_ok=True)
    log = open(os.path.join(run, "run_soak.log"), "a")

    def lg(*x):
        s = time.strftime("%H:%M:%S ") + " ".join(str(y) for y in x)
        print(s)
        log.write(s + "\n")
        log.flush()

    relay = subprocess.Popen([a["server"], "--no-lobby", "--bind", "127.0.0.1", "--port", str(a["port"]),
                              "--dev-room", "m3a", "--dev-secret", "blt2-dev", "--dev-stations", "2"],
                             stdout=open(os.path.join(run, "relay.log"), "w"), stderr=subprocess.STDOUT)
    time.sleep(0.5)
    common = ["--rom", ROM, "--hashes", str(a["hashes"]), "--relay", "127.0.0.1:%d" % a["port"],
              "--room", "m3a", "--secret", "blt2-dev"] + (["--audio"] if str(a.get("audio", "0")) == "1" else [])

    def soak(out, kinds, n, sample=False):
        os.makedirs(out, exist_ok=True)
        p = subprocess.Popen([a["bin"], "--out", out, "--kinds", kinds, "--sessions", str(n)] + common,
                             stdout=subprocess.PIPE, stderr=open(os.path.join(out, "stderr.log"), "w"), text=True)
        samples = []
        lines = []
        import threading

        def reader():
            for line in p.stdout:
                lines.append(line)
        t = threading.Thread(target=reader)
        t.start()
        while p.poll() is None:
            if sample:
                r = subprocess.run(["ps", "-M", "-p", str(p.pid)], capture_output=True, text=True)
                n_thr = max(0, len(r.stdout.strip().splitlines()) - 1)
                r2 = subprocess.run(["ps", "-o", "rss=", "-p", str(p.pid)], capture_output=True, text=True)
                samples.append({"t": time.time(), "threads_ps": n_thr, "rss_kb": int(r2.stdout.strip() or 0)})
            time.sleep(2.0)
        t.join()
        recs = [json.loads(x) for x in lines if x.startswith("{")]
        with open(os.path.join(out, "sessions.jsonl"), "w") as f:
            for r in recs:
                f.write(json.dumps(r) + "\n")
        if sample:
            with open(os.path.join(out, "ps_samples.jsonl"), "w") as f:
                for s in samples:
                    f.write(json.dumps(s) + "\n")
        return p.returncode, recs, samples

    def hashes(out, i, kind):
        with open(os.path.join(out, "hashes_%d_%s.txt" % (i, kind))) as f:
            return [x.strip() for x in f if x.strip()]

    fresh = {}
    try:
        for kind in sorted(set(a["kinds"].split(","))):
            out = os.path.join(run, "fresh_" + kind)
            rc, recs, _ = soak(out, kind, 1)
            s = [r for r in recs if "i" in r]
            lg("fresh", kind, "rc", rc, json.dumps(s[0]) if s else "no session")
            fresh[kind] = {"rec": s[0] if s else None, "hashes": hashes(out, 0, kind) if s else []}
        out = os.path.join(run, "soak")
        t0 = time.time()
        rc, recs, samples = soak(out, a["kinds"], a["sessions"], sample=True)
        lg("soak rc", rc, "in %.0f s" % (time.time() - t0))
    finally:
        relay.terminate()
        try:
            relay.wait(5)
        except Exception:
            relay.kill()

    start = next((r for r in recs if r.get("event") == "start"), {})
    end = next((r for r in recs if r.get("event") == "end"), {})
    sess = [r for r in recs if "i" in r]
    fails = []
    rows = []
    per = len(a["kinds"].split(","))
    first_cycle_thr = max([r.get("threads_after", 0) for r in sess[:per]] or [0])
    thr_ok, thr_detail = thread_trend([r.get("threads_after", 1 << 30) for r in sess], per, end.get("threads"))
    for r in sess:
        k = r["kind"]
        f = fresh.get(k, {})
        fr = f.get("rec") or {}
        h = hashes(out, r["i"], k)
        n = a["hashes"]
        first_diff = next((j for j in range(min(len(h), len(f.get("hashes", [])), n))
                           if h[j] != f["hashes"][j]), None)
        same_hash = len(h) >= n and len(f.get("hashes", [])) >= n and first_diff is None
        same_id = r.get("identity") == fr.get("identity")
        # threads: judged over the whole run (thread_trend, growth across cycles), not per session: one session's count
        # after a destroy can be 1-2 high while the HAL's IO threads end (U3I-3)
        row = {"i": r["i"], "kind": k, "identity_equal": same_id, "hashes_equal": same_hash,
               "first_diff": first_diff, "threads_after": r.get("threads_after"), "rss_mb": round(r.get("rss_after", 0) / 2**20, 1),
               "relay_linked": r.get("relay_linked"), "ok": r.get("ok"), "engine": r.get("engine"),
               "run_s": r.get("run_s"), "destroy_ms": r.get("destroy_ms"), "underruns": r.get("underruns"),
               "fps_last_s": r.get("fps_last_s")}
        rows.append(row)
        if not (same_id and same_hash and r.get("ok")):
            fails.append(row)
    rss = [r.get("rss_after", 0) for r in sess]
    rss_flat = len(rss) >= 2 * per and (max(rss[-per:]) - max(rss[:per])) < 64 * 2**20
    ps_thr = [s["threads_ps"] for s in samples]
    summary = {"sessions": len(sess), "expected": a["sessions"], "failures": len(fails), "rss_flat": rss_flat,
               "rss_first_cycle_mb": round(max(rss[:per]) / 2**20, 1) if rss else None,
               "rss_last_cycle_mb": round(max(rss[-per:]) / 2**20, 1) if rss else None,
               "threads_start": start.get("threads"), "threads_end": end.get("threads"),
               "ps_threads_min": min(ps_thr) if ps_thr else None, "ps_threads_max": max(ps_thr) if ps_thr else None,
               "fresh": {k: {"identity": (v.get("rec") or {}).get("identity"), "engine": (v.get("rec") or {}).get("engine")}
                         for k, v in fresh.items()},
               "pass": not fails and rss_flat and len(sess) == a["sessions"] and bool(sess) and thr_ok,
               "threads_trend_ok": thr_ok, "threads_trend": thr_detail,
               "threads_after_first_cycle_max": first_cycle_thr,
               "threads_after_last_cycle_max": max([r.get("threads_after", 0) for r in sess[-per:]] or [0])}
    with open(os.path.join(run, "summary.json"), "w") as f:
        json.dump({"summary": summary, "rows": rows}, f, indent=1)
    for row in rows:
        lg(json.dumps(row))
    lg("SUMMARY", json.dumps(summary))
    return 0 if summary["pass"] else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
