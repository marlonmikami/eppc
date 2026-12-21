# Widescreen (16:9) and code patches

## For players

`game.ini` `[Video] widescreen = true` (or the settings menu, Video, in the group
"Upscaling (Work in progress)"; after a restart): the 3D view
shows more at the sides, the picture is shown at 16:9, and movies stay 4:3. Screens
the patch covers keep their proportions; the rest (most menu windows and their text,
the battle unit bar) look stretched sideways, as with the same patch on PCSX2.

Covered (checked 2026-12-07 with the owner's recordings, 4:3 and 16:9 side by side):
the 3D views (town, battle map, the 3D attack view), 2D characters in town and on
the battle field, conversations (portraits, text box, font width), Twilight's Rest
portraits (Refugees), the Uzaporium, Traviata House, the Status and Lexicon models.

## Where it comes from

The PCSX2 widescreen patch `SLUS-21779_2BE55519.pnach`, section "Widescreen 16:9" by
**Arapapa**. A pnach is a list of `patch=1,EE,<address>,word,<value>` writes into EE
memory. Its parts:

| part | what | kind |
| --- | --- | --- |
| X-Fov | the 3D horizontal field of view, -1.0 -> -0.75 (`00487114`) | data |
| text box, message indicator, conversation font | five layout numbers in `.sdata` (the three text box ones are not used, see below) | data |
| 2D characters (town and battle field) | `00132e20`: 4/3 instead of a register at `472(s0)` | code |
| Traviata House, the Uzaporium | x scale 0.75 at `144(s0)` | code |
| Twilight's Rest portraits | 0.75 at `148(s0)` | code |
| 2D characters (conversation) | `f0 = 8(v0) * 0.75` | code |

The code parts replace an instruction with a jump to added instructions in unused
memory (`0042ccd0`...) that do the store and jump back. On PCSX2 that works because
it runs whatever is in memory. **Here the game code is recompiled into C before it
runs**: writing a jump into EE RAM changes nothing. Each code part was therefore
reduced to what it does (one store or one multiply) and is compiled in as an
alternative to the original instruction. Side effects of the PCSX2 version that are
left out on purpose: it overwrote f30/f31 (registers the game expects preserved),
and the conversation fix put a `jal` in its jump's delay slot (undefined on MIPS).

The three text box numbers lowered the message box (its top 312 -> 384, a row at
415 moved away) so its dark background no longer covered the text. That covering is a
bug in the game itself (4:3 too, on PCSX2 as well): the box is drawn after the text.
The port fixes the order instead (`dialog_text` in the same file, always on since
2026-12-08; it was the setting `[Video] dialog_text_fix`), and with it the game's own
box position is right in 16:9 too.

Another copy of the pnach (looked at 2026-12-21) does the 2D characters of the town and
battle field with two data words instead of code: `00553164` 1.0 -> 4/3 (the value the
port's `00132e24` patch stores) and `0055749c` -1.0 -> -0.75. **The second one is not
wanted here**: with it the characters whose scale is negative (mirrored) are narrowed
twice. Measured on one frame of rec0 (GS dumps, tools/prims_at.py), the wolf's sprite:
4:3 132.88 x 132.88, the port in 16:9 99.63 x 132.88 (3/4 as wide, right), with that
word 74.75 x 132.88. Two characters in town (rec9) gave the same.

The pnach's other section, "No-Interlacing" (removes an `+8` half-pixel offset on
alternate fields, `0032dc7c`, `0032dd04`), is not used: no shimmer was seen. It is
two lines in the same table if it is ever wanted.

## Code patches (game-neutral)

`config/code_patches.txt` lists named sets of patches; `recomp/codegen.py --patches`
compiles them in (`tools/build_from_iso.sh` passes it):

```
widescreen | data | 00487114 bf800000 | bf400000 | X field of view (3D)
widescreen | code | 002d9360 e6140090 | st32(c->r[16].uw[0] + 144u, 0x3f400000u); | Traviata House
```

- **code**: the address and the original instruction word (codegen stops if the
  executable differs), and C that runs instead while the set is on. Generated as
  `if (g_code_patch[set]) { replacement } else { original }`, also in delay slots.
- **data**: the address, the original word and the patched one, collected into
  `generated/code_patches.c` (`g_code_patch_data`).
- `runtime/src/code_patches.c`: `code_patch_set(name, on)` flips the set's byte
  and writes or restores its data words (only where the word holds the expected
  value; anything else is left and logged). Called at a vblank, between frames.
- `runtime/src/widescreen.c`: follows `[Video] widescreen` (`EP_WIDESCREEN`),
  `picture_wide()` for the presenter (16:9, not during movies: `ipu.c`
  `ipu_movie_playing`, IPU commands in 10 vblanks in a row).
- `runtime/src/d3d.c`: the picture's shape is 16:9 when `picture_wide()`; scale
  modes: stretch 16:9; stretch_aspect and integer use the width x 4/3 (square
  pixels of a 16:9 picture); integer the largest whole multiple that fits.

For another game: take its pnach, sort the lines into data (addresses in `.data`,
`.sdata`, `.bss`) and code (in `.text`), and for each code part read the added
instructions to see what they amount to.

## Testing

- `EP_WIDESCREEN=1` for one run; the pad script step `toggle` switches widescreen
  mid-run (4:3 and 16:9 shots of the same moment).
- The owner's recordings `tests/scripts/ws_town.txt` (Twilight's Rest menus, Refugees,
  Lexicon, Options, Load, the Uzaporium, Iryth's tavern, Traviata House) and
  `ws_battle.txt` (battle map, skill, 3D attack), on a copy of the saves they were
  recorded with (`tests/saves_ws`, not committed); replay at 1x (`--ff 0`):
  `python tools/parallel_runs.py --runs 1 --label ws --ff 0 --saves tests/saves_ws --script tests/scripts/ws_town.txt --expect "" --keep -e EP_WIDESCREEN=1`
- Sheets: `tools/pngtool.py sheet`. The 16:9 present shots in the 1280x896 test
  window have bars above and below: crop to 1280x720 for comparing.

## Later

- The stretched menus: each needs its own fix (find where the window or text is
  placed and scale x by 0.75 around the centre), the same way as the patch's 2D
  fixes. A list of the screens and their draw code would come first.
- Shaders with 16:9 (owner: check later): presets other than Mega Bezel get the 16:9
  picture area (Mega Bezel draws the whole window).
