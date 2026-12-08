#!/usr/bin/env python3
"""Recompile VU1 microprograms to C.

    python tools/vu1gen.py --elf <game executable> [--images <dir>] [generated/vu1]
    python tools/vu1gen.py <images dir> [generated/vu1]

--elf: the programs on the disc. The game's executable holds all of its VU1
microcode in the .vutext section as VIF MPG uploads; each chain of uploads
to consecutive addresses is one program, recompiled over its own pairs (the
runtime matches it whatever earlier uploads left beyond it; pairs outside it
go to the interpreter). Its jump targets are found statically: branch
targets, return addresses, the pair after each program end (the entry points
the EE starts with MSCAL) and IADDIU constants that are jumped through or
stored as a jump table (computed JR targets).

--images / <images dir>: whole micro memory images the game saved at run
time because no recompiled program held them (16 KB, named <hash>.bin, in
vu1_images next to the program, or EP_VU1_CAPTURE), with the jump targets
the runtime recorded for them (<hash>.targets). For each this writes
generated/vu1/vu1_<hash>.c:
one function that calls vu1_step() (runtime/src/gs/vu1_core.h) for each of
the 2048 instruction pairs with the pair's words as constants. The compiler
folds the decoding away; the semantics are the interpreter's by
construction. Only pairs that can be jumped to get a label (branch targets,
return addresses, and pairs the runtime recorded in <hash>.targets: computed
JR targets, entry points); a jump anywhere else continues in the interpreter
(vu1_continue) and is recorded, so the next generation labels it. Few labels
let the compiler keep the VU1 state in registers between them.

It also writes vu1_registry.c, the list the runtime matches the micro
memory against (runtime/src/gs/vu1_compiled.h), and removes files of
programs no longer generated. The output is derived from the game's code: it
stays in generated/, which is never committed. Rebuild afterwards
(tools/build.sh).
"""
import os
import struct
import sys


# lower ops with a pc-relative target (B, BAL, IBEQ, IBNE, IBLTZ, IBGTZ, IBLEZ, IBGEZ)
REL_BRANCHES = {0x20, 0x21, 0x28, 0x29, 0x2C, 0x2D, 0x2E, 0x2F}
LINKS = {0x21, 0x25}          # BAL, JALR: return to pc + 2


def jump_targets(code: bytes, extra=()) -> set:
    """Pairs that can be jumped to: branch targets, return addresses, pair 0,
    and pairs the runtime recorded (<hash>.targets: computed JR targets, entry
    points). Every other pair is only reached by falling through, so the
    compiler can keep the state in registers across it."""
    t = {0}
    for pc in range(2048):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        if hi & 0x80000000:       # I bit: the lower word is a constant
            continue
        op = lo >> 25
        if op in REL_BRANCHES:
            imm = lo & 0x7FF
            if imm & 0x400:
                imm -= 0x800
            t.add((pc + 1 + imm) & 0x7FF)
        if op in LINKS:
            t.add((pc + 2) & 0x7FF)
    t.update(p & 0x7FF for p in extra)
    return t


def entry_targets(code: bytes, a: int, b: int) -> set:
    """The pair after each program end (E bit, then its delay slot) in a..b-1:
    where the EE starts the next program of the same upload (MSCAL)."""
    return {pc + 2 for pc in range(a, b)
            if struct.unpack_from("<I", code, pc * 8 + 4)[0] & 0x40000000 and pc + 2 < b}


