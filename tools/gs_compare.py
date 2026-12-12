#!/usr/bin/env python3
"""Compare two GS renderers on GS dumps: a difference table, and the first differing draw.

    python tools/gs_compare.py [dumps or folders ...] [--a 0] [--b 1] [--out DIR] [--keep]
    python tools/gs_compare.py --bisect dump.gs [--a 0] [--b 1] [--tol 4] [--upto N]
    python tools/gs_compare.py --scale 6 [dumps or folders ...] [--jobs 4]

Long dumps (gs_corpus.py --frames 300, kept apart from the regression set) also get a
drift figure: pixels > 2 per frame in the first and the last quarter, "GROWS" when the
difference builds up from frame to frame (feedback effects carry it).

Renderers are gsreplay's GS_GPU values: 0 software (the reference; run on one thread,
EP_GS_THREADS=0, unless --sw-threads; the threaded drawing had a race until 2026-12-11 and
now gives the same memory, docs/STATUS.md), 1 the exact GPU
renderer; 3 the hardware renderer (docs/HARDWARE_RENDERER.md). Default dumps: the
regression set build/ref/gscorpus (tools/gs_corpus.py) and build/ref/gsdumps.

Table mode: every dump through both renderers (two gsreplay processes at once, PNG per
displayed frame), then per frame: pixels whose largest channel difference is > 2 and
> 16, the largest difference, and whether the differences are scattered (edges, rounding)
or form an area. An area of > 16 means a real bug; scattered small ones are expected
between the exact and the hardware renderer. Frames with any difference > 16 get a
difference image in <out> (default build/gscompare): grey = the A picture darkened, red =
where they differ, brighter = larger. Everything else is deleted unless --keep.
A summary line per dump and a total; the table is also written to <out>/summary.txt.

Bisect mode: finds the first primitive after which GS memory differs between the two
renderers (gsreplay GS_PRIM_LIMIT=N, GS_VRAM_OUT): bytes of the 4 MB differing by more
than --tol (default 4) count, more than --min-bytes (default 0) mean "differs". Then it
prints that primitive's state (gsreplay GS_DEBUG=2) and where in GS memory the
difference is (block addresses, as fbp/tbp values: 2048-word pages are 0x20 apart).
A difference can be drawn over later, so this finds a point where memory starts to
differ, not necessarily the only one.

Scale mode (docs/HIGH_RESOLUTION.md section 5, checks 1 and 2): every dump through the
hardware renderer at native and at GS_SCALE=S. GS memory at the end must be byte-identical
("mem": bytes that differ), and the scaled picture taken at sample (0, 0) of each pixel must
be the native picture ("px": pixels that differ, over all frames). "native" counts the
renderer's "native-resolution read of a drawn surface" lines (a surface read that the direct
reads do not cover). Any non-zero figure is a bug. Default dumps as in table mode.
"""
import argparse
import concurrent.futures as cf
import glob
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image

TOOLS = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(TOOLS)
GSREPLAY = os.path.join(REPO, "build", "Release", "gsreplay.exe")
SW_THREADS = False


def replay(dump, backend, prefix, extra=None):
    env = dict(os.environ)
    env.pop("GS_GPU", None)
    if backend:
        env["GS_GPU"] = str(backend)
    if not backend and not SW_THREADS:
        env["EP_GS_THREADS"] = "0"      # the threaded software GS is not deterministic (2026-12-10)
    env.update(extra or {})
    r = subprocess.run([GSREPLAY, dump, prefix], env=env, capture_output=True, text=True)
    if r.returncode:
        raise RuntimeError(f"gsreplay {dump} (GS_GPU={backend}) failed: {r.stdout[-500:]} {r.stderr[-500:]}")
    return r


