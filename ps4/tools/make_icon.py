#!/usr/bin/env python3
"""make_icon.py <out.png> <r> <g> <b>: a plain 512x512 RGB PNG (stdlib only) with a lighter inner square, used as the
sce_sys/icon0.png of the TEST packages. Run as `python3 -I make_icon.py ...`. It is a placeholder, not artwork."""
import struct
import sys
import zlib


def chunk(tag, data):
    c = struct.pack(">I", len(data)) + tag + data
    return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def main():
    out, r, g, b = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4])
    n = 512
    rows = []
    for y in range(n):
        row = bytearray([0])
        for x in range(n):
            inner = 128 <= x < 384 and 128 <= y < 384
            row += bytes((min(255, r + 90), min(255, g + 90), min(255, b + 90))) if inner else bytes((r, g, b))
        rows.append(bytes(row))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", n, n, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(b"".join(rows), 9)) + chunk(b"IEND", b"")
    open(out, "wb").write(png)


main()
