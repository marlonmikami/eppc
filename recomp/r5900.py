"""Decoder for the Emotion Engine's R5900 instruction set.

Covers the MIPS III/IV integer subset the R5900 implements, its 128-bit MMI
extensions, COP0, the single-precision COP1 FPU and COP2 (VU0 macro mode).

decode(word, pc) returns an Insn whose `op` is a lower-case mnemonic
("addiu", "paddw", "vmaddbc", ...) and whose fields are named after the
operand roles (rs, rt, rd, sa, imm, target, fs, ft, fd, ...). Unknown
encodings decode as op "invalid".
"""
from dataclasses import dataclass, field

GPR = ["zero", "at", "v0", "v1", "a0", "a1", "a2", "a3",
       "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
       "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
       "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra"]


def sext16(v):
    return v - 0x10000 if v & 0x8000 else v


@dataclass
class Insn:
    pc: int
    word: int
    op: str
    rs: int = 0
    rt: int = 0
    rd: int = 0
    sa: int = 0
    imm: int = 0          # sign-extended for arithmetic/branches, raw for logical
    target: int = 0       # absolute branch / jump target
    fs: int = 0
    ft: int = 0
    fd: int = 0
    dest: int = 0         # VU xyzw mask, bit 3 = x ... bit 0 = w
    bc: int = 0           # VU broadcast field 0..3 = x,y,z,w
    flags: set = field(default_factory=set)

    # control-flow classification -----------------------------------------
    @property
    def is_branch(self):
        return "branch" in self.flags

    @property
    def is_likely(self):
        return "likely" in self.flags

    @property
    def is_jump(self):
        return "jump" in self.flags

    @property
    def has_delay(self):
        return self.is_branch or self.is_jump

    def __str__(self):
        return disasm(self)


SPECIAL = {
    0: "sll", 2: "srl", 3: "sra", 4: "sllv", 6: "srlv", 7: "srav",
    8: "jr", 9: "jalr", 10: "movz", 11: "movn", 12: "syscall", 13: "break",
    15: "sync", 16: "mfhi", 17: "mthi", 18: "mflo", 19: "mtlo",
    20: "dsllv", 22: "dsrlv", 23: "dsrav", 24: "mult", 25: "multu",
    26: "div", 27: "divu", 32: "add", 33: "addu", 34: "sub", 35: "subu",
    36: "and", 37: "or", 38: "xor", 39: "nor", 40: "mfsa", 41: "mtsa",
    42: "slt", 43: "sltu", 44: "dadd", 45: "daddu", 46: "dsub", 47: "dsubu",
    48: "tge", 49: "tgeu", 50: "tlt", 51: "tltu", 52: "teq", 54: "tne",
    56: "dsll", 58: "dsrl", 59: "dsra", 60: "dsll32", 62: "dsrl32", 63: "dsra32",
}

REGIMM = {
    0: "bltz", 1: "bgez", 2: "bltzl", 3: "bgezl",
    8: "tgei", 9: "tgeiu", 10: "tlti", 11: "tltiu", 12: "teqi", 14: "tnei",
    16: "bltzal", 17: "bgezal", 18: "bltzall", 19: "bgezall",
    24: "mtsab", 25: "mtsah",
}

PRIMARY = {
    2: "j", 3: "jal", 4: "beq", 5: "bne", 6: "blez", 7: "bgtz",
    8: "addi", 9: "addiu", 10: "slti", 11: "sltiu", 12: "andi", 13: "ori",
    14: "xori", 15: "lui", 20: "beql", 21: "bnel", 22: "blezl", 23: "bgtzl",
    24: "daddi", 25: "daddiu", 26: "ldl", 27: "ldr", 30: "lq", 31: "sq",
    32: "lb", 33: "lh", 34: "lwl", 35: "lw", 36: "lbu", 37: "lhu", 38: "lwr",
    39: "lwu", 40: "sb", 41: "sh", 42: "swl", 43: "sw", 44: "sdl", 45: "sdr",
    46: "swr", 47: "cache", 49: "lwc1", 51: "pref", 54: "lqc2", 55: "ld",
    57: "swc1", 62: "sqc2", 63: "sd",
}

