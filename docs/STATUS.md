# Status and handoff

Read this first when resuming work (also after a context reset). The general
method and every solved pitfall are in `PS2_PORT_PLAYBOOK.md` (repo root,
committed with the code). Keep this file current: update "Where things stand" and
"Resume here" whenever a piece lands.

## Where things stand (2026-11-30, evening)

| Area | State |
| --- | --- |
| Recompiler | complete for this game (see playbook section 5) |
| EE kernel HLE | threads, semaphores (PollSema/errors return **-1**), INTC/DMAC handlers, alarms, SDK patches skipped |
| Hardware | timers with compare/overflow interrupts, delayed interrupts, DMAC, vsync |
| SIF / IOP HLE | loadfile, iopheap, fileio, cdvdfsv, EZMIDI file loads, padman (**input works**), mcserv (version + GetInfo only: no saves) |
| VU0 macro | vf0 = (0,0,0,1), OPMSUB fixed, MAC/STATUS flags set; camera matrices match PCSX2 bit for bit |
| GS | software rasterizer, **threaded**; uploads, CLUT loads and hazards are ordered jobs/barriers in the worker queue, so the EE thread only waits at display (EP_GS_THREADS, default cores-2 up to 8), identical output to single-threaded; ~14 ms for the title dump |
| VIF1 / VU1 | working: the title logo and menu are drawn by VU1 |
| Boot | Atlus logo (4 s), Bandai Namco logo (8 s), copyright screen, title with "Press START" (~30 s), START opens the menu (Prologue / Options) at 60 fps |

## Resume here

1. ~~Title background art missing~~ fixed: the VU1 interpreter applied the VI branch delay to
   FCOR/FCAND/FSxx/FMxx results, so the clipping code rejected every partly off-screen triangle.
   Then black blocks from a GS write-after-read race (texture area reused as a render target in
   the same frame) were fixed with read-range tracking.
