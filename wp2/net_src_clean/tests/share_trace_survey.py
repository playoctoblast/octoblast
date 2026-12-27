#!/usr/bin/env python3
"""share_trace_survey.py -- what the share layer's Steps wrote into the game's set buffer, from a hand-over trace.

For every Step (C1 site 2) it pairs the set-buffer write (W at r2) with the set the Step consumed (the oldest set
taken and not yet consumed, number order) and counts: the header (first two u16) against the set's received bitmap
and the station's aid, the written length, whether the slots equal the set's records (absent slots zero), the push
index against n - K. Prints a summary per trace. Analysis aid of the P2-3 design; reads hand-over copies only.
"""
import collections
import gzip
import sys


def kv(parts):
    d = {}
    for p in parts:
        if "=" in p:
            k, v = p.split("=", 1)
            d[k] = v
    return d


def survey(path):
    op = gzip.open if path.endswith(".gz") else open
    st = collections.Counter()
    hdr = collections.Counter()
    queue, aid, K, J, epoch = [], None, 0, 0, None
    step = None
    with op(path, "rt") as f:
        for line in f:
            if line.startswith("C1 "):
                p = line.split()
                step = {"site": p[3], "r": kv(p[4:]), "w": [], "push": None} if p[3] == "2" else None
                if p[3] != "2":
                    st["site" + p[3]] += 1
            elif line.startswith("N ") and "ev=DsOpen" in line:
                d = kv(line.split("DS_OPEN", 1)[1].split())
                epoch, aid, K, J = d["ds"], int(d["aid"]), int(d["k"]), int(d["j"])
                queue = []
                st["opens"] += 1
            elif step is not None and line.startswith("N ") and " ds_take_set " in line and " ret=1 " in line:
                right = line.split(" | ", 1)[1].split()
                d = kv(right[1:5])
                data = bytes.fromhex(right[5]) if len(right) > 5 and right[5] != "-" else b""
                if d["ds"] == epoch:
                    queue.append((int(d["n"]), int(d["recv"], 16), int(d["len"]), data))
                else:
                    st["other_epoch_set"] += 1
            elif step is not None and line.startswith("W "):
                p = line.split()
                step["w"].append((int(p[1], 16), bytes.fromhex(p[2])))
            elif step is not None and line.startswith("N ") and " ds_push_input " in line:
                step["push"] = int(kv(line.split())["b"])
            elif step is not None and line.startswith("C1E"):
                r0 = int(kv(line.split())["r0"], 16)
                cyc = kv(line.split())["cycles"]
                st["r%d_c%s" % (r0, cyc)] += 1
                r2 = int(step["r"]["r2"], 16)
                if r0 == 0 and queue:
                    n, recv, dl, data = queue.pop(0)
                    ws = [w for w in step["w"] if w[0] == r2]
                    if not ws:
                        st["no_setbuf_write"] += 1
                    else:
                        b = ws[-1][1]
                        st["wlen_%x" % len(b)] += 1
                        h0, h1 = b[0] | b[1] << 8, b[2] | b[3] << 8
                        hdr[("h0=%04x" % h0, "h1==recv" if h1 == recv else "h1=%04x recv=%04x" % (h1, recv),
                             "lead" if n < J else "norm", "recv0" if recv == 0 else "recvX")] += 1
                        exp = bytearray(len(b) - 4)
                        i = 0
                        for a in range(16):
                            if recv >> a & 1:
                                if 32 * a + dl <= len(exp):
                                    exp[32 * a:32 * a + dl] = data[i * dl:(i + 1) * dl]
                                i += 1
                        st["slots_equal" if bytes(exp) == b[4:] else "slots_DIFFER"] += 1
                    if step["push"] is not None:
                        st["push_ok" if step["push"] == n - K else "push_index_DIFF"] += 1
                    else:
                        st["consumed_no_push"] += 1
                elif r0 == 0:
                    st["consumed_empty_queue"] += 1
                else:
                    if step["push"] is not None:
                        st["push_on_nonzero"] += 1
                    if [w for w in step["w"]]:
                        st["write_on_nonzero"] += 1
                step = None
    return st, hdr, aid


for p in sys.argv[1:]:
    st, hdr, aid = survey(p)
    print("==", p, "aid", aid)
    print("  ", dict(sorted(st.items())))
    for k, v in sorted(hdr.items()):
        print("   ", k, v)
