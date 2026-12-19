# Pad scripts and input recording

Automated testing for a game port: the player records a route once (F9), and the
port replays it as often as needed: to reach a scene, reproduce a bug, measure
performance, or check that a fix did not break anything. Written for Eternal Poison,
made to be copied into other PS2 ports.

Files: `runtime/src/pad_script.c`, `runtime/src/pad_script.h` (self-contained).

## 1. Using it

**Record** (the player): start the game, press **F9** (best before the title appears),
play the route, press **F9** again (or close the window). The result is
`recordings\recording_N.txt` next to the exe (one folder since 2026-12-10, instead of
next to the exe itself). **F12** during a recording adds a screenshot step.
Fast forward during recording is fine: steps are timed in game time. F9 also copies
the saves the recording starts from to `recordings\recording_N_saves/` (mc0, mc1; never
committed): the load list and the default slot depend on them, and the player's
saves change as they play.

**Record from the start** (best for bugs and new routes; 2026-12-10): start the game
with `--record` (`"Eternal Poison Recomp.exe" --record`; the launcher passes it on;
or `EP_RECORD=1`; `tools/record.bat`, copied next to the exe, does it with a double click). Recording starts when the game first reads its pad (about 0.3 s
after start, before the logos), so nothing is missed and the replay starts the
same way. The file begins with a header line naming the settings the start
depends on, `# from start: skip_logos=1 lockstep=1`; a replay of it applies them
(`pad_script_header_int`, which beats game.ini; EP_SKIP_LOGOS still beats both).
Such a recording is made on the **lockstep clock** (docs/DETERMINISTIC_RUNS.md):
the game runs at normal speed, but its time moves only with its own work, so the
replay (also lockstep, at any speed) sees exactly what the player saw, presses
close together included (recording 14, made before, lost an Up in a battle menu).
F9 stops it as usual. An F9 recording started at the title instead can begin with
presses the replay places differently: recording_12 (2026-12-10) was started during
the logos with the logos shown, and its first presses landed elsewhere in a test
run that skipped them. `EP_RECORD=2` also records during a scripted run (tests of
the recorder only).

**Replay**: `EP_PAD_SCRIPT=recordings\recording_0.txt "Eternal Poison Recomp.exe"`. Use a **copy of the same
saves** the recording was made with (menus like the load list depend on them).
`tools/parallel_runs.py --script X.txt` does this by itself: without `--saves` it
copies `X_saves/` next to the script for each run (else `tests/saves`). To keep a
recording as a test, copy both: `recording_N.txt` -> `tests/scripts/name.txt`,
`recording_N_saves/` -> `tests/scripts/name_saves/`. Recordings from before
2026-12-08 18:30 have no saves copy: they were made with `tests/saves_ws`.
**How a recording ends** (2026-12-18): F9 or closing the game writes a last step
`+N:exit`, N the seconds between the last press and the end, so the replay closes the
game where the recording did (the thread states are logged first). A script with no
exit step (recordings made before) ends 10 s after its last step (and its hold), instead
of idling until the runner's time cap. `EP_FAST_FORWARD=1` runs it 2x.

