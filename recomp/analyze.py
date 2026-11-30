#!/usr/bin/env python3
"""First-pass analysis of the game executable.

Decodes .text, counts mnemonics, and discovers function entry points from:
  - the ELF entry point,
  - jal targets,
  - words in the data sections that point at instruction boundaries in .text
    (vtables, callback tables, .ctors/.dtors),
  - code following a function's final `jr ra` + delay slot (padding skipped).

usage: python recomp/analyze.py build/disc/SLUS_217.79 [out=build/analysis]
"""
import collections
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from elf import Elf  # noqa: E402
from r5900 import decode  # noqa: E402


def main(argv):
    elf = Elf(argv[1])
    out = argv[2] if len(argv) > 2 else "build/analysis"
    os.makedirs(out, exist_ok=True)
    text = elf.section(".text")
    words = elf.words(text)
    lo, hi = text.addr, text.addr + text.size
    insns = [decode(w, lo + 4 * n) for n, w in enumerate(words)]

    counts = collections.Counter(i.op for i in insns)
    with open(os.path.join(out, "opcodes.txt"), "w") as f:
        for op, n in counts.most_common():
            f.write(f"{n:>8} {op}\n")

    entries = {elf.entry: "entry"}
    for i in insns:
        if i.op == "jal" and lo <= i.target < hi:
            entries.setdefault(i.target, "jal")
    # data pointers into .text
    for name in (".data", ".rodata", ".sdata", ".ctors", ".dtors"):
        sec = elf.section(name)
        for n, w in enumerate(struct.unpack_from(f"<{sec.size // 4}I", elf.data, sec.offset)):
            if lo <= w < hi and w % 4 == 0:
                entries.setdefault(w, "ptr:" + name)
    # after a jr ra + delay slot, skipping nop padding, a new function starts
    n = 0
    while n < len(insns) - 2:
        if insns[n].op == "jr" and insns[n].rs == 31:
            m = n + 2
            while m < len(insns) and insns[m].op == "nop":
                m += 1
            if m < len(insns):
                entries.setdefault(lo + 4 * m, "after_ret")
            n = m
        else:
            n += 1

    # j targets that are already entries are tail calls; others are local
    invalid = [i for i in insns if i.op == "invalid"]
    kinds = collections.Counter(v.split(":")[0] for v in entries.values())
    summary = dict(
        text=[hex(lo), hex(hi)],
        instructions=len(insns),
        invalid=len(invalid),
        functions=len(entries),
        function_sources=dict(kinds),
        jr_not_ra=sum(1 for i in insns if i.op == "jr" and i.rs != 31),
        jalr=counts["jalr"],
        syscall=counts["syscall"],
    )
    with open(os.path.join(out, "functions.json"), "w") as f:
        json.dump({f"{a:08x}": k for a, k in sorted(entries.items())}, f, indent=0)
    with open(os.path.join(out, "invalid.txt"), "w") as f:
        for i in invalid:
            f.write(f"{i.pc:08x} {i.word:08x}\n")
    print(json.dumps(summary, indent=2))


if __name__ == "__main__":
    main(sys.argv)
