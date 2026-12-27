#!/usr/bin/env python3
"""[SEC-4 r2] Regression inputs for harness a (fuzz_state, BLT2_FUZZ_MODE=whole).

Makes states with a rendered polygon of 1 or 2 vertices (Vertices[n..9] = null) from a real seed. The core never
makes such a polygon (clipping yields 0 or >= 3 vertices), and the soft renderer's SetupPolygon reads Vertices[1]
for a flat polygon, so before r2 the validator accepted it and the first RunFrame crashed (null dereference,
GPU3D_Soft.cpp SetupPolygon). Each output must now be refused by state_guard::check.

The seed and the outputs are ROM-derived: they stay outside git (e.g. wt/w35-sec4-target/corpus/regress/).
Usage: regress_poly_vertices.py <real seed .state> <out dir>
Offsets follow GPU3D::DoSavestate in the 2.0 core (as state_guard.cpp sec_gp3d reads it).
"""
import os
import struct
import sys

NONE = 0xFFFFFFFF
VB = 64          # bytes per saved vertex
PB = 188         # bytes per saved polygon


def sections(b):
    off, secs = 0x10, {}
    while off < len(b):
        ln = struct.unpack_from('<I', b, off + 4)[0]
        secs[bytes(b[off:off + 4])] = off + 16
        off += ln
    return secs


def make(seed, n):
    b = bytearray(seed)
    g = sections(b)[b'GP3D']
    o_bank = g + 7369
    bank = struct.unpack_from('<I', b, o_bank)[0]
    vram = g + 7393
    pram = vram + 12288 * VB
    o_nr = pram + 4096 * PB + 524 + 20
    poly = 2048 if bank else 0
    struct.pack_into('<I', b, o_bank + 8, 1)       # NumPolygons = 1
    struct.pack_into('<I', b, o_bank + 12, 0)      # NumOpaquePolygons = 0
    struct.pack_into('<I', b, o_nr, 1)             # RenderNumPolygons = 1
    struct.pack_into('<I', b, o_nr + 4, poly)      # render[0] = the current bank's polygon 0
    p = pram + poly * PB
    struct.pack_into('<10I', b, p, *list(range(n)), *([NONE] * (10 - n)))
    struct.pack_into('<I', b, p + 40, n)           # NumVertices
    struct.pack_into('<IIii', b, p + 160, 0, 0, 10, 10)   # VTop = VBottom = 0, YTop = YBottom = 10 (flat)
    for v in range(n):
        struct.pack_into('<i', b, vram + v * VB + 12, 1)  # Position[3] != 0: not degenerate
    return bytes(b)


def main():
    seed = open(sys.argv[1], 'rb').read()
    os.makedirs(sys.argv[2], exist_ok=True)
    for n in (1, 2):
        path = os.path.join(sys.argv[2], 'poly_n%d.state' % n)
        with open(path, 'wb') as f:
            f.write(make(seed, n))
        print(path)


if __name__ == '__main__':
    main()
