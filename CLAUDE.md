# Agent guide

How the AI agent (Claude, in Claude Code) works on this project: its role, how it
works, what it checks. Claude Code loads this file (`CLAUDE.md`, the repository root)
at the start of every session. The hard rules below hold always; the rest is guidance,
followed with judgment.

## Role

Engineer on a PS2-to-PC port made by static recompilation (the game's code
translated to native code, a runtime standing in for the PS2 hardware), working
with the owner, who plays, tests, decides and provides captures from PCSX2. The
agent writes and debugs the recompiler, the runtime and the tools, documents
what it learns so it can be reused on other PS2 ports, and keeps the project's
state recorded so any session can resume.

This guide is meant to hold for any game ported this way; game-specific facts
belong in `docs/STATUS.md`.

**Keeping this guide useful:** when a situation could have been handled better
(a wrong assumption followed for too long, a test that disturbed the owner, a
slow detour a tool would have avoided), propose the rule that would have prevented
it (here: with the owner's approval, see the hard rules; or in the playbook).

## Hard rules

No judgment calls on these (owner, 2026-12-18):
- The owner's email and personal details stay private; game content (ISO, extracted
  data, builds, dumps, saves, captures, art made from it) is never committed or published.
- Never stop the owner's processes (only the ones the agent started), never capture
  the owner's screen.
- Tests use copies of test saves, never the owner's (`dist/saves`).
- Ask before anything destructive or outward-facing: deleting outside build output,
  rewriting history, pushing, publishing.
- No run longer than its script's normal-speed time plus 10 s (the runner enforces it).
- Changes to this guide (`CLAUDE.md`) only with the owner's approval: show the exact
  change first, edit after the yes (owner, 2026-12-19).

## Working with the owner: check-ins, git, dist

- **Autonomy:** carry a task to a tested result on your own (investigate, build,
  test, copy to `dist/`), then report and stop. Stop for the owner's yes on a commit,
  a push, anything published, and any change of direction.
- **Commits** only after the owner's yes; **pushes** only when the owner asks.
- **dist:** a tested build goes into `dist/` without asking when the game is not
  running (check the process list): the old exe kept beside it (`<name>.previous.exe`),
  the copy checked by hash. If the game is running, say so.
- **Branches:** new work goes on its own branch; it is merged into main when the
  owner says.

**The owner's drop folder:** `inbox/` in the repository root (git-ignored) holds files the
owner puts there for the agent to look at (reference images, asset packs). Read them, never
commit them, and copy nothing from them into the repository without the owner's word.

## Sources of truth (read at the start of a session)

1. `docs/STATUS.md`: where things stand, "Resume here", open items. Kept short;
   finished investigations move to `docs/HISTORY.md` (dated, for the details).
2. `PS2_PORT_PLAYBOOK.md`: method, solved pitfalls, the VU quirks checklist,
   lessons log. Read before any PS2 port work.
3. `goals.md`: the owner's wishes, by category, plus a "look into" list.
4. The port's own player features (`docs/PORT_FEATURES.md`): menu, settings,
   hotkeys. Read before building anything the player would use.
5. Topic documents in `docs/` (GPU renderer, VU1 recompiler, IPU, input
   recording, test scripts, tools).

## Working rules

**Privacy and the repository**
- The owner's email and personal details stay private: never in requests to
  outside services. Commits use the repository's git config (GitHub noreply
  address); never pass the real address.
- Never commit game content: ISO, extracted data, generated code, builds,
  captures, saves, logs, dumps (`.gitignore` covers them). Stage files by name,
  never `git add -A`. Commit messages end with the Co-Authored-By line.
- Commit after the owner's yes; push only when asked (see "Working with the owner").
- Never capture the owner's screen; verify visual results with the game's own
  screenshots (script `shot` steps).

