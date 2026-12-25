# Status and handoff

Read this first when resuming work (also after a context reset). The general method and every
solved pitfall are in `PS2_PORT_PLAYBOOK.md` (repo root). Keep this file short and current:
update "Where things stand" and "Resume here" whenever a piece lands. Finished investigations
(causes, methods, measurements) go to `docs/HISTORY.md`, dated.

## Where things stand (2026-12-19)

| Area | State |
| --- | --- |
| Recompiler | complete for this game, 14,756 functions (C++ exception landing pads included, 2026-12-11) (thunk tail calls fixed 2026-12-01, playbook section 5) |
| EE kernel HLE | threads, semaphores, INTC/DMAC handlers, alarms (timer 2), SDK patches skipped; Shift+F12 / EP_EXIT_AFTER dump every thread's state |
| SIF / IOP HLE | loadfile, fileio, cdvdfsv, padman (keyboard + controllers through SDL 3, else XInput), mcserv (host folders, load and save; saves/mc0 is also a PCSX2 folder card), EZMIDI (files, streams, voices, SE banks) |
| Graphics | VIF1, VU1 recompiled from the programs on the disc (~10 host cycles per pair, exact), GS on the GPU (D3D11 compute, bit-exact with the software GS; docs/GPU_RENDERER.md), graphics on its own core: locked 60 fps on desktop PCs, the 3D attack included. A third, "hardware" renderer, "GPU (fast)" (docs/HARDWARE_RENDERER.md), the default since 1.0.0-beta.3: real GPU draws, within a few levels of the exact one. Internal resolution 2x-6x for "GPU (fast)" (`resolution_scale`, docs/HIGH_RESOLUTION.md; released in beta.4) |
| Movies | IPU IDEC, movies with sound |
| Sound | music (seamless loops, one-shot jingles), sound effects (including each 3D attack's own bank, fixed 2026-12-11), voices, battle voice lines from EE memory (EZMIDI 0x600, 2026-12-11), movie sound. The driver's full command list and the sound health check: docs/EZMIDI.md. The game's mixer, SE volume / pan and stops, looping SEs (2026-12-11; the owner compared with PCSX2 by ear: fine). Reverb: the game only ever turns it off. Slow disc reads no longer stop it: music read ahead, loads on their own thread (2026-12-15) |
| Front end | "Eternal Poison Recomp.exe" 1.0.0-beta.9 (EP icon, no console, DPI-aware), game.ini, settings menu in the look of the game's own OPTIONS screen, its art, font and sounds, inside the shader picture (menu_art.c, 2026-12-15; page headers, prompt bar, opening and closing as the game's Options, 2026-12-19) (F1 / Esc / Back+Start: remapping, every option, shader on/off and parameters, restart, quit, About), a Jukebox on the title menu (the game's music by album title, in the camp menus' look; 2026-12-18, docs/SOUNDTRACK.md), logo skip, fast forward (L3 / Tab), picture size modes, borderless fullscreen, vsync, performance overlay (F3: off / FPS / detailed with frame-time graph and a hitch log, 2026-12-12), F12 screenshots, pause or mute in the background, save backups at start, crash dump, data folder (no ISO needed) |
| Post-processing | RetroArch slang presets through librashader (five curated presets; docs/SHADERS.md), a background picture around the game's, HDR10 output (docs/HDR.md) |
| Widescreen | [Video] widescreen: the PCSX2 16:9 patch as switchable code patches (docs/WIDESCREEN.md); menus stay stretched |
| Game fixes / extras | dialog text over its box (the game's own bug), anti-flicker filter on/off, Improved menuing (quick menu transitions, no memory card boxes, one header and prompt look; 2026-12-19), the memory card read at the PC's speed, button prompt styles (Original, Nintendo, PlayStation, Xbox), Press Start with Cross, the title's copyright lines drawn smooth, the font's stray marks under z and ~ (data fixes as the disc is read, iso.c), the message box lace seam; list: docs/PORT_FEATURES.md "Fixes to the original game" |
| Gameplay | first battle to the end, the next scenes, the town (Twilight's Rest, Uzaporium, Traviata house, the pub's Stones of Fate), saving, battle animations ON (3D attack view); the owner's recordings rec0-14 (docs/TEST_SCRIPTS.md). Port addition: monster info while targeting (docs/TARGET_INFO.md) |
| Packaging | tools/make_package.py + tools/setup.py + the launcher (runtime/launcher): the player's PC builds the game from their own disc image on first run (~50 s); published on GitHub with tools/release.py (up to 1.0.0-beta.8); RecompLauncher support (docs/RECOMPLAUNCHER.md) |
| Low-end PCs | Ryzen 7 5700U / Vega 8 laptop (owner): title and field fine since the column-table fix (2026-12-10); battles GPU-bound at ~30 fps with 3D attacks on with the exact renderer; the hardware renderer ("GPU (fast)", the default since beta.3) holds 60 fps there, the 3D attack included (test.3, 2026-12-11: 6.6-8.5 ms GS busy, no frame over 24 ms) |
| Tools | input recording/replay, parallel test runs and the watchdog, the thread checker (Diag), EP_DISC_DELAY (a busy drive on demand), VU1 run capture + vu1replay, graphics stream replay, GS dump writer + gsreplay, EP_GS_STUDY (GS memory use, GPU time), frame profiler, the performance overlay's hitch log, gs_compare `--scale`, Diag tracing (EP_BREAK, EP_WATCH_READS, EP_TEXMAP_WATCH), sprite tools (prims_at, tile_seam, find_placer) (docs/TOOLS.md) |

## Resume here

**Merged into main (2026-12-24):** the graphics on two cores, VU0 math, resent microcode, the
texture pack at native resolution and the movie subtitles (merge f875348; all on main now, the next
release carries them). Checked: rec17, rec12, rec0 pictures equal to the dist build of before; the
s05 movie at normal speed: same pictures and subtitle times. In dist. Performance is good on the
owner's PC and laptop (owner, 2026-12-24); next if ever wanted: the GS thread.

**Done (2026-12-24): the graphics work on two cores** (`[Video]
gs_thread`, on): VIF1+VU1 on the feed thread, the GIF/GS/renderer on a GS thread. The busiest core
-43 % after an overkill; pictures identical (42 exact replays), thread checker clean. Owner's
laptop (5700U): fast forward 15-25 % faster, the busiest graphics core -37 %; the few late frames
left at the overkill come from the graphics threads (feed and GS thread 20-22 ms each in those
frames). PERFORMANCE.md, HISTORY "The graphics work on two cores".

**Done (2026-12-24): VU0 math on the EE 4 lanes at once** (ps2cpu.h `vu_arith`,
SSE2, bit-identical to the per-lane rules: tests/vu0_arith_test.c). The EE's own work at the
overkill -36 % on the desktop, -27 % on the laptop; pictures identical. The late frames there are
the graphics threads'. HISTORY "VU0 math".

**Done (2026-12-24): resent VU1 microcode no longer looked up again** (vif.c
MPG: only a byte that differs marks the code changed; at the overkill 217,000 uploads in 5 s, 3,900
of them new). Feed thread -21 % at normal speed, -40 % in the heaviest 5 s; pictures identical. The
GS thread (27-30 G cycles there, unchanged) is now the busier one; its work is spread thin (no
function over 6 %). Laptop: feed thread -14 % at normal speed, -28 % in the heaviest 5 s, fast
forward 5 % faster; late frames at the overkill now rare with either build (0-2 per run); in those
the GS thread works 22 ms (feed 17). Next if wanted: the GS thread. HISTORY "Resent microcode".

**Done (2026-12-24, branch `select-start`, waiting for the owner's try): the menu combo no longer
presses Start in the game** (Back + Start skipped a movie). A Start pressed while Back is held stays
the menu's until released (runtime/src/pad_combo.c, called in iop_pad.c `pad_read_host`; test
tests/pad_combo_test.c). The game's only Select + Start test is the SoftReset (mask 0x90c, already
off). Not testable by script (scripted runs ignore the controller): the owner tries it by hand.

