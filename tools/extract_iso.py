#!/usr/bin/env python3
"""Extract the game disc into a folder the program can run from without the ISO.

    python tools/extract_iso.py <image.iso or .chd> <out dir (e.g. dist/data)>

Writes every file of the ISO 9660 image under <out dir> with its disc path,
and <out dir>/disc_index.txt: one line per file or directory,
"F|D <first sector> <size> <path>". The program maps disc sector reads onto
these files (runtime/src/iso.c), so it behaves exactly as with the image.
The files are the game's data: never commit or share them.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chd import open_disc, ChdError  # noqa: E402  (a .chd read in place; tools/chd.py)

SECTOR = 2048
CHUNK = 8192            # sectors per read (16 MB)


def main(argv):
    iso_path, out = argv[1], argv[2]
    try:
        disc = open_disc(iso_path)
    except ChdError as e:
        sys.exit(f"{iso_path}: {e}")

    def sectors(lsn, count):
        return disc.read(lsn, count)

    pvd = sectors(16, 1)
    if pvd[1:6] != b"CD001":
        sys.exit(f"{iso_path}: not an ISO 9660 image")
    entries = []

    def walk(lsn, size, path):
        data = sectors(lsn, (size + SECTOR - 1) // SECTOR)
        i = 0
        while i < size:
            n = data[i]
            if n == 0:
                i = (i // SECTOR + 1) * SECTOR
                continue
            r = data[i:i + n]
            i += n
            name = r[33:33 + r[32]]
            if name in (b"\0", b"\1"):
                continue
            elsn, esize = struct.unpack_from("<I", r, 2)[0], struct.unpack_from("<I", r, 10)[0]
            name = name.decode("latin1").split(";")[0].rstrip(".")
            p = f"{path}/{name}"
            if r[25] & 2:
                entries.append(("D", elsn, esize, p))
                walk(elsn, esize, p)
            else:
                entries.append(("F", elsn, esize, p))

    root = pvd[156:156 + 34]
    walk(struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], "")
    os.makedirs(out, exist_ok=True)
    total = sum(e[2] for e in entries if e[0] == "F")
    done = 0
    for kind, lsn, size, p in entries:
        dst = os.path.join(out, *p.strip("/").split("/"))
        if kind == "D":
            os.makedirs(dst, exist_ok=True)
            continue
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        if os.path.exists(dst) and os.path.getsize(dst) == size:
            done += size
            continue
        with open(dst + ".part", "wb") as f:
            left, at = size, lsn
            while left:
                n = min(CHUNK, (left + SECTOR - 1) // SECTOR)
                try:
                    chunk = disc.read(at, n)[:left]
                except ChdError as e:
                    sys.exit(f"{p}: {e}")
                if not chunk:
                    sys.exit(f"{p}: image ends early")
                f.write(chunk)
                left -= len(chunk)
                at += n
                done += len(chunk)
                print(f"\r{done * 100 // max(total, 1):3d}%  {p[:60]:60s}", end="", flush=True)
        os.replace(dst + ".part", dst)
    with open(os.path.join(out, "disc_index.txt"), "w") as f:
        for kind, lsn, size, p in entries:
            f.write(f"{kind} {lsn} {size} {p}\n")
    print(f"\n{len(entries)} entries, {total / 1048576:.0f} MB in {out}")


if __name__ == "__main__":
    main(sys.argv)
