# Roadmap (2026-12-10)

Order is a recommendation; the owner's feature list is `goals.md`, the current work is in
docs/STATUS.md ("Resume here").

## Done so far

- The game is playable from boot to the scenes after the first battles: recompiler, EE kernel and
  IOP HLE, VIF1 / VU1 (recompiled microcode), the GS (software and GPU compute), IPU movies,
  sound (EZMIDI HLE), saving, the 3D attack view.
- 60 fps on desktop PCs, the 3D attack included (docs/PERFORMANCE.md).
- PC features: game.ini and the settings menu, remapping, logo skip, 16:9, fast forward, CRT
  shaders, HDR, Xbox prompts, fully portable, single executable (the launcher builds the game
  from the player's disc). First public beta 1.0.0-beta.1 (2026-12-09).

## Approach to performance (owner's direction, 2026-12-02)

Use the hardware, do not brute-force. A PC has many cores and a strong GPU; the PS2 ran its EE,
VU1, GS and IOP in parallel. The port should be *designed* to use that: components on their own
threads where the hardware ran them in parallel, work done once at generation time instead of on
every instruction, and **work given to the part of the PC built for it** (drawing to the GPU's
drawing hardware). Measure first (per frame, per component), decide from the numbers, and build
the tool that answers the question when it does not exist yet. Time spent sharpening the axe is
welcome; micro-optimising a design that cannot scale is not.

## A. Now: the hardware renderer (docs/HARDWARE_RENDERER.md)

PS2 draws become real GPU draw calls (rasterizer, blending, depth), specific to this game's
small set of GS patterns, with the exact compute renderer kept as the default, the reference and
the fallback. For integrated GPUs (60 fps in battle on the Vega 8 laptop), and the base for:

## B. Picture quality

1. Higher internal resolution (2x / 3x), on the hardware renderer (its section 9; the older
   compute-renderer plan is docs/UPSCALING_STUDY.md).
2. Sharper text (the font is decoded; replacement glyphs need the higher resolution or the
   runtime drawing text itself).
3. Widescreen for the menus the 16:9 patch leaves stretched.
4. HD texture packs through mods/ (the replacement mechanism exists).

## C. CPU-side performance (weak CPUs)

The CPU side is fast enough on desktop PCs (60 fps on one core). For weaker CPUs, in order:
split the graphics thread (VIF1+VU1 / GS submission), reuse VU1 results when program and inputs
repeat, VU1 runs in parallel when independent, and later VU1 on the GPU (research). Details:
docs/STATUS.md "Open items", docs/HISTORY.md "Performance plan".

## D. Targeted decompilation

Rewrite only what a feature needs as readable C, the recompiled game keeps running: first a
function override mechanism and a names file, then a first feature (suggested: the text
renderer). Not a full or matching decompilation. Long term this is also what makes bigger
changes easy (UI layout for widescreen, frame rates above 60).

## E. Platforms and release

1. A release script (package + zip + checksum), a test on a clean PC, an auto updater.
2. PCSX2 save import; PlayStation controllers.
3. Linux (the runtime is Win32 today: windowing, threads, timers, file paths, D3D11).
4. A `ps2-recomp-template` repository for other games (game-independent parts separated, the
   agent guide as CLAUDE.md).
