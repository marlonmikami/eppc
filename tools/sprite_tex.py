#!/usr/bin/env python3
"""A sprite's texels as the draw saw them: picture, alpha, and what is semi-transparent.

    python tools/sprite_tex.py build/ref/gscorpus/ws_town_13.gs --prim 1980 1981 1977
    python tools/sprite_tex.py dump.gs --prim 1980 --zoom 6 --out build/sprite_tex/rope.png

For each --prim (numbers from tools/prims_at.py), the texel rectangle it reads, with the
texture and palette as they were at that draw (GS_PRIM_LIMIT; tools/tile_seam.py's
reader: 8/4-bit indexed with a 32-bit palette, 32/24-bit). Writes one sheet per run
(default build/sprite_tex/<dump>.png; game pixels: never commit it), per sprite side by
side, zoomed: the texels over a checkerboard, over black, over white, and the alpha
alone (white = opaque). A drop shadow or a dark halo baked into a texture shows as dark,
partly transparent texels: dark on the checkerboard, invisible over black.

Printed per sprite: the alpha levels used (GS alpha, 0x80 = opaque) with pixel counts,
and how many texels are "shadow-like" (dark: r+g+b < --dark, and partly transparent),
with the palette indices they use (indexed textures): a shadow is usually a few palette
entries (black at several alphas), which a palette or texture patch can clear.
Game-neutral.
"""
import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import prims_at   # noqa: E402
import tile_seam  # noqa: E402

ROOT = prims_at.ROOT


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dump')
    ap.add_argument('--prim', type=int, nargs='+', required=True)
    ap.add_argument('--zoom', type=int, default=4)
    ap.add_argument('--dark', type=int, default=60, help='r+g+b below this counts as dark')
    ap.add_argument('--out')
    ap.add_argument('--gsreplay', default=prims_at.GSREPLAY)
    a = ap.parse_args(argv)
    from PIL import Image

    prims = {p['n']: p for p in prims_at.read_prims(prims_at.run_debug(a.dump, a.gsreplay))}
    os.makedirs(os.path.join(ROOT, 'build', 'sprite_tex'), exist_ok=True)
    prefix = os.path.join(ROOT, 'build', 'sprite_tex', 'tmp_%d' % os.getpid())
    panels = []
    for n in a.prim:
        p = prims.get(n)
        if not p or p['type'] != 6 or len(p['v']) < 2:
            print('prim %d: not a sprite in this dump' % n)
            continue
        rect = prims_at.sprite_rect(p)
        pix, (u0, v0, u1, v1), idx = tile_seam.read_tile(a.dump, p, rect, prefix, a.gsreplay, with_index=True)
        H, W = len(pix), len(pix[0])
        levels, shadow, shadow_idx = {}, 0, {}
        for y in range(H):
            for x in range(W):
                r, g, b, al = pix[y][x]
                lv = int(round(al * 128))
                levels[lv] = levels.get(lv, 0) + 1
                if 0 < lv < 128 and r + g + b < a.dark:
                    shadow += 1
                    if idx is not None:
                        i = idx[y][x]
                        shadow_idx[i] = shadow_idx.get(i, 0) + 1
        print('prim %d: texels %d,%d-%d,%d (tbp %04x psm %02x%s), drawn at %s,%s' % (
            n, u0, v0, u1, v1, p['tbp'], p['psm'], (' cbp %04x' % p['cbp']) if p['cbp'] is not None else '',
            prims_at.fmt(min(rect[0], rect[2])), prims_at.fmt(min(rect[1], rect[3]))))
        lv = sorted(levels.items())
        print('  alpha levels (0x80 = opaque): ' + ', '.join('%02x:%d' % (k, c) for k, c in lv[:12]) +
              (' ... %d levels' % len(lv) if len(lv) > 12 else ''))
        print('  shadow-like texels (dark, partly transparent): %d of %d' % (shadow, W * H))
        if shadow_idx:
            top = sorted(shadow_idx.items(), key=lambda t: -t[1])[:12]
            print('  their palette indices: ' + ', '.join('%d (x%d)' % t for t in top))

        def layer(bg):
            im = Image.new('RGB', (W, H))
            out = []
            for y in range(H):
                for x in range(W):
                    r, g, b, al = pix[y][x]
                    c = bg(x, y)
                    out.append((int(c[0] + (r - c[0]) * al), int(c[1] + (g - c[1]) * al), int(c[2] + (b - c[2]) * al)))
            im.putdata(out)
            return im
        checker = layer(lambda x, y: (150, 150, 150) if (x // 4 + y // 4) % 2 else (100, 100, 100))
        black = layer(lambda x, y: (0, 0, 0))
        white = layer(lambda x, y: (255, 255, 255))
        alpha = Image.new('RGB', (W, H))
        alpha.putdata([(int(pix[y][x][3] * 255),) * 3 for y in range(H) for x in range(W)])
        panels.append([im.resize((W * a.zoom, H * a.zoom), Image.NEAREST) for im in (checker, black, white, alpha)])
    if not panels:
        return 1
    gap = 6
    Wt = sum(sum(im.width for im in pp) + gap * 4 for pp in panels)
    Ht = max(im.height for pp in panels for im in pp)
    sheet = Image.new('RGB', (Wt, Ht), (255, 0, 255))
    x = 0
    for pp in panels:
        for im in pp:
            sheet.paste(im, (x, 0))
            x += im.width + gap
        x += gap * 2
    out = a.out or os.path.join(ROOT, 'build', 'sprite_tex', os.path.splitext(os.path.basename(a.dump))[0] + '.png')
    sheet.save(out)
    print('sheet (per sprite: checkerboard, black, white, alpha): %s' % out)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
