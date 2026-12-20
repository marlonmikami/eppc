# Help pages and icon tooltips: what the manual offers (plan, after 1.0)

Owner (2026-12-20): "take a look at [the game's manual] and do a bit of a summary of the info we
could show on a tooltip page, stuff to help people understand the game better. There are some
icons there, we could find them in the spritesheets to use them eventually." Goal in goals.md:
"Tooltips for the game's many cryptic icons".

Source: the North American PS2 manual, a scan (`inbox/Eternal Poison.pdf`, 23 image pages, no
text layer; the owner's file, never committed). Below is a summary in our own words, grouped by
the help pages it could become; manual page numbers in brackets. Nothing here is built yet.

## Icons the manual explains (to find in the game's sheets)

These are the "cryptic icons": all appear on the Status and Equipment screens (and the battle
info panels), so their sheets are loaded there. Each needs its sheet and cell found (tools:
prims_at on a Status screen shot, docs/TOOLS.md), then a short line each.

| Group | Icons | Meaning in one line |
| --- | --- | --- |
| Physical attributes [28] | Slash (crescent), Strike (burst), Pierce (arrow) | the weapon's damage type: Slash = swords, greatswords, claws; Strike = hammers, maces, axes, librums, staves, fists; Pierce = rapiers, spears, bows, needles |
| Elements [28] | Pyro (fire), Aqua (water), Terra (earth), Aero (air), Malus (dark), Sacra (light), Meta (neutral) | Pyro: high damage. Aqua: Chill, healing. Terra: Fracture, raises DEF. Aero: Bleed, raises SPD, cures mental effects. Malus: mental effects. Sacra: heals HP and effects, raises MDF. Meta: ignores elemental resistance (strong Majin use it) |
| Affinity numbers [28] | the % next to each element / attribute | resistance: -100% doubles the damage, 0% normal, 100% no damage, over 100% reflects it |
| Chance icons [29] | Evade, Counter, Critical | the unit's chance to evade, to counter, to land a critical hit |
| Physical status [30] | Bleed, Fracture, Disease, Slow, Chill, Defense, Shield, Haste, Regenerate | Bleed: loses 5-10% HP on each move, action or hit. Fracture: STR / VIT no longer count, equipment movement penalties doubled. Disease: base stats -30%, healing halved, evade / counter / critical half as often. Slow: SPD and movement halved. Chill: SPD 1, Slash 30% / Strike -100% / Pierce 50%. Defense: physical resistance +25%. Shield: the next physical attack is nullified. Haste: SPD +30%. Regenerate: 20% HP back each turn |
| Mental status [31] | Sleep, Fear, Confuse, Seal, Curse, Magic Def, Magic Shield | Sleep: cannot act, hits are all critical, wakes when hit. Fear: only MOVE, cannot counter. Confuse: attacks friend and foe at random. Seal: no skills. Curse: passives off, no active skills, enemies' evade / counter / critical always work. Magic Def: elemental resistance +25%. Magic Shield: the next spell is nullified |
| Majin status [31] | Bind, Demon Aura | Bind: past its Overkill HP, a Majin can be captured (CAP); hitting it again frees it, and other Majin can free it. Demon Aura: no damage until it is broken by the one kind of attack it is weak to |
| Status effects in general [30] | | each has its own duration; inflicted again, it lasts longer, but its effect does not stack |
| Deploy markers [15] | ENTRY (red), ENTRY (blue), NOTHING | must fight; chosen to fight; stays out |
| Unit rings [18] | blue ring, red ring | ally; enemy |

## Help pages the manual could fill

**Stats [29]**: ATK (damage dealt), STR (raises ATK), DEF (physical resistance), VIT (raises DEF
and HP), MDF (magic resistance), INT (spell damage), MND (raises MDF), SPD (how soon the turn
comes). Level cap 30. M-Type: how the unit moves (Ground, Flying...).

**Skill uses [23]**: there is no mana; each skill has uses per battle, shown as `07:02+05` =
total uses : uses from equipment + uses from the character's own abilities. Range text such as
"Range:4 ↑2 ↓5": 4 squares across, 2 heights up, 5 down (a target 2 squares away on a ledge 3
high is out of reach). Some skills need a certain weapon type.

**Skill kinds [22-23]**: passive (always on: evade, extra affinities), active (used instead of an
action; often adds a status or an element to the attack), magic (offensive, healing, support).
Skills come from levels, and from Majin: extracted at the Traviata House, set onto weapons and
armour at the Uzaporium.

**Battle commands [18-21]**: MOVE (blue squares), ATTACK (red squares; range by weapon), SKILL
(green squares; limited uses), LEAD (leader only: the rest of the party's saved moves and
actions; ACTION uses them, COMBO is a joint attack on one target), OPEN (a chest), CAP (capture a
Bound Majin from an adjacent square), RETURN (send a summoned Majin back), ITEM (one inventory for
the party), STATUS, WAIT (end the turn and choose the facing; a unit that waits before moving or
acting keeps those for the leader's turn). Hits from the side or behind do more damage.

**The battle screen [18]**: the turn order along the bottom (some skills change it), the terrain
height (affects movement and ranges; "6h" at the top right), PP, Poison Points (pays for
summoning Majin).

**Majin [24-26]**: capture (Overkill HP, then Bound, then CAP; a Majin ally cannot capture), large
Majin (2 squares: captured by two units in an L, flanking, or one on each side, pincer),
summoning (a summon skill; the Majin must be set at the Traviata House; Turn = turns before it
leaves, Cost = PP each turn on the field), the five kinds: Starving (weak to Strike, strong
against Slash and Pierce), Wretched (strong against physical, weak to magic, uses status
attacks), Howling (beasts, many weak to magic), Dreadful (strong with Air, weak to Pierce, many
fly), Infernal (rulers of other dimensions). Completing the Lexicon may be rewarded.

**Equipment [32-33]**: up to three weapons, one armour, two accessories; some have a level
requirement; not changeable in battle; items must be moved into the party's inventory in town.
Weapon table: type, range and turn-order weight (Sword: slash, 1, many skills, light; Greatsword:
slash, 1, strong, heavy; Rapier: pierce, 1, weak, many skills, lightest; Axe: strike, 1, strong,
a little heavy; Mace: strike, 1, medium; Hammer: strike, 1, strong, heavy; Spear: pierce, 1-2;
Shortbow: pierce, 2-4, light; Longbow: pierce, 2-5, heavier; Librum: strike, 1, good for fire,
air, dark; Staff: strike, 1, good for water, earth, light). Armour: light (more movement, many
skills), medium, heavy (most defence, very resistant to slash and pierce, slows a lot), robes
(least physical, most magic defence, healing and support skills). Accessories: helms (physical
resistance), hats (INT, MND), necklaces (HP, status protection), rings (various, magic
resistance; two rings allowed), gloves (critical, counter, physical resistance), boots (movement,
turn order). Sold equipment with skills becomes an "Heirloom": the shop keeps the last 50 for
other tales.

**Town [34-38]**: Twilight's Rest (save, items into battle, equipment, Lexicon, Visit the
refugees: talk to them often, they may reward you), the Uzaporium (buy, sell, set skills;
limited stock), the Libertine (stories, the Stones of Fate mini-game unlocks Gallery pictures),
the Traviata House (Majin: Extract PP, Extract Skill, Sell, Buy once nothing is "???", Set
Majin; a Majin's entry lists PP, skill, item unlocked by selling, how many must be sold, prices).
Shared save data: shop items sold and the Lexicon are shared between tales and saves on one card.

**Hidden controls [2-3]**: hold R1 + Cross to speed up event scenes; Select skips battle
conversations; L1 / R1 cycle the party's units; L2 / R2 turn the view 90 degrees; R3 toggles the
camera zoom; Triangle opens the status screen (also on View Map over a unit).

## Notes for the port (not tooltips)

- The manual says the game's own OPTIONS menu has a vibration setting. The port's Vibration
  (`[Controls] vibration`, 2026-12-20) works below the game's: check the two together (the
  game's off should already send nothing).
- The reset combo (Start + Select + L1 + L2 + R1 + R2) is off in the port (beta.3).

## How it could look

A Help page beside the game's (camp menu or the F1 menu), in the OPTIONS look, with these
sections and the game's own icons drawn from its sheets; and, for the "cryptic icons" goal,
short tooltips on the Status and Equipment screens when the cursor rests on an icon (needs the
screens' icon positions: their draw calls, as for the button prompts).
