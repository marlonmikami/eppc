#!/usr/bin/env python3
"""Find the code or data that puts a sprite where it is.

    python tools/find_placer.py --script dist/recordings/recording_5.txt --until-step 9 \\
        --values 637,639 --step 71 --iso "Eternal Poison (USA).iso"
    python tools/find_placer.py --values 103 --step 103 --no-watch      (executable only)

Two searches, for numbers seen in tools/prims_at.py's listing (a tile's x, its distance
from the first tile, the step between tiles; 2D positions are usually floats):

1. The game executable (default build/disc/<the ELF>, --elf): each value as a 32-bit
   float (--int: also int32; small integers match everywhere), and with --step S, tables of evenly spaced floats (S apart,
   records 4 to 64 bytes long, at least 3 entries; e.g. a list of tile positions).
   For each hit, the code that builds its address (lui + addiu / load offset, read from
   the disassembly comments in generated/*.c) with the function it is in; when none
   does, the nearest addresses below it that code builds (the start of a table that is
   copied or indexed as a block: the Uzaporium's border positions were copied whole by
   f_002ae730 from 0x188 bytes before them). Neither: reached through a pointer.

2. A watched game run per value (unless --no-watch), in parallel through
   tools/parallel_runs.py: the Diag build (EP_DEBUG_STACK) with EP_WATCH_WRITES over
   all RAM and EP_WATCH_VALUE = the value's float bits (--int: also as an integer),
   replaying --script up to --until-step (its first K steps, then --wait game seconds,
   then exit; the recording's own saves are copied next to the cut script). Writes are
   grouped by the guest call stack (functions, innermost first); the address written
   tells a stack copy (high RAM, 0x01f...) from an object. Several groups are normal:
   the value passes through the scene graph (local position -> world position ->
   draw list). The function that writes it *first* in the stack chain, from a
   constant or a table, is usually the one to patch (config/code_patches.txt).
   A screen x is a world value; try also the tile's x relative to its parent or the
   first tile, and the step.

The run folders are deleted after reading (--keep keeps them). Game-neutral apart from
the default paths. Rebuild the Diag build after regenerating the code
(cmake --build build/Diag); the tool warns when it looks older.
"""
import argparse
import concurrent.futures as cf
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


# ---- the executable ----------------------------------------------------------------

def load_elf(path):
    d = open(path, 'rb').read()
    phoff = struct.unpack_from('<I', d, 0x1c)[0]
    n = struct.unpack_from('<H', d, 0x2c)[0]
    segs = []
    for i in range(n):
        t, off, va, pa, fs, ms = struct.unpack_from('<6I', d, phoff + i * 32)
        if t == 1 and fs:
            segs.append((va, d[off:off + fs]))
    return segs


def f2w(f):
    return struct.unpack('<I', struct.pack('<f', f))[0]


def w2f(w):
    return struct.unpack('<f', struct.pack('<I', w))[0]


def search_values(segs, values, ints=False):
    hits = []
    for v in values:
        pats = [('float', struct.pack('<f', v))]
        if ints and float(v).is_integer():
            iv = int(v)
            pats.append(('int32', struct.pack('<i', iv)))
        for kind, pat in pats:
            for va, data in segs:
                i = data.find(pat)
                while i >= 0:
                    if i % 4 == 0:
                        hits.append((va + i, kind, v))
                    i = data.find(pat, i + 1)
    return hits


def search_tables(segs, step, min_len=3):
    """Runs of floats f, f+step, f+2*step ... at a constant record stride."""
    out = []
    for va, data in segs:
        n = len(data) // 4
        words = struct.unpack('<%dI' % n, data[:n * 4])
        floats = [w2f(w) for w in words]
        for stride in range(1, 17):            # 4..64 bytes
            i = 0
            while i + stride * (min_len - 1) < n:
                f0 = floats[i]
                if f0 == f0 and abs(f0) < 1e6 and words[i] != 0x80000000:
                    k = 1
                    while i + stride * k < n and floats[i + stride * k] == f0 + step * k:
                        k += 1
                    if k >= min_len:
                        out.append((va + 4 * i, stride * 4, k, f0))
                        i += stride * k
                        continue
                i += 1
    # a table found at stride s also shows at 2s, 3s...: keep the smallest stride per start
    seen, res = set(), []
    for a, st, k, f0 in sorted(out, key=lambda t: (t[0], t[1])):
        if a in seen:
            continue
        seen.add(a)
        res.append((a, st, k, f0))
    return res


LUI = re.compile(r'/\* ([0-9a-f]{8}) lui (\w+), 0x([0-9a-f]{4}) \*/')
REF = re.compile(r'/\* ([0-9a-f]{8}) (\w+(?:\.\w+)?) [^*]*?(\w+), (-?\d+)\((\w+)\) \*/'
                 r'|/\* ([0-9a-f]{8}) (addiu|ori) (\w+), (\w+), (-?\d+|0x[0-9a-f]+) \*/')
