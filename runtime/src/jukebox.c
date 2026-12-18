/* Jukebox on the title menu (owner, 2026-12-16 .. 18; docs/SOUNDTRACK.md).
 *
 * A sixth title menu entry, for a soundtrack player to come. Only in the normal menu
 * (New Game, Load Game, Options, Gallery, [Final]): never in the Prologue / Options one,
 * so not before the prologue is finished, as Gallery. With Final: New Game, Load Game,
 * Options, Gallery, Jukebox, Final at 25 px; without: the game's 28.5.
 * Setting [General] jukebox (EP_JUKEBOX), on by default; off: the title files and the
 * title code are the game's own. Decided when the title files load (the next title
 * screen after a change).
 *
 * The title files, changed as the game loads them (iop_ezmidi.c; nothing of the game is
 * shipped, the files are the player's own):
 *   /dmap/title/title.ups      the menu script. Both "if request[5] == 1 { fade te6;
 *                              fade te7 }" become "if request[5] == 1 { fade te6 } fade te7"
 *                              (same size: the game reads the archive's size), so part 7
 *                              fades in with the normal menu too
 *   /dmap/title/title_std.upl  the layout: the ribbons' y (25 px with Final), part 7
 *                              (Options again, used only by the Prologue menu) moved to
 *                              Jukebox's slot and to the sheet's empty strip (rows 222-252)
 *   /dmap/title/tit_tx01.tm2   the ribbon sheet: Jukebox lit and dark in that strip
 *                              (not yet: for now from mods/, the test version)
 * Which menu it is: the word 0x556480 (0 Prologue menu, 1 normal); Final: bits 0-4 of
 * the byte 0x4dfde8 all set.
 *
 * The title code (f_00264b38; config/code_patches.txt, set "jukebox", always on; each
 * helper does the game's own thing when this title load has no Jukebox):
 *   the cursor's count       +1
 *   request 1 (lit ribbon)   cursor + 1, but Jukebox (cursor 4) lights part 7 and Final
 *                            (cursor 5) part 5
 *   the result               Final (cursor 5) returns 4, the game's Final
 *   confirm on Jukebox       the confirm sound, then jukebox_open(); the menu stays
 * The title object is *(gp + 6524): +128 state, +132 the cursor's entry. */
#include <stdint.h>
#include <string.h>
#include "runtime.h"
#include "ps2cpu.h"

#define MENU_FLAG     0x00556480u     /* 0: the Prologue / Options menu, 1: the normal one */
#define FINAL_BITS    0x004dfde8u     /* bits 0-4: the five stories finished; all: Final */
#define TITLE_GP_OFS  6524u           /* gp + this: the title object */
#define SHEET_STRIP   225             /* Jukebox's band top in tit_tx01.tm2 (rows 222-252) */

static int g_menu;                    /* this title load has the Jukebox entry */
static int g_final;                   /* ... and Final with it */

static int final_offered(void) { return (ld8(FINAL_BITS) & 0x1f) == 0x1f; }

