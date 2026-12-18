#!/usr/bin/env python3
"""Turn an edited PNG back into the game's texture format (TIM2), using the
original texture as the template (size, pixel format, header).

    python tools/png2tim2.py <edited.png> <original.tm2> <out.tm2> [--bg R,G,B]

- The PNG may be the original size or a whole multiple of it (an edit of an
  enlarged copy, e.g. tools/tim2png.py output enlarged 4x). Blocks left as they
  were are recognised and taken from the original exactly, transparency
  included; edited blocks are averaged down to one pixel.
- --bg R,G,B: the flat background the enlarged copy was shown on (it has no
  transparency): in edited blocks that colour becomes transparent again.
- 8-bit (256-colour palette) and 4-bit textures: unedited pixels keep their
  palette entries; entries only the edits used take the new colours. When the
  palette is full (big pictures use all 256), the closest pairs of existing
  colours are merged until up to 1/8 of the entries are free for the edits;
  the tool reports how much the unedited pixels moved (a few levels, at most
  ~14 on Eternal Poison's full-screen pictures: invisible).
- Alpha is written PS2 style (0x80 = opaque), or 0-255 when the original's palette
  already is (values above 0x80, e.g. the title menu's ribbons); 256-colour palettes in the GS's
  CSM1 order like the original.

Game data: the input and output derive from the game; keep them out of git
(logs/ or a replacement folder next to the program). Needs Pillow.
"""
import argparse
import struct
import sys

from PIL import Image

sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
from tim2png import decode  # noqa: E402


