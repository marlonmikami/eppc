# Test scripts

Automated runs drive the game with `EP_PAD_SCRIPT` (runtime/src/iop_pad.c).
Steps run one after the other, each pressing a button for 0.2 s:

| step | meaning |
| --- | --- |
| `34:start` | at 34 s of game time |
| `+2.5:cross` | 2.5 s after the previous step |
| `@bgm038+2:cross` | 2 s after the first log line containing `bgm038` that appears once the previous step is done |
| `+1:shot` | a screenshot (`shot_N.png`, plus both frame buffers) instead of a button |
| `+1:down/0.85` | hold the button 0.85 s (default 0.2); presses may overlap |

`EP_PAD_SCRIPT` is the script or the name of a file holding it (line breaks ignored).

## Recording the player (F9)

Full description, the reliability rules and how to reuse it: docs/INPUT_RECORDING.md.

F9 in the game window starts recording into `recording_N.txt` (next to the exe), F9 again
stops (closing the window also keeps everything: each step is written when its buttons are
released). Each press is written relative to the previous one, or to the newest anchor since
then (any log line naming a file in quotes: music, file loads, memory card files; and
`title reached`), with its real hold time; F12 during a recording adds a `shot` step. Replay with `EP_PAD_SCRIPT=recording_N.txt`
**on a copy of the same saves** (the load list preselects the newest save). Best: press F9
before the title appears, so the first step anchors on `title reached`.

Buttons: start select cross circle square triangle up down left right l1 r1
l2 r2, and `shot`. Event anchors are any text the log prints: file loads
(`load "/status/title_1.tm2"`), music (`BGM "/sound/BGM/bgm038.ag"`), voices,
`title reached` (end of the fast boot), etc. Anchoring on events keeps scripts
working when timings change (fast boot speed, loading times).

Scripted runs open their window minimised and without taking the focus
(keys typed elsewhere stay there; the run ignores the keyboard anyway);
`EP_SHOW_WINDOW=1` shows it normally.

Other helpers: `EP_FAST_FORWARD=1` (start with fast forward on at the ini's
speed) or `EP_FAST_FORWARD=N` (N x, tests only); the script step `+0:ff` toggles
it (e.g. drop to normal speed before the part being measured). Script time is
**game frames** (display flips / 60) since 2026-12-02, so replays work at any
speed: the owner's route took 70 s at 1x, 26 s at 4x, 18 s at 8x. (With the old
vblank clock, 3x got stuck in the battle-start dialogue and 8x reopened Options:
menus and dialogue advance per game frame, and above ~2x the game falls behind
the vblanks.) Recordings made before then were timed in vblanks: replay them
with `EP_SCRIPT_CLOCK=vblank` (or at 1x).
`EP_EXIT_AFTER=<game s>` (also logs every thread's state at
exit), `EP_SHOT="t1,t2"` (screenshots at game times), `EP_FPS=1`, F12 in the
window (RAM, screenshot and thread states into game.log).

## Scenes (anchor -> what it means)

| anchor | scene |
| --- | --- |
| `title_002.upm` | title screen loaded ("Press START" accepts input ~1 s later) |
| `bgm031` | title music |
| `bgm096` | preparation menu after loading the save |
| `bgm038` | first battle (dialogue, then the MOVE phase ~20 s later) |
| `/movie/` | a movie's video starts loading |
| `s04.ag` | the opening movie's sound starts (New Game) |

## Reference routes (owner's recordings)

| file | route | notes |
| --- | --- | --- |
| `dist/recording_2.txt` | title -> options (battle animations ON) -> load -> first battle -> move -> attack (skill) into the 3D view | game-frame clock; 8x reaches the attack in ~21 s; append `+0:ff,` before screenshots |
| `dist/recording_1.txt`, `recording_0.txt` | the same route, older | vblank clock: `EP_SCRIPT_CLOCK=vblank` |

Always replay on a copy of the saves the recording was made with (`dist/saves`).

## Scripts

Load the save (`saves/mc0/BASLUS-21779`) and reach the first battle's MOVE
phase (title -> Load Game -> slot -> preparation menu -> START -> dialogue):

```
@title_002.upm+3:start,+7:cross,+6:cross,@bgm096+14:up,+1.5:cross,+1.5:left,+1:cross,@bgm038+11:cross,+2:cross,+2:cross,+2:cross,+2:cross,+2:cross,+2:cross,+2:cross,+2:cross,+2:cross,+2:cross,+3:shot
```

Then, in the MOVE phase, select Attack with Ranunculus (range shown):

```
...,+1:down,+1:cross,+2:cross,+2:down,+1:cross,+2:cross,+1.5:shot
```

New Game (title -> up to New Game -> confirm; the opening movie, ~2 min, then Character Select):

```
@title_002.upm+3:start,+4:up,+1.5:cross,@s04.ag+10:shot,+112:shot
```
