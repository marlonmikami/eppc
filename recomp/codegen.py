#!/usr/bin/env python3
"""Translate the game's EE code into C.

Each function the analysis found becomes `void f_XXXXXXXX(Cpu *c)`; the
generated files go to generated/ (never committed: they are derived from the
user's executable).

Control flow:
  - branches inside a function are gotos; the delay slot runs after the
    condition is evaluated and before the jump (likely branches run it only
    when taken);
  - jal is a C call, jalr goes through the runtime's dispatch (call_addr);
  - jr ra returns; jr through a switch table is a C switch of gotos;
  - a jump or branch out of the function is a tail call;
  - backward branches tick the preemption budget.

Code patches (--patches FILE, e.g. config/code_patches.txt): named sets of
instruction replacements and data words, switched on and off by the runtime
while the game runs. A patched instruction becomes
`if (g_code_patch[set]) { replacement } else { original }`; the data words go
into a table (code_patches.c) the runtime writes and restores. The file
format is described in its header. Game-neutral.

usage: python recomp/codegen.py build/disc/SLUS_217.79 [out=generated] [per_file=60] [--patches FILE]
"""
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from ehtables import EhTables  # noqa: E402
from program import Program  # noqa: E402
from r5900 import disasm  # noqa: E402


class Unsupported(Exception):
    pass


def R(n):
    return "0ull" if n == 0 else f"c->r[{n}].ud[0]"


def RS(n):
    return "0ll" if n == 0 else f"c->r[{n}].sd[0]"


def W(n):
    return "0u" if n == 0 else f"c->r[{n}].uw[0]"


def WS(n):
    return "0" if n == 0 else f"c->r[{n}].sw[0]"


def Q(n):
    return "U(0, 0)" if n == 0 else f"c->r[{n}]"


def set64(n, e):
    return f"c->r[{n}].ud[0] = {e};" if n else f"(void)({e});"


def set32(n, e):
    return f"c->r[{n}].sd[0] = (int32_t)(uint32_t)({e});" if n else f"(void)({e});"


def set128(n, e):
    return f"c->r[{n}] = {e};" if n else f"(void)({e});"


def ea(i):
    return f"(uint32_t)({W(i.rs)} + {i.imm}u)" if i.imm >= 0 else f"(uint32_t)({W(i.rs)} - {-i.imm}u)"


def F(n):
    return f"c->f[{n}].f"


VU_KIND = {"": 0, "bc": 1, "q": 2, "i": 3}
VU_ARITH = {"add": "VOP_ADD", "sub": "VOP_SUB", "mul": "VOP_MUL", "madd": "VOP_MADD",
            "msub": "VOP_MSUB", "max": "VOP_MAX", "mini": "VOP_MIN"}


def vu_arith(i):
    o = i.op[1:]
    for suffix in ("bc", "q", "i", ""):
        if suffix and not o.endswith(suffix):
            continue
        base = o[: len(o) - len(suffix)] if suffix else o
        toacc = 0
        if base.endswith("a") and base[:-1] in VU_ARITH:
            base, toacc = base[:-1], 1
        if base in VU_ARITH:
            if o == "minii":       # vminii is "mini" + "i"
                base, suffix = "mini", "i"
            return (f"vu_arith(c, {VU_ARITH[base]}, {VU_KIND[suffix]}, {toacc}, {i.dest}, "
                    f"{i.fd}, {i.fs}, {i.ft}, {i.bc});")
    return None


# pc -> (set index, replacement C), from --patches
PATCHES = {}


def emit(i):
    code = emit_insn(i)
    p = PATCHES.get(i.pc)
    if p is None:
        return code
    return f"if (g_code_patch[{p[0]}]) {{ {p[1]} }} else {{ {code} }}"


