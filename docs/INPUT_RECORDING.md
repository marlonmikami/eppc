# Pad scripts and input recording

Automated testing for a game port: the player records a route once (F9), and the
port replays it as often as needed: to reach a scene, reproduce a bug, measure
performance, or check that a fix did not break anything. Written for Eternal Poison,
made to be copied into other PS2 ports.

Files: `runtime/src/pad_script.c`, `runtime/src/pad_script.h` (self-contained).

## 1. Using it

**Record** (the player): start the game, press **F9** (best before the title appears),
play the route, press **F9** again (or close the window). The result is
`recording_N.txt` next to the exe. **F12** during a recording adds a screenshot step.
Fast forward during recording is fine: steps are timed in game time.

**Replay**: `EP_PAD_SCRIPT=recording_0.txt "Eternal Poison Recomp.exe"`. Use a **copy of the same
saves** the recording was made with (menus like the load list depend on them).
Add a last line `+2:exit` to close the game when the route is done (the thread
states are logged first), and `EP_FAST_FORWARD=1` to run it 2x.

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

Buttons: start select cross circle square triangle up down left right l1 r1 l2 r2 l3 r3.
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

## 4. Porting it to another game

1. Copy `pad_script.c/.h`. Dependencies: `ep_log(chan, fmt, ...)` and the hook
   `ep_log_hook(chan, line)` called for every log line, `host_seconds()` (the game
   clock), and a renderer that saves a screenshot when `g_shot_request` is set.
2. In the controller code, every frame (see `iop_pad.c` `pad_read_host`):
   ```c
   human = keyboard_and_controller();            /* PS2 bit order, pad_script.h */
   pad_record(human, host_seconds(), focused);   /* F9 */
   buttons = human | pad_script_buttons(host_seconds());
   ```
   and `pad_script_init()` once.
3. F12 (or whatever saves a screenshot) sets `g_record_shot = 1`.
4. Make sure the log names files in quotes when the game loads them (music,
   data files, save files): those are the anchors.
5. Optional: `pad_script_on_exit` (Eternal Poison logs all thread states).

## 5. Ideas

- A replay that compares its screenshots with the recording's (regression tests).
- Recording analog sticks (only buttons now; this game uses the D-pad).
