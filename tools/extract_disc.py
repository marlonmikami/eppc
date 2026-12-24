#!/usr/bin/env python3
"""Extract the files of the game's disc image (the game: runtime/src/game_info.h).

Reads the ISO 9660 file system directly (no third-party packages) and writes
every file under the output directory, keeping the disc's folder layout.
The disc data is the user's own and is never committed (see .gitignore).

usage: python tools/extract_disc.py <image.iso or .chd> [out_dir=build/disc] [--list] [--elf-only]
"""
import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from game_info import info  # noqa: E402  (runtime/src/game_info.h: the game's names and numbers)
from chd import open_disc, ChdError  # noqa: E402  (a .chd read in place; tools/chd.py)

SECTOR = 2048
EXPECTED_ELF = info()["GAME_ELF"]
# SHA-1 of the retail executable the project is built against.
EXPECTED_ELF_SHA1 = info()["GAME_ELF_SHA1"]


def read_sectors(f, lba, count=1):
    return f.read(lba, count)


def walk(f, lba, size, path, out):
    data = read_sectors(f, lba, (size + SECTOR - 1) // SECTOR)
    i = 0
    while i < len(data):
        length = data[i]
        if length == 0:  # records never cross a sector: skip to the next one
            i = (i // SECTOR + 1) * SECTOR
            continue
        rec = data[i:i + length]
        i += length
        e_lba = struct.unpack_from("<I", rec, 2)[0]
        e_size = struct.unpack_from("<I", rec, 10)[0]
        flags = rec[25]
        name = rec[33:33 + rec[32]]
        if name in (b"\0", b"\1"):
            continue
        name = name.decode("latin-1").split(";")[0].rstrip(".")
        child = f"{path}/{name}" if path else name
        if flags & 2:
            walk(f, e_lba, e_size, child, out)
        else:
            out.append((child, e_lba, e_size))


def list_files(f):
    pvd = read_sectors(f, 16)
    if pvd[1:6] != b"CD001":
        sys.exit("not an ISO 9660 image (no CD001 descriptor at sector 16)")
    root = pvd[156:156 + 34]
    out = []
    walk(f, struct.unpack_from("<I", root, 2)[0], struct.unpack_from("<I", root, 10)[0], "", out)
    return out


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    image = argv[1]
    out_dir = argv[2] if len(argv) > 2 and not argv[2].startswith("--") else "build/disc"
    try:
        f = open_disc(image)
    except (ChdError, OSError) as e:
        sys.exit(f"{image}: {e}")
    files = list_files(f)
    if "--list" in argv:
        for p, lba, size in files:
            print(f"{size:>12} {lba:>8} {p}")
        return
    if not any(p == EXPECTED_ELF for p, _, _ in files):
        sys.exit(f"{EXPECTED_ELF} not found: this is not the USA disc of Eternal Poison")
    for p, lba, size in files:
        if "--elf-only" in argv and p != EXPECTED_ELF:
            continue
        dest = os.path.join(out_dir, *p.split("/"))
        if os.path.exists(dest) and os.path.getsize(dest) == size:
            continue
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as o:
            left, at = size, lba
            while left:
                n = min(8192, (left + SECTOR - 1) // SECTOR)
                try:
                    chunk = f.read(at, n)[:left]
                except ChdError as e:
                    sys.exit(f"{p}: {e}")
                if not chunk:
                    sys.exit(f"{p}: image ends early")
                o.write(chunk)
                left -= len(chunk)
                at += n
        print(f"{size:>12} {p}")
    elf = os.path.join(out_dir, EXPECTED_ELF)
    sha1 = hashlib.sha1(open(elf, "rb").read()).hexdigest()
    print(f"{EXPECTED_ELF} sha1 {sha1}")
    if EXPECTED_ELF_SHA1 and sha1 != EXPECTED_ELF_SHA1:
        sys.exit("unexpected executable: a different revision of the disc?")


if __name__ == "__main__":
    main(sys.argv)