2. ~~Saves~~ done: mcserv on host folders (`saves\mc0\<save>\` next to the exe; `EP_SAVES`).
   The user's saves were imported with `tools/mcd.py logs/Mcd001.ps2 --extract <saves>\mc0`
   (only `BASLUS-21779` copied). Load Game -> preparation menu -> START -> battle map renders
   with dialogue (75 s after boot with the pad script below). Saving in game works (preparation
   menu -> SAVE -> slot -> Yes rewrote BASLUS-21779-01 and the header file).
   Pad script to reach a battle: `EP_PAD_SCRIPT="34:start,41:cross,47:cross,64:up,65.5:cross,67:left,68:cross"`.
3. Battle: first player turn (MOVE grid) renders; 58-60 game fps, ~28 drawn fps.
   VU1 is recompiled (docs/VU1_RECOMPILER.md): 4 micro memory images, generated into
   generated/vu1 from images the game saves (build/vu1_images; `tools/vu1_update.sh` after
   playing new content). `EP_VU1_CHECK=1` compares with the interpreter (0 differences so far).
   Drawn fps is now limited by the software GS (workers) -> GPU renderer.
   Graphics feed thread (`EP_ASYNC_GS=1`) still opt-in; reconsider with a small ring.
   Open: in some runs the MOVE phase showed the UI over a black 3D area for a while.
4. Sound effects (in progress): every frame the EE SIF-DMAs a 0x1400-byte block from EE 0x600b00
   to IOP 0 / 0x1400 (double buffer, the "Msin buf"; we answered address 0 at init) and then
   sends command 0x401 {half}. Block: word 0 = half toggle, then 10-word entries (per port?):
   {request counter, a, b, 0x7f, 0x40 (pan), 0x7f, 1, 0, x, y}; on a menu cursor move the
   counter increments and (a, b) go (1, 0x7f) -> (0, 2). Next: read EZMIDI.IRX's msin handler
   (tools: scratchpad irxdis.py approach = recomp/r5900 decode of .text at file offset 0xa0) and
   the .th/.bd bank formats (Sony modhsyn/modsesq), then mix SE voices in audio.c.
   `EP_DUMP_SEBLK=1` logs block changes, `EP_TRACE_SIFDMA=1` all EE->IOP DMAs.
5. Sound: **BGM plays** (audio.c, see its header for the EZMIDI stream protocol). Still
   missing: sound effects (mainse.bd/.th banks, SE sequences via modhsyn/modsesq commands
   0x3xx/0x4xx/0x6xx), voices (.ags loaded into EE memory, played by another command),
   BGM loop points (loops the whole file), status replies (cmd 0x401 polled every frame).
   Old note: EZMIDI commands are accepted but produce nothing (no SPU2).
4. Then: the Prologue (IPU/PSS movies? more VU1 programs), battle (user's savestate).

## GPU renderer (default since 2026-11-30)

The GS runs in Direct3D 11 compute shaders on a copy of GS memory (docs/GPU_RENDERER.md):
60 drawn fps in menus and battle (software: 20-30). Bit-exact with the software GS on 2161
in-game frames (EP_GS_GPU_CHECK=1). `[Video] renderer = gpu | software`. Presenting is D3D11
(GDI fallback, EP_GDI=1). Shaders compile once (~6 s) into dist\shader_cache.
Late-frame black flashes (battle, fast boot) are hidden by keeping the previous picture
(user report 2026-11-30; EP_DISP_DIAG / EP_KEEP_BLACK).

## Game data without the image

`tools/extract_iso.py <iso> <dir>` writes the disc's files plus `disc_index.txt` (sector, size,
path); iso.c maps sector reads onto them, so nothing else changed and the image can be deleted.
build_from_iso.sh extracts into build/<config>/data (EP_NO_EXTRACT=1 skips). 2.6 GB (movies
1.2 GB). Reads are positional `ReadFile`s (thread-safe, no shared file position); audio no
longer reads the disc while holding its lock. Reads over 4 ms log `slow disc read`.

Hitches: `[hitch]` lines log any vblank interval over 25 ms with the thread's real CPU time,
time presenting, in the GPU GS and in VU1. Seen 25-58 ms bursts in one battle run, none in the
next two (same script); not disc reads (none logged). Ask the user for ep.log after a stutter.

## Settings file

`eternal-poison.ini` next to the exe (runtime/src/config.c): options table with defaults and
help text; written with defaults when missing, new options appended to an existing file,
unknown keys and bad values logged and replaced by the default. Environment variables override
it (EP_ISO, EP_SAVES, EP_SKIP_LOGOS, EP_NO_FRAMESKIP, EP_VOLUME as raw gain); debug switches
stay environment-only. The old ep.ini (`iso =`, written by build_from_iso.sh) is still read as
a fallback. To add an option: a row in `k_options`, then `config_bool/num/str` where it is used.

## Fast boot

The logos (atlus/bnglogo/fplogo.tm2) cannot be skipped with buttons. `host_seconds()` is a game
clock with a speed factor (log.c `clock_set_speed`); the boot runs at 32x behind a black screen
until the first BGM stream (title music), or 60 game seconds. Title after ~1.0 s real (8x: 2.3 s,
original 18 s); faster than ~32x the EE cannot keep up. Pad scripts, EP_SHOT and EP_EXIT_AFTER
are in game time: the title now comes at game ~33 s (8x: ~17 s). The scripts in this file were
timed with 8x: run them with `EP_SKIP_LOGOS=8`.

## Movies (IPU): working (2026-11-30)

New Game plays the opening movie (s04) with sound, then Character Select and the next movie.
The IPU is emulated (runtime/src/ipu.c, docs/IPU.md); the movie player also needed EZMIDI 0x205
fixed (1 = stream playing, was inverted) and 0x209 (stream ready). EZMIDI stream commands are now
modelled from the driver: 0x201 starts a stream in slot +284, 0x202 stops it (the "2 KB filler
clips" / snorting were 0x202 stops read as clips), 0x208 play/pause, slot volume persists.

## Music loops (2026-12-01)

Stream files are sections (intro, loop body) each padded to the 0x4000 interleave with all-zero
ADPCM blocks (header byte 0, no data). audio.c finds them at stream start (last block of each
chunk), skips the padding and loops to the start of the last section: seamless, intro once.
Before: whole file looped, with ~280 ms of padding audible at each section end.
User-confirmed seamless (2026-12-01).

One-shot streams (2026-12-01): jingles (bgm090, level up / victory) are streams too. Music marks
every ADPCM block "repeat" (flag 2); a jingle ends with flag 1 ("end", no repeat) and a flag-7
stop block. stream_sections looks for flag 1 in the last two chunks; such a stream stops there
(and 0x205 then reports it done). Before: the chime looped over the battle music.

## "Failed to save" message, but the save worked (fixed 2026-12-01)

libmc writes with an unaligned head: up to 16 bytes travel in the request (+32), then `size`
bytes from the EE buffer. The total is head + size and the game compares the returned count with
it. iop_mc.c treated `size` as including the head: the system file (8 + 0xe8c = 3732 bytes) got
3724 bytes written and returned, so the game showed the error; the file looked right only because
it is opened without truncation and kept its old last 8 bytes. Reproduced and verified with a
script ("Save successful."): load the newest save (it is preselected in the list), X at the door
opens the menu, SAVE is the 7th entry; saving over an existing slot asks to overwrite with "No"
preselected (Right, then X).

## Window scaling (2026-12-01)

[Video] scale = 1x | 2x | 4x | 8x | stretch (default). Integer modes show the 640x448 picture at
that multiple, centred, square pixels (so ~7% wider than a TV's 4:3; the largest multiple that
fits when the window is smaller). stretch fills the window at 4:3 with black bars. d3d.c sets a
centred viewport (d3d_present_srv now gets the picture size). Replaces the short-lived
`aspect` option. User saw tearing with the 4:3 stretch, mostly walking in the checkpoint area:
it was real tearing (a line in motion, not always): Present(0, ALLOW_TEARING). The user's G-Sync
(was off) hides it. Fix: [Video] vsync = true (default): Present(0, DO_NOT_WAIT) without
ALLOW_TEARING. Windows then changes the picture only at a refresh; DO_NOT_WAIT matters: without
it Present blocks when the queue is full, and with the window hidden behind others the game
crawled (300 vblanks in 20 s). With it a frame is dropped instead; the emulation never waits for
the monitor (user's monitor: 120 Hz, each frame shown twice).
Later: 16:9 without stretching (goals.txt), and CRT shaders must decide whether they get the
picture or the whole window.

## Playtest notes (2026-12-01)

- Battle animations ON now work (3D attack view), but performance is poor: profile next.
- Fast forward does not feel fully smooth in battle (every other frame of 120 shown; revisit,
  maybe pacing of the shown frames).
- Fast forward seemed to switch itself off at the end of a 3D animation. Only Tab toggles it
  (logged as "fast forward on/off"); check the log if it happens again.

## Fast forward (2026-12-01)

Tab toggles it ([General] fast_forward_speed, default 2). The game clock runs N x (as the fast
boot does: vsync, timers, alarms and IOP latency all follow it), the window shows ~60 of the N x 60
frames, audio streams and voices stay real time (the mixer pulls them). The fast boot now has its
own flag (main.c g_fast_boot) instead of "clock speed != 1". Measured: 120 vblanks/s, every frame
drawn, in the first battle. EP_FAST_FORWARD=1 starts with it on (test scripts).

## Crash after the first battle's closing dialogue (fixed 2026-12-01)

`call to 0x00304f48: no recompiled function` from a task thread (entry 0x21afd0, calls a function
pointer). The target is a thunk: `addiu sp,-16; sd ra; ld ra; j 0x304e88; addiu sp,16`. Its
address is built in code (lui+addiu) and passed the terminator check, but the "crossing" filter
dropped it: its own `j` back to 0x304e88 (an earlier function's start) looked like control flow
crossing the seed. program.py now treats a `j` to an instruction opening a stack frame as a tail
call. 43 more functions found (14,533 -> 14,576), the same pattern; 0x2f21d0 (found earlier at
run time) was one of them. Note: the runtime appends missed addresses to config/extra_functions.txt
relative to the working directory, so a run from dist/ cannot record them (the message says so).

## Open: battle freeze

- User: battle (after loading the save) froze after dealing lethal damage to an enemy (not the
  first). Log: no more GIF DMAs from game ~497 s, after voice v_94 (2 KB filler clips) and loads of
  /status/sys041/044 (popup icons); no unmodelled command logged. Needs the thread dump that F12
  now writes into ep.log. User retest 2026-12-01: whole first battle, several kills, no freeze
  (likely fixed by the 0x205/0x202 changes).

Automated test scripts with event anchors: docs/TEST_SCRIPTS.md.

## Open gameplay bugs (user playtest 2026-11-30)

1. **Fixed (user confirmed): no attack/skill range, enemies idle, auto-turn right after moving.** The range gatherer
   (0x10f7c0, shared by the player cursor and the AI at 0x118f00) filters cells by height
   around the unit's own cell; that height comes from a max search (0x113ec0) seeded with
   0xFFFFFFFF, which is -3.4e38 on the PS2 FPU but NaN on x86, so no cell was ever found, the
   unit's height read 0 and every neighbour (height 240) failed the +-180 filter. FPU/VU
   operands with exponent 255 now read as +-FLT_MAX (`fpu_in`). The same fix cured the
   character turning right on its own after a move.
1b. **Battle 3D attack view (Options toggle) -> white screen, hangs.** With the toggle off,
   attacks work (user confirmed enemies attack now). F12 dumps in logs/battle_3d_view/
   (on_white_* = stuck, off_ok_* = toggle off). Deferred by the user; likely new data loads,
   VU1 images or IPU. The user wants this view to load faster than on the PS2.
2. Fixed (user confirmed): no sound on START at "Press START". The EE maps its SE numbers
   to (bank, id) through a table it builds from the start of each .th (the 1 KB SEINTBL), which
   EZMIDI copies to the EE address in the load request (+296, size +300; EE 0x602028) before
   the completion callback (0x190488). We never copied it, so the map kept its defaults and SE 0
   (START) became "bank 1 id 127". The map now matches PCSX2 byte for byte.
   SE command list (0x401): 10-word entries from word 0 until command 0, then word 0 cleared;
   1 = SE on {1, slot, bank, id, velocity, ...}, 2 = stop slot, 3 = volume/pan, 4 = all off.
   `EP_DUMP_BANKS=1` writes the loaded .th/.bd (game data, keep out of the repo).
3. Voices: 22.05 kHz and 32 kHz sounded too deep; now 44.1 kHz (confirm by ear).
4. Fixed: snorting after dialogue (2 KB filler voice entries), SE repeats, voice status (0x205).

## Flicker / frame pacing

Cause found: the game draws a frame's scene only if the previous frame's GS FINISH interrupt
set flag `gp-21756` (handler `0x1b3560`; `f_001b3500` clears it right after the DMA kick;
the check is right after `sceGsSyncV`). Whenever the EE thread is late (it used to wait for the
GS at every present and every upload) the next frame is drawn empty (clears only) = black
flicker. Fixed so far: present captures the display asynchronously in GS queue order
(`gs_display_request`), uploads/CLUT loads/hazards are queue jobs, bulk IMAGE path, 1 ms
timer resolution for idle waits. Logos: 0 black frames, 60 fps.
Profiling the EE (`EP_PROF=1` + `EP_EXIT_AFTER=s`, then `tools/profres.py
build/Release/eternal-poison.exe eeprof.txt`) showed VU1 is cheap (~2%); the GS workers are the
bottleneck (title ~15 ms/frame, battle ~17-22 ms with 8 workers). Frame skipping now drops
primitives for a vblank interval when the GS is a frame behind (`EP_NO_FRAMESKIP=1` disables);
the window never shows a half-drawn frame. Result: 60 fps, no black frames on the title, ~20%
of title primitives skipped. Next for speed: a faster rasterizer (specialised span loops) or
the GPU renderer from goals.txt. One unexplained slow stretch: 300 vsyncs took 8.7 s around
30-38 s after boot in one run.
Measure with `EP_COUNT_BLACK=1` (perf line "presented N frames, M black"; note mostly-black
screens such as the copyright count as black), `EP_TIMELINE=from,to` (vblank / FINISH /
GS handler times), `EP_DISPLAY_LOG` (perturbs timing: it drains the GS every vsync).

## Future goals

The user keeps `goals.txt` (ISO picker, button remap and prompt styles, save location,
GPU renderer, skip logos, 16:9, fast forward, Discord, Linux). Priority is still running
correctly; when touching related code, keep these in mind (e.g. config in ep.ini).

## How the title bugs were found (method worth reusing)

- `EP_GS_DEBUG_FRAME=N` lists primitives (with vertices); VU1 output with all XY at the
  XYOFFSET and Q = FLT_MAX meant a zero transform matrix.
- `EP_VU1_DUMP=1` + `tools/vudis.py` disassembled the VU1 program; `EP_VU1_TRACE=1` showed the
  matrix rows it loaded; the VIF trace (on during debug frames) showed the EE sent zeros.
- `EP_DUMP_RAM=4` vs the user's SS2 savestate `eeMemory.bin` at the camera matrices pinned it to
  the look-at function; reading its VU0 macro code found vf0 and OPMSUB.
- lldb hardware watchpoints on guest RAM: `watchpoint set expression -w write -s 4 --
  (*(char **)&g_ram) + 0xADDR` (break on `kernel_run_main` first) name the recompiled function
  that writes a guest address; `-w read` finds readers (that is how the pad bug was found).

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
  MFIFO, a GPU backend. The threaded software GS keeps 60 fps on the title.
- GS threading: workers own interleaved 8-row bands; the queue drains before transfers,
  display and debug reads and on hazards (texture/CLUT source drawn earlier in the queue,
  a buffer rewritten in another layout); feedback primitives read a VRAM snapshot.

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
  The user's captures are in `logs/` (git-ignored) (PCSX2 savestate, memory cards, GS dumps with PNGs).
- PCSX2 reference sources fetched for layout checks (scratchpad, may be gone):
  GSState.cpp (dump format), GSTables.cpp, GSLocalMemory.h, GSClut.cpp.

## Debug switches

`EP_TRACE=1` syscalls, `EP_TRACE_RPC=1` RPC calls, `EP_SAMPLE=1` thread dumps every 2 s
(Diag build shows guest call stacks), `EP_DUMP_EZMIDI=1` EZMIDI request buffers,
`EP_PAD_SCRIPT="t:button,..."` (game seconds), `EP_SKIP_LOGOS` (default 8x until the title music; 0 = off, N = speed), `EP_ISO=path`. gsreplay: `GS_DEBUG=1|2`,
`GS_PROBE=x,y`, `GS_TEX=tbp,tbw,psm,w,h`, `GS_VRAM_OFF` (default 425), `GS_PROF=1` (sampling
profile to gsprof.txt, resolve with `tools/profres.py exe gsprof.txt [function]`).
Runtime: `EP_SHOT=s1,s2`, `EP_HEADLESS=1`, `EP_GS_DEBUG_FRAME=N` (also VIF trace and VU1
program/XGKICK log that frame), `EP_VU1_DUMP=1`, `EP_VU1_TRACE=1`, `EP_GS_TRX=1`, `EP_GS_THREADS=n`
(0 = draw on the EE thread), `EP_DUMP_RAM=s1,s2`, `EP_WATCH=a,b`, `EP_BREAK=hex` (Diag).