def table_targets(code: bytes, a: int, b: int) -> set:
    """Computed jump targets: IADDIU vi, vi0, imm with imm in a..b-1 whose value
    is jumped through (JR/JALR) or stored (ISW/ISWR: a jump table loaded later
    with ILW) before the register is written again, within the next 64 pairs.
    Covers every target the runtime recorded in this game (2026-12-07)."""
    t = set()
    for p in range(a, b):
        lo, hi = struct.unpack_from("<II", code, p * 8)
        if hi & 0x80000000 or lo >> 25 != 0x08 or (lo >> 11) & 31:
            continue
        d = (lo >> 16) & 31
        imm = ((lo >> 10) & 0x7800) | (lo & 0x7FF)
        if d == 0 or not a <= imm < b:
            continue
        for q in range(p + 1, min(p + 64, b)):
            lo2, hi2 = struct.unpack_from("<II", code, q * 8)
            if hi2 & 0x80000000:
                continue
            op = lo2 >> 25
            it, is_ = (lo2 >> 16) & 31, (lo2 >> 11) & 31
            o = (lo2 & 3) | (((lo2 >> 6) & 31) << 2)
            special2 = op == 0x40 and (lo2 & 0x3F) >= 0x3C
            if (op in (0x24, 0x25) and is_ == d) or (op == 0x05 and it == d) or (special2 and o == 0x3F and it == d):
                t.add(imm)
                break
            dst = None                            # written again?
            if op in (0x04, 0x08, 0x09):          # ILW, IADDIU, ISUBIU
                dst = it
            elif op == 0x40 and not special2:
                o6 = lo2 & 0x3F
                if o6 in (0x30, 0x31, 0x34, 0x35):  # IADD, ISUB, IAND, IOR
                    dst = (lo2 >> 6) & 31
                elif o6 == 0x32:                    # IADDI
                    dst = it
            elif special2 and o in (0x3C, 0x3E, 0x68, 0x69):  # MTIR, ILWR, XTOP, XITOP
                dst = it
            if dst == d:
                break
    return t


PAD = struct.pack("<II", 0x8000033C, 0x400002FF)   # NOP / NOP with the E bit: outside a program


def disc_programs(elf: bytes):
    """The VU1 programs in the executable's .vutext section: chains of VIF MPG
    uploads (code 0x4A, NUM pairs, load address), each continuing where the
    previous one ended, a few VIF/DMA words apart. Returns (start, length,
    16 KB image with the program in place and PAD elsewhere)."""
    shoff = struct.unpack_from("<I", elf, 0x20)[0]
    shnum, shstr = struct.unpack_from("<HH", elf, 0x30)
    sh = [struct.unpack_from("<10I", elf, shoff + i * 40) for i in range(shnum)]
    names = sh[shstr][4]
    sec = None
    for s in sh:
        if elf[names + s[0]:elf.index(b"\0", names + s[0])] == b".vutext":
            sec = (s[4], s[4] + s[5])
    if sec is None:
        return []

    def mpg(off):
        if off + 4 > sec[1]:
            return None
        w = struct.unpack_from("<I", elf, off)[0]
        if (w >> 24) & 0x7F != 0x4A:
            return None
        num = (w >> 16) & 0xFF or 256
        addr = w & 0xFFFF
        d = (off + 4 + 7) & ~7
        if addr + num > 2048 or d + num * 8 > sec[1]:
            return None
        return addr, num, d

    progs, off = [], sec[0]
    while off < sec[1]:
        m = mpg(off)
        if not m:
            off += 4
            continue
        start, pieces = m[0], []
        while m:
            addr, num, d = m
            pieces.append((addr, elf[d:d + num * 8]))
            end = d + num * 8
            m = None
            for k in range(0, 24, 4):             # the next MPG of the chain
                n = mpg(end + k)
                if n:
                    if n[0] == addr + num:
                        m = n
                    break
            off = end
        length = sum(len(p) for _, p in pieces) // 8
        if length < 16:                           # not a program (data that looks like MPG)
            continue
        img = bytearray(PAD * 2048)
        for addr, p in pieces:
            img[addr * 8:addr * 8 + len(p)] = p
        progs.append((start, length, bytes(img)))
    return progs


