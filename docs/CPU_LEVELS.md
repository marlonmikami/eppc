# Processor requirement

The game needs a processor with SSE4.2 (x86-64-v2 to compilers): Intel since about 2009, AMD since
2011. Where the PC has AVX2 (x86-64-v3: Intel since 2013, AMD since 2015) the graphics code uses it.
The package carries both and the setup picks; the player chooses nothing.

## How it works

| Place | What |
|---|---|
| CMakeLists.txt `ep_gs`, `ep_gs_v2` | the one library with processor-specific code (the GS, vu1.c), built twice: libep_gs.a (v3), libep_gs_v2.a. The rest of the runtime and the game's recompiled code are plain x86-64 |
| CMakeLists.txt `EP_CPU_LEVEL` | the level of the repository's own build (v3); `-DEP_CPU_LEVEL=x86-64-v2` builds all of it for v2 |
| tools/setup.py `cpu_level` | asks the package's compiler what this PC has (`-march=native`), compiles the VU1 images for that level, links the matching library, writes game/cpu_level.txt; v2 when unsure |
| runtime/src/cpu_check.h | the PC's level, for the launcher and the game |
| runtime/src/gs/cpu_level.c | the level the program was built for; the game compares before running code from ep_gs, and logs both on its first line |

- **Older than SSE4.2:** a message, from the launcher (before the setup), its `--prepare`, or the game.
- **A game folder moved to an older PC:** the game says to extract the download over it again. The
  launcher then sees that cpu_level.txt is above this PC's level and runs the setup again, although the
  version is the same. Moved to a newer PC: it runs as it is, on v2, until the next update.
- **Tests:** `EP_TEST_CPU_LEVEL=2` (or 1) makes setup, launcher and game believe the PC has no more
  than that. tools/make_release.py sets up and plays the package at both levels.

New code with intrinsics above SSE4.2 needs a plain or SSE path for ep_gs_v2; outside ep_gs, stay with
plain x86-64.

## Why two

Up to 1.0.0-beta.8 there was only the AVX2 build. On a player's Core i5-2500 (2011: AVX, no AVX2)
the game stopped at 0.15 s with exception c000001d (illegal instruction) in `gs_tables_init`. One
build for v2 was tried first, but it costs every newer PC a little (2026-12-21, the owner's PC):

| | v3 (AVX2) | v2 (SSE4.2) |
|---|---|---|
| VU1, host cycles per pair (vu1replay) | 10.5-10.6 | 11.0-11.3 |
| VU1 thread in a 3D attack, 300 vsyncs (rec12, one run each) | 2730 Mcycles | 2975 Mcycles |
| software GS, 15 dumps (gsreplay) | 8968 ms | 9453 ms |
| hardware renderer, the same dumps | 4985 ms | 4964 ms |

A build for AVX without AVX2 measured like v3 in the VU1 code and like v2 in the software GS; a
third level was not worth its testing. The second library adds 0.65 MB to the unpacked package.

The output is the same: vu1replay's over 2,800 runs, the pictures of the 15 dumps, ws_battle's
screenshots. The hash in gs/pack_hi.c, once AVX2 intrinsics, is plain C now with the same values.

Not measured: how fast the game runs on a processor that old.

## Checking a v2 build

Disassemble the exe (`llvm-objdump -d`) and look for `%ymm` registers and `v...` instructions on
`%xmm`: there are none. The `tzcnt` it has are safe: older processors run them as `bsf`, the same
result for the non-zero values the compiler uses it on.
