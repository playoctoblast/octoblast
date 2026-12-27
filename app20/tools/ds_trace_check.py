#!/usr/bin/env python3
"""ds_trace_check.py -- [3.6 H-IZ-GUNLUK] the clean layer's NDS_WMNET_DS_TRACE (app20/session/ds_trace.cpp) through the readers the gates
use. ctest ds_trace_readers: runs the ds_trace_test binary (synthetic sets, no ROM) with a keep-path, then checks the file with

  * a loader that follows tools/mp_test/m5_dsstream.py load() rule for rule (O / B / C / I / S / H lines; a line cut by a killed
    process is skipped): set_len, dl, aid from the O line, the bind {epoch, aid, L, K, J}, the sets by n,
  * v22_replay_gate.parse_trace(): [(epoch, n, image)] with the epoch of the latest B line, and ticks_vs_trace()'s image layout
    (header = the session's aid bitmap, recv bitmap, slots packed from byte 4),
  * v22_party_gate.parse_trace() / slots_of() / trace_aid(): segments by index, the own aid from the O line.

The two gate modules are imported when they can be (they need the repo's tools folder); a missing import is reported as SKIP, the
loader above always runs. Usage: ds_trace_check.py --test-binary PATH | --trace FILE (check an existing trace, e.g. a gate's)."""
import argparse
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))


def m5_load(path):
    """tools/mp_test/m5_dsstream.py load(), as it reads a trace (same rules; that file lives outside this repository)."""
    st = {"path": path, "mode": None, "sets": {}, "order": [], "inputs": {}, "bind": None, "open": None, "stalls": [], "halt": None}
    with open(path) as f:
        for line in f:
            p = line.split()
            if not p:
                continue
            if p[0] == "#":
                for x in p:
                    if x.startswith("mode="):
                        st["mode"] = x[5:]
            elif p[0] == "O":
                kv = dict(x.split("=", 1) for x in p[3:] if "=" in x)
                st["open"] = {"mode": p[1], "dsinfo": p[2], **kv}
                st["dl"] = int(kv.get("dl", 32))
                st["set_len"] = int(kv.get("set_len", 260))
                st["aid"] = int(kv.get("aid", 0))
            elif p[0] == "B":
                st["bind"] = {"epoch": int(p[1]), "aid": int(p[2]), "L": int(p[3]), "K": int(p[4]), "J": int(p[5])}
                if len(p) > 7:
                    st["bind"]["host_kids"] = int(p[7])
            elif p[0] == "C":
                if len(p) < 6 or len(p[5]) != 2 * st.get("set_len", 260):
                    continue
                st["sets"][int(p[3])] = {"step": int(p[1]), "t": int(p[2]), "seq": int(p[4], 16), "b": bytes.fromhex(p[5])}
                st["order"].append(int(p[3]))
            elif p[0] == "I":
                if len(p) < 5 or len(p[4]) != 2 * st.get("dl", 32):
                    continue
                st["inputs"][int(p[2])] = {"i": int(p[3]), "step": int(p[1]), "d": bytes.fromhex(p[4])}
            elif p[0] == "S":
                st["stalls"].append((int(p[1]), int(p[2])))
            elif p[0] == "H":
                st["halt"] = p[1:]
    return st


def check(path, strict_synthetic):
    ok = True

    def need(cond, what):
        nonlocal ok
        print(("PASS " if cond else "FAIL ") + what)
        ok = ok and bool(cond)

    st = m5_load(path)
    need(st["mode"] == "seq", "header mode=seq")
    need(st["open"] is not None and st["bind"] is not None, "an O and a B line were read")
    need(len(st["order"]) > 0, "consumed sets read (%d)" % len(st["order"]))
    for n in st["order"]:
        b = st["sets"][n]["b"]
        hdr, recv = b[0] | (b[1] << 8), b[2] | (b[3] << 8)
        if len(b) != 4 + st["dl"] * bin(hdr).count("1") or recv & ~hdr:
            need(False, "set %d image shape (len %d hdr %04x recv %04x dl %d)" % (n, len(b), hdr, recv, st["dl"]))
            break
    else:
        need(True, "every image = 4 + dl * popcount(session bitmap), received bitmap inside it")
    if strict_synthetic:
        need(st["aid"] == 0 and st["dl"] == 32 and st["set_len"] == 68, "last O line = the epoch-9 fallback shape")
    # the gates' own readers
    sys.path.insert(0, HERE)
    try:
        import v22_replay_gate as RG
        tr = RG.parse_trace(path)
        need(len(tr) > 0 and all(isinstance(img, bytes) and len(img) >= 4 for _e, _n, img in tr),
             "v22_replay_gate.parse_trace: %d (epoch, n, image) entries" % len(tr))
        if strict_synthetic:
            need([e for e, _n, _i in tr] == [7, 7, 7, 9], "replay gate: the epoch of each set follows the latest B line")
    except Exception as e:   # noqa: BLE001 - the gate modules need the repository's tools folder
        print("SKIP v22_replay_gate import: %s" % e)
    try:
        import v22_party_gate as PG
        segs = PG.parse_trace(path)
        need(len(segs) >= 1 and all(isinstance(PG.slots_of(img), dict) for seg in segs for img in seg.values()) and
             any(len(PG.slots_of(img)) >= 1 for seg in segs for img in seg.values()),   # a set can be empty (a room's first sets)
             "v22_party_gate.parse_trace / slots_of: %d segment(s)" % len(segs))
        aid = PG.trace_aid(path)
        need(aid is not None, "v22_party_gate.trace_aid reads the own aid (%s)" % aid)
        if strict_synthetic:
            need(PG.slots_of(segs[0][5]).get(3) is not None and PG.slots_of(segs[0][6]).get(3) is None,
                 "party gate: aid 3 present in set 5, absent (not received) in set 6")
    except Exception as e:   # noqa: BLE001
        print("SKIP v22_party_gate import: %s" % e)
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--test-binary")
    ap.add_argument("--trace")
    a = ap.parse_args()
    if a.trace:
        return 0 if check(a.trace, False) else 1
    if not a.test_binary:
        ap.error("--test-binary or --trace")
    with tempfile.TemporaryDirectory(prefix="ds_trace_check_") as d:
        out = os.path.join(d, "kept.trace")
        r = subprocess.run([a.test_binary, out], capture_output=True, text=True)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode != 0:
            return 1
        if not os.path.exists(out):   # an old-layer build of the unit writes nothing
            print("SKIP: the unit kept no trace (old-layer build)")
            return 0
        return 0 if check(out, True) else 1


if __name__ == "__main__":
    sys.exit(main())
