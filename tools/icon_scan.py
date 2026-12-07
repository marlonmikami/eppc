#!/usr/bin/env python3
"""Find button icons inside every texture of the game's archives.

    python tools/icon_scan.py <repo> <out dir> [threshold]        scan all archives
    python tools/icon_scan.py <repo> --test <file.tm2> [threshold]  one texture, every score

Templates: the icons of the game's own icon sheet (logs/prompts/sysicn.png, the
decoded /status/sysicn.tm2; cells in CELLS) at scales 0.75, 1, 1.5 and 2.
Every TIM2 picture found in DATA/*.DAT (any file, nested ones included; MOVIE
and SOUND skipped) is matched with a masked sum of squared differences (FFT),
scored relative to the icon's own contrast (100 = as far off as the icon's
spread); the best template per spot is kept. Eternal Poison: real icons score
<= 57, the first false ones ~61, so the default threshold is 58 (2026-12-07).
Output: one line per picture with hits (archive, record, name, size, icon at
x,y (score)) and the picture as PNG in <out dir> (game data: keep in logs/).
The hits feed config/prompt_layout.json for tools/prompt_paste.py. Uses all
cores. Needs numpy and Pillow.
"""
import sys, os, struct, concurrent.futures as cf
import numpy as np
from PIL import Image
REPO = sys.argv[1]
sys.path.insert(0, os.path.join(REPO, 'tools'))
import tim2png, dat_extract

CELLS = {'circle': (0, 0, 24, 24), 'cross': (24, 0, 48, 24), 'triangle': (48, 0, 72, 24), 'square': (72, 0, 96, 24),
         'L': (96, 0, 128, 24), 'L1': (0, 26, 24, 50), 'R1': (24, 26, 48, 50), 'L2': (48, 26, 72, 50),
         'R2': (72, 26, 96, 50), 'R': (96, 26, 128, 50), 'dpad': (0, 48, 24, 72), 'START': (26, 58, 70, 72),
         'SELECT': (72, 58, 120, 72)}
SCALES = (0.75, 1, 1.5, 2)
PAD = 100


def templates():
    im = Image.open(os.path.join(REPO, 'logs', 'prompts', 'sysicn.png')).convert('RGBA')
    out = []
    for name, box in CELLS.items():
        c = im.crop(box); bb = c.getchannel('A').point(lambda v: 255 if v > 128 else 0).getbbox()
        c = c.crop(bb)
        for s in SCALES:
            t = c.resize((round(c.width * s), round(c.height * s)), Image.LANCZOS if s != int(s) else Image.NEAREST)
            a = np.asarray(t, dtype=np.float64)
            m = (a[..., 3] > 128).astype(np.float64)
            out.append((name, s, a[..., :3] * m[..., None], m))
    return out


def decode(d):
    """fast path for 4/8-bit palette pictures, else tim2png"""
    try:
        aligned = d[5] == 1; count = struct.unpack_from('<H', d, 6)[0]; pos = 128 if aligned else 16
        out = []
        for _ in range(count):
            total, clut_size, img_size, hdr_size, cc, pfmt, mips, ct, it, w, h = struct.unpack_from('<IIIHHBBBBHH', d, pos)
            if it not in (4, 5) or w * h == 0 or w > 2048 or h > 2048: return tim2png.decode(d)
            pix = np.frombuffer(d, np.uint8, img_size, pos + hdr_size)
            clut = d[pos + hdr_size + img_size:pos + hdr_size + img_size + clut_size]
            pal = [tim2png.color(clut, k, ct & 0x3F) for k in range(cc)]
            if it == 5 and not (ct & 0x80) and cc >= 256:
                pal = [pal[(k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1)] for k in range(cc)]
            pal = np.array(pal + [(255, 0, 255, 255)] * (256 - len(pal)), np.uint8)
            if it == 4: idx = np.stack([pix & 15, pix >> 4], 1).reshape(-1)[:w * h]
            else: idx = pix[:w * h]
            out.append(Image.fromarray(pal[idx].reshape(h, w, 4), 'RGBA'))
            pos += total
        return out
    except Exception:
        return []


_tc = {}
def tfft(shape, tpls):
    if shape not in _tc:
        _tc.clear()
        _tc[shape] = [(n, s, np.fft.rfft2(M[::-1, ::-1], shape), [np.fft.rfft2(T[::-1, ::-1, c], shape) for c in range(3)],
                       (T ** 2).sum(), M.sum() * 3, M.shape, T[M > 0].std()) for n, s, T, M in tpls]
    return _tc[shape]