/* ---- the menu script: part 7 fades in with the normal menu ------------------------ */
static uint32_t rd32le(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int patch_ups(uint8_t *b, uint32_t n) {
    static const uint32_t at[2] = {764, 1154};       /* the two "if request[5] == 1" blocks */
    if (n != 2026) return 0;
    for (int k = 0; k < 2; k++) {
        const uint8_t *p = b + at[k];
        if (p[0] != 0x71 || p[2] != 5 || rd32le(p + 8) != 50 || memcmp(p + 12, "9te6_prg", 8) ||
            memcmp(p + 34, "9te7_opt2", 9) || p[57] != 0x72) return 0;
    }
    for (int k = 0; k < 2; k++) {
        uint8_t *p = b + at[k], f6[22], f7[23], end[5];
        memcpy(f6, p + 12, 22); memcpy(f7, p + 34, 23); memcpy(end, p + 57, 5);
        p[8] = 27; p[9] = p[10] = p[11] = 0;          /* the block: fade te6 + its end */
        memcpy(p + 12, f6, 22); memcpy(p + 34, end, 5); memcpy(p + 39, f7, 23);
    }
    return 1;
}

/* ---- the layout: the ribbons' places, part 7 as Jukebox ---------------------------- */
/* a part's record: its name, then (e = the end of the name) bounding box at e+12 (x, y,
 * z min, then max), 4 vertices of 12 bytes at e+40, a second bounding box at e+176, the
 * vertices' v at e+228 + 20k; texture row = (1 + v) * 256 */
static float rdf(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
static void wrf(uint8_t *p, float f) { memcpy(p, &f, 4); }

static uint32_t part_at(const uint8_t *b, uint32_t n, const char *name) {
    size_t l = strlen(name) + 1;
    for (uint32_t k = 14000; k + l + 248 <= n; k++)
        if (!memcmp(b + k, name, l)) return k + (uint32_t)l;
    return 0;
}

static void part_move(uint8_t *b, uint32_t e, float top) {
    float dy = top - rdf(b + e + 28);                 /* the bounding box's max y: the quad's top edge */
    for (uint32_t box = e + 12; box <= e + 176; box += 164) {
        wrf(b + box + 4, rdf(b + box + 4) + dy);
        wrf(b + box + 16, rdf(b + box + 16) + dy);
    }
    for (int v = 0; v < 4; v++) wrf(b + e + 44 + 12 * v, rdf(b + e + 44 + 12 * v) + dy);
}

static int patch_upl(uint8_t *b, uint32_t n, int final) {
    static const char *const order[6] = {"tx1_nwg", "tx2_ldg", "tx3_opt", "tx4_bns", "tx7_opt2", "tx5_fnl"};
    uint32_t e[6];
    if (n != 19281) return 0;
    for (int k = 0; k < 6; k++) {
        e[k] = part_at(b, n, order[k]);
        if (!e[k]) return 0;
    }
    /* the game's own places: New Game's top at -12.48, 28.5 a slot */
    float t0 = rdf(b + e[0] + 28), t3 = rdf(b + e[3] + 28);
    if (t0 > -12.3f || t0 < -12.7f || t3 > -97.8f || t3 < -98.2f) return 0;
    float step = final ? 25.0f : 28.5f;
    for (int k = 0; k < (final ? 6 : 5); k++) part_move(b, e[k], -12.48f - step * (float)k);
    /* part 7's texture rows: Jukebox's band in the sheet */
    float lo = 1e9f;
    for (int k = 0; k < 4; k++) { float v = rdf(b + e[4] + 228 + 20 * k); if (v < lo) lo = v; }
    for (int k = 0; k < 4; k++) {
        uint8_t *v = b + e[4] + 228 + 20 * k;
        wrf(v, (SHEET_STRIP - 0.5f) / 256.0f - 1.0f + (rdf(v) - lo));
    }
    return 1;
}

/* ---- the files, as the game loads them (iop_ezmidi.c, before they reach EE memory) --- */
void jukebox_title_file(const char *path, uint32_t pos, uint8_t *buf, uint32_t n) {
    if (pos || _strnicmp(path, "/dmap/title/", 12)) return;
    const char *f = path + 12;
    if (!_stricmp(f, "title.ups")) {               /* the first of the three: decided here */
        int on = config_bool("General", "jukebox");
        uint32_t menu = ld32(MENU_FLAG);
        g_final = final_offered();
        g_menu = on && menu != 0 && patch_ups(buf, n);
        ep_log("jukebox", "title menu: Jukebox %s (setting %s, menu flag %u, Final %s)",
               g_menu ? "shown" : "not shown", on ? "on" : "off", menu, g_final ? "yes" : "no");
        if (on && menu && !g_menu) ep_log("jukebox", "title.ups is not the one expected: no Jukebox");
    } else if (!_stricmp(f, "title_std.upl") && g_menu) {
        if (!patch_upl(buf, n, g_final)) {
            g_menu = 0;
            ep_log("jukebox", "title_std.upl is not the one expected: no Jukebox entry (part 7 shows at its place)");
        }
    }
}

/* ---- the title code's helpers (config/code_patches.txt, set "jukebox") -------------- */
static uint32_t lit_of(uint32_t cursor) {
    if (!g_menu) return cursor + 1;
    return cursor == 4 ? 7 : cursor == 5 ? 5 : cursor + 1;
}

/* the item count, 0x00264cec */
uint32_t jukebox_title_count(uint32_t game_count) { return game_count + (uint32_t)g_menu; }

/* request 1 for the cursor's entry, 0x00264f00 and 0x00264f48 */
uint32_t jukebox_title_lit(uint32_t cursor) { return lit_of(cursor); }

/* the normal menu built (0x00264d40, a2 = request 1): the entry kept within this load's
 * count first (the setting or Final may have changed since the last title screen) */
void jukebox_title_cursor(Cpu *c) {
    uint32_t t = ld32(c->r[28].uw[0] + TITLE_GP_OFS), cur = ld32(t + 132);
    uint32_t last = 3u + (uint32_t)final_offered() + (uint32_t)g_menu;
    if (cur > last) { st32(t + 132, last); cur = last; }
    c->r[6].ud[0] = lit_of(cur);
}

/* the result the title returns (0x00264ea4): the game's numbers */
uint32_t jukebox_title_result(uint32_t cursor) { return g_menu && cursor == 5 ? 4 : cursor; }

/* confirm, after its sound (0x00264e90): 1 when it was Jukebox (the menu stays) */
int jukebox_title_chosen(Cpu *c) {
    if (!g_menu) return 0;
    uint32_t t = ld32(c->r[28].uw[0] + TITLE_GP_OFS);
    if (ld32(t + 132) != 4) return 0;
    ep_log("jukebox", "Jukebox chosen (the player is not there yet: the menu stays)");
    return 1;
}
