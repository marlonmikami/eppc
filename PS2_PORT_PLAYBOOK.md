# PS2 → PC port playbook

How we take a PlayStation 2 game from a disc image to a native Windows program
by **static recompilation**, then decompile it gradually. Written from the
Eternal Poison port (`eppc/`, first game done this way); update it
whenever a step changes or a new pitfall shows up (see [Lessons log](#lessons-log)).

Who does what: **you** (the owner) supply the disc, run PCSX2 captures and
playtest; **Claude** does the analysis, code and debugging. Each phase lists
what Claude needs from you.

---

## 0. Before starting a new game

What to copy from this repository and how to set up the new one: `docs/NEW_PORT.md`.

Answer these first; they decide how hard the port is.

| Question | How to check | Why it matters |
| --- | --- | --- |
| Which disc/region? | `SYSTEM.CNF` (`BOOT2` line) | the executable name and the serial |
| Is there already a decomp/port? | search GitHub / decomp.dev for the title and serial | reuse beats redoing |
| Symbols in the ELF? | `.symtab` section, or a debug build on a demo disc | names make everything faster |
| C or C++? compiler? | `.gcc_except_table`/`.eh_frame` → C++; strings like `GNU`, `PsIIlibXXX 3000` → SDK version | C++ adds vtables and RTTI (`N5EVENT5EventE` strings give class names) |
| Code size | `.text` size | 1 MB is a small game, 3 MB+ a big one |
| Overlays / code loaded at run time? | code-like data in big `.DAT` files, `LoadExecPS2` calls | each overlay must be recompiled too |
| IOP modules | `MODULES/*.IRX` on the disc, module names in a savestate's IOP RAM | decides the IOP work (sound especially) |
| Graphics path | GS dump: transfers on path 1/2/3 | path 1 (VU1 `XGKICK`) means a VU1 implementation is needed |
| Movies | `.PSS`/`.IPU` files, `sceMpeg` strings | an MPEG-2 player is needed |

## 1. Set up (once per machine)

Windows has no MSVC here; everything builds with **llvm-mingw** (a
self-contained clang + MinGW-w64 UCRT).

- Python 3.12+ (`python`), Git (Git Bash is the shell Claude uses).
- `winget install LLVM.LLVM Kitware.CMake Ninja-build.Ninja`
- llvm-mingw **20260922** `ucrt-x86_64` zip from
  `github.com/mstorsjo/llvm-mingw/releases` → `<repo>/tools/toolchain/` (git-ignored).
  Prefer releases at least two weeks old.
- `pip install --user zstandard` (to read PCSX2 GS dumps).
- PCSX2 (`D:\Projects\PCSX2`) with a BIOS dumped from your own console.

## 2. Phase plan

| # | Phase | Done when | Claude needs from you |
| --- | --- | --- | --- |
| 1 | Extract the disc, identify the ELF | ELF SHA-1 pinned in `extract_disc.py` | the ISO path |
| 2 | Decode every instruction | `analyze.py` reports 0 invalid | — |
| 3 | Find functions + switch tables | 0 jump tables unresolved, 0 jumps to unknown targets | — |
| 4 | Generate C, build | `tools/build.sh` links | — |
| 5 | Boot crt0 → `main` | static constructors run, game prints its own TTY output | — |
| 6 | SIF + IOP (modules, CD, pad, memory card) | game passes its loading screens with no graphics | boot log from PCSX2 (optional), a savestate |
| 7 | GS + VIF1/VU1 renderer | GS dumps replay to match PCSX2 screenshots | GS dumps of key screens |
| 7b | Performance: threaded GS, async display, VU1 recompiler (sections 10-11) | 60 game fps in the heaviest scenes | playtesting |
| 8 | Sound (SPU2 + IOP sound modules) | music and effects play | nothing (savestate helps) |
| 9 | Movies (IPU/PSS) | FMVs play | — |
| 10 | Input, saves, options, widescreen | playable start to end | playtesting, memory card files |
| 11 | Gradual decompilation | — | — |

## 3. Commands (Eternal Poison names; replace the serial)

The whole build from a disc image, with no game data stored anywhere:

```sh
tools/build_from_iso.sh "<game>.iso"     # executable only -> C -> exe; ISO path into ep.ini
```

The pieces:

```sh
python tools/extract_disc.py "<game>.iso" build/disc        # disc -> build/disc/
python recomp/analyze.py build/disc/SLUS_217.79              # opcode stats, rough function list
python recomp/program.py build/disc/SLUS_217.79              # function/jump-table report
python recomp/codegen.py build/disc/SLUS_217.79 generated    # C into generated/
tools/build.sh                                                # -> build/Release/Eternal Poison Recomp.exe
"./build/Release/Eternal Poison Recomp.exe"                            # log also in game.log
EP_TRACE=1 "./build/Release/Eternal Poison Recomp.exe"                 # log every syscall
python tools/mcd.py Mcd001.ps2 [--extract dir]                # list/extract memory card saves
```

Starting a new game: copy `recomp/`, `runtime/`, `tools/`, `CMakeLists.txt`
from the latest port into a new repo. The recompiler and most of the runtime
are game-independent; game-specific bits are the ELF name/hash, the
RPC servers the game binds, and any per-game workarounds (keep those in
clearly marked places).

## 4. Captures from PCSX2 (what to ask the owner for)

Menu names move between PCSX2 versions; describe what you see if they differ.

- **Replaying GS dumps** with the port's own GS: `python tools/...` to
  decompress (`zstandard`), then `gsreplay dump.gs out` writes each displayed
  frame as PNG. Debug: `GS_DEBUG=1|2` (every primitive, vertices, CLUT),
  `GS_PROBE=x,y` (one pixel through the pipeline: texel, index, depth test),
  `GS_TEX=tbp,tbw,psm,w,h` (view a texture's raw contents). Compare with
  `tools/pngtool.py crop/diff`. **The VRAM in a version-9 state block starts at
  byte 425** (registers 4+15×8, 2 contexts×12×8, 6×8 vertex, transfer state 52).
  A check: CLUT palettes made of alpha ramps only look clean at the right offset.
- **Savestate** (F1 to save; `sstates/*.p2s`). A zip holding `eeMemory.bin`
  (32 MB), `iopMemory.bin` (2 MB), hardware registers, VU memory, GS state.
  Use it for: the IOP module list (strings in `iopMemory.bin`), known-good RAM
  to compare against, VU microcode.
- **GS dump** (Settings → Hotkeys → "GS Dump" single frame; `snaps/*.gs.zst`
  plus a `.png`). Format: `u32 0xFFFFFFFF, u32 header_len`, header
  (`state_version, state_size, serial_off, serial_len, crc, shot_w, shot_h,
  shot_off, shot_len` + serial + screenshot), then `state_size` bytes of GS
  state (incl. 4 MB VRAM), 8 KB privileged registers, then packets: `0`
  transfer (`u8 path, u32 size, data`), `1` vsync (`u8`), `2` read FIFO
  (`u32`), `3` registers (8 KB). The renderer's test vectors.
- **Memory card** (`memcards/Mcd001.ps2`, 8 MB with ECC). Read with
  `tools/mcd.py`.
- **Boot log**: enable EE and IOP console output + file logging (advanced
  settings) → `logs/emulog.txt`. Only useful if those options were on.
- **PCSX2's patch file for the game**: `resources/patches.zip` →
  `<SERIAL>_<CRC>.pnach`. Gives widescreen/no-interlace addresses for free.
- **GameDB entry**: `resources/GameIndex.yaml` lists the fixes PCSX2 needs for
  the game (FPU clamping, GS hacks): hints about precision the port needs.

## 5. Recompiler rules that matter (keep in sync with the code)

Function discovery without symbols (`recomp/program.py`):
1. Seeds: entry point, `jal` targets, `.ctors`/`.dtors` entries (always),
   data words pointing into `.text` (only if right after a function-ending
   instruction), and addresses built in code by `lui`+`addiu`/`ori`
   (callbacks, thread entries; **a delay slot still belongs to the
   sequence**).
2. Drop pointer seeds that a branch of the preceding code crosses (data that
   only looks like an address). **Except** a `j` to an instruction that opens
   a stack frame (`addiu sp, sp, -N`): that is a tail call. GCC emits thunks
   `addiu sp,-16; sd ra; ld ra; j func; addiu sp,16` right after the function
   they jump back to; without this exception they are dropped and crash at
   run time as "no recompiled function" (Eternal Poison: 43 of them).
3. Tail calls: `j`/branch targets outside the jumping function that sit right
   after a terminator are function starts.
4. Code after `jr ra`/tail-call `j` that no branch reaches starts a new
   function. Rules 3 and 4 run to a fixed point together.
5. Jump tables: forward constant propagation over ~24 instructions before
   `jr` (lui/addiu/addu/lw), bound from `sltiu`. Expect **all** non-`ra` `jr`s
   to be switch tables in GCC code; anything else is a real indirect jump.
6. Jumps into the middle of another function (shared epilogues) get a
   **secondary entry point**: a copy of the function entered at that label.
7. C++ games: **`.eh_frame` FDE starts are exact function starts**: seed them
   (Eternal Poison: +180 functions the other rules missed). Each landing pad in
   `.gcc_except_table` is a secondary entry point, and the unwinder's
   `__builtin_eh_return` (MIPS: `jr ra` with `addu sp, sp, v1` in the delay slot,
   ra overwritten with the pad) must jump back to the owning function's C frame
   (docs/CPP_EXCEPTIONS.md: resume records + a setjmp / longjmp of your own that saves
   every callee-saved register; not `__builtin_longjmp`, see the 2026-12-12 lesson).

Code generation (`recomp/codegen.py`): evaluate the branch condition, then the
delay slot, then jump; likely branches run the slot only when taken; label
the delay slot separately if something jumps straight to it; `jal` = C call,
`jalr` = table lookup, `jr ra` = return, backward branches tick a budget so
busy-waits let interrupts in.

## 6. Runtime pitfalls already solved (check these first on a new game)

| Symptom | Cause | Fix |
| --- | --- | --- |
| `SetSyscall` then a search over `0x80000000-0x80080000` | SDK `_InitSys` looks for the kernel's syscall table | keep a real syscall table in kernel RAM (`0x80020000`); dispatch reads it |
| `SetSyscall(0x5b, 0x8007xxxx)` and calls into kernel memory | SDK kernel patches (alarm, thread, OSD) copied into kernel RAM | skip handlers that point into kernel memory; return 0 |
| InitAlarm copies kernel code | it checks timer 3 MODE bit 8 to see if already installed | start T3 MODE at `0x0180` |
| OSD patch installs | Set/GetOsdConfigParam must round-trip the value | store it; English = `1<<16` |
| `eret` in game code | kernel-mode trampolines (`mtc0 ErrorEPC=ra; eret`) | treat as return when the target is `ra`; Status is **global** |
| Endless `Deci2Call(4)` | printf to the debugger link | `Deci2Call` open fails (-1); `kputs` (0x10) goes to the log |
| SIF init spins on `SifGetReg(4)` | waits for IOP boot flags | SMFLG reads `SIFINIT|CMDINIT|BOOTEND` (0x70000) |
| `sceSifInitRpc` spins after INIT_CMD opt 1 | waits for **software register 0** (Sony), not 2 | reply `SET_SREG {index 0, value 1}` |
| IOP reset packet | `{hdr, arglen, mode, "rom0:UDNL ...IOPRP300.IMG"}` | log, keep IOP "booted" |
| Syscall `0x6b` | `SifStopDma` | no-op |
| Module loads never happen, no error shown | Sony's loadfile client asks RPC function 255 for the version and compares it as text | reply the ASCII string `"3000"` (SDK 3.0 IOP) |
| A higher-priority thread spins on an RPC forever | the HLE IOP answered instantly, so the thread never blocked and lower-priority threads (module loaders, servers) never ran | deliver IOP replies after a latency (~200 µs) as a timed event |
| "call to 0x... no recompiled function" | a function only reached through a pointer the analysis missed | the runtime appends it to `config/extra_functions.txt`; regenerate and rebuild. Then find why it was missed and extend discovery (section 5) |
| Game never reads its data files; boot ends in a quiet frame loop | `sceCdGetDiskType` (cdvdfsv S-command 3) answered 0, so the game skipped the disc | answer `0x14` (PS2 DVD) |
| `sceOpen` etc. never return | **Sony SDK 3.0 fileio is asynchronous**: the RPC reply only means "accepted" (nonzero); the result goes into a slot block in EE memory (address from function 255) followed by SIF command `0x80000011` | block: `+0 sema, +4 fn, +8 dest, +12 size, +16 data`; requests: `+0 sema, +4 dest, +8 size, +12 fd, +16..` args (open: `+12 mode, +20 path[1024]`) |
| fileio/libpad/libmc init then "version mismatch" | each Sony client asks its module's version with RPC function 255 or similar | answer the version the EE library expects (loadfile/fileio: `"3000"`) |
| Vsync wait (`INTC_STAT` bit 2 poll) spins forever | the kernel cleared INTC_STAT after running the handlers | leave INTC_STAT bits for the game to clear; delivery is edge-based anyway |
| Data file "decode failed", game calls `exit` | a game-specific loader's offsets are in sectors, not bytes | check the archive index (`.HED`) against the request; look for a known magic in the data |
| A thrown C++ exception ends in `std::terminate` / `abort`; then `Exit` dies on syscall 0x56 (`SetTLBEntry`) | the recompiled unwinder's `__builtin_eh_return` became a C return; the TLB syscall is only `Exit`'s cleanup | resume landing pads (section 5 rule 7); TLB syscalls 0x55-0x59 as no-ops; log a non-zero `Exit` as fatal |
| Functions after `jal abort`/`_Unwind_Resume` missed | calls to never-returning functions end a function too | detect them: most of their call sites are followed by a prologue (`addiu sp, sp, -N`) |
| A bogus function start splits a function (switch labels undeclared in generated C) | weak pointer seeds (data/code-built) inside a real function | check branch/switch crossings in both directions across the whole region between trusted starts |
| A task thread is deleted while still queued; two threads share a stack | `PollSema` returned the IOP error code (-419); EE game code compares with **-1** | EE kernel errors are -1 |
| `DelayThread` / alarms never return | the SDK's alarm library runs on **timer compare interrupts** (here timer 2, INTC 11) | model timer COUNT/COMP/MODE with CMPE/OVFE interrupts and EQUF/OVFF flags (write 1 clears) |
| Nothing reaches the GS though DMAs are kicked | CHCR bit 0 (DIR) = 1 means *from* memory | check the direction bit the right way round |
| VIF stream misparsed after a DIRECT (opcodes like 0x41) | DIRECT data starts at the next stream quadword; carrying leftovers lost the alignment | carry from a quadword boundary + offset |
| Frames run but the scene never updates / rendering skipped | the frame loop waits for the GS FINISH interrupt (handler sets a flag, measures draw time with timer 0) | latch FINISH in CSR, raise INTC 0 per `GsPutIMR` mask, a few ms after the DMA |
| Scene logic runs but lags; game counts "frames over budget" | software GS on the EE thread is slower than 60 fps, and the game measures draw time | draw on worker threads (queue + row bands); the EE only waits at transfers/display |
| Globals after a buffer turn to 0xFF, later crash far away | VIF carry buffer was fixed-size; one DMA block was bigger | size buffers from the data (a DMA block can be ~1 MB); use lldb write watchpoints to find the writer |
| Tearing line in motion; or, with tearing off, the game crawls when the window is hidden | Present with ALLOW_TEARING tears; without it, flip-model Present blocks when its queue is full (a hidden window never drains it) | vsync option: Present(0, DXGI_PRESENT_DO_NOT_WAIT) without ALLOW_TEARING; a full queue drops the frame |
| "Failed to save" on the memory card, yet the save is there | libmc write = unaligned head (<=16 bytes, in the request) + `size` bytes from the buffer; the server returned only `size` | write and return head + size |
| A jingle (level up, victory) repeats forever over the music | streams were always looped; one-shot files end with ADPCM flag 1 (end, no repeat) then a flag-7 block, looping music has flag 2 (repeat) on every block | look for flag 1 near the end at stream start; stop there and report the stream done |
| Music loop has a gap; the intro repeats | stream files are an intro + a loop body, each padded with all-zero ADPCM blocks; the loop point is the start of the last section | find the padded chunks (all-zero header and data), skip the padding, loop to the last section |
| Garbage sound ("snorting") or sounds that never stop | a stop command read as a play request: drivers reuse the request buffer, so a stop carries the previous request's file name and size | decode every command number from the driver's dispatch table instead of guessing from the payload; take slots from the field the driver reads |
| A movie never starts (black, threads polling the IOP) | the movie player waits on the sound driver's stream status for the movie's audio | read the driver's handlers for the status commands; a flag meaning inverted can hide for a long time (EP: 0x205 is 1 while playing) |
| Movies drift ahead of their sound | the player waits for a count of display lines (timer in HBLANK mode) a little under two vblanks and relied on the console's slowness for the rest | log pictures, vblanks and sound samples together; an exact interval in lines names the timer; patch the wait to 525 lines from when the last picture was due (EP: `movie_pace`) |
| Movie decodes the first frame, then garbage | IPU IDEC must stop at the start code's 00 00 01 prefix (byte-aligned) and IVF/QST come from IPU_CTRL (set per frame by the game) | docs/IPU.md |
| Occasional single black frames, more when the host is slow | the game skips drawing its scene when the previous GS FINISH came late, then flips an undrawn buffer | GPU GS: keep the previous picture if a flipped buffer has far fewer primitives and is black (docs/GPU_RENDERER.md section 6) |
| Game logic silently finds nothing (no attack range, idle AI) while data matches the emulator | **FPU exponent 255 is a normal number on the R5900/VU**: games seed max searches with `0xFFFFFFFF` (= -3.4e38 there); on x86 it is NaN and every compare is false | read operands with exponent 255 as +-FLT_MAX (`fpu_in`), like denormals as 0 |
| 3D output collapses to one point, Q = FLT_MAX | EE-side VU0 macro code: **vf0 must be (0,0,0,1)** in every context; VDIV by vf0.w gave 0 | initialise vf0 for each thread/interrupt Cpu; never let writes reach it |
| Cross products are zero | OPMSUB uses the same component products as OPMULA (`acc.x - fs.y*ft.z`, ...) | check every VU op against PCSX2 VUops.cpp, not memory |
| Culling/visibility code always takes one branch | VU0 macro ops must update MAC (zero/sign per field) and STATUS; EE code reads them with `cfc2 $vi17/$vi16` | set flags in the FMAC helpers (not MAX/MINI/FTOI/ITOF/MOVE) |
| Large/partly off-screen polygons missing (VU1 clipping rejects them) | VU1 branch "VI delay" applied to flag ops: a branch right after FCOR/FCAND/FSAND/FMAND must see the new VI01 | only integer ALU/load results get the old-value branch quirk |
| Black frames, game draws empty frames periodically | the game draws a scene only if the GS FINISH interrupt of the previous frame arrived; the EE thread waited for the GS (present, uploads) and ran late | never block the EE on the GS: async display capture in queue order, uploads as queue jobs, frame skipping when the GS is behind |
| Random black blocks in textures with a threaded GS | a texture area reused as a render target later in the same frame (write after read) | track texture read ranges of queued primitives; barrier before writing there |
| "no recompiled function" for vtable targets right after `jal X; nop` | X never returns (std::terminate wrapper, fatal exit) but has few callers | structural rule: a callee that reaches a call followed by another prologue before any jr/j never returns |
| A second chunk of a big file repeats the first | the game's loader passes a byte position inside the file (EZMIDI +0x0c) | dump the request words of consecutive loads of the same file |
| Pad never reads buttons; the game stays in "pad setup" | libpad (4.0) reads results of SetMainMode/actuator/info commands from reply **word 5**, others from word 3 | write the result to both |
| Every frame drawn twice (double primitives vs PCSX2), outlines/halos from stale alpha in the undrawn buffer | after a source chain the DMAC leaves TADR on the END tag (refe: past it) and MADR at the data end; games restart the channel without setting TADR ("continue") to flush | write TADR/MADR back after every chain (EP: vif.h dma_run_chain); compare primitives per vblank with a PCSX2 GS dump |
| (same family, not yet seen) a game polls how far a DMA got, or reads how a chain ended | the DMAC leaves MADR/TADR/QWC and CHCR.TAG (bits 16-31: the last tag's upper half) at the transfer's end state; a port that completes DMAs at once but leaves the registers as written hands the game a stale picture | for every channel you model, write back MADR, TADR, QWC (0) and CHCR.TAG exactly as the hardware would (PCSX2 Dmac.cpp / the EE User's Manual DMAC chapter); EP status: docs/STATUS.md 'DMA register state' |
| Scripted test runs go differently only while someone plays on the same PC | XInput (and GetAsyncKeyState) read devices whatever window has the focus; the test ignored only the keyboard | scripted runs read no live input at all: no XInput, no keys |
| A threaded software GS changes a few pixels from run to run | 4-bit texel writes are half a byte; workers splitting an upload row by row share bytes across rows | split uploads in block-high (16-row) groups; check with dumps: workers vs one thread, GS memory byte for byte |
| The game "crashes" on L1+R1+Select+Start (or its own reset combo) | SoftReset = LoadExecPS2 of its own ELF, checked every frame | ask the owner; Eternal Poison: switch the combo off with a code patch on the check (accidental presses; the port's menu restarts) |

## 7. Debugging tools in the runtime

- **Texture map before editing any texture** (2026-12-08; docs/TEXTURE_MAP.md):
  `EP_TEXMAP=1` traces every drawn texel back to the loaded file and picture (uploads
  matched by content, kept as rectangles on GS memory pages; no per-byte marks, the
  game streams textures), at each script shot. `tools/texmap.py` turns runs into a
  map: sprites per screen, screens per sheet area, free room. Game-neutral except
  the sprite-table reader. Its work runs on a worker thread: hooks on the game
  thread changed the game's timing and the routes went elsewhere. Search an upload
  in the files from a byte that differs from its neighbours: anchored on a dark
  row's first byte the search never finished (every dark byte of every file).

- **VU1 runs offline** (`tools/vu1replay.c`, docs/VU1_RECOMPILER.md): the game saves
  selected VU1 program runs (`EP_VU1_SAVE_RUNS`, by image/entry/debug frame), the tool
  reruns them with the same core and lists kicks / traces pairs. Try a VU1 fix in
  seconds instead of replaying the game; build the tool with changed core constants
  to test a hypothesis (flag latency 0 vs 4 reproduced the shadow bug).
- **Diag build tools for "the game skips something"** (2026-12-01): `EP_BREAK=a,b,c`
  logs the first 3 entries of each listed guest function (registers, the 48 bytes
  each argument register points to, the guest call stack) and every function's
  entry count at exit; `EP_BREAK_SKIP=N` logs entries N+1..N+3 instead (late,
  in-scene calls). Functions never entered are the interesting ones.
  `EP_WATCH_WRITES=addr,len` logs every guest write into a RAM range with the
  value and the writer (host address: `llvm-addr2line -f -e "Eternal Poison Recomp.exe"`
  gives the `f_<guest address>` function). `EP_WATCH_READS` does the same for reads. To get
  the exact guest instruction, not just the function, build Diag with line tables
  (`-gline-tables-only`) and the load/store helpers forced inline; then
  `tools/host_pc.py <game.log>` maps each "by host" address to its line of generated C and
  the `/* pc instr */` comment above it. Find callers of a function, including
  `j` tail calls, with the recompiler's decoder (`recomp/program.py`); function
  pointers are in C++ method tables, whose RTTI names the class (`25tracking_arrow_straight_t`).
- **Record the owner's route once, replay it forever** (docs/INPUT_RECORDING.md,
  `pad_script.c/.h`, portable): F9 records button presses into a script, each
  anchored on the newest file-load / music / save-file event, so replays survive
  loading-time differences; `EP_PAD_SCRIPT=<file>` replays, `+2:exit` ends the run.
  Set this up early in a new port: it replaces describing menu routes in words
  and guessing timings (several attempts here pressed buttons during loading).
  **Keep the saves with the recording**: the load list and the default slot depend
  on them and the owner's saves change as they play. F9 copies them to
  `recording_N_saves/`; the test runner uses `<script>_saves/` next to a script.
- `EP_TRACE=1`: every syscall with thread, pc, args, ra. `EP_TRACE_RPC=1`:
  every RPC call (server, function, sizes).
- `tools/build.sh Diag`: an optimised build with a **guest call stack**
  (shadow stack recorded on function entry, popped by clang's `cleanup`
  attribute). Fatal errors and stalls print it; `EP_SAMPLE=1` prints the
  running thread's stack, every other thread's state/wait/stack and the
  semaphores with waiters every 2 s. This finds "what is it waiting for" fast.
- Stall detector: a thread that makes no syscall for 3 s logs its pc → read
  the loop there with `program.py` helpers.
- A game that keeps running frames but never moves on: run with `EP_SAMPLE=1`,
  find the frame loop in the main thread's stack, then read what it polls.
- Fatal errors dump all GPRs; `ra` usually points just after the call that
  went wrong.
- `EP_GS_DEBUG_FRAME=N` (primitive list with vertices, VIF trace with UNPACK data, VU1
  program/XGKICK log), `EP_VU1_DUMP=1` + `tools/vudis.py` (VU micro disassembler),
  `EP_VU1_TRACE=1` (every VU1 register change of one program), `EP_GS_TRX=1` (all uploads).
- `EP_DUMP_RAM=s` + the owner's savestate `eeMemory.bin`: compare guest structures (matrices,
  state machines) at the same scene. This found the VU0 bugs in minutes.
- **lldb hardware watchpoints on guest memory** (llvm-mingw ships lldb): `b kernel_run_main`,
  `run`, `watchpoint set expression -w write -s 4 -- (*(char **)&g_ram) + 0xADDR`, then
  `continue` + `bt`: names the recompiled `f_XXXXXXXX` that writes (or `-w read`: reads) it.
  Also finds host-side corruption (a watch on a host global).
- gsreplay `GS_PROF=1` + `tools/profres.py`: sampling profiler for the renderer.
- Quick disassembly in Python:
  ```py
  import sys; sys.path.insert(0, 'recomp'); from program import Program
  p = Program('build/disc/SLUS_217.79'); f = p.function_at(0x369348)
  for pc in range(f.start, f.end, 4): print(f"{pc:08x} {p.insn(pc)}")
  ```

## 8. Environment gotchas (this machine)

- Git Bash rewrites arguments starting with `/` into Windows paths: set
  `MSYS_NO_PATHCONV=1` when passing ISO paths like `/SYSTEM.CNF`.
- In shell heredocs the tool collapses `\\` to `\`: never write C escape
  sequences (`'\n'`) through a heredoc; use the editor, or `chr(92)` in Python.
- `python -I` hides user-installed packages (zstandard): run without `-I` for
  scripts that need them.
- New winget installs are not on the PATH until a new shell: `tools/build.sh`
  falls back to full paths.
- **A CMake compiler switch drops the build type.** When a build folder was configured with
  another compiler (another tool's toolchain, a `cc.exe` that appeared on the PATH), passing
  ours makes CMake delete its cache and configure again *without* the other `-D` settings:
  `CMAKE_BUILD_TYPE` ends up empty and everything is built unoptimised (2026-12-20: a 633 MB
  exe instead of 32 MB, VU1 966 host cycles per pair instead of 14, the title at 24 fps; it
  went to the owner as a tested build, checked only by hash). `tools/build.sh` now checks the
  cache after configuring and starts it again when the type or compiler is wrong. A build that
  recompiles everything unexpectedly, or an exe of a new size, is a reason to look.

## 9. Per-game sheet (copy for each new game)

```
Title / serial / region:
ELF name, SHA-1:
Compiler / SDK version:
.text size, function count:
IOP modules (from savestate):
RPC server IDs the game binds:
Graphics path (GS dump paths):
Movies:
PCSX2 GameDB fixes / patches:
Status:
```

### Eternal Poison (SLUS-21779)

- ELF `SLUS_217.79`, SHA-1 `62c2fb3a8480f35f52ea2e6276bb063ed53cb9e0`; C++, GCC 3.x, SDK 3.0 (`PsIIlib* 3000`).
- `.text` 3.1 MB, 14,495 functions, 227 switch tables; never-returning functions
  `0x350368 0x350528 0x355498 (_Unwind_Resume) 0x358a10`.
- IOP: IOPRP300.IMG (cdvdman, cdvdfsv, fileio, ...), sio2man, mcman 3010,
  mcserv, padman, libsd, sdrdrv, modmidi, modsein, modsesq, modhsyn 3010,
  EZMIDI.IRX (game's sound driver, RPC `0x12346`; EE-side server `0x12349`).
- **EZMIDI also does all game file loading**: command `0x1xx`/`0x2xx` with
  `+0x04 kind, +0x08 EE dest, +0x10 offset in sectors, +0x14 size, +0x18
  thread to wake, +0x1c path`; `/dir/...` lives in `DATA/DIR.DAT`, indexed by
  `DATA/DIR.HED` (44-byte entries: offset/first child, size/count, name[32],
  timestamp). The game reads the `.HED` files itself through fileio at boot.
- Graphics: everything through path 1 (VU1).
- PCSX2: no FPU clamping; GS half-pixel offset fix; widescreen pnach exists.
- Status: see `docs/STATUS.md`. Layout: one folder (`eppc/`) with the code, this playbook, `goals.md`, `logs/` (owner captures, ignored), `place_game_iso_here/` (the ISO, ignored), `dist/` (runnable build, ignored).

## 10. Architecture that worked (reuse it)

Component map of the Eternal Poison runtime; most of it is game-independent and
should be copied as the starting point for the next game. "Host API" is what a
port to another OS or graphics API has to replace.

| Piece | Files | Game-specific? | Host API |
| --- | --- | --- | --- |
| Recompiler (R5900 -> C), function discovery, thunks, never-returning callees | `recomp/` | no (ELF name/entry only) | none (Python) |
| EE kernel HLE (fibers for threads, semaphores, INTC/DMAC, alarms, timers) | `runtime/src/kernel.c`, `hw.c` | no | Win32 fibers, timers |
| SIF/RPC and IOP module HLE (loadfile, fileio, cdvdfsv, padman, mcserv) | `sif.c`, `iop_*.c` | mostly no; the game's own IOP module (here EZMIDI) is | Win32 files, XInput |
| Memory card as host folders (one folder per save) | `iop_mc.c`, `tools/mcd.py` | no | Win32 files |
| Disc access: ISO or extracted data folder | `iso.c`, `tools/extract_iso.py` | no | Win32 files |
| Software GS (the reference): address tables, threaded row bands, hazards | `gs/gs.c`, `gs/gs_mem.c` | no | Win32 threads |
| **GPU GS**: compute shaders over a copy of GS memory, bit-exact | `gs/gs_gpu_mem.c` + `gs/gs_mem.hlsl` (GS memory, shared by GPU renderers), `gs/gs_gpu.c` + `gs/gs_gpu.hlsl` (drawing) | no | **Direct3D 11** (shader is portable HLSL; see GPU_RENDERER.md section 12) |
| Hardware GS renderer (in progress): real draw calls for the game's known GS patterns, for integrated GPUs | docs/HARDWARE_RENDERER.md | yes: built from a study of the game's GS use (`EP_GS_STUDY`) | Direct3D 11 |
| Presenter: swap chain, scaling modes, vsync | `d3d.c` | no | **Direct3D 11 / DXGI** |
| Display capture, frame skipping, fast forward, FPS counter, screenshots | `gs/gs.c`, `gfx.c` | no | Win32 window |
| VIF1, VU1 interpreter + **VU1 recompiler** (all programs ahead of time from the executable's `.vutext` MPG packets: `vu1gen.py --elf`; matched per program, not per image) | `gs/vif.c`, `gs/vu1*.{c,h}`, `tools/vu1gen.py` | no (see `docs/VU1_RECOMPILER.md`) | none |
| IPU (MPEG movies) | `ipu.c`, `ipu_tables.h` | no; the movie player around it is (docs/IPU.md) | Win32 fibers |
| Audio out (waveOut mixer thread), PS2 ADPCM, SE banks, streams | `audio.c` | the stream protocol is game-specific | waveOut |
| Post-processing shaders (RetroArch slang presets: CRT, bezels) via librashader, compiled before the game starts | `shaders.c`, `third_party/librashader/` (docs/SHADERS.md) | no | Direct3D 11 (librashader has Vulkan/GL/Metal runtimes) |
| Button prompts: icon scan of the game's textures, layout file, paste into the player's own textures as mods/ files | `tools/icon_scan.py`, `tools/prompt_paste.py`, `tools/png2tim2.py`, `iop_ezmidi.c` (mods/) | the layout and archive reader are | none |
| Settings file with defaults and comments | `config.c` | the option table is | none |
| HDR output: SDR picture expanded to HDR10 after the shader chain, display detection, HDR presets | `d3d.c` (docs/HDR.md) | no | Direct3D 11 / DXGI 1.6 |
| Settings menu over the paused game (Dear ImGui): button remapping, every game.ini option | `overlay.cpp`, `controls.c`, `third_party/imgui/`; pause: `gfx_overlay_loop` (gfx.c), `clock_pause` (log.c), `audio_pause` | the option hints table is | Win32 + Direct3D 11 backends (ImGui has SDL/Vulkan/GL ones) |
| Pad scripts + input recording (automated tests) | `pad_script.{c,h}` | no (docs/INPUT_RECORDING.md) | Win32 keys |
| Diagnostics: crash handler, profilers, GS dump replay, VU disassembler, traces | `main.c`, `prof.c`, `tools/` | no | Win32 |

Keep the host APIs behind these files: nothing else in the runtime calls
Direct3D, and the GPU GS and presenter are reached only through `gs_gpu.h` and
`d3d.h` (objects cross as `void *`). A Vulkan or Linux port then means new
versions of those files, not changes everywhere.

## 11. Performance method

**Principle: use the hardware, do not brute-force.** The PS2 runs EE, VU1, GS and
IOP in parallel; a port that runs them one after another on one PC core pays their
costs in sum. Design for parallelism (VU1 on its own thread next to the EE, GS on
the GPU), do per-instruction bookkeeping at generation time, measure per frame and
per component (the frame profiler) before deciding, and build missing tools first.

- Measure before changing anything; every claim below came from a counter:
  `EP_FPS=1` (vblank Hz / game fps / drawn fps), the `perf]` log lines (EE time in
  graphics, GS worker drawing vs barrier time, serial jobs by kind, VU1 pairs and
  host cycles per pair, feed thread load), `EP_PROF=<start s>` (+`EP_PROF_FEED`)
  sampling profiles resolved with `tools/profres.py`, line-level with
  `llvm-symbolizer --no-inlines` on a `-g` build of the file.
- Slow rendering is a correctness bug on the PS2: games pace frames with the GS
  FINISH interrupt and timer counts; a late frame is drawn empty (flicker) or the
  game logic slows. Keep the EE thread from ever waiting on the renderer.
- Order that worked: GS threading (bands) -> remove EE waits (async display,
  uploads/CLUTs as queue jobs, barriers instead of flushes) -> frame skipping per
  game frame -> recompile VU1 -> enlarge the GS job ring so a whole frame queues
  -> the GS on the GPU (compute) -> VU1 work beside the EE (graphics thread).
- **Test on weak hardware early**, in particular integrated graphics: an emulating GPU
  renderer that costs 1 ms on a desktop card can cost 10-200 ms on an iGPU. Ask the owner
  for a game.log from a laptop with `EP_GS_STUDY=1` (GPU time per frame).
- Threads: set FTZ/DAZ (`_mm_setcsr | 0x8040`) on every thread doing float work;
  use 1 ms timer resolution (`timeBeginPeriod(1)`) and short spins for deadlines;
  idle workers should sleep (WaitOnAddress), not spin, or they steal the EE's core.
- Offloading work to another thread does not help if that thread is the
  bottleneck and adds input lag when the producer runs ahead: bound queues to a
  frame or two.

## 12. Reverse-engineering techniques that paid off

- **Diff against a savestate.** Dump EE RAM at the same scene (`EP_DUMP_RAM`) and
  compare with PCSX2's `eeMemory.bin` (unzip the `.p2s`): wrong camera matrices
  pointed straight at three VU0 bugs.
- **Hardware watchpoints on guest memory** with lldb (llvm-mingw ships it):
  `watchpoint set expression -w write -s 4 -- (*(char **)&g_ram) + 0xADDR`
  names the recompiled function that writes (or `-w read` reads) an address.
- **Find a protocol by tracing its transport.** Sound effects never appeared as
  RPC commands; tracing EE->IOP SIF DMA (`EP_TRACE_SIFDMA`) showed a per-frame
  block copied to IOP RAM, then diffing that block per frame showed the fields.
- **Reading IOP modules (IRX):** relocatable MIPS ELF; strings in `.rodata` (file
  offset minus `.text` offset = address), find code by `lui/addiu` pairs that
  build a string's address, disassemble with `recomp/r5900.py`'s `decode`.
- **Unknown audio layouts:** PS2 ADPCM = 16-byte blocks (shift/filter byte, flag
  byte, 14 bytes of nibbles). For interleaved stereo, the right block size is the
  distance at which header bytes repeat most (the other channel at the same
  moment): a sharp peak (0x4000 here) where decoding-based smoothness tests fail.
- **Chunked loads:** compare request words of consecutive loads of the same file
  (`EP_DUMP_EZMIDI`): the byte position field was the only difference.
- **Verify, don't assume:** for any optimisation of emulation code, keep the slow
  reference and add a check mode that runs both from the same state (VU1:
  `EP_VU1_CHECK`); for the renderer, replay PCSX2 GS dumps and diff images
  (`gsreplay` + `pngtool.py diff`), including threaded vs single-threaded.
- **Moving or fixing a 2D sprite (tile seams, positions):** a GS dump of the screen,
  then `tools/prims_at.py dump x0,y0,x1,y1` (the sprites there, tiled rows and their
  step/overlap; stacks and their gaps), `tools/sprite_tex.py dump --prim N` (the texels
  with alpha: is a dark edge in the art or a gap?), `tools/tile_seam.py dump --prim N` (padding and tinted edge columns,
  the step and start texel that join cleanly, how far the row may move), and
  `tools/find_placer.py --values ... --step ... --script <recording> --until-step K`
  (the value in the executable: constants and tables of positions with the code that
  reads them; then Diag runs watching writes of the value, grouped by call stack). 2D
  positions pass through a scene graph (local -> world -> draw list): watch the local
  value (x relative to the parent or the first tile) as well as the screen x. The fix is
  then a data patch on the constant or table, or a code patch after the call that fills
  the sprite (config/code_patches.txt). Two seams took a day by hand; with the tools, the
  executable search alone named both in seconds.

## Lessons log

- 2026-12-12 Eternal Poison: **a sharper font at higher internal resolution, and its limits.**
  Upscaling the game's own 24 px letters looked messy; drawing a computer font into the same
  cells, S times finer, placed by the game letter's ink (cap height, baseline, ink centre, one
  width factor per font) and coloured through the game's own CLUT, looked right. Three traps:
  (1) the game can overwrite parts of its font page, so replace a cell only while GS memory
  holds exactly the disc's data there (follow uploads into a CPU copy of those blocks);
  (2) measure the font's ink, not its boxes (PIL's box of a monospaced font is the advance);
  (3) a "soften" pass that blends the frame with a one-pixel-shifted copy is a blur at native
  but a visible second copy of sharp edges at scale. Choose only fonts that have every letter
  the game uses: a missing one falls back to the soft original. Also: games bake much text
  into pictures, so a font swap covers less than it seems; check how much before starting.

- 2026-12-12 Eternal Poison: **measure what reaches the screen, not what is drawn.** Walking
  felt choppy with the GPU renderers only, while the overlay showed 60 presents and 60 game
  frames a second and every GS dump changed each frame. The present raced the graphics
  thread's display request, so the picture shown was 0 or 1 vblank old at random: a hold,
  then a skip. Lockstep replays hid it (they turn the graphics thread off). What found it:
  a thumbnail of every presented picture (EP_PRESENT_LOG) on a live-clock replay
  (EP_LOCKSTEP=0) of the owner's recording, compared between renderers. What would have
  caught it at once: number each finished picture and count gaps in the numbers presented
  (the overlay's "skipped"). A renderer that "feels worse" with perfect frame-rate numbers
  is a presentation-order problem until shown otherwise.

- 2026-12-11 Eternal Poison: **search the main loop for LoadExecPS2 callers before calling
  SoftReset rare.** The "rare" restart turned out to be a button combo checked every frame
  (L1 + R1 + Select + Start), so any player could hit it. And before building a feature
  for the player, check what the port already has: a restart was built twice (the menu had
  one). Keep a list of the port's own features (Eternal Poison: docs/PORT_FEATURES.md).

- 2026-12-11 Eternal Poison: **a "timing leak" was a person.** Lockstep runs differed only
  while the owner played. Runs under full CPU and GPU load were identical, which ruled out
  the clock; the tests were reading the owner's controller (XInput ignores the focus).
  Reproduce with the suspected cause alone before digging into it.

- 2026-12-07 Eternal Poison: **generation-time constants beat clever runtime code.**
  The recompiled VU1 code re-checked on every pair things the generator knows for
  certain (does this pair read Q? can a branch be pending here? does this image read
  the flags at all?). Passing them as constants let the compiler delete the dead work:
  -30% per pair, exact by construction. Then **keep vector registers 16 bytes wide in
  memory traffic**: mixing 4-byte stores with 16-byte loads of the same register stalls
  x86 store forwarding (a SIMD conversion alone made the code slower until the loads,
  stores and moves around it were 16-byte too).
- 2026-12-07 Eternal Poison: **shorten the test loop before optimising.** Capturing
  real VU1 runs once and replaying them offline (check + benchmark in seconds), plus
  splitting the generated code into chunks (builds 10 min -> 30 s), turned a day of
  VU1 work into an afternoon: 24 -> 10.3 host cycles per pair, the heaviest scene at
  60 fps even on one core.

- 2026-12-07 Eternal Poison: an **exact fallback hides slowness from exactness checks**.
  Splitting the recompiled VU1 code into chunks sent every program that ran off a chunk's
  end into the interpreter: results identical, 40% slower. Only a benchmark on captured runs
  showed it; it now also counts fallbacks. Pair every exactness check with a speed check.

- 2026-12-02 Eternal Poison: running VIF1/VU1/GS on their own thread, keep the console's
  guarantee that **a frame's graphics work is done by the next vblank**: games check
  GS FINISH right after waiting for the vblank, and a "not finished yet" answer sent this one
  down a path real hardware never takes (it kicked a half-built DMA chain; the VIF1 stream
  turned to garbage, VU1 programs ran away, the game waited forever). Fix: the EE waits for
  the graphics thread at each vblank. Found with the watchdog (docs/WATCHDOG.md), parallel
  runs and graphics record/replay; the tools turned hours of guessing into a few runs.
- 2026-12-02 Eternal Poison: when moving work to another thread, measure **frames drawn per
  second**, not ms per vblank: a faster pipeline lets the game skip less, so it draws more
  and does more work per second; per-vblank costs then look worse while the game is better.

- **Test VU core changes offline first** (2026-12-02): capture a few hundred real
  program runs (`EP_VU1_SAVE_RUNS`), keep the old `vu1replay` build, rebuild only the
  tool with the change (a second), and diff the full kick output (`-v`) of both.
  A byte-identical result proves a performance change; a difference points at the
  exact run and packet. It caught a lost-flag bug in a lazy-commit optimisation
  before the 10-minute rebuild of the recompiled images.
- **Recompiled VU images compile slowly** because each image is one huge function
  (compile time grows faster than linearly with function size) and only one file per
  image can compile in parallel. Keep core changes rare and verified offline; see
  STATUS for the options (lower -O for test builds, building only the needed images,
  splitting images into chunks).

- **Time test scripts in game frames, not vblanks** (2026-12-02): count the
  game's writes to the displayed frame buffer register (DISPFB). Menus and
  dialogue advance per game frame; with a vblank clock, any speed-up or stall
  makes presses arrive early and get swallowed. With flips, a replay ran at 8x.

- **Hardware GS renderer (D3D11), 2026-12-10**: (1) do not fetch vertices from a
  buffer by `SV_VertexID` across several draw calls: on the desktop's driver every
  draw after the first read the first draw's vertices; use a real vertex buffer and
  input layout. (2) Build it on top of the exact renderer, falling back per primitive
  with counted reasons, and keep render targets coherent with GS memory by write-back
  and reload ("surfaces"): correct from day one, then move cases over one at a time,
  checked with a two-renderer dump comparison. (3) Sprites: compute texture
  coordinates in the pixel shader from the pixel position, as the exact renderer does,
  or 1:1 sprites can sample the neighbouring texel. (4) The driver compiles the pixel
  shader at the first draw of each state combination: expect a one-time stall.

- **VU quirks checklist (check these first when VU output is wrong or missing)**:
  1. **Flag latency**: MAC/status/clip flags set by an upper (FMAC) op become
     visible to FMxx/FSxx/FCxx 4 cycles later, never in the same pair. Eternal
     Poison's shadow volumes vanished without it (2026-12-01).
  2. Q (DIV/SQRT/RSQRT 7/13 cycles) and P (EFU) results arrive late; WAITQ/WAITP.
  3. The lower op reads VF registers as they were before the upper op of the pair.
  4. A branch reading a VI register written by the previous pair sees the old value.
  5. Integer ops on VI are 16-bit; MFIR sign-extends.
  6. vf0 = (0,0,0,1) always; writes to it are ignored.
  7. PS2 floats: no infinities/NaN (exponent 255 is a large number), results clamp.
  When a program "runs but outputs nothing", trace it (EP_VU1_TRACE + EP_VU1_TRACE_HASH)
  and look for flag tests next to the ops that set the flags.

- **A recompiled function with a label on every instruction is slow** (VU1,
  2026-12-01): with all 2048 pairs reachable through a computed goto, the
  compiler keeps every value in a fixed stack slot at every label (~160
  instructions per VU1 pair). Label only real jump targets, send unexpected
  jumps to the interpreter (exact, same state) and record them for the next
  generation. Check the generated assembly (llvm-objdump) before guessing:
  a 12-pair test file looked fine and was not representative.

Add one line per new lesson, newest last: date, game, what happened, where it
is now handled.

- 2026-11-29 Eternal Poison: all lessons in section 6 found while booting to SIF init.
- 2026-11-29 To check which executable an image has, compare its PCSX2 CRC (XOR of all 32-bit words
  of the ELF) with the CRC in PCSX2's log/GameDB. Modded images (undubs, translations) may or may not
  change the executable; if they do, the recompiled code is specific to that image.
- 2026-11-29 Builds go from the ISO in one command (`tools/build_from_iso.sh`); the recompiled C is derived
  from the game's code, so it is generated on the user's machine and never shipped or committed.
- 2026-11-30 GS renderer: interpolate depth exactly when it is constant across a primitive. 2D layers
  drawn at one depth with a GEQUAL test against that same depth fail on a 0.9999 interpolation
  error (looks like scrambled text). Games reinterpret memory across formats (render 16S, read T8;
  T8 CLUT loads read by T4 with CSA), so implement the hardware layouts exactly (bit formulas for
  32/16/16S, PCSX2's column tables for 8/4 bit, Z = block XOR 0x18).
- 2026-11-30 Eternal Poison: games often route file loading through their own IOP module (here
  EZMIDI), not Sony's cdvdfsv. Dump the module's request buffers (`EP_DUMP_EZMIDI=1`) and read
  the EE side of the protocol before guessing. The new pitfalls are in section 6.
- 2026-11-30 Eternal Poison: rendering speed is a correctness issue: games measure frame/draw time
  and change behaviour (lag counters, skipped logic). Threading the software GS (bands per worker,
  output identical to single-threaded) got the intro to 60 fps and unblocked VU1/title code paths.
- 2026-11-30 Eternal Poison: the first VU1 3D output was garbage because of three EE-side VU0
  macro bugs (vf0, OPMSUB, MAC flags). When VU1 output is wrong, check the matrices the EE uploads
  (VIF trace) against a savestate before debugging the VU1 interpreter.
- 2026-11-30 Eternal Poison: gameplay bug with identical data (no attack range): find the function
  that produces the empty result, then instrument the generated C around it (log args/results to
  a file; keep a copy of the original .c) and script the pad (`EP_PAD_SCRIPT`, `EP_SHOT`) to reach
  the moment. Three runs narrowed it to one constant: 0xFFFFFFFF used as "minus infinity", a NaN
  on x86. Diffing whole RAM against a savestate mostly shows heap-layout noise.
- 2026-11-30 Eternal Poison: a missing sound turned out to be a missing IOP->EE copy. When an HLE
  driver "just loads" a file for the IOP, check whether the real driver also sends part of it back
  to the EE (look for EE addresses in the RPC request, and for an EE completion callback that reads
  them). A wrong default in a game table (here SE map entries) is the symptom; dump the table at a
  savestate moment (`EP_DUMP_RAM=<seconds>`) and diff it with the emulator's.
- 2026-11-30 Eternal Poison: skip unskippable logos (and get fast-forward for free) by making the
  runtime's clock a game clock with a speed factor instead of patching the game: vsync, timers,
  IOP latency and alarms all read it, so the game sees a consistent machine. Sleeps must divide
  by the speed. End the boost on an event (first BGM stream) with a time limit as safety net.
- 2026-11-30 Eternal Poison: add the user settings file early (before big features like the GPU
  renderer) so new options land there from the start. runtime/src/config.c is game-independent:
  an options table (section, key, default, env override, help), file written with defaults when
  missing, new keys appended, bad values fall back to defaults. Keep debug switches in env vars.
- 2026-11-30 Eternal Poison: GPU renderer = the software GS ported to compute shaders over a GPU
  copy of the 4 MB GS memory (paraLLEl-GS style), not a draw-call translator: no texture cache,
  exact by construction. Keep the software GS as reference and compare every frame (check mode);
  make both sides use identical float operations (no FMA contraction, no per-pixel division,
  `precise`). fxc optimizing a big shader takes minutes: skip its optimizer and cache the
  bytecode. Never read GPU memory back per pixel from debug paths (sync once). Details and
  reuse steps: docs/GPU_RENDERER.md.
  This is the most important performance piece of a PS2 port; docs/GPU_RENDERER.md is the full
  write-up (design, record format, batching rules, exactness, tools, pitfalls, porting steps).
- 2026-11-30 Eternal Poison: to run without the disc image, extract its files once with an index of
  each file's first sector (tools/extract_iso.py) and map sector reads onto the files in the disc
  layer; every caller keeps using sector addresses. Extraction alone does not make reads faster:
  what hurts is synchronous reads on the EE thread and disc reads under locks the mixer needs.
  Use positional reads (ReadFile + OVERLAPPED offset) so threads never share a file position.
- 2026-11-30 Eternal Poison: movies = the IPU (runtime/src/ipu.c, docs/IPU.md, game-independent)
  plus the game's player, which paced video on the audio stream through the sound driver. Find
  what a stuck player waits for with the thread dump + kernel/RPC traces before writing the
  decoder; then trace the IPU command sequence and write only what the game uses. For bit-level
  decoding bugs, a small Python model of the decoder run on the file finds them in minutes
  (a solid-colour first frame gives a periodic bit pattern that pins down the code tables).
- 2026-12-07 Eternal Poison: flaky scripted menus (9 of 48 runs) were presses landing before the
  menu took input, not lost input. Method that found it in an hour: a batch of 24 runs with the
  failed runs' screen kept (watchdog_shot.png), compare a failed and a good run step by step,
  RAM diff with a button held vs not to find the game's pad variables, EP_WATCH_WRITES to find the
  reader, EP_BREAK_TRACE to see its callers and threads; then change only the margin and rerun
  the batch (24 of 24). Loads and memory-card reads finish on host time in a port, so frame
  counts between an event and "menu ready" vary: scripts need margins after anchors.
- 2026-11-30 Eternal Poison: VU1 recompiler by partial evaluation (always_inline step function called with
  constant instruction words, one C function per micro memory image, computed gotos). 0 differences in
  check mode, VU1 3x faster, battles 46 -> 60 game fps. Details and reuse steps: docs/VU1_RECOMPILER.md.
- 2026-12-07 Eternal Poison: black outline around targeted units = the battle map drawn twice per vblank (DMA chain never wrote TADR back; the game's "continue" restart re-sent the whole previous list). Found by counting scenes per clear in our GS dump vs PCSX2's; fixing it also halved VU1/GS work on the map.
- 2026-12-07 Eternal Poison: settings menu with Dear ImGui over the paused game. Pause = a modal
  loop inside the vsync handler (game thread parked; freeze the game clock rather than setting its
  speed to 0 if anything divides by it; silence the mixer; swallow the buttons that closed the
  menu). ImGui pitfalls hit: SetNextWindowFocus every frame closes all popups (dropdowns, modals)
  and pulls gamepad navigation out of child windows: focus only on the opening frame; a scrolling
  child needs ImGuiChildFlags_NavFlattened for the pad to enter it; set io.DisplaySize from the
  back buffer (a minimized test window reports 0 and nothing draws). Test it with a pad-script
  step that tours the pages and injects keyboard navigation (io.AddKeyEvent), capturing the
  swap chain. Link -static with llvm-mingw so the C++ runtime needs no DLL.
- 2026-12-07 Eternal Poison: ship the exe as a Windows (GUI) program (-mwindows) once the log
  file has everything: no console window. Errors that end the program must then show a message
  box (fatal path and crash filter), suppressed in scripted runs so tests never block.
- 2026-12-07 Eternal Poison: a draw-order bug in the game itself (dialog box over its text) and how
  to find the two writers: a GS dump shows which primitives come in which order and through which
  path; then a write watch on the DMA buffers filtered by one unique value of the late packet (its
  VIF DIRECT code) gives the guest call stack that builds it, and an entry trace of both functions
  (EP_BREAK_TRACE) gives their order per frame and their callers. Fix by calling them in the other
  order from the common caller (code patch on the jal). Check the obvious candidate first: the
  first guess (a similar draw function elsewhere) was the wrong function, and the test said so.
  A pnach may contain workarounds for such bugs (here: the box lowered): drop them once fixed.
- 2026-12-07 Eternal Poison: PCSX2 pnach patches on a recompiled game. Data writes work as-is
  (write them after loading the ELF; restore to switch off). Code writes do nothing: the code was
  translated before it runs, and the usual pnach hook (a jump to added instructions in unused
  memory and back) is never seen. Read each hook, reduce it to what it does (here: one store or
  multiply), and compile it in as an alternative to the original instruction behind a runtime
  switch (codegen --patches, config/code_patches.txt). Leave out the hook's side effects
  (clobbered registers, branches in delay slots). Check the original word at each address.
- 2026-12-07 Eternal Poison: input recorder, test it like code. Record sticks (positions, not
  directions: walking depends on how far), keep one queue entry per press (a re-press while
  waiting behind a hold must not overwrite), measure holds at release, keep F12 shots in order,
  write ms and accept half a frame early. A round-trip test with made-up input (record, replay,
  compare per frame) found three of these bugs in minutes; owner recordings found them in hours.
- 2026-12-07 Eternal Poison: skip logos in the game's own scene, not with a fast clock. Find the
  scene from its texture loads (the logo .tm2 names), log its work area's fields per vblank to get
  the state machine, then at a vblank move it to the last step before the scene ends on its own
  (here: last logo, hold timer 1), so the game still starts the title music and frees everything.
  Check what that step draws: here the last logo flashed for a frame and through the fade; a null
  texture pointer in its sprite entry (the draw skips null) hid it. Verify by stretching the
  remaining step (timer 90) and taking screenshots, with and without the fix.
- 2026-12-07 Eternal Poison: declare DPI awareness (SetProcessDpiAwarenessContext per-monitor
  v2) from day one. Without it Windows scaling (150% on 4K) renders the game at a virtual
  resolution and stretches it: CRT shader scanlines band, integer scaling picks wrong sizes.
- 2026-12-09 Eternal Poison: **2D art stretched with nearest sampling looks broken on a sharp
  display, and is authentic.** The title's copyright lines (a clean texture) were drawn 17% wider
  with TEX1 asking for no filtering: every sixth or seventh texel column doubled, stray pixels
  beside letters. A PS2 on a TV hid it. Method: decode the texture first, then log that one
  draw's parameters (rectangle, UV range, TEX1), then fix only that draw (bilinear, matched by
  its exact shape); smoothing every stretched sprite would blur or bleed other UI.
- 2026-12-08/09 Eternal Poison: **post-processing through librashader: two traps.** The final
  pass's OutputSize is the whole render target, not the viewport, so masks and scanlines are laid
  out for the window: render into a texture of the picture's size and copy it in. And a preset's
  output alpha is not necessarily coverage (Mega Bezel's layer pass sets it to 1): to put your own
  background behind a bezel preset, give it the picture as its texture (a #reference wrapper
  preset) instead of blending under it. docs/SHADERS.md has the details.
- 2026-12-10 Eternal Poison: **shader constant tables can cost 100x on integrated GPUs.** A
  `static const` array indexed at run time, compiled without fxc's optimizer (to keep compile
  times short), becomes a per-thread scratch array (`dcl_indexableTemp` in the disassembly):
  every thread copied 768 entries before drawing. 1 ms on an RTX, ~200 ms on a Vega 8. Put such
  tables in a buffer, and check `D3DDisassemble` output for `indexableTemp` after shader changes.
  Turning the optimizer on was no substitute: no gain on the AMD driver, which re-optimizes anyway.
- 2026-12-10 Eternal Poison: **before building a renderer, measure what the game does with GS
  memory.** `EP_GS_STUDY` (render targets, textures read from drawn pages, format
  reinterpretation, copies, CLUTs from drawn pixels, read-backs) over the scripted routes showed
  a small fixed set of patterns. That made a game-specific translating ("hardware") renderer
  tractable without a general texture cache (docs/HARDWARE_RENDERER.md). Refactor the existing
  renderer into a shared memory part first, verified byte-identical with gsreplay.
- 2026-12-10 Eternal Poison: **compare each renderer against itself before comparing them.**
  The "small differences" between the software and GPU GS, noted for weeks, were a race in the
  threaded software GS: the same dump gave different pixels from run to run, while the GPU
  renderer was repeatable and, against the software GS on one thread, within 2 levels on every
  dump. A regression set of dumps (tools/gs_corpus.py) and a two-renderer table
  (tools/gs_compare.py, also A vs A) found it in minutes. Also: a debug mode that "hangs" may be
  a lock-order deadlock; resolve the watchdog's host stacks with llvm-nm before guessing.
- 2026-12-11 Eternal Poison: **ship the shader cache in the package.** Even unoptimized, fxc took
  11 s on a laptop at the first start (a black screen). Name cached bytecode by a hash of the
  sources and profile only (not the device): then a cache compiled at package time by the
  build's own program (`--compile-shaders <folder>`) is valid on every PC. Have the release
  test fail if the first start compiles anything new.
- 2026-12-11 Eternal Poison: **a hardware GS renderer can match the exact one within a few
  levels; get there one cause at a time** (docs/HARDWARE_RENDERER.md section 13). (1) Do not
  let the rasterizer interpolate: put the reference renderer's integer triangle set-up in a
  shared function, store it per triangle, and redo its arithmetic in the pixel shader in the
  same order (`precise`); the rasterizer only picks pixels to visit, and the shader's edge test
  discards. That removed ~90 % of the differences. (2) Check that the rasterizer never leaves
  out a GS pixel with a debug mode that draws each triangle's whole pixel box. (3) The GS
  truncates `(A - B) * C >> 7`; the blend unit rounds to nearest. The fraction's step is 1/128,
  so a shader bias of (0.5 - 1/256) levels makes the blender truncate (not below 0: a dark
  colour at low alpha can still be one level high). (4) **Texture alpha above 128 happens**
  (here a damage splash in a 3D attack): do not assume the PS2 convention. Keep a CPU-side
  shadow of the alpha that uploads, copies, palettes and draws can put in GS memory, unknown =
  255; it bounds As cheaply, so only blends that really exceed 1.0 go to the shader. Assuming
  255 everywhere doubled GPU time. (5) Also replay long dumps (240 frames) and compare the
  first and last quarter: effects that read the previous frame can grow a small difference,
  and short dumps missed a real fault.
- 2026-12-11 Eternal Poison: **read the sound driver, then make missing sound loud in the
  logs.** Sound bugs were only found when the owner happened to hear them. The game's sound
  driver is an IRX on the disc; a small analyzer (tools/irx_study.py: import stubs, jump
  tables, call trees with each function's debug texts) turned its unoptimised RPC dispatcher
  into a full command list in an afternoon (docs/EZMIDI.md). Then: every request the port
  cannot carry out is a `PROBLEM` line once, known gaps are counted, the test runner marks
  such runs SOUND. Prove the check with the last real bug put back. Also check the driver's
  mixer command early: games set music / effect / voice balance there, and ignoring it makes
  the whole mix wrong without any single sound being missing.
- 2026-12-11 Eternal Poison: **the first fatal message is often the end of a chain, not
  its cause.** A crash said "syscall 0x56 not implemented"; implementing it only moved the
  end to `Exit(6)` (abort). Scanning the guest stack for code addresses and a breakpoint on
  `__cxa_throw` showed the cause: a C++ exception the recompiled unwinder could not deliver.
  Before implementing what the message names, find who called it and why. Also: with
  `__builtin_setjmp` / `__builtin_longjmp`, trust no register after the jump (clang kept a
  pointer in rbx across it); take what you need from memory.
- 2026-12-12 Eternal Poison: **do not resume recompiled frames with `__builtin_longjmp` on
  Windows x64.** It restores rsp and a frame pointer, and the frame pointer came back wrong
  where clang sets rbp to an offset inside the frame; a build that read locals through rbp
  after resuming (the Diag build's shadow call stack) died silently, the release build only
  worked by luck. Use a few lines of assembly that save and restore every callee-saved
  register (rbx rbp rdi rsi r12-r15 rsp, return address, xmm6-15). A silent death with no
  crash log: run the program under the toolchain's lldb (batch mode, `-o run -o bt`) and
  read the registers at the fault.
- 2026-12-12 Eternal Poison: **a gameplay feature from the game's own pieces, and who
  really draws a sprite.** To open a screen from a state where the game does not offer it,
  find the code that opens it elsewhere (a Diag break on its loader gives the stack) and
  repeat its steps from C (save every guest register, call the recompiled functions, restore);
  a state machine that runs only its top state then resumes the old state by itself. When
  something stays drawn over the new screen, do not assume the paused state draws it: find
  the sprite's rect in the loaded table (search a RAM dump for its x, y, w, h), watch reads
  of that entry (EP_WATCH_READS) and read the stack. Here a UI tree drawn by the parent
  controller after every state, not the targeting code. Hide the one node, not the whole
  tree: skipping a draw function also stops what it updates, and the frozen parts came
  back stale (a card shown where it was, then sliding in again). Check what the borrowed
  code writes into shared fields: the screen's "unit shown" field was also the attacker
  in the state it was opened from. Look at returns frame by frame (one shot per frame).
- 2026-12-12 Eternal Poison: **C++ games name their own classes.** An object's first word is
  its vtable; the word before the vtable points at its typeinfo, whose +4 is the mangled
  class name (`N9TURN_CTRL12EvUnitWindowE` = TURN_CTRL::EvUnitWindow). Reading the names
  of a run of vtables named a whole state machine (21 battle states) at once; numbers seen
  in runs then fix which is which. Keep what is learned in one names file
  (docs/GAME_NAMES.md here), not only in feature docs.
- 2026-12-11 Eternal Poison: **upscaling shows what native hides at sprite edges, and some
  marks are in the game's data.** Letters packed in a font atlas with no gap, drawn bilinear:
  from 3x the sub-samples past a letter's last native pixel blend in the letter below (PCSX2
  has the same). Rule that cures it in general: no sub-sample reads texels beyond those the
  sprite's native pixels read (sample (0, 0) unchanged, so exactness checks still pass);
  clamp the coordinate at the centre of the outermost texel read, not the sample to the last
  native pixel's position (that flattened the ends of descenders into a doubled-looking band). A
  mark already visible at native was stray texels in the font file itself: find the file by
  searching the extracted data for a few texture rows taken from GS memory, and mend the bytes
  as the disc is read, each byte checked first so other disc versions are untouched.
- 2026-12-15 Eternal Poison: **never read the disc on the mixer or the game thread.** A drive
  can stall 20-230 ms for reasons outside the program. Read inside the mixer, that emptied the
  sound queue and, through the audio lock, held up the game thread: a sound gap and a picture
  hitch together. Cure: streams read ahead (~2 s) on their own thread, loads on a loader thread
  that answers later, as the PS2's IOP did; load at once only in recorded tests. First build a
  switch that makes the drive slow on demand (EP_DISC_DELAY) and a counter for sound gaps.
- 2026-12-15 Eternal Poison: **controllers: XInput alone misses many pads.** DirectInput and
  PlayStation modes need SDL 3 (loaded at run time, no build dependency; its events pumped on
  the thread that set it up; XInput as the fallback). Map buttons by position, not by label:
  with labels, confirm and back swapped on a Switch controller.
- 2026-12-15 Eternal Poison: **a menu that looks like the game's, from the player's disc.** Find
  the screen's textures from the file loads in game.log, dump one frame of it and list the
  sprites (prims_at.py): corners, texels and colours give the layout exactly; a dump of many
  frames gives animations (a glow's alpha per frame). Keep the UI library for navigation and
  values and replace only the drawing. Two traps: the GS samples at whole pixel positions, so
  the same corners in Direct3D come out sharper until everything is moved half a pixel; and
  then each part must repeat its own edge texels, or neighbouring art in the texture bleeds in.
- 2026-12-18 Eternal Poison: **adding an entry to a menu the game builds from data files.**
  (1) The screen's files come from its loads in game.log; decode the layout with the bytes of
  the entries you know (positions are floats in screen pixels, texture rows as UVs), and the
  menu script's bytecode by its conditions on the game's request slots (sections are
  length-prefixed; "if" carries a skip length). (2) The game reads each file with the size
  from its archive index: a longer replacement is cut off and crashes the interpreter. Make
  every change the same size: reorder within a block, and reuse a part only another mode of
  the menu uses instead of adding one. (3) Prove the idea first with replacement files and a
  RAM poke from a test script, then move it into the port: change the files as they load
  (before the copy into guest memory), decided once per load from the game's own flags, and
  gate the code patches on that same decision so files and code never disagree; check every
  byte you rely on and fall back to the original. Nothing of the game is shipped. (4) New art
  in an 8-bit texture: give each new pixel the nearest colour of the existing palette
  (premultiplied) instead of making a new palette; the rest stays byte-identical. Check the
  texture's alpha range first (some store 0-255, not the PS2's 0-128). (5) Letters for a new
  word: fit a system font's size, width, spacing and baseline to the game's own words; ship
  only your own drawing of the word's coverage, drawn in place (shifting a drawn word cut a
  letter at the canvas edge). (6) A new player setting: the runs write it into the build's
  settings file; the test runner now puts that file back after each batch.
- 2026-12-19 Eternal Poison: **drawing the port's own piece in step with a game screen.** (1) A
  screen moves several parts with one routine (here a layout library's slide, called from
  four sites at once): to learn which call moves which part, make each call instant in turn
  (a temporary env switch at the hook) and take shots mid-opening; one run per site. (2) Then
  measure, don't eyeball: one run with only the game's piece drawn and one with only the
  port's, the top row of a distinctive feature (a coloured icon) per shot, frame by frame,
  opening and closing. Both errors found were one frame. (3) Small icons are never stretched
  by a fraction (20 to 22 px doubles a row and a column: a dent in a round button); make
  them at the target size from a larger source, or draw them texel for texel. A sheet's
  pasted buttons may carry the background they were pasted over: take them from where they
  sit on a clear background.
- **State the processor level, check it at start** (2026-12-21): a build for AVX2 crashes on PCs from
  before 2013 with an illegal instruction and no hint. Where the player's PC compiles the game, keep the
  processor-specific code in one library, ship it per level and let the setup pick (docs/CPU_LEVELS.md).
  Keep SIMD in plain C where the compiler manages it.
- **"static inline" is a request; check the hot helpers were inlined** (2026-12-24): the VU0 macro
  helper took constants (operation, operand kind, lane mask) that fold away only when inlined, but
  the compiler kept one generic copy per generated file: a third of the EE's own work in a 3D
  attack. `llvm-nm <exe> | grep <helper>` shows such copies; force the inline, then do the lanes
  together (SSE), and keep the per-lane version as the reference for a bit-exact offline test
  with special values (and plant a mistake once to see the test fail).
- **Games resend what has not changed; compare before invalidating** (2026-12-24): EP uploads its
  VU1 microcode 217,000 times in 5 s of a 3D attack, 3,900 of them new; each upload rehashed 16 KB
  to find the recompiled program. Comparing while copying (a changed word marks the code changed)
  cut the feed thread's work by 21-40 %. Count uploads against real changes (a perf line) before
  designing a cache around them.
- **CHD images: read them in the tools, check every sector** (2026-12-24): players keep PS2 discs as
  .chd. tools/chd.py (pure Python: lzma, zlib, a small FLAC decoder) reads chdman's CD and DVD kinds,
  so a setup that extracts the disc needs no C library. A data disc made with `createcd` still had
  one FLAC hunk, in its directory sectors: chdman keeps per hunk the codec that came out smallest,
  so support every codec of the header's list. Check a reader against the .iso sector by sector.
- **A thread's CPU time is not its work while it paces** (2026-12-24): the hitch line's "thread
  ran" counted the EE spinning in its frame pacing, and late frames were blamed on the EE; the
  per-thread breakdown and a profile of each graphics thread (`EP_PROF_THREAD`) named them. Read
  what a counter includes before ranking threads by it.