**Settings a replay plays with** (2026-12-18): a recording's second header line,
`# settings: improved_menus=1`, names the settings that change the game's timing; a
replay sets them the same way. A script without it plays with `improved_menus` off (the
game's own menus, which every script made before the setting saw). `-e
EP_IMPROVED_MENUS=1` beats the header; a test of the feature puts `improved_menus=1` in
its header.

## 2. Script format

Steps separated by commas (line breaks ignored), each one button press:

| step | meaning |
| --- | --- |
| `34:start` | at 34 s of game time |
| `+2.5:cross` | 2.5 s after the previous step |
| `@bgm038.ag"+2:cross` | 2 s after the first log line containing `bgm038.ag"` once the previous step is done |
| `+1:down/0.85` | held 0.85 s (default 0.2); presses may overlap |
| `+1:shot` | a screenshot instead of a button |
| `+1:menu` | settings menu tour: each page as present_shot_10N.png, then cross remapped to RB (writes game.ini next to the exe), then keyboard navigation opens a Video dropdown (105) and the quit question (106), closed |
| `+3:exit` | end the program |

Lines starting with `#` are header lines (settings such as `skip_logos=0`, notes):
not steps.

Buttons: start select cross circle square triangle up down left right l1 r1 l2 r2 l3 r3.

Sticks: `+0.5:lstick=188;137` sets the left stick to x 188, y 137 (0-255, centre 128)
from then on (`rstick=` the right one); recordings write one whenever a stick moves
by more than about 8 or returns to the centre. For hand-written scripts, `lup ldown
lleft lright rup rdown rleft rright` push a stick fully for the hold time.

Other steps: `toggle` (the port's test switch: Eternal Poison's widescreen), `ff`
(fast forward on/off), `ram`, `gsdump`.
A recording looks like:

```
@title reached+4.86:start/0.18,
+0.85:up/0.17,
@bgm003.ag"+1.20:cross/0.15,
@BASLUS-21779"+0.70:up/0.15,
```

## 3. How it stays reliable

**The clock is game frames.** Script times are the game's display flips / 60
(counted where the game writes the displayed frame buffer register, so two frames
finished within one vblank count twice). Menus, dialogue and animations advance
per game frame, so a press lands at the same point at any emulation speed, during
host stalls, and with fast forward: replays can run at 8x. (Vblanks were used
before 2026-12-02; above ~2x the game falls behind them and presses arrive early.
`EP_SCRIPT_CLOCK=vblank` replays such old recordings.) For another game: count
the register writes that switch the displayed buffer (DISPFB1/2, whichever
circuit PMODE shows).


**When recording, leave time where timing matters** (owner, 2026-12-08): after a
load or a screen change, before and between walking presses, before the first press
in a menu. Walking is the most sensitive: a direction held for N frames moves the
character further when the game is behind. Until test runs are deterministic
(docs/DETERMINISTIC_RUNS.md) a margin is what keeps a route the same.

A replay never runs exactly like the recording: disc and memory card access, thread
scheduling and fast-forward change how long loading takes (in game frames too, when the game
keeps flipping during loads). A press timed from the
previous press can then land while the game is still loading and be ignored.
(Seen: Up + X in the save list came 0.7 s before the list was read; the game
ignored them and the replay stalled.)

So each press is timed from the **newest event** since the previous press, if there
was one. Events are log lines that name a file in quotes: music starts, file loads,
memory card file opens; plus `title reached`. The anchor is the file name plus the
closing quote, so `BASLUS-21779"` does not match `BASLUS-21779-09"`. The port logs
these lines anyway; the only addition for this was logging memory card opens.

On replay, a step anchored on an event waits for the first log line containing it
after the previous step. Because the replay can see that event a little *earlier*
than the recording did (before the previous press), the player keeps the last 64 log
lines and also accepts a match from up to 1 s before the previous press (but never
the line the previous step itself was anchored on).

Holds are recorded with their real length (holding a direction to scroll), and
steps are written to the file as soon as the buttons are released, so a crash or a
closed window keeps the recording up to that point.

**Every step is its own entry, written in the order it happened** (fixed 2026-12-07,
found with the owner's keyboard recordings): a press waits in a queue until its button
is released, and stick steps and F12 shots wait behind it. Before, the recorder kept
one record per button, so a button pressed again while its earlier press still waited
behind a longer hold overwrote that press (two identical lines, the replay went
elsewhere); a short press made during a long one was given the long one's length; and
shots were written ahead of presses still held. Times are written to the millisecond
and a step up to half a frame early counts as on time (frames are 16.7 ms; with 10 ms
rounding presses landed a frame off). `tests/pad_record_test.c` (CMake target
`pad_record_test`) records made-up input of all these kinds, replays it and compares
frame by frame: run it after changing the recorder.

**Sticks are recorded as positions** (2026-12-07): menus read the sticks too, and
walking around a town depends on how far the stick is pushed; a town route recorded
with buttons only (and then with directions pushed fully) walked elsewhere on replay.

## 4. Porting it to another game

1. Copy `pad_script.c/.h`. Dependencies: `ep_log(chan, fmt, ...)` and the hook
   `ep_log_hook(chan, line)` called for every log line, `host_seconds()` (the game
   clock), and a renderer that saves a screenshot when `g_shot_request` is set.
2. In the controller code, every frame (see `iop_pad.c` `pad_read_host`):
   ```c
   human = keyboard_and_controller();            /* PS2 bit order, pad_script.h */
   pad_record(human, sticks, host_seconds(), focused);   /* F9; sticks = lx, ly, rx, ry */
   buttons = human | pad_script_buttons(host_seconds());
   if (pad_script_sticks(st)) sticks = st;       /* the script's stick positions */
   ```
   and `pad_script_init()` once.
3. F12 (or whatever saves a screenshot) sets `g_record_shot = 1`.
4. Make sure the log names files in quotes when the game loads them (music,
   data files, save files): those are the anchors.
5. Optional: `pad_script_on_exit` (Eternal Poison logs all thread states).

## 5. Ideas

- A replay that compares its screenshots with the recording's (regression tests).
