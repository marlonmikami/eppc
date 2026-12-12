# Status and handoff

Read this first when resuming work (also after a context reset). The general method and every
solved pitfall are in `PS2_PORT_PLAYBOOK.md` (repo root). Keep this file short and current:
update "Where things stand" and "Resume here" whenever a piece lands. Finished investigations
(causes, methods, measurements) go to `docs/HISTORY.md`, dated.

## Where things stand (2026-12-12)

| Area | State |
| --- | --- |
| Recompiler | complete for this game, 14,756 functions (C++ exception landing pads included, 2026-12-11) (thunk tail calls fixed 2026-12-01, playbook section 5) |
| EE kernel HLE | threads, semaphores, INTC/DMAC handlers, alarms (timer 2), SDK patches skipped; Shift+F12 / EP_EXIT_AFTER dump every thread's state |
| SIF / IOP HLE | loadfile, fileio, cdvdfsv, padman (keyboard + XInput), mcserv (host folders, load and save; saves/mc0 is also a PCSX2 folder card), EZMIDI (files, streams, voices, SE banks) |
| Graphics | VIF1, VU1 recompiled from the programs on the disc (~10 host cycles per pair, exact), GS on the GPU (D3D11 compute, bit-exact with the software GS; docs/GPU_RENDERER.md), graphics on its own core: locked 60 fps on desktop PCs, the 3D attack included. **In progress:** a third, "hardware" renderer, "GPU (fast)" (docs/HARDWARE_RENDERER.md): every primitive of the scripted routes on the fast path, within 3 levels of the exact renderer on the regression set (section 13), not released yet. Internal resolution 2x-6x for "GPU (fast)" (`resolution_scale`, docs/HIGH_RESOLUTION.md; done 2026-12-11, not released yet) |
| Movies | IPU IDEC, movies with sound |
| Sound | music (seamless loops, one-shot jingles), sound effects (including each 3D attack's own bank, fixed 2026-12-11), voices, battle voice lines from EE memory (EZMIDI 0x600, 2026-12-11), movie sound. The driver's full command list and the sound health check: docs/EZMIDI.md. The game's mixer, SE volume / pan and stops, looping SEs (2026-12-11, waiting for the owner's PCSX2 comparison). Not modelled yet: reverb |
| Front end | "Eternal Poison Recomp.exe" 1.0.0-beta.2 (EP icon, no console, DPI-aware), game.ini, settings menu (F1 / Esc / Back+Start: remapping, every option, shader on/off and parameters, restart, quit, About), logo skip, fast forward (L3 / Tab), picture size modes, borderless fullscreen, vsync, performance overlay (F3: off / FPS / detailed with frame-time graph and a hitch log, 2026-12-12), F12 screenshots, pause or mute in the background, save backups at start, crash dump, data folder (no ISO needed) |
| Post-processing | RetroArch slang presets through librashader (five curated presets; docs/SHADERS.md), a background picture around the game's, HDR10 output (docs/HDR.md) |
| Widescreen | [Video] widescreen: the PCSX2 16:9 patch as switchable code patches (docs/WIDESCREEN.md); menus stay stretched |
| Game fixes / extras | dialog text over its box (the game's own bug), anti-flicker filter on/off, short memory card screens, Xbox button prompts, the title's copyright lines drawn smooth, the font's stray marks under z and ~ (data fixes as the disc is read, iso.c), the message box lace seam; list: docs/PORT_FEATURES.md "Fixes to the original game" |
| Gameplay | first battle to the end, the next scenes, saving, battle animations ON (3D attack view) |
| Packaging | tools/make_package.py + tools/setup.py + the launcher (runtime/launcher): the player's PC builds the game from their own disc image on first run (~50 s); released by hand on GitHub Releases |
| Low-end PCs | Ryzen 7 5700U / Vega 8 laptop (owner): title and field fine since the column-table fix (2026-12-10); battles GPU-bound at ~30 fps with 3D attacks on with the exact renderer; the hardware renderer ("GPU (fast)", not released yet) holds 60 fps there, the 3D attack included (test.3, 2026-12-11: 6.6-8.5 ms GS busy, no frame over 24 ms) |
| Tools | input recording/replay, parallel test runs and the watchdog, VU1 run capture + vu1replay, graphics stream replay, GS dump writer + gsreplay, EP_GS_STUDY (GS memory use, GPU time), frame profiler, the performance overlay's hitch log, gs_compare `--scale`, Diag tracing (docs/TOOLS.md) |

## Resume here

**Parked (2026-12-12, owner: no priority): the Japanese disc (Poison Pink, SLPS_258.54,
VER 1.03; the USA disc is VER 1.00).** Tested: its executable recompiles (14,747 functions
against 14,756) and runs on our runtime: title, menu (circle confirms), the prologue movie,
no crash in ~50 s. Test build: `cmake -S . -B build/jp -DEP_GENERATED_DIR=<its generated>
-DEP_GAME_ELF=SLPS_258.54` (both default to the USA ones), plus stubs for the five USA
functions runtime/src/target_info.c calls. Missing for real support: the setup accepting
both discs, and the address-based features (code patches, logo skip, monster info) moved to
the Japanese executable's addresses, best with a tool matching functions between the two
executables; recordings of the Japanese version to test them.

**Done (2026-12-12): monster info while targeting** (owner's goal "press Y to see an enemy's
weakness while targeting"). Triangle while choosing a target opens the unit's STATUS, circle
goes back to the same targeting; runtime/src/target_info.c with five code patches; attack,
skill and combo targeting; the owner tried it ("working fine") (docs/TARGET_INFO.md, PORT_FEATURES.md "Changes to the gameplay").
The first readable-C piece of the targeted decomp: it calls the game's own functions by name.

**Done (2026-12-12): choppy walking with the GPU renderers** (town stairs; owner: "Feels
awesome!"). The present raced the graphics thread (HISTORY.md "Uneven pictures with the GPU
renderers"); the overlay now counts skipped pictures, so this shows on screen if it comes back.
Next: ask the owner.

**Done (2026-12-11/12): higher internal resolution** for "GPU (fast)", 1x-6x
(`[Video] resolution_scale`, default Native), steps 1-6 of docs/HIGH_RESOLUTION.md (7.1, the
owner's decisions in section 8). Checks: GS memory and the picture at sample (0, 0) identical
to native at every scale (gs_compare `--scale`), the PCSX2 6x comparison, GPU time 3.55 ms per
frame at 6x in the 3D attack (desktop). Found along the way and fixed: marks under letters
(the font's own data, and sub-samples reading the next font cell; HIGH_RESOLUTION.md 4.7).
In dist, not released yet. Owner's rule since: faults of the original game are fixed when
found (PORT_FEATURES.md "Fixes to the original game").

**Parked (2026-12-12): upscaling.** The dialog font is redrawn sharp at 2x and up (BIZ UDPGothic
Bold, HIGH_RESOLUTION.md 4.8); the menu's "Upscaling (Work in progress)" group holds Internal
resolution. Owner: a CRT shader looks better almost everywhere, and much of the text is baked
into pictures; no more upscaling work for now. Open if it comes back: the anti-flicker filter
doubles sharp letters (4.8 "Known").

**Now (2026-12-11 evening): textures for "GPU (fast)"** (owner: "We can start on 3"); the
owner's three items are done, and "GPU (fast)" is the default renderer.
- Done today: "GPU (fast)" passed the final check on the owner's recordings 0-8 (largest
  difference 4 levels); the lockstep "real-time leak" was the owner's controller (scripted
  runs now ignore it); the threaded software renderer's speckles fixed; reverb needs nothing
  (the game only turns it off); the game's reset combo switched off (the menu has "Restart
  game"). Before player-facing work, read docs/PORT_FEATURES.md.
- Owner, 2026-12-11: "GPU (fast)" (`hardware`) is the default renderer (config.c; existing
  game.ini files keep their setting). dist updated (17:26 build; the 16:12 one is
  eternal-poison.previous.exe). The next release is the owner's call.
- **Renderer performance: good enough, parked (owner, 2026-12-11).** For a later visit
  (HARDWARE_RENDERER.md 13.8): the GS memory work is about half the GPU GS time (the game
  re-uploads textures and CLUTs every frame): first check how much is real GPU work and how
  much the GPU waiting between timestamps, then skip re-uploads of unchanged textures.
  Textures straight from drawn surfaces and fewer target copies would save only 5-10 %.
- **Next:** release 1.0.0-beta.3 (owner, 2026-12-11).

**Now (2026-12-10): the hardware GS renderer** (docs/HARDWARE_RENDERER.md; owner approved the
direction, the toggle and the menu names "GPU (exact)" / "GPU (fast)" / "Software (CPU)").
- Owner, 2026-12-10: work on the desktop first; the laptop checkpoint comes later (the laptop
  plays today with the 3D attack animations off).
- Steps 1 (renderer split) and 1b (tools: tools/gs_corpus.py, tools/gs_compare.py with
  `--bisect`, gsreplay GS_PRIM_LIMIT / GS_VRAM_OUT / GS_NO_PNG) **done and committed**
  (2026-12-10); details in docs/HISTORY.md and HARDWARE_RENDERER.md section 7.
- Step 2 **working, not committed yet** (2026-12-10): `[Video] renderer = hardware` (F1 menu
  "GPU (fast)"; gsreplay `GS_GPU=3`): runtime/src/gs/gs_hw.c / gs_hw.h / gs_hw.hlsl on top of
  the exact renderer, which keeps everything the new one does not draw (as built: HARDWARE_RENDERER.md
  section 11). Results: the regression set (93 dumps, 196 frames) against the exact renderer
  has **no differing areas**, 10,759 pixels > 2 levels, 135 > 16, all scattered; 98 % of
  primitives drawn by the new path (the rest: 16-bit targets, blends that do not fit, feedback,
  DATE); ws_battle route ok. Desktop GPU time per vblank about the same as the exact renderer
  (0.54 vs 0.56 ms: both tiny on the RTX); the heavy battle frames are lighter.
- Committed (45ee2a9). **Laptop test build** (2026-12-10): build/release/1.0.0-beta.3-test.1/
  Eternal-Poison-Recomp-1.0.0-beta.3-test.1.zip (version not committed; packaged with
  `make_release.py --allow-dirty`, package test passed). make_release's route test now allows
  the first start's ~8 s shader compile (it tripped the watchdog: HOST_HUNG); players never
  run the watchdog, but the 8 s cold start itself is a candidate fix (ship a compiled shader
  cache with the package).
- Laptop checkpoint done (2026-12-10): battle GS busy 4.4-5.5 ms (fast) vs 9.4-10.7 (exact),
  both 60 fps there; the remaining cost was mostly syncing around the primitives that still
  fell back.
- Step 3 **working, not committed yet** (2026-12-10; HARDWARE_RENDERER.md section 12): DATE,
  every blend form (exact "pre" blends, shader blending from a target snapshot), the soften
  pass, 16-bit frames (the shadow mask as a float sum that wraps), lazy loads. **No primitive
  of the scripted routes falls back**; loads per 10 s 1,000-1,950 -> 0. Regression set: no
  areas, 11,353 > 2, 151 > 16. Desktop GPU time 0.43 ms vs 0.59 exact.
- Laptop run of the step-3 build done (2026-12-10): 3D attack GS busy 4.2-5.7 ms (fast) vs
  10-15 ms, max 40 (exact); **fast holds 60 fps in the 3D attack**, exact does not. Whole run
  4.3 vs 8.8 ms. First start compiled shaders for 11.4 s (cached afterwards).
- Step 3 committed (3ae922b). Cold-start shader compile removed (2026-12-11): the package ships
  game/shader_cache, compiled by the build's program (`--compile-shaders <folder>`,
  tools/make_package.py). The names hash only the sources (in libep_gs.a), so they match on
  every PC; tools/make_release.py fails if the first start compiles anything.
- Owner, 2026-12-11: prove "GPU (fast)" correct before more; the owner records playthroughs
  (`--record`). `tools/gs_corpus.py --recording <file>` turns one into regression dumps (every
  20 s and at each F12; game: EP_GS_DUMP_EVERY). recording_16: 4 dumps (rec_recording_16_*),
  no areas; the battle-intro "Victory / Vanquish All Enemies" screen had 6,201 pixels 3-6 levels
  brighter on fast: blend rounding (fixed, below).
- **Matching the exact renderer, 4 steps, working, committed 2026-12-11**
  (HARDWARE_RENDERER.md section 13): (1) triangles take every value from the exact renderer's
  integer set-up (`gs_gpu_tri_setup`, shared) in the pixel shader; (2) edges checked with
  `GS_HW_BBOX`: the rasterizer already covers every GS pixel; (3) long dumps (build/gs_long,
  `gs_corpus.py --frames 240`) with a drift column in gs_compare; (4) truncating blends (a bias
  in the shader, `BM_FLOOR`) and a CPU-side record of texture alpha, since alpha above 128
  occurs (the 3D attack's damage splash was drawn too faint since step 3). Regression set
  (97 dumps): 187 pixels > 2, **0 > 16** (was ~18,300 and 188); long dumps (23, 5,496 frames):
  0 > 16, largest 5 levels.
- Laptop, test build 1.0.0-beta.3-test.3 (2026-12-11): fast 60 fps throughout, 3D attack
  6.6-8.5 ms average, worst 13 ms; exact 12-14 ms, worst 44 ms, about 40 stutters.
- **Known:** ws_town_05 drifts (7 -> 407 pixels > 2 per frame over 240 frames, all within
  5 levels): the truncation bias cannot go below 0 for a dark colour at low alpha (13.4). One
  231 ms pause on the first frame with fast (laptop); not looked into yet.
- Test scripts on lockstep (2026-12-11): all 19 pass 3 of 3 and repeat exactly under
  `EP_LOCKSTEP=1`; each now starts with `# lockstep=1` (ws_town used to stall 3 of 4 on the
  real-time clock). Owner recordings 12, 14 and 15 cannot replay on either clock (12 not from the
  start; 14 and 15 wait for a randomly chosen battle voice line); docs/DETERMINISTIC_RUNS.md.
- Sound fix (2026-12-11, owner's new recording_0, prologue battle): the 3D attacks' own SE banks
  (e.g. mg08to10) were filed under the request number instead of the bank number (+292 >> 16), so
  their sounds (the spell's hit) were silent; and EZMIDI 0x600 (battle voice lines played from EE
  memory) was not modelled. Both fixed, the owner confirmed by ear against PCSX2.
- Sound health check and driver study (2026-12-11, owner asked for sound bugs to be found
  without them): tools/irx_study.py read the game's sound driver (EZMIDI.IRX): every command
  and the per-frame SE list, in docs/EZMIDI.md. Every run now logs `sound] PROBLEM:` for any
  sound the port cannot play, and parallel_runs marks such runs SOUND (proven with the old
  bank bug put back). 0 problems on the routes. Found, not fixed yet: the mixer command (0x001:
  music at about half volume in the game's own mix) and SE volume changes (half the effects
  turned down) are ignored, so effects and music may be too loud against PCSX2; SE stops
  ignored. Next for sound: map the mixer's slot kinds and apply it, SE volume; then the
  spectrogram comparison (owner: later).
- Sound mix (2026-12-11, same day): the mixer (0x001) now scales SEs, music and voices by the
  game's own values (music at 0x88 of 0x100, 0x48 in battle), with the slot kinds from 0x203;
  SE list types 2-4 stop (with each sample's release from the bank) and set volume / pan by
  the game's handle; looping SE samples loop until stopped. 5 routes ok, 0 problems.
  Owner compared with PCSX2 by ear (2026-12-12): sounds fine; the spectrogram comparison is
  not needed.
- C++ exceptions (2026-12-11, owner's recording_7: crash at the end of the pub's game of
  skill): the game throws and catches a C++ exception there (its script code), the first one
  the port met. The recompiled unwinder could find the handler but not jump to it, so the
  game aborted. Now the recompiler makes every landing pad an entry point and the runtime
  resumes the owning function (docs/CPP_EXCEPTIONS.md); `.eh_frame` also seeds function
  starts (+180 functions). recording_7 replays back to the pub dialogue. The owner's
  2026-12-11 recordings 0-8 carry their content as line 2 (`# content ...`).
- dist (2026-12-11 16:12): the exe with the sound mix and the C++ exception fix; the one before
  (sound mix only) is eternal-poison.previous.exe.
- The owner's new recordings (2026-12-11, dist/recordings 0-8, all from the start with
  lockstep; contents on line 2 of each file): prologue battle, new game paths and the opening
  movie, Twilight's Rest, Uzaporium, Traviata house, the pub's game of skill, town walking
  with the stick. Run as the "GPU (fast)" renderer's final check the same day: 40 GS dumps
  (every 20 s; recordings 1 and 2 every 3 s), exact vs fast: 177 pixels > 2 levels, 0 > 16,
  largest 4, no areas (docs/HARDWARE_RENDERER.md 13.6). Item 1 below is done.
- The "real-time leak" (item 2, found 2026-12-11): it was the owner's controller. Scripted
  runs ignored the keyboard but still read controller 0 (XInput reads it whatever window has
  the focus), so playing beside the tests steered them. Scripted runs now ignore it
  (iop_pad.c). Checked: ws_rest 4 runs under full CPU load and ws_rest / ws_town 3 runs each
  with the GPU busy: identical to the baseline. Tests may run while the owner plays.
- The smaller gaps (item 3, 2026-12-11):
  - **Threaded software renderer speckles: fixed.** A 4-bit texture upload was split
    between the workers row by row, but a byte holds two texels that can come from different
    rows of a column; two workers rewrote the same byte and lost a texel. Rows now go out
    in 16-row groups (gs.c `upload_do`). All 132 dumps (build/ref/gscorpus and
    gscorpus_rec1211) give the same GS memory on the workers as on one thread.
  - **Reverb: nothing to model.** Every script and recording sends 0x003 only with mode 0
    (off). The sound check now reports any other mode with its values.
  - **SoftReset: the combo is switched off.** L1 + R1 + Select + Start (game mask 0x90c)
    made the game restart itself (LoadExecPS2 of its own program, arguments "40" and "R"),
    which stopped the port with a FATAL message. Owner (2026-12-11): no reset combo, it can
    be hit by accident, and the settings menu has "Restart game". A code patch
    (`no_reset_combo`, always on) skips the game's check. A restart through a new process
    was built first and removed again: it duplicated the menu's restart, which I had not
    checked. The port's player features are now listed in docs/PORT_FEATURES.md.
- **Owner's order (2026-12-11), all three done the same day:** 1. the new recordings through `gs_corpus.py --recording`,
  exact vs "GPU (fast)" (the last step before it ships); 2. the real-time leak in lockstep runs
  (Open items); 3. the smaller gaps: reverb (EZMIDI 0x003), the threaded software renderer's
  speckles, SoftReset (LoadExecPS2 of the game itself).
- **After that:** textures read straight from drawn surfaces (about 3 write-backs per frame left), fewer
  target copies: measured 2026-12-11, small gain, parked (above).

**Release.** **1.0.0-beta.3 published 2026-12-11 by the owner** (commit 9eda61d; build/release/1.0.0-beta.3: zip, .sha256,
release_notes.md; the package test passed: setup from the image, then the ws_battle route), for
the owner to publish (tag v1.0.0-beta.3 on 9eda61d, pre-release). New since beta.2.1: "GPU (fast)" the
default, the game-of-skill crash, the sound mix, the reset combo off, F3, precompiled shaders.
beta.2.1 (2026-12-10, branch hotfix-1.0.0-beta.2.1): the prologue battle freeze.
**1.0.0-beta.2 is out** (published by the owner on GitHub 2026-12-10, pre-release,
tag v1.0.0-beta.2 = commit 60744d8): the integrated-GPU fix (commit d82bb85), the renderer split
(no visible change) and a presenter lock-order fix (deadlock risk with the software renderer);
made with `tools/make_release.py` (zip + .sha256 in build/release/1.0.0-beta.2/). beta.1 came
out 2026-12-09. Release notes are written on the GitHub release page (title "vX - summary",
pre-release; layout as beta.1: what's new, updating, install, beta note). Clean-PC test: passed
(owner's laptop, 2026-12-12).

**TODO soon (owner, 2026-12-10): targeted decomp** (rewrite only what a feature needs; the
recompiled game keeps running; no full / matching decomp). First two pieces:
1. **Function override**: recomp/codegen.py leaves out a listed function and the build links a
   hand-written C version with the same entry (signature `void f_XXXXXXXX(Cpu *c)` like the
   generated ones); a list file (address, name, source file). About a day.
2. **Names file** (started 2026-12-12 as docs/GAME_NAMES.md: the battle controller and its
   states, the battle map, UI tree, input): address -> function / variable name, struct layouts; used by the generated
   code (comments or names), the tools (traces, profiler, disassembler) and the overrides, so
   what is learned accumulates.
Then a first feature to rewrite (suggested: the text renderer, for the sharper-text goal);
verify each rewrite against the recompiled original with replays.

**Done (2026-12-10): deterministic runs** (docs/DETERMINISTIC_RUNS.md): the lockstep clock,
on for recordings from the start (tools/record.bat, `--record`) and their replays; a recording
session and its 8x replay match line for line. Older recordings replay as before.

**SELECT prompt: never shown (checked 2026-12-12).** The sheet's SELECT cell is sysicn sprite 12. The
game's icon drawer (0026a780, 22 calls) never asks for it; text escapes (`@ N`, `@ ` + space for
START/SELECT, in 0026a068) only ever use START ("Give Up" in Stones of Fate) in every file and the
executable; the one other screen loading the sheet (the pub's Stones of Fate) never drew it in
rec7 (EP_TEXMAP_WATCH, with a control). The Diag build died right after the game's C++
exception in rec7: fixed the same day (the resume now restores every register;
docs/CPP_EXCEPTIONS.md, "The second trap").

**Waiting on the owner:**
trying saves/mc0 as a folder card in PCSX2.

**After the beta:** PCSX2 save import (copy saves from a .ps2 card image, tools/mcd.py reads
them, or a folder card into saves/mc0; README planned feature); rendering at 2x (easier on the
hardware renderer: docs/HARDWARE_RENDERER.md section 9); PlayStation controllers (no test
controller yet).

## Open items

- **CPU-side performance** (not needed on desktop PCs; for weak CPUs): 2a split the graphics
  thread (VIF1+VU1 / GS submission), 2b VU1 runs in parallel when independent, 3a reuse VU1
  results (same program and inputs), 4 VU1 on the GPU (research; "could change everything for
  these ports"). Background: docs/PERFORMANCE.md, HISTORY "Performance plan".
- DMA register state after a transfer: CHCR bits 16-31 (TAG), IPU refe TADR, channels completing
  at once (owner: only with a game that reads them).
- Testing tools not built yet: snapshots (savestate-like), bug-report mode for players (the
  watchdog without exiting), a thread-ownership checker (Diag).
- Game independence: the `EP_` prefix of the debug switches (when a second game starts); a
  `ps2-recomp-template` repository (HISTORY, end of the task list); the agent guide
  (docs/AGENT_GUIDE_DRAFT.md) becomes CLAUDE.md when agreed.
- Fonts (sharper text): the English font is `/system/eng.dat` in DATA/SYSTEM.DAT, a 256x288
  4-bit image holding two 2-bit fonts, 24x24 cells; widths in `eng_pro.dat`; extracted in
  `logs/fonts/`. `kanji.dat` / `kantable.dat` not decoded.
- Owner's goals still open (goals.md): widescreen menus, icon tooltips, sharper text, higher
  resolution, auto updater, Linux, more than 60 fps, runs well on modest PCs.
- Longer-term ideas (2026-12-10): save states, depth-buffer post effects (AO, depth of field on
  the 3D maps). HD texture packs: dropped (owner, 2026-12-12: the existing AI-upscaled pack
  looks bad; not supported).

## Renderers

`[Video] renderer = hardware | gpu | software` (EP_RENDERER), read at start:
- `hardware` ("GPU (fast)", the default since 2026-12-11): the GS on the GPU's drawing
  hardware, within a few shades of `gpu` (docs/HARDWARE_RENDERER.md).
- `gpu` ("GPU (exact)", the default 2026-11-30 to 2026-12-11): the GS in Direct3D 11 compute shaders on a copy of GS memory
  (docs/GPU_RENDERER.md), bit-exact with the software GS. Shaders are cached in shader_cache
  next to the exe; the package ships them precompiled.
- `software`: the threaded CPU GS, the reference.

Presenting is D3D11 (GDI fallback, EP_GDI=1). Late-frame black flashes are hidden by keeping
the previous picture (EP_DISP_DIAG / EP_KEEP_BLACK).

## Game data without the image

`tools/extract_iso.py <iso> <dir>` writes the disc's files plus `disc_index.txt` (sector, size,
path); iso.c maps sector reads onto them, so nothing else changed and the image can be deleted.
build_from_iso.sh extracts into build/<config>/data (EP_NO_EXTRACT=1 skips). 2.6 GB (movies
1.2 GB). Reads are positional `ReadFile`s (thread-safe, no shared file position); audio no
longer reads the disc while holding its lock. Reads over 4 ms log `slow disc read`.

Hitches: `[hitch]` lines log any vblank interval over 25 ms with the thread's real CPU time,
time presenting, in the GPU GS and in VU1. Seen 25-58 ms bursts in one battle run, none in the
next two (same script); not disc reads (none logged). Ask the user for game.log after a stutter.

## Settings file

`game.ini` next to the exe (runtime/src/config.c): options table with defaults and
help text; the settings menu (overlay.cpp) lists the table and changes values in place (config_set); written with defaults when missing, new options appended to an existing file,
unknown keys and bad values logged and replaced by the default. Environment variables override
it (EP_ISO, EP_SAVES, EP_SKIP_LOGOS, EP_HDR, EP_SHADER, EP_NO_FRAMESKIP, EP_VOLUME as raw gain); debug switches
stay environment-only. The old ep.ini (`iso =`, written by build_from_iso.sh) is still read as
a fallback. To add an option: a row in `k_options`, then `config_bool/num/str` where it is used.


## Graphics path notes

- VU1 (`runtime/src/gs/vu1.c`): upper and lower read old registers, upper wins on the same
  VF; Q/P latencies (DIV/SQRT 7, RSQRT 13, EFU per op) counted in pairs plus FMAC stalls;
  branch VI hazard; E bit ends after the next pair; I bit loads I. MAC/status/clip flags reach
  the flag registers 4 cycles late, as on the hardware (V1_FLAG_LATENCY; the shadow-volume
  microcode depends on it). Recompiled images: docs/VU1_RECOMPILER.md. Opcode table: PCSX2
  `VUops.cpp`, or the lists in `recomp/r5900.py` (upper ops share the VU0 macro numbering).
- VIF1 stream framing: leftovers are carried from a quadword boundary so DIRECT data lands
  quadword-aligned; with CHCR.TTE the tag's upper 64 bits are VIF codes.
- DMAC CHCR bit 0 = 1 means *from* memory (the normal direction for VIF1/GIF).
- Not modelled (this game does not need them): PATH3 masking (MSKPATH3), VIF1 STAT/interrupts
  (MARK, IRQ bit), MFIFO.
- GS threading: workers own interleaved 8-row bands; the queue drains before transfers,
  display and debug reads and on hazards (texture/CLUT source drawn earlier in the queue,
  a buffer rewritten in another layout); feedback primitives read a VRAM snapshot.

## Map

- `recomp/`: `r5900.py` decoder, `program.py` function discovery, `codegen.py` C generator.
- `runtime/include/ps2cpu.h`: Cpu struct and inline ops used by generated code.
- `runtime/src/`: `main.c`, `kernel.c` (EE kernel, syscalls, scheduler, stall detector,
  `EP_SAMPLE`), `hw.c` (registers, timers, DMAC, vsync), `memory.c`, `sif.c` (SIF cmd/RPC),
  `iop_*.c` (HLE IOP servers), `iso.c`, `vu0.c` (VU0 micro: stub), `gfx.c` (graphics thread,
  renderer choice), `d3d.c` (presenter), `overlay.cpp` (settings menu), `config.c` (game.ini).
- `runtime/src/gs/`: `vif.c`, `vu1.c` (+ recompiled images), `gif.c`, `gs.c` (software GS and
  the backend hooks), `gs_mem.c` (layouts), `gs_gpu_mem.c` + `gs_mem.hlsl` (GS memory on the
  GPU, shared), `gs_gpu.c` + `gs_gpu.hlsl` (the exact GPU renderer), `gs_study.c` (EP_GS_STUDY).
- `tools/`: every tool with its doc is listed in docs/TOOLS.md.
- Reference data (git-ignored): `build/ref/state/` (unzipped savestate),
  `build/ref/gsdumps/*.gs` (decompressed GS dumps), `build/ref/out/` (renders).
  The user's captures are in `logs/` (git-ignored) (PCSX2 savestate, memory cards, GS dumps with PNGs).
- PCSX2 reference sources fetched for layout checks (scratchpad, may be gone):
  GSState.cpp (dump format), GSTables.cpp, GSLocalMemory.h, GSClut.cpp.

## Debug switches

`EP_TRACE=1` syscalls, `EP_TRACE_RPC=1` RPC calls, `EP_SAMPLE=1` thread dumps every 2 s
(Diag build shows guest call stacks), `EP_DUMP_EZMIDI=1` EZMIDI request buffers,
`EP_PAD_SCRIPT="t:button,..."` (game seconds), `EP_SKIP_LOGOS` (0 = play the logos, 1 = skip), `EP_ISO=path`. gsreplay: `GS_DEBUG=1|2`,
`GS_PROBE=x,y`, `GS_TEX=tbp,tbw,psm,w,h`, `GS_VRAM_OFF` (default 425), `GS_PROF=1` (sampling
profile to gsprof.txt, resolve with `tools/profres.py exe gsprof.txt [function]`).
Runtime: `EP_SHOT=s1,s2`, `EP_HEADLESS=1`, `EP_GS_DEBUG_FRAME=N` (also VIF trace and VU1
program/XGKICK log that frame), `EP_VU1_DUMP=1`, `EP_VU1_TRACE=1`, `EP_GS_TRX=1`, `EP_GS_THREADS=n`
(0 = draw on the EE thread), `EP_DUMP_RAM=s1,s2`, `EP_WATCH=a,b`, `EP_BREAK=hex` (Diag).
