#!/usr/bin/env python3
"""Which sprites a GS dump draws in a screen area, and how its tiled rows are spaced.

    python tools/prims_at.py build/ref/gscorpus/ws_town_13.gs 0,380,640,448
    python tools/prims_at.py dump.gs 0,380,640,448 --all-types --tex 3200

Runs gsreplay (GS_DEBUG=2, no pictures) on the dump and lists every sprite that
overlaps the area (x0,y0,x1,y1 in screen pixels; GS coordinates with the
window offset removed): its exact corners, size, texture (tbp/tbw/psm, the CLUT
base), the texel rectangle it reads, and how big it is drawn relative to that
(1:1 is the usual case for 2D art). Identical sprites drawn again in a later frame
of the dump are listed once ("x2").

Stacks: sprites in the same column (a rope, a scroll bar, a window side), top to bottom,
with the gap or overlap at each join: a 1 px gap shows the backdrop as a dark line
(the Uzaporium's cursor rope).

Rows: sprites of the same texture rectangle and the same y range, side by side, are
grouped as one tiled row, with each step between neighbours and the overlap
(drawn width - step). A row whose steps are not its tiles' width shows joins:
overlap > 0 draws the next tile over the last columns of the previous one, < 0
leaves a gap. tools/tile_seam.py looks at the tile's columns to pick the step
that joins cleanly.

The parser (read_prims) is shared with tools/tile_seam.py. Game-neutral.
"""
import argparse
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GSREPLAY = os.path.join(ROOT, 'build', 'Release', 'gsreplay.exe')

VERT_RE = re.compile(r'^\s+v\d xy (-?[\d.]+) (-?[\d.]+) z \S+ stq (\S+) (\S+) (\S+) uv (-?[\d.]+) (-?[\d.]+) '
                     r'rgba (\d+) (\d+) (\d+) (\d+)')


def run_debug(dump, gsreplay=GSREPLAY, out_prefix=None):
    """The GS_DEBUG=2 listing of a dump (text)."""
    env = dict(os.environ, GS_DEBUG='2', GS_NO_PNG='1')
    env.pop('GS_GPU', None)
    prefix = out_prefix or os.path.join(ROOT, 'build', 'prims_at_tmp')
    r = subprocess.run([gsreplay, dump, prefix], env=env, capture_output=True, text=True, errors='replace')
    return r.stdout + r.stderr


def read_prims(text):
    """Primitives from a GS_DEBUG=2 listing: dicts with type, tex fields, vertices."""
    prims, cur = [], None
    for line in text.split('\n'):
        if line.startswith('prim '):
            m = re.match(r'prim \d+ \(#(\d+)\) type (\d) ctx (\d) ', line)
            if not m:
                cur = None
                continue
            f = {k: v for k, v in re.findall(r'(\w+) ([0-9a-fx]+)', line)}
            tm = re.search(r'tbw (\d+) (\d+)x(\d+)', line)
            pm = re.search(r'tex psm ([0-9a-f]+)', line)
            # n: the dump-wide number (the #N), what GS_PRIM_LIMIT counts
            cur = {'n': int(m.group(1)), 'type': int(m.group(2)), 'tme': int(f.get('tme', '0')),
                   'fst': int(f.get('fst', '0')), 'psm': int(pm.group(1), 16) if pm else 0,
                   'tbp': int(f.get('tbp', '0'), 16), 'tbw': int(tm.group(1)) if tm else 0,
                   'tw': int(tm.group(2)) if tm else 0, 'th': int(tm.group(3)) if tm else 0,
                   'csa': int(f.get('csa', '0')), 'cbp': None, 'csm': 0, 'v': [], 'line': line}
            cm = re.search(r'alpha (\w+)', line)
            cur['alpha'] = cm.group(1) if cm else ''
            prims.append(cur)
        elif cur is not None and line.startswith('    cbp '):
            m = re.match(r'\s+cbp ([0-9a-f]+)', line)
            if m:
                cur['cbp'] = int(m.group(1), 16)
        elif cur is not None and line.startswith('    v'):
            m = VERT_RE.match(line)
            if m:
                x, y, s, t, q, u, v = (float(m.group(i)) for i in range(1, 8))
                cur['v'].append({'x': x, 'y': y, 's': s, 't': t, 'q': q, 'u': u, 'vv': v,
                                 'rgba': tuple(int(m.group(i)) for i in range(8, 12))})
    return prims