def frame_stats(pa, pb):
    a = np.asarray(Image.open(pa).convert("RGB"), dtype=np.int16)
    b = np.asarray(Image.open(pb).convert("RGB"), dtype=np.int16)
    if a.shape != b.shape:
        return None, a, b
    d = np.abs(a - b).max(axis=2)
    big = d > 16
    st = {"px": d.size, "gt2": int((d > 2).sum()), "gt16": int(big.sum()), "max": int(d.max())}
    # an area: some 8x8 block with more than half of its pixels off by > 16
    h, w = d.shape
    blk = big[: h // 8 * 8, : w // 8 * 8].reshape(h // 8, 8, w // 8, 8).sum(axis=(1, 3))
    st["area"] = bool((blk > 32).any())
    return st, a, d


def diff_image(a, d, path):
    grey = (a.mean(axis=2) * 0.4).astype(np.uint8)
    img = np.stack([grey, grey, grey], axis=2)
    m = d > 2
    img[m] = np.stack([np.clip(128 + d[m] * 2, 0, 255), np.zeros(m.sum()), np.zeros(m.sum())], axis=1).astype(np.uint8)
    Image.fromarray(img).save(path)


def table(a_args):
    dumps = []
    for x in a_args.dumps or [os.path.join(REPO, "build", "ref", "gscorpus"), os.path.join(REPO, "build", "ref", "gsdumps")]:
        dumps += sorted(glob.glob(os.path.join(x, "*.gs"))) if os.path.isdir(x) else [x]
    if not dumps:
        sys.exit("no dumps (tools/gs_corpus.py makes the regression set)")
    out = os.path.abspath(a_args.out)
    work = os.path.join(out, "work")
    os.makedirs(work, exist_ok=True)
    lines = [f"renderers A = GS_GPU {a_args.a}, B = GS_GPU {a_args.b}; per frame: pixels > 2 / > 16 levels, max, area",
             f"{'dump':40} {'frames':>6} {'>2':>8} {'>16':>8} {'max':>4}  verdict"]
    print("\n".join(lines), flush=True)
    bad = 0
    tot = {"frames": 0, "gt2": 0, "gt16": 0}
    for dump in dumps:
        name = os.path.splitext(os.path.basename(dump))[0]
        pa, pb = os.path.join(work, name + "_A"), os.path.join(work, name + "_B")
        with cf.ThreadPoolExecutor(2) as ex:
            fa = ex.submit(replay, dump, a_args.a, pa)
            fb = ex.submit(replay, dump, a_args.b, pb)
            try:
                fa.result(); fb.result()
            except RuntimeError as e:
                lines.append(f"{name:40} ERROR {e}")
                print(lines[-1], flush=True)
                bad += 1
                continue
        frames = sorted(glob.glob(pa + "_*.png"))
        n = gt2 = gt16 = mx = 0
        area = False
        per = []                         # > 2 per frame: drift in long dumps
        for fa_png in frames:
            fb_png = pb + fa_png[len(pa):]
            if not os.path.exists(fb_png):
                continue
            st, img, d = frame_stats(fa_png, fb_png)
            n += 1
            if st is None:
                area = True
                continue
            gt2 += st["gt2"]; gt16 += st["gt16"]; mx = max(mx, st["max"]); area |= st["area"]
            per.append(st["gt2"])
            if st["gt16"]:
                diff_image(img, d, os.path.join(out, f"{name}{fa_png[len(pa):-4]}_diff.png"))
        verdict = "AREA" if area else ("scattered" if gt16 else ("small" if gt2 else "same"))
        if area:
            bad += 1
        tot["frames"] += n; tot["gt2"] += gt2; tot["gt16"] += gt16
        drift = ""
        if len(per) >= 8:
            # a long dump (gs_corpus.py --frames): each renderer carries its own state from
            # frame to frame, so differences that feed back (afterimages, read-backs) grow
            q = len(per) // 4
            first, last = sum(per[:q]) / q, sum(per[-q:]) / q
            drift = f"  drift {first:.0f} -> {last:.0f} per frame" + (" GROWS" if last > 2 * first + 20 else "")
        lines.append(f"{name:40} {n:6} {gt2:8} {gt16:8} {mx:4}  {verdict}{drift}")
        print(lines[-1], flush=True)
        if not a_args.keep:
            for f in glob.glob(pa + "_*.png") + glob.glob(pb + "_*.png"):
                os.remove(f)
    lines.append(f"{len(dumps)} dumps, {tot['frames']} frames: {tot['gt2']} pixels > 2, {tot['gt16']} > 16; "
                 f"{bad} with an area or an error")
    print(lines[-1])
    if not a_args.keep:
        shutil.rmtree(work, ignore_errors=True)
    with open(os.path.join(out, "summary.txt"), "w") as f:
        f.write("\n".join(lines) + "\n")
    return 1 if bad else 0


def scale_one(dump, s, work):
    name = os.path.splitext(os.path.basename(dump))[0]
    p1, ps = os.path.join(work, name + "_1"), os.path.join(work, name + "_s")
    replay(dump, 3, p1, {"GS_VRAM_OUT": p1 + ".bin"})
    rs = replay(dump, 3, ps, {"GS_VRAM_OUT": ps + ".bin", "GS_SCALE": str(s)})
    a, b = np.fromfile(p1 + ".bin", dtype=np.uint8), np.fromfile(ps + ".bin", dtype=np.uint8)
    mem = int((a != b).sum()) if a.shape == b.shape else -1
    px = frames = 0
    for f1 in sorted(glob.glob(p1 + "_[0-9][0-9].png")):
        fs = ps + f1[len(p1):-4] + f"_x{s}.png"
        if not os.path.exists(fs):
            continue
        n = np.asarray(Image.open(f1).convert("RGB"))
        x = np.asarray(Image.open(fs).convert("RGB"))[::s, ::s]
        frames += 1
        px += int((n != x).any(axis=2).sum()) if n.shape == x.shape else n.shape[0] * n.shape[1]
    log = (rs.stdout + rs.stderr).splitlines()
    native = sum("native-resolution read" in l for l in log)
    for f in glob.glob(os.path.join(work, name + "_*")):
        os.remove(f)
    return name, frames, mem, px, native


def scale(a_args):
    dumps = []
    for x in a_args.dumps or [os.path.join(REPO, "build", "ref", "gscorpus"), os.path.join(REPO, "build", "ref", "gsdumps")]:
        dumps += sorted(glob.glob(os.path.join(x, "*.gs"))) if os.path.isdir(x) else [x]
    if not dumps:
        sys.exit("no dumps (tools/gs_corpus.py makes the regression set)")
    work = os.path.join(os.path.abspath(a_args.out), "scale")
    os.makedirs(work, exist_ok=True)
    s = a_args.scale
    print(f"hardware renderer, native against GS_SCALE={s}", flush=True)
    print(f"{'dump':40} {'frames':>6} {'mem':>8} {'px':>8} {'native':>6}", flush=True)
    bad = 0
    with cf.ThreadPoolExecutor(a_args.jobs) as ex:
        for name, frames, mem, px, native in ex.map(lambda d: scale_one(d, s, work), dumps):
            flag = mem or px or native
            bad += bool(flag)
            print(f"{name:40} {frames:6} {mem:8} {px:8} {native:6}" + ("  <--" if flag else ""), flush=True)
    print(f"{len(dumps)} dumps at {s}x: {bad} with a difference")
    shutil.rmtree(work, ignore_errors=True)
    return 1 if bad else 0


def vram(dump, backend, limit, path):
    replay(dump, backend, path, {"GS_PRIM_LIMIT": str(limit), "GS_VRAM_OUT": path, "GS_NO_PNG": "1"})
    return np.fromfile(path, dtype=np.uint8)


def bisect(a_args):
    dump = os.path.abspath(a_args.bisect)
    work = os.path.join(os.path.abspath(a_args.out), "bisect")
    os.makedirs(work, exist_ok=True)
    r = replay(dump, a_args.a, os.path.join(work, "x"), {"GS_NO_PNG": "1"})
    total = int(r.stdout.strip().splitlines()[-1].split()[-1])
    if a_args.upto:              # a difference that is drawn over again later (long dumps)
        total = min(total, a_args.upto)

    def differs(n):
        with cf.ThreadPoolExecutor(2) as ex:
            va = ex.submit(vram, dump, a_args.a, n, os.path.join(work, "a.bin"))
            vb = ex.submit(vram, dump, a_args.b, n, os.path.join(work, "b.bin"))
            x, y = va.result(), vb.result()
        dd = np.abs(x.astype(np.int16) - y.astype(np.int16)) > a_args.tol
        return int(dd.sum()) > a_args.min_bytes, dd

    print(f"{os.path.basename(dump)}: {total} primitives; A = GS_GPU {a_args.a}, B = GS_GPU {a_args.b}, "
          f"tolerance {a_args.tol}", flush=True)
    end, dd = differs(total)
    if not end:
        print("GS memory the same at the end (within the tolerance)")
        shutil.rmtree(work, ignore_errors=True)
        return 0
    lo, hi = 0, total            # lo: same, hi: differs
    while hi - lo > 1:
        mid = (lo + hi) // 2
        d, _ = differs(mid)
        print(f"  first {mid}: {'differs' if d else 'same'}", flush=True)
        if d:
            hi = mid
        else:
            lo = mid
    _, dd = differs(hi)
    words = np.nonzero(dd)[0] // 4
    blocks = np.unique(words // 64)
    print(f"first differing primitive: #{hi} ({int(dd.sum())} bytes differ by > {a_args.tol})")
    print("where (block addresses): " + ", ".join(f"{b:05x}" for b in blocks[:12]) +
          (f" ... ({len(blocks)} blocks)" if len(blocks) > 12 else ""))
    r = replay(dump, a_args.a, os.path.join(work, "x"), {"GS_PRIM_LIMIT": str(hi), "GS_DEBUG": "2", "GS_NO_PNG": "1"})
    err = r.stderr.splitlines()
    last = max((i for i, l in enumerate(err) if l.startswith("prim ")), default=None)
    if last is not None:
        print("\n".join(err[last:last + 6]))
    shutil.rmtree(work, ignore_errors=True)
    return 1


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dumps", nargs="*")
    ap.add_argument("--a", type=int, default=0)
    ap.add_argument("--b", type=int, default=1)
    ap.add_argument("--out", default=os.path.join(REPO, "build", "gscompare"))
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--bisect")
    ap.add_argument("--tol", type=int, default=4)
    ap.add_argument("--min-bytes", type=int, default=0)
    ap.add_argument("--upto", type=int, default=0, help="bisect: compare after this many primitives, not at the end")
    ap.add_argument("--sw-threads", action="store_true", help="the software GS with its worker threads")
    ap.add_argument("--scale", type=int, default=0, help="scale mode: native against GS_SCALE=S (hardware renderer)")
    ap.add_argument("--jobs", type=int, default=4, help="scale mode: dumps at once")
    a = ap.parse_args()
    global SW_THREADS
    SW_THREADS = a.sw_threads
    sys.exit(scale(a) if a.scale else bisect(a) if a.bisect else table(a))


if __name__ == "__main__":
    main()
