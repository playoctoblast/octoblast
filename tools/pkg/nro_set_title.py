#!/usr/bin/env python3
"""nro_set_title.py IN.nro OUT.nro "Title" -- copy an NRO and rewrite the hbmenu title in its NACP asset (PKG-35-KONSOL, A-021).

Only the 16 title name fields of the NACP inside the NRO's ASET section change (0x200 bytes each, at 16 x 0x300). The code, the
RomFS, the icon, the author and the version are copied byte for byte; the room identity is a function of the sources, so it does
not change. The IN file is never modified. Prints the old and the new title and the sha256 of the result.
"""
import hashlib
import struct
import sys


def main(argv):
    if len(argv) != 4:
        print(__doc__, file=sys.stderr)
        return 2
    src, dst, title = argv[1:4]
    t = title.encode("utf-8")
    if not t or len(t) >= 0x200:
        print("title must be 1..511 bytes", file=sys.stderr)
        return 2
    d = bytearray(open(src, "rb").read())
    if d[0x10:0x14] != b"NRO0":
        print("not an NRO", file=sys.stderr)
        return 1
    size = struct.unpack_from("<I", d, 0x18)[0]
    a = size
    if d[a:a + 4] != b"ASET":
        print("no ASET section", file=sys.stderr)
        return 1
    nacp_off, nacp_len = struct.unpack_from("<QQ", d, a + 0x18)
    if nacp_len != 0x4000:
        print("unexpected NACP size %d" % nacp_len, file=sys.stderr)
        return 1
    base = a + nacp_off
    old = None
    changed = 0
    for lang in range(16):
        o = base + lang * 0x300
        cur = bytes(d[o:o + 0x200]).split(b"\0", 1)[0]
        if not cur:
            continue
        old = old or cur
        d[o:o + 0x200] = t + b"\0" * (0x200 - len(t))
        changed += 1
    if not changed:
        print("no populated title slot", file=sys.stderr)
        return 1
    open(dst, "wb").write(bytes(d))
    print("title %r -> %r in %d slots; %s %d bytes sha256 %s" %
          (old.decode("utf-8"), title, changed, dst, len(d), hashlib.sha256(bytes(d)).hexdigest()))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
