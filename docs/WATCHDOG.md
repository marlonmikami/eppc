# Watchdog and flight recorder

Notices that a run is stuck, writes a report of why, and ends the run with an
exit code per verdict. Made for test runs (scripted, parallel); a player
version that writes a bug report without exiting is planned (STATUS).

Files: `runtime/src/watchdog.c/.h`. Game-neutral: it reads a few counters the
port provides (display flips, vblanks, runaway VU1 programs, the pad script's
progress) and a heartbeat from the emulated hardware's update loop.

## When it is on

On by default in scripted runs (`EP_PAD_SCRIPT`); `EP_WATCHDOG=1` / `0` forces
it on / off. With it on, Windows error dialogs are suppressed (a crash ends
the run instead of waiting on screen).

## Verdicts

A thread of its own samples the counters once per real second, so it works
even when the game's thread is frozen.

| verdict | exit code | rule (default threshold, env to change it) |
| --- | --- | --- |
| `HOST_HUNG` | 20 | the EE thread has not run the hardware update for 10 real s (`EP_WATCHDOG_HOST`): host deadlock or endless loop |
| `NO_FRAMES` | 21 | vblanks go on but the game has not switched its display buffer for 10 game s (`EP_WATCHDOG_NOFRAMES`): what "game 0 fps" in the title bar shows |
| `SCRIPT_STALLED` | 22 | an anchored script step (`@event+...`) has waited 60 s on the script's clock for its event (`EP_WATCHDOG_SCRIPT`) |
| `GFX_ERRORS` | 23 | a VU1 program ran into the step limit (corrupt VU1 input or state); `EP_WATCHDOG_GFX=0` ignores it |

Not detected: a picture that is wrong but still changing (needs reference
images); a game legitimately waiting for input with no script running.

## The report

`watchdog_report.txt` in the run's folder (current directory):

1. the verdict and the reason, game time, vblank / flip / runaway counts;
2. the game threads: state, what each waits on, semaphores, interrupt
   handlers (`kernel_dump_threads`; written by the EE thread, which is alive
   for every verdict except HOST_HUNG);
3. HOST_HUNG only: the host threads' call stacks (exe addresses, innermost
   first; look them up with llvm-nm or tools/profres.py);
4. the flight recorder.

Beside it, `watchdog_shot.png`: the picture on screen when the run was stopped
(every verdict except HOST_HUNG), so a script that went off course shows which
menu it is in.

The game's log gets one line naming the verdict. Crashes (the crash handler)
also write a report with the flight recorder.

## Flight recorder

The last 65536 events (~45 game s of a 3D scene, ~9 MB), kept in memory while the watchdog is on: every log line,
plus events too frequent for the log: kernel calls (number, a0, guest thread),
interrupt and DMA handlers run, DMA kicks (VIF1, GIF), GS SIGNAL/FINISH/LABEL,
display flips, vblanks. Each with its game time and whether the EE thread or
another (the graphics feed thread) recorded it. Cost: one formatted entry per
event, only when on.

## Comparing a good run with a stuck one

`EP_WATCHDOG_DUMP="<log text>+<s>"`: s game seconds after the first log line
containing the text, the events since that line go to `watchdog_dump.txt` and
the run goes on. Run it in both modes and compare the summaries (what each did
from the same moment). The recorder also keeps the game's hardware register
reads (consecutive reads of one address folded into one entry with a count).

## With the parallel runner

`tools/parallel_runs.py` maps the exit codes to verdicts, prints the report's
reason under the run, and keeps `watchdog_report.txt` and `watchdog_shot.png`
with the run's log. Its "reached" check ignores the watchdog's and the script's
own lines (they quote the goal text while still waiting for it).

## Porting it

Provide the counters (flips, vblanks, an error counter), the heartbeat in the
emulated hardware's update loop, a thread dump function, and `wd_event` calls
at the interesting points (kernel calls, interrupts, DMA kicks); `wd_text` from
the log function.
