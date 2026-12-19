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
 *   /dmap/title/tit_tx01.tm2   the ribbon sheet: Jukebox lit and dark drawn in that strip
 *                              (below, "the ribbon"; a sheet whose strip is not empty, e.g.
 *                              one of the player's own in mods/, is left as it is)
 * Which menu it is: the word 0x556480 (0 Prologue menu, 1 normal); Final: bits 0-4 of
 * the byte 0x4dfde8 all set.
 *
 * The title code (f_00264b38; config/code_patches.txt, set "jukebox", always on; each
 * helper does the game's own thing when this title load has no Jukebox):
 *   the cursor's count       +1
 *   request 1 (lit ribbon)   cursor + 1, but Jukebox (cursor 4) lights part 7 and Final
 *                            (cursor 5) part 5
 *   the result               Final (cursor 5) returns 4, the game's Final
 *   confirm on Jukebox       the confirm sound, then the Jukebox screen opens; the menu
 *                            stays under it and goes on when the screen closes
 * The title object is *(gp + 6524): +128 state, +132 the cursor's entry, +140 the idle
 * countdown (3600 frames from the last press in the menu loop, state 201; at 0 the title
 * goes to its demo movie: held at 3600 while the Jukebox screen is open).
 *
 * The Jukebox screen (below, "the screen"): drawn by the port (overlay.cpp) over the title
 * screen, which keeps running (its music, the game's sound system for the player to come);
 * the game gets no buttons while it is open. The look of the game's OPTIONS screen: ev107
 * (the theatre stage) behind, the OPTIONS banner and corners sliding in as the game's do,
 * JUKEBOX in the OPTIONS lettering. Circle (or Esc) closes it. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <windows.h>
#include "runtime.h"
#include "ps2cpu.h"
#include "jukebox_word.h"
#include "jukebox_header_word.h"
#include "gallery_header_word.h"
#include "load_header_word.h"
#include "save_header_word.h"
#include "f1_controls_header_word.h"
#include "f1_video_header_word.h"
#include "f1_audio_header_word.h"
#include "f1_general_header_word.h"
#include "f1_about_header_word.h"
#include "jukebox.h"
#include "pad_script.h"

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

/* ---- the ribbon -------------------------------------------------------------------
 * tit_tx01.tm2: 512 x 256, 8-bit, a 256-colour palette (32-bit, alpha 0-255, CSM1
 * order); lit ribbons in columns 0-255, dark ones in 256-511, each band 30 rows from 3
 * rows above its top (New Game 33, Load Game 65, Options 96, Gallery 128, Final 161,
 * Prologue 192); rows 222-255 empty. From the prototype (2026-12-18, docs/SOUNDTRACK.md
 * "Drawing the ribbon"):
 * 1. the empty bar: the five ribbons with their own words (Load Game left out: its "Game"
 *    sits where New Game's does) lined up on their ends, and per pixel the largest group
 *    that agrees (all channels within 4) averaged; pixels where none agree, from the row
 * 2. what is left of letters inside the opaque bar (columns 45-179) found against a smooth
 *    of the bar and filled in from around
 * 3. the word (jukebox_word.h) over it as its own layer: white over an amber glow on the
 *    lit side, near-white on the dark one
 * 4. each pixel the nearest palette colour (premultiplied): the palette and the other
 *    ribbons stay as they are */
#define RW 250                        /* the band */
#define RH 30
#define SHEET_W 512
#define SHEET_H 256

typedef struct { float c[RH][RW][4]; } Band;

static int g_pal_lin[256];            /* pixel value -> palette entry (CSM1) */

static int reflect(int i, int n) {    /* scipy's "reflect": d c b a | a b c d | d c b a */
    while (i < 0 || i >= n) i = i < 0 ? -i - 1 : 2 * n - i - 1;
    return i;
}

/* separable Gaussian (scipy gaussian_filter: radius 4 sigma, reflect) of a RH x RW plane */
static void gauss(const float *in, float *out, float sy, float sx) {
    float tmp[RH * RW], ky[64], kx[64];
    int ry = (int)(4.0f * sy + 0.5f), rx = (int)(4.0f * sx + 0.5f);
    float s = 0;
    for (int k = -ry; k <= ry; k++) s += ky[k + ry] = expf(-0.5f * (float)(k * k) / (sy * sy));
    for (int k = -ry; k <= ry; k++) ky[k + ry] /= s;
    s = 0;
    for (int k = -rx; k <= rx; k++) s += kx[k + rx] = expf(-0.5f * (float)(k * k) / (sx * sx));
    for (int k = -rx; k <= rx; k++) kx[k + rx] /= s;
    for (int y = 0; y < RH; y++)
        for (int x = 0; x < RW; x++) {
            float a = 0;
            for (int k = -ry; k <= ry; k++) a += ky[k + ry] * in[reflect(y + k, RH) * RW + x];
            tmp[y * RW + x] = a;
        }
    for (int y = 0; y < RH; y++)
        for (int x = 0; x < RW; x++) {
            float a = 0;
            for (int k = -rx; k <= rx; k++) a += kx[k + rx] * tmp[y * RW + reflect(x + k, RW)];
            out[y * RW + x] = a;
        }
}

/* 3 x 3 mean (scipy uniform_filter size 3, reflect) */
static void box3(const float *in, float *out) {
    for (int y = 0; y < RH; y++)
        for (int x = 0; x < RW; x++) {
            float a = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) a += in[reflect(y + dy, RH) * RW + reflect(x + dx, RW)];
            out[y * RW + x] = a / 9.0f;
        }
}

static void sheet_rgba(const uint8_t *pix, const uint8_t *pal, int x, int y, float out[4]) {
    const uint8_t *e = pal + 4 * g_pal_lin[pix[y * SHEET_W + x]];
    for (int k = 0; k < 4; k++) out[k] = e[k];
}

/* 1. the empty bar of one side (x0: 0 lit, 256 dark) */
static void bar_clean(const uint8_t *pix, const uint8_t *pal, int x0, Band *out) {
    static const int tops[5] = {33, 96, 128, 161, 192};
    static float S[5][RH][RW][4];
    for (int t = 0; t < 5; t++) {
        float best = 1e30f; int by = 0, bx = 0;
        for (int dy = -6; dy <= 6; dy++)
            for (int dx = -4; dx <= 4; dx++) {
                int y = tops[t] - 3 + dy, x = x0 + dx;
                if (y < 0 || y + RH > SHEET_H || x < 0 || x + RW > SHEET_W) continue;
                double e = 0;
                for (int r = 0; r < RH; r++)
                    for (int c = 0; c < RW; c++) {
                        if (c >= 40 && c < 212) continue;          /* the ends only */
                        float a[4], b[4];
                        sheet_rgba(pix, pal, x + c, y + r, a);
                        sheet_rgba(pix, pal, x0 + c, 30 + r, b);   /* New Game's band */
                        for (int k = 0; k < 4; k++) e += fabsf(a[k] - b[k]);
                    }
                if (e < best) { best = (float)e; by = dy; bx = dx; }
            }
        for (int r = 0; r < RH; r++)
            for (int c = 0; c < RW; c++) sheet_rgba(pix, pal, x0 + bx + c, tops[t] - 3 + by + r, S[t][r][c]);
    }
    static uint8_t hole[RH][RW];
    for (int r = 0; r < RH; r++)
        for (int c = 0; c < RW; c++) {
            int agree[5] = {0}, bi = 0;
            for (int i = 0; i < 5; i++) {
                for (int j = 0; j < 5; j++) {
                    float d = 0;
                    for (int k = 0; k < 4; k++) d = fmaxf(d, fabsf(S[i][r][c][k] - S[j][r][c][k]));
                    agree[i] += d <= 4.0f;
                }
                if (agree[i] > agree[bi]) bi = i;
            }
            float sum[4] = {0}; int n = 0;
            for (int j = 0; j < 5; j++) {
                float d = 0;
                for (int k = 0; k < 4; k++) d = fmaxf(d, fabsf(S[bi][r][c][k] - S[j][r][c][k]));
                if (d <= 4.0f) { for (int k = 0; k < 4; k++) sum[k] += S[j][r][c][k]; n++; }
            }
            for (int k = 0; k < 4; k++) out->c[r][c][k] = sum[k] / (float)n;
            hole[r][c] = agree[bi] < 2;
        }
    for (int r = 0; r < RH; r++)
        for (int c = 0; c < RW; c++) {
            if (!hole[r][c]) continue;
            int l = c - 1, h = c + 1;
            while (l >= 0 && hole[r][l]) l--;
            while (h < RW && hole[r][h]) h++;
            if (l < 0 || h >= RW) continue;
            float wl = (float)(h - c) / (float)(h - l);
            for (int k = 0; k < 4; k++) out->c[r][c][k] = wl * out->c[r][l][k] + (1 - wl) * out->c[r][h][k];
        }
}

/* 2. letter traces inside the opaque bar filled in from around */
static void bar_heal(Band *b, float thr) {
    static float rgb[3][RH * RW], num[RH * RW], den[RH * RW], sm[3][RH * RW], tmp[RH * RW];
    static uint8_t opaque[RH * RW], inside[RH * RW], zone[RH * RW], bad[RH * RW], bad2[RH * RW], good[RH * RW];
    for (int i = 0; i < RH * RW; i++) {
        for (int k = 0; k < 3; k++) rgb[k][i] = b->c[i / RW][i % RW][k];
        opaque[i] = b->c[i / RW][i % RW][3] >= 250.0f;
    }
    for (int y = 0; y < RH; y++)                       /* erosion (a cross; outside: not) */
        for (int x = 0; x < RW; x++) {
            int i = y * RW + x;
            inside[i] = opaque[i] && y > 0 && y < RH - 1 && x > 0 && x < RW - 1 &&
                        opaque[i - RW] && opaque[i + RW] && opaque[i - 1] && opaque[i + 1];
            zone[i] = inside[i] && x >= 45 && x < 180;
        }
    memset(bad, 0, sizeof bad);
    for (int it = 0; it < 4; it++) {
        for (int i = 0; i < RH * RW; i++) tmp[i] = inside[i] && !bad[i];
        gauss(tmp, den, 1.5f, 4.0f);
        for (int k = 0; k < 3; k++) {
            float m[RH * RW];
            for (int i = 0; i < RH * RW; i++) m[i] = rgb[k][i] * tmp[i];
            gauss(m, num, 1.5f, 4.0f);
            for (int i = 0; i < RH * RW; i++) sm[k][i] = num[i] / fmaxf(den[i], 1e-6f);
        }
        for (int i = 0; i < RH * RW; i++) {
            float dev = 0;
            for (int k = 0; k < 3; k++) dev = fmaxf(dev, fabsf(rgb[k][i] - sm[k][i]));
            bad[i] = zone[i] && dev > thr;
        }
    }
    for (int y = 0; y < RH; y++)                       /* dilation (a cross), within the zone */
        for (int x = 0; x < RW; x++) {
            int i = y * RW + x;
            bad2[i] = zone[i] && (bad[i] || (y > 0 && bad[i - RW]) || (y < RH - 1 && bad[i + RW]) ||
                                  (x > 0 && bad[i - 1]) || (x < RW - 1 && bad[i + 1]));
        }
    int nbad = 0;
    for (int i = 0; i < RH * RW; i++) { bad[i] = bad2[i]; good[i] = opaque[i] && !bad[i]; nbad += bad[i]; }
    for (int it = 0; it < 60; it++) {
        static float out[3][RH * RW];
        for (int i = 0; i < RH * RW; i++) tmp[i] = good[i];
        box3(tmp, den);
        for (int k = 0; k < 3; k++) {
            float m[RH * RW];
            for (int i = 0; i < RH * RW; i++) m[i] = rgb[k][i] * good[i];
            box3(m, out[k]);
        }
        int left = 0;
        static uint8_t fill[RH * RW];
        for (int i = 0; i < RH * RW; i++) fill[i] = den[i] > 0.1f && !good[i] && bad[i];
        for (int i = 0; i < RH * RW; i++)
            if (fill[i]) { for (int k = 0; k < 3; k++) rgb[k][i] = out[k][i] / fmaxf(den[i], 1e-6f); good[i] = 1; }
        for (int i = 0; i < RH * RW; i++) left += bad[i] && !good[i];
        if (!left) break;
    }
    for (int k = 0; k < 3; k++) {
        gauss(rgb[k], tmp, 0.7f, 0.7f);
        for (int i = 0; i < RH * RW; i++) if (bad[i]) rgb[k][i] = tmp[i];
    }
    for (int i = 0; i < RH * RW; i++)
        for (int k = 0; k < 3; k++) b->c[i / RW][i % RW][k] = rgb[k][i];
    (void)nbad;
}

/* 3. the word over the bar */
static void lay_word(Band *b, int lit) {
    static const float fill_lit[3] = {254.20f, 253.72f, 254.40f}, glow[3] = {133.47f, 73.40f, 23.04f};
    static const float strength = 3.1532f, sigma = 1.1668f, gam = 1.01986f;
    static float cov[RH * RW], g[RH * RW];
    for (int i = 0; i < RH * RW; i++) cov[i] = k_jukebox_word[i / RW][i % RW] / 255.0f;
    if (lit) {
        gauss(cov, g, sigma, sigma);
        for (int i = 0; i < RH * RW; i++) g[i] = fminf(fmaxf(strength * g[i], 0.0f), 1.0f);
    } else memset(g, 0, sizeof g);
    for (int i = 0; i < RH * RW; i++) {
        float *px = b->c[i / RW][i % RW];
        float cc = lit ? powf(cov[i], gam) : cov[i];
        float at = cc + g[i] * (1 - cc), ab = px[3] / 255.0f, a = at + ab * (1 - at);
        for (int k = 0; k < 3; k++) {
            float f = lit ? fill_lit[k] : 250.0f;
            float ct = (f * cc + glow[k] * g[i] * (1 - cc)) / fmaxf(at, 1e-6f);
            px[k] = (ct * at + px[k] * ab * (1 - at)) / fmaxf(a, 1e-6f);
        }
        px[3] = a * 255.0f;
    }
}

/* 4. the nearest palette colour (premultiplied rgb and alpha) */
static int nearest(const uint8_t *pal, const float c[4]) {
    float a = fminf(fmaxf(c[3], 0.0f), 255.0f), best = 1e30f;
    float p[4] = {c[0] * a / 255.0f, c[1] * a / 255.0f, c[2] * a / 255.0f, a};
    int bi = 0;
    for (int v = 0; v < 256; v++) {
        const uint8_t *e = pal + 4 * g_pal_lin[v];
        float ea = e[3], d = 0;
        for (int k = 0; k < 3; k++) { float q = e[k] * ea / 255.0f - p[k]; d += q * q; }
        d += (ea - p[3]) * (ea - p[3]);
        if (d < best) { best = d; bi = v; }
    }
    return bi;
}

static int draw_ribbon(uint8_t *b, uint32_t n) {
    if (n < 16 + 48 || memcmp(b, "TIM2", 4)) return 0;
    uint32_t pos = b[5] == 1 ? 128 : 16;
    if (pos + 48 > n) return 0;
    const uint8_t *h = b + pos;
    uint32_t isz = rd32le(h + 8), hsz = (uint32_t)(h[12] | h[13] << 8), colors = (uint32_t)(h[14] | h[15] << 8);
    int ctype = h[18], itype = h[19], w = h[20] | h[21] << 8, hh = h[22] | h[23] << 8;
    if (itype != 5 || (ctype & 0x3f) != 3 || colors != 256 || w != SHEET_W || hh != SHEET_H ||
        isz != SHEET_W * SHEET_H || (uint64_t)pos + hsz + isz + 1024 > n) return 0;
    uint8_t *pix = b + pos + hsz;
    const uint8_t *pal = pix + isz;
    for (int k = 0; k < 256; k++)
        g_pal_lin[k] = (ctype & 0x80) ? k : (k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1);
    for (int y = SHEET_STRIP - 3; y < SHEET_H; y++)       /* the strip: empty in the game's sheet */
        for (int x = 0; x < SHEET_W; x++)
            if (pal[4 * g_pal_lin[pix[y * SHEET_W + x]] + 3]) {
                ep_log("jukebox", "tit_tx01.tm2: the strip at row %d is not empty: the sheet is left as it is", y);
                return 1;
            }
    static Band band;
    for (int side = 0; side < 2; side++) {
        int x0 = side ? 256 : 0;
        bar_clean(pix, pal, x0, &band);
        bar_heal(&band, side ? 5.0f : 9.0f);
        lay_word(&band, !side);
        for (int r = 0; r < RH; r++)
            for (int c = 0; c < RW; c++)
                pix[(SHEET_STRIP - 3 + r) * SHEET_W + x0 + c] = (uint8_t)nearest(pal, band.c[r][c]);
    }
    const char *dump = getenv("EP_JUKEBOX_DUMP");      /* the sheet as drawn, for checks */
    if (dump && *dump) {
        FILE *f = fopen(dump, "wb");
        if (f) { fwrite(b, 1, n, f); fclose(f); ep_log("jukebox", "sheet written to %s", dump); }
    }
    return 1;
}

/* ---- the files, as the game loads them (iop_ezmidi.c, before they reach EE memory) --- */
static void options_word_file(uint8_t *b, uint32_t n);    /* the Options screen's word, below */
static void clear_rects(uint8_t *b, uint32_t n, const char *name, const int (*r)[4], int nr);
void jukebox_title_file(const char *path, uint32_t pos, uint8_t *buf, uint32_t n) {
    if (!pos && !_strnicmp(path, "/status/sys02", 13) && config_bool("General", "improved_menus")) {
        static const int banner[][4] = {{0, 0, 256, 240}};
        static const int corners[][4] = {{128, 96, 40, 144}, {168, 96, 80, 48}, {168, 144, 64, 80}, {232, 144, 24, 48}};
        if (!_stricmp(path, "/status/sys026.tm2")) clear_rects(buf, n, "sys026.tm2", banner, 1);
        static const int bar[][4] = {{0, 0, 256, 40}, {0, 120, 104, 40}};   /* OK Back (d-pad), Select */
        if (!_stricmp(path, "/status/sys025.tm2")) clear_rects(buf, n, "sys025.tm2", corners, 4);
        if (!_stricmp(path, "/status/sys027.tm2")) clear_rects(buf, n, "sys027.tm2", bar, 2);
    }
    if (!pos && !_stricmp(path, "/status/sys009.tm2") && config_bool("General", "improved_menus")) {
        /* the Options screen's prompt bar (sprites 8 and 9: OK Back (d-pad), Select): the port's
         * instead (gallery.c); only that screen loads sys009 (the port's own menus read their own
         * copy) */
        static const int bar[][4] = {{0, 120, 256, 40}, {96, 160, 104, 40}};
        clear_rects(buf, n, "sys009.tm2", bar, 2);
    }
    if (!pos && !_stricmp(path, "/status/sys010.tm2") && config_bool("General", "improved_menus")) {
        clock_t t0 = clock();
        options_word_file(buf, n);
        static int said;
        if (!said++) ep_log("menu", "OPTIONS drawn again (%.1f ms)", (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC);
        return;
    }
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
    } else if (!_stricmp(f, "tit_tx01.tm2") && g_menu) {
        clock_t t0 = clock();
        if (!draw_ribbon(buf, n)) ep_log("jukebox", "tit_tx01.tm2 is not the one expected: the Jukebox ribbon is empty");
        else ep_log("jukebox", "the Jukebox ribbon drawn (%.1f ms)", (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC);
    }
}

static void jukebox_page_open(void);
static void list_pad(uint16_t buttons, uint16_t press);
static void play_check_end(void);
static uint32_t g_title_obj;              /* the title object while the Jukebox screen is open */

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
    if (!menu_art_jukebox()) {
        ep_log("jukebox", "Jukebox chosen, but its screen's art was not read: the menu stays");
        return 1;
    }
    g_title_obj = t;
    { void menu_page_opened(int, int); menu_page_opened(0, 0); }
    jukebox_page_open();
    return 1;
}

/* ---- the screen ---------------------------------------------------------------------- */
static volatile int g_page;               /* open (closing included) */
static volatile int g_closing;            /* closing: since g_close_v0 */
static volatile long g_close_v0;
static int g_restarted;                   /* closing: the title's music started again */
static int g_fast;                        /* [General] improved_menus, when it opened */

static volatile unsigned g_page_count;    /* openings */
static volatile long g_page_v0;           /* g_vblank_count when it opened */
static int g_hold;                        /* the press that opened / closed it: nothing until released */
static uint16_t g_prev;                   /* the buttons last time (presses) */

static void jukebox_page_open(void) {
    extern volatile long g_vblank_count;
    g_page_v0 = g_vblank_count;
    g_hold = 1;
    g_closing = 0;
    g_fast = config_bool("General", "improved_menus");
    /* the title's music: out as for the game's screens, by the game (the confirm patch,
     * f_00195b20(20)); the title script made instant now if improved menuing (menu_fade.c) */
    { void menu_fade_title_prepare(void); menu_fade_title_prepare(); }
    g_page_count++;
    g_page = 1;
    ep_log("jukebox", "the Jukebox screen opened");
}
int jukebox_page_is_open(void) { return g_page; }
unsigned jukebox_page_opened(void) { return g_page_count; }
long jukebox_page_frames(void) { extern volatile long g_vblank_count; return g_vblank_count - g_page_v0; }
long jukebox_page_closing(void) { extern volatile long g_vblank_count; return g_closing ? g_vblank_count - g_close_v0 : -1; }
int jukebox_page_fast(void) { return g_fast; }
/* the screen takes buttons (Esc too): with improved menuing at once, else once it is in */
/* buttons: with improved menuing at Options' moment (menu_fade.c), else once the opening is done */
static int page_ready(void) {
    int menu_page_input_ready(void);
    return g_fast ? menu_page_input_ready() : jukebox_page_frames() >= JB_OPEN_DONE;
}
static void play_stop(int frames);
/* Back to the title the way the game's own screens come back: the title object to state 0,
 * as their end does. State 0 (f_00264b38) runs the title's script again from its start (the
 * background from black, its wipe, then the logo and ribbons), starts the title music
 * (stopped by the game when the screen opened, as for its own screens) and the screen fade
 * from black over 60 frames; then the menu (state 200: 40 frames before the cursor moves,
 * none with improved menuing; then 201). +144 (0 after the first showing) keeps it the
 * menu, not Press Start. With improved menuing all of it is instant (menu_fade.c). Called on
 * the game's thread (jukebox_page_pad), whoever closed the screen. */
static void title_rebuild(void) {
    if (g_title_obj && ld32(g_title_obj + 128) == 201 && ld32(g_title_obj + 144) == 0) {
        st32(g_title_obj + 128, 0);
        ep_log("jukebox", "the title rebuilds itself, as after the game's screens");
    } else {                              /* not the menu as expected: the title stays as it is */
        ep_log("jukebox", "the title is not in its menu (state %u): no rebuild", g_title_obj ? ld32(g_title_obj + 128) : 0);
    }
}
static void page_done(void) {
    play_stop(0);                         /* never anything playing after the screen */
    g_page = 0;
    g_closing = 0;
    ep_log("jukebox", "the Jukebox screen closed");
}
void jukebox_page_close(int sound) {
    extern volatile long g_vblank_count;
    if (!g_page || g_closing) return;
    if (sound && !page_ready()) return;   /* the player's close: not while it opens */
    g_hold = 1;                           /* the closing press does not reach the title menu */
    if (sound) { void audio_menu_sound(int prog); audio_menu_sound(3); }
    g_close_v0 = g_vblank_count;          /* the fades first (the game gets no buttons meanwhile) */
    g_closing = 1;
    g_restarted = 0;
    play_stop(g_fast ? 0 : JB_CLOSE_BLACK);   /* out with the fade to black, then stopped */
}

void jukebox_page_hold(void) {
    if (g_page) g_hold = 1;
}

int jukebox_page_pad(uint16_t buttons) {
    /* the title's idle countdown held (a minute with no press: its demo movie), also for the
     * frames until the closing press is released */
    if ((g_page || g_hold) && g_title_obj && ld32(g_title_obj + 128) == 201) st32(g_title_obj + 140, 3600);
    const long black = g_fast ? 0 : JB_CLOSE_TITLE;   /* the screen to black first (none: improved) */
    if (g_closing && !g_restarted && jukebox_page_closing() >= black) {
        g_restarted = 1;
        play_stop(0);
        title_rebuild();
    }
    if (g_closing && jukebox_page_closing() >= black + JB_CLOSE_HOLD) page_done();
    if (g_hold) {                         /* (open or just closed) */
        if (!buttons) g_hold = 0;
        g_prev = buttons;
        return 1;
    }
    if (!g_page) return 0;
    uint16_t press = (uint16_t)(buttons & ~g_prev);
    g_prev = buttons;
    if (g_closing || !page_ready()) return 1;   /* (presses while it opens are not kept) */
    play_check_end();
    if (press & (1u << B_CIRCLE)) { jukebox_page_close(1); return 1; }
    list_pad(buttons, press);
    return 1;
}

/* The header word. The game's OPTIONS sprite (sys010 texels 0,192 248 x 40: cream letters,
 * an orange outline, a dark smoke around them) taught as a table: for each (signed distance
 * to the letter outline, height in the letters, side of the letter) the mean transparency
 * and colour of its pixels, smoothed over neighbouring cells; the new word's pixels take the
 * cell of their own numbers. The letter shapes (ours, Times New Roman Bold fitted to the
 * game's letters): jukebox_header_word.h, tools/jukebox_header_word.py. Same as the
 * prototype (2026-12-18, logs/title/work/options_style_check_x3.png). */
enum { HB_D = 76, HB_Y = 16 };            /* distance -14 .. 5 by 0.25; height -0.3 .. 1.3 by 0.1 */
static int hb_d(float d) { int i = (int)floorf((d + 14.0f) / 0.25f); return i < 0 ? 0 : i >= HB_D ? HB_D - 1 : i; }
static int hb_y(int row) {
    float y = ((float)row + 0.5f - (JBH_BASE - JBH_CAP)) / JBH_CAP;
    y = y < -0.3f ? -0.3f : y > 1.3f ? 1.3f : y;
    int j = (int)floorf((y + 0.3f) / 0.1f + 1e-4f);
    return j < 0 ? 0 : j >= HB_Y ? HB_Y - 1 : j;
}
static void hb_smooth(float v[HB_D][HB_Y]) {      /* Gaussian sigma 0.8 both ways (reflect) */
    float k[7], s = 0, t[HB_D][HB_Y];
    for (int i = -3; i <= 3; i++) s += k[i + 3] = expf(-0.5f * (float)(i * i) / 0.64f);
    for (int i = 0; i < 7; i++) k[i] /= s;
    for (int i = 0; i < HB_D; i++)
        for (int j = 0; j < HB_Y; j++) {
            float a = 0;
            for (int q = -3; q <= 3; q++) a += k[q + 3] * v[reflect(i + q, HB_D)][j];
            t[i][j] = a;
        }
    for (int i = 0; i < HB_D; i++)
        for (int j = 0; j < HB_Y; j++) {
            float a = 0;
            for (int q = -3; q <= 3; q++) a += k[q + 3] * t[i][reflect(j + q, HB_Y)];
            v[i][j] = a;
        }
}
/* word: the new word's letter shapes (ww columns, JBH_H rows); dump: a file name for EP_JUKEBOX_DUMP */
static int header_word_rgba(const MenuTex *frame, MenuTex *out, const int16_t *word, int ww, const char *dump) {
    if (!frame || !frame->rgba || frame->w < JBH_OPT_TX + JBH_OPT_W || frame->h < JBH_OPT_TY + JBH_H) return 0;
    static float n[2][HB_D][HB_Y], a[2][HB_D][HB_Y], c[2][3][HB_D][HB_Y];
    memset(n, 0, sizeof n); memset(a, 0, sizeof a); memset(c, 0, sizeof c);
    for (int y = 0; y < JBH_H; y++)
        for (int x = 0; x < JBH_OPT_W; x++) {
            int v = jbh_opt[y][x], sd = v & 1, i = hb_d((float)(v - sd) / 32.0f), j = hb_y(y);
            uint32_t p = frame->rgba[(JBH_OPT_TY + y) * frame->w + JBH_OPT_TX + x];
            float al = (float)(p >> 24) / 255.0f;
            n[sd][i][j] += 1;
            a[sd][i][j] += al;
            for (int k = 0; k < 3; k++) c[sd][k][i][j] += (float)((p >> (8 * k)) & 255) * al;
        }
    static float raw[2][HB_D][HB_Y], w[2][HB_D][HB_Y];
    memcpy(raw, n, sizeof n);
    memcpy(w, n, sizeof n);
    for (int sd = 0; sd < 2; sd++) {
        hb_smooth(w[sd]); hb_smooth(a[sd]);
        for (int k = 0; k < 3; k++) hb_smooth(c[sd][k]);
        for (int i = 0; i < HB_D; i++)
            for (int j = 0; j < HB_Y; j++) {
                int ok = w[sd][i][j] > 1e-3f;
                float d = ok ? w[sd][i][j] : 1;
                a[sd][i][j] = ok ? a[sd][i][j] / d : 0;
                for (int k = 0; k < 3; k++) c[sd][k][i][j] = ok ? c[sd][k][i][j] / d : 0;
            }
        /* cells never seen: the nearest seen height at the same distance */
        for (int i = 0; i < HB_D; i++)
            for (int j = 0; j < HB_Y; j++) {
                if (w[sd][i][j] > 1e-3f) continue;
                int best = -1;
                for (int q = 0; q < HB_Y; q++)
                    if (raw[sd][i][q] > 0 && (best < 0 || abs(q - j) < abs(best - j))) best = q;
                if (best < 0) continue;
                a[sd][i][j] = a[sd][i][best];
                for (int k = 0; k < 3; k++) c[sd][k][i][j] = c[sd][k][i][best];
            }
        for (int i = 0; i < 4; i++)               /* far outside (< -13 px): nothing */
            for (int j = 0; j < HB_Y; j++) { a[sd][i][j] = 0; for (int k = 0; k < 3; k++) c[sd][k][i][j] = 0; }
    }
    uint32_t *px = (uint32_t *)malloc((size_t)ww * JBH_H * 4);
    if (!px) return 0;
    for (int y = 0; y < JBH_H; y++)
        for (int x = 0; x < ww; x++) {
            int v = word[y * ww + x], sd = v & 1, i = hb_d((float)(v - sd) / 32.0f), j = hb_y(y);
            float a0 = a[sd][i][j], al = a0;   /* a0: the learned one (its colour is per a0) */
            /* the glow's outer edge faded out (7 to 13 px from the letters): learned from a sprite
             * that ends there, it stopped with a visible edge on the banner (owner, 2026-12-19) */
            float dist = (float)(v - sd) / 32.0f;
            if (dist < -7.0f) {
                float t = (dist + 13.0f) / 6.0f;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                al *= t * t * (3 - 2 * t);
            }
            uint32_t q = 0;
            if (al > 1e-4f) {
                for (int k = 0; k < 3; k++) {
                    float f = c[sd][k][i][j] / a0;
                    q |= (uint32_t)(f < 0 ? 0 : f > 255 ? 255 : (int)(f + 0.5f)) << (8 * k);
                }
                int A = (int)(al * 255.0f + 0.5f);
                q |= (uint32_t)(A > 255 ? 255 : A) << 24;
            }
            px[y * ww + x] = q;
        }
    free(out->rgba);
    out->rgba = px;
    out->w = ww;
    out->h = JBH_H;
    out->nspr = 0;
    out->gen++;
    if (getenv("EP_JUKEBOX_DUMP")) {          /* the word, for checks (game data: stays local) */
        FILE *f = fopen(dump, "wb");
        if (f) { fwrite(px, 4, (size_t)ww * JBH_H, f); fclose(f); }
    }
    return 1;
}
int jukebox_header_word_rgba(const MenuTex *frame, MenuTex *out) {
    return header_word_rgba(frame, out, &jbh_word[0][0], JBH_WORD_W, "jukebox_header_word.rgba");
}
/* the Gallery's header (gallery.c): GALLERY in the same lettering */
int gallery_header_word_rgba(const MenuTex *frame, MenuTex *out) {
    return header_word_rgba(frame, out, &galh_word[0][0], GALH_WORD_W, "gallery_header_word.rgba");
}
float gallery_header_word_x(void) { return GALH_WORD_X; }
float gallery_header_word_y(void) { return (float)GALH_WORD_Y; }
/* the Load / save screen's header (gallery.c): LOAD or SAVE in the same lettering */
int card_header_word_rgba(int save, const MenuTex *frame, MenuTex *out) {
    return save ? header_word_rgba(frame, out, &svh_word[0][0], SVH_WORD_W, "save_header_word.rgba")
                : header_word_rgba(frame, out, &ldh_word[0][0], LDH_WORD_W, "load_header_word.rgba");
}
float card_header_word_x(int save) { return save ? SVH_WORD_X : LDH_WORD_X; }
float card_header_word_y(int save) { return (float)(save ? SVH_WORD_Y : LDH_WORD_Y); }
/* the settings menu's (F1) page headers (overlay.cpp): CONTROLS, VIDEO, AUDIO, GENERAL, ABOUT in
 * the same lettering (owner, 2026-12-19: the F1 menu as the game's pages) */
int f1_header_word_rgba(int page, const MenuTex *frame, MenuTex *out) {
    switch (page) {
    case 0: return header_word_rgba(frame, out, &f1c_word[0][0], F1C_WORD_W, "f1_controls_word.rgba");
    case 1: return header_word_rgba(frame, out, &f1v_word[0][0], F1V_WORD_W, "f1_video_word.rgba");
    case 2: return header_word_rgba(frame, out, &f1a_word[0][0], F1A_WORD_W, "f1_audio_word.rgba");
    case 3: return header_word_rgba(frame, out, &f1g_word[0][0], F1G_WORD_W, "f1_general_word.rgba");
    case 4: return header_word_rgba(frame, out, &f1b_word[0][0], F1B_WORD_W, "f1_about_word.rgba");
    }
    return 0;
}
float f1_header_word_x(void) { return F1C_WORD_X; }        /* (all five: the same place) */
float f1_header_word_y(void) { return (float)F1C_WORD_Y; }

/* Improved menuing: the Load / save screen's own header and prompt bar not drawn (the port draws
 * its own over them, gallery.c): the texels of its banner and word pieces (sys026, all four
 * sprites: rows 0-239), of its corner ornaments (sys025 sprites 4-7) and of its prompt bar
 * (sys027 sprites 0 and 2) made clear as the sheets load.
 * Only that screen loads them (2026-12-19). */
static void clear_rects(uint8_t *b, uint32_t n, const char *name, const int (*r)[4], int nr) {
    if (n < 16 + 48 || memcmp(b, "TIM2", 4)) return;
    uint32_t pos = b[5] == 1 ? 128 : 16;
    if (pos + 48 > n) return;
    const uint8_t *h = b + pos;
    uint32_t isz = rd32le(h + 8), hsz = (uint32_t)(h[12] | h[13] << 8), colors = (uint32_t)(h[14] | h[15] << 8);
    int ctype = h[18], itype = h[19], w = h[20] | h[21] << 8, hh = h[22] | h[23] << 8;
    if (itype != 5 || (ctype & 0x3f) != 3 || colors != 256 || w != 256 || hh != 256 ||
        isz != (uint32_t)(w * hh) || (uint64_t)pos + hsz + isz + 1024 > n) {
        ep_log("menu", "%s is not the one expected: the game's header", name);
        return;
    }
    uint8_t *pix = b + pos + hsz;
    const uint8_t *raw = pix + isz;
    int clear = -1;                             /* a palette entry with alpha 0 */
    for (int k = 0; k < 256 && clear < 0; k++) {
        int e = (ctype & 0x80) ? k : (k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1);
        if (raw[4 * e + 3] == 0) clear = k;
    }
    if (clear < 0) { ep_log("menu", "%s: no clear colour: the game's header", name); return; }
    for (int i = 0; i < nr; i++)
        for (int y = r[i][1]; y < r[i][1] + r[i][3]; y++)
            memset(pix + y * w + r[i][0], clear, (size_t)r[i][2]);
}

/* Improved menuing: the OPTIONS of the game's own Options screen drawn as JUKEBOX and GALLERY
 * are (owner, 2026-12-19: theirs looked better: no smoke blotches at the word's ends, no edge
 * where the sprite ends). As sys010 is loaded, the word is learned from its own OPTIONS, drawn
 * again at the game's letter positions (jbh_opt) and written over the old one (0,192 248 x 40),
 * each texel the palette's nearest colour. The game draws its screen as before (its slide and
 * fades), with this word. Improved menuing off, or a sheet not the one expected: as it is. */
static void options_word_file(uint8_t *b, uint32_t n) {
    if (n < 16 + 48 || memcmp(b, "TIM2", 4)) return;
    uint32_t pos = b[5] == 1 ? 128 : 16;
    if (pos + 48 > n) return;
    const uint8_t *h = b + pos;
    uint32_t isz = rd32le(h + 8), hsz = (uint32_t)(h[12] | h[13] << 8), colors = (uint32_t)(h[14] | h[15] << 8);
    int ctype = h[18], itype = h[19], w = h[20] | h[21] << 8, hh = h[22] | h[23] << 8;
    if (itype != 5 || (ctype & 0x3f) != 3 || colors != 256 || w < JBH_OPT_TX + JBH_OPT_W ||
        hh < JBH_OPT_TY + JBH_H || isz != (uint32_t)(w * hh) || (uint64_t)pos + hsz + isz + 1024 > n) {
        ep_log("menu", "sys010.tm2 is not the one expected: the game's OPTIONS");
        return;
    }
    uint8_t *pix = b + pos + hsz;
    const uint8_t *raw = pix + isz;
    uint32_t pal[256];                          /* by the texel's value, as the GS reads it */
    for (int k = 0; k < 256; k++) {
        int e = (ctype & 0x80) ? k : (k & ~0x18) | ((k & 0x08) << 1) | ((k & 0x10) >> 1);
        uint32_t a = raw[4 * e + 3] * 2u;
        pal[k] = raw[4 * e] | (uint32_t)raw[4 * e + 1] << 8 | (uint32_t)raw[4 * e + 2] << 16 | (a > 255 ? 255 : a) << 24;
    }
    MenuTex frame = {0}, word = {0};
    frame.rgba = (uint32_t *)malloc((size_t)w * hh * 4);
    if (!frame.rgba) return;
    for (int i = 0; i < w * hh; i++) frame.rgba[i] = pal[pix[i]];
    frame.w = w;
    frame.h = hh;
    int ok = header_word_rgba(&frame, &word, &jbh_opt[0][0], JBH_OPT_W, "options_header_word.rgba");
    free(frame.rgba);
    if (!ok) return;
    for (int y = 0; y < JBH_H; y++)
        for (int x = 0; x < JBH_OPT_W; x++) {
            uint32_t q = word.rgba[y * JBH_OPT_W + x];
            float a = (float)(q >> 24), best = 1e30f, p[4];
            for (int k = 0; k < 3; k++) p[k] = (float)((q >> (8 * k)) & 255) * a / 255.0f;
            p[3] = a;
            int bi = 0;
            for (int v = 0; v < 256; v++) {         /* premultiplied colour and alpha */
                float ea = (float)(pal[v] >> 24), d = (ea - p[3]) * (ea - p[3]);
                for (int k = 0; k < 3; k++) { float e = (float)((pal[v] >> (8 * k)) & 255) * ea / 255.0f - p[k]; d += e * e; }
                if (d < best) { best = d; bi = v; }
            }
            pix[(JBH_OPT_TY + y) * w + JBH_OPT_TX + x] = (uint8_t)bi;
        }
    free(word.rgba);
}

/* ---- the song list ---------------------------------------------------------------------
 * The album's tracks the game has (docs/SOUNDTRACK.md, matched 2026-12-18) in album order.
 * The four files the album does not have (bgm059, 087-089) are sound effects, not songs, and
 * are left out (owner, 2026-12-18). The file is what the
 * player will play: "bgmNNN" (/sound/BGM/bgmNNN.ag) or "sNN" (a movie's soundtrack,
 * /movie/sNN/sNN.ag). Left out: 1-06 Declaration (only under the New Game movie's dialogue),
 * 3-15 Trailer ver.0 (only its middle is in the game, as 2-06 Hostility) and the six tracks
 * not on the disc (1-04, 1-05, 1-09, 1-34, 3-14, 3-16). 3-13 is on the disc though the
 * booklet calls it unused. */
typedef struct Song { const char *track, *title, *file; } Song;
static const Song k_songs[] = {
    {"1-01", "Trailer", "s01"},
    {"1-02", "Theme of Renarshe", "bgm031"},
    {"1-03", "Theme of POISON PINK", "bgm003"},
    {"1-07", "Interplay", "bgm100"},
    {"1-07", "Interplay (second version)", "bgm101"},
    {"1-08", "Theme of Thazi", "bgm020"},
    {"1-10", "Theme of St.Balde", "bgm043"},
    {"1-11", "Does Silence Float on Water", "bgm021"},
    {"1-12", "Dark in the Light", "bgm035"},
    {"1-13", "Threat", "bgm038"},
    {"1-14", "Decay", "bgm042"},
    {"1-15", "Knights of St.Baldamian", "bgm022"},
    {"1-16", "Rain of Doubt", "bgm029"},
    {"1-17", "Area", "bgm041"},
    {"1-18", "King of Balde", "bgm032"},
    {"1-19", "Pathetic (for Violin & Piano)", "bgm045"},
    {"1-20", "Theme of Harshu", "bgm024"},
    {"1-21", "Another......", "bgm025"},
    {"1-22", "Armor", "bgm028"},
    {"1-23", "Theme of St.Balde adagio", "bgm049"},
    {"1-24", "7", "bgm036"},
    {"1-25", "Pathetic (for Chamber)", "bgm046"},
    {"1-26", "The One Who Knows the Truth", "bgm039"},
    {"1-27", "Snow of Lament", "bgm048"},
    {"1-28", "Friends", "bgm023"},
    {"1-29", "Squad Leader's Evidence", "bgm034"},
    {"1-30", "Mercenary", "s08"},
    {"1-31", "Theme of Rondemion", "bgm026"},
    {"1-32", "Confession", "bgm054"},
    {"1-33", "Pathetic (for Soprano & Piano)", "bgm044"},
    {"2-01", "Besec flow", "bgm095"},
    {"2-02", "Encount", "bgm096"},
    {"2-03", "Confront the hesitation", "bgm063"},
    {"2-04", "To the edge", "bgm069"},
    {"2-05", "Recalling the Confrontation", "bgm065"},
    {"2-06", "Hostility", "bgm070"},
    {"2-07", "Door", "bgm078"},
    {"2-08", "Liber", "bgm084"},
    {"2-09", "Regeena", "bgm064"},
    {"2-10", "Phosa", "bgm068"},
    {"2-11", "Gergus", "bgm066"},
    {"2-12", "OverKill", "bgm083"},
    {"2-13", "LevelUp", "bgm090"},
    {"2-14", "Lumen", "bgm067"},
    {"2-15", "Defeat", "bgm061"},
    {"2-16", "Tenebrae", "bgm079"},
    {"2-17", "Victory", "bgm060"},
    {"2-18", "The Trial Past the Door", "bgm085"},
    {"2-19", "Earth Fall", "bgm080"},
    {"2-20", "Shapeshifter", "bgm071"},
    {"2-21", "Super Spreader", "bgm077"},
    {"2-22", "sister of Troy", "bgm074"},
    {"2-23", "Ignis", "bgm072"},
    {"2-24", "Breakers", "bgm073"},
    {"2-25", "HardHit", "bgm075"},
    {"2-26", "Liberation", "bgm076"},
    {"2-27", "Reproduction", "bgm081"},
    {"2-28", "Izat", "bgm082"},
    {"3-01", "Re-Structure", "s14"},
    {"3-02", "Equal-to-apostles", "bgm007"},
    {"3-03", "La traviata", "bgm015"},
    {"3-04", "Camelia", "bgm094"},
    {"3-05", "Ikuyo Nezame Manor", "bgm009"},
    {"3-06", "Uhh The Shop", "bgm006"},
    {"3-06", "Uhh The Shop (second version)", "bgm005"},
    {"3-07", "Corna", "bgm010"},
    {"3-08", "An Upbeat Song!", "bgm016"},
    {"3-09", "A Tearful Song", "bgm017"},
    {"3-10", "Funky!!", "bgm018"},
    {"3-11", "Make It Cool", "bgm019"},
    {"3-12", "Little Lisbon", "bgm013"},
    {"3-13", "Kouk the Fire!!", "bgm011"},
};
#define SONGS ((int)(sizeof k_songs / sizeof k_songs[0]))

/* ---- playing --------------------------------------------------------------------------
 * The chosen song on stream slot 7 (the game's music uses 3 and 4, its voices 1 and 2): the
 * port's stream player (audio.c), at the game's music volume, looping as the game loops it.
 * Started on a thread of its own (the player first reads the file's sections from the disc;
 * the buttons are read in the vsync). Closing the screen always stops it. */
#define JB_SLOT 7
void audio_stream_start(int slot, uint32_t lsn, uint32_t size, int autoplay);
void audio_stream_stop(int slot);
void audio_stream_volume(int slot, int volume, int frames);
void audio_stream_play(int slot, int play);
static volatile int g_playing = -1;       /* the row playing, -1: none */
static volatile int g_paused;             /* ... paused (Square; Square again or Cross: on) */
static volatile LONG g_play_req = -1;     /* the row asked for, -1: none */
static HANDLE g_play_ev;
static DWORD WINAPI play_worker(LPVOID arg) {
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_play_ev, INFINITE);
        int i = (int)InterlockedExchange(&g_play_req, -1);
        if (i < 0 || i >= (int)(sizeof k_songs / sizeof k_songs[0])) continue;
        const char *f = k_songs[i].file;
        char path[64];
        if (f[0] == 's') snprintf(path, sizeof path, "/movie/%s/%s.ag", f, f);
        else snprintf(path, sizeof path, "/sound/BGM/%s.ag", f);
        uint32_t lsn, size;
        if (!game_file_place(path, &lsn, &size)) { ep_log("jukebox", "\"%s\" not found on the disc", path); continue; }
        if (!jukebox_page_is_open()) continue;            /* closed meanwhile */
        audio_stream_volume(JB_SLOT, 255, 0);
        audio_stream_start(JB_SLOT, lsn, size, 1);
        g_paused = 0;
        g_playing = i;
        ep_log("jukebox", "playing %s %s (%s)", k_songs[i].track, k_songs[i].title, path);
    }
    return 0;
}
static void play(int i) {
    if (!g_play_ev) {
        g_play_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
        HANDLE t = g_play_ev ? CreateThread(NULL, 0, play_worker, NULL, 0, NULL) : NULL;
        if (!t) { ep_log("jukebox", "no player thread: nothing plays"); return; }
        CloseHandle(t);
    }
    InterlockedExchange(&g_play_req, i);
    SetEvent(g_play_ev);
}
static void play_stop(int frames) {
    InterlockedExchange(&g_play_req, -1);
    if (frames > 0) audio_stream_volume(JB_SLOT, 0, frames);
    else audio_stream_stop(JB_SLOT);
    if (!frames) g_paused = 0;
    if (!frames && g_playing >= 0) { g_playing = -1; ep_log("jukebox", "the music stopped"); }
}
int jukebox_list_playing(void) { return g_playing; }
int jukebox_list_paused(void) { return g_paused; }
/* a song that plays once (bgm061, 087, 088, 090): at its end the row is no longer marked */
int audio_stream_done(int slot);
static void play_check_end(void) {
    if (g_playing < 0 || g_paused || g_play_req >= 0 || !audio_stream_done(JB_SLOT)) return;
    ep_log("jukebox", "%s ended", k_songs[g_playing].title);
    g_playing = -1;
}
/* Square: the song playing paused, or on again from there */
static void play_pause(void) {
    if (g_playing < 0) return;
    g_paused = !g_paused;
    audio_stream_play(JB_SLOT, !g_paused);
    ep_log("jukebox", "%s", g_paused ? "paused" : "playing on");
}
#define LIST_ROWS 8                       /* rows shown at once */
static volatile int g_cur, g_top;         /* the chosen row; the first row shown */
static int g_rep_btn, g_rep_n;            /* Up / Down held: the game's repeat (after 20 frames, every 5) */