MMI = {
    0: "madd", 1: "maddu", 4: "plzcw", 16: "mfhi1", 17: "mthi1", 18: "mflo1",
    19: "mtlo1", 24: "mult1", 25: "multu1", 26: "div1", 27: "divu1",
    32: "madd1", 33: "maddu1", 48: "pmfhl", 49: "pmthl", 52: "psllh",
    54: "psrlh", 55: "psrah", 60: "psllw", 62: "psrlw", 63: "psraw",
}
MMI0 = {
    0: "paddw", 1: "psubw", 2: "pcgtw", 3: "pmaxw", 4: "paddh", 5: "psubh",
    6: "pcgth", 7: "pmaxh", 8: "paddb", 9: "psubb", 10: "pcgtb", 16: "paddsw",
    17: "psubsw", 18: "pextlw", 19: "ppacw", 20: "paddsh", 21: "psubsh",
    22: "pextlh", 23: "ppach", 24: "paddsb", 25: "psubsb", 26: "pextlb",
    27: "ppacb", 30: "pext5", 31: "ppac5",
}
MMI1 = {
    1: "pabsw", 2: "pceqw", 3: "pminw", 4: "padsbh", 5: "pabsh", 6: "pceqh",
    7: "pminh", 10: "pceqb", 16: "padduw", 17: "psubuw", 18: "pextuw",
    20: "padduh", 21: "psubuh", 22: "pextuh", 24: "paddub", 25: "psubub",
    26: "pextub", 27: "qfsrv",
}
MMI2 = {
    0: "pmaddw", 2: "psllvw", 3: "psrlvw", 4: "pmsubw", 8: "pmfhi", 9: "pmflo",
    10: "pinth", 12: "pmultw", 13: "pdivw", 14: "pcpyld", 16: "pmaddh",
    17: "phmadh", 18: "pand", 19: "pxor", 20: "pmsubh", 21: "phmsbh",
    26: "pexeh", 27: "prevh", 28: "pmulth", 29: "pdivbw", 30: "pexew", 31: "prot3w",
}
MMI3 = {
    0: "pmadduw", 3: "psravw", 8: "pmthi", 9: "pmtlo", 10: "pinteh",
    12: "pmultuw", 13: "pdivuw", 14: "pcpyud", 18: "por", 19: "pnor",
    26: "pexch", 27: "pcpyh", 30: "pexcw",
}

FPU_S = {
    0: "add.s", 1: "sub.s", 2: "mul.s", 3: "div.s", 4: "sqrt.s", 5: "abs.s",
    6: "mov.s", 7: "neg.s", 22: "rsqrt.s", 24: "adda.s", 25: "suba.s",
    26: "mula.s", 28: "madd.s", 29: "msub.s", 30: "madda.s", 31: "msuba.s",
    36: "cvt.w.s", 40: "max.s", 41: "min.s", 48: "c.f.s", 50: "c.eq.s",
    52: "c.lt.s", 54: "c.le.s",
}

# VU0 macro mode, funct 0..59 ("special1")
VU_SP1 = {28: "vmulq", 29: "vmaxi", 30: "vmuli", 31: "vminii", 32: "vaddq",
          33: "vmaddq", 34: "vaddi", 35: "vmaddi", 36: "vsubq", 37: "vmsubq",
          38: "vsubi", 39: "vmsubi", 40: "vadd", 41: "vmadd", 42: "vmul",
          43: "vmax", 44: "vsub", 45: "vmsub", 46: "vopmsub", 47: "vmini",
          48: "viadd", 49: "visub", 50: "viaddi", 52: "viand", 53: "vior",
          56: "vcallms", 57: "vcallmsr"}
for _i, _n in enumerate(["vaddbc", "vsubbc", "vmaddbc", "vmsubbc", "vmaxbc", "vminibc", "vmulbc"]):
    for _b in range(4):
        VU_SP1[_i * 4 + _b] = _n
# funct 60..63 ("special2"), index = sa << 2 | funct & 3
VU_SP2 = {16: "vitof0", 17: "vitof4", 18: "vitof12", 19: "vitof15",
          20: "vftoi0", 21: "vftoi4", 22: "vftoi12", 23: "vftoi15",
          28: "vmulaq", 29: "vabs", 30: "vmulai", 31: "vclipw", 32: "vaddaq",
          33: "vmaddaq", 34: "vaddai", 35: "vmaddai", 36: "vsubaq", 37: "vmsubaq",
          38: "vsubai", 39: "vmsubai", 40: "vadda", 41: "vmadda", 42: "vmula",
          44: "vsuba", 45: "vmsuba", 46: "vopmula", 47: "vnop", 48: "vmove",
          49: "vmr32", 52: "vlqi", 53: "vsqi", 54: "vlqd", 55: "vsqd",
          56: "vdiv", 57: "vsqrt", 58: "vrsqrt", 59: "vwaitq", 60: "vmtir",
          61: "vmfir", 62: "vilwr", 63: "viswr", 64: "vrnext", 65: "vrget",
          66: "vrinit", 67: "vrxor"}
