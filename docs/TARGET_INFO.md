# Monster info while targeting

Goal (owner, 2026-12-12; goals.md "press Y to see an enemy's weakness while targeting"): in
battle, triangle on a unit opens its STATUS screen from the free cursor, but does nothing
while choosing a target for an attack, a skill or a combo. Make triangle open STATUS there
too, and come back to the same targeting (same action, same cursor place).

**Done (2026-12-12).** Triangle while choosing the target of an attack, a skill or a combo
(three different states to the game) opens STATUS for the unit under the
targeting cursor, exactly as the free cursor opens it (same sound, same screen, L1 / R1 and
the tabs work); circle closes it and targeting goes on where it was. Triangle on an empty
tile does nothing, as before. Always on, no setting.

Test recordings (owner, made with the feature; load slot 1, a battle: choose a target,
triangle: STATUS, circle back, then do it): `tests/scripts/rec14_target_skill.txt` (a skill on
Caprus D), `rec15_target_attack.txt` (an attack on Caprus C), `rec16_target_combo.txt` (a
combo on Caprus C, up to "Who will perform the combo?"). The owner plans one recording for
all three once the feature is done. Copies with screenshots (not committed):
`build/rec14/rec14_shots.txt` (8 shots after circle, 2 after the attack),
`build/rec14/rec14_fine.txt` (one shot per frame from 0.3 s after circle: the card sliding
in), `build/rec15/rec15_shots.txt` and `build/rec16/rec16_shots.txt` (shot 0 STATUS, 1-12
after circle every 0.1 s, 13-14 after the action). `tests/scripts/rec13_target_info.txt` was recorded before the feature
(triangle x5 while targeting did nothing): with it the first triangle opens STATUS and the
rest of the recording no longer lines up (it runs into its time cap; its copy
`build/rec13/rec13_shots.txt` still shows STATUS over targeting in shot 3).

## How it is done

runtime/src/target_info.c, called by five code patches (config/code_patches.txt, set
`target_info`, switched on in widescreen.c):

| Patch | Where | What |
| --- | --- | --- |
| the pressed buttons read (attack, skill) | 0x0011c4b8 in f_0011bd30 (the input of states 7 and 8) | triangle with attack or skill targeting (state 7 or 8) on top of the controller's stack: the unit on the targeted tile (s2 = its x, y; the battle map at 0x00552c24) gets STATUS the free cursor's way (cast f_00376080, sound 1, controller+132, a state-20 record pushed); the press is then cleared so cross / circle do not also act |
| the pressed buttons read (combo) | 0x0011fd70 in f_0011fac8 (the input of state 11) | the same for combo targeting (state 11); its targeted position is the battle HUD's cursor object (t4 = *0x00552d58 +124), x, y at +32 |
| the input object's pad copy | 0x0037ea8c in f_0037ea28 | while STATUS opened from targeting is on top, the targeting code sees no buttons (STATUS reads the pad block itself), so the circle that closes STATUS does not also cancel the targeting |
| the battle UI tree's draw | entry of f_003133e8 | while STATUS opened from targeting is on top, the "shown" flag of the targeting banner and of combo targeting's button prompt line is cleared; set again when targeting is back (see below) |
| a finished record deleted | 0x00147680 in f_00147578 | when our STATUS record goes, controller+132 gets back the unit it held (see below) |

The controller runs only its top record, so targeting simply waits under STATUS; when
STATUS finishes the controller pops it and targeting is on top again.

**controller+132 is also the attacker.** STATUS shows the unit at controller+132, so the
free cursor puts it there. While targeting, +132 holds the unit taking its turn (rec14:
00878370, Ranunculus). Left as the enemy, the attack after STATUS was the enemy's ("attacked,
missed"; owner, rec14). The old value is kept when STATUS opens and put back as the
controller deletes our record.

**The SKILL banner over STATUS.** The targeting banner (SKILL, the sys001.tm2 cell
0,112,192,40 drawn at 128,16) stayed on top of STATUS. It is not drawn by the targeting
code: the controller (f_00147578), after running its top record, draws its UI tree
(f_003133e8 on controller+100), and the banner is a node of that tree, drawn after STATUS.
Found with EP_WATCH_READS on the rect's entry of the loaded sys001.uad (0x008a49f0 in the
rec13 run): read every frame under f_001ccda0 <- f_001ce7e0 <- f_001ce8e8 <- f_00315078 <-
f_00313150 <- f_003133e8 <- f_00147578. The tree: f_003133e8 walks a list (+4 its head;
entries: +0 next, +8 the node); f_00313150 updates a node (+20 flags: bit 0 / bits 2-3 its
life, 0 there = removed), f_00315078 draws it (+128 byte: draw its own sprite; +20 bit 1
"shown", passed to the children, list at +180, which are not drawn without it). Top-level
nodes while targeting (rec14): the banner (type 0x004f59c8; children: its two halves at
128,16 and 512,16), 0x004f5a28 (ATTACK! and the like), 0x004fb120 (the target's card at
0,196). The game hides the card and the rest under STATUS by itself; only the banner needs
hiding.