def fnv(data: bytes) -> int:
    h = 1469598103934665603
    for c in data:
        h = ((h ^ c) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return h


def reads_flags(code: bytes, a: int, b: int) -> bool:
    """FSxx / FMxx in a..b-1 (as code_update in runtime/src/gs/vu1.c)"""
    for pc in range(a, b):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        op = lo >> 25
        if not hi & 0x80000000 and (0x14 <= op <= 0x18 or op in (0x1A, 0x1B)):
            return True
    return False


def upper_flag_kind(hi: int) -> int:
    """0 none, 1 MAC/status, 2 clip: the same decode as v1_upper_flag_kind (vu1_core.h)."""
    fn = hi & 63
    if fn < 0x3C:
        if fn < 0x1C:
            return 0 if (fn >> 2) in (4, 5) else 1
        if fn in (0x1D, 0x1F, 0x2B, 0x2F):
            return 0
        return 1 if fn <= 0x2E else 0
    idx = (((hi >> 6) & 31) << 2) | (hi & 3)
    if idx < 0x10:
        return 1
    if idx <= 0x17 or idx in (0x1D, 0x2F):
        return 0
    if idx == 0x1F:
        return 2
    return 1 if idx <= 0x2E and idx != 0x2B else 0


FLAG_LATENCY = 4    # V1_FLAG_LATENCY in vu1_core.h
FMAC_LATENCY = 4    # vf_ready = cycle + 4 in vu1_step_ft (vu1_core.h)
TM_ALL = 0x1F       # V1_TM_ALL


def upper_reads(hi: int):
    """v1_upper_reads (vu1_core.h): fs and ft, whatever the op."""
    return ((hi >> 11) & 31, (hi >> 16) & 31)


def lower_reads(lo: int):
    """v1_lower_reads: fs and ft for the VF lower ops (0x01, 0x40), else none.
    Decoded even with the I bit, as the core does."""
    op = lo >> 25
    if op in (0x01, 0x40):
        return ((lo >> 11) & 31, (lo >> 16) & 31)
    return (0, 0)


def upper_written(hi: int) -> int:
    """The VF register v1_upper returns (written with FMAC latency), or -1."""
    fn = hi & 63
    if fn < 0x3C:
        if fn <= 0x2F:
            return (hi >> 6) & 31          # fd
        return -1
    idx = (((hi >> 6) & 31) << 2) | (hi & 3)
    if 0x10 <= idx <= 0x17 or idx == 0x1D:
        return (hi >> 16) & 31             # ITOF / FTOI / ABS: ft
    return -1


Q_UPPER = {0x1C, 0x20, 0x21, 0x24, 0x25}     # upper ops that read Q (v1_upper kind 2), by fn or idx


def static_masks(code: bytes, flags_used: bool) -> list:
    """Per pair, vu1_step_ft's sm (vu1_core.h): what the pair can need, known
    now. 1 Q/P commit (reads Q: upper kind 2; reads P: MFP), 2 pending-branch
    check (previous pair branches), 4 end check (previous pair has the E
    bit), 8 vf0 reset (can write vf0), 32 + 16 the image's "flags used"."""
    pairs = [struct.unpack_from("<II", code, pc * 8) for pc in range(2048)]

    def lower_op(lo, hi):
        return None if hi & 0x80000000 else lo >> 25

    masks = []
    for pc in range(2048):
        lo, hi = pairs[pc]
        sm = 32 | (16 if flags_used else 0)
        fn = hi & 63
        idx = (((hi >> 6) & 31) << 2) | (hi & 3)
        reads_q = (fn < 0x3C and fn in Q_UPPER) or (fn >= 0x3C and idx in Q_UPPER)
        op = lower_op(lo, hi)
        lidx = (((lo >> 6) & 31) << 2) | (lo & 3)
        lfn = lo & 63
        reads_p = op == 0x40 and lfn >= 0x3C and lidx == 0x64          # MFP
        if reads_q or reads_p:
            sm |= 1
        plo, phi = pairs[(pc - 1) & 0x7FF]
        pop = lower_op(plo, phi)
        if pc == 0 or (pop is not None and 0x20 <= pop <= 0x2F):
            sm |= 2
        if pc == 0 or (phi & 0x40000000):
            sm |= 4
        # vf0: ITOF / ABS (vu_write) or OPMSUB with target 0, RNEXT to vf0
        ft = (hi >> 16) & 31
        fd = (hi >> 6) & 31
        writes0 = (fn >= 0x3C and (0x10 <= idx <= 0x13 or idx == 0x1D) and ft == 0) or (fn == 0x2E and fd == 0)
        if op == 0x40 and lfn >= 0x3C and lidx == 0x40 and ((lo >> 16) & 31) == 0:
            writes0 = True
        if writes0:
            sm |= 8
        masks.append(sm)
    return masks


def timing_masks(code: bytes, targets: set) -> list:
    """Per pair, which stall checks and ready-time stores vu1_step_ft needs
    (V1_TM_ALL = all). A register read can only stall if one of the previous
    3 pairs wrote it: each pair takes at least a cycle and results are ready
    4 cycles after the write. Pairs at jump targets, and up to 3 pairs after,
    have unknown predecessors: they keep the checks for registers not written
    since. A write's ready time is stored when a read within the next 3 pairs
    checks it, or control can leave straight-line flow within them (a jump
    target, a branch or jump, the E bit): code there checks dynamically."""
    pairs = [struct.unpack_from("<II", code, pc * 8) for pc in range(2048)]
    written = [upper_written(hi) for _, hi in pairs]
    reads = [upper_reads(hi) + lower_reads(lo) for lo, hi in pairs]

    def leaves(pc):            # control may not go on to pc + 1 in straight-line order
        lo, hi = pairs[pc]
        if hi & 0x40000000:    # E bit
            return True
        op = None if hi & 0x80000000 else lo >> 25
        return op is not None and 0x20 <= op <= 0x2F

    # m[pc]: how many sequential predecessors are certain (0 at a jump target)
    m = [0] * 2048
    for pc in range(2048):
        m[pc] = 0 if (pc in targets or pc == 0) else min(3, m[pc - 1] + 1)
    # a branch or jump in pair b lets control leave after b + 1 (delay slot):
    # pairs after b + 1 only run by falling through when it is not taken,
    # which is straight-line order, so m stays valid
    masks = [0] * 2048
    for pc in range(2048):
        tm = 0
        for slot, r in enumerate(reads[pc]):
            if r == 0:
                continue                         # vf0 is never written
            hit = any(written[pc - k] == r for k in range(1, m[pc] + 1))
            if hit or m[pc] < 3:
                tm |= 1 << slot
        masks[pc] = tm
    for pc in range(2048):
        w = written[pc]
        if w <= 0:
            continue
        store = False
        for k in range(1, 4):
            q = pc + k
            if q >= 2048 or q in targets:
                store = True
                break
            # read of w in q with its check on, before another write of w
            if any(r == w for r in reads[q]) and masks[q] & sum(1 << s for s, r in enumerate(reads[q]) if r == w):
                store = True
                break
            if written[q] == w:
                break                            # a newer write decides from here
        if not store and any(leaves(pc + k) for k in range(0, 4) if pc + k < 2048):
            store = True
        if store:
            masks[pc] |= 16
    return masks


def flag_skips(code: bytes) -> set:
    """Pairs whose flag update no flag test can see: the next flag-setting pair
    follows in straight-line code, and no pair from this one up to 3 pairs
    after that next one reads or writes flags, branches or ends (E bit). A
    read in pair Y+k (k >= 4) is at least 4 cycles after Y issued, so it sees
    Y's update or a newer one; stalls only add cycles."""
    pairs = [struct.unpack_from("<II", code, pc * 8) for pc in range(2048)]

    def lower_op(pc):
        lo, hi = pairs[pc]
        return None if hi & 0x80000000 else lo >> 25

    def blocks(pc):           # a flag read/write, branch, jump or end in this pair
        lo, hi = pairs[pc]
        if hi & 0x40000000:   # E bit
            return True
        op = lower_op(pc)
        return op is not None and (0x10 <= op <= 0x1C or 0x20 <= op <= 0x2F)

    # MAC/status ops queue their flags only if the image reads MAC/status
    # (FSxx/FMxx: g_v1.flags_used, set the same way in vu1.c code_update); clip
    # ops always do. The update that supersedes a skipped one must be queued.
    flags_used = any(lower_op(pc) is not None and (0x14 <= lower_op(pc) <= 0x18 or lower_op(pc) in (0x1A, 0x1B))
                     for pc in range(2048))

    def queues(pc):
        k = upper_flag_kind(pairs[pc][1])
        return k == 2 or (k == 1 and flags_used)

    skips = set()
    for x in range(2048):
        if not queues(x) or blocks(x):
            continue
        y = x + 1
        while y < 2048 and not queues(y) and not blocks(y):
            y += 1
        if y >= 2048 or blocks(y) or not queues(y):
            continue
        if any(blocks(k) for k in range(y + 1, min(y + FLAG_LATENCY, 2048))):
            continue
        if y + FLAG_LATENCY - 1 >= 2048:
            continue
        skips.add(x)
    return skips


def gen_image(code: bytes, name: str, extra=(), start=0, length=2048) -> str:
    """start/length: the pairs that are this program (a disc program); the
    rest of code is PAD, and the generated code hands those pairs to the
    interpreter (no labels: vu1_continue)."""
    end = start + length
    targets = jump_targets(code, extra) | entry_targets(code, start, end) | table_targets(code, start, end)
    targets = {t for t in targets if start <= t < end} | {start}
    # flag_skips(code): on again (2026-12-02) after fixing the core, not the
    # analysis: vu1_step_f dropped a skipped update's values when no update was
    # pending (the clip history lost an entry: the stretched triangles of the
    # first attempt). Verified with EP_VU1_CHECK (interpreter vs generated code,
    # per run). EP_VU1GEN_NO_FLAG_SKIPS=1 generates without.
    skips = set() if os.environ.get("EP_VU1GEN_NO_FLAG_SKIPS") else flag_skips(code)
    # timing_masks: stall checks / ready-time stores that can matter (1b,
    # 2026-12-06); EP_VU1GEN_NO_TIMING_MASKS=1 generates every one of them
    tms = [TM_ALL] * 2048 if os.environ.get("EP_VU1GEN_NO_TIMING_MASKS") else timing_masks(code, targets)
    # static masks (1d, 2026-12-07): EP_VU1GEN_NO_STATIC_MASKS=1 checks everything at run time
    fu = any(not (struct.unpack_from("<II", code, pc * 8)[1] & 0x80000000) and
             (0x14 <= (struct.unpack_from("<II", code, pc * 8)[0] >> 25) <= 0x18 or
              (struct.unpack_from("<II", code, pc * 8)[0] >> 25) in (0x1A, 0x1B)) for pc in range(2048))
    sms = [0x0F] * 2048 if os.environ.get("EP_VU1GEN_NO_STATIC_MASKS") else static_masks(code, fu)
    out = [
        "/* Recompiled VU1 micro memory image (tools/vu1gen.py). Derived from the",
        " * game's code: never commit. */",
        '#include "vu1_core.h"',
        "",
        f"/* {len(targets)} jump targets; other pairs are reached by falling through;",
        f"   {len(skips)} pairs whose flag update is never seen (vu1_step_f fskip);",
        f"   stall checks kept: {sum(bin(t & 15).count('1') for t in tms)}, ready-time stores kept: "
        f"{sum(1 for t in tms if t & 16)} (vu1_step_ft tm) */",
    ]
    chunks = chunk_ranges(code, start, end)
    files = {}
    if len(chunks) == 1:          # one function, as before the split (EP_VU1GEN_CHUNK=0)
        out.append(f"int {name}(uint32_t addr) {{")
        out += chunk_body(code, targets, skips, tms, sms, start, end, single=True)
        files[""] = "\n".join(out)
        return files
    # Chunks: each a function over a range of pairs, compiled separately (in
    # parallel, and far faster than one huge function). A jump to a pair in
    # another chunk returns to the dispatcher, which calls that chunk; the run
    # state is a restrict pointer, so a chunk keeps it in registers as before.
    disp = out + [f"/* {len(chunks)} chunks: " + ", ".join(f"{a:03x}-{b - 1:03x}" for a, b in chunks) + " */"]
    for k, (a, b) in enumerate(chunks):
        disp.append(f"int {name}_c{k}(Vu1Run *restrict st, int n, uint32_t *budget);")
    owner = [0] * 2048
    for k, (a, b) in enumerate(chunks):
        for pc in range(a, b):
            owner[pc] = k
    disp += [
        f"static int (*const C[{len(chunks)}])(Vu1Run *restrict, int, uint32_t *) = {{" +
        ", ".join(f"{name}_c{k}" for k in range(len(chunks))) + "};",
        "static const unsigned char O[2048] = {",
    ]
    for k in range(0, 2048, 32):
        disp.append("    " + ",".join(str(o) for o in owner[k:k + 32]) + ",")
    disp += [
        "};",
        f"int {name}(uint32_t addr) {{",
        "    Vu1Run st;",
        "    vu1_run_begin(&st);",
        "    uint32_t budget = 4000000;",
        "    int n = (int)((addr / 8) & 0x7FF);",
        "    for (;;) {",
        "        n = C[O[n]](&st, n, &budget);",
        "        if (n == -1) { vu1_run_end(&st); return 1; }        /* ended */",
        "        if (n == -2) { vu1_run_end(&st); return 0; }        /* step limit */",
        "        if (n >= 4096) return vu1_continue(&st, (uint32_t)(n - 4096), budget);   /* no label */",
        "    }",
        "}",
        "",
    ]
    files[""] = "\n".join(disp)
    for k, (a, b) in enumerate(chunks):
        body = [
            f"/* VU1 image {name}, chunk {k}: pairs {a:03x}-{b - 1:03x} (tools/vu1gen.py). Derived from the",
            " * game's code: never commit. */",
            "#define V1_SIMD 1          /* 4-lane FMAC code (vu1_core.h); the interpreter stays scalar */",
            '#include "vu1_core.h"',
            "",
            f"int {name}_c{k}(Vu1Run *restrict stp, int n, uint32_t *bp) {{",
        ]
        body += chunk_body(code, targets, skips, tms, sms, a, b, single=False)
        files[f"_c{k}"] = "\n".join(body)
    return files


def chunk_ranges(code: bytes, start=0, end=2048):
    """Pair ranges for the chunk functions: about EP_VU1GEN_CHUNK pairs each
    (default 256; 0 = one function), cut where a program ends (after the delay
    slot of an E-bit pair) so that jumps rarely cross chunks."""
    size = int(os.environ.get("EP_VU1GEN_CHUNK", "256"))
    if size <= 0 or size >= end - start:
        return [(start, end)]
    # Where to cut: a jump across a cut costs a return to the dispatcher, so
    # cut where few branches span the cut, loops (backward branches) above all:
    # a loop across a cut pays on every iteration. Cost of a cut before pair
    # p: 16 per backward branch spanning it, 1 per forward branch; the
    # cheapest in [size/2, 2*size] after the chunk start, the nearest to size
    # on ties. (Computed JR targets are not known here; rare in loops.)
    spans = []
    for pc in range(2048):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        if hi & 0x80000000:
            continue
        op = lo >> 25
        if op in REL_BRANCHES:
            imm = lo & 0x7FF
            if imm & 0x400:
                imm -= 0x800
            t = (pc + 1 + imm) & 0x7FF
            spans.append((min(pc, t), max(pc, t), 16 if t <= pc else 1))
    cost = [0] * 2049
    for lo_, hi_, w in spans:          # cutting before p splits lo_ < p <= hi_
        for p in range(lo_ + 1, hi_ + 1):
            cost[p] += w
    out, a = [], start
    while a < end:
        if a + size >= end:
            out.append((a, end))
            break
        cands = range(a + size // 2, min(a + 2 * size, end) + 1)
        b = min(cands, key=lambda p: (cost[p], abs(p - (a + size))))
        if b >= end:
            out.append((a, end))
            break
        out.append((a, b))
        a = b
    return out


def chunk_body(code, targets, skips, tms, sms, a, b, single):
    """The pairs a..b-1 of an image. single: the whole image in one function
    (the run state is a local); else a chunk function (state via st, returns
    the next pair to the dispatcher, -1 ended, -2 step limit, 4096 + pair for
    a jump to a pair with no label)."""
    s = "&st"          # chunks work on a local copy of the run state (registers), written back on return
    # a chunk's first pair is entered when the previous chunk runs off its end:
    # it needs a label (without one the run would go on in the interpreter:
    # exact, but at interpreter speed; found 2026-12-07 with vu1replay -b)
    targets = set(targets) | ({a} if not single else set())
    out = ["    static void *const L[2048] = {"]
    labels = []
    for pc in range(2048):
        if pc in targets and (single or a <= pc < b):
            labels.append(f"&&P{pc:03x}")
        elif single or a <= pc < b or pc not in targets:
            labels.append("&&X")
        else:
            labels.append("&&OUT")           # a label in another chunk
    for k in range(0, 2048, 8):
        out.append("        " + ", ".join(labels[k:k + 8]) + ",")
    out.append("    };")
    if single:
        out += [
            "    Vu1Run st;",
            "    vu1_run_begin(&st);",
            "    uint32_t budget = 4000000;",
            "    int n = (int)((addr / 8) & 0x7FF);",
        ]
    else:
        out += ["    Vu1Run st = *stp;", "    uint32_t budget = *bp;"]
    out.append("    goto *L[n];")
    for pc in range(a, b):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        nxt = (pc + 1) & 0x7FF
        lab = f"P{pc:03x}: " if pc in targets else "      "
        fs = 1 if pc in skips else 0
        out.append(f"{lab}n = vu1_step_ft({s}, {pc}u, 0x{lo:08x}u, 0x{hi:08x}u, {fs}, 0x{tms[pc]:02x}, 0x{sms[pc]:02x}); if (n != {nxt}) goto J;")
    if single:
        out += [
            "    goto P000;" if b == 2048 else f"    n = {b & 0x7FF}; goto X;           /* runs off the program */",
            "J:  if (n < 0) { vu1_run_end(&st); return 1; }",
            "    if (--budget == 0) { vu1_run_end(&st); return 0; }",
            "    goto *L[n];",
            "X:  return vu1_continue(&st, (uint32_t)n, budget);   /* no label: the interpreter runs on */",
            "}",
            "",
        ]
    else:
        out += [
            f"    n = {b & 0x7FF}; goto OUT;                /* falls through into the next chunk */",
            "J:  if (n < 0) { *stp = st; *bp = budget; return -1; }",
            "    if (--budget == 0) { *stp = st; *bp = budget; return -2; }",
            "    goto *L[n];",
            "X:  *stp = st; *bp = budget; return 4096 + n;   /* no label: the interpreter runs on (dispatcher) */",
            "OUT: *stp = st; *bp = budget; return n;         /* a pair in another chunk */",
            "}",
            "",
        ]
    return out


def write_files(dst, h, files, wanted):
    """write only when the content changes (a generator change reaches every
    program; unchanged files keep their time stamp: no rebuild)"""
    for suffix, text in files.items():
        path = os.path.join(dst, f"vu1_{h}{suffix}.c")
        wanted.add(os.path.basename(path))
        if not os.path.exists(path) or open(path).read() != text:
            with open(path, "w") as f:
                f.write(text)


def main(argv):
    args, elf, src = [], None, None
    i = 1
    while i < len(argv):
        if argv[i] == "--elf":
            elf = argv[i + 1]; i += 2
        elif argv[i] == "--images":
            src = argv[i + 1]; i += 2
        else:
            args.append(argv[i]); i += 1
    if elf is None:                     # old form: <images dir> [dst]
        if not args:
            sys.exit(__doc__)
        src = args.pop(0)
    dst = args[0] if args else os.path.join("generated", "vu1")
    os.makedirs(dst, exist_ok=True)
    entries, wanted, seen = [], set(), set()   # (start, length, hash, flags_used, name)
    if elf:
        for start, length, code in disc_programs(open(elf, "rb").read()):
            h = fnv(code[start * 8:(start + length) * 8])
            if (h, start, length) in seen:
                continue
            seen.add((h, start, length))
            name = f"vu1p_{h:016x}"
            write_files(dst, f"p{h:016x}", gen_image(code, name, (), start, length), wanted)
            entries.append((start, length, h, reads_flags(code, start, start + length), name))
    if src and os.path.isdir(src):
        for fn in sorted(os.listdir(src)):
            if not fn.endswith(".bin"):
                continue
            code = open(os.path.join(src, fn), "rb").read()
            if len(code) != 0x4000:
                continue
            h = fn[:-4].lower()
            name = f"vu1x_{h}"
            extra = []
            tpath = os.path.join(src, f"{h}.targets")
            if os.path.exists(tpath):
                extra = [int(x, 16) for x in open(tpath).read().split() if x]
            write_files(dst, h, gen_image(code, name, extra), wanted)
            entries.append((0, 2048, int(h, 16), reads_flags(code, 0, 2048), name))
    # files of programs / images (or chunk splits) no longer generated
    for old in os.listdir(dst):
        if old.startswith("vu1_") and old.endswith(".c") and old != "vu1_registry.c" and old not in wanted:
            os.remove(os.path.join(dst, old))
    entries.sort()
    reg = ["/* Recompiled VU1 programs (tools/vu1gen.py). Generated: never commit. */",
           '#include "vu1_compiled.h"', ""]
    for e in entries:
        reg.append(f"int {e[4]}(uint32_t addr);")
    reg.append("")
    reg.append("const Vu1Compiled g_vu1_compiled[] = {")
    for start, length, h, fu, name in entries:
        reg.append(f"    {{0x{h:016x}ull, {start}, {length}, {int(fu)}, {name}}},")
    if not entries:
        reg.append("    {0, 0, 0, 0, 0},")
    reg.append("};")
    reg.append(f"const int g_vu1_ncompiled = {len(entries)};")
    with open(os.path.join(dst, "vu1_registry.c"), "w") as f:
        f.write("\n".join(reg) + "\n")
    np = sum(1 for e in entries if e[4].startswith("vu1p_"))
    print(f"{np} VU1 program(s) from the disc, {len(entries) - np} saved image(s) in {dst}")


if __name__ == "__main__":
    main(sys.argv)
