#!/usr/bin/env python3
"""Which guest instruction a host address in the recompiled code is.

    python tools/host_pc.py <game.log> [--exe "build/Diag/Eternal Poison Recomp.exe"]
    python tools/host_pc.py 140a1b2c3 140a1b2d0 ... [--exe ...]

The Diag build's read and write watches (EP_WATCH_READS, EP_WATCH_WRITES) log the host
address of the load or store ("by host 1400..."). The Diag build has line tables
(-gline-tables-only), so llvm-addr2line maps the address to a line of generated C, and
the comment above that line ("/* 00264dac lhu t7, 2(t4) */") is the guest instruction.
Given a log, each distinct address is listed once with its count and the watch line's
start (read16 004cabe2), most frequent first: which instruction reads or writes a field,
without searching the code for one addressing form.
Needs llvm-addr2line (or addr2line) on PATH: llvm-mingw's bin folder.
"""
import collections
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GUEST = re.compile(r"/\* ([0-9a-f]{8}) (.*?) \*/")


def resolve(exe, addrs):
    tool = shutil.which("llvm-addr2line") or shutil.which("addr2line")
    if not tool:
        sys.exit("llvm-addr2line not found: put llvm-mingw's bin folder on PATH")
    # one run per address: with -i an address gives a variable number of (function,
    # file:line) pairs (its inline chain, innermost first)
    res = {}
    for a in addrs:
        lines = subprocess.run([tool, "-i", "-f", "-e", exe, "0x" + a], capture_output=True,
                               text=True).stdout.splitlines()
        res[a] = guest_of(lines)
    return res


cache = {}


def guest_of(lines):
    """the outermost frame in generated C -> (guest pc, instruction, function)"""
    pairs = list(zip(lines[0::2], lines[1::2]))
    for fn, loc in reversed(pairs):
        m = re.match(r"(.*):(\d+)(?::\d+)?$", loc.strip())
        if not m or "generated" not in m.group(1).replace("\\", "/"):
            continue
        path, line = m.group(1), int(m.group(2))
        if path not in cache:
            try:
                cache[path] = open(path, encoding="utf-8", errors="replace").read().splitlines()
            except OSError:
                return None, f"{path}:{line} (not readable)", fn
        src = cache[path]
        for k in range(min(line, len(src)) - 1, max(0, line - 200), -1):
            g = GUEST.search(src[k])
            if g:
                return g.group(1), g.group(2), fn
        return None, f"{path}:{line}", fn
    return None, " | ".join(loc for _, loc in pairs) or "?", pairs[0][0] if pairs else "?"


def main():
    args = sys.argv[1:]
    exe = os.path.join(ROOT, "build", "Diag", "Eternal Poison Recomp.exe")
    if "--exe" in args:
        i = args.index("--exe")
        exe = args[i + 1]
        del args[i:i + 2]
    if not args:
        sys.exit(__doc__)
    counts = collections.Counter()
    what = {}
    if os.path.isfile(args[0]):
        for line in open(args[0], encoding="utf-8", errors="replace"):
            m = re.search(r"watch\] (\S+ \S+).* by host ([0-9a-f]+)", line)
            if m:
                counts[m.group(2)] += 1
                what.setdefault(m.group(2), m.group(1))
    else:
        for a in args:
            counts[a.lower().removeprefix("0x")] += 1
    if not counts:
        sys.exit("no 'by host' addresses found")
    res = resolve(exe, list(counts))
    for a, n in counts.most_common():
        pc, ins, fn = res[a]
        print(f"{n:6d}  {what.get(a, ''):22s} {pc or '--------'}  {ins}   ({fn})")


if __name__ == "__main__":
    main()
