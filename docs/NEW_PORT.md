# Starting a new port from this repository

What a new port can take from this repository: file by file for another PS2 game,
and as ideas for a different console. Written 2026-12-13, after Eternal Poison
reached 1.0 beta. The method itself is in `PS2_PORT_PLAYBOOK.md` (section 0: the
questions to answer before starting; section 10: the component map). The agent's
working rules are in `CLAUDE.md` (the repository root; Claude Code loads it each session).

## Setting up the new project

- **A new folder and its own git repository**, next to this one
  (`D:\Projects\<game>`, beside `D:\Projects\eppc`). Copy the files; don't share code between the
  repositories yet. After the second game it will be clear what is really common;
  then pull that out into a shared core.
- **A new Claude Code session opened in the new folder.** A session's memory belongs
  to the folder it was opened in, so the new one starts with no memory. The working
  rules it needs are in the agent guide (copy it as the new repo's `CLAUDE.md`). Don't
  carry over this project's game facts.
- First session: read this file, the playbook and the agent guide in `../eppc`, fill
  in the playbook's section 0 and its per-game sheet (section 9) for the new disc, then
  copy the parts below.
- Keep the same layout: `place_game_iso_here/`, `logs/runs/`, `tests/scripts` +
  `tests/saves`, `dist/`, `build/Release` + `build/Diag`, docs in `docs/`.
  A `.gitignore` that already keeps game data out is the first file to copy.

## Another PS2 game: what to copy

**Copy as is** (nothing game-specific, or only names from `game_info.h`):

| Area | Files |
| --- | --- |
| Recompiler | `recomp/` (r5900, elf, program, analyze, codegen, ehtables). Function discovery heuristics may need tuning; the never-returning list is per game |
| Game's names and numbers | `runtime/src/game_info.h` + `tools/game_info.py`: edit these first |
| EE side | `kernel.c`, `hw.c`, `memory.c`, `vu0.c`, `dispatch_rt.c`, `eh.c` (C++ games only), `sif.c` |
| IOP side | `iop_cdvd.c`, `iop_mc.c`, `iop_pad.c`, `iop_servers.c` (its server list grows per game), `iso.c` |
| Graphics | `gfx.c`, `gs/gs.c`, `gs/gs_mem.c`, `gs/gif.c`, `gs/vif.c`, `gs/vu1*.{c,h}`, `gs/gs_gpu*` (exact GPU renderer), `gs/png.c`, `gs/gfxrec.c`, `d3d.c` |
| Movies | `ipu.c`, `ipu_tables.h` (the player around it is per game, docs/IPU.md) |
| Port features | `config.c` (the option table is per game), `controls.c`, `host_pad.c` (controllers: SDL3.dll, else XInput), `overlay.cpp` (its hint table is per game), `shaders.c`, `code_patches.c` (the mechanism; the patch sets are per game), HDR in `d3d.c` |
| Testing and diagnostics | `pad_script.c` (its event anchors are per game), `watchdog.c`, `thread_check.c`, `prof.c`, `frame_prof.c`, `perf_hud.c`, `log.c`, `gs/texmap.c`, `gs/gs_study.c` |
| Tools | `parallel_runs.py`, `gs_compare.py`, `gs_corpus.py`, `gsdump.py`, `gsreplay.c`, `gfxreplay.c`, `vu1replay.c`, `vu1gen.py`, `vudis.py`, `irx_study.py`, `mcd.py`, `prims_at.py`, `tile_seam.py`, `find_placer.py`, `sprite_tex.py`, `pngtool.py`, `profres.py`, `thread_report.py`, `tim2png.py`/`png2tim2.py` (TIM2 is Sony's common format), `extract_iso.py`, `extract_disc.py`, `dialog_probe.ps1` |
| Build and release | `CMakeLists.txt`, `tools/build.sh`, `build_from_iso.sh`, `setup.py`, `make_package.py`, `make_release.py`, `release.py`, `vu1_update.sh`, the launcher. Names come from `game_info.h`; check each for leftovers |

**Adapt**: the same job, but built around this game's behaviour:

- `gs/gs_hw.c` + `gs_hw.hlsl` (the fast hardware renderer) covers only the GS patterns
  this game uses. Run `EP_GS_STUDY` on the new game first and extend it pattern by
  pattern, with the exact renderer as the reference (docs/HARDWARE_RENDERER.md).
- `audio.c`: the output, mixer and ADPCM carry over; the stream protocol is the game's.
- `logo_skip.c`, `widescreen.c`: same idea, new addresses (PCSX2's widescreen patches
  are the usual starting point).
- `main.c`: game-specific hooks are mixed in with general start-up; read it through.

**Leave behind** (this game's own code or data):

- `iop_ezmidi.c` (the game's own sound and file driver; another game has its own,
  unless it also uses EZMIDI), `sound_check.c`, `target_info.c`, `gs/font_hi.c`.
- `menu_art.c` (the settings menu's art, read from this game's disc; without it the menu keeps
  its plain look).
- `dat_extract.py`, `texmap.py`, `icon_scan.py`, `prompt_paste.py`, `bezel_bg.py`,
  `make_icon.py`: this game's archives and art. The ideas transfer.
- In `config/`: `code_patches.txt`, `extra_functions.txt` (functions the recompiler
  missed), `prompt_layout.json`, `prompts/`, `texture_map.json` are this game's;
  `shader_list.txt`, `shaders/` and `fonts/` are not. Every address in docs and notes
  stays behind too.

**Docs to copy as templates** (empty the game facts, keep the structure): STATUS.md,
HISTORY.md, TOOLS.md, PORT_FEATURES.md, TEST_SCRIPTS.md, INPUT_RECORDING.md,
DETERMINISTIC_RUNS.md, THREADS.md, goals.md. Topic docs (GPU_RENDERER, VU1_RECOMPILER,
IPU, HARDWARE_RENDERER) are reference: read them, don't copy them.

**Visual novels** mostly draw 2D pictures and text through GIF path 2/3 and may not
need VU1 at all; the fast hardware renderer's sprite path matters more than its 3D.
Check how the game stores its text early (the encoding, a font picture or a font
file): translations and sharper text depend on it.

## A different console: what carries over

The code doesn't, except small pieces (the PNG writer, the settings file, the
settings menu, the shader chain, HDR, the presenter, the launcher and release
scripts are console-free). The method and the tools' purposes do. Build the
equivalents in roughly this order:

1. **A way to compare with an emulator.** Every hard bug here was settled by
   comparing data with PCSX2 (GS dumps, memory, savestates). Pick the reference
   emulator first and learn what it can export.
2. **Input recording and replay with the starting saves**, scripts timed in game
   frames, an exit step, and a known run length. This made every later test cheap.
3. **A test runner**: each run in its own folder with its own saves, muted,
   minimised, live input ignored, a watchdog, a time cap, several runs in parallel.
4. **Screenshots from the program itself** at chosen moments (never the screen).
5. **A recorder of the graphics stream plus an offline replayer**, so renderer work
   doesn't need the game. On simpler consoles (PS1 GPU, GBA PPU) this is cheap.
6. **Exactness checks**: a slow reference path and a fast one, compared per frame.
7. **A crash handler and a watchdog** that print the guest's call stack.
8. Later: a frame profiler (per component, per frame) and a thread checker, once the
   port uses threads.

Per console, the main differences:

- **PS1**: MIPS R3000 recompiles the same way as the EE (simpler: no 128-bit
  registers, no VU). The GTE (geometry coprocessor) replaces VU1; the GPU is a 2D
  rasteriser with fixed rules, much smaller than the GS. Sound is the SPU (same
  family as the PS2's SPU2), movies use the MDEC. Many games share Sony's libraries,
  so a HLE BIOS goes far. Prior work: PSX decomp projects and PCSX/DuckStation as
  references.
- **GBA**: ARM7 with ARM and Thumb code mixed, so function discovery and switching
  modes are the hard parts of recompiling. The picture is tile and sprite layers
  (the PPU), timed per scanline: games change registers mid-frame (HBlank effects),
  so rendering per scanline, not per frame, is required for exactness. Sound is the
  DirectSound FIFOs plus the GB channels. There is no disc: the ROM is the program
  and its data, and saves are SRAM/flash. Many GBA games already have decomps (pret,
  for example); check before recompiling.

**Agent behaviour that holds everywhere** (all in the agent guide): read the tool list
before investigating and build a missing tool before guessing; measure before
optimising and use the PC's parallel hardware; never commit game data; keep test
output tidy; test on copies of saves; correct earlier claims when they turn out wrong;
record every lesson in the playbook in the same session.