def emit_insn(i):  # noqa: C901 (a flat table is the clearest form)
    o, rs, rt, rd, sa, imm = i.op, i.rs, i.rt, i.rd, i.sa, i.imm
    # ---- integer ----
    if o == "nop" or o in ("sync", "cache", "pref"):
        return ""
    if o in ("addiu", "addi"):
        return set32(rt, f"{W(rs)} + (uint32_t){imm}")
    if o in ("daddiu", "daddi"):
        return set64(rt, f"{R(rs)} + (uint64_t){imm}ll")
    if o in ("addu", "add"):
        return set32(rd, f"{W(rs)} + {W(rt)}")
    if o in ("subu", "sub"):
        return set32(rd, f"{W(rs)} - {W(rt)}")
    if o in ("daddu", "dadd"):
        return set64(rd, f"{R(rs)} + {R(rt)}")
    if o in ("dsubu", "dsub"):
        return set64(rd, f"{R(rs)} - {R(rt)}")
    if o == "and":
        return set64(rd, f"{R(rs)} & {R(rt)}")
    if o == "or":
        return set64(rd, f"{R(rs)} | {R(rt)}")
    if o == "xor":
        return set64(rd, f"{R(rs)} ^ {R(rt)}")
    if o == "nor":
        return set64(rd, f"~({R(rs)} | {R(rt)})")
    if o == "andi":
        return set64(rt, f"{R(rs)} & 0x{imm:x}ull")
    if o == "ori":
        return set64(rt, f"{R(rs)} | 0x{imm:x}ull")
    if o == "xori":
        return set64(rt, f"{R(rs)} ^ 0x{imm:x}ull")
    if o == "lui":
        return set64(rt, f"SE32(0x{imm << 16:x}u)")
    if o == "slt":
        return set64(rd, f"({RS(rs)} < {RS(rt)})")
    if o == "sltu":
        return set64(rd, f"({R(rs)} < {R(rt)})")
    if o == "slti":
        return set64(rt, f"({RS(rs)} < {imm}ll)")
    if o == "sltiu":
        return set64(rt, f"({R(rs)} < (uint64_t){imm}ll)")
    if o == "sll":
        return set32(rd, f"{W(rt)} << {sa}")
    if o == "srl":
        return set32(rd, f"{W(rt)} >> {sa}")
    if o == "sra":
        return set32(rd, f"(uint32_t)({WS(rt)} >> {sa})")
    if o == "sllv":
        return set32(rd, f"{W(rt)} << ({W(rs)} & 31)")
    if o == "srlv":
        return set32(rd, f"{W(rt)} >> ({W(rs)} & 31)")
    if o == "srav":
        return set32(rd, f"(uint32_t)({WS(rt)} >> ({W(rs)} & 31))")
    if o == "dsll":
        return set64(rd, f"{R(rt)} << {sa}")
    if o == "dsrl":
        return set64(rd, f"{R(rt)} >> {sa}")
    if o == "dsra":
        return set64(rd, f"(uint64_t)({RS(rt)} >> {sa})")
    if o == "dsll32":
        return set64(rd, f"{R(rt)} << {sa + 32}")
    if o == "dsrl32":
        return set64(rd, f"{R(rt)} >> {sa + 32}")
    if o == "dsra32":
        return set64(rd, f"(uint64_t)({RS(rt)} >> {sa + 32})")
    if o == "dsllv":
        return set64(rd, f"{R(rt)} << ({W(rs)} & 63)")
    if o == "dsrlv":
        return set64(rd, f"{R(rt)} >> ({W(rs)} & 63)")
    if o == "dsrav":
        return set64(rd, f"(uint64_t)({RS(rt)} >> ({W(rs)} & 63))")
    if o == "movz":
        return f"if ({R(rt)} == 0) {set64(rd, R(rs))}" if rd else ""
    if o == "movn":
        return f"if ({R(rt)} != 0) {set64(rd, R(rs))}" if rd else ""
    if o in ("mult", "mult1"):
        return f"op_mult(c, {int(o == 'mult1')}, {WS(rs)}, {WS(rt)}, {rd});"
    if o in ("multu", "multu1"):
        return f"op_multu(c, {int(o == 'multu1')}, {W(rs)}, {W(rt)}, {rd});"
    if o in ("madd", "madd1"):
        return f"op_madd(c, {int(o == 'madd1')}, {WS(rs)}, {WS(rt)}, {rd});"
    if o in ("maddu", "maddu1"):
        return f"op_maddu(c, {int(o == 'maddu1')}, {W(rs)}, {W(rt)}, {rd});"
    if o in ("div", "div1"):
        return f"op_div(c, {int(o == 'div1')}, {WS(rs)}, {WS(rt)});"
    if o in ("divu", "divu1"):
        return f"op_divu(c, {int(o == 'divu1')}, {W(rs)}, {W(rt)});"
    if o in ("mfhi", "mflo", "mfhi1", "mflo1"):
        p = 1 if o.endswith("1") else 0
        return set64(rd, f"c->{o[2:4]}.ud[{p}]")
    if o in ("mthi", "mtlo", "mthi1", "mtlo1"):
        p = 1 if o.endswith("1") else 0
        return f"c->{o[2:4]}.ud[{p}] = {R(rs)};"
    if o == "mfsa":
        return set64(rd, "c->sa")
    if o == "mtsa":
        return f"c->sa = {W(rs)} & 15;"
    if o == "mtsab":
        return f"c->sa = ({W(rs)} ^ {imm & 15}u) & 15;"
    if o == "mtsah":
        return f"c->sa = ((({W(rs)} ^ {imm & 7}u) & 7) * 2);"
    # ---- memory ----
    a = ea(i) if o in ("lb", "lbu", "lh", "lhu", "lw", "lwu", "ld", "lq", "lwl", "lwr", "ldl",
                       "ldr", "sb", "sh", "sw", "sd", "sq", "swl", "swr", "sdl", "sdr",
                       "lwc1", "swc1", "lqc2", "sqc2") else None
    if o == "lb":
        return set64(rt, f"(uint64_t)(int64_t)(int8_t)ld8({a})")
    if o == "lbu":
        return set64(rt, f"ld8({a})")
    if o == "lh":
        return set64(rt, f"(uint64_t)(int64_t)(int16_t)ld16({a})")
    if o == "lhu":
        return set64(rt, f"ld16({a})")
    if o == "lw":
        return set32(rt, f"ld32({a})")
    if o == "lwu":
        return set64(rt, f"ld32({a})")
    if o == "ld":
        return set64(rt, f"ld64({a})")
    if o == "lq":
        return set128(rt, f"ld128({a})")
    if o == "lwl":
        return set32(rt, f"op_lwl({a}, {W(rt)})")
    if o == "lwr":
        return set32(rt, f"op_lwr({a}, {W(rt)})")
    if o == "ldl":
        return set64(rt, f"op_ldl({a}, {R(rt)})")
    if o == "ldr":
        return set64(rt, f"op_ldr({a}, {R(rt)})")
    if o == "sb":
        return f"st8({a}, (uint8_t){W(rt)});"
    if o == "sh":
        return f"st16({a}, (uint16_t){W(rt)});"
    if o == "sw":
        return f"st32({a}, {W(rt)});"
    if o == "sd":
        return f"st64({a}, {R(rt)});"
    if o == "sq":
        return f"st128({a}, {Q(rt)});"
    if o in ("swl", "swr"):
        return f"op_{o}({a}, {W(rt)});"
    if o in ("sdl", "sdr"):
        return f"op_{o}({a}, {R(rt)});"
    if o == "lwc1":
        return f"c->f[{i.ft}].u = ld32({a});"
    if o == "swc1":
        return f"st32({a}, c->f[{i.ft}].u);"
    if o == "lqc2":
        return f"if ({i.ft}) c->vf[{i.ft}] = ld128({a});" if i.ft else f"(void)ld128({a});"
    if o == "sqc2":
        return f"st128({a}, c->vf[{i.ft}]);"
    # ---- MMI ----
    if o in ("paddh", "paddw", "psubw", "psubb", "padduw", "psubuw", "padduh", "paddub",
             "psubub", "pminh", "pmaxh", "pcgth", "pand", "por", "pxor", "pnor"):
        return set128(rd, f"mmi_{o}({Q(rs)}, {Q(rt)})")
    if o in ("pcpyld", "pcpyud", "pextlw", "pextuw", "pextlh", "pextlb", "pextub", "ppacw",
             "ppach", "ppacb"):
        return set128(rd, f"mmi_{o}({Q(rs)}, {Q(rt)})")
    if o in ("pcpyh", "ppac5"):
        return set128(rd, f"mmi_{o}({Q(rt)})")
    if o in ("psllh", "psrlh", "psrah", "psraw"):
        return set128(rd, f"mmi_{o}({Q(rt)}, {sa})")
    if o == "qfsrv":
        return set128(rd, f"mmi_qfsrv(c, {Q(rs)}, {Q(rt)})")
    if o == "pmulth":
        return set128(rd, f"mmi_pmulth(c, {Q(rs)}, {Q(rt)})")
    if o == "pmfhl":
        return set128(rd, f"mmi_pmfhl(c, {sa})")
    # ---- COP0 ----
    if o == "mfc0":
        return set32(rt, f"ee_mfc0(c, {rd})")
    if o == "mtc0":
        return f"ee_mtc0(c, {rd}, {W(rt)});"
    if o == "ei":
        return "ee_ei(c);"
    if o == "di":
        return "ee_di(c);"
    # ---- FPU ----
    fd, fs, ft = i.fd, i.fs, i.ft
    if o == "mtc1":
        return f"c->f[{fs}].u = {W(rt)};"
    if o == "mfc1":
        return set32(rt, f"c->f[{fs}].u")
    if o == "cfc1":
        return set32(rt, "c->fcr31" if fs == 31 else "0x2E30u")
    if o == "ctc1":
        return f"c->fcr31 = {W(rt)};" if fs == 31 else ""
    if o == "mov.s":
        return f"c->f[{fd}].u = c->f[{fs}].u;"
    if o == "neg.s":
        return f"c->f[{fd}].u = c->f[{fs}].u ^ 0x80000000u;"
    if o == "abs.s":
        return f"c->f[{fd}].u = c->f[{fs}].u & 0x7FFFFFFFu;"
    if o in ("add.s", "sub.s", "mul.s"):
        sym = {"add.s": "+", "sub.s": "-", "mul.s": "*"}[o]
        return f"{F(fd)} = fpu_fix(FA({fs}) {sym} FA({ft}));"
    if o == "div.s":
        return f"{F(fd)} = fpu_div(c, FA({fs}), FA({ft}));"
    if o == "sqrt.s":
        return f"{F(fd)} = fpu_sqrt(FA({ft}));"
    if o == "rsqrt.s":
        return f"{F(fd)} = fpu_rsqrt(c, FA({fs}), FA({ft}));"
    if o in ("adda.s", "suba.s", "mula.s"):
        sym = {"adda.s": "+", "suba.s": "-", "mula.s": "*"}[o]
        return f"c->facc.f = fpu_fix(FA({fs}) {sym} FA({ft}));"
    if o == "madd.s":
        return f"{F(fd)} = fpu_fix(c->facc.f + FA({fs}) * FA({ft}));"
    if o == "msub.s":
        return f"{F(fd)} = fpu_fix(c->facc.f - FA({fs}) * FA({ft}));"
    if o == "madda.s":
        return f"c->facc.f = fpu_fix(c->facc.f + FA({fs}) * FA({ft}));"
    if o == "msuba.s":
        return f"c->facc.f = fpu_fix(c->facc.f - FA({fs}) * FA({ft}));"
    if o == "max.s":
        return f"{F(fd)} = FA({fs}) > FA({ft}) ? FA({fs}) : FA({ft});"
    if o == "min.s":
        return f"{F(fd)} = FA({fs}) < FA({ft}) ? FA({fs}) : FA({ft});"
    if o == "cvt.s.w":
        return f"{F(fd)} = (float)c->f[{fs}].s;"
    if o == "cvt.w.s":
        return f"c->f[{fd}].s = fpu_cvtw(c->f[{fs}].f);"
    if o in ("c.eq.s", "c.lt.s", "c.le.s", "c.f.s"):
        if o == "c.f.s":
            return "c->fcr31 &= ~FCOND;"
        sym = {"c.eq.s": "==", "c.lt.s": "<", "c.le.s": "<="}[o]
        return f"if (FA({fs}) {sym} FA({ft})) c->fcr31 |= FCOND; else c->fcr31 &= ~FCOND;"
    # ---- COP2 / VU0 macro ----
    if o == "qmfc2":
        return set128(rt, f"c->vf[{fs}]")
    if o == "qmtc2":
        return f"c->vf[{fs}] = {Q(rt)};" if fs else ""
    if o == "cfc2":
        return set32(rt, f"c->vi[{fs}]")
    if o == "ctc2":
        return f"vu0_ctc2(c, {fs}, {W(rt)});"
    if o == "vnop" or o == "vwaitq":
        return ""
    if o in ("vcallms", "vcallmsr"):
        addr = f"{imm}u" if o == "vcallms" else "(c->vi[VI_CMSAR0] * 8u)"
        return f"vu0_callms(c, {addr});"
    if o == "vopmula":
        return f"vu_opmula(c, {fs}, {ft});"
    if o == "vopmsub":
        return f"vu_opmsub(c, {fd}, {fs}, {ft});"
    if o == "vabs":
        return f"vu_abs(c, {i.dest}, {ft}, {fs});"
    if o == "vmove":
        return f"vu_move(c, {i.dest}, {ft}, {fs});"
    if o == "vmr32":
        return f"vu_mr32(c, {i.dest}, {ft}, {fs});"
    if o.startswith("vitof") or o.startswith("vftoi"):
        scale = {"0": "1.0f", "4": "16.0f", "12": "4096.0f", "15": "32768.0f"}[o[5:]]
        if o.startswith("vitof"):
            return f"vu_itof(c, {i.dest}, {ft}, {fs}, 1.0f / {scale});"
        return f"vu_ftoi(c, {i.dest}, {ft}, {fs}, {scale});"
    if o == "vclipw":
        return f"vu_clipw(c, {fs}, {ft});"
    fsf, ftf = (i.word >> 21) & 3, (i.word >> 23) & 3
    if o == "vdiv":
        return f"vu_div(c, {fs}, {fsf}, {ft}, {ftf});"
    if o == "vsqrt":
        return f"vu_sqrt(c, {ft}, {ftf});"
    if o == "vrsqrt":
        return f"vu_rsqrt(c, {fs}, {fsf}, {ft}, {ftf});"
    if o == "vlqi":
        return f"vu_lqi(c, {i.dest}, {ft}, {fs});"
    if o == "vsqi":
        return f"vu_sqi(c, {i.dest}, {fs}, {ft});"
    if o == "vrinit":
        return f"vu_rinit(c, {fs}, {fsf});"
    if o == "vrnext":
        return f"vu_rnext(c, {i.dest}, {ft});"
    if o.startswith("v"):
        s = vu_arith(i)
        if s:
            return s
    if o == "syscall":
        return f"ee_syscall(c, 0x{i.pc:08x}u);"
    if o == "break":
        return f"ee_break(c, 0x{i.pc:08x}u);"
    if o == "eret":
        return f"ee_eret(c, 0x{i.pc:08x}u); return;"
    raise Unsupported(o)