def sprite_rect(p):
    """(x0, y0, x1, y1, u0, v0, u1, v1) for a 2-vertex sprite; texels in pixels."""
    a, b = p['v'][0], p['v'][1]
    if p['fst']:
        ua, va, ub, vb = a['u'], a['vv'], b['u'], b['vv']
    else:
        ua, va = a['s'] / (a['q'] or 1) * p['tw'], a['t'] / (a['q'] or 1) * p['th']
        ub, vb = b['s'] / (b['q'] or 1) * p['tw'], b['t'] / (b['q'] or 1) * p['th']
    return a['x'], a['y'], b['x'], b['y'], ua, va, ub, vb


def sprites_in(prims, area, all_types=False, tex=None):
    x0, y0, x1, y1 = area
    out, seen = [], {}
    for p in prims:
        if p['type'] != 6 or len(p['v']) < 2:
            continue
        r = sprite_rect(p)
        lx, rx = min(r[0], r[2]), max(r[0], r[2])
        ty, by = min(r[1], r[3]), max(r[1], r[3])
        if rx <= x0 or lx >= x1 or by <= y0 or ty >= y1:
            continue
        if not p['tme'] and not all_types:
            continue
        if tex is not None and p['tbp'] != tex:
            continue
        key = (r, p['tbp'], p['psm'], p['cbp'])
        if key in seen:
            seen[key]['count'] += 1
            continue
        e = {'p': p, 'r': r, 'count': 1}
        seen[key] = e
        out.append(e)
    return out


def rows(sprites):
    """Groups of sprites with the same texel rectangle and y range, ordered by x."""
    groups = {}
    for e in sprites:
        x0, y0, x1, y1, u0, v0, u1, v1 = e['r']
        key = (round(y0, 2), round(y1, 2), round(u0, 2), round(v0, 2), round(u1, 2), round(v1, 2),
               e['p']['tbp'], round(abs(x1 - x0), 2))
        groups.setdefault(key, []).append(e)
    out = []
    for key, g in groups.items():
        if len(g) < 2:
            continue
        g.sort(key=lambda e: min(e['r'][0], e['r'][2]))
        w = abs(g[0]['r'][2] - g[0]['r'][0])
        xs = [min(e['r'][0], e['r'][2]) for e in g]
        if any(xs[i + 1] - xs[i] > 1.25 * w for i in range(len(xs) - 1)):
            continue        # not touching: the same glyph or icon used twice, not a tiled row
        out.append(g)
    out.sort(key=lambda g: (g[0]['r'][1], g[0]['r'][0]))
    return out


def stacks(sprites, tol=2.0, min_w=20.0):
    """Sprites one above another in the same column (one's x range inside the other's,
    within tol, and at least half as wide), ordered by top edge, with the gap (> 0) or overlap (< 0) between neighbours."""
    cols = []
    for e in sprites:
        x0, y0, x1, y1 = e['r'][:4]
        lx, rx = min(x0, x1), max(x0, x1)
        if rx - lx < min_w:
            continue                     # glyphs and small icons: lines of text are not stacks
        for c in cols:
            if c['tbp'] != e['p']['tbp']:
                continue                 # a stack's pieces come from one texture sheet
            inside = (lx >= c['lx'] - tol and rx <= c['rx'] + tol) or (c['lx'] >= lx - tol and c['rx'] <= rx + tol)
            if inside and min(rx - lx, c['rx'] - c['lx']) >= 0.5 * max(rx - lx, c['rx'] - c['lx']):
                c['items'].append(e)     # same column, or a wider piece on it (a knot, a gem)
                break
        else:
            cols.append({'lx': lx, 'rx': rx, 'tbp': e['p']['tbp'], 'items': [e]})
    out = []
    for c in cols:
        it = sorted(c['items'], key=lambda e: min(e['r'][1], e['r'][3]))
        if len(it) < 2:
            continue
        joins = []
        for a_, b_ in zip(it, it[1:]):
            a_bot = max(a_['r'][1], a_['r'][3])
            b_top = min(b_['r'][1], b_['r'][3])
            joins.append((a_, b_, b_top - a_bot))
        if all(abs(g) > 3 for _, _, g in joins):
            continue                 # not touching anywhere: separate items in a list
        out.append((c, it, joins))
    return out


