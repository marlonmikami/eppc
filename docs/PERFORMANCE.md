# Performance: what made the game slow, and what fixed it

The heaviest scene found so far is the 3D battle attack (battle animations on):
it dropped to 43-49 fps for about 7 seconds. Since 2026-12-07 it holds 60 fps on
desktop PCs. Integrated graphics have their own limit (the GPU side, below).
This page is the overview; details are in the linked documents.

## Why it was slow (measured, not guessed)

The frame profiler (docs/FRAME_PROFILER.md) split each frame by component. In
the attack's slow frames:

| part | ms per frame |
| --- | --- |
| VU1 (the PS2's vector unit: models to triangles) | 11.7 |
| waiting for the next vblank after missing one | 10 |
| VIF1 (feeds VU1) | 2.8 |
| GS submission (XGKICK packets to the renderer) | 1.5 |
| the game's own code (EE) | 0.5 |

The game's code is cheap. The cost is the PS2's specialised parallel hardware:
VU1 ran ~70 million instruction pairs per second there, each a cycle in
silicon, ~40 host cycles in software; and VIF1, VU1 and the GS ran one after
another on one core instead of side by side.

## What changed, in order

| step | what | effect |
| --- | --- | --- |
| graphics thread fix | the graphics thread hung (half-built DMA chains): the game relies on each frame's graphics work being done by the next vblank, as on the console; the EE now waits for the graphics thread at each vblank | correct (0/10 runs ok before, 18/18 after); no gain yet: the work alone was ~23 ms at the peak |
| 1a flag skips | MAC/status/clip updates no instruction can see skip the flag pipeline (generation-time analysis; two core bugs fixed on the way) | 38-40 -> 30-34 host cycles per VU1 pair |
| 1b timing at generation time | only stall checks and ready-time stores that can matter (a read can only stall on a write in the previous 3 pairs) | -> 26-28 |
| tools | offline VU1 check and benchmark (vu1replay -c/-b), chunked images (builds 10 min -> 30 s), fps summary in the test runner | iterations in seconds |
| 1c SIMD | the FMAC arithmetic, PS2 float rules and MAC flags as 4-lane SSE code | 24.0 -> 16.4 cycles per pair (benchmark); attack min 53-57 fps |
| 1d per-pair overhead | generation-time constants for what a pair can need (Q/P commit, branch/end checks, vf0 reset, flags used); 4-lane ITOF/FTOI, loads/stores, MOVE/MR32 (16-byte register traffic avoids store-forwarding stalls) | 16.4 -> 10.3 cycles per pair; attack 60 fps even on one core |
| graphics thread on by default | `[Video] graphics_thread = true` in game.ini: VIF1/VU1/GS work beside the EE | attack: locked 60 fps (min 58-60, 0 s below 58) |

Every step was verified bit-exact before its speed counted: EP_VU1_CHECK in
batches of parallel runs (millions of VU1 programs compared with the
interpreter, which stays the independent reference), vu1replay -c offline, and
12-run robustness batches (tools/parallel_runs.py, the watchdog).

## The setting

`[Video] graphics_thread` (default `true`): the graphics work runs on its own
core. `false` puts it back on the game's core (slower in heavy scenes; useful
if anything ever looks wrong, to compare). Each frame is still finished by the
next screen refresh, so input delay does not change.

## Fast forward through the attack (2026-12-07)

The attack route without its "fast forward off" step (tests/scripts/route2_ff.txt),
game frames per second during the attack:

Measured before 1d; with 1d: 2x setting 1.9x mean / 1.4x min, 4x 2.4x / 1.6x,
8x 2.9x / 2.0x.

| setting | min / mean game fps | effective speed min / mean |
| --- | --- | --- |
| 2x | 70 / 102 | 1.2x / 1.7x |
| 3x | 63 / 101 | 1.1x / 1.7x |
| 4x | 58 / 116 | 1.0x / 1.9x |
| 6x | 34 / 112 | 0.6x / 1.9x (one-second dip: the clock resynchronising) |
| 8x | 94 / 129 | 1.6x / 2.2x |

In this scene fast forward tops out at about 2x on average and ~1x at the peak,
whatever the setting: every game frame still runs its VU1 work (~8-10 ms), even
when only 60 per second are shown. The default (2x) fits. More VU1 speed (1d,
parallel VU1) raises the ceiling. Idea for later: frames that are never shown
could skip part of the graphics work (risky: VU1 programs can keep state
between frames; needs proof first).

## Measuring

```
python tools/parallel_runs.py --runs 3 --fps --iso "<disc>.iso" --script tests/scripts/route2_measure.txt
build/Release/vu1replay.exe -b 7 logs/vu1bench        # VU1 cost per pair (captured attack runs)
EP_FRAME_PROFILE=0,1e9 ...                            # per-component ms per frame
```

## The GPU side: integrated graphics (2026-12-10)

Everything above is CPU work. On a laptop with a Ryzen 7 5700U and Radeon Vega 8 integrated
graphics (owner), the limit was the GS renderer on the GPU instead:

| finding | effect |
| --- | --- |
| the exact GPU renderer took 88-240 ms of GPU time per frame on the title (0.3-1.2 ms on an RTX 5070 Ti) | 7 fps |
| cause: two `static const` lookup tables in the shader; compiled without the optimizer they became per-thread scratch arrays, 768 entries written by every thread before drawing | fixed: the tables are a buffer (commit d82bb85); title and field run well |
| battles with 3D attacks: 13-20 ms of GPU time per frame, up to 56 ms with spell effects | ~30 fps; playable with battle animations off |
| the same shader compiled with the optimizer (fxc o3) | ~15% faster on the RTX, no gain on the Vega 8 (its driver optimizes the bytecode itself): not shipped |

The exact renderer does all drawing in compute shaders, so it does not use the GPU's
rasterizer, depth and blending units. That is fine on a strong card and the limit on an
integrated one. The answer being built is a renderer that uses them: docs/HARDWARE_RENDERER.md.
Measure GPU time with `EP_GS_STUDY=1` ("gpu t" lines in game.log).

## Next

The hardware renderer (docs/HARDWARE_RENDERER.md). On the CPU side, for weaker CPUs: reuse VU1
results, VU1 in parallel, later VU1 on the GPU (docs/ROADMAP.md C).

## The graphics work on two cores (2026-12-24)

`[Video] gs_thread`: the feed thread runs VIF1 and VU1; the GIF, the GS front end and the
renderer run on a GS thread behind a queue (docs/THREADS.md). Recording 17 replayed exactly to its
first overkill (EP_FEED_IN_LOCKSTEP=1, hardware renderer, 2 runs per mode, same load), busy per 5 s:

| stretch | one thread | feed thread | GS thread |
| --- | --- | --- | --- |
| after the overkill (the heaviest) | 10.0 G cycles | 5.0 | 5.5-5.7 |
| the 3D attack | 7.5 | 4.35 | 4.1 |
| a battle turn | 5.9 | 3.15 | 3.3 |

The busiest core does 43 % less in the heaviest stretch; both together about 7 % more than one
thread.

On the owner's laptop (Ryzen 7 5700U, Vega 8, mains, Balanced; 2026-12-24, ten configurations in one
run of `laptop_test_all.bat`, the same replay): the fast-forward part took 120 and 110 s on one
core (first and last run), 89-99 s on two; the busiest graphics core did 17.5 G cycles in the 30 s
at normal speed against 27-29 G. At normal speed every configuration showed all 60 pictures a
second, with 1-3 late frames at the overkill (32-46 ms on one core, 25-27 ms on two). In those
frames the feed thread and the GS thread each work 20-22 ms (the "long vblank" lines): the graphics
threads are the limit there. (First read as the EE's own work: the hitch line's "thread ran" is the
EE thread's processor time, which in lockstep includes clock_pace spinning while it paces.) No difference from keeping both graphics threads in one L3 group (Zen 2 has
two), from also keeping the EE in the other, from vsync off or from a window. The Vega's GS work:
5-7 ms a vblank on average, 16 ms at most (EP_GS_STUDY). The exact renderer is GPU-bound there
(the Direct3D present waits 25 G cycles in 30 s; 5-7 late frames).

The EE at the overkill (2026-12-24, EP_PROF): VU0 macro math was a third of its own work; done four
lanes at once (ps2cpu.h `vu_arith`), the EE's work there fell 36 % on the desktop and 27 % on the
laptop (21.9 -> 15.9 % of the time). It does not remove the late frames there, which the graphics
threads cause (above); fast forward on the laptop is unchanged (bound by the graphics threads).

The graphics threads at the overkill (EP_PROF_THREAD, desktop): the feed thread spent as much in
looking up the recompiled VU1 program (a 16 KB hash after every microcode upload) as in the
programs; the game resends the same microcode (217,000 uploads in 5 s, 3,900 changing it). Fixed
(only changed bytes count): feed thread -21 % at normal speed, -40 % in the heaviest 5 s. The GS
thread is unchanged and now the busier one, its work spread over many functions (gs_hw_prim 6 %,
copies 4 %, claim 3 %, ...). Waiting for the Direct3D lock: ~20 M cycles. Measure each mode on its own: with four games
at once the same exe read 6.2 / 7.1-7.5 instead of 5.0 / 5.5.

## The software renderer on smaller PCs (2026-12-24)

rec0 (the prologue battle with its 3D attack), `EP_RENDERER=software`, the PC's size simulated with
`EP_CPU_MASK`. Workers: processors - 2, at most 8 (now counted from the processors the game may use).

| processors | workers | normal speed: new pictures a second | fast forward 8x: real time, pictures |
| --- | --- | --- | --- |
| 12 (desktop) | 8 | nearly all (few frames skipped) | 23.4 s, 870-990 |
| 8 | 6 | about 40 | 25.4 s, 735 (4 workers: 378, 2: 164) |
| 4 | 2 | about 19 | |

The game always runs at full speed; frame skip leaves out what the renderer cannot finish. More
workers give more pictures on each size. Run one copy at a time (or on separate processors): three
copies at once on 12 processors made the 8 workers of each wait at barriers (60 s real instead of 23)
and looked like a stall. Tried: sending consecutive texture uploads to the workers as one job (38 %
fewer barriers in fast forward): 8 % slower, removed.