def cond(i):
    o, rs, rt = i.op.rstrip("l") if i.op not in ("bltzal", "bgezal") else i.op, i.rs, i.rt
    if i.op in ("bltzall", "bgezall"):
        o = i.op[:-1]
    table = {
        "beq": f"{R(rs)} == {R(rt)}", "bne": f"{R(rs)} != {R(rt)}",
        "blez": f"{RS(rs)} <= 0", "bgtz": f"{RS(rs)} > 0",
        "bltz": f"{RS(rs)} < 0", "bgez": f"{RS(rs)} >= 0",
        "bc1f": "!(c->fcr31 & FCOND)", "bc1t": "(c->fcr31 & FCOND)",
        # VU0 runs its microprograms to completion, so it is never busy
        "bc2f": "1", "bc2t": "0",
    }
    if o not in table:
        raise Unsupported(i.op)
    return table[o]


class FunctionWriter:
    def __init__(self, prog, fn, entry=None):
        self.p = prog
        self.fn = fn
        self.entry = entry      # a secondary entry point inside fn
        self.out = []
        self.calls = set()
        self.unresolved = []

    def label(self, pc):
        return f"L_{pc:08x}"

    def inside(self, t):
        return self.fn.start <= t < self.fn.end

    def callee(self, t):
        if t in self.p.by_start:
            self.calls.add(t)
            return f"f_{t:08x}(c);"
        if t in self.p.extra_entries:
            return f"e_{t:08x}(c);"
        self.unresolved.append(t)
        return f"call_addr(c, 0x{t:08x}u);"

    def goto(self, src, t):
        if self.inside(t):
            tick = f"BUDGET_TICK(c, 0x{src:08x}u); " if t <= src else ""
            return f"{tick}goto {self.label(t)};"
        return f"{self.callee(t)} return;"

    def write(self):
        fn, p = self.fn, self.p
        targets = set()
        jts = {jt.jr_pc: jt for jt in fn.jump_tables}
        for pc in range(fn.start, fn.end, 4):
            i = p.insn(pc)
            if (i.is_branch or i.op == "j") and self.inside(i.target):
                targets.add(i.target)
        for jt in fn.jump_tables:
            targets.update(jt.targets)
        o = self.out
        if self.entry is None:
            o.append(f"void {fn.name}(Cpu *c) {{")
            o.append(f"    FN_ENTER(c, 0x{fn.start:08x}u);")
        else:
            # the same body entered at another address: jump straight there
            targets.add(self.entry)
            o.append(f"void e_{self.entry:08x}(Cpu *c) {{ /* enters {fn.name} */")
            o.append(f"    FN_ENTER(c, 0x{self.entry:08x}u);")
        if any(pc in EH_RETURNS for pc in range(fn.start, fn.end, 4)):
            # the unwinder's exit (__builtin_eh_return): ra no longer the one it was
            # called with means "resume the function that owns this landing pad"
            o.append("    uint32_t eh_ra = c->r[31].uw[0];")
        ehf = self.p.eh_functions.get(fn.start) if self.entry is None else None
        if ehf is not None:
            # a function with landing pads (C++ catch or cleanup): a resume point
            # the runtime jumps back to when the unwinder picks one of its pads
            cases = " ".join(f"case 0x{t:08x}u: {self.callee(t)} break;" for t in ehf.landing_pads)
            o.append(f"    EH_FRAME(c, 0x{ehf.start:08x}u, 0x{ehf.end:08x}u);")
            o.append(f"    if (UNLIKELY(EH_RESUMED())) {{ Cpu *c = eh_resume_cpu(); switch (EH_TARGET(c)) {{ {cases} "
                     f"default: ee_unhandled(c, EH_TARGET(c), \"landing pad\"); }} return; }}")
        if self.entry is not None:
            o.append(f"    goto {self.label(self.entry)};")
        pc = fn.start
        ends_flow = False
        while pc < fn.end:
            i = p.insn(pc)
            if pc in targets:
                o.append(f"{self.label(pc)}:;")
            o.append(f"    /* {pc:08x} {disasm(i)} */")
            ends_flow = False
            if i.has_delay:
                d = p.insn(pc + 4) if pc + 4 < fn.end else None
                if d is None:
                    d_code = ""
                    # the delay slot is the first instruction of the next function
                    if pc + 4 < p.hi:
                        d_code = emit(p.insn(pc + 4))
                else:
                    if d.has_delay:
                        raise Unsupported(f"branch in delay slot at {pc + 4:08x}")
                    d_code = emit(d)
                ctl = self.control(i, d_code, jts)
                pt = PATCHES.get(pc)
                if pt is not None:
                    # a patched jump or branch: the replacement stands for it and its delay slot
                    ctl = f"if (g_code_patch[{pt[0]}]) {{ {pt[1]} }} else {{ {ctl} }}"
                o.append("    " + ctl)
                ends_flow = i.op in ("j", "jr") or (
                    i.op == "beq" and i.rs == 0 and i.rt == 0 and not i.is_likely)
                if pc + 4 < fn.end and pc + 4 in targets:
                    # something jumps straight to the delay slot
                    # the copy that runs after the branch falls through
                    # skips the stand-alone copy below
                    if ends_flow:
                        pass
                    else:
                        o.append(f"    goto {self.label(pc + 8)};")
                    o.append(f"{self.label(pc + 4)}:;")
                    o.append("    " + d_code)
                    ends_flow = False
                    targets.add(pc + 8)
                pc += 8
                continue
            o.append("    " + emit(i))
            ends_flow = i.op == "eret"
            pc += 4
        if not ends_flow:
            if fn.end in targets:
                o.append(f"{self.label(fn.end)}:;")
            if fn.end < p.hi:
                o.append(f"    {self.callee(fn.end)} return;")
        o.append("}")
        return "\n".join(o)

    def control(self, i, d, jts):
        pc = i.pc
        o = i.op
        if o == "jal":
            return f"c->r[31].ud[0] = 0x{pc + 8:08x}u; {d} {self.callee(i.target)}"
        if o == "jalr":
            link = f"c->r[{i.rd}].ud[0] = 0x{pc + 8:08x}u; " if i.rd else ""
            return f"{{ uint32_t t = {W(i.rs)}; {link}{d} call_addr(c, t); }}"
        if o == "j":
            return f"{d} {self.goto(pc, i.target)}"
        if o == "jr":
            if i.rs == 31:
                if pc in EH_RETURNS:
                    return f"{d} if (UNLIKELY(c->r[31].uw[0] != eh_ra)) ee_eh_install(c); return;"
                return f"{d} return;"
            jt = jts.get(pc)
            if jt is None:
                return f"{{ uint32_t t = {W(i.rs)}; {d} call_addr(c, t); return; }}"
            cases = " ".join(f"case 0x{t:08x}u: goto {self.label(t)};" for t in dict.fromkeys(jt.targets))
            return (f"{{ uint32_t t = {W(i.rs)}; {d} switch (t) {{ {cases} "
                    f"default: ee_unhandled(c, 0x{pc:08x}u, \"switch\"); return; }} }}")
        if "link" in i.flags:
            raise Unsupported(o)
        cnd = cond(i)
        if i.is_likely:
            return f"if ({cnd}) {{ {d} {self.goto(pc, i.target)} }}"
        if o == "beq" and i.rs == 0 and i.rt == 0:
            return f"{d} {self.goto(pc, i.target)}"
        return f"{{ int t = ({cnd}); {d} if (t) {{ {self.goto(pc, i.target)} }} }}"


