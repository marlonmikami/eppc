"""Disassemble VU micro code (VU0/VU1): pairs of upper and lower instructions.

    python tools/vudis.py code.bin [start_hex [count]]

start is a byte address in micro memory (as MSCAL imm*8), count is pairs.
The game's VU1 code can be dumped with EP_VU1_DUMP=1 plus EP_GS_DEBUG_FRAME=N
(vu1_code.bin, vu1_data.bin at the frame's first XGKICK).
"""
import struct
import sys

BC = "xyzw"


def dest(w):
    d = (w >> 21) & 15
    return "".join(c for i, c in enumerate("xyzw") if d & (8 >> i))


def upper(w):
    fd, fs, ft = (w >> 6) & 31, (w >> 11) & 31, (w >> 16) & 31
    d = dest(w)
    op = w & 0x3F
    flags = ("[I]" if w & 0x80000000 else "") + ("[E]" if w & 0x40000000 else "") + \
            ("[M]" if w & 0x20000000 else "") + ("[D]" if w & 0x10000000 else "") + \
            ("[T]" if w & 0x08000000 else "")
    if op < 0x3C:
        names = {0x00: "add", 0x04: "sub", 0x08: "madd", 0x0C: "msub", 0x10: "max", 0x14: "mini", 0x18: "mul"}
        if op < 0x1C:
            base = names[op & ~3]
            s = f"{base}{BC[op & 3]}.{d} vf{fd}, vf{fs}, vf{ft}{BC[op & 3]}"
        else:
            t = {0x1C: ("mulq", "q"), 0x1D: ("maxi", "i"), 0x1E: ("muli", "i"), 0x1F: ("minii", "i"),
                 0x20: ("addq", "q"), 0x21: ("maddq", "q"), 0x22: ("addi", "i"), 0x23: ("maddi", "i"),
                 0x24: ("subq", "q"), 0x25: ("msubq", "q"), 0x26: ("subi", "i"), 0x27: ("msubi", "i")}
            if op in t:
                s = f"{t[op][0]}.{d} vf{fd}, vf{fs}, {t[op][1]}"
            else:
                n = {0x28: "add", 0x29: "madd", 0x2A: "mul", 0x2B: "max", 0x2C: "sub", 0x2D: "msub",
                     0x2E: "opmsub", 0x2F: "mini"}.get(op, f"?up{op:02x}")
                s = f"{n}.{d} vf{fd}, vf{fs}, vf{ft}"
        return s + flags
    op = (w & 3) | (((w >> 6) & 31) << 2)
    if op < 0x10:
        base = {0: "adda", 4: "suba", 8: "madda", 12: "msuba"}[op & ~3]
        s = f"{base}{BC[op & 3]}.{d} acc, vf{fs}, vf{ft}{BC[op & 3]}"
    elif op < 0x18:
        n = ["itof0", "itof4", "itof12", "itof15", "ftoi0", "ftoi4", "ftoi12", "ftoi15"][op - 0x10]
        s = f"{n}.{d} vf{ft}, vf{fs}"
    elif op < 0x1C:
        s = f"mula{BC[op & 3]}.{d} acc, vf{fs}, vf{ft}{BC[op & 3]}"
    else:
        t = {0x1C: "mulaq.{d} acc, vf{fs}, q", 0x1D: "abs.{d} vf{ft}, vf{fs}", 0x1E: "mulai.{d} acc, vf{fs}, i",
             0x1F: "clipw.xyz vf{fs}, vf{ft}w", 0x20: "addaq.{d} acc, vf{fs}, q", 0x21: "maddaq.{d} acc, vf{fs}, q",
             0x22: "addai.{d} acc, vf{fs}, i", 0x23: "maddai.{d} acc, vf{fs}, i", 0x24: "subaq.{d} acc, vf{fs}, q",
             0x25: "msubaq.{d} acc, vf{fs}, q", 0x26: "subai.{d} acc, vf{fs}, i", 0x27: "msubai.{d} acc, vf{fs}, i",
             0x28: "adda.{d} acc, vf{fs}, vf{ft}", 0x29: "madda.{d} acc, vf{fs}, vf{ft}",
             0x2A: "mula.{d} acc, vf{fs}, vf{ft}", 0x2C: "suba.{d} acc, vf{fs}, vf{ft}",
             0x2D: "msuba.{d} acc, vf{fs}, vf{ft}", 0x2E: "opmula.xyz acc, vf{fs}, vf{ft}", 0x2F: "nop"}
        s = t.get(op, f"?up2_{op:02x}").format(d=d, fs=fs, ft=ft)
    return s + flags


def imm11(w):
    v = w & 0x7FF
    return v - 0x800 if v & 0x400 else v