for _i, _n in enumerate(["vaddabc", "vsubabc", "vmaddabc", "vmsubabc"]):
    for _b in range(4):
        VU_SP2[_i * 4 + _b] = _n
for _b in range(4):
    VU_SP2[24 + _b] = "vmulabc"

BRANCH_OPS = {"beq", "bne", "blez", "bgtz", "beql", "bnel", "blezl", "bgtzl",
              "bltz", "bgez", "bltzl", "bgezl", "bltzal", "bgezal", "bltzall",
              "bgezall", "bc0f", "bc0t", "bc0fl", "bc0tl", "bc1f", "bc1t",
              "bc1fl", "bc1tl", "bc2f", "bc2t", "bc2fl", "bc2tl"}
JUMP_OPS = {"j", "jal", "jr", "jalr"}


def decode(w, pc):
    op = w >> 26
    rs = (w >> 21) & 31
    rt = (w >> 16) & 31
    rd = (w >> 11) & 31
    sa = (w >> 6) & 31
    fn = w & 63
    i = Insn(pc, w, "invalid", rs=rs, rt=rt, rd=rd, sa=sa)

    if op == 0:
        i.op = SPECIAL.get(fn, "invalid")
        if i.op == "sll" and w == 0:
            i.op = "nop"
    elif op == 1:
        i.op = REGIMM.get(rt, "invalid")
        i.imm = sext16(w & 0xFFFF)
    elif op == 28:
        if fn == 8:
            i.op = MMI0.get(sa, "invalid")
        elif fn == 40:
            i.op = MMI1.get(sa, "invalid")
        elif fn == 9:
            i.op = MMI2.get(sa, "invalid")
        elif fn == 41:
            i.op = MMI3.get(sa, "invalid")
        else:
            i.op = MMI.get(fn, "invalid")
    elif op == 16:
        if rs == 0:
            i.op = "mfc0"
        elif rs == 4:
            i.op = "mtc0"
        elif rs == 8:
            i.op = {0: "bc0f", 1: "bc0t", 2: "bc0fl", 3: "bc0tl"}.get(rt, "invalid")
            i.imm = sext16(w & 0xFFFF)
        elif rs == 16:
            i.op = {1: "tlbr", 2: "tlbwi", 6: "tlbwr", 8: "tlbp", 24: "eret",
                    56: "ei", 57: "di"}.get(fn, "invalid")
    elif op == 17:
        i.fs, i.ft, i.fd = rd, rt, sa
        if rs == 0:
            i.op = "mfc1"
        elif rs == 2:
            i.op = "cfc1"
        elif rs == 4:
            i.op = "mtc1"
        elif rs == 6:
            i.op = "ctc1"
        elif rs == 8:
            i.op = {0: "bc1f", 1: "bc1t", 2: "bc1fl", 3: "bc1tl"}.get(rt, "invalid")
            i.imm = sext16(w & 0xFFFF)
        elif rs == 16:
            i.op = FPU_S.get(fn, "invalid")
        elif rs == 20 and fn == 32:
            i.op = "cvt.s.w"
    elif op == 18:
        i.fs, i.ft, i.fd = rd, rt, sa
        i.dest = (w >> 21) & 15
        i.bc = fn & 3
        if rs & 16:
            if fn < 60:
                i.op = VU_SP1.get(fn, "invalid")
                if i.op in ("vcallms", "vcallmsr"):
                    i.imm = ((w >> 6) & 0x7FFF) * 8
                elif i.op == "viaddi":
                    i.imm = sa - 32 if sa & 16 else sa
            else:
                i.op = VU_SP2.get((sa << 2) | (fn & 3), "invalid")
        else:
            i.op = {1: "qmfc2", 2: "cfc2", 5: "qmtc2", 6: "ctc2"}.get(rs, "invalid")
            if rs == 8:
                i.op = {0: "bc2f", 1: "bc2t", 2: "bc2fl", 3: "bc2tl"}.get(rt, "invalid")
                i.imm = sext16(w & 0xFFFF)
    else:
        i.op = PRIMARY.get(op, "invalid")
        if i.op in ("andi", "ori", "xori", "lui"):
            i.imm = w & 0xFFFF
        elif i.op in ("j", "jal"):
            i.target = ((pc + 4) & 0xF0000000) | ((w & 0x03FFFFFF) << 2)
        else:
            i.imm = sext16(w & 0xFFFF)
        if op in (49, 57, 54, 62):  # lwc1/swc1/lqc2/sqc2: rt names the coprocessor register
            i.ft = rt

    if i.op in BRANCH_OPS:
        i.flags.add("branch")
        i.target = (pc + 4 + (i.imm << 2)) & 0xFFFFFFFF
        if i.op.endswith("l") and i.op not in ("bltzal", "bgezal") or i.op in ("bltzall", "bgezall"):
            i.flags.add("likely")
        if i.op in ("bltzal", "bgezal", "bltzall", "bgezall"):
            i.flags.add("link")
    if i.op in JUMP_OPS:
        i.flags.add("jump")
        if i.op in ("jal", "jalr"):
            i.flags.add("link")
    return i


