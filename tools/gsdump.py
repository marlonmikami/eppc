#!/usr/bin/env python3
"""Decompress PCSX2 GS dumps (.gs.zst) for tools/gsreplay.

usage: python tools/gsdump.py <dump.gs.zst ...> [--out build/ref/gsdumps]
Needs the zstandard package (pip install --user zstandard; run without -I).
"""
import os
import sys

import zstandard


def main(argv):
    out = "build/ref/gsdumps"
    files = []
    k = 1
    while k < len(argv):
        if argv[k] == "--out":
            out = argv[k + 1]
            k += 2
            continue
        files.append(argv[k])
        k += 1
    os.makedirs(out, exist_ok=True)
    for f in files:
        name = os.path.basename(f).replace(".gs.zst", ".gs")
        data = zstandard.ZstdDecompressor().stream_reader(open(f, "rb")).read()
        open(os.path.join(out, name), "wb").write(data)
        print(f"{name}: {len(data)} bytes")


if __name__ == "__main__":
    main(sys.argv)
