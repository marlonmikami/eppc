#!/usr/bin/env python3
"""Small PNG helpers for comparing GS output with reference screenshots.

  python tools/pngtool.py crop in.png out.png x y w h [scale]
  python tools/pngtool.py diff a.png b.png [out.png]      (a and b same size)
  python tools/pngtool.py sheet out.png [--cols N] [--height H] img[=label] ...
      contact sheet: each image scaled to height H (default 240, aspect kept,
      so 4:3 and 16:9 shots sit side by side at their own widths), N per row
      (default 4), labelled (the label, else the file name); needs Pillow

Only 8-bit RGB/RGBA, non-interlaced PNGs (what PCSX2 and gsreplay write).
"""
import struct
import sys
import zlib


def read_png(path):
    d = open(path, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n", path
    p, idat, w = 8, b"", 0
    while p < len(d):
        n, t = struct.unpack(">I4s", d[p:p + 8])
        body = d[p + 8:p + 8 + n]
        if t == b"IHDR":
            w, h, depth, ctype = struct.unpack(">IIBB", body[:10])
            assert depth == 8 and ctype in (2, 6), "only 8-bit RGB/RGBA"
            bpp = 3 if ctype == 2 else 4
        elif t == b"IDAT":
            idat += body
        p += 12 + n
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev, o = [], bytearray(stride), 0
    for _ in range(h):
        f = raw[o]
        line = bytearray(raw[o + 1:o + 1 + stride])
        o += 1 + stride
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if pa <= pb and pa <= pc else b if pb <= pc else c
                line[i] = (line[i] + pr) & 255
        rows.append([tuple(line[x * bpp:x * bpp + 3]) for x in range(w)])
        prev = line
    return w, h, rows


def write_png(path, w, h, rows):
    raw = b"".join(b"\0" + bytes(c for px in r for c in px) for r in rows)

    def chunk(t, b):
        return struct.pack(">I", len(b)) + t + b + struct.pack(">I", zlib.crc32(t + b) & 0xFFFFFFFF)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                           + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def sheet(a):
    from PIL import Image, ImageDraw
    out, cols, height, items = a[0], 4, 240, []
    i = 1
    while i < len(a):
        if a[i] == "--cols": cols = int(a[i + 1]); i += 2; continue
        if a[i] == "--height": height = int(a[i + 1]); i += 2; continue
        path, _, label = a[i].partition("=")
        items.append((path, label or path.replace("\\", "/").split("/")[-1]))
        i += 1
    tiles = []
    for path, label in items:
        im = Image.open(path).convert("RGB")
        im = im.resize((max(1, round(im.width * height / im.height)), height), Image.LANCZOS)
        tiles.append((im, label))
    rows = [tiles[k:k + cols] for k in range(0, len(tiles), cols)]
    pad, text_h = 6, 16
    w = max(sum(t.width for t, _ in r) + pad * (len(r) + 1) for r in rows)
    h = len(rows) * (height + text_h + pad) + pad
    s = Image.new("RGB", (w, h), (40, 40, 40))
    d = ImageDraw.Draw(s)
    y = pad
    for r in rows:
        x = pad
        for t, label in r:
            d.text((x, y), label, fill=(255, 255, 255))
            s.paste(t, (x, y + text_h))
            x += t.width + pad
        y += height + text_h + pad
    s.save(out)
    print(f"{out}: {len(tiles)} images, {w}x{h}")


def main(a):
    if a[1] == "sheet":
        sheet(a[2:])
    elif a[1] == "crop":
        w, h, rows = read_png(a[2])
        x, y, cw, ch = map(int, a[4:8])
        s = int(a[8]) if len(a) > 8 else 1
        out = []
        for yy in range(y, y + ch):
            line = [rows[yy][xx] for xx in range(x, x + cw) for _ in range(s)]
            out += [line] * s
        write_png(a[3], cw * s, ch * s, out)
    elif a[1] == "diff":
        w, h, r1 = read_png(a[2])
        w2, h2, r2 = read_png(a[3])
        assert (w, h) == (w2, h2)
        tot = 0
        out = []
        for y in range(h):
            line = []
            for x in range(w):
                d = sum(abs(p - q) for p, q in zip(r1[y][x], r2[y][x]))
                tot += d
                line.append((min(255, d), min(255, d), min(255, d)))
            out.append(line)
        print(f"mean abs difference per pixel: {tot / (w * h):.2f}")
        if len(a) > 4:
            write_png(a[4], w, h, out)


if __name__ == "__main__":
    main(sys.argv)
