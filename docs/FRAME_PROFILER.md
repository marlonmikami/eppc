# Frame profiler

Where each frame's time goes, per component, measured on the thread that runs
the game. Answers "what makes the slow frames slow" before anything is
optimised (see the performance approach in docs/ROADMAP.md).

Files: `runtime/src/frame_prof.c`, `runtime/src/frame_prof.h` (self-contained,
reusable in other ports).

## Using it

```
EP_FRAME_PROFILE=from,to "Eternal Poison Recomp.exe"      # game seconds; 0,1e9 = the whole run
```

- `frameprof.csv` (written at the end): one line per frame (vblank to vblank):
  `frame, game_s, wall_ms`, then the milliseconds of each category.
- `game.log`: a summary: all frames and the slow ones (over 110 % of a 60 Hz
  frame), average milliseconds per category.

Typical use: a recorded route at 8x up to the scene, an `ff` step to drop to
normal speed, the profile over the whole run, then only the rows after the `ff`
step's game time (the log prints it) are looked at.

## Categories in this port

| category | what | where |
| --- | --- | --- |
| `ee` (base) | the game's own code: everything outside the zones below | |
| `vu1` | VU1 programs (excluding their XGKICKs) | `vu1_run` |
| `gs_kick` | VU1 XGKICK: GIF packet parsing and GS submission | `vu1_xgkick` |
| `vif1_dma` | VIF1 DMA: tags, unpacks, VIF commands (excluding the VU1 runs it starts) | `dma_vif1_run` |
| `gif_dma` | GIF (PATH3) DMA | `dma_gif` |
| `hw` | hardware/IOP events: timers, SIF, sound and file commands, vsync work | `hw_update` |
| `present` | showing the frame | `present` |
| `wait` | idling until the next event (all threads blocked) | `wait_for_event` |

Zones count **exclusively**: a zone's time excludes the zones opened inside it
(`vif1_dma` starts VU1 programs; their time counts as `vu1`). Time outside every
zone is the base category. So the categories add up to the frame's wall time.

## How it works

`FP_PUSH(cat)` / `FP_POP()` around a component switch the current category on
a small stack and add the elapsed cycles (rdtsc) to the one that was current.
`frame_prof_frame()` (called at each vblank) closes the frame. Only the thread
that calls it is measured: pushes and pops on other threads are ignored (the
graphics feed thread, audio). Off (no `EP_FRAME_PROFILE`), the macros are one
predictable branch.

Instrumenting a function without missing a return path: rename it to
`<name>_body` and give it a wrapper with the old name that pushes, calls the
body and pops (that is how the zones above were added).

## Porting it

1. Copy `frame_prof.c/.h`; provide `host_seconds()` (the clock that defines the
   window) and `ep_log()`, or replace those two calls.
2. Call `frame_prof_init("<base name>")` once, `frame_prof_frame()` once per
   frame, and wrap the components that matter in zones.
3. Read the CSV with any spreadsheet, or a few lines of Python (average the
   rows after a given game time; split by `wall_ms` over the budget).

## First result (Eternal Poison, 3D attack, 2026-12-02)

Slow frames (202 of 1065): wall 28.0 ms = vu1 12.4, wait 10.2, vif1_dma 2.6,
gs_kick 1.4, present 0.7, ee 0.5, hw 0.2. The game's own code is half a
millisecond; the PS2's parallel units (VIF1, VU1, GS submission) are ~16.5 ms
done in sequence on the main thread; and a frame that misses its vblank waits
~10 ms for the next one. Conclusion: run VIF1/VU1 (and GS submission) beside
the EE, as the console does.
