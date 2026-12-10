# VU1 recompiler

How the VU1 microprograms of a PS2 game are turned into native code, why it
is built this way, and how to reuse it for another game. Nothing here is
specific to Eternal Poison except the measurements.

## Why

On the PS2, VU1 is a separate vector processor that runs small microprograms
(transform, lighting, clipping) and sends geometry to the GS (XGKICK). Games
call these programs hundreds of times per frame. An interpreter that decodes
each 64-bit instruction pair costs ~100 host cycles per pair; Eternal Poison
runs ~450,000 pairs per battle frame, i.e. ~10 ms of every 16.7 ms frame. That
alone kept battles at ~45 fps.

## Design: partial evaluation of the interpreter

The semantics exist exactly once, in `runtime/src/gs/vu1_core.h`:

- `Vu1State g_v1`: the register file (a `Cpu` struct reusing the VU0 macro-mode
  helpers), pipeline timing (`cycle`, `vf_ready[32]`, pending Q/P results),
  MAC/status/clip flags, TPC.
- `vu1_step(Vu1Run *st, pc, lo, hi)`: one instruction pair (stall bookkeeping,
  pending Q/P commit, I bit, upper op, lower op with the "lower reads old VF"
  rule, VI branch quirk, branch delay slot, E bit). Returns the next pair index,
  or -1 when the program ended.
- Everything is `static inline __attribute__((always_inline))`.

The interpreter (`vu1.c`) fetches `lo`/`hi` from micro memory and calls
`vu1_step`. A recompiled program calls the same function with `lo`/`hi` as
**constants**; after inlining, the compiler folds every decode switch, field
extraction and dead branch away. The generated code therefore behaves
*exactly* like the interpreter, including its timing model, which matters
because microcode depends on Q/P latencies and FMAC stalls.

Generated code (`tools/vu1gen.py`), one C function per program (or saved
micro memory image; see "Programs from the disc" below):

```c
int vu1x_<hash>(uint32_t addr) {
    static void *const L[2048] = { &&P000, &&P001, ... };   /* every pair is a jump target */
    Vu1Run st = VU1RUN_INIT;
    uint32_t budget = 4000000;
    int n;
    goto *L[(addr / 8) & 0x7FF];
P000: n = vu1_step(&st, 0u, 0x8000033cu, 0x000002ffu); if (n != 1) goto J;
P001: n = vu1_step(&st, 1u, ...);                          if (n != 2) goto J;
...
J:  if (n < 0) return 1;            /* E bit: ended */
    if (--budget == 0) return 0;    /* runaway loop */
    goto *L[n];                     /* branch, JR, delay slot resolved by vu1_step */
}
```

Sequential execution falls through; any other next pc goes through the
label table (computed goto, a clang/GCC extension).

**Only jump targets get labels** (2026-12-01). The first version labelled all
2048 pairs, so any pair could be entered from the table. That made the
compiler keep all VU1 state in fixed stack slots at every pair: the 3D
image compiled to ~160 instructions per pair, 129,000 of them stack accesses.
Now `vu1gen.py` labels only pair 0, pc-relative branch targets
(B/BAL/IBxx: `pc + 1 + imm11`), return addresses (`pc + 2` after BAL/JALR),
and the pairs listed in `vu1_images/<hash>.targets`: a jump the generated
code has no label for (a computed JR/JALR target, or an entry point the EE
called) goes to `X:`, which calls `vu1_continue(&st, pc, budget)`: the
interpreter runs the rest of the program from there with the same run state
(exact), and the pair is appended to `<hash>.targets`. `tools/vu1_update.sh`
merges those files; the next generation labels them. Eternal Poison's images
have 42-64 labels instead of 2048. For programs from the disc the computed
targets are found statically (below): no run-time recording is needed.

**The timing model is per run** (`Vu1Run.t`, `vu1_run_begin` / `vu1_run_end`):
cycle, FMAC ready times, pending Q/P live in the run's local state instead of
the global `g_v1`, so nothing outside the run can alias them.

## Programs from the disc (2026-12-07)

Micro memory (16 KB, 2048 pairs) is filled by VIF `MPG` commands. The game
executable keeps all of its microcode in the **`.vutext`** section as
ready-made VIF packets: `MPG` (code 0x4A, NUM pairs, load address) + the
pairs, a few VIF/DMA words, the next `MPG` continuing at the next address.
`tools/vu1gen.py --elf <executable>` scans that section and takes each chain
of uploads as one program (Eternal Poison: 17 programs, 95-1408 pairs, all
loaded at pair 0). So the setup recompiles every program from the player's
own disc before the game first runs: no play-through, no slow first battles.