**Done (2026-12-24, branch `chd`): CHD disc images** (goals.md "Work with CHD file"). The setup,
the launcher (its search and its file dialog) and the extractors read a .chd as well as an .iso
(tools/chd.py, pure Python; CHD v5, chdman's CD and DVD kinds). The owner's CHD: every sector equal
to the .iso; the package set itself up from it alone and plays (rec17's signature). The game itself
reads .iso or the data folder (a .chd as `[General] iso` is refused with a message). HISTORY "CHD".

**Checked (2026-12-24, branch `sw-stall`): the software renderer works** (it never stalled: test runs
in fast forward, three copies at once, starved it). Normal speed: every picture on this PC, about 40
a second on an 8-thread PC, 19 on a 4-thread one (`EP_CPU_MASK`, new); the game keeps full speed.
Faster on small PCs would need work in the renderer itself (profile the workers first).
HISTORY "The software renderer stall", PERFORMANCE.md.

**Done (2026-12-24): slowdowns after an overkill with the HD texture pack at native resolution**
(the pack followed every GS upload though it draws only at 2x and above; HISTORY "Texture pack at
native resolution").

**Done (2026-12-21): processors without AVX2** (a player's
i5-2500 crashed at start). The package carries the graphics code for AVX2 and for SSE4.2, the setup
picks; older PCs get a clear message; docs/CPU_LEVELS.md. Confirmed 2026-12-22: the player's i5-2500
runs beta.9 (the owner's word). VirusTotal on the beta.9 zip: 1 of 54 (Bkav Pro, generic name), ignored.

**Done (2026-12-21, on main 2026-12-24): movie subtitles** (F1 > General "Movie subtitles", on;
s02-s09). The owner likes them (2026-12-24); small wording or timing fixes as they come up. The
text (`subtitles/movie_subtitles.txt`) is not in git; its pack, locked to the disc's movies (2026-12-22),
is, and unlocks back to the text with the disc; docs/MOVIE_SUBTITLES.md. Also: movies in step
with their sound, fast forward waits during movies.

**Done (2026-12-21): the credits movies (s10-s15) are no longer blocky**
(two decoder faults in ipu.c; HISTORY "Blocky credits movies").

**Done (2026-12-21): black instead of white before 3D attacks** (F1 > General "Fade to black in
battle", on; HISTORY "Fade to black before 3D attacks"). The owner saw it and likes it.

**Done (2026-12-21): the dialogue log** (Triangle in a conversation:
the lines so far with their speakers, over the paused scene; docs/DIALOGUE_LOG_PLAN.md, PORT_FEATURES).
Tested: tests/scripts/rec3_dialogue_log.txt; rec0, 4, 5, 9, 13, 14 replay to their ends, monster info's
Triangle unchanged; the game's line hidden behind it, F1 over it, both sticks scroll smoothly (owner tried
it). codegen now writes only changed files (a patch rebuilds one file).

**Done (2026-12-21, branch `build-guard`): unoptimised builds caught** (a build folder set up
with another compiler lost its build type when ours was passed; one such build reached dist).
`tools/build.sh` checks the cache and starts it again (make_release.py now builds through it);
build/Release and build/Diag rebuilt.
Playbook 8 "A CMake compiler switch drops the build type". The owner's Bind slowdown (overkill on
a Majin) checked with recording 17 (2026-12-21; the owner saw no drop that time): 60 fps at normal speed,
at most 11 ms of work per frame on one thread, but one ~31 ms frame as each Bind starts (VU1 13 ms;
also in the owner's log). Not the old build (the owner was on the new one). The owner's retry of the
earlier fight (recording 18) ran clean too. Waiting for a log and an F3 screenshot of a drop. Test: build/rec17/bind1.txt (fast to the first Bind, then 1x).

**Done (2026-12-20): the About page's last line no longer cut off** in the game's look
(an empty row at its end: the page scrolls by whole rows, rounded to the nearest).

**Done (2026-12-20, branch `title-intro`, merged into main): the logo kept after a quick Start** (improved menuing
had cut the title's first fade, during which its intro plays). HISTORY "The title's logo
missing after a quick Start".

**Done (2026-12-20, branch `rumble`, merged into main): vibration** (`[Controls] vibration`, on; the game's
DualShock 2 motors on the player's controller, plus a short buzz at Press Start). HISTORY
"Vibration". The owner felt the battle's vibration.

**Done (2026-12-20, branch `ff-hold`, merged into main): fast forward, toggle or hold** (`[Controls]
fast_forward_mode`, Toggle by default; the Controls page, under Reset to defaults and a line). HISTORY "Fast
forward: toggle or hold". Hold checked by the owner.

**Done (2026-12-19, branch `improved-menus`, merged into main): Improved menuing** (`[General]
improved_menus`, on by default; the owner's goal "quicker, consistent menus"). Done: the title's
pages open and close without the fades, the title comes back at once, no input lock after a
page, Cross starts the game; Load Game / the save screen without the card check box, fade and
a quick slot slide (a quarter of the game's timing) while the banner slides in
(runtime/src/menu_fade.c, its table of call sites); the Jukebox closes like Options; every
title page takes Back at Options' moment (frame 34; GAME_NAMES "When a page takes Back"); the
Gallery in the Jukebox's OPTIONS look (runtime/src/gallery.c, overlay.cpp draw_gallery; HISTORY
"The Gallery in the OPTIONS look"); the Options screen's OPTIONS and the Load / save screen's
header (LOAD, SAVE: the port's, draw_card_header) in the same lettering; one plain prompt bar
on all four screens (look_prompt_bar; HISTORY "One prompt bar"). The memory card is read at the PC's speed, always (the
setting fast_memory_card removed). The card's reading and writing boxes are hidden too, the start-up check's included
(HISTORY "The memory card's reading and writing boxes hidden"). Start chooses on the title's
menu (HISTORY "Start chooses on the title's menu"). The F1 menu in the same look: page headers
in the OPTIONS lettering, the port's prompt bar, opening and closing as the Options screen's
(HISTORY "The settings menu (F1) like the game's pages"). The Nintendo prompts' d-pad is the
Xbox set's one-piece cross (HISTORY "The Nintendo prompts' d-pad"). The camp menus checked once more
(Status, Items, Equip, Lexicon, Visit: the game's own screens, their prompts without the red
ring already; Options, Save, Load: the port's header and bar). Later, perhaps: header letter maps
made at run time (stb_truetype) instead of tools/jukebox_header_word.py per word. docs/GAME_NAMES.md "The
title's pages", HISTORY.md "Memory card read at the PC's speed".

**Done (2026-12-18): the whole soundtrack mapped.** All 78 album tracks checked against the
game's files: every music file but four sound effects (bgm059, 087-089) is an album track; the
Jukebox lists them all in album order, numbered 01-72, by title (the four sound effects left out). docs/SOUNDTRACK.md "Map".

**Done (2026-12-18): the repository moved** to `D:\Projects\eppc`; build/Release rebuilt there
and the Jukebox tested (build/title_test/jb_discs.txt). build/Diag rebuilt 2026-12-21.

**Done (2026-12-18, merged into main and pushed): the Jukebox** on the title menu (`[General]
jukebox`, on by default): the game's music by album title, in the Options screen's frame and the camp menus' list look, the game's fades
(`fast_menu_transitions` skips them), Cross plays / restarts, Square pauses, the shop's
scrollbar, the title music restarts on the way back. docs/SOUNDTRACK.md, HISTORY.md "The
Jukebox".

**Done (2026-12-18): the agent guide is in force** as `CLAUDE.md` (hard rules, check-ins, git
and dist rules); `inbox/` (git-ignored) is the owner's drop folder for files to look at.

**Done (2026-12-16): the four TV-frame presets trimmed**: 1-2 s to compile instead of 13-28, CRT Consumer's
mask visible at 4K (SHADERS.md "Trimmed presets"). Approved at 4K; to do: the owner's laptop.

**Done (2026-12-16): the first start's question** about the
recommended graphical settings (PORT_FEATURES.md).

**Towards 1.0.0 (owner, 2026-12-16): no big new features, fixes only.** The owner plays the game
through this week and the next and reports problems. Before 1.0: that playthrough (the recordings
only cover the early game) and one install through RecompLauncher (not tried yet; issues 1 and 2 closed). Done: beta.7,
and an update test over beta.6 (2026-12-16, with a beta.7 test package: saves, settings and
shader values kept, no disc image needed).

**Released: 1.0.0-beta.9 (2026-12-21)**: processors without AVX2, the dialogue log, vibration, fade to
black in battle, fast forward toggle or hold; without the movie subtitles (on main since 2026-12-24).

**Released: 1.0.0-beta.8 (2026-12-19)**: the Jukebox and Improved menuing (the menu work
above), the F1 menu in the game's look, the Nintendo prompts' one-piece d-pad. 1.0 after the
owner's playthrough and one RecompLauncher install, fixes only until then.

**Released: 1.0.0-beta.7 (2026-12-16)**: the trimmed shader presets (1-2 s to prepare), the TV
frame around CRT Consumer and CRT Lottes, the first start's question, the Nintendo prompts,
sharper prompts, words and menu text at 2x and up, larger pictures from mods/hd, PCSX2 texture
packs. Not tried before the release: the trimmed presets on the owner's laptop.

**Done (2026-12-15): the settings menu in the game's own look**, merged into main the same day
(branch game-style-menu): the game's menu sounds; drawn inside the shader picture; the OPTIONS
screen's art, font, cursor and scrollbar, and its message box for the quit / restart questions.
Approved by the owner build by build. A tab's sound is no longer cut short by the next move
(2026-12-16). HISTORY.md "A game-style settings menu", steps 1-3.

**Done (2026-12-15): button prompt styles and Press Start with Cross.** Button prompts: Auto /
Original (PS2) / Nintendo / PlayStation / Xbox, switched live; each style a packed sheet in
config/prompts/. Nintendo: the pack's author gave permission (2026-12-16), in git and in
the packages since beta.7. HISTORY.md, 2026-12-15 entries.

**Done (2026-12-16, in dist): PCSX2 texture packs** (HIGH_RESOLUTION.md 4.12):
the community pack's folder, SLUS-21779, next to the program is drawn at 2x and up (over 90 % of the
textures on the test routes). On / off: "HD texture pack" in the menu's
Upscaling group. Open: whether pictures visibly arrive late on slow disks, a line in the README.

**Done (2026-12-16, waiting for the owner's try): larger pictures from mods/hd** in place of the
game's, for the owner's upscaling tests (HIGH_RESOLUTION.md 4.11). Open, depending on how they
look: an upscaler run by the setup on the player's own disc (nothing of the game shipped).

**Done (2026-12-16, waiting for the owner's look): painted words and numbers sharp at 2x and up**:
the OK / Back / Select bars, the save list, the Twilight's Rest plates, all digits and stat labels
(docs/HIGH_RESOLUTION.md 4.10, with what is still soft). An update needs the setup's picture step.
**Paused here by the owner (2026-12-16).** In dist and committed: this, the sharper prompts, the
live prompt style switch and the settings menu's sharp text. Next when resumed: the battle menu
plates and battle labels (plain lettering: add their sheets to config/word_layout.json, run
word_paste.py and prompt_paste.py --words), then the Lexicon's labels and SKILL / EQUIP on the
Status page; the big titles (SAVE, OPTIONS, LEXICON) need a serif font and the owner's choice of it.

**Done (2026-12-16, waiting for the owner's look): sharper button prompts at 2x and up**, all
three styles, all 38 textures: HIGH_RESOLUTION.md 4.9. An update needs the setup to run
prompt_paste.py again (it writes sharp.bin). The settings menu's letters and prompt bar too.
With it: a prompt style chosen in play now reaches every prompt from the next screen (the main
icon sheet, read only at the start, is exchanged in EE memory: iop_ezmidi.c
prompt_sheets_follow).

**Done (2026-12-15): controllers through SDL 3, the Button prompts setting, and no more snags
from slow disc reads** (music read ahead on its own thread, the sound driver's loads in the
background; EP_DISC_DELAY reproduces a busy drive). HISTORY.md, 2026-12-15 entries.

**Done (2026-12-12): RecompLauncher support** (docs/RECOMPLAUNCHER.md): recomplauncher.json in
every package, the launcher's windowless `--prepare` step, the zip named ...-Windows-x64.zip.
Not tried in RecompLauncher itself. GitHub issue 3 asked
for the file: closed 2026-12-15. Issues 1 and 2 (beta.1 closing after 11 s from RecompLauncher): the
reporter was asked to try beta.5; no reply, both closed 2026-12-24 (#2 as a duplicate of #1).

**Parked (2026-12-12, owner: no priority): the Japanese disc (Poison Pink, SLPS_258.54,
VER 1.03; the USA disc is VER 1.00).** Tested: its executable recompiles (14,747 functions
against 14,756) and runs on our runtime: title, menu (circle confirms), the prologue movie,
no crash in ~50 s. Test build: `cmake -S . -B build/jp -DEP_GENERATED_DIR=<its generated>
-DEP_GAME_ELF=SLPS_258.54` (both default to the USA ones), plus stubs for the five USA
functions runtime/src/target_info.c calls. Missing for real support: the setup accepting
both discs, and the address-based features (code patches, logo skip, monster info) moved to
the Japanese executable's addresses, best with a tool matching functions between the two
executables; recordings of the Japanese version to test them.

**Done (2026-12-12): monster info while targeting** (owner's goal "press Y to see an enemy's
weakness while targeting"). Triangle while choosing a target opens the unit's STATUS, circle
goes back to the same targeting; runtime/src/target_info.c with five code patches; attack,
skill and combo targeting; the owner tried it ("working fine") (docs/TARGET_INFO.md, PORT_FEATURES.md "Changes to the gameplay").
The first readable-C piece of the targeted decomp: it calls the game's own functions by name.

**Done (2026-12-12): choppy walking with the GPU renderers** (town stairs; owner: "Feels
awesome!"). The present raced the graphics thread (HISTORY.md "Uneven pictures with the GPU
renderers"); the overlay now counts skipped pictures, so this shows on screen if it comes back.

**Done (2026-12-11/12): higher internal resolution** for "GPU (fast)", 1x-6x
(`[Video] resolution_scale`, default Native), steps 1-6 of docs/HIGH_RESOLUTION.md (7.1, the
owner's decisions in section 8). Checks: GS memory and the picture at sample (0, 0) identical
to native at every scale (gs_compare `--scale`), the PCSX2 6x comparison, GPU time 3.55 ms per
frame at 6x in the 3D attack (desktop). Found along the way and fixed: marks under letters
(the font's own data, and sub-samples reading the next font cell; HIGH_RESOLUTION.md 4.7).
Released in beta.4. Owner's rule since: faults of the original game are fixed when
found (PORT_FEATURES.md "Fixes to the original game").

**Parked (2026-12-12): upscaling.** The dialog font is redrawn sharp at 2x and up (BIZ UDPGothic
Bold, HIGH_RESOLUTION.md 4.8); the menu's "Upscaling (Work in progress)" group holds Internal
resolution. Owner: a CRT shader looks better almost everywhere, and much of the text is baked
into pictures; no more upscaling work for now. Open if it comes back: the anti-flicker filter
doubles sharp letters (4.8 "Known").

**Done (2026-12-10/11): the hardware renderer "GPU (fast)"**, the default since 1.0.0-beta.3:
built in steps, matched to the exact renderer on the owner's recordings (largest difference 4
levels), 60 fps on the Vega 8 laptop with the 3D attack. Also those days: the sound mix (owner
compared by ear: fine), C++ exceptions, the threaded software renderer's speckles, the reset
combo off, scripted runs ignoring the controller. The step-by-step notes: HISTORY.md "The
hardware renderer and beta.3 (2026-12-10/11)". Known, not looked into: ws_town_05 drifts
within 5 levels on "GPU (fast)" (HARDWARE_RENDERER.md 13.4); one 231 ms pause on the first
frame with fast on the laptop.

**Releases** (all pre-releases on GitHub; tags v<version>):
beta.1 2026-12-09; beta.2 12-10 (the integrated-GPU fix); beta.2.1 12-10 (branch
hotfix-1.0.0-beta.2.1: the prologue battle freeze); beta.3 12-11 ("GPU (fast)" the default, the
game-of-skill crash, the sound mix, the reset combo off, precompiled shaders); beta.4 12-12
(monster info while targeting, internal resolution 1x-6x, sharper dialog font, faster
conversations, the detailed overlay, the uneven-motion and Uzaporium fixes); beta.5 12-12
(RecompLauncher support); beta.6 12-15 (controllers through SDL 3, the slow
disc read fixes, button prompt styles, Press Start with Cross, the settings menu in the game's
look); beta.7 12-16; beta.8 12-19; beta.9 12-21 (above). Notes since beta.4: docs/releases/.
**Making a release:** draft docs/releases/<version>.md (first line "# vX - summary", then what's
new, updating, install, beta note, the `{sha256}` line); the owner confirms it; bump
GAME_PORT_VERSION (runtime/src/game_info.h), commit both; then
`python tools/release.py --yes` (docs/TOOLS.md): run by the agent once the owner has confirmed
that version's notes (2026-12-15). Do not run make_release.py first: release.py builds and
tests by itself and refuses a folder it did not stamp. Clean-PC test: passed (owner's laptop, 2026-12-12).

**Targeted decomp (owner, 2026-12-10; started 2026-12-12)** (rewrite only what a feature needs;
the recompiled game keeps running; no full / matching decomp). The first feature, monster info
(runtime/src/target_info.c), is readable C calling the game's own functions by name, hooked in
with code patches; no function override was needed for it. The two pieces planned:
1. **Function override**: recomp/codegen.py leaves out a listed function and the build links a
   hand-written C version with the same entry (signature `void f_XXXXXXXX(Cpu *c)` like the
   generated ones); a list file (address, name, source file). About a day.
2. **Names file** (started 2026-12-12 as docs/GAME_NAMES.md: the battle controller and its
   states, the battle map, UI tree, input): address -> function / variable name, struct layouts; used by the generated
   code (comments or names), the tools (traces, profiler, disassembler) and the overrides, so
   what is learned accumulates.
   2026-12-16: pictures and sprites (file to screen), and tools/source_names.py: 130 functions
   placed in 47 of the developers' own source files.
Then a first feature to rewrite (suggested: the text renderer, for the sharper-text goal);
verify each rewrite against the recompiled original with replays.

**Done (2026-12-10): deterministic runs** (docs/DETERMINISTIC_RUNS.md): the lockstep clock,
on for recordings from the start (tools/record.bat, `--record`) and their replays; a recording
session and its 8x replay match line for line. Older recordings replay as before.

**SELECT prompt: never shown (checked 2026-12-12).** The sheet's SELECT cell is sysicn sprite 12. The
game's icon drawer (0026a780, 22 calls) never asks for it; text escapes (`@ N`, `@ ` + space for
START/SELECT, in 0026a068) only ever use START ("Give Up" in Stones of Fate) in every file and the
executable; the one other screen loading the sheet (the pub's Stones of Fate) never drew it in
rec7 (EP_TEXMAP_WATCH, with a control). The Diag build died right after the game's C++
exception in rec7: fixed the same day (the resume now restores every register;
docs/CPP_EXCEPTIONS.md, "The second trap").

**Waiting on the owner:**
trying saves/mc0 as a folder card in PCSX2.

**After the beta:** PCSX2 save import and export (goals.md: copy / paste; tools/mcd.py reads
.ps2 card images, or a folder card into saves/mc0). Findings and a design that keeps current saves
safe: docs/HISTORY.md, "Import saves from PCSX2" (2026-12-16; not started). Prompts that follow
the bindings (after 1.0): design and a CC0 keyboard pack in docs/HISTORY.md, "Prompts that follow
the bindings" (2026-12-17; not started).

## Open items

- **CPU-side performance** (not needed on desktop PCs; for weak CPUs): 2a split the graphics
  thread (VIF1+VU1 / GS submission), 2b VU1 runs in parallel when independent, 3a reuse VU1
  results (same program and inputs), 4 VU1 on the GPU (research; "could change everything for
  these ports"). Background: docs/PERFORMANCE.md, HISTORY "Performance plan".
- After 1.0: help pages and icon tooltips from the game's manual (summary and the icons to find:
  docs/TOOLTIPS_PLAN.md).
- padman command numbers (iop_pad.c enum) are one off from the game's libpad from 6 on
  (HISTORY "Vibration"); harmless so far (default result 1). Fix with a replay of every recording.
- DMA register state after a transfer: CHCR bits 16-31 (TAG), IPU refe TADR, channels completing
  at once (owner: only with a game that reads them).
- Testing tools not built yet: snapshots (savestate-like), bug-report mode for players (the
  watchdog without exiting), a sound-to-image tool. (The thread checker is done: docs/THREADS.md.)
- Game independence: the `EP_` prefix of the debug switches (when a second game starts); a
  `ps2-recomp-template` repository (HISTORY, end of the task list). The agent guide is
  CLAUDE.md (in force since 2026-12-18).
- Fonts (sharper text): the English font is `/system/eng.dat` in DATA/SYSTEM.DAT, a 256x288
  4-bit image holding two 2-bit fonts, 24x24 cells; widths in `eng_pro.dat`; extracted in
  `logs/fonts/`. `kanji.dat` / `kantable.dat` not decoded.
- Owner's goals still open (goals.md, the list itself): auto updater, PCSX2 save import / export,
  the targeted decomp, Linux and Mac, the testing tools, Select as a hotkey, the Japanese
  version, the performance items, icon tooltips, more than 60 fps, more save slots, widescreen
  menus, depth effects. Parked: Discord, sharper text / higher resolution (partly done).
- Longer-term ideas (2026-12-10): save states, depth-buffer post effects (AO, depth of field on
  the 3D maps). HD texture packs: dropped 2026-12-12 (the existing AI-upscaled pack
  looks bad); since 2026-12-16 the player's own larger pictures load from mods/hd (below "Done").

## Renderers

`[Video] renderer = hardware | gpu | software` (EP_RENDERER), read at start:
- `hardware` ("GPU (fast)", the default since 2026-12-11): the GS on the GPU's drawing
  hardware, within a few shades of `gpu` (docs/HARDWARE_RENDERER.md).
- `gpu` ("GPU (exact)", the default 2026-11-30 to 2026-12-11): the GS in Direct3D 11 compute shaders on a copy of GS memory
  (docs/GPU_RENDERER.md), bit-exact with the software GS. Shaders are cached in shader_cache
  next to the exe; the package ships them precompiled.
- `software`: the threaded CPU GS, the reference.

Presenting is D3D11 (GDI fallback, EP_GDI=1). Late-frame black flashes are hidden by keeping
the previous picture (EP_DISP_DIAG / EP_KEEP_BLACK).

## Game data without the image

`tools/extract_iso.py <iso> <dir>` writes the disc's files plus `disc_index.txt` (sector, size,
path); iso.c maps sector reads onto them, so nothing else changed and the image can be deleted.
build_from_iso.sh extracts into build/<config>/data (EP_NO_EXTRACT=1 skips). 2.6 GB (movies
1.2 GB). Reads are positional `ReadFile`s (thread-safe, no shared file position); audio no
longer reads the disc while holding its lock. Reads over 4 ms log `slow disc read`.

Hitches: `[hitch]` lines log any vblank interval over 25 ms with the thread's real CPU time,
time presenting, in the GPU GS and in VU1. Seen 25-58 ms bursts in one battle run, none in the
next two (same script); not disc reads (none logged). Ask the user for game.log after a stutter.

## Settings file

`game.ini` next to the exe (runtime/src/config.c): options table with defaults and
help text; the settings menu (overlay.cpp) lists the table and changes values in place (config_set); written with defaults when missing, new options appended to an existing file,
unknown keys and bad values logged and replaced by the default. Environment variables override
it (EP_ISO, EP_SAVES, EP_SKIP_LOGOS, EP_HDR, EP_SHADER, EP_NO_FRAMESKIP, EP_VOLUME as raw gain); debug switches
stay environment-only. The old ep.ini (`iso =`, written by build_from_iso.sh) is still read as
a fallback. To add an option: a row in `k_options`, then `config_bool/num/str` where it is used.


## Graphics path notes

- VU1 (`runtime/src/gs/vu1.c`): upper and lower read old registers, upper wins on the same
  VF; Q/P latencies (DIV/SQRT 7, RSQRT 13, EFU per op) counted in pairs plus FMAC stalls;
  branch VI hazard; E bit ends after the next pair; I bit loads I. MAC/status/clip flags reach
  the flag registers 4 cycles late, as on the hardware (V1_FLAG_LATENCY; the shadow-volume
  microcode depends on it). Recompiled images: docs/VU1_RECOMPILER.md. Opcode table: PCSX2
  `VUops.cpp`, or the lists in `recomp/r5900.py` (upper ops share the VU0 macro numbering).
- VIF1 stream framing: leftovers are carried from a quadword boundary so DIRECT data lands
  quadword-aligned; with CHCR.TTE the tag's upper 64 bits are VIF codes.
- DMAC CHCR bit 0 = 1 means *from* memory (the normal direction for VIF1/GIF).
- Not modelled (this game does not need them): PATH3 masking (MSKPATH3), VIF1 STAT/interrupts
  (MARK, IRQ bit), MFIFO.
- GS threading: workers own interleaved 8-row bands; the queue drains before transfers,
  display and debug reads and on hazards (texture/CLUT source drawn earlier in the queue,
  a buffer rewritten in another layout); feedback primitives read a VRAM snapshot.

## Map

- `recomp/`: `r5900.py` decoder, `program.py` function discovery, `codegen.py` C generator.
- `runtime/include/ps2cpu.h`: Cpu struct and inline ops used by generated code.
- `runtime/src/`: `main.c`, `kernel.c` (EE kernel, syscalls, scheduler, stall detector,
  `EP_SAMPLE`), `hw.c` (registers, timers, DMAC, vsync), `memory.c`, `sif.c` (SIF cmd/RPC),
  `iop_*.c` (HLE IOP servers), `iso.c`, `vu0.c` (VU0 micro: stub), `gfx.c` (graphics thread,
  renderer choice), `d3d.c` (presenter), `overlay.cpp` (settings menu), `menu_art.c` (its art and font from the
  disc), `host_pad.c` (controllers), `config.c` (game.ini).
- `runtime/src/gs/`: `vif.c`, `vu1.c` (+ recompiled images), `gif.c`, `gs.c` (software GS and
  the backend hooks), `gs_mem.c` (layouts), `gs_gpu_mem.c` + `gs_mem.hlsl` (GS memory on the
  GPU, shared), `gs_gpu.c` + `gs_gpu.hlsl` (the exact GPU renderer), `gs_study.c` (EP_GS_STUDY).
- `tools/`: every tool with its doc is listed in docs/TOOLS.md.
- Reference data (git-ignored): `build/ref/state/` (unzipped savestate),
  `build/ref/gsdumps/*.gs` (decompressed GS dumps), `build/ref/out/` (renders).
  The user's captures are in `logs/` (git-ignored) (PCSX2 savestate, memory cards, GS dumps with PNGs).
- PCSX2 reference sources fetched for layout checks (scratchpad, may be gone):
  GSState.cpp (dump format), GSTables.cpp, GSLocalMemory.h, GSClut.cpp.

## Debug switches

`EP_TRACE=1` syscalls, `EP_TRACE_RPC=1` RPC calls, `EP_SAMPLE=1` thread dumps every 2 s
(Diag build shows guest call stacks), `EP_DUMP_EZMIDI=1` EZMIDI request buffers,
`EP_PAD_SCRIPT="t:button,..."` (game seconds), `EP_SKIP_LOGOS` (0 = play the logos, 1 = skip), `EP_ISO=path`. gsreplay: `GS_DEBUG=1|2`,
`GS_PROBE=x,y`, `GS_TEX=tbp,tbw,psm,w,h`, `GS_VRAM_OFF` (default 425), `GS_PROF=1` (sampling
profile to gsprof.txt, resolve with `tools/profres.py exe gsprof.txt [function]`).
Runtime: `EP_SHOT=s1,s2`, `EP_HEADLESS=1`, `EP_GS_DEBUG_FRAME=N` (also VIF trace and VU1
program/XGKICK log that frame), `EP_VU1_DUMP=1`, `EP_VU1_TRACE=1`, `EP_GS_TRX=1`, `EP_GS_THREADS=n`
(0 = draw on the EE thread), `EP_DUMP_RAM=s1,s2`, `EP_WATCH=a,b`, `EP_BREAK=hex` (Diag).
