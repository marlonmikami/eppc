# Roadmap (2026-12-15)

Order is a recommendation; the owner's feature list is `goals.md`, the current work is in
docs/STATUS.md ("Resume here").

## Done so far

- The game is playable from boot through the town, its shops and the battles covered by the
  owner's recordings (rec0-rec14): recompiler, EE kernel and IOP HLE, VIF1 / VU1 (recompiled
  microcode), the GS (exact compute renderer and the "GPU (fast)" hardware renderer, the
  default since beta.3), IPU movies, sound (EZMIDI HLE), saving, the 3D attack view.
- 60 fps on desktop PCs and on the Vega 8 laptop, the 3D attack included (docs/PERFORMANCE.md).
- PC features: game.ini and the settings menu, remapping, logo skip, 16:9, fast forward, CRT
  shaders (Consumer, Lottes, Mega Bezel, FSR), HDR, internal resolution 1x-6x,
  F3 overlay, controllers through SDL 3
  (Xbox, PlayStation, Switch Pro), prompt styles, a settings menu in the game's own look, fully portable, single executable (the launcher builds the game from the
  player's disc). Release script and clean-PC test done; public betas up to 1.0.0-beta.5;
  RecompLauncher support.
- Fixes to the original game: readable conversation text, texture seams and shadows, anti-flicker
  off by default (docs/PORT_FEATURES.md).
- First targeted-decomp feature: monster info while targeting (docs/TARGET_INFO.md), with the
  names file started (docs/GAME_NAMES.md).

## Approach to performance (owner's direction, 2026-12-02)

Use the hardware, do not brute-force. A PC has many cores and a strong GPU; the PS2 ran its EE,
VU1, GS and IOP in parallel. The port should be *designed* to use that: components on their own
threads where the hardware ran them in parallel, work done once at generation time instead of on
every instruction, and **work given to the part of the PC built for it** (drawing to the GPU's
drawing hardware). Measure first (per frame, per component), decide from the numbers, and build
the tool that answers the question when it does not exist yet. Time spent sharpening the axe is
welcome; micro-optimising a design that cannot scale is not.

## A. Targeted decompilation (started)

Rewrite only what a feature needs as readable C or a small patch, the recompiled game keeps
running. Not a full or matching decompilation. Grow docs/GAME_NAMES.md as functions and
structures are identified. Candidates from goals.md: tooltips for the game's icons, more save
slots, SELECT as a hotkey button. Long term this is what makes bigger changes easy (menu layout
for widescreen, frame rates above 60).

## B. Picture quality (mostly parked)

Higher internal resolution is done; upscaling and font work are parked (owner, 2026-12-12: the
game is mostly 2D and gains little). Open, low priority: widescreen for the menus the 16:9 patch
leaves stretched, depth effects on the 3D maps. HD texture packs: the player's own larger pictures
can be used since 2026-12-16 (mods/hd, HIGH_RESOLUTION.md 4.11), and so can PCSX2 packs (4.12).

## C. CPU-side performance (weak CPUs)

The CPU side is fast enough on desktop PCs (60 fps on one core). For weaker CPUs, in order:
split the graphics thread (VIF1+VU1 / GS submission: done 2026-12-24, `[Video] gs_thread`), reuse VU1 results when program and
inputs repeat, VU1 runs in parallel when independent, and later VU1 on the GPU (research).
Skipping re-uploads of unchanged textures was tried on 2026-12-12 and only 1 % of the bytes
could be skipped (docs/HARDWARE_RENDERER.md 13.8). Details: docs/STATUS.md "Open items", docs/HISTORY.md
"Performance plan".

## D. Testing tools

Savestate-like snapshots, a bug-report mode for players, a sound-to-image tool (goals.md).
Done: the thread checker (docs/THREADS.md).

## E. Platforms and release

1. An auto updater.
2. PCSX2 save import / export.
3. Linux, then Mac (the runtime is Win32 today: windowing, threads, timers, file paths, D3D11).
4. The Japanese release (Poison Pink, SLPS-25854): recompiles and boots, but every hard-coded
   address in the port would need its Japanese twin. Parked, no priority (docs/STATUS.md).
5. A `ps2-recomp-template` repository for other games (game-independent parts separated, the
   agent guide as CLAUDE.md).
