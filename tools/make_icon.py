#!/usr/bin/env python3
"""Draw the program icon: "EP" in the style of the game's logo (dark letters,
a light outline, a pink-to-purple glow) on a transparent background.

    python tools/make_icon.py [assets/ep_icon.ico]

Our own artwork, made from the font Pirata One (assets/fonts, SIL Open Font
License 1.1: assets/fonts/PirataOne-OFL.txt), so it is in the repository and
the player package. Each size is drawn on its own (the small ones keep a
thicker outline and glow, relative to their size) and stored as PNG in the
.ico (16-256 px). Needs Pillow. Also writes <name>_256.png beside it.
"""
import io
import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = os.path.join(REPO, "assets", "fonts", "PirataOne-Regular.ttf")
SIZES = (16, 24, 32, 48, 64, 128, 256)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(len(a)))


def solid(S, col, mask):
    im = Image.new("RGBA", (S, S), col)
    im.putalpha(mask)
    return im


def dilate(m, r):
    r = int(r)
    while r > 0:
        step = min(r, 12)
        m = m.filter(ImageFilter.MaxFilter(2 * step + 1))
        r -= step
    return m


def icon(size, text="EP"):
    S = 1024                                   # drawn large, scaled down
    small = size <= 32
    margin = 0.07 if small else 0.13           # room for the glow
    f = ImageFont.truetype(FONT, 800)
    probe = ImageDraw.Draw(Image.new("L", (1, 1)))
    l, t, r, b = probe.textbbox((0, 0), text, font=f)
    k = min(S * (1 - 2 * margin) / (r - l), S * (1 - 2 * margin) / (b - t))
    f = ImageFont.truetype(FONT, int(800 * k))
    l, t, r, b = probe.textbbox((0, 0), text, font=f)
    letters = Image.new("L", (S, S), 0)
    ImageDraw.Draw(letters).text(((S - (r - l)) / 2 - l, (S - (b - t)) / 2 - t), text, font=f, fill=255)
    top, bot = (S - (b - t)) / 2, (S + (b - t)) / 2

    px = S / size                              # one pixel of the final size
    stroke = max(S * 0.018, px * (1.0 if small else 0.8))
    glow = max(S * 0.05, px * (2.0 if small else 1.5))
    outline = dilate(letters, stroke)
    out = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    wide = dilate(outline, glow * 0.4).filter(ImageFilter.GaussianBlur(glow * 0.8))
    out = Image.alpha_composite(out, solid(S, (120, 30, 190, 255), wide.point(lambda v: int(v * 0.85))))
    near = dilate(outline, glow * 0.15).filter(ImageFilter.GaussianBlur(glow * 0.35))
    out = Image.alpha_composite(out, solid(S, (235, 80, 205, 255), near))
    out = Image.alpha_composite(out, solid(S, (250, 232, 248, 255), outline))
    fill = Image.new("RGBA", (S, S))
    fp = fill.load()
    for y in range(S):
        col = lerp((62, 50, 72, 255), (8, 6, 10, 255), min(1, max(0, (y - top) / max(1, bot - top))) ** 0.7)
        for x in range(S):
            fp[x, y] = col
    fill.putalpha(letters)
    out = Image.alpha_composite(out, fill)
    return out.resize((size, size), Image.LANCZOS)


def write_ico(path, images):
    """an .ico with one PNG-compressed image per size (Windows Vista and later)"""
    blobs = []
    for im in images:
        b = io.BytesIO()
        im.save(b, "PNG")
        blobs.append(b.getvalue())
    head = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries = b""
    for im, data in zip(images, blobs):
        w = im.width if im.width < 256 else 0
        entries += struct.pack("<BBBBHHII", w, w, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    with open(path, "wb") as f:
        f.write(head + entries + b"".join(blobs))


def main(argv):
    out = argv[1] if len(argv) > 1 else os.path.join(REPO, "assets", "ep_icon.ico")
    images = [icon(s) for s in SIZES]
    write_ico(out, images)
    images[-1].save(os.path.splitext(out)[0] + "_256.png")
    print(f"{out}: {', '.join(str(s) for s in SIZES)} px")


if __name__ == "__main__":
    main(sys.argv)