def csm1(k: int) -> int:
    """linear palette index <-> CSM1 position (the swap is its own inverse)"""
    return (k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("png")
    ap.add_argument("orig")
    ap.add_argument("out")
    ap.add_argument("--bg", default="")
    a = ap.parse_args()
    data = bytearray(open(a.orig, "rb").read())
    orig = decode(bytes(data))[0]                      # RGBA, linear palette applied
    pos = 128 if data[5] == 1 else 16
    total, clut_size, img_size, hdr_size, clut_colors, pfmt, mips, clut_type, img_type, w, h = \
        struct.unpack_from("<IIIHHBBBBHH", data, pos)
    if img_type not in (4, 5) or (clut_type & 0x3F) != 3:
        sys.exit("only 4/8-bit textures with a 32-bit palette are supported")
    ed = Image.open(a.png).convert("RGBA")
    if ed.width % w or ed.height % h or ed.width // w != ed.height // h:
        sys.exit(f"{a.png}: {ed.width}x{ed.height} is not a whole multiple of the original {w}x{h}")
    k = ed.width // w
    bg = tuple(int(x) for x in a.bg.split(",")) if a.bg else None
    op, ep = orig.load(), ed.load()
    # background (--bg): the bg-coloured area connected to the image border; a
    # colour test alone fails when an icon's fill is close to the background
    # (a dark button face on a dark grey), enclosed areas stay opaque
    reach = None
    if bg:
        W, H = ed.width, ed.height
        reach = bytearray(W * H)
        near = lambda q: max(abs(q[c] - bg[c]) for c in range(3)) <= 6
        stack = [(x, y) for x in range(W) for y in (0, H - 1)] + [(x, y) for y in range(H) for x in (0, W - 1)]
        while stack:
            x, y = stack.pop()
            if x < 0 or y < 0 or x >= W or y >= H or reach[y * W + x] or not near(ep[x, y]):
                continue
            reach[y * W + x] = 1
            stack += [(x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)]
    out = Image.new("RGBA", (w, h))
    px = out.load()
    edited = 0
    for y in range(h):
        for x in range(w):
            o = op[x, y]
            shown = o
            if bg:                                     # the original as the enlarged copy showed it
                al = o[3] / 255.0
                shown = tuple(int(round(o[c] * al + bg[c] * (1 - al))) for c in range(3)) + (255,)
            block = [ep[x * k + i, y * k + j] for j in range(k) for i in range(k)]
            if all(max(abs(b[c] - shown[c]) for c in range(4)) <= 2 for b in block):
                px[x, y] = o                           # untouched: the original, transparency included
                continue
            edited += 1
            if bg:
                opaque = [ep[x * k + i, y * k + j] for j in range(k) for i in range(k)
                          if not reach[(y * k + j) * ed.width + x * k + i]]
                if not opaque:
                    px[x, y] = (0, 0, 0, 0)
                    continue
                cover = len(opaque) / len(block)       # edge pixels: partly covered
                avg = [sum(b[c] for b in opaque) // len(opaque) for c in range(3)]
                px[x, y] = (avg[0], avg[1], avg[2], int(round(255 * cover)))
            else:
                px[x, y] = tuple(sum(b[c] for b in block) // len(block) for c in range(4))
    colours = 256 if img_type == 5 else 16
    # Palette: unedited pixels keep their original entries (no change at all
    # outside the edits); entries only edited pixels used are free for the new
    # colours, which are quantised into them; edited pixels then take the
    # nearest entry overall.
    start = pos + hdr_size
    opix = data[start:start + img_size]
    oclut = data[start + img_size:start + img_size + clut_size]
    swz = img_type == 5 and not (clut_type & 0x80) and colours == 256

    def orig_index(x, y):
        i = y * w + x
        return opix[i] if img_type == 5 else (opix[i >> 1] >> (4 * (i & 1))) & 15

    full = max(oclut[3::4], default=0) > 0x80      # the original stores alpha 0-255, not PS2 style
    opal = []
    for n in range(colours):                       # the original palette, linear order, RGBA 0-255
        s = csm1(n) if swz else n
        r, g, b, al = oclut[s * 4:s * 4 + 4]
        opal.append((r, g, b, al if full else min(255, al * 2)))
    edited_at = [[px[x, y] != op[x, y] or not all(
        max(abs(ep[x * k + i, y * k + j][c] - (op[x, y][c] if not bg else
            int(round(op[x, y][c] * op[x, y][3] / 255.0 + bg[c] * (1 - op[x, y][3] / 255.0))) if c < 3 else
            (op[x, y][3] if not bg else 255))) for c in range(4)) <= 2
        for j in range(k) for i in range(k)) for x in range(w)] for y in range(h)]
    keep = {orig_index(x, y) for y in range(h) for x in range(w) if not edited_at[y][x]}
    new = [px[x, y] for y in range(h) for x in range(w) if edited_at[y][x]]
    # Full palettes (big pictures use all 256 entries): the edits would only get
    # the nearest existing colours (an Xbox A turned grey, B orange: owner,
    # 2026-12-07). Make room: merge the two closest kept colours (the less used
    # into the more used) until enough entries are free for the new colours.
    remap = {}
    need = min(colours // 8, len(set(new)))
    if len(set(range(colours)) - keep) < need:
        use = {}
        for y in range(h):
            for x in range(w):
                if not edited_at[y][x]:
                    n = orig_index(x, y)
                    use[n] = use.get(n, 0) + 1
        live = sorted(keep)
        dist = lambda p, q: sum((opal[p][t] - opal[q][t]) ** 2 for t in range(4))
        while len(set(range(colours)) - keep) < need and len(live) > 1:
            _, i, j = min((dist(p, q), p, q) for a_, p in enumerate(live) for q in live[a_ + 1:])
            if use.get(i, 0) < use.get(j, 0):
                i, j = j, i
            remap[j] = i                           # j's pixels take i's colour
            use[i] = use.get(i, 0) + use.pop(j, 0)
            live.remove(j)
            keep.discard(j)
        for j in list(remap):                      # follow chains (j -> i -> k)
            while remap[j] in remap:
                remap[j] = remap[remap[j]]
        print(f"palette full: merged {len(remap)} near-identical colours to free entries for the edits")
    free = [n for n in range(colours) if n not in keep]
    pal = [opal[n] for n in range(colours)]
    if new and free:
        strip = Image.new("RGBA", (len(new), 1))
        strip.putdata(new)
        q = strip.quantize(colors=min(len(free), 256), method=Image.Quantize.FASTOCTREE)
        qp = q.getpalette("RGBA")
        for n, slot in enumerate(free):
            if n * 4 + 4 <= len(qp) and n < len(qp) // 4:
                pal[slot] = tuple(qp[n * 4:n * 4 + 4])

    def nearest(c):
        return min(range(colours), key=lambda n: sum((pal[n][t] - c[t]) ** 2 for t in range(4)))

    cache = {}
    index = [[0] * w for _ in range(h)]
    for y in range(h):
        for x in range(w):
            if not edited_at[y][x]:
                n = orig_index(x, y)
                index[y][x] = remap.get(n, n)
            else:
                c = px[x, y]
                if c not in cache:
                    cache[c] = nearest(c)
                index[y][x] = cache[c]
    pal = [v for c in pal for v in c]

    class _Idx:                                    # idx[x, y] as used below
        def __getitem__(self, xy):
            return index[xy[1]][xy[0]]
    idx = _Idx()
    print(f"palette: {len(keep)} entries kept for unedited pixels, {len(free)} free for the edits")
    # how far the unedited pixels moved
    worst = 0
    for y in range(h):
        for x in range(w):
            if edited_at[y][x]:
                continue
            o = op[x, y]
            p = pal[idx[x, y] * 4:idx[x, y] * 4 + 4]
            if o[3] == 0 and p[3] == 0:
                continue
            worst = max(worst, max(abs(o[c] - p[c]) for c in range(4)))
    # pixels
    pix = bytearray(img_size)
    for y in range(h):
        for x in range(w):
            i = y * w + x
            v = idx[x, y]
            if img_type == 5:
                pix[i] = v
            else:
                pix[i >> 1] |= (v & 15) << (4 * (i & 1))
    # palette: PS2 alpha (or 0-255, as the original), CSM1 order for 256 colours
    clut = bytearray(clut_size)
    for n in range(colours):
        r, g, b, al = pal[n * 4:n * 4 + 4]
        slot = csm1(n) if (img_type == 5 and not (clut_type & 0x80) and colours == 256) else n
        clut[slot * 4:slot * 4 + 4] = bytes((r, g, b, al if full else (al + 1) // 2))
    start = pos + hdr_size
    data[start:start + img_size] = pix
    data[start + img_size:start + img_size + clut_size] = clut
    open(a.out, "wb").write(bytes(data))
    print(f"{a.out}: {w}x{h}, {edited} edited pixels (scale {k}), unedited pixels moved by at most {worst} levels")


if __name__ == "__main__":
    sys.exit(main())