def _dest(d):
    return "".join(c for c, b in zip("xyzw", (8, 4, 2, 1)) if d & b)


def disasm(i):
    o = i.op
    r = GPR
    if o in ("nop", "sync", "syscall", "break", "eret", "ei", "di", "tlbr",
             "tlbwi", "tlbwr", "tlbp", "vnop", "vwaitq", "invalid"):
        return o if o != "invalid" else f".word 0x{i.word:08x}"
    if o in ("j", "jal"):
        return f"{o} 0x{i.target:08x}"
    if i.is_branch:
        if o.startswith("bc"):
            return f"{o} 0x{i.target:08x}"
        if o in ("beq", "bne", "beql", "bnel"):
            return f"{o} {r[i.rs]}, {r[i.rt]}, 0x{i.target:08x}"
        return f"{o} {r[i.rs]}, 0x{i.target:08x}"
    if o in ("jr", "mthi", "mtlo", "mthi1", "mtlo1", "mtsa", "pmthi", "pmtlo"):
        return f"{o} {r[i.rs]}"
    if o == "jalr":
        return f"jalr {r[i.rd]}, {r[i.rs]}"
    if o in ("mfhi", "mflo", "mfhi1", "mflo1", "mfsa", "pmfhi", "pmflo"):
        return f"{o} {r[i.rd]}"
    if o in PRIMARY.values():
        if o == "lui":
            return f"lui {r[i.rt]}, 0x{i.imm:04x}"
        if o in ("lwc1", "swc1"):
            return f"{o} $f{i.ft}, {i.imm}({r[i.rs]})"
        if o in ("lqc2", "sqc2"):
            return f"{o} $vf{i.ft}, {i.imm}({r[i.rs]})"
        if o in ("cache", "pref"):
            return f"{o} 0x{i.rt:x}, {i.imm}({r[i.rs]})"
        if o in ("andi", "ori", "xori"):
            return f"{o} {r[i.rt]}, {r[i.rs]}, 0x{i.imm:x}"
        if o in ("addi", "addiu", "slti", "sltiu", "daddi", "daddiu"):
            return f"{o} {r[i.rt]}, {r[i.rs]}, {i.imm}"
        return f"{o} {r[i.rt]}, {i.imm}({r[i.rs]})"
    if o in ("sll", "srl", "sra", "dsll", "dsrl", "dsra", "dsll32", "dsrl32", "dsra32"):
        return f"{o} {r[i.rd]}, {r[i.rt]}, {i.sa}"
    if o in ("mfc1", "mtc1", "cfc1", "ctc1"):
        return f"{o} {r[i.rt]}, $f{i.fs}"
    if o.endswith(".s") or o in ("cvt.w.s", "cvt.s.w"):
        return f"{o} $f{i.fd}, $f{i.fs}, $f{i.ft}"
    if o in ("mfc0", "mtc0"):
        return f"{o} {r[i.rt]}, $c{i.rd}"
    if o in ("qmfc2", "qmtc2", "cfc2", "ctc2"):
        return f"{o} {r[i.rt]}, ${'vf' if o[0] == 'q' else 'vi'}{i.fs}"
    if o in ("mtsab", "mtsah") or o in REGIMM.values():
        return f"{o} {r[i.rs]}, {i.imm}"
    if o.startswith("v"):
        d = _dest(i.dest)
        bc = "xyzw"[i.bc] if o.endswith("bc") else ""
        return f"{o}{('.' + bc) if bc else ''}.{d} $vf{i.fd}, $vf{i.fs}, $vf{i.ft}"
    return f"{o} {r[i.rd]}, {r[i.rs]}, {r[i.rt]}"
