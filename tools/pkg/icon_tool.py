#!/usr/bin/env python3
"""icon_tool.py: the stdlib helpers of tools/pkg/make_icons.sh (the Octoblast icon, PLAN 8.1 rulings 80 and 384;
docs/V3_R_HOST.md). Standard library only, nothing is downloaded; run it with `python3 -I`.

  icon_tool.py ico OUT.ico SIZE:FILE.png [SIZE:FILE.png ...]   pack PNGs into a Windows .ico
  icon_tool.py ico-check FILE.ico 16,24,32,48,64,256           parse an .ico; exit 1 unless it holds exactly these sizes
  icon_tool.py jpeg-strip IN.jpg OUT.jpg                       copy a JPEG without its APP1-APP15 / COM segments
  icon_tool.py jpeg-check FILE.jpg WIDTH HEIGHT                exit 1 unless baseline (SOF0), 8-bit, 3 components, W x H
  icon_tool.py png-strip FILE.png...                          keep only the chunks that draw a PNG (in place)
  icon_tool.py png-meta FILE...                                exit 1 if a PNG (also inside .icns/.ico) has metadata
                                                               (the bare colour-space/size Exif of iconutil is allowed)
  icon_tool.py closer IMAGE REF_A.png REF_B.png A|B            exit 1 unless IMAGE (a PNG, or ico:FILE.ico:SIZE) is
                                                               nearer to the expected crop (mean RGB difference < 8)
  icon_tool.py extend IN.png OUT.png CANVAS                    the picture in the middle of a CANVAS x CANVAS square of its
                                                               own plain background colour, without a visible edge
  icon_tool.py plate IN.png OUT.png CANVAS RADIUS              the picture with round corners in the middle of a transparent
                                                               CANVAS x CANVAS square (the shape of a Mac app icon)
  icon_tool.py background FILE.png                             print the plain background colour as #RRGGBB
  icon_tool.py circle FILE.png DIAMETER                        exit 1 unless everything that is not the plain background
                                                               lies inside the centred circle (a launcher's round mask)

ico: entries up to 64 px are stored as classic 32-bit BGRA DIBs (BITMAPINFOHEADER + XOR image + AND mask), which every
Windows version and every resource compiler reads; 256 px is stored as the PNG itself (the Vista+ form for the big
entry, which keeps the file small). The PNG decoder covers what macOS `sips` writes: 8-bit RGB or RGBA, not interlaced,
filter types 0-4 (ancillary chunks such as iCCP or eXIf are skipped, so no metadata reaches the DIB entries).
ico-check prints one line per entry (width, height, bit count, PNG/DIB, bytes) and checks the order, 32 bits, PNG only
for 256 and a BITMAPINFOHEADER that matches every DIB entry.
jpeg-strip keeps SOI, APP0 (JFIF) and everything from the first non-APP marker on: the Switch icon carries no Exif, XMP
or Photoshop block. jpeg-check: hbmenu decodes the NRO icon as a 256x256 baseline JPEG; a progressive one (SOF2) fails.
"""

import struct
import sys
import zlib

PNG_SIG = b"\x89PNG\r\n\x1a\n"


