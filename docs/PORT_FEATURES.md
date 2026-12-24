# The port's own features (what the player can do)

Everything the port adds around the game, in one place. **Check this before building anything
the player would use.** A feature that already exists (the menu's "Restart game", for example)
should not get a second implementation. Keep this file up to date when a feature is added or
changed. Sources: runtime/src/overlay.cpp (the menu), config.c (game.ini keys and defaults),
controls.c (buttons), gfx.c (window keys), main.c (switches). Last checked 2026-12-11.

## Settings menu (F1, Esc, or Back + Start on a controller)

The game pauses while the menu is open (clock stopped, sound silent). The menu plays the game's
own menu sounds (owner, 2026-12-15): cursor when the highlight moves, a page turns or a value
steps; confirm on choosing and on opening; cancel on backing out and on closing. With a shader
preset on, the menu is drawn inside the game's picture, before the preset, so it gets the same
curvature and scanlines (owner, 2026-12-15). It wears the look of the game's own OPTIONS
screen: its art and English font read from the player's disc (menu_art.c), its gold cursor,
sliders and scrollbar, and its message box for the quit and restart questions (`EP_MENU_LOOK=0`,
or art that cannot be read: the plain look). Each page's name stands in the banner in the
lettering of the game's OPTIONS, the port's prompt bar at the bottom (OK, Back, Select, LB RB
Page), and the menu opens and closes as the game's Options screen does: the banner comes down,
the bottom border rises, the page fades in over the game (2026-12-19). The Shader page stays a plain side panel over the
picture, and the mouse is not corrected for a curved screen (a little off near its edges).
Changes are written to
game.ini at once. Settings marked "after restart" apply at the next start; the rest apply
at once. Controller: d-pad / stick to move, A to choose, LB / RB to change tabs. B (Backspace)
goes back: closes a question or list, then from a setting to its page's tab, then to Resume.
The menu reopens on the page and row where it was closed.

**Top row:**

| Button | What it does |
| --- | --- |
| Resume | closes the menu |
| Restart game | asks first ("Unsaved progress is lost"), then starts a new copy with the same command line and closes this one (`restart_game`; the new copy waits for the old one to close: `EP_RESTART_WAIT`, main.c). Also how "after restart" settings get applied |
| Quit game | asks first, then closes the game |
| Shader: on / off | with shader presets present: the preset off and on to compare (as F8) |

**Tabs:**

| Tab | Contents (game.ini key; L = applies at once, R = after restart) |
| --- | --- |
| Controls | remap every PS2 button to a controller button and a key; also Fast forward and FPS counter. Esc cancels a capture (or 5 s); Back on the controller or Delete clears the selected binding. "Reset to defaults"; under a line below it, Fast forward: Toggle / Hold (`fast_forward_mode`, L: toggle, on / off at a press, the default; hold, on while held; Reset to defaults leaves it); Vibration ON / OFF (`vibration`, on, L: the game's DualShock 2 vibration on the player's controller, and, a port addition, the game's skill-hit buzz when Press Start opens the title's menu; iop_pad.c / host_pad.c) |
| Video | Renderer (`renderer`: GPU (exact) / GPU (fast), the default / Software, R); Start in fullscreen (R); Picture size (`scale`: Stretch 4:3 / Aspect Ratio / Integer Scaling, L); Internal resolution (`resolution_scale`: Native, 2x-6x, L; in the group "Upscaling (Work in progress)"; only with GPU (fast), greyed out otherwise; HD texture pack (`hd_pack`, L, on by default): an installed PCSX2 pack's pictures at 2x and up, greyed out without one; a shader preset gets the native picture, with a note on screen; at 2x and up the dialog letters are drawn from BIZ UDPGothic Bold (game\fonts\, OFL) and the Xbox / PlayStation / Nintendo button prompts from their large pictures (sharp.bin in each style's mods folder), and many words and numbers painted into the menus' pictures in the same font (mods/words/sharp.bin; not yet the page titles and the battle menu), no setting; the player's own larger PNGs in mods/hd/<game path>.png are drawn in place of the game's pictures (docs/HIGH_RESOLUTION.md 4.11), and so is a PCSX2 texture pack's folder next to the program (SLUS-21779/replacements; 4.12); docs/HIGH_RESOLUTION.md 4.8); Widescreen 16:9 (R; same group); Button prompts (`button_prompts`: Auto, the default / Original (PS2) / Nintendo / PlayStation / Xbox; Auto follows the controller (below); live: screens loaded after the change show the new style, the main icon sheet loaded at boot keeps its style until a restart, L); Original anti-flicker filter (off by default since 2026-12-12: it barely shows, shaders want the sharp picture, Smooth scaling is the softer look; L); Performance overlay (`show_fps`: Off / FPS / Detailed: frame rates, frame-time graph, where the time goes, uneven frames also in game.log; the last-4-s line counts sound gaps too, L); Vsync (R); Smooth scaling (L); HDR auto/off, brightness, peak, saturation (L); Graphics on its own core (R); Graphics on two cores (`gs_thread`, on: VIF1+VU1 on one core, the GS and drawing on another, R); Frame skip (R) |
| Shader | shader preset (`shader`, L), Shader cache (L), the preset's parameters with a Reset each and "Reset all to the preset"; background picture, brightness and blur (L) |
| Audio | Volume 0-10 (L) |
| General | (`iso` and `data`, the disc image and the extracted files: game.ini only, R) Skip the logos at start (R); Fade to black in battle (`battle_fade_black`, on, L); Movie subtitles (`movie_subtitles`, on, L); Faster conversations (`fast_dialog`, L); Jukebox on the title menu (`jukebox`, on, L: at the next title screen; the game's music by album title: Cross plays or restarts, Square pauses, Circle / Esc back; docs/SOUNDTRACK.md); Improved menuing (`improved_menus`, on, L: the title's pages (Load Game, Options, Gallery, Jukebox) and the camp menus open and close without the game's fades to and from black (the title's first showing keeps its fade in: the logo comes in during it), and the title comes back from a page at once, without rebuilding itself; Load Game and the save screen: no fade, no "Checking the memory card" box, nor the "Loading from" / "Creating save data on" the memory card boxes while a save is read or written, nor the start-up "Checking the memory card" box before the title (its errors still shown), the slots slide in at four times the game's speed while the banner slides in, the cursor right after them, the other card messages shown briefly; the Gallery in the OPTIONS look as the Jukebox (banner, corners, GALLERY, a Turn Page prompt; it slides in as OPTIONS does and fades with the game's fades to and from a picture); the Options screen's OPTIONS drawn again in the same way as JUKEBOX and GALLERY (no smoke blotches at its ends); the Load / save screen (the title's Load Game, the camp's Save and Load) with the OPTIONS header too (banner, corners, LOAD or SAVE in the same lettering, sliding in with the screen's own banner); one prompt bar on Options, Load / save, the Gallery and the Jukebox (the buttons without the game's red ring, the words plain white); every title page takes Back at the same moment, Options' (34 frames after the Cross that opened it; Load Game also only once its saves are read); Cross starts the game at the title, as Start does, and Start chooses on the title's menu, as Cross does. Off: the game's own transitions, the Jukebox's too, its close included (the title's rebuild)); Fast forward speed 1.5-8 (L); When another window is in front: pause / mute / run (L); Save backups to keep 0-30 (R) |
| About | version, beta note (report problems with game.log), buttons: Open the program folder / screenshots folder / saves folder; credits |

