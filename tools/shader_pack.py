#!/usr/bin/env python3
"""Copy only the shader presets of a list (and everything they need) out of the
libretro slang-shaders collection: a small shaders folder for a release.

    python tools/shader_pack.py <slang-shaders> config/shader_list.txt <out dir> [--overlay config/shaders]

The list (config/shader_list.txt): "name | preset" lines, preset paths relative to
the collection. --overlay: a folder laid over the collection (our own presets and
passes, config/shaders): a path is looked up there first, then in the collection, so
our presets can #reference the collection's ("../crt/crt-royale.slangp"). For each
preset it follows, transitively:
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


def closure(start, roots):
    """all files one preset needs: {path relative to the roots: absolute file}. A
    relative path is looked up in each root in turn (the overlay first)."""
    def find(rel):
        for r in roots:
            f = os.path.join(r, rel)
            if os.path.isfile(f):
                return f
        return None
    seen, todo = {}, [os.path.normpath(start)]
    while todo:
        rel = todo.pop()
        if rel in seen or rel.startswith('..'):
            continue
        path = find(rel)
        if not path:
            continue
        seen[rel] = path
        ext = os.path.splitext(rel)[1].lower()
        if ext not in TEXT_EXT:
            continue                                   # a texture: nothing inside
        here = os.path.dirname(rel)
        for line in read_lines(path):
            m = REFERENCE.match(line) or INCLUDE.match(line)
            if m:
                todo.append(os.path.normpath(os.path.join(here, m.group(1))))
                continue
            if ext in ('.slangp', '.params'):
                m = KEY_VALUE.match(line)
                if m and m.group(2):
                    cand = os.path.normpath(os.path.join(here, m.group(2).strip()))
                    if find(cand):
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
    ap.add_argument('--overlay', help='a folder laid over the collection (our presets)')
    a = ap.parse_args()
    root = os.path.normpath(os.path.abspath(a.collection))
    roots = ([os.path.normpath(os.path.abspath(a.overlay))] if a.overlay else []) + [root]
    entries = []
    for line in read_lines(a.list):
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        parts = [p.strip() for p in line.split('|')]
        if len(parts) != 2:
            sys.exit(f'bad line in {a.list}: {line}')
        entries.append(parts)
    files = {}
    for name, preset in entries:
        need = closure(preset, roots)
        if os.path.normpath(preset) not in need:
            sys.exit(f'{name}: {preset} not found in {roots}')
        size = sum(os.path.getsize(f) for f in need.values())
        print(f'{name:38} {len(need):5} files {size / 1e6:7.1f} MB')
        files.update(need)
    for f in licence_files([f for f in files.values() if f.startswith(root + os.sep)], root):
        files[os.path.relpath(f, root)] = f
    total = 0
    for rel, f in sorted(files.items()):
        dst = os.path.join(a.out, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(f, dst)
        total += os.path.getsize(f)
    shutil.copy2(a.list, os.path.join(a.out, 'list.txt'))
    print(f'{len(files)} files, {total / 1e6:.1f} MB -> {a.out}')

if __name__ == '__main__':
    main()
