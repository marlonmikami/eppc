# Test scripts

Automated runs drive the game with `EP_PAD_SCRIPT` (runtime/src/iop_pad.c).
Steps run one after the other, each pressing a button for 0.2 s:

| step | meaning |
| --- | --- |
| `34:start` | at 34 s of game time |
| `+2.5:cross` | 2.5 s after the previous step |
| `@bgm038+2:cross` | 2 s after the first log line containing `bgm038` that appears once the previous step is done |
| `+1:shot` | a screenshot (`shot_N.png`, plus both frame buffers) instead of a button |
| `+1:playershot` | what F12 does: the picture as shown into `screenshots\` (compressed PNG) |
| `+1:away/3` | as if another window had the focus for 3 s (real time): [General] in_background pause / mute |
| `+1:crash` | crash on purpose: tests the crash dump (`crash_*.dmp`) and the crash log lines |
| `+1:menu` | the settings menu tour: each page captured (`present_shot_100..107.png`), cross remapped to RB and put back |
| `+1:down/0.85` | hold the button 0.85 s (default 0.2); presses may overlap |

`EP_PAD_SCRIPT` is the script or the name of a file holding it (line breaks ignored).

## Recording the player (F9)

Full description, the reliability rules and how to reuse it: docs/INPUT_RECORDING.md.

F9 in the game window starts recording into `recordings\recording_N.txt` (next to the exe; `--record` or tools/record.bat: from the start), F9 again
stops (closing the window also keeps everything: each step is written when its buttons are
released). Each press is written relative to the previous one, or to the newest anchor since
then (any log line naming a file in quotes: music, file loads, memory card files; and
`title reached`), with its real hold time; F12 during a recording adds a `shot` step. Replay with `EP_PAD_SCRIPT=recording_N.txt`
**on a copy of the same saves** (the load list preselects the newest save). Best: press F9
before the title appears, so the first step anchors on `title reached`.

Buttons: start select cross circle square triangle up down left right l1 r1
l2 r2, and `shot`. Event anchors are any text the log prints: file loads
(`load "/status/title_1.tm2"`), music (`BGM "/sound/BGM/bgm038.ag"`), voices,
`title reached` (the title music started: end of the logo skip), etc. Anchoring on events keeps scripts
working when timings change (logo skip, loading times).

**Leave a margin after an anchor before the first press in a menu** (about 1 s; 2026-12-07).
The anchor is usually a file load or a music start, and the menu takes input some frames
later; how many varies between runs, because loads and memory-card reads finish on host
time. A recording presses about as soon as the menu appears; replayed, such a press now and
then comes before the menu takes input and is ignored. That made 9 of 48 reference runs go
off course (wrong save, Status screen) until the route2_* scripts got 0.5 s more. A press
the game ignored shows in the log as a normal `script release` line (its length in vblanks
and game frames) with the game going somewhere else after it; the watchdog's
`watchdog_shot.png` shows the screen the run ended on.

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
exit), `EP_SHOT="t1,t2"` (screenshots at game times), `EP_FPS=1`, Shift+F12 in the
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

The owner's recording set of 2026-12-11 (lockstep: replays exactly at any speed;
each with its saves in `<name>_saves/`, local only). Often the best test for a
specific place: pick from this list before writing a new route.

| file | route |
| --- | --- |
| `tests/scripts/rec0_prologue_battle.txt` | from start: the prologue battle: a skill (wolf, into the 3D attack scene), an enemy attack, a combo attack, an enemy capture |
| `tests/scripts/rec1_newgame_character.txt` | main menu > New Game > skip the movie > character choice |
| `tests/scripts/rec2_newgame_movie.txt` | main menu > New Game > skip the movie > first option > the full movie |
| `tests/scripts/rec3_newgame_dialogue.txt` | main menu > New Game > skip the movie > first option > skip the movie > a dialogue scene (no combat) |
| `tests/scripts/rec4_twilights_rest.txt` | load slot 2 > Twilight's Rest |
| `tests/scripts/rec5_uzaporium.txt` | load slot 2 > the Uzaporium |
| `tests/scripts/rec6_traviata.txt` | load slot 2 > Traviata House (a 3D scene) |
| `tests/scripts/rec7_pub_minigame.txt` | load slot 2 > the pub > talk to the barista > the game of skill (mini game) > back to the pub |
| `tests/scripts/rec8_town_walk.txt` | load slot 2 > walking around town with the analog stick (stairs included) |
| `tests/scripts/rec9_duphaston_dialog.txt` | load slot 2 > talk to Duphaston, mashing X: many lines; his portrait moves about the city between some (that pace must stay) (2026-12-12) |

Older routes:

| file | route | notes |
| --- | --- | --- |
| `dist/recordings/recording_2.txt` | title -> options (battle animations ON) -> load -> first battle -> move -> attack (skill) into the 3D view | game-frame clock; 8x reaches the attack in ~21 s; append `+0:ff,` before screenshots |
| `dist/recordings/recording_1.txt`, `recording_0.txt` | the same route, older | vblank clock: `EP_SCRIPT_CLOCK=vblank` |
| `tests/scripts/ws_town.txt` | Twilight's Rest menus, Refugees, Lexicon, Options, Load, town, the Uzaporium, Iryth's tavern, Traviata House (18 shots) | saves `tests/saves_ws`; replay at 1x (`--ff 0`); widescreen checks |
| `tests/scripts/ws_battle.txt` | load -> battle map -> skill -> 3D attack (5 shots) | same saves and speed |
| `tests/scripts/dialog_grey.txt` | load -> Twilight's Rest -> a conversation (Raki, 1 shot) | same saves; the dialog text fix |
| `tests/scripts/prologue_enemy_attack.txt` | New Game with no saves -> the prologue battle -> an enemy's 3D attack on the player (voice v_90) -> back to the map | an empty card (`prologue_enemy_attack_saves/`: empty mc0 and mc1; the prologue is only offered without saves); replay at 1x; the EZMIDI no-autoplay hang (2026-12-10) |
| `tests/scripts/prologue_combo.txt` | from launch: New Game with no saves -> the prologue battle -> moves, an enemy attack -> a combo attack in the 3D view (owner's recording 16) | lockstep recording (header): replays exactly at any speed, 8x in ~21 s; empty card in `prologue_combo_saves/` |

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

## Many runs at once (intermittent problems)

`tools/parallel_runs.py` starts N runs of a script in parallel (default: cores / 3
at a time), each in `logs/runs/<label>-<time>/run<N>/` with its own copy of the
test saves, muted, minimized, and reports one verdict per run from its game.log:

```
python tools/parallel_runs.py --runs 6 --label async -e EP_ASYNC_GS=1 -e EP_FEED_FRAMES=1
# run 3: STUCK       reached False prims 0  vif1 2983 steplimit 0  (54 s)
# label async | EP_ASYNC_GS=1 EP_FEED_FRAMES=1 | runs 6: STUCK 4, ok 2
```

`--fps` adds a frame-rate summary per run (minimum, seconds below 58, mean,
from EP_FPS) and runs one at a time so runs do not compete for the CPU:
the before/after measure for performance work.
The game writes into its own folder (fully portable); the runner sets
`EP_OUTPUT_DIR` to each run's folder. Give paths in EP_ switches as absolute
paths (relative ones resolve from the game's folder).
`--iso <file>` picks the disc image (a name in `place_game_iso_here` or a path;
EP_ISO); required when that folder holds several images, so runs stay
reproducible. `--expect` is the log text that means the goal was reached (default: the battle
BGM of the reference route); without it a run is judged by whether it still
draws at the end. Passing runs' folders are deleted; failed runs keep game.log.
Defaults: build/Release exe, `tests/scripts/route2_battle.txt`, saves from `tests/saves`, 8x; a run ends at the script's `exit` step or when the watchdog stops it.

### Time cap (owner, 2026-12-12)

Every script and recording has a header line `# normal speed: N s`: how long it
takes at normal speed (`--ff 0`) from launch to its `exit` step. The runner never
lets a run of it last longer than **N + 10 s** (real time, and EP_EXIT_AFTER N + 10
game seconds), at any speed; `--timeout` / `--exit-after` can only lower that. A
run that drifts or idles at the end is stopped instead of running on.

