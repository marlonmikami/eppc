# The game's own names

What is known of Eternal Poison's code and data by name (USA, SLUS-21779): classes,
structures, globals, function roles. The start of the targeted decomp's names file
(docs/STATUS.md); add to it whenever something is identified. Feature docs keep their
details and point here for the shared names.

## Battle controller (TURN_CTRL)

The object at 0x0042f1d0 runs a battle as a stack of state records.

| Offset | What |
| --- | --- |
| +80, +84 | the stack of state record pointers (begin, end); +88 its capacity |
| +92 | a record waiting to be pushed |
| +100 | the root of the battle's UI tree, drawn after the top record each frame |
| +132 | the unit of the moment: the one whose turn it is while targeting; STATUS shows it |

- f_00147578: each frame runs the top record (its vtable +8), pops records whose status is
  -2 (runs them once more with -3, then deletes them: vtable +4), then draws the UI tree.
- f_00147448: push a record (a0 controller, a1 record). f_00147dc8: a record's base
  constructor. Record: +0 vtable, +4 state number, +8 status (-1 new, 0 running, -2
  finished).

## Battle controller states (found 2026-12-12)

Each state record's type is a C++ vtable; the executable keeps the class names (typeinfo
at vtable-4, its name at +4): namespace `TURN_CTRL`, base `TurnEventBase`. Numbers marked
"seen" were logged in runs (rec13-16) or found in the code that creates the record; the rest
follow the classes' order in the executable (one vtable every 0x18 bytes, descending), which
matches every seen number.

| State | Class | Vtable | Run function | What it is | |
| --- | --- | --- | --- | --- | --- |
| 1 | EvMapStart | 0x004f5c88 | f_00147e38 | battle start | order |
| 2 | EvFormation | 0x004f5c70 | f_00148028 | placing the party | seen |
| 3 | EvSelector | 0x004f5c58 | f_00148430 | choosing whose turn it is / the next unit | seen |
| 4 | EvPlayer | 0x004f5c40 | f_00148868 | a player unit's turn: free cursor, action menu | seen |
| 5 | EvPlayerMove | 0x004f5c28 | f_00149100 | moving | seen |
| 6 | EvPlayerStandby | 0x004f5c10 | f_00149588 | standby (end the turn) | seen |
| 7 | EvPlayerAttack | 0x004f5bf8 | f_001498a0 | attack: choosing the target, then the attack | seen |
| 8 | EvPlayerSkill | 0x004f5be0 | f_0014a208 | skill: choosing the target, then the skill | seen |
| 9 | EvPlayerCatch | 0x004f5bc8 | f_0014ac20 | capturing a monster | order |
| 10 | EvPlayerReAct | 0x004f5bb0 | f_0014b648 | "re-act": a second action? | order |
| 11 | EvPlayerDblAtk | 0x004f5b98 | f_0014bcc8 | combo: choosing the target, then who joins | seen |
| 12 | EvPlayerLeave | 0x004f5b80 | f_0014c900 | leaving the map? | order |
| 13 | EvPlayerOpen | 0x004f5b68 | f_0014cb80 | opening (a chest, a door)? | order |
| 14 | EvPlayerTool | 0x004f5b50 | f_0014d0b0 | using an item | seen (code) |
| 15 | EvEnemy | 0x004f5b38 | f_0014d910 | the enemy's turn | seen |
| 16 | EvChkBtlEnd | 0x004f5b20 | f_0014dad8 | checking for the battle's end | seen |
| 17 | EvMapClear | 0x004f5b08 | f_0014dd68 | battle won | order |
| 18 | EvGameOver | 0x004f5af0 | f_0014dec0 | game over | order |
| 19 | EvSysMenu | 0x004f5ad8 | f_0014e128 | the Start menu | seen |
| 20 | EvUnitWindow | 0x004f5ac0 | f_0014e300 | STATUS (the unit window) | seen |
| 21 | EvLevelUp | 0x004f5aa8 | f_0014e510 | level up | seen |