Each program is compiled over **its own pairs only** (start..start+length);
the rest of the image is a placeholder (NOP + E bit, which keeps the
analyses conservative there). What the memory holds beyond a program is
whatever earlier uploads left (seen: a 95-pair program over the tail of a
1408-pair one), so the generated code hands any pair outside the program to
the interpreter (`X:` / `vu1_continue`, logged), which reads the real
memory: exact in every case.

Jump targets, statically (`jump_targets`, `entry_targets`, `table_targets`):
pair 0 / the start, pc-relative branch targets, return addresses, the pair
after each program end (E bit + delay slot: the entry points the EE starts
with `MSCAL`), and `IADDIU vi, vi0, imm` constants inside the program that
are jumped through (`JR`/`JALR`) or stored (`ISW`/`ISWR`: jump tables read
back with `ILW`) before the register is written again. This covers every
target the runtime had recorded in Eternal Poison.

Matching (`vu1_compiled.h`): the registry lists (hash of the program's pairs,
start, length, "reads flags", function), sorted by start and length. After an
MPG write, `code_update` hashes the memory once (FNV-1a 64) from each start,
checking each program's hash where it ends (the hash of a longer program
continues the shorter ones'); the same pass gives the whole-image hash for
logs and saved images. Each run picks the longest matched program that holds
its entry pair (`code_pick`); with none it is interpreted, logged, and the
whole image is saved to `vu1_images` (as before). A program's "flags used"
is its own (the generated code was made with it).

Saved images still work (`--images <dir>` / the old form `vu1gen.py <dir>`):
a whole image is an entry with start 0 and length 2048, and wins over a
program because it is longer. `tools/vu1_update.sh` does both.

Verified 2026-12-07 (disc programs only, no saved images): the battle route
through the 3D attack, `EP_VU1_CHECK=1`: 860,000 runs, 0 differences; no run
interpreted, no unlabelled jump; 60 fps as before.

Programs and images are the game's code: generated C and saved images stay
in `generated/` and `vu1_images/` (git-ignored), produced on the user's
machine.

## Verification

`EP_VU1_CHECK=1` runs every program twice from the same snapshot (state +
VU1 data memory): the interpreter with XGKICK recorded but not sent, then the
recompiled code. It compares VF/VI/ACC, cycle count, MAC/status, TPC, VU1 data
memory and a fingerprint of every XGKICK packet, and logs any difference.
Eternal Poison: 0 differences in 240,000+ runs (title, menus, battle).

Keep the interpreter: it is the fallback for new images, the reference for
the check, and it has the per-pair trace (`EP_VU1_TRACE`).

## Results (Eternal Poison, Ryzen 5 5600)

| | interpreter | recompiled |
| --- | --- | --- |
| host cycles per VU1 pair (excl. XGKICK) | 103-108 | 35-36 (first version); 21-27 with jump-target labels (2026-12-01) |
| battle, game frames per second | 44-46 | 58-60 (after also enlarging the GS job ring) |
| build time for 4 images (parallel) | - | ~2 min |

### Flag pipeline and skipped updates (2026-12-02)

