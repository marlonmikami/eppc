#!/usr/bin/env python3
"""Why a tiled row of sprites shows its joins, and which step and start texel fix it.

    python tools/tile_seam.py build/ref/gscorpus/ws_town_13.gs --prim 1994
    python tools/tile_seam.py dump.gs --prim 1843 --out build/seam.png

--prim is any sprite of the row (the numbers tools/prims_at.py prints). The tool:
  1. finds the row the sprite belongs to (same texels, same y, side by side) and its
     current step;
  2. reads the tile's texels and palette as that draw saw them (gsreplay with
     GS_PRIM_LIMIT=prim, GS_TEX + GS_TEX_RAW), for 8-bit and 4-bit indexed textures
     with a 32-bit palette, and 32-bit textures;
  3. per column: blank padding at either end (transparent, or black), and edge columns
     whose colour differs from their neighbour much more than columns inside the tile
     do (a tinted edge shows as a line at every join);
  4. scores every join "last visible column R of one tile, then first visible column L
     of the next" by how much those two columns differ, relative to two neighbouring
     columns inside the tile (1.0 = as smooth as the inside), and lists the best;
     step = R - L + 1. L > 0 means the sprite must start further into the texture (a
     change to its texture coordinates, not just its position);
  5. the pattern's repeat inside the tile (informational) and, for the best join, the
     row's new span, how far to move it to stay centred where it was, and (for a row
     that spans the screen, --screen 640) how far it can move without uncovering an edge;
  6. writes a picture: three tiles at the current step above three at the best one,
     each zoomed 4x, over grey (--out, default build/tile_seam/<dump>_<prim>.png;
     game pixels: never commit it).

Game-neutral. Needs build/Release/gsreplay.exe and Pillow.
"""
import argparse
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import prims_at  # noqa: E402

ROOT = prims_at.ROOT