Used by the monster info feature (runtime/src/target_info.c, docs/TARGET_INFO.md).

## Battle map

Pointer at 0x00552c24: +4 the tiles, +16 width, +20 height. A tile is 160 bytes; its units
are a list at +136 (+4 head node, +8 count; node +8 next, +16 the unit).

## Battle UI tree

A tree of nodes (f_003133e8 walks a list: +4 its head; entries +0 next, +8 the node).
f_00313150 updates a node (+20 flags: bit 0 and bits 2-3 its life, 0 there = removed);
f_00315078 draws it (+128 byte: draw its own sprite; +20 bit 1 "shown", passed down to the
children, list at +180; +188 a draw callback). Node classes seen: 0x004f59c8 the targeting
banner (SKILL, ATTACK!, COMBO), 0x004f59e8 a button prompt line, 0x004f5a28 the ATTACK! /
ORDER! marker, 0x004fb120 a unit's card, 0x004fc040 a sprite.

## Input

Pad block at 0x004cabe0 (30 bytes; pressed this frame at +2, held at +0xe). Buttons:
L2 0x1, R2 0x2, L1 0x4, R1 0x8, triangle 0x10, circle 0x20, cross 0x40, square 0x80,
Select 0x100, Start 0x800, up 0x1000, right 0x2000, down 0x4000, left 0x8000 (low byte =
the PS2 pad's second button byte, high byte = its first). Input objects copy it each frame
(f_0037ea28, to object +12). Targeting input: f_0011bd30 (attack, skill), f_0011fac8 (combo).

- Filled by f_0020b850 (called from f_0020b818 after scePadRead f_00334f08); libpad's own
  area is 0x00621b80. Confirm / cancel buttons: the table at 0x004df5a0, +40 confirm (0x40),
  +42 cancel (0x20).
- Code that reads pressed (0x004cabe2) directly (EP_WATCH_READS=4cabe2,2 with
  EP_WATCH_READS_SKIP=f_0037ea28 and tools/host_pc.py, title to first menu, 2026-12-15):
  f_00264b38 the title screen (0x00264dac `lhu t7,2(t4)`: Press Start, 0x800, now Start or
  Cross via the title_cross patch; 0x00264e7c and 0x0026505c test the confirm entry of the
  table, 0x004df5c8, read at 0x00264e80 and 0x00265060: with improved menuing that or Start), f_00265208 at 0x00265350 and 0x00264a1c (other Start tests, not the title's),
  f_002d5330.

## The title screen's states (found 2026-12-18)

The title object is *(gp + 6524) (gp = 0x55a3f0); f_00264b38 runs it each frame by its state
at +128. Seen with a log of the state (the page_trips test, 2026-12-18):

| State | What |
| --- | --- |
| 0 | (re)start: the layout's script from its start (f_001a6b60), the requests (5: which menu, 0 and 6 = 1 when +144 is 0), the cursor, the title music (f_00195670(31): skipped when bgm031 is the song already playing), ScreenFade_FromBlack(15, 60); then 1 |
| 1 | waits for the fade (f_001b3260); then 100 when +144 is set (the first showing), else 200 (300 for the other menu flag) |
| 100, 101 | Press Start |
| 200, 201 | the menu (200 sets +148 = 40 at 0x00264f30: the cursor held 40 frames, counted down, the ribbons' fade-in; 300 the same at 0x002650fc for the Prologue menu. 201: the loop, buttons skipped while +148 is not 0; +140 the idle countdown to the demo movie, 3600) |
| 9000-9004 | a page chosen: the music out (f_00195b20(20)), ScreenFade_ToBlack(30), then the page runs; when it ends the title is set to 0 again |

The music (fs/, 2026-12-18): f_00195670(n) plays bgm0n, unless n is the song already playing
(the word at gp - 23664: the current song, -1 none); f_00195b20(frames) fades the current song
out over `frames` and sets that word to -1. So a page that stops the music has the title start
bgm031 from its beginning when it comes back.

The Options screen's exit (f_0028a998, state 9000 at +4, steps at +8): f_0028b638 starts the
fade to black (15 frames) and sends its seven parts their close slides (f_0028ca18 and the
like: f_00314208, the layout library's move, its length from the float at 0x557b38); then each
frame it waits for the fade (f_001b3260) and for f_00313508 (the layout still moving) to be
0: 20 frames in all before the title starts.

The Options screen's opening: f_0028a998 (a0: its object, e.g. 0x0084b330) runs each frame
from the opening (state 0, steps 1-3) through open (state 0x40) to the close (state 9000, steps
0, 2-5). At step 2 its parts get their slides in (mode 2): 0x0028c328, 0x0028c288 (the prompt
bar, sys009 sprites 8 and 9), 0x0028c8b0, 0x0028c690 (10 frames' delay); at the close the same
sites with mode 1, and 0x0028c23c. The page is no longer shown from the close's step 5.

The title's pages, opening and closing (measured at normal speed, 2026-12-18; frames at 60 Hz):
- Every page takes no buttons until its opening is done (its fade in and its banner's slide):
  Options from about 1.1 s after the confirm, the Gallery 1.3 s. The port's Jukebox follows
  that rule with improved menuing off (its opening ends at 0.97 s).
- Load Game: the title to black, then its own steps: background in, LOAD banner down, the
  "Checking the memory card" box (opens, about 0.5 s, closes; meanwhile the game opens the 11
  save files one every 3 frames, each answered at once by the port), then the slots slide in
  one by one; out: slots out, banner up (34 frames), its own fade, black.
- The card menu (f_00209fa0, under f_00209398; the title's Load Game, likely the camp's save
  and load too) shows its messages with f_0020b0f8(ctx, message): the text handed to the
  screen's box callback (*0x4cabb8 = 0x002f0360), 1 once shown. Message 2 is "Checking the
  memory card" (state 1 at 0x0020a0b4, then each frame while the saves are listed from
  0x0020a140); errors are other messages ("There is no memory card", ...). The messages by
  number (the table at 0x004caac8: the Japanese texts, Shift-JIS; the English from a lookup
  after): 2 checking the card, 33 "choose where to load", 36 "Loading from the memory card"
  (a save read), 20 (empty, after a load), 28 "choose where to save", 30 "Creating save data
  on memory card ... Please do not remove" (a save written), 32 "Save successful.". The start-up check
  before the title has its own (f_0020a788; object at *(gp - 16068): +28 state, +36 the message
  number, -1 none, 4 "Checking the memory card"; its errors are questions such as "... is
  corrupt ... Start the game anyway?" and "No memory card ... continue without saving?"). Its
  box callbacks, a table at 0x004cabc8 (the Load / save screen's box, *(gp - 1744)): +4
  0x002f0610 destroy, +8 0x002f0648 make and show (each frame from state 3, and at state 2;
  answers 1), +12 0x002f0738 close, +16 0x002f07e8 a question (Yes / No; needs the box), +20
  0x002f08b0 the text. All but the question do nothing without a box.
- The status screens' animations (the layout library; logged 2026-12-18 with a hook on each):
  f_003136d0(part, ptr, mode, f12 delay, f13 frames) slides a part (mode 2 in, 1 out), and
  f_00312eb0(part, 12, ..., f12 frame) sets the event at its end (called 12 bytes after the
  slide); f_00314208 / f_00313ad0 move or fade a part over f13 frames. The shared lengths are
  floats, 15 at 0x557b28 and 0x557b38. Options opens with its parts in over 15 frames (some 10
  later) and closes with every part out at once over 15 frames while the screen fades (15).
- A second fade, a colour blend object (start colour +16, target +32, frame +48, frames +52,
  done +56): f_00124ca8 steps it, f_00124da8 draws a full-screen rectangle in its colour; some
  20 screens use one. The Load / save screen's is at 0x55ec30: in over 30 frames (0x002f17f0,
  f_002f15d0), out over 30 (0x002f1c60, f_002f1af0, its exit).
- The Load / save screen's header (2026-12-19): the update f_002f0a20 (a0 the object, *0x559d1c;
  each frame from opening to close, from f_002f0290); the banner from /status/sys026.tm2 (sprites
  0, 1 the banner, 2 LOAD and 3 SAVE: 128 x 80 slices of banner with the word painted on, drawn at
  the centre); its corner ornaments sys025 sprites 4-7. The word: f_002f2428 at 0x002f2448, the
  object at 0x55652c there with +24 clear: LOAD (the title, the camp's Load), else SAVE.
- Load Game's parts (callers of f_003136d0): in, the banner 0x002f2624 and the prompt bar
  0x002f27cc (15 frames), the corners 0x002f2964 (15 later, over 20), the save slots
  0x002f31b8 (over 20, each 15 after the last); out, the slots 0x002f3154 (delays 0-15),
  the corners 0x002f2908 (10), the prompt bar 0x002f2768 and the banner 0x002f25c0 (20).
  The cursor's pop-in (a scale and a fade over 15 frames, f_00313ad0 / f_00314208, queued by
  f_002f3d78 from 0x002f135c) waits 50 frames (0x559d58), the slots' slide in. The layout
  timeline (f_00312c38) starts each queued animation once its time (+12) passes its start.
  Opening (2026-12-18, 1x, improved menuing): the card check waits for the opening slides
  (layout busy, f_00313508 asked in f_002f15d0's states 5 and 6, at 0x002f1ab4 and 0x002f1ad0,
  ~38 frames), then reads the card one request per frame:
  11 files, open / read / close, about 40 frames; the slots show 87 frames after Cross.
  With improved menuing the check starts during the slides: the slots at ~60 frames. The
  in-game Save screen is the same code (tested: saves with improved menuing on and off).
  Improved menuing: runtime/src/menu_fade.c's table of call sites.
- When a page takes Back (frames after the Cross that chose it, 2026-12-19, improved menuing,
  before the change below): the Jukebox 10, the Gallery 19, Options 34 (its opening done),
  Load Game 47. Load's list function f_002f0f78 (list state, +4 == 1, only after the card
  reading) asks f_002f4118 at 0x002f0ff4, the cursor's pop-in still running (vt+8); while it
  is, presses are only queued (+16) and acted on after. Load reads the pad block itself
  (0x004cabe2), a frame sooner than pages that read through their input objects (f_0037ea28).
  Improved menuing: every page from frame 34 (menu_fade.c menu_page_input_ready; the pad
  reports no buttons before, menu_page_buttons in iop_pad.c; Load's busy answer cleared at
  0x002f0ff4; the Jukebox's own gate, jukebox.c page_ready). Measured: 34 on all four.
- Options, Gallery: the shared screen fade in; Options' banner slides, the Gallery is one
  picture. Out: the screen fade, then (Options) its parts' close slides waited for.
- The Gallery (2026-12-19): each page is one 640 x 448 picture, /dmap/gallery/gathum01-09.tm2
  (sbg000's stone, the GALLERY header in the Load / Save banner's style, 12 thumbnails, the page
  number, the prompt bar); a picture is /dmap/gallery/ga001-108.tm2 (loaded into the same
  buffer), the cursor gacursor.tm2. The screen object (classes N9ARGALLERY13GalleryScreenE,
  GalleryCur, GalleryPage; its update f_002cd6b0, a0 the object): +4 state, +8 step: 0
  opening (steps 0-6; the page drawn from step 3), 100 the page, 200 a page turn (L1 / R1: the next page cross-fades in, steps 0-3, about 40 frames), 300 a picture
  (steps 0-2 the page to black, 3 the picture in, 100 shown, 9000 the picture to black, 9001
  the page in), 9000 leaving; +20 a byte: its black fade drawn. The fade: the colour blend
  object at 0x55ec30 (pointer 0x552f70, the Load screen's too), 30 frames each way; its alpha
  is the colour's x 255 in GS terms, so the screen is black from 0.5 on. Fades in and out:
  0x002cd994 / 0x002cd7e0 (ScreenFade). Unlocked pictures: one bit per picture 1-108 in the
  bytes from 0x4E0286 (event script command GalleryAdd, f_00253af8 -> f_002cd1a8; GalleryDel
  next to it); a test unlocks them all with `poke` steps (4e0286-4e0293 = ff).

+132 the cursor's entry, +144 set for the first showing (Press Start), 0 after it. A page's
return is state 0 with +144 = 0: the script starts again with request 6 = 1, and that is the
title's rebuild (docs/SOUNDTRACK.md "The layout files"). The Jukebox's close sets state 0 the
same way (jukebox.c title_rebuild), after stopping the music as state 9000 does.

## Pictures and sprites (found 2026-12-16)

Seen with EP_WATCH_READS on the load buffer (title to Twilight's Rest). A picture is a TIM2
file, its sprites a .uad table beside it (format: TEXTURE_MAP.md).

| Function | What it does |
| --- | --- |
| f_0020c6c8 | loads a sprite sheet for the 2D screens: the .tm2, then the .uad; called by each screen's own loader (f_0026a6c8 sysicn, f_0026a860 sysnum, f_00265470 the conversation windows, f_002d31e8 faces, f_0026c590 sic000) |
| f_001bcaf0 -> f_001bcba0 | makes a texture object from a TIM2 file in memory (probably ulib/utex.c, whose known functions lie just before) |
| f_001bdef8 -> f_001bdcc0 -> f_001bdc50 | copies the pixels into the game's own memory |
| f_00205058, f_00205110 | TIM2: check the file header ("TIM2", version, alignment); find picture n |
| f_00206b48, f_00205ff8, f_00206a10, f_00206b30, f_00206b78 | TIM2: read the picture header's palette and image types and sizes |
| f_001cc450 -> f_001cc560 -> f_001cc588 | makes the sprite table object from a .uad (+0 rectangles, +2 sprites, +4 the rectangle array) |
| f_001ce810 | sets a sprite node's sprite (+76 table object, +80 rectangle, +84 its number, +88 the sprite) |
| f_001ce8e8 -> f_001ce7e0 -> f_001ccda0 | draws a sprite node |
| f_001cea98 | decodes a .vly picture (the loading screen; ulib/uvly.c), not TIM2 |

- **The load buffer** (0x009a26f0 in these runs) is shared: every .tm2, .uad, .vly, .upl goes
  through it, and the game keeps its own copy. To change a picture for good, change it as it is
  loaded (mods/) or find the copy (iop_ezmidi.c prompt_sheets_follow).
- **In GS memory** pictures go mostly to block 0x3200 with their palette at 0x3f14, uploaded
  whole again every frame they are used: a picture has no fixed place, only its content.
- **What each label sprite says:** config/word_layout.json (sys009, sys027, sys040, sysnum: text
  and rectangle), for code that needs "the sprite of STATUS".
- The title background (/dmap/title/tit_bg00.tm2) is not a sprite but triangles, its texture
  mapped from 0 down to -1 (wrapped); Twilight's Rest's (/dmap/ev/ev000.tm2) is a plain sprite.

## The developers' source files (found 2026-12-16)

The executable keeps `__FILE__` strings, passed with `__LINE__` to the debug allocator
(f_001b29a8 allocate, f_001b2a18 free, f_001e5910 a pool's allocate) and to asserts.
`tools/source_names.py` lists the functions that use one (line numbers in brackets). The linker
keeps a file's functions together, so a function between two of the same file is most likely from
it. ulib = the engine's library (textures, sprites, models, files), status = the 2D screens
and menus, dmap = towns and maps, battle, fs = files and sound, lib / yolib / onlib = helpers.

```
test.c: f_001013c0
view/vwdbg.c: f_00107b98, f_00107db0, f_00107ea0, f_00107f90, f_00108080, f_00108170, f_00108260, f_00108350, f_00108440
dmap/preload.cc: f_0013d408, f_0013d880, f_0013daa0
dmap/config.c: f_0015c150
battle/btl_zchr.cc: f_0016fd00
fs/cdfile.c: f_0018cff0, f_0018d058 (1449)
fs/fsext.c: f_0018eec8 (54), f_0018f0c8 (134)
fs/m_playpss.c: f_00192e88 (119/129), f_00194778
fs/dbg_station.c: f_001990b8
ulib/upleff.c: f_0019d740 (75), f_0019d910 (93)
ulib/uplmot.c: f_001a0cb8 (176), f_001a11a8, f_001a12f8, f_001a14a0 (483), f_001a2b90
ulib/upsload.c: f_001a3108 (82/729/811), f_001a49f0, f_001a4b78 (927), f_001a6070 (1577/1583)
ulib/uplmodel.c: f_001a9658
ulib/uplgbone.c: f_001ac038 (25)
ulib/uplmcol.c: f_001ac970 (78/79), f_001aca50 (104), f_001acad8
ulib/uplmem.c: f_001b2c68 (190)
ulib/uplload.c: f_001b4238 (301/365/487/523/543/689/710/777/874/883), f_001b6a00 (1211/1245), f_001b7210 (1364), f_001b7468 (1405), f_001b77a0 (1477/1489), f_001b7938, f_001b7cd0 (1589/1590), f_001b7df0, f_001b8708, f_001b8910, f_001b8a60, f_001b8e40
ulib/upmload.c: f_001b92e8, f_001b9d78 (491), f_001ba730, f_001ba7f0, f_001ba948 (810), f_001baa10 (827), f_001baad8, f_001bacf0, f_001bada0 (937/945)
ulib/utex.c: f_001bbcf0 (612), f_001bc200, f_001bc2f0
ulib/uvly.c: f_001cea98 (141/149)
ulib/uptcl2.c: f_001d0f88, f_001d12d0, f_001d1358 (125)
ulib/ufile.c: f_001d51b0 (460)
ulib/uknj.c: f_001d5648 (374), f_001d6d10, f_001d80a0
ulib/udraw.c: f_001d9660 (890/891), f_001d9fe8 (1276)
ulib/umalloc.c: f_001e5c68
ulib/uptclobj.c: f_001f2598 (39/43/80), f_001f26a0
ulib/uipu.c: f_001f9d38, f_001f9e78 (541)
ulib/uplmk.c: f_001ff890 (307), f_002010b8, f_00201470, f_002014d0, f_00201590 (1232), f_00201b18 (1635/1731)
ulib/uplmksv.c: f_00202930 (76), f_00202e90
ulib/uplconv.c: f_00203d48 (486), f_002043f8 (610/616), f_00204728 (653/654)
yolib/mc.c: f_00206fb8, f_00207990, f_00207cd0, f_00207f90
onlib/clsn.c: f_0020e480, f_002105b0, f_00213720
lib/l10n.cc: f_00219798, f_00219f58, f_003b0740, f_003b0bd0 (88), f_003b0c38
status/yomovie.c: f_00265208 (73)
status/yomesswin.cc: f_00266318 (1178), f_002663f8
status/YoPcp.cc: f_00268a18 (629)
status/arbtnspr.c: f_0026a6c8 (56)
status/PPPrmCtr.cc: f_0026d610 (300), f_0026dd48 (563), f_0026e000 (663), f_0026e220 (743), f_0026e440 (830), f_0026e5f8 (896), f_0026e898 (986)
status/PPItem.cc: f_00276448 (698), f_002768d0 (856), f_00276c38 (976), f_00276f20 (1074)
status/PPSkill.cc: f_00277e70 (94)
status/PPLvPrm.cc: f_00278c18 (129), f_00278fa8 (265)
status/himemblk.c: f_002d0728, f_002d0ad8, f_002d0b70
status/hi_face.cc: f_002d32e8, f_002d3870, f_002d3f98 (491/492/519)
status/hi_mf_utils.cc: f_002e3f70
status/hi_battle_start.cc: f_002e6838 (208)
status/yocopyright.c: f_00311738
dmap/terrain.cc: f_00377b50
```

## Other

- 0x00552d58: pointer to the battle HUD (f_001196b0(hud, on): its +64 flag; +124 the cursor
  object, x, y at +32, +36).
- f_00196438(n): play a menu sound (1 confirm, 3 cancel). f_00343e48: operator new.
- f_00376080: a unit reference -> the unit as STATUS takes it.

## Screen fade (found 2026-12-18)

The fade to and from black between screens: one global object, stepped and drawn each frame.
Used by the title and the status/ screens (the title's Load Game / Options / Gallery, the camp
menus) and the copyright screen; not by story scenes (they have their own script commands,
`fade_black_out` and the like). Improved menuing (runtime/src/menu_fade.c) shortens it.

| Address | Name | What |
| --- | --- | --- |
| 0x00469b10 | ScreenFade (object) | +0 a mode byte; +4..+28 the sprite's colour and place; +32 start level, +36 target level, +40 step per frame (floats, 1 = black); +44 done (byte); +48 the level now |
| f_001b2fc8 | ScreenFade_ToBlack(kind, frames) | level 0 -> 1 over `frames` (the title: 30, screens: 10 or 15); `kind` indexes a table at 0x0046b518 |
| f_001b2f40 | ScreenFade_FromBlack(kind, frames) | level 1 -> 0 (screens: 15) |
| f_001b2d98 | ScreenFade_Start(fade) | the two above end here: the step from the frames, done cleared |
| f_001b2e18 | ScreenFade_Update(fade) | each frame: the level one step towards the target (done when there), then the black sprite (f_001ddfa8) with alpha = level x 128 |

Callers (2026-12-18): the title f_00264b38 (0x00264a30, 0x00264fc0 to black; 0x002644ac,
0x00264d14 from black), the status/ screens between 0x00281f04 and 0x002d0660 (13 calls; the
Options screen's from-black is f_0028a998), the copyright screen 0x00311814 / 0x00311974.

## Battle play classes (found 2026-12-21, from the class names beside their function tables)

| Address | Class | What |
| --- | --- | --- |
| f_001642e8 | BattlePlayZoom | the 3D attack (also enemy attacks, combos, captures): update, each frame |
| f_00171570 | BattlePlayEasy | the attack played on the map (animations off) |
| f_0017cfb8 | BattlePlayArea | area attacks, in a scene of their own |

Zoom and Area draw the shared colour object (0x55ec30, pointer 0x552f70) at 0x00164620 and
0x0017d114. They start it white, 30 frames each way, on the way in (0x001644a0, 0x0016482c;
0x0017d224, 0x0017d608) and black on the way out. Easy has a white one too (0x001724f0,
0x00172764), used with evt_summon.

## ROOT.DAT: the game's start settings

A text script inside DATA/ROOT.DAT (found by the owner, 2026-12-12; the same on the USA
disc): `frame={1}` (display mode, 14 listed: 0 NTSC interlaced 640x448, 1 NTSC
non-interlaced 640x224, 4 480p 720x480 16-bit, ...), `language={1}` (0 Japanese, 1 English,
2-6 German, French, Spanish, Italian, Korean), `country={1}`, `framemode_debug={0}` (R3
cycles display modes; said to crash). Checked 2026-12-12:
- Mode 1 is the signal to the TV (240p): the game still draws 640x448 (both framebuffers;
  neighbouring lines differ), and the PS2 showed it as 224 lines through the anti-flicker
  pass. The port shows all 448 lines progressive without that pass, so the other modes give
  nothing; 480p would also draw in 16-bit colour, and is said to run movies too fast.
- The language number has nothing to switch to on the USA disc: SYSTEM's text is only in
  /system/us (278 files), plus /system/eng.dat and eng_pro.dat (English font) and the
  kanji font files.