The flag latency fix (MAC/status/clip visible 4 cycles after the op that sets
them: the 3D shadows) raised the cost in the 3D attack to 38-44 host cycles per
pair: every flag-setting pair goes through the pipeline (swap the flag
registers, compute MAC per component, queue the update with its due cycle).
`tools/vu1gen.py` marks pairs whose update nobody can see (`flag_skips`: a later
flag-setting pair follows in straight-line code, no flag test, branch or end
until that one is due); those only update the newest-value tracking
(`vu1_step_f`'s `fskip`).

The first attempt broke the 3D scenes (stretched triangles). The analysis was
right; the core was not: after the lower op, `vu1_step_f` resets the newest
values to the visible ones when nothing is pending (for FSSET/FCSET), and on a
skipped pair with an empty queue that dropped the skipped update. For CLIP that
loses an entry of the clip history (each CLIP shifts in its result; the game's
clipping tests the last three vertices together), so triangles were clipped
against the wrong vertices. Fixed by not resetting on a skipped pair (a skipped
pair never has a flag op in its lower half). Verified with `EP_VU1_CHECK` over
the reference route, including the 3D attack: 0 differences in 2 x 560,000 runs.
The check compares the state the next run sees (pending flag updates
committed, as `vu1_run_begin` does) and lists every differing part. Gain: 30-34
host cycles per pair in the attack's heavy part (was 38-40).

A second case of the same cause turned up on 2026-12-06 when the check ran on
a batch of 6 runs instead of 2: the reset also ran on the pairs *after* a
skipped one (empty queue), losing the skipped CLIP the same way, about twice in
560,000 runs. The reset now runs only after FCSET/FSSET, the two ops that write
flags directly; without skips that is the same as before.

### Stall checks and ready-time stores (2026-12-06)

A register read can only stall if one of the previous 3 pairs wrote it: each
pair takes at least a cycle, and results are ready 4 cycles after the write.
`timing_masks` in tools/vu1gen.py gives each pair a mask (`vu1_step_ft`'s `tm`):
which of its four stall checks can matter (registers written in the previous 3
straight-line pairs; every read in the first 3 pairs after a jump target, whose
predecessors are unknown), and whether its write's ready time must be stored (a
checked read within 3 pairs, or a jump target, branch or end within them). About
10% of the checks and 30% of the stores remain. `EP_VU1GEN_NO_TIMING_MASKS=1`
generates all of them. Verified with EP_VU1_CHECK (cycle counts included): 0
differences in 6 x ~540,000 runs. With the flag skips: 26-28 host cycles per
pair in the attack's heavy part.

### Where the 3D attack's time goes (2026-12-02, frame profiler)

(Dated: since 2026-12-07 the attack holds 60 fps with 1c/1d and the graphics thread;
docs/PERFORMANCE.md.)

The heavy part of the 3D attack runs at 43-49 fps. The game's own code is ~1 ms
per frame; the graphics work ~16-23 ms (VU1 the largest part, then VIF1, then
GS submission). Moving that work to its own thread (`EP_ASYNC_GS`, correct since
the vblank sync, docs/HISTORY.md) cannot help while the work itself exceeds a
frame: VU1 speed comes first, then splitting VIF1/VU1 and GS submission across
two threads.

Further speedups if needed: the generated code still models per-pair timing
(`cycle`, `vf_ready`) and flag updates. Analyses at generation time can drop
them where provably unobserved (no Q/P use nearby, no flag reads in the image:
already done at run time via `flags_used`), and per-component loops can be
specialised further by dest masks. Measure first: after this change the
bottleneck moved to XGKICK/GS submission.

### Chunked images (build time, 2026-12-07)

One function per image took ~10 minutes to compile (the optimiser is slow on
huge functions). Each image is now ~8 chunk functions in separate files plus a
small dispatcher: about 30-45 s for all images, in parallel. `chunk_ranges` cuts
where no branch spans the cut, loops (backward branches) above all; a jump to a
pair in another chunk returns to the dispatcher, which calls that chunk. A
chunk's first pair always has a label: without one, a program running off the
end of a chunk went on in the interpreter fallback (exact, so the check passed,
but at interpreter speed: the benchmark showed 33 instead of 24 cycles per
pair). `EP_VU1GEN_CHUNK=<pairs>` sets the size (0 = one function).

### SIMD (2026-12-07)

Each FMAC op works on 4 floats; the scalar core applied the PS2 float rules
per component with branches (`fpu_in` on 8 inputs, `vu_fix` on 4 results) and
computed MAC per component. With `V1_SIMD` (defined by tools/vu1gen.py in the
generated chunks) `v1_arith` and `v1_set_mac` use 4-lane SSE instead:
clamping by masks and blends, `maxps`/`minps` (exactly `s > b ? s : b` /
`s < b ? s : b` once inputs are clamped), multiply then add as two rounded
steps, the dest mask as a blend, MAC from `movemask`. The interpreter keeps
the scalar code, so the check compares two independent implementations.
Result: 24.0 -> 16.4 host cycles per pair on the 3D attack set, bit-identical.

### Per-pair overhead (1d, 2026-12-07)

`vu1replay -p <runs>` counts how often each pair runs (vu1prof_<image>.txt,
hottest first); on the 3D attack one 18-pair vertex-transform loop is half of
the busiest image. Two changes, each verified exact:

- **Static masks** (`vu1_step_ft`'s `sm`, `static_masks` in tools/vu1gen.py):
  what a pair can need is known when the code is generated: the Q/P commit only
  where Q or P is read (upper ops with Q, MFP), the pending-branch check only
  after a branch, the end check only after an E bit, the vf0 reset only where vf0
  can be written, and the image's "flags used" as a constant (the hot image never
  reads MAC/status: the whole flag path disappears). 16.4 -> 11.4 cycles/pair.
  Q may now still be "pending, ready" at a run's end where the interpreter has
  already committed it: unobservable (vu1_run_body commits after every run, the
  next reader would commit it), so the checks compare after that commit.
- **16-byte register traffic**: 4-lane ITOF/FTOI, LQ/SQ (and LQI/SQI/LQD/SQD)
  and MOVE/MR32 in SIMD code. ITOF/FTOI alone made it *slower* (13.9): a 16-byte
  load of a register just written by 4-byte stores cannot be forwarded and stalls;
  with loads, stores and moves also 16-byte: 10.3 cycles/pair.

## Replaying runs offline (vu1replay)

**Check and benchmark of the recompiled images** (2026-12-07):

```
EP_VU1_SAVE_RUNS=2800 EP_VU1_SAVE_FROM=72 EP_VU1_SAVE_EVERY=60   # in a run through the scene
vu1replay -c logs/vu1bench          # recompiled vs interpreter, every part: 2800 runs in 0.7 s
vu1replay -b 7 [-i] logs/vu1bench   # host cycles per pair per image (best of 7, one core)
```

The benchmark also counts interpreter fallbacks (should be ~0); it is
repeatable to about +-1.5%. Use it for every change to the generator or the
core: seconds instead of a game run, no run-to-run noise.



When VU1 output looks wrong, capture the runs and replay them outside the game:

```
EP_VU1_SAVE_RUNS=40 EP_VU1_SAVE_HASH=<image> [EP_VU1_SAVE_ADDR=<entry>] [EP_VU1_SAVE_DEBUG=1] "Eternal Poison Recomp.exe"
build/Release/vu1replay.exe vu1run_*.bin            # one line per run: pairs, XGKICKs, primitives
build/Release/vu1replay.exe -k vu1run_3.bin         # each kick: GIF tags (prim, loops, registers)
build/Release/vu1replay.exe -v vu1run_3.bin         # ... and every vertex, colour and A+D write
build/Release/vu1replay.exe -t vu1run_3.bin         # trace: registers and flags changed by each pair
```

Each `vu1run_N.bin` holds the entry address, image hash, VIF TOP/ITOP, micro
memory, data memory and the whole `Vu1State`, saved as the run starts. The tool
runs `vu1_step` from `vu1_core.h`, the same code as the game, so a replay behaves
exactly like the game's run; a core change is tested by rebuilding the tool (a
second) and rerunning the files. `EP_VU1_SAVE_DEBUG=1` limits saving to debug
frames (`EP_GS_DEBUG_FRAME`, or the `EP_TRACE_TAG_NEXT` trigger), `EP_TRACE_MPG`
shows which image is loaded when (`image now ...`, `program X (image ...)`).