**Tried first.** Skipping the whole tree while STATUS was open cleaned the screen, but the
tree was then not updated either: on its first frame back the target's card was drawn as it
was before STATUS, and a frame later its slide-in started ("the card slides in twice";
owner, rec14). Skipping it one or three frames longer only moved the stale frame (the
restart follows the first frame the tree runs again). Hiding only the banner keeps the tree
running: the card slides in once, as from the free cursor. Also tried: passing STATUS's
close the battle HUD's switch as it was (f_001196b0(*0x00552d58, on); STATUS turns it on
as it opens and off as it closes): no effect on the card, and it lost the targeting marker
(the red crystal and tile); removed. And skipping the targeting code (f_0011bd30) while
STATUS was open: not needed; removed.

Verified 2026-12-12: rec14 with shots (STATUS from targeting; back to targeting with the
marker; the card slides in once, frame by frame; the attack is Ranunculus' Aero I, Caprus D
80 -> 50 HP), rec13 shots (nothing over STATUS), rec0, rec11, rec12 reach their exit steps.

## The battle controller's states

All 21 states (TURN_CTRL::Ev... classes) are listed in docs/GAME_NAMES.md. Monster info works
in 7 (attack), 8 (skill) and 11 (combo); not in 14 (item use) or 9 (capture): owner,
2026-12-12, not needed (capture: nothing to weigh, a capturable monster is always captured).

## Found on the way (2026-12-12)

Buttons, the game's own layout (from the reset combo mask 0x90c, config/code_patches.txt):
L2 0x1, R2 0x2, L1 0x4, R1 0x8, triangle 0x10, circle 0x20, cross 0x40, square 0x80,
Select 0x100, Start 0x800 (the d-pad in between).

- Pad state: 0x004cabe0 (30 bytes); held at +0x0e (0x004cabee, the reset check), pressed
  this frame at +2 (0x004cabe2). A button table filled at run time at 0x004df5a0: +40 confirm
  (0x40, cross), +42 cancel (0x20, circle).
- An input object copies the pad block every frame (f_0037ea28, a method called from
  f_00135ea8: memcpy(obj+12, 0x004cabe0, 30), then the analog stick). In the rec13 battle
  the object is at 0x00877750, so pressed = 0x0087775e.
- **Free cursor** (f_00148868, under f_00147578 / f_00108b88): reads 0x004cabe2 itself.
  Triangle (0x00148d64) with a unit under the cursor (`*s1 != 0`): sound 1
  (f_00196438(1)), the unit (f_00376080(s1)) into controller+132 (s3 = the battle
  controller), a 12-byte state record (operator new f_00343e48(12), f_00147dc8) with state
  number 20 and type 0x004f5ac0, pushed with f_00147448(s3, record). State 20 is STATUS.
  Start (0x800): the same with state 19 (type 0x004f5ad8).
- **STATUS screen**: a task. f_0028ea40 creates it (f_0021add0) and starts it
  (f_0021b020) with entry f_0028e8a8; f_0028e7f0 -> f_0028fa48 loads the big portrait
  (`/lface/L%04d.tm2`, `/lface/lface.uad`). While it is open, f_0028ea40 reads the pad.
- **Targeting** (f_0011bd30, under f_0037f978 / f_0013ea20 / f_00116258 / f_00108dc0: a
  different update chain from the free cursor): reads pressed from the input object (s7+48,
  offset 14). Circle 0x20 at 0x0011c4bc: sound 3, back. Cross 0x40 at 0x0011c6e0: sound 1,
  confirm. Triangle is not tested.
- **Battle controller** (the object at 0x0042f1d0): a stack of state records at +80 .. +84
  (pushed by f_00147448); each frame f_00147578 runs only the top record (its type's +8)
  and pops it when its status (+8) is -2. Record: +0 type, +4 state number, +8 status.
  State 4 main (free cursor, f_00148868), 8 choosing a target (type 0x004f5be0), 19 the
  Start menu (type 0x004f5ad8), 20 STATUS (type 0x004f5ac0; the unit shown at +132).
  +100: the root of the battle UI tree, drawn right after the top record.
- **Battle map** (pointer at 0x00552c24): tiles at +4, width +16, height +20; a tile is 160
  bytes, its unit list at +136 (+4 head node, +8 count; node +8 next, +16 the unit).