def gs_tex(dump, prim, spec, prefix, gsreplay):
    """Raw uint32 texels of GS_TEX=spec with memory as primitive `prim` saw it."""
    env = dict(os.environ, GS_NO_PNG='1', GS_PRIM_LIMIT=str(prim), GS_TEX=spec, GS_TEX_RAW='1')
    env.pop('GS_GPU', None)
    env.pop('GS_DEBUG', None)
    subprocess.run([gsreplay, dump, prefix], env=env, capture_output=True)
    with open(prefix + '_tex.bin', 'rb') as f:
        data = f.read()
    for ext in ('_tex.bin', '_tex.png'):
        try:
            os.remove(prefix + ext)
        except OSError:
            pass
    return struct.unpack('<%dI' % (len(data) // 4), data)


def rgba32(v):
    a = (v >> 24) & 0xff
    return (v & 0xff, (v >> 8) & 0xff, (v >> 16) & 0xff, min(a, 128) / 128.0)


def read_tile(dump, p, rect, prefix, gsreplay, with_index=False):
    """Rows of (r, g, b, a 0..1) for the sprite's texel rectangle (with_index: also
    the palette index rows, None for direct colour)."""
    tw, th = p['tw'], p['th']
    u0, v0, u1, v1 = (int(round(min(rect[4], rect[6]))), int(round(min(rect[5], rect[7]))),
                      int(round(max(rect[4], rect[6]))), int(round(max(rect[5], rect[7]))))
    u1, v1 = min(u1, tw), min(v1, th)
    texels = gs_tex(dump, p['n'], '%x,%d,%x,%d,%d' % (p['tbp'], p['tbw'], p['psm'], tw, th), prefix, gsreplay)
    if p['psm'] in (0x13, 0x14):
        if p['cbp'] is None:
            sys.exit('prim %d: indexed texture without a CLUT line in the listing' % p['n'])
        if p['psm'] == 0x13:
            clut = gs_tex(dump, p['n'], '%x,1,0,16,16' % p['cbp'], prefix, gsreplay)
            def col(i):      # CSM1: entries 8-15 and 16-23 of each 32 are swapped
                j = (i & 0xE7) | ((i & 8) << 1) | ((i & 16) >> 1)
                return rgba32(clut[j])
        else:
            clut = gs_tex(dump, p['n'], '%x,1,0,8,2' % p['cbp'], prefix, gsreplay)
            if p['csa']:
                print('note: CSA %d not modelled; palette may be off' % p['csa'])
            def col(i):
                return rgba32(clut[i & 15])
        pal = [col(i) for i in range(256 if p['psm'] == 0x13 else 16)]
        pix = [[pal[texels[y * tw + x]] for x in range(u0, u1)] for y in range(v0, v1)]
        idx = [[texels[y * tw + x] for x in range(u0, u1)] for y in range(v0, v1)]
    elif p['psm'] in (0x00, 0x01):
        pix = [[rgba32(texels[y * tw + x] | (0x80000000 if p['psm'] == 1 else 0)) for x in range(u0, u1)]
               for y in range(v0, v1)]
        idx = None
    else:
        sys.exit('texture format %02x not handled (8-bit, 4-bit indexed, 32/24-bit only)' % p['psm'])
    if with_index:
        return pix, (u0, v0, u1, v1), idx
    return pix, (u0, v0, u1, v1)


def over(c, bg=(64, 64, 64)):
    r, g, b, a = c
    return (r * a + bg[0] * (1 - a), g * a + bg[1] * (1 - a), b * a + bg[2] * (1 - a))


def coldiff(pix, a, b):
    """Mean per-pixel colour difference between columns a and b (over grey)."""
    t = 0.0
    for row in pix:
        p, q = over(row[a]), over(row[b])
        t += abs(p[0] - q[0]) + abs(p[1] - q[1]) + abs(p[2] - q[2])
    return t / len(pix)


def colmean(pix, c):
    n = len(pix)
    return tuple(sum(row[c][k] for row in pix) / n for k in range(4))


def compose(pix, xs, width, bg=(64, 64, 64)):
    """The tiles drawn left to right at xs (later ones over earlier), as RGB rows."""
    W = int(max(xs) + width + 1)
    H = len(pix)
    out = [[bg] * W for _ in range(H)]
    for x0 in xs:
        for y in range(H):
            for c in range(width):
                X = int(x0) + c
                if 0 <= X < W:
                    r, g, b, a = pix[y][c]
                    d = out[y][X]
                    out[y][X] = (d[0] + (r - d[0]) * a, d[1] + (g - d[1]) * a, d[2] + (b - d[2]) * a)
    return out


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dump')
    ap.add_argument('--prim', type=int, required=True, help='a sprite of the row (dump-wide number)')
    ap.add_argument('--out', help='picture (default build/tile_seam/<dump>_<prim>.png)')
    ap.add_argument('--screen', type=int, default=640, help='screen width for the coverage check')
    ap.add_argument('--gsreplay', default=prims_at.GSREPLAY)
    a = ap.parse_args(argv)

    prims = prims_at.read_prims(prims_at.run_debug(a.dump, a.gsreplay))
    p = next((q for q in prims if q['n'] == a.prim), None)
    if not p or p['type'] != 6 or len(p['v']) < 2:
        sys.exit('prim %d is not a sprite in this dump' % a.prim)
    rect = prims_at.sprite_rect(p)
    sp = prims_at.sprites_in(prims, (-4096, -4096, 4096, 4096), tex=p['tbp'])
    row = next((g for g in prims_at.rows(sp) if any(e['r'] == rect for e in g)), None)
    width = int(round(abs(rect[2] - rect[0])))
    if row:
        xs = [min(e['r'][0], e['r'][2]) for e in row]
        steps = sorted(set(round(xs[i + 1] - xs[i], 2) for i in range(len(xs) - 1)))
        step = steps[0]
        print('row: %d tiles, %d px wide, x %s, step %s' % (len(xs), width, ' '.join(prims_at.fmt(x) for x in xs),
                                                          '/'.join(prims_at.fmt(s) for s in steps)))
    else:
        xs, step = [rect[0]], width
        print('prim %d is not part of a tiled row; looking at the tile alone' % a.prim)

    os.makedirs(os.path.join(ROOT, 'build', 'tile_seam'), exist_ok=True)
    prefix = os.path.join(ROOT, 'build', 'tile_seam', 'tmp_%d' % os.getpid())
    pix, (u0, v0, u1, v1) = read_tile(a.dump, p, rect, prefix, a.gsreplay)
    W = len(pix[0])
    if W != width:
        print('note: drawn %d px from %d texels (not 1:1); columns below are texels' % (width, W))
    print('tile: texels %d,%d-%d,%d (tbp %04x psm %02x%s)' % (u0, v0, u1, v1, p['tbp'], p['psm'],
          (' cbp %04x' % p['cbp']) if p['cbp'] is not None else ''))

    means = [colmean(pix, c) for c in range(W)]
    def blank(c):
        r, g, b, al = means[c]
        return al < 0.03 or (r + g + b) * al < 6
    padL = 0
    while padL < W // 4 and blank(padL):
        padL += 1
    padR = 0
    while padR < W // 4 and blank(W - 1 - padR):
        padR += 1
    inner = [coldiff(pix, c, c + 1) for c in range(padL + 2, W - padR - 3)]
    typ = sorted(inner)[len(inner) // 2] if inner else 1.0
    typ = max(typ, 1e-6)
    print('columns: %d of pattern%s%s; neighbouring columns differ by %.1f (median)' % (
        W - padL - padR, (', %d blank on the left' % padL) if padL else '',
        (', %d blank on the right' % padR) if padR else '', typ))

    def show(c):
        r, g, b, al = means[c]
        return 'col %d: rgb %d,%d,%d alpha %.2f' % (c, r, g, b, al)
    def cast(c, side):
        # the column's average colour against the average of the 4 columns next to it
        # (a hue or brightness shift that per-pixel differences hide)
        ref = [means[c + side * k] for k in range(1, 5)]
        m = means[c]
        return sum(abs(m[k] * m[3] - sum(r[k] * r[3] for r in ref) / 4) for k in range(3))
    casts = sorted(cast(c, 1) for c in range(padL + 1, W - padR - 6))
    cast_typ = max(casts[len(casts) // 2] if casts else 1.0, 0.5)
    tinted = []
    for c, side in ((padL, 1), (W - 1 - padR, -1)):
        d = coldiff(pix, c, c + side)
        t = cast(c, side)
        flag = d > 2.5 * typ or t > 3 * cast_typ
        print('  edge %s; differs from its neighbour by %.1f (%.1fx), average colour off by %.1f (%.1fx)%s' % (
            show(c), d, d / typ, t, t / cast_typ, '  <- tinted / odd edge column' if flag else ''))
        if flag:
            tinted.append(c)

    # the repeat inside the tile (informational)
    best_p, best_d = None, None
    lo, hi = padL, W - padR
    for P in range(max(4, (hi - lo) // 4), hi - lo - 4):
        n = 0
        t = 0.0
        for c in range(lo, hi - P, max(1, (hi - lo - P) // 24)):
            t += coldiff(pix, c, c + P)
            n += 1
        d = t / n
        if best_d is None or d < best_d:
            best_p, best_d = P, d
    if best_p:
        print('pattern repeat inside the tile: about %d px (columns %d apart differ by %.1f)' % (best_p, best_p, best_d))

    # joins: last visible column R, then the next tile's first visible column L
    cands = []
    for L in range(padL, padL + 4):
        for R in range(W - padR - 4, W - padR):
            if R <= L:
                continue
            cost = coldiff(pix, R, L) / typ
            if L in tinted or R in tinted:
                cost += 10
            cands.append((cost, L, R))
    cands.sort()
    cur_R = int(round(step)) - 1
    cur_cost = coldiff(pix, min(cur_R, W - 1), 0) / typ if 0 <= cur_R else None
    print('\ncurrent join: column %d then column 0 (step %s): %.1fx%s' % (
        cur_R, prims_at.fmt(step), cur_cost, '' if cur_R < W - padR else '  <- shows blank column(s)'))
    print('best joins (1.0x = as smooth as inside the tile):')
    for cost, L, R in cands[:5]:
        print('  step %3d: texels %d..%d visible (%s): %.1fx%s' % (
            R - L + 1, L, R, 'start texel +%d: texture coordinates change' % L if L else 'position only',
            cost, '  (uses a tinted column)' if cost >= 10 else ''))
    cost, L, R = cands[0]
    new_step = R - L + 1
    if row and len(xs) > 1:
        n = len(xs)
        old_l, old_r = xs[0], xs[-1] + width
        new_r = xs[0] + (n - 1) * new_step + (width - L)
        shift = ((old_l + old_r) - (xs[0] + new_r)) / 2
        print('with step %d: the row spans %s..%s (was %s..%s); to stay centred, move it %+.1f px' % (
            new_step, prims_at.fmt(xs[0]), prims_at.fmt(new_r), prims_at.fmt(old_l), prims_at.fmt(old_r), shift))
        if old_l <= 0 and old_r >= a.screen:      # the row covers the screen's width: keep it so
            lo_s, hi_s = a.screen - new_r + 0.0, -xs[0] + 0.0
            if lo_s > hi_s:
                print('  it no longer covers the screen (0..%d) at any shift: needs another tile' % a.screen)
            else:
                best = min(max(shift, lo_s), hi_s)
                print('  moves that keep the screen (0..%d) covered: %+g..%+g px; nearest to centred: %+g' % (
                    a.screen, lo_s, hi_s, round(best)))

    try:
        from PIL import Image
    except ImportError:
        return 0
    k = 3
    cur = compose(pix, [i * step for i in range(k)], W)
    new = compose([row_[L:] for row_ in pix], [i * new_step for i in range(k)], W - L)
    Z = 4
    Wd = max(len(cur[0]), len(new[0]))
    H = len(pix)
    img = Image.new('RGB', (Wd * Z, (2 * H + 4) * Z), (255, 255, 255))
    for oy, rows_ in ((0, cur), (H + 4, new)):
        small = Image.new('RGB', (len(rows_[0]), H))
        small.putdata([tuple(int(v) for v in px) for r_ in rows_ for px in r_])
        img.paste(small.resize((small.width * Z, H * Z), Image.NEAREST), (0, oy * Z))
    out = a.out or os.path.join(ROOT, 'build', 'tile_seam', '%s_%d.png' % (
        os.path.splitext(os.path.basename(a.dump))[0], a.prim))
    img.save(out)
    print('picture (current above, step %d from texel %d below): %s' % (new_step, L, out))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