FUNC = re.compile(r'^void f_([0-9a-f]{8})\(')


def code_refs(targets, gen_dir, window=512):
    """Instructions whose lui-based address lands on (or up to `window` bytes before) a target."""
    refs = {t: [] for t in targets}
    tlist = sorted(targets)
    for path in sorted(glob.glob(os.path.join(gen_dir, 'code_*.c'))):
        func = None
        hi = {}
        with open(path, errors='replace') as f:
            for line in f:
                m = FUNC.match(line)
                if m:
                    func, hi = m.group(1), {}
                    continue
                if '/*' not in line:
                    continue
                m = LUI.search(line)
                if m:
                    hi[m.group(2)] = int(m.group(3), 16) << 16
                    continue
                m = REF.search(line)
                if not m:
                    continue
                if m.group(1):
                    pc, op, base, lo = m.group(1), m.group(2), m.group(5), int(m.group(4))
                else:
                    pc, op, base = m.group(6), m.group(7), m.group(9)
                    lo = int(m.group(10), 0)
                    if op == 'ori':
                        lo &= 0xffff
                if base not in hi:
                    continue
                addr = (hi[base] + lo) & 0xffffffff
                if op in ('addiu', 'ori'):
                    hi[m.group(8)] = addr       # the register now holds the address
                for t in tlist:
                    if t - window <= addr <= t:
                        refs[t].append((pc, func, op, addr))
    return refs


# ---- the watched runs --------------------------------------------------------------

def cut_script(src, steps, wait, out_dir):
    """The first `steps` steps of a script, then wait and exit; saves copied beside it."""
    lines = open(src, encoding='utf-8', errors='replace').read().split('\n')
    out, k = [], 0
    for l in lines:
        s = l.strip()
        if not s:
            continue
        if s.startswith('#'):
            out.append(l)
            continue
        if k >= steps:
            break
        out.append(l)
        k += 1
    out += ['+%g:exit' % wait]
    base = os.path.splitext(os.path.basename(src))[0] + '_cut%d' % steps
    path = os.path.join(out_dir, base + '.txt')
    with open(path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(out) + '\n')
    own = os.path.splitext(os.path.abspath(src))[0] + '_saves'
    if os.path.isdir(own):
        dst = os.path.join(out_dir, base + '_saves')
        shutil.rmtree(dst, ignore_errors=True)
        shutil.copytree(own, dst, ignore=shutil.ignore_patterns('backups'))
    return path, k


def watch_run(label, script, pattern, a):
    cmd = [sys.executable, '-I', os.path.join(ROOT, 'tools', 'parallel_runs.py'), '--runs', '1',
           '--label', label, '--exe', a.diag, '--script', script, '--expect', '', '--keep',
           '-e', 'EP_WATCH_WRITES=0x100000,0x1f00000', '-e', 'EP_WATCH_VALUE=%08x' % pattern]
    if a.iso:
        cmd += ['--iso', a.iso]
    r = subprocess.run(cmd, capture_output=True, text=True, errors='replace')
    m = re.search(r'runs?, \d+ at once, in (.+)', r.stdout)
    batch = m.group(1).strip() if m else None
    log = os.path.join(batch, 'run1', 'game.log') if batch else None
    text = open(log, errors='replace').read() if log and os.path.exists(log) else ''
    verdict = re.findall(r'run1\s*:?\s*(\S+)', r.stdout)
    return batch, text, r.stdout if not text else (verdict[-1] if verdict else '')


def parse_watch(text):
    groups = {}
    last_stack = None
    for line in text.split('\n'):
        m = re.search(r'stack\] innermost first: (.*)', line)      # game.log: [  t stack] ...
        if m:
            last_stack = m.group(1).split()
            continue
        m = re.search(r'watch\] write(\d+) ([0-9a-f]{8}) = ([0-9a-f]+)', line)
        if m:
            key = tuple(last_stack[:8]) if last_stack else ('(no stack)',)
            g = groups.setdefault(key, {'n': 0, 'addrs': set()})
            g['n'] += 1
            g['addrs'].add(int(m.group(2), 16))
            last_stack = None
    return groups


