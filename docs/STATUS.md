# Status and handoff

Read this first when resuming work (also after a context reset). The general
method and every solved pitfall are in `../PS2_PORT_PLAYBOOK.md` (one level up,
outside this repo). Keep this file current: update "Where things stand" and
"Resume here" whenever a piece lands.

## Where things stand (2026-11-30, later)

| Area | State |
| --- | --- |
| Recompiler | complete for this game (see playbook section 5) |
| EE kernel HLE | threads, semaphores (PollSema/errors return **-1** as the EE kernel does), INTC/DMAC handlers, alarms, SDK patches skipped |
| Hardware | timers with compare/overflow interrupts (DelayThread and the SDK alarms need them), delayed interrupts (`hw_raise_intc_later`), DMAC, vsync |
| SIF / IOP HLE | loadfile, iopheap, fileio, cdvdfsv, EZMIDI file loads, padman, mcserv (version + GetInfo) |
| GS | software rasterizer, verified on 3 PCSX2 dumps (`tools/gsreplay`) |
| VIF1 / VU1 / window | **built and connected** (`runtime/src/gs/vif.c, vu1.c`, `runtime/src/gfx.c`): DMA chains (TTE), VIF commands, UNPACK per PCSX2, DIRECT, MPG, MSCAL; VU1 interpreter with Q/P latency; FINISH latches CSR and raises the GS interrupt 4 ms later; Win32 window (GDI). **VU1 has not run yet** (no MSCAL reached) |
| Boot | loads the intro assets (Atlus logo, status icons, `/battle/st_eff/DI`, `seal_000.upm`) then the **intro scene stalls**: screen black, frames run, nothing but clears drawn |

## Resume here: why the intro scene stalls

Facts established:
- Frame function `f_001db048(a0 = game object 0x487810)` runs the scene only when the GS
  FINISH interrupt handler (`0x1b3560`, measures draw time with timer 0) has set flag
  `gp-21756`. With `EP_NO_GS_IRQ=1` the flag never sets, scenes never update, and a separate
  timer moves the game to the title after ~12 s (title assets load) - but nothing renders then
  either (only 1 VIF1 DMA). So the FINISH interrupt is correct and needed.
- With it, after `seal_000.upm` the main thread loops in `0x1da450 -> 0x1cb910 -> 0x1ca048 ->
  0x1c9d48` (pool/list initialisation) ~60% of the time (`EP_SAMPLE=0.02` profile), only
  per-frame RPCs (pad, EZMIDI 0x401), no VU1 program started, no further loads.
- Scene callback `0x487810+1336` is null in this state.
Next ideas, in order:
1. Read `0x1da450` / `0x1cb910` (what the main loop does per scene) and find the intro
   scene's state variable and its wait condition (`EP_BREAK`, `EP_WATCH`).
2. Suspects: an EZMIDI status/callback (the IOP calls EE server 0x12349 functions 0x8001..7 to
   report sound/stream events; the HLE never does), an IPU/movie path, a VU1/VIF status
   register poll.
3. PCSX2 can show the expected path: a savestate taken during the intro (ask the user).

## New debugging switches (runtime)

`EP_SHOT=s1,s2` screenshots (`shot_N.png`, also both frame buffers), `EP_HEADLESS=1` no window,
`EP_GS_DEBUG_FRAME=N` primitive listing for vsync N, `EP_TRACE_VIF=1` VIF commands + DMA tags,
`EP_BREAK=hexaddr` (Diag) registers + stack on entry, `EP_WATCH=a,b` guest words every 5 s,
`EP_SAMPLE=seconds` sampling interval, `EP_NO_GS_IRQ=1` / `EP_NO_TIMER_IRQ=1` isolation tests.

## Graphics path notes

- VU1 (`runtime/src/gs/vu1.c`): upper and lower read old registers, upper wins on the same
  VF; Q/P latencies (DIV/SQRT 7, RSQRT 13, EFU per op) counted in pairs plus FMAC stalls;
  branch VI hazard; E bit ends after the next pair; I bit loads I. MAC/clip flags update at
  once (no 4-cycle latency yet): revisit if VU1 output looks wrong. Opcode table: PCSX2
  `VUops.cpp`, or the lists in `recomp/r5900.py` (upper ops share the VU0 macro numbering).
- VIF1 stream framing: leftovers are carried from a quadword boundary so DIRECT data lands
  quadword-aligned; with CHCR.TTE the tag's upper 64 bits are VIF codes.
- DMAC CHCR bit 0 = 1 means *from* memory (the normal direction for VIF1/GIF).
- Not yet: PATH3 masking (MSKPATH3), GS readback (TRXDIR 1), VIF1 STAT/interrupts (MARK, IRQ bit),
  MFIFO, a GPU backend (the software GS does ~30 fps on the intro's full-screen passes).

## Map

- `recomp/`: `r5900.py` decoder, `program.py` function discovery, `codegen.py` C generator.
- `runtime/include/ps2cpu.h`: Cpu struct and inline ops used by generated code.
- `runtime/src/`: `main.c`, `kernel.c` (EE kernel, syscalls, scheduler, stall detector,
  `EP_SAMPLE`), `hw.c` (registers, timers, DMAC, vsync), `memory.c`, `sif.c` (SIF cmd/RPC),
  `iop_*.c` (HLE IOP servers), `iso.c`, `vu0.c` (VU0 micro: stub), `gs/` (GS, GIF, VIF).
- `tools/`: `build.sh [Release|Debug|Diag]`, `build_from_iso.sh`, `extract_disc.py`,
  `mcd.py` (memory cards), `gsdump.py` + `gsreplay.c` + `pngtool.py` (GS testing).
- Reference data (git-ignored): `build/ref/state/` (unzipped savestate),
  `build/ref/gsdumps/*.gs` (decompressed GS dumps), `build/ref/out/` (renders).
  The user's captures are in `../logs/` (PCSX2 savestate, memory cards, GS dumps with PNGs).
- PCSX2 reference sources fetched for layout checks (scratchpad, may be gone):
  GSState.cpp (dump format), GSTables.cpp, GSLocalMemory.h, GSClut.cpp.

## Debug switches

`EP_TRACE=1` syscalls, `EP_TRACE_RPC=1` RPC calls, `EP_SAMPLE=1` thread dumps every 2 s
(Diag build shows guest call stacks), `EP_DUMP_EZMIDI=1` EZMIDI request buffers,
`EP_PAD_SCRIPT="t:button,..."`, `EP_ISO=path`. gsreplay: `GS_DEBUG=1|2`,
`GS_PROBE=x,y`, `GS_TEX=tbp,tbw,psm,w,h`, `GS_VRAM_OFF` (default 425).
