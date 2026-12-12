# Monster info while targeting (in progress)

Goal (owner, 2026-12-12; goals.md "press Y to see an enemy's weakness while targeting"): in
battle, triangle on a unit opens its STATUS screen from the free cursor, but does nothing
while choosing a target for an attack or skill. Make triangle open STATUS there too, and come
back to the same targeting (same skill, same cursor place).

Test recording: `tests/scripts/rec13_target_info.txt` (load slot 1, a battle: triangle on
Caprus D from the free cursor opens STATUS; Skill, target Caprus D, triangle x5: nothing;
later STATUS again). A copy with five screenshots at those moments:
`build/rec13/rec13_shots.txt` (made from it; not committed).

## Found so far (2026-12-12)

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

## Next

1. What the targeting state is in the controller's terms (which state number is current
   while targeting, what f_00116258 / f_0013ea20 are), and where the targeting cursor keeps
   the unit under it.
2. Whether pushing state 20 from targeting works as is (STATUS runs, then the controller
   goes back to the targeting state), or targeting needs to wait while it is open.
3. The change: a triangle branch in f_0011bd30 (a code patch or the first function
   override of the targeted decomp, docs/STATUS.md), verified with rec13 and rec11 / rec12.
