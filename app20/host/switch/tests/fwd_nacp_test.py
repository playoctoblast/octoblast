# [3.5 CILA-SWNET F18] fwd_tool.py nacp-fix: without a CRASH argument the byte at 0x30F6 (CrashReport) is left as nacptool wrote it
# (the shipped forwarder's bytes do not move); with 1 only that byte differs. Offline: no keys, no tools, no network.
import os
import subprocess
import sys
import tempfile

TOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "..", "switch20", "forwarder", "fwd_tool.py")
ARGS = ["050C7B1A57660000", "Octoblast", "Unofficial fan project", "3.1"]


def run(blob, extra, args=None):
    with tempfile.TemporaryDirectory() as d:
        p = os.path.join(d, "x.nacp")
        open(p, "wb").write(blob)
        r = subprocess.run([sys.executable, "-I", TOOL, "nacp-fix", p] + (args or ARGS) + extra, capture_output=True, text=True)
        return r.returncode, open(p, "rb").read(), r.stdout


def main():
    base = bytearray(0x4000)
    base[0x30F6] = 0                                   # nacptool's value (F18: CrashReport 0)
    rc0, a, out_a = run(bytes(base), [])
    assert rc0 == 0 and a[0x30F6] == 0 and "crash report from nacptool" in out_a, out_a
    odd = bytearray(base)
    odd[0x30F6] = 1                                    # whatever nacptool wrote stays when nothing is asked
    rc1, b, _ = run(bytes(odd), [])
    assert rc1 == 0 and b[0x30F6] == 1
    rc2, c, out_c = run(bytes(base), ["1"])
    assert rc2 == 0 and c[0x30F6] == 1 and "crash report allow" in out_c, out_c
    diff = [i for i in range(len(a)) if a[i] != c[i]]
    assert diff == [0x30F6], diff                      # only the CrashReport byte differs
    rc3, d, _ = run(bytes(odd), ["0"])
    assert rc3 == 0 and d[0x30F6] == 0
    rc4, _, _ = run(bytes(base), ["2"])
    assert rc4 != 0                                    # anything but 0 / 1 is refused
    # [3.5 FWD-CRASH] the shipped Octoblast NACP (3.1, no CrashReport option) against the new one (3.1.1, CrashReport 1): only the
    # DisplayVersion field (0x3060..0x306F) and the CrashReport byte (0x30F6) differ; the offsets are printed
    new_args = ["050C7B1A57660000", "Octoblast", "Unofficial fan project", "3.1.1"]
    rc5, old, _ = run(bytes(base), [])
    rc6, new, _ = run(bytes(base), ["1"], new_args)
    assert rc5 == 0 and rc6 == 0
    diff2 = [i for i in range(len(old)) if old[i] != new[i]]
    assert diff2 == [0x3063, 0x3064, 0x30F6], diff2     # "3.1" -> "3.1.1": version bytes 3 and 4 ('\0' -> '.', '\0' -> '1'), then CrashReport
    print("fwd_nacp_test: shipped vs new differ at", ", ".join("0x%X (%d -> %d)" % (i, old[i], new[i]) for i in diff2))
    # the two shipped Octoblast confs really ask for it and carry a version that fits the 16-byte field
    import re
    root = os.path.join(os.path.dirname(TOOL))
    for conf, want in (("forwarder-octoblast.conf", "3.7"), ("forwarder-octoblast-test.conf", "3.7-test")):
        t = open(os.path.join(root, conf)).read()
        assert re.search(r"^FWD_CRASH_REPORT=1$", t, re.M), conf
        assert re.search(r"^FWD_VERSION=%s$" % re.escape(want), t, re.M), conf
        assert re.search(r"^FWD_CNMT_VERSION=0$", t, re.M), conf
        assert len(want.encode()) < 0x10
    print("fwd_nacp_test: OK")


main()
