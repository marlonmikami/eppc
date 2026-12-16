#!/usr/bin/env python3
"""Which source file each game function came from, by the file names the developers left in it.

    python tools/source_names.py [--elf dist/data/SLUS_217.79] [--generated generated] [--out FILE]

Debug allocators and asserts are called with __FILE__ and __LINE__: the executable keeps the
strings ("ulib/uvly.c") and the code builds their addresses. This reads the generated C's
instruction comments, follows lui / addiu / ori / daddu constants through each function, and
lists every function that makes the address of such a string, with the numbers passed as the
line (a2) when known. A function without one is not listed, but usually lies between two of the
same file: the linker keeps a file's functions together. Game-neutral but for the defaults."""
import argparse
import glob
import os
import re
import struct
from collections import defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REGS = "zero at v0 v1 a0 a1 a2 a3 t0 t1 t2 t3 t4 t5 t6 t7 s0 s1 s2 s3 s4 s5 s6 s7 t8 t9 k0 k1 gp sp fp ra".split()
NAME = re.compile(rb"[A-Za-z0-9_./\\-]{1,100}\.(?:cpp|cc|c|hpp|h|inl)\0")


def strings(elf):
    """address -> source file name"""
    d = open(elf, "rb").read()
    phoff, n = struct.unpack_from("<I", d, 28)[0], struct.unpack_from("<H", d, 44)[0]
    out = {}
    for i in range(n):
        t, off, va, _, size = struct.unpack_from("<5I", d, phoff + 32 * i)
        if t == 1:
            for m in NAME.finditer(d[off:off + size]):
                out[va + m.start()] = m.group()[:-1].decode()
    return out


def scan(path, names, found):
    fn, reg, pend = None, {}, None
    for line in open(path, encoding="utf-8", errors="replace"):
        if line.startswith("void f_"):
            fn, reg, pend = int(line[7:15], 16), {}, None
            continue
        m = re.match(r"\s*/\* ([0-9a-f]{8}) (\S+) ?(.*?) \*/", line)
        if not m or fn is None:
            continue
        op, a = m.group(2), [x.strip() for x in m.group(3).split(",")]
        if op == "lui":
            reg[a[0]] = int(a[1], 0) << 16
        elif op in ("addiu", "ori") and len(a) == 3:
            b = 0 if a[1] == "zero" else reg.get(a[1])
            reg[a[0]] = None if b is None else (b + int(a[2], 0)) & 0xFFFFFFFF if op == "addiu" else b | int(a[2], 0)
            if reg[a[0]] in names:
                found[fn].setdefault(names[reg[a[0]]], set())
        elif op == "daddu" and len(a) == 3 and a[2] == "zero":
            reg[a[0]] = reg.get(a[1])
        elif a and a[0] in REGS and op[0] not in "sbj":
            reg[a[0]] = None
        if pend:                                # a call's delay slot has run: its arguments are set
            f, ln = reg.get("a1"), reg.get("a2")
            if f in names and ln and ln < 20000:
                found[fn].setdefault(names[f], set()).add(ln)
            for r in REGS[2:16]:
                reg[r] = None
            pend = None
        if op == "jal":
            pend = True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--elf", default=os.path.join(ROOT, "dist", "data", "SLUS_217.79"))
    ap.add_argument("--generated", default=os.path.join(ROOT, "generated"))
    ap.add_argument("--out", default="")
    a = ap.parse_args()
    names = strings(a.elf)
    found = defaultdict(dict)
    for p in sorted(glob.glob(os.path.join(a.generated, "code_*.c"))):
        scan(p, names, found)
    by = defaultdict(list)
    for fn, d in found.items():
        for f, lines in d.items():
            by[f].append((fn, sorted(lines)))
    rows = []
    for f, l in sorted(by.items(), key=lambda kv: min(kv[1])[0]):
        l.sort()
        rows.append(f"{f}: " + ", ".join(f"f_{fn:08x}" + (f" ({'/'.join(map(str, ln))})" if ln else "") for fn, ln in l))
    text = "\n".join(rows)
    print(text if not a.out else f"{len(by)} files, {len(found)} functions -> {a.out}")
    if a.out:
        open(a.out, "w", newline="\n").write(text + "\n")
    print(f"{len(set(names.values()) - set(by))} more names without a function: " +
          ", ".join(sorted(set(names.values()) - set(by))[:40]))


if __name__ == "__main__":
    main()
