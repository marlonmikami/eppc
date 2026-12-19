/* The settings menu in the game's own look: the art of the game's OPTIONS screen and its
 * English font, read from the player's own disc (owner, 2026-12-15: the menu built from the
 * game's art and text). Nothing of the game is shipped: the files are read when the menu
 * first opens.
 *
 * - /status/sbg000.tm2: the parchment background (512 x 448 of a 512 x 512 texture);
 * - /status/sys010.tm2: the banner, the gold cursor with its line, thin lines, the
 *   scrollbar shaft and knob, the word OPTIONS;
 * - /status/sys009.tm2: the side and corner ornaments, the bottom border, the prompt bar
 *   (OK / Back / d-pad, Select: the prompt style's pictures when one is in use, so it is
 *   read again each time the menu opens), the slider pieces;
 * - /system/eng.dat + eng_pro.dat: the font (docs/HIGH_RESOLUTION.md 4.8) and the
 *   advance of each code (the game's own table, "propo" in eng_pro.h).
 *
 * Each .tm2 comes with a .uad: "UAD\0", the sprite count (big-endian u16 at +4), then
 * 32-byte records from +16: x, y, w, h, anchor x, anchor y (big-endian u16; found
 * 2026-12-15 by drawing them over the textures). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu_art.h"
#include "runtime.h"
#include "prompt_hi.h"
#include "jukebox.h"

static MenuTex g_tex[MENU_ALL_COUNT];
static uint8_t g_font[288][256];            /* eng.dat, a texel (4 bits) per byte */
static uint8_t g_adv[224];
static int g_font_ok;

static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static unsigned le16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static unsigned be16(const uint8_t *p) { return (unsigned)p[0] << 8 | (unsigned)p[1]; }

/* a 16 / 24 / 32-bit colour (PS2 alpha: 0x80 opaque) -> R G B A bytes */
static uint32_t tim2_color(const uint8_t *raw, uint32_t k, int kind) {
    if (kind == 1) {
        unsigned v = le16(raw + k * 2);
        uint32_t r = (v & 31) << 3, g = ((v >> 5) & 31) << 3, b = ((v >> 10) & 31) << 3, a = (v & 0x8000) ? 255 : 0;
        return r | g << 8 | b << 16 | a << 24;
    }
    if (kind == 2) return raw[k * 3] | (uint32_t)raw[k * 3 + 1] << 8 | (uint32_t)raw[k * 3 + 2] << 16 | 0xFF000000u;
    uint32_t a = raw[k * 4 + 3] * 2u;
    return raw[k * 4] | (uint32_t)raw[k * 4 + 1] << 8 | (uint32_t)raw[k * 4 + 2] << 16 | (a > 255 ? 255 : a) << 24;
}

/* the first picture of a TIM2 file (tools/tim2png.py has the same) */
static int tim2_decode(const uint8_t *d, uint32_t n, MenuTex *t) {
    if (n < 64 || memcmp(d, "TIM2", 4)) return 0;
    uint32_t pos = d[5] == 1 ? 128 : 16;
    if (pos + 48 > n) return 0;
    const uint8_t *h = d + pos;
    uint32_t clut_size = le32(h + 4), img_size = le32(h + 8);
    unsigned hdr = le16(h + 12), colors = le16(h + 14), clut_type = h[18], img_type = h[19];
    int w = (int)le16(h + 20), ht = (int)le16(h + 22);
    if (w <= 0 || ht <= 0 || w > 2048 || ht > 2048) return 0;
    const uint8_t *pix = h + hdr, *clut = pix + img_size;
    if ((uint64_t)pos + hdr + img_size + clut_size > n) return 0;
    uint32_t *out = (uint32_t *)malloc((size_t)w * ht * 4);
    if (!out) return 0;
    if (img_type == 4 || img_type == 5) {
        uint32_t pal[256];
        int ck = (int)(clut_type & 0x3F), nc = colors > 256 ? 256 : (int)colors;
        for (int k = 0; k < 256; k++) pal[k] = k < nc ? tim2_color(clut, (uint32_t)k, ck) : 0xFFFF00FFu;
        if (img_type == 5 && !(clut_type & 0x80) && nc >= 256) {   /* CSM1 order -> linear */
            uint32_t lin[256];
            for (int k = 0; k < 256; k++) lin[k] = pal[(k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1)];
            memcpy(pal, lin, sizeof pal);
        }
        for (int i = 0; i < w * ht; i++) {
            unsigned idx = img_type == 4 ? (pix[i >> 1] >> (4 * (i & 1))) & 15 : pix[i];
            out[i] = pal[idx & 255];
        }
    } else if (img_type >= 1 && img_type <= 3) {
        for (int i = 0; i < w * ht; i++) out[i] = tim2_color(pix, (uint32_t)i, (int)img_type);
    } else {
        free(out);
        return 0;
    }
    t->prompts = img_type == 5 ? prompt_hi_match(w, ht, pix) : 0;
    if (t->rgba && t->w == w && t->h == ht && !memcmp(t->rgba, out, (size_t)w * ht * 4)) {
        free(out);                           /* read again, the same */
        return 1;
    }
    free(t->rgba);
    t->rgba = out;
    t->w = w;
    t->h = ht;
    t->gen++;
    return 1;
}

