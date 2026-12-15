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
