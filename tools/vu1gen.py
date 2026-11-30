#!/usr/bin/env python3
"""Recompile VU1 micro memory images to C.

    python tools/vu1gen.py <images dir> [generated/vu1]

The game saves every micro memory image it runs that has no recompiled
version (16 KB, named <hash>.bin, in vu1_images next to the program, or
EP_VU1_CAPTURE). For each image this writes generated/vu1/vu1_<hash>.c:
one function whose labels are the 2048 instruction pairs, each calling
vu1_step() (runtime/src/gs/vu1_core.h) with the pair's words as constants.
The compiler folds the decoding away; the semantics are the interpreter's
by construction. Jumps (branches, JR) go through a label table.

It also writes vu1_registry.c, the list the runtime looks images up in.
The output is derived from the game's code: it stays in generated/, which
is never committed. Rebuild afterwards (tools/build.sh).
"""
import os
import struct
import sys


def gen_image(code: bytes, name: str) -> str:
    out = [
        "/* Recompiled VU1 micro memory image (tools/vu1gen.py). Derived from the",
        " * game's code: never commit. */",
        '#include "vu1_core.h"',
        "",
        f"int {name}(uint32_t addr) {{",
        "    static void *const L[2048] = {",
    ]
    labels = [f"&&P{pc:03x}" for pc in range(2048)]
    for k in range(0, 2048, 8):
        out.append("        " + ", ".join(labels[k:k + 8]) + ",")
    out += [
        "    };",
        "    Vu1Run st = VU1RUN_INIT;",
        "    uint32_t budget = 4000000;",
        "    int n;",
        "    goto *L[(addr / 8) & 0x7FF];",
    ]
    for pc in range(2048):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        nxt = (pc + 1) & 0x7FF
        out.append(f"P{pc:03x}: n = vu1_step(&st, {pc}u, 0x{lo:08x}u, 0x{hi:08x}u); if (n != {nxt}) goto J;")
    out += [
        "    goto P000;",
        "J:  if (n < 0) return 1;",
        "    if (--budget == 0) return 0;",
        "    goto *L[n];",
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
        if not os.path.exists(path):
            with open(path, "w") as f:
                f.write(gen_image(code, name))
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