static void uad_parse(const uint8_t *d, uint32_t n, MenuTex *t) {
    t->nspr = 0;
    if (n < 16 || memcmp(d, "UAD", 3)) return;
    unsigned count = be16(d + 4);
    for (unsigned k = 0; k < count && t->nspr < 32 && 16 + 32 * k + 12 <= n; k++) {
        const uint8_t *r = d + 16 + 32 * k;
        MenuSprite *s = &t->spr[t->nspr++];
        s->x = (int)be16(r); s->y = (int)be16(r + 2); s->w = (int)be16(r + 4); s->h = (int)be16(r + 6);
        s->ax = (int)be16(r + 8); s->ay = (int)be16(r + 10);
    }
}

static int load_tex(int which, const char *base) {
    char p[64];
    uint32_t n = 0, un = 0;
    snprintf(p, sizeof p, "%s.tm2", base);
    uint8_t *d = game_file_read(p, &n);
    snprintf(p, sizeof p, "%s.uad", base);
    uint8_t *u = game_file_read(p, &un);
    int ok = d && u && tim2_decode(d, n, &g_tex[which]);
    if (ok) uad_parse(u, un, &g_tex[which]);
    if (!ok) ep_log("menu", "%s: not read (the menu keeps its plain look)", base);
    free(d);
    free(u);
    return ok && g_tex[which].nspr > 0;
}

int menu_art_load(void) {
    static int once, ok_once;
    if (!once) {
        once = 1;
        ok_once = load_tex(MENU_BG, "/status/sbg000") & load_tex(MENU_FRAME, "/status/sys010") &
                  load_tex(MENU_BOX, "/status/ev_win2");
        uint32_t n = 0, wn = 0;
        uint8_t *f = game_file_read("/system/eng.dat", &n);
        uint8_t *w = game_file_read("/system/eng_pro.dat", &wn);
        if (f && n >= 256 * 288 / 2 && w && wn >= 224) {
            for (int i = 0; i < 256 * 288 / 2; i++) {
                g_font[0][2 * i] = f[i] & 15;
                g_font[0][2 * i + 1] = f[i] >> 4;
            }
            memcpy(g_adv, w, 224);
            g_font_ok = 1;
        } else {
            ep_log("menu", "the game's font was not read (the menu keeps its own)");
        }
        free(f);
        free(w);
        ep_log("menu", "the game's menu art %s", ok_once && g_font_ok ? "read" : "incomplete");
    }
    /* the prompt bar follows the prompt style in use: read again each time */
    int parts = load_tex(MENU_PARTS, "/status/sys009");
    return ok_once && parts && g_font_ok;
}

const MenuTex *menu_art_tex(int which) {
    return which >= 0 && which < MENU_ALL_COUNT && g_tex[which].rgba ? &g_tex[which] : NULL;
}

/* The Jukebox screen: /dmap/ev/ev107.tm2 (the theatre stage, 640 x 448) behind, and the header
 * word drawn in the style of sys010's OPTIONS (jukebox.c). Read once. */
