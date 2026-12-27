#!/usr/bin/env python3
"""check_elf.py <linked.elf> [...]: PS4 link checks (run as `python3 -I check_elf.py`). Prints the PT_TLS header and
fails (exit 1) when its p_align is below 32: create-fself writes TLS align 0x20 into eboot.bin and the console loader
sizes the TLS block with it, so a smaller ELF alignment makes every %fs-relative thread_local access miss (probe_hello,
FW 9.00: `thread_local int = 7` read 0). Fix: ps4/src/tls_align.c in the executable."""
import struct
import sys

PT_TLS = 7


def phdrs(path):
    d = open(path, "rb").read()
    assert d[:4] == b"\x7fELF", path + ": not an ELF"
    phoff = struct.unpack_from("<Q", d, 32)[0]
    phnum = struct.unpack_from("<H", d, 56)[0]
    for k in range(phnum):
        yield struct.unpack_from("<IIQQQQQQ", d, phoff + k * 56)


def fself_authinfo(path):
    """check_elf.py --fself-authinfo eboot.bin: the SELF fake-auth-info record (at header_size + meta_size - 0x100, a u64
    size followed by paid and the caps) must have size 0x88 = sizeof(self_auth_info); the HEN/GoldHEN fake-SELF loader
    copies the embedded auth info only then. A wrong --authinfo string length (PS4-1c r1: 9 extra '0' = 0x8c) is silently
    accepted by create-fself."""
    d = open(path, "rb").read()
    assert d[:4] == b"\x4f\x15\x3d\x1d", path + ": not a SELF"
    hs, ms = struct.unpack_from("<HH", d, 0xC)
    o = hs + ms - 0x100
    size, paid = struct.unpack_from("<QQ", d, o)
    ok = size == 0x88
    print("%s: fake-auth-info at 0x%x size 0x%x paid 0x%016x %s" % (path, o, size, paid, "OK" if ok else "FAIL (need 0x88)"))
    return 0 if ok else 1


if sys.argv[1:2] == ["--fself-authinfo"]:
    sys.exit(max(fself_authinfo(a) for a in sys.argv[2:]))

bad = 0
for path in sys.argv[1:]:
    tls = [p for p in phdrs(path) if p[0] == PT_TLS]
    if not tls:
        print("%s: no PT_TLS (fine if nothing is thread_local)" % path)
        continue
    _, _, off, va, _, fsz, msz, al = tls[0]
    ok = al >= 32
    print("%s: PT_TLS filesz 0x%x memsz 0x%x align 0x%x %s" % (path, fsz, msz, al, "OK" if ok else "FAIL (need >= 0x20: link ps4/src/tls_align.c)"))
    bad += 0 if ok else 1
sys.exit(1 if bad else 0)