def fmt(v):
    return ('%d' % v) if abs(v - round(v)) < 1e-3 else ('%.2f' % v)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dump')
    ap.add_argument('area', help='x0,y0,x1,y1 (screen pixels)')
    ap.add_argument('--all-types', action='store_true', help='also untextured sprites')
    ap.add_argument('--tex', help='only this texture base (tbp, hex)')
    ap.add_argument('--stack-min-w', type=float, default=20, help='narrowest sprite counted in a stack')
    ap.add_argument('--gsreplay', default=GSREPLAY)
    a = ap.parse_args(argv)
    area = tuple(float(v) for v in a.area.split(','))
    prims = read_prims(run_debug(a.dump, a.gsreplay))
    sp = sprites_in(prims, area, a.all_types, int(a.tex, 16) if a.tex else None)
    print('%d sprites in %s (%d primitives in the dump)' % (len(sp), a.area, len(prims)))
    print('  prim   x0     y0     x1     y1      w    h  | tbp  tbw psm  cbp  | texels u0,v0-u1,v1   scale')
    for e in sp:
        p = e['p']
        x0, y0, x1, y1, u0, v0, u1, v1 = e['r']
        w, h = x1 - x0, y1 - y0
        tw, th = u1 - u0, v1 - v0
        scale = '%sx%s' % (fmt(w / tw) if tw else '-', fmt(h / th) if th else '-')
        print('  %5d %6s %6s %6s %6s %5s %4s | %04x %3d %02x %5s | %s,%s-%s,%s %s%s' % (
            p['n'], fmt(x0), fmt(y0), fmt(x1), fmt(y1), fmt(w), fmt(h), p['tbp'], p['tbw'], p['psm'],
            ('%04x' % p['cbp']) if p['cbp'] is not None else '-', fmt(u0), fmt(v0), fmt(u1), fmt(v1),
            scale, ('  x%d' % e['count']) if e['count'] > 1 else ''))
    rs = rows(sp)
    if rs:
        print('\nTiled rows (same texels, same y, side by side):')
    for g in rs:
        x0, y0, x1, y1, u0, v0, u1, v1 = g[0]['r']
        w = abs(x1 - x0)
        xs = [min(e['r'][0], e['r'][2]) for e in g]
        steps = [xs[i + 1] - xs[i] for i in range(len(xs) - 1)]
        st = sorted(set(round(s, 2) for s in steps))
        print('  %d tiles, %s px wide, y %s-%s, texels %s,%s-%s,%s (tbp %04x, first prim %d)' % (
            len(g), fmt(w), fmt(y0), fmt(y1), fmt(u0), fmt(v0), fmt(u1), fmt(v1), g[0]['p']['tbp'], g[0]['p']['n']))
        print('    x: %s' % ' '.join(fmt(x) for x in xs))
        print('    step %s, overlap %s px%s' % ('/'.join(fmt(s) for s in st), '/'.join(fmt(w - s) for s in st),
              '' if all(abs(w - s) < 1e-3 for s in st) else '  <- joins are not edge to edge'))
    st = stacks(sp, min_w=a.stack_min_w)
    if st:
        print('\nStacks (same column, one above another; gap > 0 shows what is behind):')
    for c, it, joins in st:
        print('  x %s-%s: %s' % (fmt(c['lx']), fmt(c['rx']), ' '.join('%d' % e['p']['n'] for e in it)))
        for a_, b_, g in joins:
            if abs(g) > 3:
                continue
            tag = '' if abs(g) < 1e-3 else ('  <- %s px gap' % fmt(g) if g > 0 else '  (%s px overlap)' % fmt(-g))
            print('    %d (y %s-%s) -> %d (y %s-%s): %s%s' % (
                a_['p']['n'], fmt(min(a_['r'][1], a_['r'][3])), fmt(max(a_['r'][1], a_['r'][3])),
                b_['p']['n'], fmt(min(b_['r'][1], b_['r'][3])), fmt(max(b_['r'][1], b_['r'][3])),
                'touching' if abs(g) < 1e-3 else '', tag))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
