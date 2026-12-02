#!/usr/bin/env python3
"""The game's names and numbers, read from runtime/src/game_info.h (the one
place they are defined), for the build and extraction scripts.

    python tools/game_info.py GAME_ELF          # prints SLUS_217.79
    from game_info import info; info()["GAME_ELF_SHA1"]
"""
import os
import re
import sys

HEADER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "runtime", "src", "game_info.h")


def info():
    values = {}
    for line in open(HEADER, encoding="utf-8"):
        m = re.match(r'\s*#define\s+(GAME_\w+)\s+(?:"([^"]*)"|(0x[0-9A-Fa-f]+)u?)', line)
        if m:
            values[m.group(1)] = m.group(2) if m.group(2) is not None else int(m.group(3), 16)
    return values


if __name__ == "__main__":
    v = info()
    if len(sys.argv) > 1:
        x = v[sys.argv[1]]
        print(x if isinstance(x, str) else "%08X" % x)
    else:
        for k, x in v.items():
            print(k, x if isinstance(x, str) else "%08X" % x)