def lower(w, pc):
    op = w >> 25
    d = dest(w)
    it, is_, id_ = (w >> 16) & 31, (w >> 11) & 31, (w >> 6) & 31
    fsf, ftf = (w >> 21) & 3, (w >> 23) & 3
    tgt = lambda: f"0x{(pc + 1 + imm11(w)) * 8:04x}"
    if op == 0x40:
        o6 = w & 0x3F
        if o6 < 0x3C:
            return {0x30: f"iadd vi{id_}, vi{is_}, vi{it}", 0x31: f"isub vi{id_}, vi{is_}, vi{it}",
                    0x32: f"iaddi vi{it}, vi{is_}, {((w >> 6) & 31) - (32 if (w >> 10) & 1 else 0)}",
                    0x34: f"iand vi{id_}, vi{is_}, vi{it}", 0x35: f"ior vi{id_}, vi{is_}, vi{it}"}.get(o6, f"?lo{o6:02x}")
        o = (w & 3) | (((w >> 6) & 31) << 2)
        t = {0x30: f"move.{d} vf{it}, vf{is_}", 0x31: f"mr32.{d} vf{it}, vf{is_}",
             0x34: f"lqi.{d} vf{it}, (vi{is_}++)", 0x35: f"sqi.{d} vf{is_}, (vi{it}++)",
             0x36: f"lqd.{d} vf{it}, (--vi{is_})", 0x37: f"sqd.{d} vf{is_}, (--vi{it})",
             0x38: f"div q, vf{is_}{BC[fsf]}, vf{it}{BC[ftf]}", 0x39: f"sqrt q, vf{it}{BC[ftf]}",
             0x3A: f"rsqrt q, vf{is_}{BC[fsf]}, vf{it}{BC[ftf]}", 0x3B: "waitq",
             0x3C: f"mtir vi{it}, vf{is_}{BC[fsf]}", 0x3D: f"mfir.{d} vf{it}, vi{is_}",
             0x3E: f"ilwr.{d} vi{it}, (vi{is_})", 0x3F: f"iswr.{d} vi{it}, (vi{is_})",
             0x40: f"rnext.{d} vf{it}, r", 0x41: f"rget.{d} vf{it}, r", 0x42: f"rinit r, vf{is_}{BC[fsf]}",
             0x43: f"rxor r, vf{is_}{BC[fsf]}", 0x64: f"mfp.{d} vf{it}, p", 0x68: f"xtop vi{it}",
             0x69: f"xitop vi{it}", 0x6C: f"xgkick vi{is_}", 0x70: f"esadd p, vf{is_}", 0x71: f"ersadd p, vf{is_}",
             0x72: f"eleng p, vf{is_}", 0x73: f"erleng p, vf{is_}", 0x74: f"eatanxy p, vf{is_}",
             0x75: f"eatanxz p, vf{is_}", 0x76: f"esum p, vf{is_}", 0x78: f"esqrt p, vf{is_}{BC[fsf]}",
             0x79: f"ersqrt p, vf{is_}{BC[fsf]}", 0x7A: f"ercpr p, vf{is_}{BC[fsf]}", 0x7B: "waitp",
             0x7C: f"esin p, vf{is_}{BC[fsf]}", 0x7D: f"eatan p, vf{is_}{BC[fsf]}", 0x7E: f"eexp p, vf{is_}{BC[fsf]}"}
        return t.get(o, f"?lo2_{o:02x}")
    imm15 = ((w >> 10) & 0x7800) | (w & 0x7FF)
    imm12 = ((w >> 10) & 0x800) | (w & 0x7FF)
    t = {0x00: f"lq.{d} vf{it}, {imm11(w)}(vi{is_})", 0x01: f"sq.{d} vf{is_}, {imm11(w)}(vi{it})",
         0x04: f"ilw.{d} vi{it}, {imm11(w)}(vi{is_})", 0x05: f"isw.{d} vi{it}, {imm11(w)}(vi{is_})",
         0x08: f"iaddiu vi{it}, vi{is_}, 0x{imm15:x}", 0x09: f"isubiu vi{it}, vi{is_}, 0x{imm15:x}",
         0x10: f"fceq vi1, 0x{w & 0xFFFFFF:x}", 0x11: f"fcset 0x{w & 0xFFFFFF:x}",
         0x12: f"fcand vi1, 0x{w & 0xFFFFFF:x}", 0x13: f"fcor vi1, 0x{w & 0xFFFFFF:x}",
         0x14: f"fseq vi{it}, 0x{imm12:x}", 0x15: f"fsset 0x{imm12:x}", 0x16: f"fsand vi{it}, 0x{imm12:x}",
         0x17: f"fsor vi{it}, 0x{imm12:x}", 0x18: f"fmeq vi{it}, vi{is_}", 0x1A: f"fmand vi{it}, vi{is_}",
         0x1B: f"fmor vi{it}, vi{is_}", 0x1C: f"fcget vi{it}", 0x20: f"b {tgt()}", 0x21: f"bal vi{it}, {tgt()}",
         0x24: f"jr vi{is_}", 0x25: f"jalr vi{it}, vi{is_}", 0x28: f"ibeq vi{it}, vi{is_}, {tgt()}",
         0x29: f"ibne vi{it}, vi{is_}, {tgt()}", 0x2C: f"ibltz vi{is_}, {tgt()}", 0x2D: f"ibgtz vi{is_}, {tgt()}",
         0x2E: f"iblez vi{is_}, {tgt()}", 0x2F: f"ibgez vi{is_}, {tgt()}"}
    return t.get(op, f"?lo7_{op:02x}")


def main():
    code = open(sys.argv[1], "rb").read()
    start = int(sys.argv[2], 16) // 8 if len(sys.argv) > 2 else 0
    count = int(sys.argv[3]) if len(sys.argv) > 3 else len(code) // 8 - start
    for pc in range(start, min(start + count, len(code) // 8)):
        lo, hi = struct.unpack_from("<II", code, pc * 8)
        lo_s = f"loi 0x{lo:08x} ({struct.unpack('<f', struct.pack('<I', lo))[0]:g})" if hi & 0x80000000 else lower(lo, pc)
        print(f"{pc * 8:04x}: {upper(hi):40s} {lo_s}")


if __name__ == "__main__":
    main()
