/* Monster info while targeting (owner, 2026-12-12; docs/TARGET_INFO.md).
 *
 * In battle, triangle on a unit opens its STATUS screen from the free cursor, but did
 * nothing while choosing the target of an attack or skill. Here triangle there opens the
 * same screen the same way the free cursor does, and targeting goes on when it closes.
 *
 * The first piece of the targeted decomp: readable C that calls the recompiled game's
 * own functions, named below. Five code patches (config/code_patches.txt, set
 * "target_info") call in here:
 *   target_info_buttons   attack and skill targeting's read of the pressed buttons
 *   target_info_combo_buttons  the same in combo targeting
 *   target_info_input     right after the input object's copy of the pad block
 *   target_info_tree      the battle UI tree's draw
 *   target_info_popped    the controller deleting a finished state record
 *
 * How the game does it (found 2026-12-12, rec13):
 *   battle controller   a global object; a stack of state records (pointers) at +80 ..
 *                       +84; each frame only the top record runs (f_00147578)
 *   state record        +0 type (its +8: the run function), +4 the state number,
 *                       +8 status (-2: finished, popped by the controller)
 *   state 4             the battle's main state (free cursor: f_00148868)
 *   states 7, 8, 11     choosing the target of an attack, a skill, a combo; the input of
 *                       7 and 8 is f_0011bd30, of 11 f_0011fac8, both in another update
 *                       chain, reading the input object's copy of the pad
 *   state 20            STATUS; the unit it shows is at controller+132
 *   free cursor's triangle (0x00148d64): sound 1, controller+132 = cast(unit),
 *                       record = new(12), init, +4 = 20, +0 = type 20, push */
#include <stdint.h>
#include <string.h>
#include "runtime.h"

/* ---- the game's names (Eternal Poison USA, SLUS-21779) ---------------------------- */
#define BATTLE_CONTROLLER   0x0042f1d0u   /* the battle's state stack */
#define CTRL_STACK_BEGIN    80
#define CTRL_STACK_END      84
#define CTRL_UI_TREE        100           /* the root of the battle's UI tree (menus, banners) */
#define CTRL_STATUS_UNIT    132           /* the unit STATUS shows */
#define FIELD_PTR           0x00552c24u   /* the battle map (tiles) */
#define FIELD_TILES         4
#define FIELD_WIDTH         16
#define FIELD_HEIGHT        20
#define TILE_SIZE           160
#define TILE_UNITS          136           /* a list: +4 its head node, +8 count; node +8 next,
                                           * +16 the unit */
#define BANNER_TYPE         0x004f59c8u   /* a UI tree node: the targeting banner (SKILL,
                                           * ATTACK!, COMBO) */
#define PROMPT_TYPE         0x004f59e8u   /* a UI tree node: a button prompt line (combo
                                           * targeting) */
#define NODE_FLAGS          20            /* a UI tree node's flags; bit 1: shown (passed to
                                           * its children) */
#define NODE_SHOWN          0x2
#define STATE_ATTACK_TARGET 7             /* choosing the target of an attack */
#define STATE_SKILL_TARGET  8             /* ... of a skill */
#define STATE_COMBO_TARGET  11            /* ... of a combo */
#define STATE_STATUS        20
#define STATE_STATUS_TYPE   0x004f5ac0u
#define BTN_TRIANGLE        0x10
#define PAD_BLOCK_BYTES     30

void f_00196438(Cpu *c);   /* play a menu sound (a0: 1 confirm, 3 cancel) */
void f_00376080(Cpu *c);   /* a0: pointer to a unit reference -> the unit as STATUS takes it */
void f_00343e48(Cpu *c);   /* operator new (a0: bytes) */
void f_00147dc8(Cpu *c);   /* a state record's base constructor (a0) */
void f_00147448(Cpu *c);   /* push a state record (a0: controller, a1: record) */

/* ---- calling the game from here -------------------------------------------------- */
/* The patches run in the middle of a game function: every register it holds must
 * survive. The called function gets the stack below a margin under sp. */
typedef struct { U128 r[32]; U128 hi, lo; FReg f[32]; FReg facc; uint32_t fcr31, sa; } Saved;

