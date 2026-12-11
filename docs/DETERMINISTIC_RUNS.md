# Deterministic test runs (study, 2026-12-08)

Goal (owner): scripted runs and recordings replay the same whatever the PC is doing
(a measuring tool, other runs in parallel, a slow disk), and as fast as the PC allows.

## Why runs differ today

Everything the emulated machine does on a schedule runs on one clock,
`host_seconds()` (runtime/src/log.c): real time x the fast-forward speed.

| what | where | on the clock |
| --- | --- | --- |
| vblank (60 Hz) | hw.c `hw_update_body` | `g_next_vsync` |
| EE timers, alarms | hw.c `timers_update`, kernel.c | yes |
| IOP replies (file loads, memory card, sound commands) | sif.c `IOP_LATENCY` 0.2 ms | yes; the work itself runs at once on the EE thread |
| GS FINISH / SIGNAL interrupts | gfx.c `hw_raise_intc_later` | yes, raised from the graphics feed thread (on by default) |
| "has this voice / jingle finished?" (EZMIDI 0x205) | audio.c `audio_stream_done` | no: the audio thread playing it in real time |

So anything that takes real time shifts the game against its vblanks: a disk read
(the load is synchronous, the clock keeps running), a slow frame (the game falls
behind: it draws fewer frames but its logic and the script still see 60 vblanks a
second), the feed thread finishing early or late, a voice clip ending in real time.
The pad script counts game frames, so a held direction lasts a fixed number of
frames, but how far the character walks in them depends on these. Seen 2026-12-08:
the texture map slowed the game thread and the town route walked a few steps further.

Frame-exact input recording (the owner's first idea) would not help: frame N does
not reach the same game state when the clock above differs.

## Built (2026-12-10): lockstep

`EP_LOCKSTEP=1`, and on by itself for recordings made from the start (`--record`,
tools/record.bat) and their replays (header `lockstep=1`). Results:

- the prologue route twice at once at 8x: game.log identical line for line,
  timestamps included (1,795 lines);
- a recording session at 1x (EP_RECORD=2: the script's presses recorded as a
  player's) and its replay at 8x: all 1,057 event lines identical;
- the opening movie streams at its normal rate; ws_battle passes.

What it is, as built:

- log.c: `host_seconds()` returns the virtual time. It moves by
  `LOCKSTEP_SLICE_SECONDS` (1 ms, runtime.h) per slice of work (kernel.c
  `ee_preempt`, every 20,000 budget ticks) and jumps to the next event when every
  game thread waits (`wait_for_event` -> `clock_wait`). Measured first: steady play
  uses 1-2 slices a vblank, loading bursts up to ~66; at 1 ms a slice the game keeps
  its frame rate and loading stretches a little.
- Paced, not unthrottled: the clock sleeps while ahead of real time x the clock
  speed, and never catches up in a burst after falling behind. So the player
  records at normal speed and a replay runs at its fast-forward speed (or as fast
  as the PC manages). The settings menu and the background pause stop it.
- The graphics feed thread is off in lockstep (gfx.c): GS interrupts come at
  fixed points of the game's work.
- audio.c: "has this slot finished?" (0x205, and 0x209's "ready") from the
  virtual clock: a clip's length from its samples, a jingle's to its end, music
  never; counted only while not paused (0x208) or held (0x207). Kept without a
  sound device too.
- The virtual clock starts at 0.1 s in every run.

Found on the way: the recorder timed a step from the newest log line naming its
anchor file, the replay from the first one (a voice file named by its load and two
clips: the press came 1 s early). The recorder now picks the line by the replay's
rule (pad_script.c `anchor_first`).

Recordings made before this (not from the start, or from the start without
`lockstep=1`) replay as before: they were played on the real-time clock.

## The plan as written before it was built

1. `host_seconds()` returns a virtual time that moves only by emulated events:
   - **the game waits** (kernel.c `wait_for_event`, all threads blocked): jump straight
     to the next event (`hw_next_event`), no sleeping. Runs go as fast as the PC can.
   - **the game works**: the recompiled code ticks a budget on every backward branch
     (`BUDGET_TICK`, ps2cpu.h) and calls the kernel every 20,000 ticks (`SLICE`):
     advance the clock a fixed amount there. Deterministic: the same work moves the
     clock by the same amount (busy-wait loops that poll for a vblank still reach it).
     The amount gets calibrated once (ticks per real second at 1x).
2. Graphics on the game thread (`EP_ASYNC_GS=0`, exists): GS interrupts then come at
   fixed points of the game's work.
3. `audio_stream_done` from the virtual clock: done once the clip's length
   (from its size and rate) has passed since it started. The audio thread keeps
   playing as now (muted in tests).
4. Presentation unthrottled (like fast forward at "max"), the watchdog and the
   window on real time as now.

Not affected: the pad script (already game frames), recordings (same format; they
should replay better, because the game can no longer fall behind), the player's
build (the mode is for tests and tools only).

Checks when built: the same route N times in parallel, with and without a CPU load
and the texture map on: identical event times in game.log and identical shots.
Risks to watch: movies (decode and sound sync), anything else that turns out to
read the audio thread.

Estimate: about a day (clock and idle jump half a day, audio done and presentation
a few hours, the determinism checks a few hours).

## Older scripts and recordings under lockstep (2026-12-11)

The town route stalled in 3 of 4 runs on the real-time clock, on both renderers. The walk
reached the tavern at a slightly different time and missed the next scene. So every script and
recording was run 3 times with `EP_LOCKSTEP=1`:

- **All 19 test scripts (tests/scripts): 3 of 3 ok each.** The three runs of each script came
  out identical (primitive and VIF1 counts), every `shot` step was taken, the battle routes
  reached the battle music, and the routes end where they should. Each script now starts with
  `# lockstep=1`, so test runs repeat exactly without the environment variable.
  (prologue_combo had it already.)
- **The owner's recordings** (dist/recordings, not changed):
  - recording_13: ok 3 of 3.
  - recording_12: made with F9 during play, not from the start, so it cannot be replayed
    from a fresh start. It stalls on either clock.
  - recording_14 and 15: stall on either clock, at the same step every time. A character's
    voice line when using an item in battle is chosen at random. The recording waits for the
    line the player heard (v_90 / v_94), but the replay gets another one (v_91). The game's
    random numbers in a real-time session cannot be reproduced. Recordings made with
    lockstep (from recording_16 on, tools/record.bat) do not have this problem.
  - recording_0-10 are the sources of the test scripts (same steps).

Note: GS dumps of the scripted routes made before this (tools/gs_corpus.py, build/ref/gscorpus)
were taken on the real-time clock. New ones come from the lockstep runs and can show slightly
different moments.

## The "leak" under a busy PC (2026-12-11): the player's controller

Seen: with the owner's game running, ws_rest and ws_town stalled at different steps from run
to run; with the PC idle every run was identical. The check this study planned (runs under
load) was run: ws_rest 4 times at once with all 12 cores busy, and ws_rest / ws_town 3 times
each with the GPU busy (two gsreplay comparisons). Every run was identical; game.log differed
only in lines that report real time (shader set-up ms, hitch lines, the card header path).

So the load was not the cause; the owner's playing was. A scripted run ignored the keyboard
(`EP_PAD_SCRIPT`: a test window takes the focus when it opens), but `pad_read_host` still read
controller 0 through XInput, and XInput reads the controller whatever window has the focus.
Every test run saw the owner's presses and stick. Fix (iop_pad.c): scripted runs and replays
do not read the controller. Recording sessions (`--record`, no `EP_PAD_SCRIPT`) still do. The
settings menu's Back + Start check was already off in scripted runs.
