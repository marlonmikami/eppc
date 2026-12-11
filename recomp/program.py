"""Whole-program analysis: functions, their extents, and jump tables.

The executable has no symbols, so functions are recovered:
  1. Seeds: the ELF entry, every jal target, every .ctors/.dtors entry,
     every function start in the C++ exception tables (.eh_frame), and
     every word in the data sections that points into .text (vtables,
     callback tables), except words that belong to a switch jump table.
  2. The seeds partition .text; each function runs to the next seed.
  3. Inside a function, code after a `jr ra` + delay slot that no branch of
     the function reaches starts a new function (static helpers that are only
     reached through a pointer the scan missed, or never called at all).
Jump tables are found from GCC's switch pattern (lui/addiu table, sll,
addu, lw, jr) and their count from the sltiu bound check that precedes it.
"""
import bisect
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(__file__))
from elf import Elf  # noqa: E402
from r5900 import decode  # noqa: E402
from ehtables import EhTables  # noqa: E402


class JumpTable:
    def __init__(self, jr_pc, table, targets):
        self.jr_pc = jr_pc
        self.table = table
        self.targets = targets


class Function:
    def __init__(self, start, end, source):
        self.start = start
        self.end = end            # exclusive
        self.source = source
        self.jump_tables = []

    @property
    def name(self):
        return f"f_{self.start:08x}"


