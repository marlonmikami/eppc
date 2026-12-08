#!/usr/bin/env python3
"""Copy only the shader presets of a list (and everything they need) out of the
libretro slang-shaders collection: a small shaders folder for a release.

    python tools/shader_pack.py <slang-shaders> config/shader_list.txt <out dir>

The list (config/shader_list.txt): "name | preset | area" lines, preset paths
relative to the collection. For each preset it follows, transitively:
  - `#reference "x"` lines (presets built on other presets, Mega Bezel's .params files);
  - every `key = value` whose value is a file next to the preset file (shaderN passes,
    textures, LUTs);
  - `#include "x"` lines in the shader sources (.slang, .inc, .h).
Paths resolve relative to the file that names them, as librashader does. Licence
and readme files (LICENSE*, COPYING*, README*) in the folders of copied files, up
to the collection's root, are copied too (the shaders carry mixed licences).
The list itself is written to <out dir>/list.txt (the settings menu reads it).

Game-neutral. Prints the size per preset (files shared between presets counted once
overall) and the total.
"""
import argparse
import os
import re
import shutil
import sys

TEXT_EXT = {'.slangp', '.params', '.slang', '.inc', '.h', '.glsl', '.hlsl', '.fxh'}
KEY_VALUE = re.compile(r'^\s*([A-Za-z0-9_]+)\s*=\s*"?([^"\r\n#;]*?)"?\s*(?:[#;].*)?$')
REFERENCE = re.compile(r'^\s*#reference\s+"([^"]+)"')
INCLUDE = re.compile(r'^\s*#include\s+"([^"]+)"')


def read_lines(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read().splitlines()


def closure(start):
    """all files one preset needs (absolute, normalised)"""
    seen, todo = set(), [os.path.normpath(start)]
    while todo:
        path = todo.pop()
        if path in seen or not os.path.isfile(path):
            continue
        seen.add(path)
        ext = os.path.splitext(path)[1].lower()
        if ext not in TEXT_EXT:
            continue                                   # a texture: nothing inside
        here = os.path.dirname(path)
        for line in read_lines(path):
            m = REFERENCE.match(line) or INCLUDE.match(line)
            if m:
                todo.append(os.path.normpath(os.path.join(here, m.group(1))))
                continue
            if ext in ('.slangp', '.params'):
                m = KEY_VALUE.match(line)
                if m and m.group(2):
                    cand = os.path.normpath(os.path.join(here, m.group(2).strip()))
                    if os.path.isfile(cand):
                        todo.append(cand)
    return seen


def licence_files(files, root):
    out = set()
    dirs = set()
    for f in files:
        d = os.path.dirname(f)
        while d.startswith(root):
            dirs.add(d)
            if d == root:
                break
            d = os.path.dirname(d)
    for d in dirs:
        for name in os.listdir(d):
            p = os.path.join(d, name)
            if os.path.isfile(p) and re.match(r'(LICEN[CS]E|COPYING|README)', name, re.I):
                out.add(p)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('collection')
    ap.add_argument('list')
    ap.add_argument('out')
    a = ap.parse_args()
    root = os.path.normpath(os.path.abspath(a.collection))
    entries = []
    for line in read_lines(a.list):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        parts = [p.strip() for p in line.split('|')]
        if len(parts) != 3:
            sys.exit(f'bad line in {a.list}: {line}')
        entries.append(parts)
    files = set()
    for name, preset, area in entries:
        p = os.path.join(root, preset)
        if not os.path.isfile(p):
            sys.exit(f'{name}: {preset} not found in {root}')
        need = closure(p)
        outside = [f for f in need if not f.startswith(root + os.sep)]
        if outside:
            sys.exit(f'{name}: needs files outside the collection: {outside[:3]}')
        size = sum(os.path.getsize(f) for f in need)
        print(f'{name:32} {len(need):5} files {size / 1e6:7.1f} MB')
        files |= need
    files |= licence_files(files, root)
    total = 0
    for f in sorted(files):
        dst = os.path.join(a.out, os.path.relpath(f, root))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(f, dst)
        total += os.path.getsize(f)
    shutil.copy2(a.list, os.path.join(a.out, 'list.txt'))
    print(f'{len(files)} files, {total / 1e6:.1f} MB -> {a.out}')


if __name__ == '__main__':
    main()
