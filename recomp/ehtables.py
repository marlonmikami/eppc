"""C++ exception tables of a GCC-built MIPS executable (.eh_frame, .gcc_except_table).

For each function (FDE) that has a language-specific data area (LSDA), the landing
pads: the addresses where the unwinder resumes the function when an exception passes
through one of its calls (a catch, or a cleanup that runs destructors and goes on with
_Unwind_Resume). The recompiler makes each landing pad an entry point and lets the
function be resumed there (docs/CPP_EXCEPTIONS.md).

    python recomp/ehtables.py GAME.ELF            # summary
    python recomp/ehtables.py GAME.ELF <pc> ...   # the FDE and call site of return addresses
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from elf import Elf  # noqa: E402


class EhFunction:
    def __init__(self, start, end, lsda, sites):
        self.start = start
        self.end = end            # exclusive
        self.lsda = lsda
        self.sites = sites        # [(from, to, landing pad or 0, action)]

    @property
    def landing_pads(self):
        return sorted({lp for _, _, lp, _ in self.sites if lp})


class EhTables:
    def __init__(self, elf):
        self.elf = elf
        self.secs = [(s.addr, s.offset, s.size) for s in elf.sections if s.addr and s.size and s.type != 8]   # not .bss
        self.functions = []
        self.starts = set()       # every function the tables describe (exact starts)
        if any(s.name == ".eh_frame" for s in elf.sections):
            self._read()

    # memory of the loaded image -------------------------------------------
    def mem(self, a, n=4):
        for va, off, sz in self.secs:
            if va <= a and a + n <= va + sz:
                return self.elf.data[off + a - va: off + a - va + n]
        raise ValueError(f"address {a:08x} outside the image")

    def u8(self, a):
        return self.mem(a, 1)[0]

    def uleb(self, a):
        r = s = 0
        while True:
            b = self.u8(a)
            a += 1
            r |= (b & 0x7F) << s
            s += 7
            if not b & 0x80:
                return r, a

    def sleb(self, a):
        r = s = 0
        while True:
            b = self.u8(a)
            a += 1
            r |= (b & 0x7F) << s
            s += 7
            if not b & 0x80:
                if b & 0x40:
                    r -= 1 << s
                return r, a

    def enc(self, a, e):
        """a DW_EH_PE-encoded value at a"""
        if e == 0xFF:
            return None, a
        fmt, app, base = e & 0x0F, e & 0x70, a
        if fmt in (0x0, 0x3):
            v = struct.unpack("<I", self.mem(a))[0]
            a += 4
        elif fmt == 0xB:
            v = struct.unpack("<i", self.mem(a))[0]
            a += 4
        elif fmt == 0x1:
            v, a = self.uleb(a)
        elif fmt == 0x9:
            v, a = self.sleb(a)
        elif fmt == 0x2:
            v = struct.unpack("<H", self.mem(a, 2))[0]
            a += 2
        elif fmt == 0xA:
            v = struct.unpack("<h", self.mem(a, 2))[0]
            a += 2
        else:
            raise ValueError(f"pointer encoding {e:#x}")
        if app == 0x10:                       # pc-relative
            v = (v + base) & 0xFFFFFFFF
        if e & 0x80:                          # indirect
            v = struct.unpack("<I", self.mem(v))[0]
        return v, a

    # tables ---------------------------------------------------------------
    def _read(self):
        sec = self.elf.section(".eh_frame")
        a, end = sec.addr, sec.addr + sec.size
        cies = {}
        while a + 4 <= end:
            ln = struct.unpack("<I", self.mem(a))[0]
            if ln == 0:
                break
            cid = struct.unpack("<I", self.mem(a + 4))[0]
            if cid == 0:                      # CIE
                p = a + 9                     # after length, id, version
                aug = b""
                while True:
                    ch = self.u8(p)
                    p += 1
                    if ch == 0:
                        break
                    aug += bytes([ch])
                _, p = self.uleb(p)           # code alignment
                _, p = self.sleb(p)           # data alignment
                p += 1                        # return address register
                info = {"aug": aug, "lsda": 0xFF, "fde": 0}
                if aug.startswith(b"z"):
                    _, p = self.uleb(p)
                    for ch in aug[1:]:
                        if ch == ord("P"):
                            pe = self.u8(p)
                            _, p = self.enc(p + 1, pe)
                        elif ch == ord("L"):
                            info["lsda"] = self.u8(p)
                            p += 1
                        elif ch == ord("R"):
                            info["fde"] = self.u8(p)
                            p += 1
                cies[a] = info
            else:                             # FDE
                cie = cies[a + 4 - cid]
                p = a + 8
                start, p = self.enc(p, cie["fde"])
                rng, p = self.enc(p, cie["fde"] & 0x0F)
                if start:                     # 0: a function the linker dropped
                    self.starts.add(start)
                lsda = None
                if cie["aug"].startswith(b"z"):
                    _, p = self.uleb(p)
                    if cie["lsda"] != 0xFF:
                        lsda, _ = self.enc(p, cie["lsda"])
                if lsda and start:
                    self.functions.append(EhFunction(start, start + rng, lsda, self._sites(start, lsda)))
            a += 4 + ln

    def _sites(self, start, lsda):
        p = lsda
        lpe = self.u8(p)
        p += 1
        lpstart = start
        if lpe != 0xFF:
            lpstart, p = self.enc(p, lpe)
        tte = self.u8(p)
        p += 1
        if tte != 0xFF:
            _, p = self.uleb(p)
        cse = self.u8(p)
        p += 1
        cslen, p = self.uleb(p)
        end = p + cslen
        sites = []
        while p < end:
            cs, p = self.enc(p, cse)
            cl, p = self.enc(p, cse)
            lp, p = self.enc(p, cse)
            act, p = self.uleb(p)
            sites.append((start + cs, start + cs + cl, lpstart + lp if lp else 0, act))
        return sites

    def function_at(self, pc):
        for f in self.functions:
            if f.start <= pc < f.end:
                return f
        return None


def main(argv):
    t = EhTables(Elf(argv[1]))
    pads = sum(len(f.landing_pads) for f in t.functions)
    print(f"{len(t.functions)} functions with exception tables, {pads} landing pads")
    for a in argv[2:]:
        pc = int(a, 16)
        f = t.function_at(pc - 1)
        if not f:
            print(f"{pc:08x}: no exception table")
            continue
        hit = [s for s in f.sites if s[0] <= pc - 1 < s[1]]
        what = (f"landing pad {hit[0][2]:08x}, action {hit[0][3]}" if hit and hit[0][2] else
                "no landing pad" if hit else "not a listed call site")
        print(f"{pc:08x}: function {f.start:08x}-{f.end:08x}: {what}")


if __name__ == "__main__":
    main(sys.argv)
