#!/usr/bin/env python3
"""Cut a slang shader pass down to what one preset uses.

Mega Bezel's passes read hundreds of parameters at run time, so the compiler has to keep the
code of every feature, used or not: about 14 s for the TV frame of our CRT presets
(docs/SHADERS.md, "A TV frame for our CRT shaders"). Here the parameters become constants, at
the values the preset gives them, and the compiler drops the rest by itself.

    python tools/freeze_shader.py <preset.slangp> <pass.slang> <out.slang> [options]

    --set NAME=VALUE       a value other than the preset's (a layer without a picture: its opacity 0)
    --keep NAME            stays a parameter (a slider in the settings menu); may be repeated
    --texture OLD=NEW      a picture that never shows (its layer is off): read NEW, one the pass has anyway
    --replace "OLD=>NEW"   a text in the flattened source, e.g. the size of a picture never there

The output is one file: the includes in place, the constants, only the uniforms still read, no
comments but the authors' and licence notices. What each pass computes is unchanged, so its picture is too.
"""
import argparse
import os
import re


def flatten(path):
    out = []
    for line in open(path, encoding="utf-8", errors="replace").read().replace("\r\n", "\n").split("\n"):
        m = re.match(r'\s*#include\s+"([^"]+)"', line)
        if m:
            out.append(flatten(os.path.normpath(os.path.join(os.path.dirname(path), m.group(1)))))
        else:
            out.append(line)
    return "\n".join(out)


def preset_values(path, seen=()):
    """name -> value of a .slangp, its #reference files first (later lines win)."""
    vals = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        m = re.match(r'\s*#reference\s+"([^"]+)"', line)
        if m:
            vals.update(preset_values(os.path.normpath(os.path.join(os.path.dirname(path), m.group(1)))))
        m = re.match(r'\s*([A-Za-z_]\w*)\s*=\s*"?(-?[0-9]*\.?[0-9]+)"?\s*(?:[#/].*)?$', line)
        if m:
            vals[m.group(1)] = float(m.group(2))
    return vals


def lit(v):
    s = "%.9g" % v
    return s if any(c in s for c in ".e") else s + ".0"


def alias_texture(src, old, new):
    """a picture never shown: its sampler leaves, NEW is read instead"""
    m = re.search(r"(?m)^[ \t]*layout\([^)]*\)\s*uniform\s+sampler2D\s+%s\s*;.*\n" % old, src)
    if not m:
        raise SystemExit("--texture: not in the source: " + old)
    # only below its declaration, and not a function's own parameter of that name
    return src[:m.start()] + re.sub(r"(?<!sampler2D )\b%s\b" % old, new, src[m.end():])


def freeze(src, values, keep, replaces):
    # both kinds in one go: a // line may hold a /*
    src = re.sub(r"//[^\n]*|/\*.*?\*/", " ", src, flags=re.S)
    params = {}
    for m in re.finditer(r'(?m)^\s*#pragma\s+parameter\s+(\w+)\s+"[^"]*"\s+(\S+)', src):
        params.setdefault(m.group(1), float(m.group(2)))
    frozen = {n: values.get(n, d) for n, d in params.items() if n not in keep}
    src = re.sub(r'(?m)^\s*#pragma\s+parameter\s+(\w+).*\n?', lambda m: "" if m.group(1) in frozen else m.group(0), src)
    for blk in ("global", "params"):
        src = re.sub(r"\b%s\.(\w+)" % blk, lambda m: "(" + lit(frozen[m.group(1)]) + ")" if m.group(1) in frozen else m.group(0), src)
    for old, new in replaces:
        if old not in src:
            raise SystemExit("--replace: not in the source: " + old)
        src = src.replace(old, new)

    # file-scope floats never written again, from constants only: const
    depth, lines, decl = 0, src.split("\n"), {}
    for i, line in enumerate(lines):
        if depth == 0:
            m = re.match(r"\s*(?:const\s+)?float\s+(\w+)\s*=\s*([^;]+);\s*$", line)
            if m:
                decl.setdefault(m.group(1), []).append((i, m.group(2)))
        depth += line.count("{") - line.count("}")
    const = set()
    for name, ds in decl.items():
        writes = len(re.findall(r"\b%s\s*(?:[-+*/]=|=(?!=))" % name, src))
        ids = set(re.findall(r"[A-Za-z_]\w*", re.sub(r"\b[0-9.]+(?:[eE][-+]?\d+)?f?\b", "", ds[0][1])))
        if len(ds) == 1 and writes == 1 and ids <= const:
            const.add(name)
            i = ds[0][0]
            lines[i] = "const float %s = %s;" % (name, ds[0][1].strip())
    src = "\n".join(lines)

    # uniforms nobody reads any more
    def block(m):
        body, left = [], ""
        for line in m.group(2).split("\n"):
            if line.strip().startswith("#"):        # an #ifdef around some of them
                body.append(line.strip())
                continue
            left += " " + line
            *ds, left = left.split(";")
            for d in ds:
                n = re.search(r"(\w+)\s*$", d)
                if n and re.search(r"\b%s\.%s\b" % (m.group(3), n.group(1)), src):
                    body.append("\t" + " ".join(d.split()) + ";")
        return m.group(1) + "{\n" + "\n".join(body) + "\n} " + m.group(3) + ";" if body else ""
    src = re.sub(r"(layout\([^)]*\)\s*uniform\s+\w+\s*)\{([^}]*)\}\s*(\w+)\s*;", block, src)
    src = re.sub(r"[ \t]+\n", "\n", src)
    return re.sub(r"\n{3,}", "\n\n", src), len(frozen), len(const)


HEADER = """#version 450
// Made by tools/freeze_shader.py from {name} (libretro slang-shaders, Mega Bezel): most parameters as
// constants (docs/SHADERS.md, "Trimmed presets"). Do not edit: run tools/make_presets.py again.
// The notices of the files it was made from:
{notices}
"""


def notices(src):
    """the comments naming an author or a licence, each once: they must stay with the code"""
    out = []
    for m in re.finditer(r"/\*.*?\*/|(?:^[ \t]*//[^\n]*\n)+", src, re.S | re.M):
        c = "\n".join(line.rstrip() for line in m.group(0).strip().split("\n"))
        if re.search(r"copyright|\(c\)|licen[cs]e|public domain|permission|\bauthor|\bby\s+[A-Z]", c, re.I) and c not in out:
            out.append(c)
    return "\n\n".join(out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("preset")
    ap.add_argument("shader")
    ap.add_argument("out")
    ap.add_argument("--set", action="append", default=[])
    ap.add_argument("--keep", action="append", default=[])
    ap.add_argument("--replace", action="append", default=[])
    ap.add_argument("--texture", action="append", default=[])
    a = ap.parse_args()
    values = preset_values(a.preset)
    for s in a.set:
        n, v = s.split("=")
        values[n] = float(v)
    src = flatten(a.shader)
    src = re.sub(r"(?m)^\s*#version.*\n?", "", src)
    notes = notices(src)
    for t in a.texture:
        old, new = t.split("=")
        src = alias_texture(src, old, new)
    src, nf, nc = freeze(src, values, set(a.keep), [tuple(r.split("=>")) for r in a.replace])
    with open(a.out, "w", encoding="ascii", errors="replace", newline="\n") as f:
        f.write(HEADER.format(name=os.path.basename(a.shader), notices=notes) + src.strip() + "\n")
    print("%s: %d parameters frozen (%d constants), %d lines" % (os.path.basename(a.out), nf, nc, src.count("\n") + 1))


if __name__ == "__main__":
    main()
