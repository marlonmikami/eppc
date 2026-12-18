#!/usr/bin/env python3
"""Convert the game's TIM2 textures (.tm2) to PNG, and make contact sheets.

    python tools/tim2png.py <file.tm2 | folder> [--out DIR] [--sheet sheet.png]

TIM2 (Sony's PS2 texture format): "TIM2" header, then per picture a 48-byte
header (sizes, image type, width, height, GS registers), the pixels, the
palette (CLUT). Image types: 1 16-bit, 2 24-bit, 3 32-bit, 4 4-bit indexed,
5 8-bit indexed. Alpha is PS2 style (0x80 = opaque), shown as 0-255, unless the
palette (or 32-bit picture) has values above 0x80: then it is already 0-255 and kept
(e.g. /dmap/title/tit_tx01.tm2, the title menu's ribbons). 256-colour
palettes stored in the GS's CSM1 order are put back in linear order.

Game data: write the output under logs/ (never committed). Needs Pillow.
"""
import argparse
import os
import struct
import sys

from PIL import Image, ImageDraw


def full_alpha(raw: bytes, kind: int) -> bool:
    """a 32-bit array whose alpha goes above 0x80 is stored 0-255, not PS2 style"""
    return kind == 3 and max(raw[3::4], default=0) > 0x80


def color(raw: bytes, k: int, kind: int, full: bool = False):
    """palette / pixel entry k of a 16/24/32-bit array -> (r, g, b, a)"""
    if kind == 1:                       # 16-bit: A1 B5 G5 R5
        v = struct.unpack_from("<H", raw, k * 2)[0]
        return ((v & 31) << 3, ((v >> 5) & 31) << 3, ((v >> 10) & 31) << 3, 255 if v & 0x8000 else 0)
    if kind == 2:
        r, g, b = raw[k * 3:k * 3 + 3]
        return (r, g, b, 255)
    r, g, b, a = raw[k * 4:k * 4 + 4]
    return (r, g, b, a if full else min(255, a * 2))


def decode(data: bytes):
    """-> list of PIL images (one per picture)"""
    if data[:4] != b"TIM2":
        raise ValueError("not TIM2")
    aligned = data[5] == 1
    count = struct.unpack_from("<H", data, 6)[0]
    pos = 128 if aligned else 16
    out = []
    for _ in range(count):
        total, clut_size, img_size, hdr_size, clut_colors, pfmt, mips, clut_type, img_type, w, h = \
            struct.unpack_from("<IIIHHBBBBHH", data, pos)
        pix = data[pos + hdr_size:pos + hdr_size + img_size]
        clut = data[pos + hdr_size + img_size:pos + hdr_size + img_size + clut_size]
        im = Image.new("RGBA", (w, h))
        px = im.load()
        if img_type in (4, 5):
            ck = clut_type & 0x3F
            full = full_alpha(clut[:clut_colors * 4], ck)
            pal = [color(clut, k, ck, full) for k in range(clut_colors)]
            if img_type == 5 and not (clut_type & 0x80) and clut_colors >= 256:
                # CSM1: within each 32 entries, entries 8-15 and 16-23 are swapped
                pal = [pal[(k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1)] for k in range(clut_colors)]
            for y in range(h):
                for x in range(w):
                    i = y * w + x
                    idx = (pix[i >> 1] >> (4 * (i & 1))) & 15 if img_type == 4 else pix[i]
                    px[x, y] = pal[idx] if idx < len(pal) else (255, 0, 255, 255)
        else:
            full = full_alpha(pix, img_type)
            for y in range(h):
                for x in range(w):
                    px[x, y] = color(pix, y * w + x, img_type, full)
        out.append(im)
        pos += total
    return out


def sheet(items, path, cell=256):
    """contact sheet: each image scaled to fit a cell, on a checkerboard, with its name"""
    cols = 6
    rows = (len(items) + cols - 1) // cols
    S = Image.new("RGB", (cols * cell, rows * (cell + 16)), (40, 40, 40))
    d = ImageDraw.Draw(S)
    for n, (name, im) in enumerate(items):
        x0, y0 = (n % cols) * cell, (n // cols) * (cell + 16)
        bg = Image.new("RGB", (cell, cell), (90, 90, 90))
        bd = ImageDraw.Draw(bg)
        for yy in range(0, cell, 16):
            for xx in range(0, cell, 16):
                if (xx // 16 + yy // 16) & 1:
                    bd.rectangle([xx, yy, xx + 15, yy + 15], fill=(120, 120, 120))
        t = im.copy()
        t.thumbnail((cell, cell), Image.NEAREST)
        bg.paste(t, ((cell - t.width) // 2, (cell - t.height) // 2), t)
        S.paste(bg, (x0, y0))
        d.text((x0 + 4, y0 + cell + 2), f"{name} {im.width}x{im.height}", fill=(255, 255, 0))
    S.save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src")
    ap.add_argument("--out", default="")
    ap.add_argument("--sheet", default="")
    a = ap.parse_args()
    files = [a.src] if os.path.isfile(a.src) else sorted(
        os.path.join(a.src, f) for f in os.listdir(a.src) if f.lower().endswith(".tm2"))
    items = []
    for f in files:
        try:
            pics = decode(open(f, "rb").read())
        except Exception as e:
            print(f"{f}: {e}")
            continue
        base = os.path.splitext(os.path.basename(f))[0]
        for k, im in enumerate(pics):
            name = base if len(pics) == 1 else f"{base}_{k}"
            if a.out:
                os.makedirs(a.out, exist_ok=True)
                im.save(os.path.join(a.out, name + ".png"))
            items.append((name, im))
    if a.sheet:
        sheet(items, a.sheet)
    print(f"{len(items)} pictures from {len(files)} files")


if __name__ == "__main__":
    sys.exit(main())
