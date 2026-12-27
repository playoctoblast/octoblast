import struct, sys, zlib
d = open(sys.argv[1], "rb").read()
p = 8; idat = b""; w = h = ch = 0
while p < len(d):
    n, t = struct.unpack(">I4s", d[p:p+8]); body = d[p+8:p+8+n]; p += 12 + n
    if t == b"IHDR": w, h, bd, ct = struct.unpack(">IIBB", body[:10]); ch = {2: 3, 6: 4, 0: 1}.get(ct, 4)
    if t == b"IDAT": idat += body
raw = zlib.decompress(idat)
stride = 1 + w * ch
nz = sum(1 for y in range(0, h, 37) for x in range(0, w, 7) for b in raw[y*stride+1+x*ch:y*stride+1+x*ch+3] if b)
print("NONBLACK" if nz > 50 else "BLACK", w, h, nz)