def match(im, tpls, thr):
    a = np.asarray(im, dtype=np.float64)
    I = a[..., :3] * (a[..., 3:4] / 255.0)
    H, W = I.shape[:2]
    shape = (H + PAD, W + PAD)
    FI = [np.fft.rfft2(I[..., c], shape) for c in range(3)]
    FI2 = sum(np.fft.rfft2(I[..., c] ** 2, shape) for c in range(3))
    hits = []
    for name, s, FM, FT, t2, n, (h, w), sd in tfft(shape, tpls):
        if h > H or w > W: continue
        v = np.fft.irfft2(FI2 * FM - 2 * sum(FI[c] * FT[c] for c in range(3)), shape)[h - 1:H, w - 1:W] + t2
        rms = np.sqrt(np.maximum(v, 0) / n) / sd * 100     # relative to the icon's own contrast
        # every separate place under the threshold (non-maximum suppression)
        for _ in range(12):
            y, x = np.unravel_index(np.argmin(rms), rms.shape)
            if rms[y, x] >= thr: break
            hits.append((name, s, int(x), int(y), w, h, float(rms[y, x])))
            rms[max(0, y - h // 2):y + h // 2 + 1, max(0, x - w // 2):x + w // 2 + 1] = 1e9
    return hits


def scan(job):
    arc, dat, k, name, off, size = job
    with open(dat, 'rb') as f:
        f.seek(off); d = f.read(size)
    res = []
    p = d.find(b'TIM2')
    while p >= 0:
        for j, im in enumerate(decode(d[p:])):
            if im.width < 12 or im.height < 12: continue
            h = match(im, scan.tpls, scan.thr)
            best = []
            for t in sorted(h, key=lambda t: t[-1]):   # best template per spot
                if all(abs(t[2] + t[4] / 2 - u[2] - u[4] / 2) > 8 or abs(t[3] + t[5] / 2 - u[3] - u[5] / 2) > 8 for u in best):
                    best.append(t)
            h = best
            if h:
                fn = os.path.join(scan.out, '%s_%05d_%s_%x_%d.png' % (arc, k, name, p, j))
                im.save(fn)
                res.append((arc, k, name, p, j, im.size, h))
        p = d.find(b'TIM2', p + 4)
    return res


def init(out, thr):
    scan.tpls = templates(); scan.out = out; scan.thr = thr


def main():
    if sys.argv[2] == '--test':
        tp = templates()
        for im in decode(open(sys.argv[3], 'rb').read()):
            for h in sorted(match(im, tp, float(sys.argv[4]) if len(sys.argv) > 4 else 60), key=lambda t: t[-1]):
                print('%-8s x%-4s at %d,%d %dx%d rms %.0f' % h)
        return
    out = sys.argv[2]; thr = float(sys.argv[3]) if len(sys.argv) > 3 else 30
    data = os.path.join(REPO, 'dist', 'data', 'DATA')
    jobs = []
    for fn in sorted(os.listdir(data)):
        if not fn.upper().endswith('.HED'): continue
        arc = fn[:-4].upper(); dat = os.path.join(data, fn[:-4] + '.DAT')
        if not os.path.exists(dat) or arc in ('MOVIE', 'SOUND'): continue
        for k, name, off, size, h in dat_extract.read_index(open(os.path.join(data, fn), 'rb').read()):
            if name.lower().endswith(('.tm2', '.dat', '.upl', '.pak', '.bin')) or '.' not in name:
                jobs.append((arc, dat, k, name, off, size))
    os.makedirs(out, exist_ok=True)
    print(len(jobs), 'files', flush=True)
    with cf.ProcessPoolExecutor(initializer=init, initargs=(out, thr)) as ex:
        for r in ex.map(scan, jobs, chunksize=4):
            for arc, k, name, p, j, sz, h in r:
                print('%s %5d %-24s +%x #%d %dx%d: %s' % (arc, k, name, p, j, sz[0], sz[1],
                      ', '.join('%s x%s at %d,%d (%.0f)' % (t[0], t[1], t[2], t[3], t[6]) for t in h)), flush=True)


if __name__ == '__main__':
    main()