class Program:
    def __init__(self, path, extra_seeds_file=None):
        self.elf = Elf(path)
        if extra_seeds_file is None:
            extra_seeds_file = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "config",
                                            "extra_functions.txt")
        self.extra_seeds = set()
        if os.path.exists(extra_seeds_file):
            for line in open(extra_seeds_file):
                line = line.split("#")[0].strip()
                if line:
                    self.extra_seeds.add(int(line, 16))
        self.text = self.elf.section(".text")
        self.lo = self.text.addr
        self.hi = self.text.addr + self.text.size
        self.base, self.image = self.elf.image()
        self.insns = [decode(w, self.lo + 4 * n) for n, w in enumerate(self.elf.words(self.text))]
        self.jump_tables = {}
        self._find_jump_tables()
        self._find_functions()

    # helpers ------------------------------------------------------------
    def insn(self, pc):
        return self.insns[(pc - self.lo) >> 2]

    def in_text(self, a):
        return self.lo <= a < self.hi and a % 4 == 0

    def read32(self, addr):
        off = addr - self.base
        if 0 <= off <= len(self.image) - 4:
            return struct.unpack_from("<I", self.image, off)[0]
        return None

    # jump tables --------------------------------------------------------
    def _find_jump_tables(self):
        for n, i in enumerate(self.insns):
            if i.op != "jr" or i.rs == 31:
                continue
            table, bound = self._table_of(n)
            if table is None:
                continue
            targets = []
            count = bound if bound else 512
            for e in range(count):
                v = self.read32(table + 4 * e)
                if v is None or not self.in_text(v):
                    break
                targets.append(v)
            if targets and (bound is None or len(targets) == bound):
                self.jump_tables[i.pc] = JumpTable(i.pc, table, targets)

    # functions ----------------------------------------------------------
    def _find_functions(self):
        seeds = {self.elf.entry: "entry"}
        for i in self.insns:
            if i.op == "jal" and self.in_text(i.target):
                seeds.setdefault(i.target, "jal")
        table_words = set()
        for jt in self.jump_tables.values():
            table_words.update(range(jt.table, jt.table + 4 * len(jt.targets), 4))
        for name in (".ctors", ".dtors", ".data", ".rodata", ".sdata"):
            sec = self.elf.section(name)
            for n, w in enumerate(struct.unpack_from(f"<{sec.size // 4}I", self.elf.data, sec.offset)):
                if sec.addr + 4 * n in table_words:
                    continue
                if self.in_text(w) and w not in seeds and (name in (".ctors", ".dtors") or self._follows_terminator(w)):
                    seeds[w] = "ptr" + name
        # addresses the code builds with lui + addiu/ori (function pointers
        # stored into structs, callbacks passed as arguments)
        for w in self._code_built_addresses() | self._code_built_far(sorted(seeds)):
            if w not in seeds and self._follows_terminator(w):
                seeds[w] = "ptr.code"
        # functions the C++ exception tables describe (.eh_frame: exact starts, also of
        # functions only reached through pointers the scans miss)
        for w in EhTables(self.elf).starts:
            if self.in_text(w):
                seeds.setdefault(w, "eh_frame")
        # addresses the runtime found called but not recompiled
        # (config/extra_functions.txt, one hex address per line)
        for w in self.extra_seeds:
            if self.in_text(w):
                seeds[w] = "extra"
        # a pointer seed that a branch of the code before it crosses is data
        # that happens to look like an address: drop it
        # The region checked runs between the nearest trusted starts (entry,
        # jal targets, constructors, runtime-found), so a cluster of bogus
        # pointer seeds inside one function cannot hide each other.
        def weak(k):
            return seeds[k].startswith("ptr") and seeds[k] not in ("ptr.ctors", "ptr.dtors")
        strong = sorted(k for k in seeds if not weak(k))
        changed = True
        while changed:
            changed = False
            for s in sorted(k for k in seeds if weak(k)):
                j = bisect.bisect_left(strong, s)
                prev = strong[j - 1] if j > 0 else self.lo
                nxt = strong[j] if j < len(strong) else self.hi
                if self._crosses(prev, s, nxt):
                    del seeds[s]
                    changed = True
        # split at unreached code after jr ra: one pass, each range scanned
        # once; a split restarts the scan at the new function's start
        # the tail-call and after-return rules feed each other: repeat both
        # until neither finds a new function
        while True:
            before = len(seeds)
            # tail calls: j/branch targets outside the jumping function that sit
            # right after the end of another function are function starts
            while True:
                starts = sorted(seeds)
                added = 0
                for idx, s in enumerate(starts):
                    e = starts[idx + 1] if idx + 1 < len(starts) else self.hi
                    for pc in range(s, e, 4):
                        i = self.insn(pc)
                        if (i.op == "j" or i.is_branch) and self.in_text(i.target) \
                                and not (s <= i.target < e) and i.target not in seeds \
                                and self._follows_terminator(i.target):
                            seeds[i.target] = "tail"
                            added += 1
                if not added:
                    break
            original = sorted(seeds)
            for idx, s in enumerate(original):
                e = original[idx + 1] if idx + 1 < len(original) else self.hi
                reach = s
                pc = s
                while pc < e:
                    i = self.insn(pc)
                    if (i.is_branch or i.op == "j") and pc < i.target < e:
                        reach = max(reach, i.target)
                    if pc in self.jump_tables:
                        for t in self.jump_tables[pc].targets:
                            if pc < t < e:
                                reach = max(reach, t)
                    ends = (i.op == "jr" and i.rs == 31) or (
                        i.op == "j" and not (s <= i.target < e))
                    if ends and pc + 8 < e and reach <= pc + 4:
                        nxt = pc + 8
                        while nxt < e and self.insn(nxt).op == "nop":
                            nxt += 4
                        if nxt < e:
                            seeds.setdefault(nxt, "after_ret")
                            reach = nxt
                            pc = nxt
                            continue
                    pc += 4
            if len(seeds) == before:
                break
        starts = sorted(seeds)
        self.functions = []
        for idx, s in enumerate(starts):
            e = starts[idx + 1] if idx + 1 < len(starts) else self.hi
            self.functions.append(Function(s, e, seeds[s]))
        self.starts = starts
        self.by_start = {f.start: f for f in self.functions}
        for jt in self.jump_tables.values():
            self.function_at(jt.jr_pc).jump_tables.append(jt)

    def _table_of(self, n):
        """Constant-propagate the window before the jr at index n.
        Values: ("c", k) a constant, ("t", k) constant + scaled index,
        ("e", k) the word loaded from table address k. Returns (table, bound)."""
        jr = self.insns[n]
        val = {0: ("c", 0)}
        bound = None
        start = max(n - 24, 0)
        for k in range(start, n):
            p = self.insns[k]
            o = p.op
            if o in ("jr", "jalr", "j", "jal"):
                val = {0: ("c", 0)}
                continue
            if o == "lui":
                val[p.rt] = ("c", p.imm << 16)
            elif o in ("addiu", "daddiu"):
                v = val.get(p.rs)
                val[p.rt] = (v[0], v[1] + p.imm) if v and v[0] in "ct" else None
            elif o in ("addu", "daddu"):
                a, b = val.get(p.rs), val.get(p.rt)
                if a and a[0] == "c" and b and b[0] == "c":
                    val[p.rd] = ("c", a[1] + b[1])
                elif a and a[0] == "c" and p.rt != 0:
                    val[p.rd] = ("t", a[1])
                elif b and b[0] == "c" and p.rs != 0:
                    val[p.rd] = ("t", b[1])
                else:
                    val[p.rd] = None
            elif o == "lw":
                v = val.get(p.rs)
                val[p.rt] = ("e", v[1] + p.imm) if v and v[0] == "t" else None
            elif o == "sltiu":
                bound = p.imm
                val[p.rt] = None
            elif o in ("sll", "dsll"):
                val[p.rd] = None
            else:
                # any other instruction that writes a GPR clobbers it
                for r in self._writes(p):
                    val[r] = None
        v = val.get(jr.rs)
        if v and v[0] == "e":
            return v[1] & 0xFFFFFFFF, bound
        return None, None

    @staticmethod
    def _writes(p):
        o = p.op
        if o in ("nop",) or o.startswith(("s", "b", "c.", "mt", "ct", "j")) and o not in (
                "sll", "srl", "sra", "sllv", "srlv", "srav", "slt", "sltu", "slti",
                "sltiu", "sub", "subu"):
            return ()
        if o in ("lb", "lbu", "lh", "lhu", "lw", "lwu", "ld", "lq", "ldl", "ldr", "lwl",
                 "lwr", "addi", "addiu", "daddi", "daddiu", "andi", "ori", "xori",
                 "lui", "slti", "sltiu", "mfc1", "cfc1", "mfc0", "qmfc2", "cfc2"):
            return (p.rt,)
        return (p.rd,)

    def _code_built_far(self, starts):
        """lui and addiu/ori of one address in different basic blocks of the
        same function (the compiler hoists the lui): pair each addiu/ori with
        every lui of its base register in the function."""
        found = set()
        for k, s in enumerate(starts):
            e = starts[k + 1] if k + 1 < len(starts) else self.hi
            luis = {}
            for pc in range(s, e, 4):
                i = self.insn(pc)
                if i.op == "lui":
                    luis.setdefault(i.rt, set()).add(i.imm << 16)
            if not luis:
                continue
            for pc in range(s, e, 4):
                i = self.insn(pc)
                if i.op in ("addiu", "ori") and i.rs in luis:
                    for h in luis[i.rs]:
                        v = (h + i.imm) & 0xFFFFFFFF if i.op == "addiu" else h | i.imm
                        if self.in_text(v):
                            found.add(v)
        return found

    def _code_built_addresses(self):
        found = set()
        hi = {}
        reset_after = False      # a jump's delay slot still sees the values
        for i in self.insns:
            o = i.op
            if reset_after:
                reset_after = False
                pending_reset = True
            else:
                pending_reset = False
            if o == "lui":
                hi[i.rt] = i.imm << 16
                if pending_reset:
                    hi = {i.rt: i.imm << 16}
                continue
            if o in ("addiu", "daddiu") and i.rs in hi:
                v = (hi[i.rs] + i.imm) & 0xFFFFFFFF
                if self.in_text(v):
                    found.add(v)
            elif o == "ori" and i.rs in hi:
                v = hi[i.rs] | i.imm
                if self.in_text(v):
                    found.add(v)
            for r in self._writes(i):
                hi.pop(r, None)
            if pending_reset:
                hi = {}
            if i.is_jump or i.is_branch:
                reset_after = True
        return found

    def _noreturn_functions(self):
        """Functions that never return to their caller (abort, exit,
        _Unwind_Resume): most of their call sites are followed, after the
        delay slot, by another function's prologue."""
        if hasattr(self, "_noreturn"):
            return self._noreturn
        calls, before_prologue = {}, {}
        for n, i in enumerate(self.insns[:-2]):
            if i.op != "jal":
                continue
            calls[i.target] = calls.get(i.target, 0) + 1
            nxt = self.insns[n + 2]
            k = n + 2
            while nxt.op == "nop" and k < len(self.insns) - 1:
                k += 1
                nxt = self.insns[k]
            if nxt.op == "addiu" and nxt.rs == 29 and nxt.rt == 29 and nxt.imm < 0:
                before_prologue[i.target] = before_prologue.get(i.target, 0) + 1
        self._noreturn = {t for t, n in before_prologue.items() if n >= 3 and n * 2 >= calls[t]}
        # Structural rule for wrappers with few callers (std::terminate and
        # friends): straight from its entry, the function reaches a call that
        # is followed by another function's prologue before any jr/j.
        for t in calls:
            if t in self._noreturn or not (self.lo <= t < self.hi):
                continue
            pc = t
            for _ in range(64):
                i = self.insn(pc)
                if i.op in ("jr", "j", "eret"):
                    break
                if i.op in ("jal", "jalr"):
                    k = pc + 8
                    while k < self.hi and self.insn(k).op == "nop" and k < pc + 40:
                        k += 4
                    nxt = self.insn(k)
                    if nxt.op == "addiu" and nxt.rs == 29 and nxt.rt == 29 and nxt.imm < 0:
                        self._noreturn.add(t)
                        break
                pc += 4
        return self._noreturn

    def _follows_terminator(self, a):
        """True when the code before `a` ends a function: a jr/j or an
        unconditional branch with its delay slot, a break, or a call to a
        function that never returns, possibly followed by nop padding."""
        x = a - 4
        while x >= self.lo and self.insn(x).op == "nop" and x > a - 64:
            x -= 4
        for t in (x - 4, x):
            if t < self.lo:
                return True
            i = self.insn(t)
            if i.op in ("jr", "j", "break", "eret") or (
                    i.op == "beq" and i.rs == 0 and i.rt == 0):
                return True
            if i.op == "jal" and i.target in self._noreturn_functions():
                return True
        return False

    def _crosses(self, prev, s, nxt):
        """Does control flow cross s: code in [prev, s) reaching [s, nxt), or
        code in [s, nxt) reaching back into [prev, s)?"""
        for pc in range(prev, nxt, 4):
            i = self.insn(pc)
            before = pc < s
            lo, hi = (s, nxt) if before else (prev, s)
            if (i.is_branch or i.op == "j") and lo <= i.target < hi:
                # a j to code that opens a stack frame is a tail call into
                # another function (thunks: frame, j func), not a crossing
                t = self.insn(i.target)
                if i.op == "j" and t.op == "addiu" and t.rs == 29 and t.rt == 29 and t.imm < 0:
                    continue
                return True
            jt = self.jump_tables.get(pc)
            if jt and any(lo <= t < hi for t in jt.targets):
                return True
        return False

    def function_at(self, pc):
        k = bisect.bisect_right(self.starts, pc) - 1
        return self.functions[k] if k >= 0 else None


if __name__ == "__main__":
    p = Program(sys.argv[1])
    import collections
    print("functions", len(p.functions), collections.Counter(f.source for f in p.functions))
    print("jump tables", len(p.jump_tables), "of",
          sum(1 for i in p.insns if i.op == "jr" and i.rs != 31), "indirect jr")
    # jump-table targets that escape their function
    esc = 0
    for f in p.functions:
        for jt in f.jump_tables:
            esc += sum(1 for t in jt.targets if not (f.start <= t < f.end))
    print("jump table targets outside their function", esc)
    unresolved = [i for i in p.insns if i.op == "jr" and i.rs != 31 and i.pc not in p.jump_tables]
    for i in unresolved[:20]:
        print(f"  unresolved jr at {i.pc:08x} in {p.function_at(i.pc).name}")
    sizes = sorted(((f.end - f.start) // 4, f.name) for f in p.functions)
    print("largest", sizes[-5:])