EH_RETURNS = set()      # pcs of `jr ra` that end GCC's unwinder (__builtin_eh_return)


def find_exceptions(prog):
    """C++ exceptions (docs/CPP_EXCEPTIONS.md): the functions with landing pads, from
    .eh_frame and .gcc_except_table, and the unwinder's exits: `jr ra` with
    `addu sp, sp, v1` in the delay slot, the MIPS form of __builtin_eh_return (it returns
    to a landing pad written over the saved ra, on the stack of the frame being resumed)"""
    prog.eh_functions = {}
    for f in EhTables(prog.elf).functions:
        if not f.landing_pads:
            continue
        if f.start not in prog.by_start:
            print(f"warning: exception table of {f.start:08x}, which is not a function start: its "
                  f"landing pads cannot be resumed")
            continue
        prog.eh_functions[f.start] = f
    for i in prog.insns:
        if i.op == "jr" and i.rs == 31 and prog.in_text(i.pc + 4):
            d = prog.insn(i.pc + 4)
            if d.op in ("addu", "daddu") and d.rd == 29 and {d.rs, d.rt} == {29, 3}:
                EH_RETURNS.add(i.pc)


def read_patches(path, prog):
    """config/code_patches.txt -> set names, PATCHES (code), data rows"""
    sets, data = [], []
    for n, line in enumerate(open(path, encoding="utf-8"), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = [x.strip() for x in line.split("|")]
        if len(parts) < 4:
            sys.exit(f"{path}:{n}: expected set | kind | address original | replacement | note")
        name, kind, where, repl = parts[:4]
        note = parts[4] if len(parts) > 4 else ""
        addr, orig = (int(x, 16) for x in where.split())
        if name not in sets:
            sets.append(name)
            if len(sets) > 16:
                sys.exit(f"{path}:{n}: set {name!r} is the 17th: the runtime has room for 16 (CODE_PATCH_SETS"
                         " in runtime/include/ps2cpu.h; raising it rebuilds all of the generated code)")
        k = sets.index(name)
        have = prog.read32(addr)
        if have != orig:
            sys.exit(f"{path}:{n}: {addr:08x} holds {have if have is None else hex(have)}, "
                     f"expected {orig:08x}: not the executable this patch was made for")
        if kind == "code":
            if not prog.in_text(addr):
                sys.exit(f"{path}:{n}: {addr:08x} is not in the code")
            PATCHES[addr] = (k, f"/* {name}: {note} */ {repl}")
        elif kind == "data":
            data.append((k, addr, orig, int(repl, 16), note))
        else:
            sys.exit(f"{path}:{n}: kind must be code or data")
    return sets, data


def write_if_changed(path, text):
    """Write a generated file only when its contents change: a patch to one function then
    rebuilds one file, not all of the generated code (ninja goes by modification times)."""
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return
    except OSError:
        pass
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def main(argv):
    patches = None
    if "--patches" in argv:
        k = argv.index("--patches")
        patches = argv[k + 1]
        argv = argv[:k] + argv[k + 2:]
    path = argv[1]
    out = argv[2] if len(argv) > 2 else "generated"
    per_file = int(argv[3]) if len(argv) > 3 else 60
    prog = Program(path)
    sets, data = read_patches(patches, prog) if patches else ([], [])
    prog.extra_entries = set()
    find_exceptions(prog)
    # first pass: find jumps into the middle of other functions
    for fn in prog.functions:
        try:
            w = FunctionWriter(prog, fn)
            w.write()
            for t in w.unresolved:
                if prog.in_text(t):
                    prog.extra_entries.add(t)
        except Unsupported:
            pass
    for f in prog.eh_functions.values():
        prog.extra_entries.update(t for t in f.landing_pads if t not in prog.by_start)
    os.makedirs(out, exist_ok=True)
    header = ['#include "ps2cpu.h"']
    bodies = []
    failures = []
    unresolved = {}
    for fn in prog.functions:
        header.append(f"void {fn.name}(Cpu *c);")
        try:
            w = FunctionWriter(prog, fn)
            bodies.append(w.write())
            for t in w.unresolved:
                unresolved.setdefault(t, fn.name)
        except Unsupported as e:
            failures.append((fn.name, str(e)))
            bodies.append(f"void {fn.name}(Cpu *c) {{ ee_unhandled(c, 0x{fn.start:08x}u, "
                          f"\"not recompiled: {e}\"); }}")
    for t in sorted(prog.extra_entries):
        header.append(f"void e_{t:08x}(Cpu *c);")
        bodies.append(FunctionWriter(prog, prog.function_at(t), entry=t).write())
    write_if_changed(os.path.join(out, "funcs.h"), "#pragma once\n" + "\n".join(header) + "\n")
    files = []
    for k in range(0, len(bodies), per_file):
        name = f"code_{k // per_file:04d}.c"
        files.append(name)
        write_if_changed(os.path.join(out, name), '#include "funcs.h"\n\n' + "\n\n".join(bodies[k:k + per_file]) + "\n")
    with open(os.path.join(out, "dispatch.c"), "w") as f:
        f.write('#include "funcs.h"\n#include "runtime.h"\n\n')
        f.write("const FnEntry g_functions[] = {\n")
        for fn in prog.functions:
            f.write(f"    {{0x{fn.start:08x}u, {fn.name}}},\n")
        f.write("};\n")
        f.write(f"const unsigned g_function_count = {len(prog.functions)};\n")
        f.write(f"const uint32_t g_entry_point = 0x{prog.elf.entry:08x}u;\n")
    with open(os.path.join(out, "code_patches.c"), "w") as f:
        f.write('#include "runtime.h"\n\n')
        f.write("const char *const g_code_patch_names[] = {"
                + "".join(f'"{s}", ' for s in sets) + "0};\n")
        f.write("const CodePatchData g_code_patch_data[] = {\n")
        for k, addr, orig, new, note in data:
            f.write(f"    {{{k}, 0x{addr:08x}u, 0x{orig:08x}u, 0x{new:08x}u}},   /* {sets[k]}: {note} */\n")
        f.write("    {-1, 0, 0, 0}\n};\n")
    with open(os.path.join(out, "sources.cmake"), "w") as f:
        f.write("set(EP_GENERATED_SOURCES\n" + "".join(f"    ${{EP_GENERATED_DIR}}/{n}\n" for n in files)
                + "    ${EP_GENERATED_DIR}/dispatch.c\n    ${EP_GENERATED_DIR}/code_patches.c\n)\n")
    if patches:
        print(f"patches: {len(sets)} sets ({', '.join(sets)}), {len(PATCHES)} code, {len(data)} data")
    print(f"C++ exceptions: {len(prog.eh_functions)} functions with landing pads, "
          f"{sum(len(f.landing_pads) for f in prog.eh_functions.values())} pads, "
          f"unwinder exits at {', '.join(f'{a:08x}' for a in sorted(EH_RETURNS))}")
    print(f"{len(prog.functions)} functions in {len(files)} files, {len(failures)} not recompiled, "
          f"{len(prog.extra_entries)} secondary entry points, "
          f"{len(unresolved)} call targets outside the code")
    for name, why in failures[:20]:
        print("  ", name, why)
    for t, name in list(unresolved.items())[:20]:
        print(f"   unresolved target {t:08x} from {name}")


if __name__ == "__main__":
    main(sys.argv)
