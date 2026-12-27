#!/usr/bin/env python3
"""patch_manifest_acp.py -- TEST ONLY (RV-1, docs/WIN_SHIMS.md): turn the activeCodePage element of
blt2.exe's embedded application manifest into an XML comment of the same length, in place.

  python3 patch_manifest_acp.py EXE

The executable then runs in the machine's real legacy ANSI code page (e.g. 1252 on an English Windows 11), the way every
blt2.exe runs on Windows 8 / 10 before 1903, where Windows ignores the element. Only vm_shim_variants.sh calls it, on
test-only variants (blt2_acp*.exe, which carry the test marker). Same length: no PE offset, size or section changes;
the unsigned PE's checksum field is not checked by the loader for an application. Exactly one element must be found.
"""
import sys

ELEMENT = b'<activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>'


def main():
    path = sys.argv[1]
    with open(path, "rb") as f:
        data = f.read()
    n = data.count(ELEMENT)
    if n != 1:
        print("patch_manifest_acp: %d copies of the activeCodePage element in %s (want 1)" % (n, path))
        return 1
    at = data.index(ELEMENT)
    comment = b"<!--" + b" " * (len(ELEMENT) - 7) + b"-->"
    assert len(comment) == len(ELEMENT)
    out = data[:at] + comment + data[at + len(ELEMENT):]
    assert len(out) == len(data) and out.count(ELEMENT) == 0 and b"activeCodePage" not in out[at:at + len(ELEMENT)]
    with open(path, "wb") as f:
        f.write(out)
    print("patch_manifest_acp: %s: activeCodePage element at file offset 0x%x (%d bytes) is now a comment" % (path, at, len(ELEMENT)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
