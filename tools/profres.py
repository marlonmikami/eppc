"""Resolve gsreplay's gsprof.txt samples to functions.

    python tools/profres.py exe gsprof.txt [function]

Prints the share of samples per function; with a function name, also the
hottest addresses inside it (for llvm-objdump -d --start-address).
"""
import bisect, collections, os, subprocess, sys

exe, prof = sys.argv[1], sys.argv[2]
nm = os.path.join(os.path.dirname(__file__), "toolchain", "llvm-mingw-20260922-ucrt-x86_64", "bin", "llvm-nm")
syms = []
for line in subprocess.run([nm, "-n", exe], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in "tT":
        syms.append((int(p[0], 16), p[2]))
addrs = [a for a, _ in syms]
per = collections.Counter()
hot = collections.Counter()
total = 0
for line in open(prof):
    pc, n = line.split()
    n = int(n)
    total += n
    if pc.startswith("dll:"):               # a sample in a DLL (driver, Windows)
        per["[" + pc[4:] + "]"] += n
        continue
    pc = int(pc, 16)
    i = bisect.bisect_right(addrs, pc) - 1
    name = syms[i][1] if i >= 0 else "?"
    per[name] += n
    if len(sys.argv) > 3 and name == sys.argv[3]:
        hot[pc] += n
for name, n in per.most_common(20):
    print(f"{100 * n / total:5.1f}% {name}")
for pc, n in hot.most_common(30):
    print(f"   {pc:x} {100 * n / total:5.1f}%")