Experiments: the core's constants can be overridden for a tool build, e.g.
`clang ... -DV1_FLAG_LATENCY=0 tools/vu1replay.c -o vu1replay_lat0.exe` reran the
shadow-volume runs with the old flag timing and showed twice as many triangles
per run (the Eternal Poison shadow bug, 2026-12-01). Files are tied to the build
that saved them (the tool checks the state size).

## Reusing it for another game

1. Copy `runtime/src/gs/vu1_core.h`, `vu1.c`, `vu1_compiled.h`, `tools/vu1gen.py`,
   `tools/vu1_update.sh` and the CMake block (`EP_VU1_DIR`, registry
   bootstrap, glob into the executable target with the **same float flags** as
   the interpreter: `-ffp-contract=off`, no fast-math).
2. Get the interpreter right first (see `PS2_PORT_PLAYBOOK.md`: VU pitfalls —
   flag ops vs VI branch delay, OPMSUB products, vf0 = (0,0,0,1)).
3. `tools/vu1gen.py --elf <executable>`: does the executable have `.vutext`
   (most games built with the Sony toolchain do)? Then every program is
   compiled up front. Programs uploaded from data files, or built at run
   time, are not there: play through content, images are saved
   automatically ("no recompiled program holds pair ..." in the log).
4. `tools/vu1_update.sh`, then run with `EP_VU1_CHECK=1` through the same
   content; expect 0 differences, and no "interpreted" lines in the log.
5. Measure (`perf] VU1` log line: pairs and host cycles per pair).

VU0 microprograms (`vcallms`) can use the same scheme with a VU0 state and
4 KB micro memory.