def show_refs(refs, target, indent):
    """Exact references, then up to 4 nearby ones (other functions, nearest first)."""
    exact = [r for r in refs if r[3] == target]
    near = {}
    for pc, func, op, ra in sorted(refs, key=lambda r: target - r[3]):
        if ra != target and func not in near and not any(e[1] == func for e in exact):
            near[func] = (pc, op, ra)
    for pc, func, op, ra in exact[:6]:
        print('%s%s in f_%s: %s of this address' % (indent, pc, func, op))
    if len(exact) > 6:
        print('%s... %d more' % (indent, len(exact) - 6))
    if not exact and near:
        print('%sno code builds this address; nearest bases (a table read from there?):' % indent)
        for func, (pc, op, ra) in list(near.items())[:4]:
            print('%s  f_%s: %s %08x at %s (-%d bytes)' % (indent, func, op, ra, pc, target - ra))
    elif not exact:
        print('%sno code reference found (a pointer from elsewhere?)' % indent)


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--values', required=True, help='numbers to look for, comma separated (e.g. 637,639)')
    ap.add_argument('--step', type=float, help='also look for float tables with this step')
    ap.add_argument('--script', help='recording or script to replay (for the watch)')
    ap.add_argument('--until-step', type=int, help='replay only its first K steps')
    ap.add_argument('--wait', type=float, default=2.0, help='game seconds after the last step')
    ap.add_argument('--int', action='store_true', help='also look for / watch the values as integers')
    ap.add_argument('--no-watch', action='store_true', help='executable search only')
    ap.add_argument('--iso', default=os.environ.get('EP_ISO', ''), help='disc image (passed to parallel_runs.py)')
    ap.add_argument('--elf', default=None, help='game executable (default: the one in build/disc)')
    ap.add_argument('--diag', default=os.path.join(ROOT, 'build', 'Diag', 'Eternal Poison Recomp.exe'))
    ap.add_argument('--generated', default=os.path.join(ROOT, 'generated'))
    ap.add_argument('--keep', action='store_true', help='keep the run folders')
    a = ap.parse_args(argv)
    values = [float(v) for v in a.values.split(',')]

    elf = a.elf or next((p for p in glob.glob(os.path.join(ROOT, 'build', 'disc', '*'))
                         if open(p, 'rb').read(4) == b'\x7fELF'), None)
    if not elf:
        sys.exit('no game executable in build/disc: pass --elf')
    segs = load_elf(elf)
    hits = search_values(segs, values, a.int)
    tables = search_tables(segs, a.step) if a.step else []
    targets = set(h[0] for h in hits) | set(t[0] for t in tables)
    refs = code_refs(targets, a.generated) if targets else {}
    print('== %s' % os.path.relpath(elf, ROOT))
    print('values (%s):' % ('floats and integers' if a.int else 'floats; --int adds integers'))
    for addr, kind, v in sorted(hits):
        print('  %08x %-5s %g' % (addr, kind, v))
        show_refs(refs.get(addr, []), addr, '      ')
    if a.step:
        print('  float tables with step %g:' % a.step)
        if not tables:
            print('    none')
        for addr, stride, k, f0 in tables:
            print('    %08x: %d entries %d bytes apart, %g .. %g' % (addr, k, stride, f0, f0 + a.step * (k - 1)))
            show_refs(refs.get(addr, []), addr, '      ')

    if a.no_watch:
        return 0
    if not a.script or not a.until_step:
        print('\n(no --script/--until-step: watch skipped)')
        return 0
    if not os.path.exists(a.diag):
        sys.exit('no Diag build at %s (cmake --build build/Diag)' % a.diag)
    newest = max((os.path.getmtime(p) for p in glob.glob(os.path.join(a.generated, '*.c'))), default=0)
    if os.path.getmtime(a.diag) < newest:
        print('WARNING: the Diag build is older than generated/ (cmake --build build/Diag)')
    work = os.path.join(ROOT, 'build', 'find_placer')
    os.makedirs(work, exist_ok=True)
    script, k = cut_script(a.script, a.until_step, a.wait, work)
    print('\n== watched runs: %s, first %d steps + %gs' % (os.path.basename(a.script), k, a.wait))
    pats = [(v, f2w(v), 'float') for v in values]
    if a.int:
        pats += [(v, int(v) & 0xffffffff, 'int') for v in values if float(v).is_integer()]
    stamp = time.strftime('%H%M%S')
    with cf.ThreadPoolExecutor(max_workers=min(len(pats), max(1, (os.cpu_count() or 4) // 3))) as ex:
        futs = {ex.submit(watch_run, 'placer-%s-%s-%s' % (stamp, kind, ('%g' % v).replace('-', 'm')),
                          script, pat, a): (v, pat, kind) for v, pat, kind in pats}
        results = {futs[f]: f.result() for f in cf.as_completed(futs)}
    for (v, pat, kind), (batch, text, info) in sorted(results.items(), key=lambda t: (t[0][2], t[0][0])):
        groups = parse_watch(text)
        print('\n%s %g (%08x): %d writes%s' % (kind, v, pat, sum(g['n'] for g in groups.values()),
                                               '' if text else '  run failed: ' + info.strip()[-300:]))
        for stack, g in sorted(groups.items(), key=lambda t: -t[1]['n'])[:10]:
            addrs = sorted(g['addrs'])
            where = ', '.join('%08x%s' % (x, ' (stack)' if x >= 0x1f00000 else '') for x in addrs[:4])
            more = ' +%d more' % (len(addrs) - 4) if len(addrs) > 4 else ''
            print('  %4dx  %s' % (g['n'], ' < '.join('f_' + s if re.match(r'[0-9a-f]{8}$', s) else s
                                                       for s in stack[:6])))
            print('         writes %s%s' % (where, more))
        if batch and not a.keep:
            shutil.rmtree(batch, ignore_errors=True)
    if not a.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
