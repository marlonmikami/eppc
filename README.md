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

Playable up to the start of a battle: logos, title screen, menus, loading and
saving games, the preparation menu and the battle map render, with music.
See `docs/STATUS.md` for details and `docs/ROADMAP.md` for what comes next.

| Part | State |
| --- | --- |
| Recompiler (decoder, function discovery, C generator) | done for this game (14,533 functions) |
| EE kernel HLE: threads, semaphores, interrupts, alarms, timers | working |
| SIF / IOP: loadfile, fileio, cdvdfsv, padman, mcserv, EZMIDI file loads | working |
| Graphics: VIF1, VU1 (recompiled to C, interpreter fallback), software GS (multithreaded) | working; game logic at 60 fps incl. battles, ~25-30 frames drawn (frame skipping) |
| Input: keyboard and XInput controller | working (no remapping yet) |
| Memory card | host folders (`saves\mc0` next to the exe), load and save work |
| Sound | music (BGM streams); sound effects and voices not yet |
| Movies, VU0 microprograms | not started (not needed so far) |
| GPU renderer | planned (see the roadmap) |

## Running

Put your disc image in `place_game_iso_here/` (it is found automatically), then
run the program. The window title shows the frame rates (vblanks, game frames,
frames drawn). Keyboard: arrows, Enter = Start, Backspace = Select,
Z/X/A/S = Cross/Circle/Square/Triangle, Q/W = L1/R1, 1/2 = L2/R2.

## Building

Requirements: Windows 10/11 x64, Python 3.12+, CMake 3.25+, Ninja, and
[llvm-mingw](https://github.com/mstorsjo/llvm-mingw) 20260922 (ucrt, x86_64)
unpacked into `tools/toolchain/`.

```sh
tools/build_from_iso.sh "path/to/Eternal Poison (USA).iso"   # -> build/Release/eternal-poison.exe
build/Release/eternal-poison.exe
```

That one command takes only the executable out of your ISO, recompiles it
and builds. The program
reads all game data from the ISO at run time; nothing from the disc is stored
in the repository or copied out. The executable must be the retail one
(PCSX2 CRC `2BE55519`).

The steps separately: `tools/extract_disc.py <iso> build/disc --elf-only`,
`recomp/codegen.py build/disc/SLUS_217.79 generated`, `tools/build.sh`.

Debug switches are listed in `docs/STATUS.md`; the log also goes to `ep.log`.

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
  kernel (`kernel.c`), SIF (`sif.c`), the IOP modules in high level (`iop_*.c`),
  audio (`audio.c`), and the graphics chips in `gs/` (GS, GIF, VIF1, VU1).
- `tools/`: build scripts, `gsreplay` (renders PCSX2 GS dumps with this GS),
  `vudis.py` (VU disassembler), `mcd.py` (PS2 memory card images), profilers.

The design follows the same split as
[ico-pc](https://github.com/nathanialf/ico-pc) (game code compiled natively,
hardware and Sony libraries replaced underneath), except that the game code is
recompiled instead of decompiled.

## Legal

Eternal Poison is © Flight-Plan / Atlus. This project is not affiliated with
them or with Sony Interactive Entertainment.
