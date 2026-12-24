# Tools and debug switches

An index of what is available for testing and debugging, grouped by question.
Details are in the linked documents.

Switches are environment variables (`EP_...`) set when starting the game; "Diag"
means the diagnostic build (`tools/build.sh Diag`, slower, with a guest call stack).

## Reproducing a scene

| Tool | What it does | Details |
| --- | --- | --- |
| F9 recording | records the player's buttons into `recordings\recording_N.txt`, and copies the saves it starts from to `recordings\recording_N_saves\`; `--record` / tools/record.bat records from the start | docs/INPUT_RECORDING.md |
| `EP_PAD_SCRIPT=file` | replays a recording or script (frame-timed, anchored on file events) | docs/INPUT_RECORDING.md, docs/TEST_SCRIPTS.md |
| script steps `shot`, `ram`, `gsdump`, `ff`, `exit` | screenshot; EE RAM + VU1 memory dump; GS dump; fast forward on/off; quit | src/pad_script.c header |
| script steps `playershot`, `away/<s>`, `crash`, `menu`, `poke=<addr>;<byte>` | what F12 does; as if another window had the focus for s seconds ([General] in_background); a crash on purpose (crash dump + message); the settings menu tour; one byte of game RAM written (force a flag or unlock) | docs/TEST_SCRIPTS.md |
| `EP_FAST_FORWARD=N` | run at N x (replays: 2x at most for now) | docs/TEST_SCRIPTS.md |
| `EP_EXIT_AFTER=s`, `EP_SHOT=t1,t2`, `EP_DUMP_RAM=t1,...` | quit / screenshots / RAM dumps at game times | docs/TEST_SCRIPTS.md |
| Shift+F12 | screenshot and RAM dump into `debug\` (shot_F12_N.png, ram_F12_N.bin), all thread states into game.log (F12 alone: the player's screenshot) | docs/TEST_SCRIPTS.md |
| crash handler | a crash logs its address (and the caller of a NULL call) in game.log and writes `crash_<date time>.dmp` (minidump: thread stacks and registers; open with WinDbg / Visual Studio and the exe) | src/main.c |

## Graphics (GS)

| Tool | What it does | Details |
| --- | --- | --- |
| `gsreplay dump.gs out` | replays a PCSX2 GS dump with our GS (`GS_GPU=1`: the exact GPU renderer; `GS_GPU=2`: both, every frame compared with the software GS; `GS_GPU=3`: the hardware renderer, its counts at the end; `EP_D3D_DEBUG=1`: the Direct3D debug layer, needs the Windows feature "Graphics Tools"), PNG per frame; `GS_DEBUG=2` lists every primitive (`#N`: its number in the dump), with an `end of frame N` line after each frame's primitives (on stderr, as they are); `GS_PRIM_LIMIT=N` stops after N primitives (uploads, CLUT loads and copies after it too), `GS_VRAM_OUT=file` writes GS memory at the end, `GS_SCALE=S` (with `GS_GPU=3`) renders at S times the resolution and also writes `out_NN_xS.png` (docs/HIGH_RESOLUTION.md), `GS_SCALE_SWITCH="frame:S,..."` changes the scale mid-dump as the menu does, `GS_NO_PNG=1`; `GS_TIME=1` (with `GS_GPU`) sums the GPU GS's busy time over the dump ("gpu busy X ms, draw Y ms": a renderer's cost per scene, from EP_GS_STUDY's timestamp queries; then "gpu by kind": the exact renderer and GS memory work, hardware draws, write-backs, loads, target copies) | PS2_PORT_PLAYBOOK.md section 4, tools/gsreplay.c header |
| `tools/gs_corpus.py --iso <image>` | the GS regression set: a GS dump at every screenshot of the scripted routes (ws_newgame, ws_town, ws_rest, ws_traviata, ws_battle; 88 dumps, 450 MB, ~1 min) into build/ref/gscorpus (game data: git-ignored). `--recording <recording_N.txt>` adds dumps along one of the owner's recordings (from the start, with its saves): every `--every` seconds (default 20) and at each F12. `--frames 240 --out build/gs_long`: long dumps for drift checks (about 2 GB; kept out of the regression set) | tools/gs_corpus.py header |
| `tools/gs_compare.py [--a 0 --b 1]` | every dump of the set (and build/ref/gsdumps) through two renderers (gsreplay `GS_GPU` values), per dump: pixels off by > 2 and > 16 levels, the largest difference, "scattered" or "AREA"; difference images and build/gscompare/summary.txt. 93 dumps in ~30 s. Dumps of 8 frames or more also get a **drift** figure (pixels > 2 per frame, first quarter -> last quarter; `GROWS` when the difference builds up from frame to frame). Baselines: software vs exact GPU 0 pixels > 2 (2026-12-10); exact vs hardware (`--a 1 --b 3`, 2026-12-11) 97 dumps no areas, 187 pixels > 2, 0 > 16; long dumps (build/gs_long, 23) 63,330 > 2, 0 > 16, ws_town_05 GROWS (docs/HARDWARE_RENDERER.md section 13) | tools/gs_compare.py header |
| `tools/prims_at.py dump.gs x0,y0,x1,y1` | the sprites a dump draws in a screen area (corners, size, texture, texels, scale; repeats in later frames counted once), its tiled rows with each step and overlap, and its stacks (pieces one above another: a rope, a window side) with each gap or overlap | docstring |
| `tools/sprite_tex.py dump.gs --prim N [M ...]` | sprites' texels as the draw saw them: over a checkerboard, black, white, and the alpha alone (build/sprite_tex/); alpha levels, and dark half-transparent texels (baked-in shadows) with their palette indices | docstring |
| `tools/tile_seam.py dump.gs --prim N` | a tiled row's tile as that draw saw it (GS_PRIM_LIMIT): blank padding and tinted edge columns, the pattern's repeat, joins ranked by smoothness (step, start texel), the row's span and how far it may move and still cover the screen; a before/after picture in build/tile_seam/ | docstring |
| `tools/find_placer.py --values 637,639 [--step 71] [--script rec --until-step K]` | where a sprite's position comes from: the values and tables of evenly spaced floats in the executable with the code that builds their addresses, then Diag runs (in parallel, via parallel_runs.py) watching writes of each value, grouped by call stack | docstring; PS2_PORT_PLAYBOOK.md section 12 |
| gsreplay `GS_TEX="tbp,tbw,psm,w,h"` (+ `GS_TEX_RAW=1`) | a texture from GS memory as a PNG (+ raw uint32 per texel, alpha kept); with `GS_PRIM_LIMIT=N`, memory as draw N saw it | tools/gsreplay.c header |
| gsreplay `GS_FONT=<font or file>` + `GS_FONT_REF=<eng.dat>`; the game `EP_TEXT_FONT=<font or file>` (`game`: off) | the sharper dialog font at scale with another font (a Windows font name or a .ttf path); gsreplay needs the disc's eng.dat to compare cells (logs/fonts/eng.dat) | docs/HIGH_RESOLUTION.md 4.8 |
| gsreplay `GS_NO_DEFLICKER=1` | the game's anti-flicker pass skipped, as `[Video] flicker_filter = false` | tools/gsreplay.c |
| `GS_HW_DEBUG=1` | the hardware renderer (gsreplay `GS_GPU=3`, or the game): each primitive that goes to the exact renderer, with its reason and state, and each one that reads the target snapshot (DATE, destination alpha, shader blending), on stderr | runtime/src/gs/gs_hw.c |
| `tools/gs_compare.py --scale S [dumps]` | the high-resolution check (docs/HIGH_RESOLUTION.md section 5, checks 1 and 2): every dump through the hardware renderer at native and at `GS_SCALE=S` (`--jobs` at once); GS memory must be byte-identical and the scaled picture at sample (0, 0) of each pixel the native picture; also counts `native-resolution read of a drawn surface` lines. 97 dumps in ~20 s at 2x. Baseline 2026-12-11: 0 differences at 2x and 6x | tools/gs_compare.py header |
| `GS_DIRECT=0/1` | the hardware renderer's direct reads of drawn surfaces (shadow mask, soften pass, transitions read at the internal resolution; on at scale > 1): off, or on at native too | docs/HIGH_RESOLUTION.md 7.1 |
| `tools/gs_compare.py --bisect dump.gs [--tol N]` | the first primitive after which GS memory differs between the two renderers (~15 replay pairs, ~10 s), with its full state and the memory blocks that differ; `--upto N` compares after N primitives instead of at the end (a difference that is drawn over later, in long dumps) | tools/gs_compare.py header |
| `GS_HW_BBOX=1` | the hardware renderer draws each triangle as its whole pixel box, so only the shader's edge test decides coverage; pictures identical to the normal path mean the rasterizer never leaves out a GS pixel (a check; slow) | docs/HARDWARE_RENDERER.md 13.2 |
| `GS_HW_NO_FLOOR=1` | the hardware renderer uses the blender's own rounding instead of the GS's truncation (A/B checks of the bias) | docs/HARDWARE_RENDERER.md 13.4 |
| `GS_HW_ALPHALOG=1` | the game's log gets each kind of primitive (texture, formats, palette, texture function, alpha bound) that the hardware renderer blends in the shader because its alpha can exceed 128, once each | docs/HARDWARE_RENDERER.md 13.5 |
| GS dump writer | `gsdump` script step / `EP_GS_DUMP_AT=<vblank>` / `EP_GS_DUMP_EVERY=<seconds>` (+ `EP_GS_DUMP_FRAMES`, default 4): our frames as PCSX2 `.gs`; replay with gsreplay, compare with PCSX2's dump of the same scene | docs/GPU_RENDERER.md section 8 |
| `EP_GS_DEBUG_FRAME=<vblank>` | logs every primitive (stderr) and the VIF/VU1 trace (game.log) for two frames | docs/GPU_RENDERER.md |
| `EP_GS_GPU_CHECK=1` | runs both renderers and compares every displayed frame; results as `[gs] gpu check` lines in game.log (slow: raise the run's game-time limit for whole routes). Hung until 2026-12-10 (a lock-order deadlock in the presenter) | docs/GPU_RENDERER.md section 8 |
| `EP_DISP_DIAG=1`, `EP_KEEP_BLACK=1` | late/black frame handling | docs/GPU_RENDERER.md |
| `EP_PRESENT_LOG=<first vblank>` | every vblank's presented picture as a 160x112 grey thumbnail in `present_log.raw` (8-byte header: vblank, presented 0/1): what the window really showed, to compare renderers frame by frame (repeats, skips, lag). With `EP_LOCKSTEP=0` for live timing (lockstep turns the feed thread off) | runtime/src/gfx.c; HISTORY.md "Uneven pictures with the GPU renderers" |
| `EP_TEXMAP=1` (`EP_TEXMAP_TRACE=1`: each new upload, GS copies) | the texture map: at each script `shot`, `texmap_shot_N.json` = every drawn texture's file and rectangle; the game's timing is unchanged (worker thread) | docs/TEXTURE_MAP.md |
| `EP_TEXMAP_WATCH=<file>:x,y,w,h` (with `EP_TEXMAP=1`) | whether a part of a sheet is ever drawn: a `texmap] WATCH` line in each second it is (file rectangle, screen place, count), the window's picture the first three times (`present_shot_900..902.png`). Run a known-drawn cell beside it as a control | runtime/src/gs/texmap.c |
| `EP_GS_STUDY=1` | what the game does with GS memory (render targets, textures read from rendered pages, CLUTs, copies, read-backs, uploads over rendered pages, target x texture pairs with sample draws) and the GPU GS time per vblank (timestamp queries; at exit also per kind: GS memory work, hardware draws, write-backs, loads, target copies); `gsstudy]` lines in game.log, tables at exit | docs/UPSCALING_STUDY.md |

## Sound

| Tool | What it does | Details |
| --- | --- | --- |
| sound health check (always on) | every sound request the port cannot carry out: `sound] PROBLEM: ...` (first time each), known gaps counted, `sound] check: ...` summary at exit; tools/parallel_runs.py marks such runs **SOUND** and prints the first five problems | docs/EZMIDI.md |
| `tools/irx_study.py <module.IRX> imports / tables / dis / tree / refs` | study an IOP module: imports, jump tables, disassembly, call trees with each function's debug texts and library calls, who reads a variable. How the sound driver's command list was found | docs/EZMIDI.md, docstring |
| `EP_TRACE_SE=1` | each SE played (handle, bank, program, sample, rate, looping, velocity, sample volume, release) or not found; voice clips and clips from memory; the settings menu's sounds (`menu sound N`) | runtime/src/audio.c |
| `EP_DUMP_SEBLK=1` | each entry of the per-frame SE list (types 1-4) | runtime/src/iop_ezmidi.c |
| `EP_DUMP_EZMIDI=1` | every driver request not otherwise logged (words), SE bank requests, voice and stream requests, 0x600 clips, mixer settings, stream slot kinds | runtime/src/iop_ezmidi.c |
| `EP_DUMP_BANKS=1` | writes each SE bank file as loaded (bankN.th / .bd, game data) | runtime/src/audio.c |
| sound gaps (always on) | the sound output ran dry, or a music stream waited for the disc: `audio] sound gap: ...` in game.log, "sound gaps" in the performance overlay's last-4-s line (white marks under the graph) | runtime/src/audio.c |
| `EP_DISC_DELAY=<ms>` (`<ms>,all`) | makes reads of the sound archive (or of the whole disc) that long, to reproduce a briefly busy drive: only reads of 4 KB or more, and only the first read of each 32 KB (later ones would come from Windows' file cache). With `--ff 0 -e EP_LOCKSTEP=0`; compare sound gaps and hitch lines with a run without it | runtime/src/iso.c |
| `EP_SYNC_LOADS=1` | the sound driver's loads at once on the game thread, as before 2026-12-15 (lockstep runs always do) | runtime/src/iop_ezmidi.c |
| slow disc reads (always on) | `iso] slow disc read: ... took N ms (thread T, M Mcycles on the CPU)` for reads over 4 ms; the mixer's thread id is in `audio] mixer on thread` | runtime/src/iso.c |
| `tools/ost_match.py [--folders BGM,ETC,VOICE]` | which game music file (SOUND /sound/BGM, movie soundtracks) each album MP3 in inbox/ost is: decodes both (tools/towav.c: Media Foundation, PS2 ADPCM), compares pitch-class profiles, prints the three best per track (~1.00 = match). ~25 s per 34 tracks | docs/SOUNDTRACK.md |

## VU1

| Tool | What it does | Details |
| --- | --- | --- |
| `vu1replay` + `EP_VU1_SAVE_RUNS=n` | save VU1 program runs in the game, rerun them offline with the same core: kicks, vertices, pair trace | docs/VU1_RECOMPILER.md "Replaying runs offline" |
| `EP_VU1_CHECK=1` | runs every program in the interpreter and the recompiled code, compares everything | docs/VU1_RECOMPILER.md |
| `EP_VU1_TRACE=<entry>` (+ `_HASH`, `_COUNT`) | pair-by-pair trace in a debug frame (interpreter) | src/gs/vu1.c |
| `EP_TRACE_MPG=from,to` (or `0,0` = debug frames) | microcode uploads, image changes, every program start with its image | src/gs/vu1.c |
| `tools/vu1_update.sh` | recompiles the VU1 programs on the disc (`vu1gen.py --elf`) plus any images the game saved | docs/VU1_RECOMPILER.md |
| `tools/vudis.py image.bin` | VU disassembler | |
| VU quirks checklist | what to check first when VU output is wrong | PS2_PORT_PLAYBOOK.md lessons log |

## Packaging and release

| Tool | What it does | Details |
| --- | --- | --- |
| `tools/pack_subtitles.py` | locks the movie subtitles to the disc's movies and builds them into the runtime (CMake runs `build`); `lock` / `unlock <pack>` by hand (needs the disc); `--check <file>` finds mistakes. `EP_MOVIE_LOG=1`: each line and how far the picture is from the sound; `EP_MOVIE_FF=1`: fast forward goes on in movies (the runner sets it in fast runs) | docs/MOVIE_SUBTITLES.md |
| `tools/make_release.py --iso <image>` | a release from committed code: builds, makes the package, tests it as a player would (setup from the image in a copy, then the ws_battle route; the test copy is deleted), zips it with a `.sha256`, all in build/release/<version>/. The version is GAME_PORT_VERSION in runtime/src/game_info.h | tools/make_release.py header |
| `tools/release.py [--iso <image>]` | the whole release in one run (the owner runs it): make_release (reused when already built from the same commit), the notes from docs/releases/<version>.md (title on the first line, `{sha256}` filled in), one confirmation, then push, tag v<version>, and `gh release create` with the zip and `.sha256` (pre-release for versions with a "-"); safe to run again after a failure | tools/release.py header |
| `runtime/launcher/launcher.c` (CMake target `launcher`) | "Eternal Poison Recomp.exe" at the package top (build: build/Release/launcher/), the program players start: runs tools/setup.py in a progress window the first time and after an update, deletes setup/, then starts the game | docs/HISTORY.md ("Player package and launcher"), README.md |
| `tools/dialog_probe.ps1 -Exe <program> [-Click "No,Launch Game"] [-Seconds N]` (PowerShell) | starts a program and answers its windows without a person: reports each window's texts, clicks the named buttons, closes other message boxes; for testing the launcher's dialogs | docstring |
| `tools/setup.py` | the player's setup: image -> checked executable -> C -> compiled and linked with the prebuilt runtime, data extracted beside it; `@progress` lines for the launcher | docs/HISTORY.md ("Player package and launcher"), README.md |
| `tools/make_package.py` | assembles the player package folder (the launcher, setup/, game/, licenses/, place_game_iso_here/) from the repo, a Release build, a trimmed llvm-mingw and python.org's embeddable Python with Pillow unpacked into it (tools/toolchain/python-3.14.11-embed-amd64: the embed zip and the Pillow win_amd64 wheel, both unzipped into one folder; llvm-mingw's own Python is a MinGW build that cannot load Pillow's wheels) | docs/HISTORY.md ("Player package and launcher"), README.md |
| `tools/shader_pack.py <slang-shaders> config/shader_list.txt <out> --overlay config/shaders` | copies only the listed shader presets (the owner's five, 2026-12-09) and every file they need (passes, LUTs, includes, licences), our presets laid over the collection; writes list.txt (the menu's names); make_package.py runs it | tools/shader_pack.py header |

## DMA, VIF, game code

| Tool | What it does | Details |
| --- | --- | --- |
| `EP_TRACE_TAG=addr`, `EP_TRACE_TAG_NEXT=addr` | log when a DMA chain passes a tag; trace two frames the first time it links elsewhere | src/gs/vif.c |
| `EP_VIF1_DMA_DELAY_US` | experiment: start VIF1 DMA later | src/gfx.c |
| `EP_BREAK=a,b,...`, `EP_BREAK_SKIP=N` (Diag) | log entries of guest functions (registers, argument memory, call stack) and entry counts | PS2_PORT_PLAYBOOK.md section 7 |
| `EP_BREAK_TRACE=1` with `EP_BREAK` (Diag) | one line per entry: caller (ra), guest thread (0 = interrupt), vblank and game-frame counts; who calls a function, from which thread, how often per frame | runtime/src/log.c |
| `EP_BREAK_STRINGS=1` with `EP_BREAK_TRACE` (Diag) | also the argument registers a0-a3 that point at printable text, as text (`\n` shown as `|`): every dialogue line with its speaker (`EP_BREAK=00265898`), a question's text (`00282e80`) | runtime/src/log.c, docs/DIALOGUE_LOG_PLAN.md |
| `script release` log lines (pad scripts) | each scripted press's length in vblanks and game frames | runtime/src/iop_pad.c |
| `watchdog_shot.png` | the screen when the watchdog stopped a run | docs/WATCHDOG.md |
| `EP_TRACE_DISPFB=1` | log each write of the displayed-buffer address (DISPFB2) with the vblank count | runtime/src/gfx.c |
| `EP_WATCH_READS=addr,len` (Diag; `EP_WATCH_READS_MAX=N` default 200, `EP_WATCH_READS_FROM=<vblank>` only from then on, `EP_WATCH_READS_SKIP=f1,f2` not reads under those functions (a copy loop that reads the range every frame), `EP_WATCH_READS_DUMP=reg,bytes`) | log every guest read of a RAM range with the guest call stack and the host address of the read (`by host`, for tools/host_pc.py); DUMP adds the registers and the memory a register points at: which code uses a table entry (e.g. who draws a sprite, docs/STATUS.md D-pad entry) | runtime/src/dispatch_rt.c |
| `tools/host_pc.py [game.log or host addresses] [--exe <exe>]` | names the guest instruction behind each `by host <addr>` that EP_WATCH_READS or EP_WATCH_WRITES prints: counts per PC with the instruction and its function (e.g. `3 read16 004cabe2 00264dac lhu t7, 2(t4) (f_00264b38)`), so a patch goes on the instruction that actually reads the value. Needs the Diag build (line tables, loads and stores inlined) and llvm-addr2line on PATH (the llvm-mingw toolchain's bin folder) | tools/host_pc.py |
| thread checker (Diag; `EP_THREAD_CHECK=0` off) + `tools/thread_report.py <exe> <log>` | logs code that runs on a thread it does not belong to (data races between the game, graphics, audio threads), once per check, with host and guest call stacks; the report tool names the functions | docs/THREADS.md |
| `EP_WATCH_WRITES=addr,len` (Diag) | log every guest write into a RAM range with its writer and the host address of the store (`by host`, for tools/host_pc.py) | PS2_PORT_PLAYBOOK.md section 7 |
| `EP_WATCH_VALUE=hex` (Diag, with EP_WATCH_WRITES) | only writes of that 32-bit value, with the guest call stack: who builds a given packet (e.g. a VIF code like DIRECT 196 = 500000c4) | runtime/src/dispatch_rt.c |
| `EP_DIALOG_FIX=0` | the game's own (buggy) dialog draw order, for comparisons (the fix is always on for players) | config/code_patches.txt |
| `EP_SHOW_FPS=0/1` | [Video] show_fps for one run: the FPS counter in the corner (in screenshots too) | runtime/src/overlay.cpp |
| `EP_RECORD=1` (or `--record`) | record the player's input from the start into recording_N.txt (docs/INPUT_RECORDING.md); `2` also in scripted runs (recorder tests) | runtime/src/pad_script.c |
| `--compile-shaders <folder>` | compile every GPU-renderer shader into the folder and exit (no window, no device; exit code = number that failed). tools/make_package.py uses it to ship game/shader_cache | runtime/src/main.c |
| `tools/make_presets.py [slang-shaders]` | makes the four shipped presets with a TV frame (config/shaders/eternal-poison) from their full versions in config/shaders_src, with the two tools below; run it after any change there | docs/SHADERS.md "Trimmed presets" |
| `tools/freeze_shader.py <preset> <pass> <out>` | cuts a slang pass down to what one preset uses: its parameters become constants (`--keep` for sliders), textures of layers that are off dropped (`--texture`); the compiler then removes the unused features. Mega Bezel's TV frame around CRT Consumer: 14 s -> 0.7 s to compile | tools/freeze_shader.py header |
| `tools/trim_preset.py [--crt/--all] [--keep NAME] <preset> <out>` | trims a whole Mega Bezel preset (picture layers, start-up logo, debug text; the outside transparent, so [Video] background shows behind the TV): STD 18 s -> 1.3 s, SMOOTH-ADV 21 s -> 1.9 s with `--crt` | tools/trim_preset.py header |
| `EP_SHADER_TIME=N` | the GPU time of the [Video] shader per frame, in game.log (`shader] GPU time`), drawn N times a frame so the card does not lower its clock (15-40 at 1080p, 4-15 at 4K); with N = 1 the figures mean nothing | runtime/src/shaders.c |
| `EP_LOCKSTEP=1/0` | the virtual game clock: runs repeat exactly (on by itself for `--record` and for scripts whose header says `lockstep=1`; 0 forces it off) | docs/DETERMINISTIC_RUNS.md |
| `EP_PROMPTS=auto/original/nintendo/playstation/xbox` (also 0/1); `EP_PROMPTS_LATER=<s>:<value>` | [Video] button_prompts for one run; LATER: from game second s on, as if chosen in the menu then (the live switch) | runtime/src/iop_ezmidi.c |
| `EP_GALLERY_SYNC=<n>` | which update's state the Gallery's frame follows, relative to the vblank of the picture on screen (default -3, measured: the page's brightness per frame through the game's fades); to calibrate again after a change to the graphics timing | runtime/src/gallery.c, docs/HISTORY.md "The Gallery in the OPTIONS look" |
| `EP_CARD_PACE=1` | the memory card read at the game's own pace, one step per frame (normally a reading job runs in one frame): an A/B check for card problems | runtime/src/menu_fade.c |
| `EP_TEST_MC_NOCARD=<s>` | from game second s on, the memory card in slot 1 answers "no card" (as slot 2 always does): the game's card error messages, for tests (0: from the start, reported by the start-up check before the title) | runtime/src/iop_mc.c |
| `EP_TRACE_MC=2` (Diag) | as EP_TRACE_MC=1, plus the guest call stack of each card status request (getinfo) | runtime/src/iop_mc.c |
| `EP_TRACE=1`, `EP_TRACE_RPC=1`, `EP_TRACE_MC=1`, ... | syscalls, IOP calls, memory card | PS2_PORT_PLAYBOOK.md section 7 |
| `recomp/program.py` | MIPS decoder / function discovery, usable from Python for callers and disassembly | docs/HISTORY.md ("How the title bugs were found") |
| `python recomp/ehtables.py GAME.ELF [pc ...]` | the C++ exception tables: functions with landing pads; for return addresses, the call site's landing pad (where an exception through that call resumes) | docs/CPP_EXCEPTIONS.md |
| `eh]` log lines | each landing pad the first time an exception resumes at it | runtime/src/eh.c |

## Performance

| Tool | What it does | Details |
| --- | --- | --- |
| `vu1replay -p <runs>` | how often each instruction pair runs, per image, hottest first (vu1prof_<image>.txt): the hot code to optimise | docs/VU1_RECOMPILER.md |
| `vu1replay -c <runs>` / `-b N [-i] <runs>` | captured VU1 runs (files or folders) through the recompiled images vs the interpreter: every part compared / host cycles per pair per image (best of N), interpreter fallbacks counted | docs/VU1_RECOMPILER.md |
| `EP_VU1_SAVE_RUNS=n` + `EP_VU1_SAVE_FROM=<s>` / `EP_VU1_SAVE_EVERY=<k>` | capture VU1 runs (a sample across a scene) for vu1replay | runtime/src/gs/vu1.c |
| `tools/dat_extract.py <DATA dir>` | list / extract the files in the game's DATA/*.DAT archives (HED index format in the docstring); `--list` shows each file's game path (= its mods/ path) | docstring |
| `tools/icon_scan.py <repo> <out>` / `--test <tm2>` | find the game's button icons inside every texture of the archives (FFT template match, all cores) | docstring |
| `tools/bezel_bg.py <DATA> <shaders> --all` (or `--style wall\|scene\|lace\|art`, `--picture evNNN`) | background pictures from the game's own art for [Video] background (the menus' ornament wall and the nine picked scene backdrops; also the title's lace or a gallery picture), into shaders/eternal-poison/backgrounds | docs/SHADERS.md |
| `tools/hd_export.py <DATA> <out> [names]` | the game's textures as PNGs under the names mods/hd/ uses (default: the 2D backgrounds and large pictures; `--list`); game art: private use only | docs/HIGH_RESOLUTION.md 4.11 |
| `tools/source_names.py [--out FILE]` | which developers' source file (and line) game functions came from, by the __FILE__ strings left in the executable: where to look for a feature, what to call a function | docs/GAME_NAMES.md |
| `tools/word_paste.py config/word_layout.json <DATA> <mods dir> [--sheet <folder>]` | words and numbers painted into textures, drawn again at 6x with a font -> mods/words/sharp.bin (the setup runs it, ~6 s); --sheet writes each texture with its new words, to look at. prompt_paste.py takes `--words config/word_layout.json` for the same words in a style's file: run both after a layout change | docs/HIGH_RESOLUTION.md 4.10 |
| `tools/prompt_paste.py <layout> <icon set> <DATA> dist/mods/prompts` | paste a prompt style's icons into the player's own textures by the layout (config/prompt_layout.json) and write the style's mods/ folder (prompts = Xbox, prompts_playstation, prompts_nintendo; the setup runs every style present at once, ~46 s with the bezel). An icon set is config/prompts/<style>.json: the cells of its sheet (<style>.bin) and the paste options per button: `stretch`, `label` (text drawn on, e.g. LB), `label_fit` (letters sized like another label's), `label_group` (labels sharing one size), `caption`. Also writes sharp.bin there: the same icons at 6x for internal resolutions above 1 (docs/HIGH_RESOLUTION.md 4.9); without that file the renderer draws the small ones, for a before / after | docstring |
| `tools/prompt_sheet.py <set.json> <pack folder>` | build a style's sheet from the artist's pack: only the buttons used, 240 px cells (outer ring removed, cropped; the Xbox neutral d-pad built in), packed into <style>.bin (zlib + a scrambled byte stream, not a PNG). `load_sheet` reads it back | docstring |
| `tools/texmap.py collect / pages / page / uses / layout / free / name` | the texture map (config/texture_map.json): sprites per page, pages per sheet area, room for new sprites; reports known / new pages and sprites | docs/TEXTURE_MAP.md |
| `tools/png2tim2.py <png> <orig.tm2> <out.tm2>` | edited PNG back to TIM2 (template: the original) | docstring |
| `tools/tim2png.py <tm2 / folder>` | TIM2 textures to PNG, contact sheets | docstring |
| `tools/jukebox_word.py` | draws the Jukebox ribbon's word (Times New Roman, fitted to the game's words) into runtime/src/jukebox_word.h | docstring, docs/SOUNDTRACK.md |
| `tools/jukebox_header_word.py` | the letter shapes of the Jukebox screen's header (Times New Roman Bold, fitted to the game's OPTIONS): signed distances for OPTIONS and the new word, runtime/src/jukebox_header_word.h; the port learns the style from the player's OPTIONS sprite | docstring, docs/SOUNDTRACK.md |
| `tools/pngtool.py sheet out.png [--cols N] [--height H] img[=label] ...` | labelled contact sheet; images keep their aspect (4:3 next to 16:9); also `crop`, `diff` | docstring |
| `present_shot_N.png` (with every screenshot) | what the window shows, post-processing shaders included (the swap chain's picture), next to shot_N.png (the GS picture) | runtime/src/d3d.c |
| pad script `menu` step | settings menu tour: pages as present_shot_100..103.png, the remap as 104, a dropdown opened by keyboard navigation 105, the quit question 106 (cross -> RB written to the exe's game.ini: back it up first) | runtime/src/overlay.cpp |
| `EP_TOUR_ANIM=1` | the script's `menu` step opens the settings menu with its opening, takes a shot every frame (present_shot_101 on), closes it at the 40th (its closing in the next shots) | runtime/src/overlay.cpp |
| `EP_FIRST_START=yes/no` | a scripted run asks the first start's question at the title and answers it with Enter / Backspace (writes that exe's game.ini: use a staged folder); the question as present_shot_108 | runtime/src/overlay.cpp |
| `EP_MENU_LOOK=0` | the settings menu in its plain look instead of the game's art and font | runtime/src/overlay.cpp |
| `EP_TEST_CPU_LEVEL=2` | setup, launcher and game take this PC for one without AVX2 (1: too old to run the game); docs/CPU_LEVELS.md | runtime/src/cpu_check.h, tools/setup.py |
| `EP_NO_DIALOGS=1` | no error message boxes (fatal errors, crashes); scripted runs (EP_PAD_SCRIPT) never show them | runtime/src/log.c |
| `EP_RESTART_WAIT=<pid>` | set by the menu's Restart for the new copy: wait for that process to exit before starting | runtime/src/main.c |
| `EP_HDR=on/off/auto` | [Video] hdr for one run; `on` forces HDR10 output on an SDR display (present_shot then decodes it back and logs peak nits) | runtime/src/d3d.c, docs/HDR.md |
| `EP_BACKGROUND=<png>` | [Video] background for one run (the picture around the game's, absolute or relative to the exe) | runtime/src/d3d.c background_draw |
| `EP_BACKGROUND_BRIGHTNESS=0-100`, `EP_BACKGROUND_BLUR=0-100` | [Video] background_brightness / background_blur for one run | runtime/src/d3d.c, shaders.c (Mega Bezel) |
| `EP_SHADER=<preset>` | [Video] shader for one run (absolute path or under shaders/; Mega Bezel presets draw the whole window) | runtime/src/shaders.c |
| `EP_WIDESCREEN=0/1`, script step `toggle` | [Video] widescreen for one run; `toggle` switches it mid-run (4:3 / 16:9 shots of the same moment) | docs/WIDESCREEN.md |
| `config/code_patches.txt` + `codegen.py --patches` | switchable instruction / data patches compiled into the recompiled code (from a pnach) | docs/WIDESCREEN.md |
| `pad_record_test` (built with the program) | input recorder round trip: made-up buttons, sticks and shots recorded, replayed, compared frame by frame; run in an empty folder, exit 0 = exact | tests/pad_record_test.c |
| `EP_FAST_FORWARD=0` (`parallel_runs.py --ff 0`) | replay at normal speed (the runner's default is 8x) | runtime/src/main.c |
| `parallel_runs.py --retime` | times a script at normal speed and writes its `# normal speed: N s` header; every run of it is then capped at N + 10 s | docs/TEST_SCRIPTS.md "Time cap" |
| `EP_SKIP_LOGOS=0/1` | [General] skip_logos for one run (0: the logos play) | runtime/src/logo_skip.c, docs/HISTORY.md "Logo skip" |
| `"title reached"` log line | the title music started (every run); a script anchor | runtime/src/main.c |
| `tools/parallel_runs.py` | N game runs at once, each in its own folder with its own saves copy (`--saves`, default the script's `<script>_saves/`, else tests/saves), muted; per-run verdict (ok / STUCK / NOT REACHED / CRASH) from game.log; keeps only failed runs' logs | docstring; docs/TEST_SCRIPTS.md |
| `EP_VOLUME=0..1` | raw gain in place of the [Audio] volume level: 0 muted (parallel runs), 1 full. Not a percentage: above 1 it is louder than full and distorts; the runner refuses it | runtime/src/audio.c |
| `EP_GFX_RECORD=<file>` + `gfxreplay` | record the graphics stream (VIF1/GIF/GS input + state digests), replay it offline and deterministically: bad input or bad processing | docs/GFX_RECORD.md |
| `EP_TRACE_IO=lo,hi` | log every hardware register write in a range (hex), with time and caller | runtime/src/hw.c |
| `EP_DUMP_WORDS=a,b,...` | game variables (hex addresses) printed with the thread dump (EP_EXIT_AFTER, F12) | runtime/src/kernel.c |
| `EP_VSYNC=false`, `EP_FULLSCREEN=false` | the `[Video]` settings for one run (tests that compare them without touching game.ini) | |
| `EP_GS_SPLIT=0/1` (`[Video] gs_thread`), `EP_FEED_IN_LOCKSTEP=1` | the GS thread off / on; the graphics threads on in a lockstep replay (for timing them). Not always exact: the feed thread's timing can reach the game (recording 17: 1 run in 6 differs from the overkill on); check pictures in plain lockstep. The 5 s perf lines then add "GS thread: busy" | docs/THREADS.md, docs/PERFORMANCE.md |
| `EP_CPU_MASK=<hex>` | the game runs on those processors only (e.g. `ff`: 8, as a 4-core / 8-thread PC; `f00` and `ff` for two runs side by side on separate processors); the software renderer's worker count follows (processors - 2, at most 8; `EP_GS_THREADS` overrides) | main.c, gs.c workers_start |
| `EP_FEED_CHECK` / `EP_FEED_SERIAL` / `EP_FEED_INLINE` / `EP_FEED_FRAMES=n` | graphics feed thread diagnosis: checksum ring items / never overlap the EE / process ring items on the EE / max frames of lag | runtime/src/gfx.c |
| `EP_FRAME_PROFILE=from,to` | per-frame time per component (game code, VU1, VIF1, GS kick, waiting, ...) into `frameprof.csv` + a slow-frame summary | docs/FRAME_PROFILER.md |
| `EP_FPS=1` | Hz / game fps / drawn fps once a second | |
| `EP_WINDOW_SIZE=WxH` | test window client size (default 1280x896), e.g. 3840x2160 to check shaders at 4K | runtime/src/gfx.c window_open |
| `EP_TITLE_STATS=1` | the same numbers in the window title (as before 1.0; the title is now the name and version) | runtime/src/gfx.c |
| `EP_IN_BACKGROUND=pause\|mute\|run`, `EP_SAVE_BACKUPS=N` | override [General] in_background / save_backups | runtime/src/config.c |
| `EP_RESOLUTION_SCALE=1..8` (with `EP_RENDERER=hardware`) | [Video] resolution_scale for one run (the menu's choice is 1-6 and applies live; with this set it stays fixed): the window shows the scaled picture, `shot_N.png` is at scale, a shader preset gets the native picture; `surfaces WxH` and `picture:` lines in game.log | docs/HIGH_RESOLUTION.md 7.1 |
| `EP_FLICKER_FILTER=true\|false` | overrides [Video] flicker_filter (the game's anti-flicker pass) | runtime/src/gs/gs.c |
| `EP_TEST_BACKUPS=1` | save backups also in scripted runs (normally skipped there) | runtime/src/iop_mc.c |
| perf and hitch lines in game.log | per 5 s: VU1 cycles per pair, GS, feed, GPU waits; stalls over 25 ms | PS2_PORT_PLAYBOOK.md section 11 |
| performance overlay, `EP_SHOW_FPS=detailed` (F3 cycles Off / FPS / Detailed) | on screen: shown / game frame rates, VPS, speed, renderer, frame times with a 4 s graph (blue: between shown frames, green: game frames), the game thread's time (game, graphics, present, idle), feed thread, GPU, uneven frames, skipped pictures (a finished picture never presented: the one before was shown late; cyan marks), dropped presents, disc reads, shader compiles. In game.log while on (not in fast forward): `perf] uneven: a game frame lasted N vblanks (usual U)` with that frame's breakdown, `skipped picture`, `long vblank` (> 25 ms), `present dropped`, `slow disc read`. `EP_PRESENT_NO_WAIT=1` brings back the GPU present race of before 2026-12-12 (a test of the skipped count: recording 8 live, 85 against 0). Test screenshots (present_shot) cost about 20 ms each: a long vblank right after one is the test's | runtime/src/perf_hud.c |
| `EP_PROF=from,to` + `tools/profres.py` | sampling profile of the EE thread in a game-time window (DLLs named); `EP_PROF_THREAD=feed` or `gs`: of that graphics thread instead. Run profres.py from the main checkout (it finds the toolchain beside it); in lockstep the EE's `clock_pace` samples are pacing (spinning), not work | PS2_PORT_PLAYBOOK.md section 11 |
| `EP_CLOCK_CALLERS=1` | who reads the clock how often | src/log.c |

## Less used switches

Mostly from finished investigations; read the code named before relying on one.

| Switch | What it does | Where |
| --- | --- | --- |
| `EP_DATA=<folder>`, `EP_FAST_DIALOG=0/1` | [General] data / fast_dialog for one run | config.c |
| `EP_JUKEBOX=0/1` | [General] jukebox (the Jukebox title entry) for one run | runtime/src/jukebox.c |
| `EP_IMPROVED_MENUS=0/1` | [General] improved_menus (menu screens without the fades to black, Cross at Press Start) for one run; a pad script sets it from its header (`improved_menus=1`), else off | runtime/src/config.c, main.c |
| `EP_WINDOW_TITLE=text` | the window's title instead of the game's name; tools/parallel_runs.py sets it per run: speed, run i/n, batch label, script and its `# content` line, so a test window can be told apart | runtime/src/gfx.c |
| `EP_JUKEBOX_DUMP=<file>` | writes the ribbon sheet (tit_tx01.tm2) as the port drew it, and the Jukebox screen's header word (jukebox_header_word.rgba, 300 x 40 RGBA, in the working folder), for checks (game data: under logs/) | runtime/src/jukebox.c |
| `EP_NO_AUDIO=1` | no sound output or mixing at all (muted runs use EP_VOLUME=0) | audio.c |
| `EP_AUDIO_DUMP=<file>` | the mixed sound as raw samples into a file (16-bit stereo 44.1 kHz, as at full volume: muted test runs dump it too) | audio.c |
| `EP_VOICE_RATE=<Hz>` | sample rate for voice clips (44100) | iop_ezmidi.c |
| `EP_DUMP_205=1` | the sound driver's 0x205 status requests, logged when they change | iop_ezmidi.c |
| `EP_VU1_INTERP=1` | VU1 through the interpreter only (EP_VU1_CHECK: both, compared) | gs/vu1.c |
| `EP_VU1_CAPTURE=<folder>`, `EP_VU1_NO_CAPTURE=1` | where VU1 programs not yet recompiled are saved; save none | gs/vu1.c |
| `EP_VU1_TRACE_COUNT=<n>` | how many runs EP_VU1_TRACE logs (1) | gs/vu1.c |
| `EP_TRACE_VIF=1` | the VIF1 trace for the whole run | gfx.c |
| `EP_TRACE_BIG_DMA=<s>`, `EP_TRACE_DMA_SRC=<lo>,<hi>` | DMA transfers of 1024+ quadwords from second s on; those reading this address range (hex) | gs/vif.c |
| `EP_TIMELINE=<from>,<to>` | logs hardware events between two times (seconds) | hw.c |
| `EP_FLUSH_SITES=1` | which code makes the software GS wait for its workers | gs/gs.c |
| `EP_NO_GS_IRQ=1`, `EP_GS_IRQ_DELAY=<ms>`, `EP_NO_TIMER_IRQ=1`, `EP_FIELD_INVERT=1`, `EP_FEED_NO_VBLANK_SYNC=1` | timing experiments: no GS FINISH interrupt / its delay; no timer interrupts; the other field first; no wait for a frame's graphics work at the vblank | gfx.c, hw.c |

## Other tools

| Tool | What it does | Details |
| --- | --- | --- |
| `tools/build_from_iso.sh <iso>` | disc image to a runnable build: executable, recompile, build, extract the data | header |
| `tools/extract_iso.py <iso> <dir>` | the disc's files plus disc_index.txt, to run without the image (.iso or .chd) | docstring |
| `tools/extract_disc.py <iso> [dir]` | the disc's files only (`--list`, `--elf-only`; .iso or .chd) | docstring |
| `tools/chd.py <image.chd>` | what a CHD holds (tracks, codecs, hunks by codec); as a module, `open_disc(path).read(lsn, n)` reads 2048-byte sectors of a .chd or .iso (CHD v5, CD and DVD kinds; pure Python) | docstring |
| `tools/game_info.py <NAME>` | the game's names and numbers from runtime/src/game_info.h, for scripts | docstring |
| `tools/mcd.py <card.ps2> [--extract dir]` | list or extract the saves in a PCSX2 memory card image | docstring |
| `tools/gsdump.py <dump.gs.zst ...>` | decompress PCSX2 GS dumps for gsreplay (needs the zstandard package) | docstring |
| `tools/gfxreplay.c`, `tools/vu1replay.c` | sources of the replay programs (built with the program): graphics stream recordings, VU1 runs | docs/GFX_RECORD.md, docs/VU1_RECOMPILER.md |
| `tools/make_icon.py` | draws the program icon | docstring |