def png_decode(data):
    """(width, height, rows) of an 8-bit RGB/RGBA PNG; rows are lists of (r, g, b, a) tuples, top row first."""
    if data[:8] != PNG_SIG:
        raise ValueError("not a PNG file")
    pos = 8
    ihdr = None
    idat = bytearray()
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        pos += 12 + length
        if ctype == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", body)
        elif ctype == b"IDAT":
            idat += body
        elif ctype == b"IEND":
            break
    if ihdr is None:
        raise ValueError("PNG without IHDR")
    w, h, depth, color, _comp, _filt, interlace = ihdr
    if depth != 8 or color not in (2, 6) or interlace != 0:
        raise ValueError("unsupported PNG (depth %d, colour type %d, interlace %d): want 8-bit RGB/RGBA, not "
                         "interlaced" % (depth, color, interlace))
    bpp = 3 if color == 2 else 4
    raw = zlib.decompress(bytes(idat))
    stride = w * bpp
    if len(raw) != h * (stride + 1):
        raise ValueError("PNG data size %d does not match %dx%d" % (len(raw), w, h))
    prev = bytearray(stride)
    rows = []
    for y in range(h):
        off = y * (stride + 1)
        ft = raw[off]
        cur = bytearray(raw[off + 1:off + 1 + stride])
        if ft == 1:
            for i in range(bpp, stride):
                cur[i] = (cur[i] + cur[i - bpp]) & 0xFF
        elif ft == 2:
            for i in range(stride):
                cur[i] = (cur[i] + prev[i]) & 0xFF
        elif ft == 3:
            for i in range(stride):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (cur[i] + ((left + prev[i]) >> 1)) & 0xFF
        elif ft == 4:
            for i in range(stride):
                a = cur[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                cur[i] = (cur[i] + pr) & 0xFF
        elif ft != 0:
            raise ValueError("bad PNG filter type %d in row %d" % (ft, y))
        row = []
        for x in range(w):
            px = cur[x * bpp:(x + 1) * bpp]
            row.append((px[0], px[1], px[2], px[3] if bpp == 4 else 255))
        rows.append(row)
        prev = cur
    return w, h, rows


PNG_KEEP = (b"IHDR", b"PLTE", b"tRNS", b"sRGB", b"IDAT", b"IEND")


def png_strip(data):
    """The PNG with only the chunks that draw it (IHDR, PLTE, tRNS, sRGB, IDAT, IEND): no eXIf, iTXt/tEXt/zTXt (XMP),
    iCCP, gAMA/cHRM, pHYs or time stamp, so no metadata of the source picture travels into a package."""
    if data[:8] != PNG_SIG:
        raise ValueError("not a PNG file")
    out = bytearray(PNG_SIG)
    pos = 8
    while pos + 8 <= len(data):
        length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
        chunk = data[pos:pos + 12 + length]
        pos += 12 + length
        if ctype in PNG_KEEP:
            out += chunk
        if ctype == b"IEND":
            break
    return bytes(out)


EXIF_BARE_TAGS = {0x8769, 0xA001, 0xA002, 0xA003}   # Exif IFD pointer, ColorSpace, PixelXDimension, PixelYDimension


def png_encode(w, h, rows, alpha):
    """A PNG (8-bit RGBA, or RGB without `alpha`) of rows as png_decode gives them."""
    raw = bytearray()
    for row in rows:
        raw.append(0)
        for px in row:
            raw += bytes(px if alpha else px[:3])

    def chunk(ctype, body):
        return struct.pack(">I", len(body)) + ctype + body + struct.pack(">I", zlib.crc32(ctype + body))
    return (PNG_SIG + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6 if alpha else 2, 0, 0, 0)) + chunk(b"sRGB", b"\0") +
            chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def background_of(w, h, rows):
    """The plain background colour: the median of a ring 4 to 12 pixels inside the edge (the outermost row is darker)."""
    ring = [rows[y][x] for y in range(h) for x in range(w)
            if 4 <= min(x, y, w - 1 - x, h - 1 - y) < 12]
    return tuple(sorted(p[c] for p in ring)[len(ring) // 2] for c in range(3))


def off_background(p, bg):
    return max(abs(p[0] - bg[0]), abs(p[1] - bg[1]), abs(p[2] - bg[2]))


def extend(w, h, rows, canvas):
    """The picture centred on a larger square of its background colour. In its outer 24 pixels the background (and only
    the background: up to 40 away from the colour) fades into the plain colour, so no edge of the picture shows."""
    bg = background_of(w, h, rows)
    x0, y0 = (canvas - w) // 2, (canvas - h) // 2
    if x0 < 0 or y0 < 0:
        raise ValueError("the canvas %d is smaller than the picture %dx%d" % (canvas, w, h))
    plain = bg + (255,)
    out = []
    for cy in range(canvas):
        y = cy - y0
        if not 0 <= y < h:
            out.append([plain] * canvas)
            continue
        row = [plain] * x0
        for x in range(w):
            p = rows[y][x]
            d = min(x, y, w - 1 - x, h - 1 - y)
            if d < 24 and off_background(p, bg) < 40:
                t = d / 24.0
                p = tuple(int(round(bg[c] + (p[c] - bg[c]) * t)) for c in range(3)) + (255,)
            row.append(p)
        out.append(row + [plain] * (canvas - x0 - w))
    return canvas, canvas, out


def plate(w, h, rows, canvas, radius):
    """The picture with corners of `radius` (one pixel of anti-aliasing) centred on a transparent square."""
    x0, y0 = (canvas - w) // 2, (canvas - h) // 2
    clear = (0, 0, 0, 0)
    out = [[clear] * canvas for _ in range(canvas)]
    for y in range(h):
        for x in range(w):
            dx = max(radius - (x + 0.5), (x + 0.5) - (w - radius), 0.0)
            dy = max(radius - (y + 0.5), (y + 0.5) - (h - radius), 0.0)
            cover = min(max(radius + 0.5 - (dx * dx + dy * dy) ** 0.5, 0.0), 1.0) if dx and dy else 1.0
            if cover > 0:
                out[y0 + y][x0 + x] = rows[y][x][:3] + (int(round(255 * cover)),)
    return canvas, canvas, out


def exif_is_bare(blob):
    """True for the minimal Exif that macOS ImageIO/iconutil writes into every PNG it stores (colour space and pixel
    size only): no source metadata. Any other tag (make, model, date, GPS, MakerNote, ...) makes it False."""
    try:
        bo = ">" if blob[:2] == b"MM" else "<"
        if blob[:2] not in (b"MM", b"II"):
            return False
        todo, seen = [struct.unpack_from(bo + "I", blob, 4)[0]], set()
        while todo:
            off = todo.pop()
            if off in seen or off + 2 > len(blob):
                return off == 0
            seen.add(off)
            n = struct.unpack_from(bo + "H", blob, off)[0]
            for k in range(n):
                tag, _typ, _cnt, val = struct.unpack_from(bo + "HHII", blob, off + 2 + 12 * k)
                if tag not in EXIF_BARE_TAGS:
                    return False
                if tag == 0x8769:
                    todo.append(val)
        return True
    except struct.error:
        return False


def dib_entry(w, h, rows):
    """A 32-bit icon DIB: BITMAPINFOHEADER (height doubled), BGRA rows bottom-up, then an all-zero AND mask."""
    mask_stride = ((w + 31) // 32) * 4
    xor = bytearray()
    for row in reversed(rows):
        for r, g, b, a in row:
            xor += bytes((b, g, r, a))
    mask = bytes(mask_stride * h)
    hdr = struct.pack("<IiiHHIIiiII", 40, w, 2 * h, 1, 32, 0, len(xor) + len(mask), 0, 0, 0, 0)
    return hdr + bytes(xor) + mask


def pack(out_path, specs):
    entries = []
    for spec in specs:
        size_s, path = spec.split(":", 1)
        size = int(size_s)
        data = open(path, "rb").read()
        w, h, rows = png_decode(data)
        if (w, h) != (size, size):
            raise ValueError("%s is %dx%d, expected %dx%d" % (path, w, h, size, size))
        blob = png_strip(data) if size >= 256 else dib_entry(w, h, rows)
        entries.append((size, blob))
    out = bytearray(struct.pack("<HHH", 0, 1, len(entries)))
    offset = 6 + 16 * len(entries)
    for size, blob in entries:
        dim = 0 if size >= 256 else size
        out += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    for _size, blob in entries:
        out += blob
    with open(out_path, "wb") as f:
        f.write(out)
    return len(out)


def read_entries(data):
    """[(width, height, bitcount, kind, size, offset)] of an .ico file; raises ValueError on a malformed file."""
    if len(data) < 6:
        raise ValueError("too short for an ICONDIR")
    reserved, typ, count = struct.unpack_from("<HHH", data, 0)
    if reserved != 0 or typ != 1 or count == 0:
        raise ValueError("not an icon file (reserved %d, type %d, count %d)" % (reserved, typ, count))
    out = []
    for k in range(count):
        o = 6 + 16 * k
        if o + 16 > len(data):
            raise ValueError("ICONDIRENTRY %d past the end" % k)
        bw, bh, _cc, _res, planes, bits, size, off = struct.unpack_from("<BBBBHHII", data, o)
        if off + size > len(data) or size < 40:
            raise ValueError("entry %d (offset %d, %d bytes) past the end" % (k, off, size))
        blob = data[off:off + size]
        w, h = bw or 256, bh or 256
        if blob[:8] == PNG_SIG:
            kind = "PNG"
            pw, ph = struct.unpack(">II", blob[16:24])
            if (pw, ph) != (w, h):
                raise ValueError("entry %d: PNG is %dx%d, the directory says %dx%d" % (k, pw, ph, w, h))
        else:
            kind = "DIB"
            bi_size, dw, dh, dplanes, dbits = struct.unpack_from("<IiiHH", blob, 0)
            if bi_size != 40 or dw != w or dh != 2 * h or dplanes != 1 or dbits != bits:
                raise ValueError("entry %d: BITMAPINFOHEADER %r does not match %dx%d %d-bit" %
                                 (k, (bi_size, dw, dh, dplanes, dbits), w, h, bits))
            want = 40 + w * h * 4 + ((w + 31) // 32) * 4 * h
            if size != want:
                raise ValueError("entry %d: %d bytes, a %dx%d 32-bit DIB with its mask has %d" % (k, size, w, h, want))
        if planes != 1:
            raise ValueError("entry %d: planes %d" % (k, planes))
        out.append((w, h, bits, kind, size, off))
    return out


def jpeg_segments(data):
    """[(marker, offset, total length)] of the segments before the scan data (SOS included); ValueError if malformed."""
    if data[:2] != b"\xff\xd8":
        raise ValueError("no JPEG SOI marker")
    out = []
    i = 2
    while True:
        if i + 4 > len(data) or data[i] != 0xFF:
            raise ValueError("bad JPEG segment at offset %d" % i)
        m = data[i + 1]
        if m == 0xFF:          # fill byte
            i += 1
            continue
        length = struct.unpack(">H", data[i + 2:i + 4])[0]
        out.append((m, i, 2 + length))
        if m == 0xDA:          # SOS: entropy-coded data follows
            return out
        i += 2 + length


def jpeg_strip(src, dst):
    data = open(src, "rb").read()
    segs = jpeg_segments(data)
    out = bytearray(b"\xff\xd8")
    dropped = 0
    for m, off, n in segs:
        if 0xE1 <= m <= 0xEF or m == 0xFE:
            dropped += n
            continue
        out += data[off:off + n]
    sos_end = segs[-1][1] + segs[-1][2]
    out += data[sos_end:]
    with open(dst, "wb") as f:
        f.write(out)
    return len(out), dropped


def jpeg_check(path, want_w, want_h):
    data = open(path, "rb").read()
    segs = jpeg_segments(data)
    sof = [(m, off) for m, off, _n in segs if 0xC0 <= m <= 0xCF and m not in (0xC4, 0xC8, 0xCC)]
    if not sof:
        return False, "no SOF marker"
    m, off = sof[0]
    prec, h, w, ncomp = struct.unpack(">BHHB", data[off + 4:off + 10])
    if m != 0xC0:
        return False, "SOF%d (0x%02X), not baseline SOF0" % (m - 0xC0, m)
    if (w, h) != (want_w, want_h) or prec != 8 or ncomp != 3:
        return False, "%dx%d, %d-bit, %d components (want %dx%d, 8-bit, 3)" % (w, h, prec, ncomp, want_w, want_h)
    if not data.rstrip(b"\x00").endswith(b"\xff\xd9"):
        return False, "no EOI marker"
    apps = sorted({"APP%d" % (mm - 0xE0) for mm, _o, _n in segs if 0xE0 <= mm <= 0xEF})
    return True, "baseline SOF0, %dx%d, 8-bit, 3 components, %d bytes, segments %s" % (w, h, len(data),
                                                                                      ",".join(apps) or "no APPn")


def load_pixels(spec):
    """(w, h, rows) of a PNG file, or of one entry of an .ico file written as ico:FILE:SIZE."""
    if spec.startswith("ico:"):
        path, size_s = spec[4:].rsplit(":", 1)
        size = int(size_s)
        data = open(path, "rb").read()
        for w, h, _bits, kind, n, off in read_entries(data):
            if w != size:
                continue
            blob = data[off:off + n]
            if kind == "PNG":
                return png_decode(blob)
            rows = []
            for y in range(h):          # bottom-up BGRA after the 40-byte header
                o = 40 + (h - 1 - y) * w * 4
                rows.append([(blob[o + 4 * x + 2], blob[o + 4 * x + 1], blob[o + 4 * x], blob[o + 4 * x + 3])
                             for x in range(w)])
            return w, h, rows
        raise ValueError("%s has no %d px entry" % (path, size))
    return png_decode(open(spec, "rb").read())


def mean_diff(a, b):
    """Mean RGB difference of two pictures of one size; transparent parts count as white (a lost round corner shows)."""
    (wa, ha, ra), (wb, hb, rb) = a, b
    if (wa, ha) != (wb, hb):
        raise ValueError("sizes differ: %dx%d vs %dx%d" % (wa, ha, wb, hb))
    tot = 0
    for row_a, row_b in zip(ra, rb):
        for pa, pb in zip(row_a, row_b):
            if pa[3] != 255 or pb[3] != 255:
                pa = [255 + (c - 255) * pa[3] / 255.0 for c in pa[:3]]
                pb = [255 + (c - 255) * pb[3] / 255.0 for c in pb[:3]]
            tot += abs(pa[0] - pb[0]) + abs(pa[1] - pb[1]) + abs(pa[2] - pb[2])
    return tot / float(3 * wa * ha)


def main(argv):
    cmd = argv[0] if argv else ""
    if cmd == "closer" and len(argv) == 5:
        # closer IMAGE REF_A REF_B WANT: which reference (the whole picture A or the close-up B, rendered at the same
        # size) the image is nearer to; exit 1 unless that is WANT
        img = load_pixels(argv[1])
        da, db = mean_diff(img, load_pixels(argv[2])), mean_diff(img, load_pixels(argv[3]))
        got = "A" if da < db else "B"
        ok = got == argv[4] and min(da, db) < 8.0
        print("icon_tool: %s %s is crop %s (mean diff to A %.2f, to B %.2f; want %s)" %
              ("OK" if ok else "FAIL", argv[1], got, da, db, argv[4]))
        return 0 if ok else 1
    if cmd == "ico" and len(argv) >= 3:
        n = pack(argv[1], argv[2:])
        print("icon_tool: wrote %s (%d bytes, %d entries)" % (argv[1], n, len(argv) - 2))
        return 0
    if cmd == "ico-check" and len(argv) == 3:
        data = open(argv[1], "rb").read()
        try:
            ents = read_entries(data)
        except ValueError as e:
            print("icon_tool: ico FAIL %s: %s" % (argv[1], e))
            return 1
        for w, h, bits, kind, size, off in ents:
            print("  %dx%d %d-bit %s %d bytes at %d" % (w, h, bits, kind, size, off))
        want = [int(x) for x in argv[2].split(",")]
        have = [w for w, _h, _b, _k, _s, _o in ents]
        ok = have == want and all(w == h and b == 32 for w, h, b, _k, _s, _o in ents)
        ok = ok and all((k == "PNG") == (w >= 256) for w, _h, _b, k, _s, _o in ents)
        print("icon_tool: ico %s (entries %s, expected %s)" % ("OK" if ok else "FAIL", have, want))
        return 0 if ok else 1
    if cmd == "png-strip" and len(argv) >= 2:
        for path in argv[1:]:
            data = open(path, "rb").read()
            out = png_strip(data)
            with open(path, "wb") as f:
                f.write(out)
        print("icon_tool: stripped %d PNG file(s) to their drawing chunks" % (len(argv) - 1))
        return 0
    if cmd == "png-meta" and len(argv) >= 2:
        # exit 1 when a PNG (or a PNG inside an .icns / .ico file) carries a metadata chunk
        bad = 0
        meta = (b"eXIf", b"iTXt", b"tEXt", b"zTXt", b"iCCP", b"tIME")
        for path in argv[1:]:
            data = open(path, "rb").read()
            i = data.find(PNG_SIG)
            while i != -1:
                pos = i + 8
                while pos + 8 <= len(data):
                    length, ctype = struct.unpack(">I4s", data[pos:pos + 8])
                    if ctype in meta and not (ctype == b"eXIf" and exif_is_bare(data[pos + 8:pos + 8 + length])):
                        print("icon_tool: FAIL %s: a %s chunk in the PNG at offset %d" % (path, ctype.decode(), i))
                        bad += 1
                    pos += 12 + length
                    if ctype == b"IEND" or length > len(data):
                        break
                i = data.find(PNG_SIG, pos)
        print("icon_tool: png metadata %s (%d file(s))" % ("FAIL" if bad else "OK, none", len(argv) - 1))
        return 1 if bad else 0
    if cmd in ("extend", "plate") and len(argv) == (4 if cmd == "extend" else 5):
        w, h, rows = png_decode(open(argv[1], "rb").read())
        if cmd == "extend":
            w, h, rows = extend(w, h, rows, int(argv[3]))
        else:
            w, h, rows = plate(w, h, rows, int(argv[3]), float(argv[4]))
        with open(argv[2], "wb") as f:
            f.write(png_encode(w, h, rows, cmd == "plate"))
        return 0
    if cmd == "background" and len(argv) == 2:
        print("#%02X%02X%02X" % background_of(*png_decode(open(argv[1], "rb").read())))
        return 0
    if cmd == "circle" and len(argv) == 3:
        # the farthest figure pixel from the centre (a pixel 60 or more away from the background colour)
        w, h, rows = png_decode(open(argv[1], "rb").read())
        bg = background_of(w, h, rows)
        far = max(((x + 0.5 - w / 2.0) ** 2 + (y + 0.5 - h / 2.0) ** 2 for y in range(h) for x in range(w)
                   if off_background(rows[y][x], bg) >= 60), default=0) ** 0.5
        limit = float(argv[2]) / 2
        print("icon_tool: circle %s %s: the figure reaches %.1f px from the centre, the mask's radius is %.1f" %
              ("OK" if far <= limit else "FAIL", argv[1], far, limit))
        return 0 if far <= limit else 1
    if cmd == "jpeg-strip" and len(argv) == 3:
        n, dropped = jpeg_strip(argv[1], argv[2])
        print("icon_tool: wrote %s (%d bytes; %d bytes of APPn/COM metadata dropped)" % (argv[2], n, dropped))
        return 0
    if cmd == "jpeg-check" and len(argv) == 4:
        try:
            ok, why = jpeg_check(argv[1], int(argv[2]), int(argv[3]))
        except (ValueError, struct.error) as e:
            ok, why = False, str(e)
        print("icon_tool: jpeg %s (%s)" % ("OK" if ok else "FAIL", why))
        return 0 if ok else 1
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
