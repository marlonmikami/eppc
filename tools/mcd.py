#!/usr/bin/env python3
"""Read a PS2 memory card image (PCSX2 .ps2 file, 8 MB with ECC).

usage: python tools/mcd.py Mcd001.ps2 [--extract out_dir]
Lists every save folder and its files; --extract copies them out.
"""
import os
import struct
import sys


class Card:
    def __init__(self, path):
        self.d = open(path, "rb").read()
        sb = self.d[:0x154]
        if not sb.startswith(b"Sony PS2 Memory Card Format"):
            sys.exit("not a PS2 memory card image")
        self.page = struct.unpack_from("<H", sb, 0x28)[0]
        self.ppc = struct.unpack_from("<H", sb, 0x2A)[0]
        self.alloc_offset, = struct.unpack_from("<I", sb, 0x34)
        self.root, = struct.unpack_from("<I", sb, 0x3C)
        self.ifc = struct.unpack_from("<32I", sb, 0x50)
        # raw pages carry 16 bytes of ECC when the image is 528-byte paged
        self.raw = self.page + (16 if len(self.d) % (self.page + 16) == 0 else 0)
        self.csize = self.page * self.ppc

    def cluster(self, n):
        out = b""
        for k in range(self.ppc):
            p = (n * self.ppc + k) * self.raw
            out += self.d[p:p + self.page]
        return out

    def fat(self, n):
        per = self.csize // 4
        ind = n // per // per
        fat_cluster = struct.unpack_from("<I", self.cluster(self.ifc[ind]), (n // per % per) * 4)[0]
        return struct.unpack_from("<I", self.cluster(fat_cluster), (n % per) * 4)[0]

    def chain(self, first):
        n = first
        while True:
            yield n
            e = self.fat(n)
            if not e & 0x80000000 or (e & 0x7FFFFFFF) == 0x7FFFFFFF:
                return
            n = e & 0x7FFFFFFF

    def read(self, first, length):
        data = b"".join(self.cluster(c + self.alloc_offset) for c in self.chain(first))
        return data[:length]

    def entries(self, first, count):
        raw = self.read(first, count * 512)
        for k in range(count):
            e = raw[k * 512:(k + 1) * 512]
            mode, = struct.unpack_from("<H", e, 0)
            length, = struct.unpack_from("<I", e, 4)
            cl, = struct.unpack_from("<I", e, 0x10)
            name = e[0x40:0x60].split(b"\0")[0].decode("ascii", "replace")
            yield mode, length, cl, name


def main(argv):
    card = Card(argv[1])
    out = argv[argv.index("--extract") + 1] if "--extract" in argv else None
    root_len = struct.unpack_from("<I", card.read(card.root, 512), 4)[0]
    for mode, length, cl, name in card.entries(card.root, root_len):
        if not mode & 0x8000 or name in (".", ".."):
            continue
        print(f"{name}/")
        if mode & 0x20:
            for fm, flen, fcl, fname in card.entries(cl, length):
                if not fm & 0x8000 or fname in (".", "..") or fm & 0x20:
                    continue
                print(f"    {flen:>8} {fname}")
                if out:
                    os.makedirs(os.path.join(out, name), exist_ok=True)
                    with open(os.path.join(out, name, fname), "wb") as f:
                        f.write(card.read(fcl, flen))


if __name__ == "__main__":
    main(sys.argv)
