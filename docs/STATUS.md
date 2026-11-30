# Status and handoff

Read this first when resuming work (also after a context reset). The general
method and every solved pitfall are in `../PS2_PORT_PLAYBOOK.md` (one level up,
outside this repo). Keep this file current: update "Where things stand" and
"Resume here" whenever a piece lands.

## Where things stand (2026-11-30)

| Area | State |
| --- | --- |
| Recompiler (`recomp/`) | complete for this game: 14,495 functions, all 227 switch tables, never-returning functions, far lui/addiu, secondary entries; `config/extra_functions.txt` collects run-time misses |
| EE kernel HLE (`runtime/src/kernel.c`) | threads on fibers, semaphores, INTC/DMAC handlers, alarms, SDK kernel patches skipped, Deci2 kputs to log |
| SIF / IOP HLE | SIF cmd + RPC with reply latency; loadfile, iopheap, fileio (Sony async protocol), cdvdfsv, EZMIDI file loads (`iop_ezmidi.c`), padman (libpad 4.0, XInput/keyboard/`EP_PAD_SCRIPT`), mcserv (version + GetInfo only) |
| Disc | read from the ISO at run time (`iso.c`, path from `build/<cfg>/ep.ini` or `EP_ISO`) |
| Boot | reaches the title screen logic: memory card check, ~12 s intro, title music starts, main loop at 60 Hz reading the pad. **Nothing is displayed yet.** |
| GS (`runtime/src/gs/gs.c, gs_mem.c, gif.c`) | software rasterizer, verified: the 3 PCSX2 GS dumps (title, opening movie, battle) render like PCSX2's screenshots via `tools/gsreplay` |
| VIF1 / VU1 / window | **in progress** (see below) |
| Sound (SPU2, EZMIDI sound commands), movies (IPU), VU0 micro, memory card file ops | not started |

## Resume here: connect the game's graphics to the GS

All of the game's drawing goes through **PATH1 = VU1 `XGKICK`** (PCSX2 dump
path index 3 = Path1New). So the order is:

1. **`runtime/src/gs/vif.c` — written, NOT committed, NOT compiled yet.** Missing
   pieces before it builds:
   - headers `runtime/include/vif.h` (`vif1_reset`, `vif1_write(q, qwc)`,
     `vif1_top`, `vif1_itop`, `dma_run_chain(chcr, madr, qwc, tadr, vif, sink)`,
     `dma_ram_base()`, `dma_spr_base()`) and `runtime/include/vu1.h`
     (`g_vu1_mem`, `g_vu1_code`, `vu1_run(addr)`, `vu1_tpc()`);
   - `memory.c` names VU1 data memory `g_vu1_data` — vif.c uses `g_vu1_mem`; pick one;
   - add `vif.c` (and `vu1.c`) to `ep_gs` in `CMakeLists.txt`; `dma_ram_base/
     dma_spr_base` must be provided by the runtime (g_ram, g_spr) and by gsreplay.
   - Review before trusting: the UNPACK fill/mask logic (`fill` handling is a
     guess: on hardware the mask decides what fill cycles write; without a mask
     fill cycles write ROW? check PCSX2 `VifUnpack`), V2/V3 z/w handling,
     and DIRECT is handled in both `vif1_write` (with qword alignment) and
     `vif_cmd` (dead path; remove one). TTE sends the tag's upper 64 bits as
     two VIF codes.
