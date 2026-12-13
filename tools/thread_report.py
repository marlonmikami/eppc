"""Name the functions in the thread checker's reports (Diag builds, docs/THREADS.md).

    python tools/thread_report.py <exe> <log>

<exe> is the Diag build that wrote the log (build/Diag/Eternal Poison Recomp.exe);
<log> its ep.log or game.log. Prints each "thread" line with its host stack as
function names, then the summary lines written at exit.
"""
import bisect, os, re, subprocess, sys

exe, log = sys.argv[1], sys.argv[2]
nm = os.path.join(os.path.dirname(os.path.abspath(__file__)), "toolchain",
                  "llvm-mingw-20260922-ucrt-x86_64", "bin", "llvm-nm")
syms = []
for line in subprocess.run([nm, "-n", exe], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in "tT":
        syms.append((int(p[0], 16), p[2]))
addrs = [a for a, _ in syms]


def name(pc):
    i = bisect.bisect_right(addrs, pc) - 1
    return f"{syms[i][1]}+{pc - syms[i][0]:x}" if i >= 0 else f"{pc:x}"


reports = 0
with open(log, encoding="utf-8", errors="replace") as f:
    lines = f.read().splitlines()
for k, line in enumerate(lines):
    if not re.search(r"[\[ ]thread\] |^thread: ", line):     # ep.log / game.log, or stderr
        continue
    m = re.search(r"; host stack:((?: (?:dll|[0-9a-f]+))+)", line)
    if not m:
        if "summary:" in line:
            print(line.strip())
        continue
    reports += 1
    print(line[:m.start()].strip())
    for a in m.group(1).split():
        print("    " + ("(Windows)" if a == "dll" else name(int(a, 16))))
    # the guest stack follows on the next line when the EE thread reported
    if k + 1 < len(lines) and "innermost first:" in lines[k + 1]:
        print("    guest:" + lines[k + 1].split("innermost first:", 1)[1])
    print()
if not reports:
    print("no thread checker reports in", log)
