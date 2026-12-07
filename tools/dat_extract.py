#!/usr/bin/env python3
"""List / extract the files packed in the game's DATA/*.DAT archives.

    python tools/dat_extract.py <data dir> [--list] [--out DIR] [--archive STATUS] [--match .tm2]

<data dir> is the extracted disc's DATA folder (e.g. dist/data/DATA). Each
archive X.DAT has an index X.HED:

    u32 a, u32 file_count
    directory records: name[32] + 12 bytes, ending with a "--DirEnd--" name
    then per file, 44 bytes: u32 hash, u32 byte offset in X.DAT, u32 size, name[32]

Folders: read_paths() gives each file's path as the game asks for it
(e.g. /dmap/gallery/gathum08.tm2; --list shows it), which is also its
replacement path under mods/.

(Worked out 2026-12-07 from STATUS.HED and the game's own load requests, which
give the same offsets in sectors.) Names repeat across sub-folders (e.g. "DI"),
so extracted files are prefixed with their index number. Game data: the
output stays in logs/ and is never committed.
"""
import argparse
import os
import struct
import sys


def read_index(hed: bytes):
    """Every file record, sub-folders included. The index is hierarchical:
    after the top folder's list (ended by --DirEnd--) come the sub-folders'
    lists, each ended by its own --DirEnd--; folder records (".." and named
    sub-folders) hold small numbers instead of byte offsets: files always sit
    at sector-aligned offsets."""
    end = hed.find(b"--DirEnd--")
    if end < 0:
        raise ValueError("no --DirEnd-- record")
    pos = end + 32
    files = []
    k = 0
    while pos + 44 <= len(hed):
        h, off, size = struct.unpack_from("<III", hed, pos)
        name = hed[pos + 12:pos + 44].split(b"\0")[0].decode("latin-1")
        is_dir = name in ("..", "--DirEnd--") or off % 0x800 != 0 or (off == 0 and size < 0x800 and "." not in name)
        if not is_dir and name:
            files.append((k, name, off, size, h))
        pos += 44
        k += 1
    return files


def read_paths(hed: bytes, top: str):
    """{record number k (as read_index) -> the game's path, e.g. "/dmap/chr/shadow_0.tm2"}.
    Records sit every 44 bytes, names at 8 + 44*i (i = k + 2), each name preceded
    by its three numbers. A folder record's second number is the record index i
    where its own list starts (that list ends with --DirEnd--); the top folder's
    list starts at i = 2. (Worked out 2026-12-07 from DMAP.HED against the paths
    the game asks for, e.g. /dmap/chr/cf128x064.uad.)"""
    end = hed.find(b"--DirEnd--")
    base = end - 44 * ((end - 8) // 44)          # 8: where record 0's name sits
    n = (len(hed) - base) // 44

    def rec(i):
        p = base + 44 * i
        name = hed[p:p + 32].split(b"\0")[0].decode("latin-1")
        _, b, c = struct.unpack_from("<III", hed, p - 12) if p >= 12 else (0, 0, 0)
        return name, b, c

    out = {}
    seen = set()

    def walk(i, path):
        while i < n and i not in seen:
            seen.add(i)
            name, b, c = rec(i)
            if name == "--DirEnd--":
                return
            if name != ".." and name:
                is_dir = b % 0x800 != 0 or (b == 0 and c < 0x800 and "." not in name)
                if is_dir:
                    walk(b, path + "/" + name)
                else:
                    out[i - 2] = path + "/" + name
            i += 1

    walk(2, "/" + top.lower())
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("data")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--out", default=os.path.join("logs", "dat"))
    ap.add_argument("--archive", default="", help="only this archive (e.g. STATUS)")
    ap.add_argument("--match", default="", help="only names containing this (e.g. .tm2)")
    a = ap.parse_args()
    total = 0
    for fn in sorted(os.listdir(a.data)):
        if not fn.upper().endswith(".HED"):
            continue
        arc = fn[:-4].upper()
        if a.archive and arc != a.archive.upper():
            continue
        dat_path = os.path.join(a.data, fn[:-4] + ".DAT")
        if not os.path.exists(dat_path):
            continue
        hed = open(os.path.join(a.data, fn), "rb").read()
        files = read_index(hed)
        paths = read_paths(hed, arc)
        dat_size = os.path.getsize(dat_path)
        bad = [f for f in files if f[2] + f[3] > dat_size]
        print(f"{arc}: {len(files)} files{' (' + str(len(bad)) + ' outside the archive!)' if bad else ''}")
        sel = [f for f in files if a.match.lower() in f[1].lower()]
        if a.list:
            for k, name, off, size, h in sel:
                print(f"  {k:5d} {name:32s} {size:9d} bytes at {off:#010x}  {paths.get(k, '?')}")
            continue
        os.makedirs(os.path.join(a.out, arc), exist_ok=True)
        with open(dat_path, "rb") as d:
            for k, name, off, size, h in sel:
                d.seek(off)
                with open(os.path.join(a.out, arc, f"{k:05d}_{name}"), "wb") as o:
                    o.write(d.read(size))
                total += 1
    if not a.list:
        print(f"{total} files extracted to {a.out}")


if __name__ == "__main__":
    sys.exit(main())
