# eternal-poison-pc

A native Windows port of **Eternal Poison** (PlayStation 2, Flight-Plan / Atlus
USA, 2008), made by **static recompilation**: the game's own MIPS code is
translated into C and compiled for x86-64, and a runtime stands in for the
PS2's kernel and hardware. Over time, recompiled functions can be replaced
with hand-written (decompiled) C++.

> This project contains no game code or data. You need your own disc image of
> the North American release (**SLUS-21779**). The recompiler reads the
> executable from it, and everything it generates stays on your machine
> (`build/` and `generated/` are git-ignored).

## Status

Early. The CPU side works end to end; the graphics, sound and IOP side are
not written yet.

| Part | State |
| --- | --- |
| Disc extraction (`tools/extract_disc.py`) | done |
| R5900 decoder (all 217 mnemonics the game uses, incl. MMI and VU0 macro) | done |
| Function discovery (14,495 functions, 227/227 switch tables, tail calls, shared epilogues) | done |
| C generator, builds in ~30 s with clang | done |
| EE kernel HLE: threads (fibers), semaphores, INTC/DMAC handlers, alarms, SDK kernel patches | first version |
| Boot | crt0, runtime init, SIF/RPC, IOP reboot and module loads, all `.HED` indexes and ~40 data files read from the ISO (text, parameters, fonts, menu textures); reaches the main frame loop and issues its first VIF1 draw DMA |
| SIF / IOP | SIF commands and RPC; loadfile, iopheap, fileio (Sony's async protocol), cdvdfsv and EZMIDI file loads from the ISO. Next: padman and mcserv versions and data, then EZMIDI sound commands |
| GS + VIF1/VU1 (graphics) | not started |
| IPU / PSS movies | not started |
| VU0 microprograms (`vcallms`) | not started |

## Building

Requirements: Windows 10/11 x64, Python 3.12+, CMake 3.25+, Ninja, and
[llvm-mingw](https://github.com/mstorsjo/llvm-mingw) 20260922 (ucrt, x86_64)
unpacked into `tools/toolchain/`.

```sh
tools/build_from_iso.sh "path/to/Eternal Poison (USA).iso"   # -> build/Release/eternal-poison.exe
build/Release/eternal-poison.exe
```

That one command takes only the executable out of your ISO, recompiles it,
builds, and records the ISO's path in `build/Release/ep.ini`. The program
reads all game data from the ISO at run time; nothing from the disc is stored
in the repository or copied out. The executable must be the retail one
(PCSX2 CRC `2BE55519`).

The steps separately: `tools/extract_disc.py <iso> build/disc --elf-only`,
`recomp/codegen.py build/disc/SLUS_217.79 generated`, `tools/build.sh`.

`EP_TRACE=1` logs every syscall. The log also goes to `ep.log`.

## How it works

- `recomp/r5900.py`: instruction decoder.
- `recomp/program.py`: finds functions without symbols (call targets, data and
  code pointers, tail calls, code after returns) and switch jump tables.
- `recomp/codegen.py`: one C function per guest function. Branches become
  gotos with delay slots in place, `jal` a C call, `jalr` a lookup in the
  function table, `jr ra` a return, switch tables C `switch`es. Backward
  branches tick a budget so busy-wait loops let interrupts in.
- `runtime/include/ps2cpu.h`: the EE register file and the primitives the
  generated code uses (memory, FPU with PS2 float rules, MMI, VU0 macro ops).
- `runtime/src/`: memory and hardware registers (`memory.c`, `hw.c`), the EE
  kernel (`kernel.c`), SIF (`sif.c`), VU0 (`vu0.c`).

The design follows the same split as
[ico-pc](https://github.com/nathanialf/ico-pc) (game code compiled natively,
hardware and Sony libraries replaced underneath), except that the game code is
recompiled instead of decompiled.

## Legal

Eternal Poison is © Flight-Plan / Atlus. This project is not affiliated with
them or with Sony Interactive Entertainment.
