# Roadmap (as far as can be seen, 2026-11-30)

Order is a recommendation; the user's feature list is `goals.txt`.

## A. Make the game fully playable (correctness first)
1. Play through a battle: menus, unit movement, attacks, skills, enemy turns, results screen.
   Fix crashes (missed functions -> regenerate), VU1/VU0 bugs, GS bugs as they appear.
2. Saving from inside the game (mcserv writes are untested); check the save shows up in PCSX2 too
   (tool to write saves back into a .ps2 card image).
3. Sound: EZMIDI commands (BGM streaming `.ag`, sound effects `.bd/.th`, sequences) ->
   an SPU2-style mixer (ADPCM decoding, voices, reverb approximations) -> WASAPI output.
   Large piece: the game's driver is high level, so an HLE of its commands is likely enough.
4. Movies: find out whether the game has FMV (IPU/MPEG-2 .pss) and decode them (IPU HLE or a
   software MPEG-2 decoder).
5. Remaining hardware/IOP pieces as the game hits them: VIF1 status/interrupts, PATH3 masking,
   GS readback, VU0 microprograms, the CD streaming paths, timers in gate modes.
6. A long play-through (story events, all menus, Gallery, Lexicon) to find the rest.

## Approach to performance (owner's direction, 2026-12-02)

Use the hardware, do not brute-force. A PC has many cores and a strong GPU; the PS2
ran its EE, VU1, GS and IOP in parallel. The port should be *designed* to use that:
components on their own threads where the hardware ran them in parallel (VU1 next to
the EE, as PCSX2's MTVU does), work done once at generation time instead of on every
instruction, data kept where the hardware can use it (GPU). Measure first (per frame,
per component), decide from the numbers, and build the tool that answers the
question when it does not exist yet. Time spent sharpening the axe is welcome;
micro-optimising a design that cannot scale is not.

The plan that follows from the measurements (actionable list in docs/STATUS.md,
"Performance plan"): (1) more work per CPU cycle in VU1 (flag skips, timing at
generation time, SIMD, registers), (2) more threads (split the graphics thread; VU1
runs in parallel when independent), (3) memory for caching (reuse VU1 results) and
quality (upscaling), and later (4) **VU1 on the GPU**: recompiling VU1 microcode to
compute shaders, so the GPU does the vertex work it is built for. That last one could
change what these ports can do; it waits until the rest is settled.

## B. Performance (goal: 60 fps drawn, not just game logic)
7. Find why the software GS is ~3x slower in the game than in gsreplay on the same scene
   (barriers, uploads, snapshot copies, CPU contention with the EE thread's spin waits).
7b. ~~VU1 speed~~ done: VU1 recompiler (docs/VU1_RECOMPILER.md), battles at 60 game fps.
8. GPU renderer (done for the GS itself: compute shaders, docs/GPU_RENDERER.md): a second GS backend (Direct3D 11/12 or Vulkan, possibly through SDL3's GPU API
   for Linux later) with the software GS kept as the reference and fallback. Stages: sprites and
   triangles with textures/CLUTs -> blending and tests -> render targets reused as textures
   (texture cache) -> depth formats -> the game's post effects. Validate against gsreplay dumps.
9. Upscaling (render at 2x/3x/4x) once the GPU renderer works.
9b. CRT shaders (bonus goal): a post-processing pass in the Direct3D 11 presenter (d3d.c), in the
    spirit of RetroArch's crt-royale / crt-geom / crt-lottes (scanlines, shadow mask, curvature,
    bloom); written for this project (or ported where the licence allows), chosen in
    game.ini ([Video] shader = none | crt-...).

## C. PC port features (goals.txt)
10. Configuration file (done: game.ini, runtime/src/config.c; add new options to its
    table) and in-game/launcher options: ISO picker, save location, renderer,
    resolution, window/fullscreen.
11. Input: button remapping, controller prompt styles (needs the user's button art), keyboard
    layout.
12. Skip logos, 16:9 widescreen (port of the PCSX2 widescreen patch: projection matrix and 2D
    layout changes), fast forward (decouple the game clock from audio).
13. Discord rich presence (optional).

## D. Toward a real decompilation (long term)
14. Name functions and data (symbols file), starting with engine systems (file loader, scene
    manager, renderer front end, battle logic).
15. Replace recompiled functions with hand-written C one module at a time, keeping the game
    running after each step (the recompiled code stays the fallback).
16. Remove platform emulation where the game no longer needs it (e.g. draw with the GPU directly
    instead of emulating GS/VU1), which is what makes big improvements (widescreen UI, higher
    frame rates) easy.

## E. Platforms and release
17. Linux build (runtime is Win32 today: windowing, threads, timers, file paths).
18. Packaging: one download with the runtime; the user supplies the ISO; the recompiled code is
    generated on the user's machine at first run (nothing from the game is shipped).