2. **`runtime/src/gs/vu1.c` — not written.** VU1 micro interpreter. Decisions:
   - 64-bit instructions: upper word = high 32 bits (I/E/M/D/T flags in bits
     31..27; ops numbered like the VU0 macro table in `recomp/r5900.py`
     VU_SP1/VU_SP2), lower word = low 32 bits. Lower opcodes (bits 31..25):
     `00` LQ, `01` SQ, `04` ILW, `05` ISW, `08` IADDIU, `09` ISUBIU, `10` FCEQ,
     `11` FCSET, `12` FCAND, `13` FCOR, `14` FSEQ, `15` FSSET, `16` FSAND, `17` FSOR,
     `18` FMEQ, `1A` FMAND, `1B` FMOR, `1C` FCGET, `20` B, `21` BAL, `24` JR, `25` JALR,
     `28` IBEQ, `29` IBNE, `2C` IBLTZ, `2D` IBGTZ, `2E` IBLEZ, `2F` IBGEZ,
     `40` = special: funct (bits 5..0) `30` IADD, `31` ISUB, `32` IADDI, `34` IAND,
     `35` IOR; funct `3C..3F` = special2 with index (bits 10..6)<<2 | funct&3:
     `30` MOVE, `31` MR32, `34` LQI, `35` SQI, `36` LQD, `37` SQD, `38` DIV, `39` SQRT,
     `3A` RSQRT, `3B` WAITQ, `3C` MTIR, `3D` MFIR, `3E` ILWR, `3F` ISWR, `40` RNEXT,
     `41` RGET, `42` RINIT, `43` RXOR, `64` MFP, `68` XTOP, `69` XITOP, `6C` XGKICK,
     `70` ESADD, `71` ERSADD, `72` ELENG, `73` ERLENG, `74` EATANxy, `75` EATANxz,
     `76` ESUM, `78` ESQRT, `79` ERSQRT, `7A` ERCPR, `7B` WAITP, `7C` ESIN, `7D` EATAN,
     `7E` EEXP. Fields: dest 24..21, ft/it 20..16, fs/is 15..11, fd/id 10..6;
     imm11 = bits 10..0 signed (LQ/SQ/ILW/ISW offsets, branch offset in
     8-byte units from pc+8); imm15 (IADDIU/ISUBIU) = bits 24..21 <<11 | 10..0;
     imm5 (IADDI) = bits 10..6 signed; imm24 (FC*) = bits 23..0; imm12 (FS*) =
     bit 21 <<11 | 10..0. Verify against PCSX2 `VUops.cpp` if anything renders wrong.
   - Execute upper and lower of a pair against the same old register values;
     write both; if both write the same VF register, the upper result wins.
   - **Model Q and P latency** (DIV/SQRT 7, RSQRT 13, EFU per op): results become
     visible after N pairs; WAITQ/WAITP and a new DIV complete them. Count one
     cycle per pair plus FMAC stalls (a read of a VF register written < 4
     cycles ago stalls until ready). Optimised microcode depends on this.
   - Branches have a delay slot; a branch reading a VI register written by the
     immediately preceding instruction sees the old value (PCSX2 mVU "VI backup").
   - E bit: the program ends after the following pair. I bit: the lower word is
     a float loaded into I.
   - MAC/status/clip flags: implement MAC + clip first (FMAND, FCAND, FCEQ, FCGET, CLIP).
   - XGKICK: GIF PATH1 from VU1 memory at `vi[is]*16` until EOP (`gif_transfer(1, ...)`).
   - XTOP/XITOP read `vif1_top()/vif1_itop()`.
3. **Hook into the runtime** (`runtime/src/hw.c`): `dma_handlers[1]` (VIF1) and
   `[2]` (GIF) call `dma_run_chain` with sinks `vif1_write` / GIF PATH3; writes
   to `0x12000000..` (GS privileged: PMODE 0x00, SMODE2 0x20, DISPFB1 0x70,
   DISPLAY1 0x80, DISPFB2 0x90, DISPLAY2 0xA0, BGCOLOR 0xE0, CSR 0x1000, IMR
   0x1010) must update `g_gs_priv_regs`; `gs_event_hook` (SIGNAL/FINISH) sets
   CSR bits and raises INTC cause 0 when IMR allows (the game installed a GS
   interrupt handler at 0x1b3560). The GIF FIFO (0x10006000) writes go to PATH3.
4. **Window**: Win32 window + GDI `StretchDIBits` of `gs_display()` at every
   vsync (no new dependencies); keyboard input already works when focused.
5. Test: `tools/build.sh Diag`, run, expect the title screen. Compare with
   `build/ref/out/20261129221054_*.png` (the dump replay of the same screen).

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