## Keys and buttons outside the menu

| Input | What it does | Where |
| --- | --- | --- |
| F1 or Esc; Back + Start | open / close the settings menu | overlay.cpp |
| F3 (default; remappable, no controller default) | performance overlay: Off -> FPS -> Detailed (saved as [Video] show_fps) | iop_pad.c |
| Tab; LS click (defaults, remappable) | fast forward on / off, or on while held (Controls page: Toggle / Hold) | iop_pad.c |
| F11 or Alt + Enter | fullscreen on / off | gfx.c |
| F8 | shader on / off | gfx.c |
| F12 | screenshot into `screenshots\` | gfx.c |
| Shift + F12 | debug: RAM dump, a picture and the threads' state into `debug\` (ram_F12_N.bin, shot_F12_N.png) | gfx.c |
| F9 | start / stop recording the player's input (`recordings\`) | pad_script.c |

Defaults for the game's buttons, controller / keyboard: Cross A / Z, Circle B / X, Square X / A,
Triangle Y / S, L1 LB / Q, R1 RB / W, L2 LT / 1, R2 RT / 2, Start Start / Enter, Select Back /
Backspace, d-pad / arrow keys; left stick = the PS2 left stick. Keyboard input only counts while
the game window (or its console) has the focus. The controller is read whatever window has
the focus, except in scripted runs.

**Controllers** (runtime/src/host_pad.c, since 2026-12-15): through SDL 3 (`SDL3.dll` next to
the program): Xbox controllers (XInput, as before), DualShock 4 and DualSense, Switch Pro,
and DirectInput pads that SDL knows. Buttons go by position: the bottom face button is A /
Cross, and so on. On a DualShock the touchpad click is Back (Select) too, beside Share. The
first connected controller is used; when it is unplugged, the next one. Without SDL3.dll:
XInput controller 0 only. Button prompt styles: Original (PS2) (the game's own pictures),
Nintendo, PlayStation (modern: Options is a plain pill; Select keeps the game's picture, the
game never shows it), Xbox. Their pictures are pasted into the game's prompt textures by the
setup (tools/prompt_paste.py), into mods/prompts (Xbox), mods/prompts_playstation and
mods/prompts_nintendo. Auto follows the controller in use (host_pad_kind): Xbox for an Xbox
controller (or any XInput one without SDL3.dll), Nintendo for a Switch controller,
PlayStation for a PlayStation one; the game's own for other controllers and with none. Original is used only
when chosen. Decided per picture the game loads, so a change shows from the next screen; the
main icon sheet (loaded once, at boot) is exchanged in the game's memory. Nintendo ships with the
pack author's permission (2026-12-16, config/prompts/nintendo-LICENSE.txt; since beta.7); its
d-pad is the Xbox set's one-piece cross (a Switch Pro controller's, not the Joy-Con's four
buttons; 2026-12-19; the old set kept as config/prompts/nintendo_joycon.json, unused). The
package takes only styles with a LICENSE file; the menu offers only those installed.

**The first start's question** (owner, 2026-12-16): with no game.ini yet, the first title screen asks, in the
game's message box, whether to apply the recommended graphical settings (overlay.cpp `k_recommended`): CRT
Consumer, the ornament wall background at 80 %, the shader cache on (its first compile takes about 1 s on
a fast PC, with "Preparing the shader..." on screen). No internal resolution while upscaling is experimental.
Asked once (`[General] first_start_asked`); never with a game.ini from an older version or without the shaders.

**Combinations the game itself would react to:** its SoftReset (L1 + R1 + Select + Start) is
switched off (config/code_patches.txt `no_reset_combo`; owner 2026-12-11: no reset combo,
someone could hit it by accident; the menu has Restart game). With a controller, Back + Start
opens the menu; a Start pressed while Back is held is kept from the game until it is released
(owner, 2026-12-24: the combination skipped movies), runtime/src/pad_combo.c. The game still
sees Back as Select, and a Start pressed before Back.

## Changes to the gameplay

| Change | What | Where |
| --- | --- | --- |
| Press Start with Cross (owner, 2026-12-15) | the title screen's "Press Start button" also takes Cross (the game's confirm), not only Start. With Improved menuing (on by default) | config/code_patches.txt `title_cross`, runtime/src/widescreen.c |
| Monster info while targeting (owner, 2026-12-12) | in battle, triangle while choosing the target of an attack, a skill or a combo opens STATUS for the unit under the cursor, as from the free cursor; circle goes back to the same targeting. Always on | runtime/src/target_info.c, config/code_patches.txt `target_info`, docs/TARGET_INFO.md |
| Dialogue log (owner, 2026-12-21) | Triangle while a conversation line waits for Cross (story scenes, town, Twilight's Rest, battle conversations) opens the lines so far over the paused scene: each speaker's name as the name plate showed it and the text, the newest at the bottom, a divider where a new scene's script began; the last 200 lines. The game's own line and name plate are hidden behind it while it is open. Up / Down (d-pad, the keys as mapped) scroll a line at a time, either stick smoothly (faster the further it is pushed), Triangle or Circle (Esc) close; F1 (or Back + Start) opens the settings menu over it. Questions (Yes / No) are not kept. While a conversation box is up Triangle is the log's (the game does not see it); elsewhere (battle targeting, menus, shops) it is the game's as before. Always on. Test: tests/scripts/rec3_dialogue_log.txt (present_shot_120, 121, shot_0) | runtime/src/dialogue_log.c, overlay.cpp `draw_dlog`, config/code_patches.txt `dialogue_log`, docs/DIALOGUE_LOG_PLAN.md |
| Movie subtitles (owner, 2026-12-21) | English subtitles in the voiced movies (s02-s09), in the game's font, timed to the sound; none over the undub's, which have their own. Corrections or translations: `mods/movie_subtitles.txt`. Setting `movie_subtitles` | runtime/src/movie.c, docs/MOVIE_SUBTITLES.md |
| Fast forward waits during movies (owner, 2026-12-21) | it would speed up the picture and not the sound; it goes on after the movie (Start skips one) | runtime/src/movie.c, main.c |
| Movies in step with their sound (2026-12-21) | the picture ran 2.5 % too fast here, 3 s ahead at the end of the opening | config/code_patches.txt `movie_pace`, runtime/src/movie.c |
| Fade to black before 3D attacks (owner, 2026-12-21) | in battle with animations on, the picture fades to black and clears from black when the 3D attack scene starts; the original fades to full white for about a second (the way back was black already). Timing unchanged. Setting `[General] battle_fade_black` (on; F1 > General "Fade to black in battle", live; false: the original's white) | config/code_patches.txt `battle_fade`, runtime/src/widescreen.c |
| Memory card read at the PC's speed (owner, 2026-12-19) | the game reads the card one step per frame, as a PS2 card needed; here the save list (and the start-up card check) is read in a frame or two, so Load Game's slots show while its banner slides in. Saving keeps the game's pace. Always on (no setting; it replaces the setting "Short memory card screens", whose short message boxes are now part of Improved menuing); test switch EP_CARD_PACE=1 | config/code_patches.txt `card_task`, runtime/src/menu_fade.c `mc_task_again` |

## Fixes to the original game

Faults of the PS2 game itself (seen on a PS2 and in PCSX2) that the port mends. The owner's
rule: fix them when found.

| Fault | Fix | Where |
| --- | --- | --- |
| Title screen copyright lines: stray pixels, uneven strokes (stretched 17% with no filtering) | drawn with bilinear filtering (that sprite only) | gs.c `is_title_copyright` |
| A faint mark under every z and ~ in dialog text (font data: the caron of Z-caron and three dots in the last row of those cells) | the 5 bytes cleared as DATA/SYSTEM.DAT is read; each byte is checked first | iso.c `k_fixes` |
| At higher internal resolution, marks under letters such as v (the next letter in the font bleeding in; PCSX2 too) | sprite sub-samples stay within the texels the native pixels read | gs_hw.hlsl, docs/HIGH_RESOLUTION.md 4.7 |

## Starting the game

| How | What |
| --- | --- |
| `Eternal Poison Recomp.exe` | normal start; settings from game.ini next to the exe |
| `Record.bat` / `--record` | records the player's input from the very start (docs/INPUT_RECORDING.md) |
| `--iso PATH` | the disc image to use (same as `EP_ISO` or `[General] iso`); a plain argument is taken as a game executable (ELF) |
| `--compile-shaders DIR` | build tool: compiles the shader cache shipped with the package |

Saves: `saves\mc0`, `saves\mc1` (PCSX2 folder-card format), backups in `saves\backups` (made at
each start). Logs: `game.log` next to the exe.