static void save(Cpu *c, Saved *s) {
    memcpy(s->r, c->r, sizeof s->r);
    s->hi = c->hi; s->lo = c->lo;
    memcpy(s->f, c->f, sizeof s->f);
    s->facc = c->facc; s->fcr31 = c->fcr31; s->sa = c->sa;
}
static void restore(Cpu *c, const Saved *s) {
    memcpy(c->r, s->r, sizeof s->r);
    c->hi = s->hi; c->lo = s->lo;
    memcpy(c->f, s->f, sizeof s->f);
    c->facc = s->facc; c->fcr31 = s->fcr31; c->sa = s->sa;
}
/* fn(a0, a1) -> v0; registers as they were except the scratch stack (callers save
 * and restore around a whole sequence) */
static uint32_t call2(Cpu *c, void (*fn)(Cpu *), uint32_t a0, uint32_t a1) {
    c->r[4].sd[0] = (int32_t)a0;
    c->r[5].sd[0] = (int32_t)a1;
    c->r[31].ud[0] = 0;
    fn(c);
    return c->r[2].uw[0];
}

/* ---- the controller's state stack ---------------------------------------------- */
static int state_at(int from_top) {
    uint32_t b = ld32(BATTLE_CONTROLLER + CTRL_STACK_BEGIN), e = ld32(BATTLE_CONTROLLER + CTRL_STACK_END);
    if (!b || e <= b || (e - b) / 4 <= (uint32_t)from_top || (e - b) / 4 > 64) return -1;
    uint32_t rec = ld32(e - 4u * (uint32_t)(from_top + 1));
    return rec ? (int)ld32(rec + 4) : -1;
}
static int is_targeting(int state) {
    return state == STATE_ATTACK_TARGET || state == STATE_SKILL_TARGET || state == STATE_COMBO_TARGET;
}
/* STATUS opened from targeting is on top */
static int status_over_targeting(void) {
    return state_at(0) == STATE_STATUS && is_targeting(state_at(1));
}

/* the unit standing on the map tile at pos (guest pointer to x, y), 0 for none */
static uint32_t unit_at(uint32_t pos) {
    uint32_t field = ld32(FIELD_PTR);
    if (!field || !pos) return 0;
    int32_t w = (int32_t)ld32(field + FIELD_WIDTH), h = (int32_t)ld32(field + FIELD_HEIGHT);
    int32_t x = (int32_t)ld32(pos), y = (int32_t)ld32(pos + 4);
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x >= w || y >= h) return 0;   /* the game clamps; off the map: none */
    uint32_t list = ld32(field + FIELD_TILES) + (uint32_t)(y * w + x) * TILE_SIZE + TILE_UNITS;
    if (!ld32(list + 8)) return 0;
    uint32_t head = ld32(list + 4), first = ld32(head + 8);
    return first != head ? ld32(first + 16) : 0;
}

/* the STATUS record we pushed and what controller+132 held before: while targeting, +132
 * is the unit taking its turn (the attacker); STATUS needs the shown unit there, so the
 * attacker is put back when our record is popped (left as the target, the attack that
 * followed was the enemy's: "attacked, missed") */
static uint32_t g_status_rec, g_turn_unit;

/* STATUS for this unit, as the free cursor opens it; 1 when opened */
static int open_status(Cpu *c, uint32_t unit) {
    Saved s;
    save(c, &s);
    uint32_t sp = c->r[29].uw[0];
    uint32_t ref = sp - 64;                       /* a unit reference, as the game passes it */
    c->r[29].sd[0] = (int32_t)(sp - 256);         /* the called functions' stack below it */
    st32(ref, unit);
    uint32_t shown = call2(c, f_00376080, ref, 0);
    int ok = 0;
    if (shown) {
        call2(c, f_00196438, 1, 0);
        uint32_t turn_unit = ld32(BATTLE_CONTROLLER + CTRL_STATUS_UNIT);
        st32(BATTLE_CONTROLLER + CTRL_STATUS_UNIT, shown);
        uint32_t rec = call2(c, f_00343e48, 12, 0);
        if (rec) {
            call2(c, f_00147dc8, rec, 0);
            st32(rec + 4, STATE_STATUS);
            st32(rec + 0, STATE_STATUS_TYPE);
            call2(c, f_00147448, BATTLE_CONTROLLER, rec);
            g_status_rec = rec;
            g_turn_unit = turn_unit;
            ok = 1;
        }
    }
    restore(c, &s);
    return ok;
}

/* a targeting input has just read the pressed buttons into register reg; pos points at the
 * targeted map position (x, y) */