int jukebox_list_count(void) { return SONGS; }
int jukebox_list_rows(void) { return LIST_ROWS; }
int jukebox_list_cursor(void) { return g_cur; }
int jukebox_list_top(void) { return g_top; }
const char *jukebox_list_track(int i) { return i >= 0 && i < SONGS ? k_songs[i].track : ""; }
const char *jukebox_list_title(int i) { return i >= 0 && i < SONGS ? k_songs[i].title : ""; }

static void list_move(int by) {
    int c = g_cur + by;
    if (by == 1 || by == -1) c = (c + SONGS) % SONGS;           /* a row: round the ends */
    else c = c < 0 ? 0 : c >= SONGS ? SONGS - 1 : c;            /* a page: stops at the ends */
    if (c == g_cur) return;
    g_cur = c;
    if (g_cur < g_top) g_top = g_cur;
    if (g_cur >= g_top + LIST_ROWS) g_top = g_cur - LIST_ROWS + 1;
    void audio_menu_sound(int prog);
    audio_menu_sound(2);
}
/* the list's buttons, each vsync while the screen is open */
static void list_pad(uint16_t buttons, uint16_t press) {
    int dir = (buttons & (1u << B_UP)) ? -1 : (buttons & (1u << B_DOWN)) ? 1 : 0;
    if (press & (1u << B_UP)) { list_move(-1); g_rep_btn = -1; g_rep_n = 0; }
    else if (press & (1u << B_DOWN)) { list_move(1); g_rep_btn = 1; g_rep_n = 0; }
    else if (dir && dir == g_rep_btn) {
        if (++g_rep_n >= 20 && (g_rep_n - 20) % 5 == 0) list_move(dir);
    } else g_rep_btn = 0;
    if (press & (1u << B_CROSS)) play(g_cur);              /* (the chosen one again: from its start) */
    if (press & (1u << B_SQUARE)) play_pause();
    if (press & (1u << B_L1)) list_move(-LIST_ROWS);
    if (press & (1u << B_R1)) list_move(LIST_ROWS);
}

float jukebox_header_word_x(void) { return JBH_WORD_X; }
float jukebox_header_word_y(void) { return (float)JBH_WORD_Y; }