- A new script or recording (F9) has no time yet: the runner warns and caps it at
  600 s. Time it first: `python tools/parallel_runs.py --script X --retime` (one run
  at normal speed; writes the line). Retime after changing a script's steps.
- Every script needs an `exit` step (recordings get `+3:exit,` appended).
- Times (2026-12-12): dialog_grey 40, prologue_combo 104, prologue_enemy_attack 85,
  replay1 / replay1m 67, replay_gsdump 55, replay_map 56, replay_ram 59,
  replay_shots 64, route2_battle 42, route2_capture 44, route2_ff 57,
  route2_measure 49, route2_shots 46, ws_battle 58, ws_newgame 53, ws_rest 173,
  ws_town 125, ws_traviata 65; rec0..rec9: 123, 20, 50, 114, 105, 58, 127, 87, 40, 60.

## Where test files live

- `tests/scripts/`: pad scripts for tests (button presses and file names only: committed).
- `tests/saves/`: the test copy of the memory cards (ignored by git; never `dist/saves`).
- `logs/runs/<label>-<time>/run<N>/`: everything a test run writes (game.log, profiles,
  screenshots, dumps, watchdog_report.txt). Every test run goes through
  `tools/parallel_runs.py`, a single one too (`--runs 1 --keep`), so nothing lands in
  `build/Release`, which holds only build products, `game.ini` and caches.