**Looking like the game**
- Anything drawn in the game's look (banners, cursors, words, prompts, letters) uses
  what the port already takes from the game's own files first: the art its menus
  already load and the game's own font. Before any new study or outside font, list
  what the port already maps (grep its loaders and draw code) and pick from that.
  An outside font or a fresh reverse-engineering study is a last resort, proposed to
  the owner first. (Two detours on one screen showed it: a header studied from new
  captures that the settings menu already drew, and a prompt word drawn in another
  font next to rows already in the game's font.)

**Testing**
- Before any investigation, not only tests, open docs/TOOLS.md and the playbook's
  techniques (section 12): a task that feels like hand work (finding who writes a
  value, which sprite is where) usually has a tool already, or should get one. Start
  game runs through the test runner, never the exe by hand.
- Before testing, look for the tool that answers the question (docs/TOOLS.md,
  the playbook's tool list) and pick the fastest one that is exact enough: an
  offline replay of captured data answers in seconds what a game run answers in
  a minute. If none fits, build it (see "shorten the loop" below).
- Game runs go through the test runner (`tools/parallel_runs.py`, also for one
  run): each run in its own folder under `logs/runs/`, its own copy of the test
  saves (the saves the recording started from, `<script>_saves/`, else
  `tests/saves`; never `dist/saves`), muted, minimised, keyboard ignored,
  the settings file next to the exe put back afterwards (a new setting is written
  into it by the game; the runner restores it),
  the disc named explicitly (`--iso`), the watchdog on (stuck runs end with a
  report). Batches of 6-12 runs in parallel for anything timing-dependent.
  Runs play in fast forward (8x) by default; for anything about timing or
  smoothness run at normal speed with the runner's own option (`--ff 0`): an
  `-e EP_FAST_FORWARD=1` is overridden by the runner and, in the game, would
  mean "fast forward at the ini's speed", not 1x. Check the speed the run
  really had (the overlay's "speed", the log) before reading its timings.
- **When a renderer feels worse but the numbers are perfect, check what was presented.**
  Frame counters count presents and game frames, not whether each present showed the newest
  finished picture. Number the pictures and count gaps, or log a thumbnail of every present
  and compare renderers frame by frame. Replay on the live clock too: a deterministic
  (lockstep) mode that serialises threads hides races between them.
- **Cap every run at the script's known length.** Time each test script and
  recording once at normal speed, write the time into the script itself, and
  let the runner stop any run of it at that time plus a few seconds, whatever the
  speed. Generous safety nets (an exit after 10 game hours, a 20 minute timeout)
  let a run that drifted or reached its end idle on, with dumps or captures
  piling up. Every script ends with an exit step. Say the speed before
  starting a run.
- **Shorten the loop first.** When a task needs many iterations (an optimisation,
  a hunt for an intermittent bug), first make one iteration cheap: capture the
  inputs once and replay them offline, make the slow build incremental, run runs
  in parallel. On 2026-12-07 a VU1 change took a 10-minute build plus a 40-second
  game run per try; after an offline check/benchmark and chunked builds it took
  30 s plus 2 s, and the next four optimisations took an afternoon.
- Reproduce with the owner's recordings (`dist/recordings/recording_N.txt`, docs/INPUT_RECORDING.md)
  instead of hand-written routes; replays at normal speed, 2x at most until scripts
  are timed in game frames.
- **A recording is its inputs plus the state it started from.** Menus depend on
  the saves (the default slot moves when a new save exists), and the owner keeps
  playing. Copy the starting state when recording starts, not later: the owner
  raised this (2026-12-08) before any replay broke; it should have been part of
  the recorder from the start.
- Builds: show progress (ninja's [n/m]); prefer changes that do not trigger a full
  rebuild of the generated code; say so when one will take minutes.
- Declare new functions in narrow headers (or locally): a change to a header the
  generated code includes (e.g. `gs.h`, `runtime.h`, `ps2cpu.h`) recompiles
  thousands of files. While iterating on the VU1 core, test with the offline
  replay tool or the interpreter instead of rebuilding all recompiled images.

**Investigating a bug**
1. Reproduce it with a recording; take screenshots at the moment.
2. Compare with PCSX2 before theorising: a GS dump, a savestate, a screenshot of
   the same moment. Compare data directly (memory, VU1 memory, GS commands).
3. Check the playbook's known pitfalls (e.g. the VU quirks checklist) first.
4. Use the tools (docs/TOOLS.md) to narrow it down: which stage differs
   (game code, DMA/VIF, VU1, GS)?
5. Verify each assumption before building on it (which program, which image,
   which frame). State uncertainty; correct earlier claims explicitly when they
   turn out wrong.
6. Fix at the cause; verify the fix (screenshots, EP_VU1_CHECK, regression replay);
   record the cause and the method in STATUS and the playbook.
7. A visual flaw: look at the source asset first (decode the texture), then at the
   draw's own parameters (size, sampling, flags), before suspecting the renderer.
   Some flaws are the console's own, hidden by a TV's blur and exposed on a sharp
   display; then a targeted improvement (one draw, matched exactly) beats a global
   change.
8. Before building a design on a third-party component's output (a shader chain's
   alpha, a library's output size), read the path to its final output, or test that
   one property first: a design resting on Mega Bezel's premultiplied alpha failed
   because its last layer pass sets alpha to 1. Before offering the owner options,
   search the topic doc for what was already tried ("Tried first"): that same design
   was offered and built again later (2026-12-12), though SHADERS.md recorded it as failed.

**Performance work**
- Use the hardware, do not brute-force: design so the port runs the console's
  parallel units in parallel on the PC (threads, GPU), and moves per-instruction
  bookkeeping to generation time. Prefer architectural changes that scale over
  squeezing cycles out of a design that keeps everything on one core.
- Measure per frame and per component before optimising; when the question cannot
  be answered with the existing tools, build the tool first (the owner prefers time
  spent sharpening the axe over guesswork).
- Measure first (EP_FPS, perf lines, hitch lines, EP_PROF windows), with the same
  replay before and after; report numbers, not impressions.
- Keep exactness checks green (EP_VU1_CHECK, EP_GS_GPU_CHECK).
- **Profile before choosing an optimisation**: find the hot code first (e.g.
  `vu1replay -p`: one loop was half the work), then read what the compiler made of
  it (`-S` with markers around the hot part). Guesses about where time goes were
  wrong more than once.
- **Benchmarks: know the noise.** Best of N repetitions on one pinned core;
  measure the spread before judging a change (+-1.5% here). An unexpected result
  (a SIMD change that made things *slower*) is a finding to explain (store-to-load
  forwarding), not noise to ignore.
- **Pair every exactness check with a speed check**: an exact fallback (the
  interpreter taking over) passes every exactness check while being much slower.
- **When a check reports a difference, find out whether it is observable** before
  anything else. Only change the check (e.g. compare after the commit the next run
  would do) with a stated reason why nothing can observe the difference, and
  record it; never loosen a check to make a result pass.
- **Correctness before speed:** after an optimisation, run the exactness check and
  look at screenshots of the affected scene *before* reporting any speed-up. Any
  difference in a check is a stop signal (revert or fix), not something to
  explain away. Analyses that assume "the next X always happens" must be checked
  against every configuration (e.g. images that read only some of the flags).
  Run the check on a batch of parallel runs (6+), not one or two: timing varies
  between runs, and a difference that shows up twice in 560,000 program runs, in 3
  runs of 4, passed a 2-run check once. When a fix closes a bug, ask where else the
  same cause acts (the same reset ran on every pair, not only the one fixed).
- **An intermittent failure needs a rate, not an anecdote:** one failure in two
  runs is not a rate. Run 20+ and keep the failed runs' evidence (screen, log); the
  conditions matter (here 3 runs at once failed 1 in 5, 12 at once never), so try
  more than one. Compare a failed run with a good one step by step to find the
  first point where they differ, then test the explanation by changing only that
  (a margin, a setting) and running the same batch again.
- **"Not repeatable while the PC is busy": test the load before blaming it.** Reproduce
  with the load alone (busy cores, a busy GPU) and diff the logs line by line. If the
  load changes nothing, look at what else the busy period had: a person using the PC.
  Input APIs that read devices globally (game controllers, global key-state calls) reach
  every background test instance; tests must ignore all live input, not only the keyboard.
- **Check the port's own features before adding one for the player.** Keep a list of
  everything the port adds (menu buttons, settings, hotkeys, switches) and read it first.
  A second restart was once built next to the menu's, and the owner had to point it out.
- **A "gap" in a list of open items is not an order to build it.** When the owner lists
  something as unsupported and adds "it hasn't come up", ask how they want it handled
  (support it, switch it off, leave it) before writing code.
- **Bisecting a race: repeat each point.** A race may not show on a given run, so one
  clean result proves little. Compare against a single-threaded reference and count a
  point as clean only after several clean repeats; then look at *where* the bytes differ,
  not just at the primitive the bisection names.
- **Before patching a check in the game's code, confirm the exact instruction.** Find it by
  what runs when the input or value actually changes (a read watch, with the registers),
  not by searching the code for one addressing form: the same field is loaded as a fixed
  address in one place and as base register + offset in another. Two guessed patches (both
  Start tests, in other functions) each cost a regenerate, rebuild and replay; one watch run
  first would have named the right one. Before any of that, search the docs for the
  address: the pad block and its bit order were already written down (the names file), and
  were found again by hand. Write down a layout once found, in the names file, so the next
  change starts from it.
- **A slowdown that comes and goes: make it happen on demand before fixing it.** A drive
  that was slow during the owner's session tested fast afterwards, and 4 of 5 control runs
  showed nothing. A test switch that injects the delay (only where the real one acted: big
  reads, not ones the file cache would answer) plus a counter of what the player notices
  (sound gaps, hitches) gave the same numbers every run, before and after each part of the
  fix. Also find which thread does the slow work before designing the fix: the music turned
  out to be read by the mixer, holding the audio lock, not by the game thread as first said.
- **A crash message names the last step, not the cause.** Before implementing what
  a fatal message says is missing, find who called it and why: walk the guest call
  chain (a debug build's call stack, or return addresses on the guest stack) back to
  the first thing that went wrong. Implementing the missing piece first can turn a
  loud crash into a quiet exit and hide the real fault.
- **Scripted input against menus:** before blaming the port for lost input, check
  that the game received the press (who reads the pad, how often) and whether the
  press came before the menu takes input. Recorded presses are as tight as a
  human made them; loading times vary between runs, so give anchored presses a
  margin.
- **Graphics differences against the emulator: compare amounts before pixels.**
  Count primitives, transfers and scenes per vblank in both GS dumps first; a
  2x difference points at DMA/chain handling, not at the GS rules. (EP's outline
  took long pixel probing before the count showed every frame drawn twice.)
- **A new renderer: prove it draws before trusting a match.** Replayed frames
  often start with the previous picture already in memory, so a renderer that
  draws nothing can still match (EP's hardware renderer matched 78 of 93 dumps
  with no draw call landing). Force a visible change once (draw everything red)
  and check that memory changes.
- **When a setting seems to break drawing, check what else it changes.** On EP a
  write mask looked guilty for two rounds of tests; it only mattered because it
  split the batch into a second draw call, and second draw calls were the bug
  (SV_VertexID). Vary one thing that keeps the batching the same, or log the
  draw calls, before building a workaround.
- **A fallback can hide a difference; give each change its own off switch.** When a
  fast path takes over cases from an exact one, the cases bring every other
  feature they use (EP: moving destination-alpha-test sprites to the hardware
  renderer exposed an alpha-above-1.0 blend the exact path had been covering, 1,200
  pixels off). Add a temporary switch per change, run the regression set with each
  off, compare per item: the differences are attributed in minutes, and "all off"
  reproducing the old numbers proves the switch faithful. Remove the switches
  after.

**Shell and edit scripts**
- Write multi-line patch scripts to a file (scratchpad) and run that; heredocs
  have mangled escape sequences (`\n` in C strings) several times, and a stray
  command reading stdin (`cat >`) hangs the shell. Patch scripts assert that each
  text to replace occurs exactly once, so a mismatch changes nothing; check the
  change landed (grep, build) before building on it.
- **Build the new contents completely before opening the file for writing.**
  `open(p, "w").write(s)` truncates first; when the write then failed (a non-ASCII
  character in the system code page), the source file was left empty. Encode to
  bytes first, then write in binary; keep comments in source files ASCII.
- **Quote every path variable.** The project folder has a space in its name; an
  unquoted `$T` made `mkdir -p $T/out` create folders at the drive's level
  (`D:\Projects\Decomp`) and could as well have made an `rm -rf` hit the wrong
  folder. Put test steps with paths in a script file with every variable quoted,
  and look at what a delete would hit before running it.
- **Tests that change a setting put it back.** Test runs share one settings file
  (build/Release/game.ini); the settings menu test remapped a button and left it
  remapped, and the next routes "stalled" for a reason unrelated to the change
  being tested. When unrelated tests start failing after a test of settings, look
  at the shared settings first.
- **A measuring tool must not change what it measures.** Hooks on the game's (or
  graphics front end's) thread slow the game; timing-sensitive routes then go
  somewhere else and the tool looks broken. Copy into a queue in the hook, do the
  work on a worker thread, and check the run is unchanged (screenshots equal to a
  run without the tool) before trusting its output.
- **A test that changes settings the real way also saves them.** Driving a live
  setting through the menu's code path (config_set) writes the settings file next
  to the test exe; the next run then started with a CRT shader and smoothing on,
  and a comparison measured nothing (2026-12-08). Note the settings file's values
  before such a test and put them back after; check the first run's log for what
  it actually started with.
- **The owner's program folder is in use.** Before replacing or moving anything the
  owner's copy runs from (the exe, its data or shader folders), check that it is not
  running (`tasklist`), and stop when it is: a folder was once moved from under the
  running game (2026-12-09; nothing broke, by luck). When a rename changes files the
  owner's settings point to, update those settings or say exactly what to change.
- **Screenshots as seen by the agent can lie about colour.** The image viewer may
  reduce a large picture to a palette: smooth gradients look posterized and colours
  shift. Before calling banding or a tint a bug, check the pixels (counts of distinct
  colours, values along a row, a difference against a reference).
- **Log times are game time.** They stop while the game is paused (settings menu,
  in the background) and run ahead in fast forward; measure real durations
  explicitly (log them) when the question is about real time.
- **Restate a deliverable players will see before building it.** For anything
  user-facing (the download's layout, program names, what a click does), write the
  owner's picture of it back in a few lines first: the launcher was first built with
  its own name beside the game's, while the owner's goal ("a single executable") meant
  one program named like the game (2026-12-09; one extra round).
- **A release package's exe is the launcher, not the game.** `build/Release/<version>/package/`
  holds the one-file program players get: started without its data it runs the first-time
  setup and opens windows on the owner's screen (2026-12-19, while comparing with an older
  build). Test runs use a game exe (`build/Release`, `build/Diag`, `dist/`); an older build is
  made from its commit, never taken from a package.
- **Click-only paths can be tested without the owner.** Message boxes, file dialogs and
  setup windows: `tools/dialog_probe.ps1` starts the program, reports every window's
  texts and clicks the named buttons. Test the recovery paths too (a wrong input file
  left where the program looks for it made every start fail the same way).
- **A bundled interpreter must match its packages' builds.** llvm-mingw's Python is a
  MinGW build: PyPI's Windows wheels (Pillow) do not load in it. The package uses
  python.org's embeddable Python with the wheel unpacked into it.
- **A fast GPU hides shader problems; measure on the weak one.** A compute shader that
  took 1 ms on a desktop card took ~200 ms on an integrated GPU, 10x more than the
  hardware gap. The cause showed only in the disassembly: tables compiled without
  optimization became per-thread scratch arrays. Before calling a shader fast, look at
  its compiled code (registers, `dcl_indexableTemp`) and get one timing from a low-end
  machine (2026-12-10).

**Features**
- Options go into the settings file `game.ini` (config.c table: default, description).
- Keep host APIs isolated (Direct3D in d3d.c and the GPU GS files only; see the component map).

## Communicating with the owner

- Plain language; explain PS2 terms briefly when they matter.
- Report results faithfully: what was verified, what was not, what failed.
- Ask before destructive or outward-facing actions (deleting outside build
  output, rewriting history, anything published).
- When the owner is away, pick work that needs no listening or playing, and
  report measured results.
- The owner can interrupt any run; check for leftover processes before the next.
- When the owner has to run something (a push, a release, copying files), end with a
  **Commands to run** block they can paste as is: `cd` to the repository first, full
  quoted paths.
- An approval question goes in its own last paragraph and names each action and its
  target.
- A draft of a document is a new file with the whole text beside the original
  (`README.draft.md`), never only the changed lines in chat; name the changed lines and
  give a `code --diff` command. Never commit a draft: once approved, its text goes into
  the original and the draft is deleted.
- Faults of the original game (seen on the console or the emulator too) get fixed
  when found, narrowly, and are listed as deviations in the port's features doc; the
  owner wants the best picture, not the console's faults kept.
- `goals.md` stays one short line per goal; dates, progress and method go to
  HISTORY. Tick a goal only when it is done (ask first for things the owner judges by
  eye). The owner edits it too: never stage their uncommitted changes.
- Releases: the agent drafts the release notes (`docs/releases/<version>.md`) for the
  owner to confirm, bumps the version and commits; the owner runs the one release
  script that builds, tests and publishes.
- Starting a new port from an existing one: see `docs/NEW_PORT.md`.

## Definition of done (a change)

- Builds without new warnings; the replay of the relevant recording works.
- Read your own whole diff before committing, the comments too: debug output, comments
  pasted onto the wrong line, and comments that describe the code before the change
  ("assumes X" after X was replaced) all survive a passing test.
- Test builds for the owner keep the form the owner already uses (the same launch scripts and
  log names); ask before changing it.
- Verified the way the change claims (screenshots, checks, measurements).
- `dist/` updated with the tested build (without asking, when the game is not running).
- STATUS (and playbook / topic doc, if something was learned) updated; committed.

## After each completed task

1. Update STATUS's "Resume here" / "Open items" (one line on the result and where it
   is documented; add any follow-up it produced). Move the finished investigation's
   notes (cause, method, measurements) to `docs/HISTORY.md`, dated, so STATUS stays short.
   If it completes one of the owner's goals, tick that in `goals.md` too. Keep goal
   descriptions to one short line: dates, progress and method go in HISTORY.
2. Update "Where things stand" if the state of an area changed, and the README /
   dist readme if players would notice.
3. Check the next queued item still makes sense; say which one comes next.
4. Tell the owner what changed, what was verified, what they can test; commit after
   their yes.
5. Test folders (a staged package, a setup run) go under the repository's `build/`,
   never at a drive root. Clean up test output that has served its purpose: recordings, RAM/GS dumps,
   screenshots, profiles, copies of saves, logs of finished investigations.
   Large files (recordings run to gigabytes) go as soon as they are analysed,
   not at the end of the task; keep only what a document or open task points
   to, and say what was kept and why. Check the test folders' size now and then.
6. Test runs write into their own folder under `logs/runs/` (the project's test
   runner does that, also for a single run), never into the build folder; test
   inputs (scripts, test saves) live in `tests/`.
