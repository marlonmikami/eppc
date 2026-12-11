#!/usr/bin/env python3
"""Study an IOP module (.IRX): imports, jump tables, functions with their texts and calls.

    python tools/irx_study.py MODULE.IRX imports
    python tools/irx_study.py MODULE.IRX tables
    python tools/irx_study.py MODULE.IRX dis <from hex> <to hex>
    python tools/irx_study.py MODULE.IRX tree <depth> <function hex> [...]
    python tools/irx_study.py MODULE.IRX refs <address hex>      # code that loads / stores it

Made for the sound driver (EZMIDI.IRX, docs/EZMIDI.md): its RPC dispatcher switches on the
command number, so the jump tables (tables) and the dispatcher (dis) give every command,
and each handler's call tree (tree) names it through the debug texts and library calls of
the functions it reaches. Game-neutral: any IRX (MIPS R3000, relocatable ELF type 0xFF80,
linked at 0). Library calls show as "library#export" (e.g. libsd#5): the export numbers of
Sony's own modules (modhsyn, modsein, ...) are not named here.

The module is game data: read it from the extracted disc (dist/data/MODULES/...), never
commit it. Uses the recompiler's MIPS decoder (recomp/r5900.py).
"""
import bisect
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "recomp"))
from r5900 import decode, disasm  # noqa: E402


class Irx:
    def __init__(self, path):
        d = open(path, "rb").read()
        self.d = d
        shoff, = struct.unpack_from("<I", d, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
        secs = [struct.unpack_from("<IIIIIIIIII", d, shoff + k * shentsize) for k in range(shnum)]
        strtab = secs[shstrndx][4]
        self.sec = {}
        for s in secs:
            name = d[strtab + s[0]:d.index(b"\0", strtab + s[0])].decode()
            self.sec[name] = s      # name, type, flags, addr, offset, size, link, info, align, entsize
        end = max(s[3] + s[5] for s in secs if s[2] & 2)      # SHF_ALLOC
        self.mem = bytearray(end)
        for name, s in self.sec.items():
            if s[2] & 2 and s[1] != 8:                        # allocated, not NOBITS
                self.mem[s[3]:s[3] + s[5]] = d[s[4]:s[4] + s[5]]
        t = self.sec[".text"]
        self.text_end = t[3] + t[5]
        self.imports = self._imports()
        self.starts = [a for a in range(0, self.text_end, 4)
                       if (self.w(a) & 0xFFFF0000) == 0x27BD0000 and (self.w(a) & 0x8000)]   # addiu sp, sp, -n

    def w(self, a):
        return struct.unpack_from("<I", self.mem, a)[0]

    def _imports(self):
        imp, a = {}, 0
        while a < self.text_end:
            if self.w(a) == 0x41E00000 and self.w(a + 4) == 0:            # import table magic
                name = bytes(self.mem[a + 12:a + 20]).split(b"\0")[0].decode()
                b = a + 20
                while b < self.text_end and self.w(b) == 0x03E00008:      # jr ra; addiu zero, zero, n
                    imp[b] = f"{name}#{self.w(b + 4) & 0xFFFF}"
                    b += 8
                a = b
            else:
                a += 4
        return imp

    def cstr(self, v):
        if not (self.text_end <= v < len(self.mem)):
            return None
        e = self.mem.find(b"\0", v)
        s = bytes(self.mem[v:e])
        if e - v >= 3 and all(32 <= c < 127 or c in (10, 27) for c in s):
            return s.decode("latin1").replace("\x1b[m", "").replace("\x1b", "").strip()
        return None

    def func_of(self, a):
        k = bisect.bisect_right(self.starts, a) - 1
        return self.starts[k] if k >= 0 else 0

    def summary(self, f):
        k = bisect.bisect_right(self.starts, f)
        end = self.starts[k] if k < len(self.starts) else self.text_end
        calls, strs, hi = [], [], {}
        for a in range(f, end, 4):
            i = decode(self.w(a), a)
            if i.op in ("jal", "bgezal"):
                t = i.target if i.op == "jal" else a + 4 + (((self.w(a) & 0xFFFF) ^ 0x8000) - 0x8000) * 4
                c = self.imports.get(t, f"f{t:05x}")
                if c not in calls:
                    calls.append(c)
            if i.op == "lui":
                hi[i.rt] = (self.w(a) & 0xFFFF) << 16
            if i.op == "addiu" and i.rs in hi:
                s = self.cstr(hi[i.rs] + (((self.w(a) & 0xFFFF) ^ 0x8000) - 0x8000))
                if s and s not in strs:
                    strs.append(s)
        return calls, strs


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    m, mode = Irx(sys.argv[1]), sys.argv[2]
    if mode == "imports":
        for a, n in sorted(m.imports.items()):
            print(f"{a:05x} {n}")
    elif mode == "tables":
        rel = m.sec.get(".rel.rodata")
        prev = None
        for k in range(0, rel[5] if rel else 0, 8):
            off, info = struct.unpack_from("<II", m.d, rel[4] + k)
            v = m.w(off)
            if v < m.text_end:
                if prev is None or off != prev + 4:
                    print(f"--- table at {off:05x}")
                print(f"{off:05x} -> {v:05x} (in f{m.func_of(v):05x})")
                prev = off
    elif mode == "dis":
        for a in range(int(sys.argv[3], 16), int(sys.argv[4], 16), 4):
            i = decode(m.w(a), a)
            t = ""
            if i.op in ("jal", "bgezal"):
                tg = i.target if i.op == "jal" else a + 4 + (((m.w(a) & 0xFFFF) ^ 0x8000) - 0x8000) * 4
                t = "   ; " + m.imports.get(tg, f"f{tg:05x}")
            print(f"{a:05x}: {m.w(a):08x}  {disasm(i)}{t}")
    elif mode == "tree":
        depth = int(sys.argv[3])

        def show(f, lv, seen):
            calls, strs = m.summary(f)
            lib = [c for c in calls if "#" in c]
            print("  " * lv + f"f{f:05x}" + (f"  texts={strs[:4]}" if strs else "") + (f"  calls={','.join(lib)}" if lib else ""))
            if lv < depth and f not in seen:
                seen.add(f)
                for c in calls:
                    if c.startswith("f"):
                        show(int(c[1:], 16), lv + 1, seen)
        for h in sys.argv[4:]:
            print("=== " + h)
            show(int(h, 16), 0, set())
    elif mode == "refs":
        target = int(sys.argv[3], 16)
        for a in range(0, m.text_end, 4):
            if (m.w(a) >> 26) == 0xF:                                      # lui
                rt, hi = (m.w(a) >> 16) & 31, (m.w(a) & 0xFFFF) << 16
                for b in range(a + 4, min(a + 28, m.text_end), 4):
                    v = m.w(b)
                    if (v >> 21) & 31 == rt and (v >> 26) in (0x09, 0x20, 0x21, 0x23, 0x24, 0x25, 0x28, 0x29, 0x2B):
                        if hi + (((v & 0xFFFF) ^ 0x8000) - 0x8000) == target:
                            print(f"{b:05x} in f{m.func_of(b):05x}: {disasm(decode(v, b))}")
                        break
    else:
        print(__doc__)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
