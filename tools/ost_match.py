#!/usr/bin/env python3
"""Match soundtrack album tracks (MP3s) to the game's music files.

    python tools/ost_match.py [--ost inbox/ost] [--folders BGM] [--jobs 12]

Each MP3 in --ost is compared against every .ag stream in the SOUND archive
folders named by --folders (default BGM; e.g. "BGM,ETC" to look further) and
against the movie soundtracks (MOVIE s01-s15). It prints, per album track, the
three best game files with a score: a real match scores about 1.00, unrelated
music under about 0.65; movie audio under dialogue scores lower (0.7-0.95).
Results so far: docs/SOUNDTRACK.md.

How: tools/towav.c (built here on first use with the bundled clang) decodes
the MP3s with Windows Media Foundation and the game's PS2 ADPCM streams to
mono 22050 Hz WAVs under build/ost_match/wav; this script turns each into a
chroma (12 pitch classes per 93 ms) and slides a 20 s window of each game file
along each album track, scoring the mean cosine. The WAVs are game data and
the album's audio: they are deleted at the end and never committed.
Needs numpy and scipy. Windows only (Media Foundation).
"""
import argparse
import concurrent.futures as cf
import glob
import os
import shutil
import subprocess
import sys

import numpy as np
from scipy.io import wavfile
from scipy.signal import correlate, stft

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
from dat_extract import read_index, read_paths  # noqa: E402

SR, HOP = 22050, 2048
CLANG = os.path.join(ROOT, "tools", "toolchain", "llvm-mingw-20260922-ucrt-x86_64", "bin", "clang.exe")


def towav():
    out = os.path.join(ROOT, "build", "ost_match", "towav.exe")
    src = os.path.join(ROOT, "tools", "towav.c")
    if not os.path.exists(out) or os.path.getmtime(out) < os.path.getmtime(src):
        os.makedirs(os.path.dirname(out), exist_ok=True)
        subprocess.check_call([CLANG, "-O2", src, "-o", out, "-lmfplat", "-lmfreadwrite", "-lmfuuid", "-lole32"])
    return out


def ag_streams(data, archive, folders):
    """[(name, dat path, offset, size)] for the .ag files under the given folders."""
    hed = open(os.path.join(data, archive + ".HED"), "rb").read()
    paths = read_paths(hed, archive)
    out = []
    for k, name, off, size, _ in read_index(hed):
        p = paths.get(k, "")
        if not name.lower().endswith(".ag"):
            continue
        if folders and not any(p.lower().startswith(f"/{archive.lower()}/{f.lower()}/") for f in folders):
            continue
        tag = name[:-3] if archive == "SOUND" else "movie_" + name[:-3]
        if archive == "SOUND" and not p.lower().startswith("/sound/bgm/"):
            tag = p[len("/sound/"):-3].replace("/", "_")
        out.append((tag, os.path.join(data, archive + ".DAT"), off, size))
    return out


def chroma(path):
    _, x = wavfile.read(path)
    x = x.astype(np.float32) / 32768
    f, _, Z = stft(x, SR, nperseg=8192, noverlap=8192 - HOP, boundary=None)
    P = np.abs(Z) ** 2
    ok = (f > 55) & (f < 4200)
    pc = np.round(12 * np.log2(f[ok] / 440.0)).astype(int) % 12
    C = np.zeros((12, P.shape[1]))
    np.add.at(C, pc, P[ok])
    C = np.log1p(C * 1000)
    C -= C.mean(0)
    return C / (np.linalg.norm(C, axis=0) + 1e-9), len(x) / SR


def score(g, o):
    """Best mean cosine of a 20 s window of game file g (after its first ~5 s) along album track o."""
    L = min(g.shape[1] - 50, int(20 * SR / HOP))
    if L < 20 or o.shape[1] < L:
        return -1.0
    w = g[:, 50:50 + L] if g.shape[1] > 50 + L else g[:, :L]
    return float(np.max(sum(correlate(o[c], w[c], mode="valid") for c in range(12)))) / L


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ost", default=os.path.join(ROOT, "inbox", "ost"))
    ap.add_argument("--data", default=os.path.join(ROOT, "dist", "data", "DATA"))
    ap.add_argument("--folders", default="BGM", help="SOUND folders to search, comma-separated (BGM, ETC, VOICE)")
    ap.add_argument("--jobs", type=int, default=12)
    a = ap.parse_args()

    exe = towav()
    work = os.path.join(ROOT, "build", "ost_match", "wav")
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(os.path.join(work, "ost"))
    os.makedirs(os.path.join(work, "game"))
    jobs = []
    for mp3 in sorted(glob.glob(os.path.join(a.ost, "*.mp3"))):
        jobs.append([exe, "mp3", mp3, os.path.join(work, "ost", os.path.basename(mp3)[:-4] + ".wav")])
    streams = ag_streams(a.data, "SOUND", [f.strip() for f in a.folders.split(",") if f.strip()])
    streams += ag_streams(a.data, "MOVIE", [])
    for tag, dat, off, size in streams:
        jobs.append([exe, "ag", dat, str(off), str(size), os.path.join(work, "game", tag + ".wav")])
    try:
        with cf.ThreadPoolExecutor(a.jobs) as pool:
            fails = [j for j, r in zip(jobs, pool.map(lambda j: subprocess.call(j), jobs)) if r]
        for j in fails:
            print("decode failed:", j[2], file=sys.stderr)
        with cf.ThreadPoolExecutor(a.jobs) as pool:
            gp = sorted(glob.glob(os.path.join(work, "game", "*.wav")))
            game = dict(zip((os.path.basename(p)[:-4] for p in gp), pool.map(lambda p: chroma(p)[0], gp)))
            for p in sorted(glob.glob(os.path.join(work, "ost", "*.wav"))):
                o, dur = chroma(p)
                res = sorted(zip(pool.map(lambda g: score(g, o), game.values()), game.keys()), reverse=True)[:3]
                print(f"{os.path.basename(p)[:-4]:40s} {dur:5.0f}s -> " + "  ".join(f"{k} {s:.2f}" for s, k in res),
                      flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
