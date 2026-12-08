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

## The fix: a virtual clock in test runs (`EP_LOCKSTEP=1`, not built yet)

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