static void on_pressed(Cpu *c, int reg, uint32_t pos) {
    if (!(c->r[reg].uw[0] & BTN_TRIANGLE)) return;
    uint32_t unit = unit_at(pos);
    static uint32_t last_unit = 1;
    if (unit != last_unit) {
        ep_log("target_info", "triangle while targeting (state %d): position %d,%d, unit %08x", state_at(0),
               (int)ld32(pos), (int)ld32(pos + 4), unit);
        last_unit = unit;
    }
    if (unit && open_status(c, unit)) c->r[reg].ud[0] = 0;   /* the press is used: no cross or circle */
}

/* attack and skill targeting (f_0011bd30) has just read the pressed buttons into t6; s2
 * points at the targeted map position */
void target_info_buttons(Cpu *c) {
    int st = state_at(0);
    if (st == STATE_ATTACK_TARGET || st == STATE_SKILL_TARGET) on_pressed(c, 14, c->r[18].uw[0]);
}

/* combo targeting (f_0011fac8) has just read the pressed buttons into t2; t4 is the battle
 * HUD's cursor object (*0x00552d58 +124), the targeted map position at its +32 */
void target_info_combo_buttons(Cpu *c) {
    if (state_at(0) == STATE_COMBO_TARGET) on_pressed(c, 10, c->r[12].uw[0] + 32u);
}

/* the controller is about to delete a finished state record (s0): ours puts the turn's
 * unit back */
void target_info_popped(Cpu *c) {
    if (!g_status_rec || c->r[16].uw[0] != g_status_rec) return;
    st32(BATTLE_CONTROLLER + CTRL_STATUS_UNIT, g_turn_unit);
    g_status_rec = 0;
}

/* the battle's UI tree (controller+100) is about to be drawn (f_003133e8, a0 the list;
 * the function also draws each node's children, the list at node+180). Two kinds of
 * top-level node of targeting are drawn after STATUS, so over it: the banner (SKILL,
 * ATTACK!, COMBO; its two halves its children) and, in combo targeting, the button prompt
 * line ("Select / L1 R1 Enemy / OK / Back", drawn by the node's callback at +188). The rest
 * of the tree the game hides under STATUS itself. While STATUS opened from targeting is on
 * top their "shown" flag is cleared (neither they nor their children are then drawn), and
 * set again when targeting is back. Hiding the whole tree instead also stopped its
 * updates: the target's card came back stale, then slid in again */
static const uint32_t k_hide_types[] = { BANNER_TYPE, PROMPT_TYPE };
static uint32_t g_hidden[8];
static int g_hidden_n, g_hiding;

void target_info_tree(Cpu *c) {
    uint32_t root = ld32(BATTLE_CONTROLLER + CTRL_UI_TREE);
    if (!root || c->r[4].uw[0] != root) return;
    if (!status_over_targeting()) {
        for (int k = 0; k < g_hidden_n; k++)
            st32(g_hidden[k] + NODE_FLAGS, ld32(g_hidden[k] + NODE_FLAGS) | NODE_SHOWN);
        g_hidden_n = 0;
        g_hiding = 0;
        return;
    }
    if (g_hiding) return;
    g_hiding = 1;
    uint32_t head = ld32(root + 4), e = ld32(head);
    for (int k = 0; e && e != head && k < 256 && g_hidden_n < 8; k++, e = ld32(e)) {
        uint32_t node = ld32(e + 8), type = node ? ld32(node) : 0;
        int hide = 0;
        for (unsigned t = 0; t < sizeof k_hide_types / sizeof *k_hide_types; t++) hide |= type == k_hide_types[t];
        if (hide && (ld32(node + NODE_FLAGS) & NODE_SHOWN)) {
            st32(node + NODE_FLAGS, ld32(node + NODE_FLAGS) & ~(uint32_t)NODE_SHOWN);
            g_hidden[g_hidden_n++] = node;
        }
    }
}

/* the input object (s0) has just copied the pad block to s0+12: while STATUS opened from
 * targeting is on top, targeting sees no buttons (STATUS reads the pad block itself) */
void target_info_input(Cpu *c) {
    if (!status_over_targeting()) return;
    uint32_t copy = c->r[16].uw[0] + 12u;
    for (uint32_t k = 0; k < PAD_BLOCK_BYTES; k += 2) st16(copy + k, 0);
}