int menu_art_jukebox(void) {
    static int tried, ok;
    /* the button icons (Square for Pause): sysicn, the game's icon sheet, read again each
     * time as sys009 for the prompt style in use */
    if (tried && ok) {
        if (load_tex(MENU_JB_ICONS, "/status/sysicn")) g_tex[MENU_JB_ICONS].gen++;
        return ok;
    }
    if (tried) return ok;
    tried = 1;
    if (!menu_art_load()) { ep_log("menu", "the Jukebox screen: the menu art is not there"); return 0; }
    uint32_t n = 0;
    uint8_t *d = game_file_read("/dmap/ev/ev107.tm2", &n);
    int bg = d && tim2_decode(d, n, &g_tex[MENU_JB_BG]);
    free(d);
    if (bg) g_tex[MENU_JB_BG].gen++;
    int word = jukebox_header_word_rgba(&g_tex[MENU_FRAME], &g_tex[MENU_JB_WORD]);
    /* the camp menus' list pieces (the Equip screen, GS dump ws_rest_05): sys024 the dark window
     * (sprite 0) and the gold arrow (5), sys020 the blue bar under the chosen row (7) */
    int list = load_tex(MENU_JB_WIN, "/status/sys024") & load_tex(MENU_JB_BAR, "/status/sys020");
    if (list) { g_tex[MENU_JB_WIN].gen++; g_tex[MENU_JB_BAR].gen++; }
    int icons = load_tex(MENU_JB_ICONS, "/status/sysicn");
    if (icons) g_tex[MENU_JB_ICONS].gen++;
    else ep_log("menu", "the Jukebox screen: the button icons were not read (no Pause prompt)");
    ok = bg && word && list;
    ep_log("menu", "the Jukebox screen's art: background %s, word %s, list %s", bg ? "read" : "NOT read",
           word ? "drawn" : "NOT drawn", list ? "read" : "NOT read");
    return ok;
}

int menu_art_gallery(void) {
    static int tried, ok;
    int jb = menu_art_jukebox();
    if (tried) return ok && jb;
    tried = 1;
    ok = jb && gallery_header_word_rgba(&g_tex[MENU_FRAME], &g_tex[MENU_GAL_WORD]);
    ep_log("menu", "the Gallery's frame: %s", ok ? "ready" : "NOT ready");
    return ok;
}

int menu_art_card(void) {
    static int tried, ok;
    int jb = menu_art_jukebox();
    if (tried) return ok && jb;
    tried = 1;
    ok = jb && card_header_word_rgba(0, &g_tex[MENU_FRAME], &g_tex[MENU_LOAD_WORD]) &&
         card_header_word_rgba(1, &g_tex[MENU_FRAME], &g_tex[MENU_SAVE_WORD]);
    ep_log("menu", "the Load / save screen's header: %s", ok ? "ready" : "NOT ready");
    return ok;
}

int menu_art_f1(void) {
    static int tried, ok;
    int jb = menu_art_jukebox();
    if (tried) return ok && jb;
    tried = 1;
    ok = jb;
    for (int i = 0; i < MENU_F1_WORD_END - MENU_F1_WORD && ok; i++)
        ok = f1_header_word_rgba(i, &g_tex[MENU_FRAME], &g_tex[MENU_F1_WORD + i]);
    ep_log("menu", "the settings menu's page headers: %s", ok ? "ready" : "NOT ready");
    return ok;
}

int menu_font_cell(int code, uint8_t out[24][24], int *advance) {
    static const uint8_t level[4] = {0, 64, 128, 255};     /* the CLUT's alpha 0, 0x20, 0x40, 0x80 */
    if (!g_font_ok || code < 0x20 || code > 0xFF) return 0;
    int k = code - 0x20, cell = k >> 1, sh = (k & 1) * 2;
    int cx = (cell % 10) * 24, cy = (cell / 10) * 24;
    for (int y = 0; y < 24; y++)
        for (int x = 0; x < 24; x++) out[y][x] = level[(g_font[cy + y][cx + x] >> sh) & 3];
    *advance = g_adv[k];
    return 1;
}
