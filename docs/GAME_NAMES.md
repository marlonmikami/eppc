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
  table), f_00265208 at 0x00265350 and 0x00264a1c (other Start tests, not the title's),
  f_002d5330.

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
