#!/usr/bin/env python3
"""Recompile VU1 micro memory images to C.

    python tools/vu1gen.py <images dir> [generated/vu1]

The game saves every micro memory image it runs that has no recompiled
version (16 KB, named <hash>.bin, in vu1_images next to the program, or
EP_VU1_CAPTURE). For each image this writes generated/vu1/vu1_<hash>.c:
one function that calls vu1_step() (runtime/src/gs/vu1_core.h) for each of
the 2048 instruction pairs with the pair's words as constants. The compiler
folds the decoding away; the semantics are the interpreter's by
construction. Only pairs that can be jumped to get a label (branch targets,
return addresses, and pairs the runtime recorded in <hash>.targets: computed
JR targets, entry points); a jump anywhere else continues in the interpreter
(vu1_continue) and is recorded, so the next generation labels it. Few labels
let the compiler keep the VU1 state in registers between them.

It also writes vu1_registry.c, the list the runtime looks images up in.
The output is derived from the game's code: it stays in generated/, which
is never committed. Rebuild afterwards (tools/build.sh).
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


def gen_image(code: bytes, name: str, extra=()) -> str:
    targets = jump_targets(code, extra)
    out = [
        "/* Recompiled VU1 micro memory image (tools/vu1gen.py). Derived from the",
        " * game's code: never commit. */",
        '#include "vu1_core.h"',
        "",
        f"/* {len(targets)} jump targets; other pairs are reached by falling through */",
        f"int {name}(uint32_t addr) {{",
        "    static void *const L[2048] = {",
    ]
    labels = [f"&&P{pc:03x}" if pc in targets else "&&X" for pc in range(2048)]
    for k in range(0, 2048, 8):
        out.append("        " + ", ".join(labels[k:k + 8]) + ",")
    out += [
        "    };",
        "    Vu1Run st;",
        "    vu1_run_begin(&st);",
        "    uint32_t budget = 4000000;",
        "    int n = (int)((addr / 8) & 0x7FF);",
        "    goto *L[n];",
    ]
    for pc in range(2048):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        nxt = (pc + 1) & 0x7FF
        lab = f"P{pc:03x}: " if pc in targets else "      "
        out.append(f"{lab}n = vu1_step(&st, {pc}u, 0x{lo:08x}u, 0x{hi:08x}u); if (n != {nxt}) goto J;")
    out += [
        "    goto P000;",
        "J:  if (n < 0) { vu1_run_end(&st); return 1; }",
        "    if (--budget == 0) { vu1_run_end(&st); return 0; }",
        "    goto *L[n];",
        "X:  return vu1_continue(&st, (uint32_t)n, budget);   /* no label: the interpreter runs on */",
        "}",
        "",
    ]
    return "\n".join(out)


def main(argv):
    src = argv[1]
    dst = argv[2] if len(argv) > 2 else os.path.join("generated", "vu1")
    os.makedirs(dst, exist_ok=True)
    images = []
    for fn in sorted(os.listdir(src)):
        if not fn.endswith(".bin"):
            continue
        code = open(os.path.join(src, fn), "rb").read()
        if len(code) != 0x4000:
            continue
        h = fn[:-4].lower()
        name = f"vu1x_{h}"
        path = os.path.join(dst, f"vu1_{h}.c")
        extra = []
        tpath = os.path.join(src, f"{h}.targets")
        if os.path.exists(tpath):
            extra = [int(x, 16) for x in open(tpath).read().split() if x]
        text = gen_image(code, name, extra)
        # rewrite only when the content changes (a generator change reaches
        # every image; unchanged files keep their time stamp: no rebuild)
        if not os.path.exists(path) or open(path).read() != text:
            with open(path, "w") as f:
                f.write(text)
        images.append((h, name))
    reg = ["/* Recompiled VU1 images (tools/vu1gen.py). Generated: never commit. */",
           '#include "vu1_compiled.h"', ""]
    for h, name in images:
        reg.append(f"int {name}(uint32_t addr);")
    reg.append("")
    reg.append("const Vu1Compiled g_vu1_compiled[] = {")
    for h, name in images:
        reg.append(f"    {{0x{h}ull, {name}}},")
    if not images:
        reg.append("    {0, 0},")
    reg.append("};")
    reg.append(f"const int g_vu1_ncompiled = {len(images)};")
    with open(os.path.join(dst, "vu1_registry.c"), "w") as f:
        f.write("\n".join(reg) + "\n")
    print(f"{len(images)} VU1 image(s) in {dst}")


if __name__ == "__main__":
    main(sys.argv)
