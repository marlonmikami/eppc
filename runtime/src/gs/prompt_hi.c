/* Sharper button prompts (docs/HIGH_RESOLUTION.md 4.9).
 *
 * The Xbox, PlayStation and Nintendo prompts are icons of about 20 texels pasted into the
 * player's copies of the game's textures (tools/prompt_paste.py). The same tool writes
 * mods/<style>/sharp.bin: each pasted place 6 times larger, the icon from its own large
 * picture. The game uploads such a texture whole; an upload of a sheet's size that holds
 * its palette indices at every place is that sheet, and its address is remembered until
 * something else is written there. At an internal resolution above 1 the hardware renderer
 * marks the primitives that read it, and the shader takes the texels inside a place from
 * the larger picture (gs_hw.hlsl prompt_texel); the vertex colours, blending and fades stay
 * the game's. A player's own replacement textures match nothing and are drawn as they are.
 *
 * The words and numbers painted into the game's textures (OK, Back, STATUS, the digits) are
 * places like the prompts, drawn with a font (tools/word_paste.py, 4.10): in each style's file
 * for the textures that hold both, and in mods/words/sharp.bin for the game's own textures. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "prompt_hi.h"
#include "picture_hi.h"

#define MAX_FILES 4
#define MAX_SHEETS 127                       /* 7 bits in the record (gs_hw.c, texmode) */
#define MAX_PLACES 1024
#define NAT 32                               /* sheets in GS memory at once */
#define PICTURE 1000                         /* g_at sheet: above this a larger picture (picture_hi.h) */

typedef struct { uint32_t w, h, first, n, psm; } Sheet;
typedef struct { uint32_t x, y, w, h, ref[4]; const uint8_t *idx, *rgba; } Place;

static Sheet g_sheet[MAX_SHEETS];
static Place g_place[MAX_PLACES];
static uint32_t g_nplaces, g_k;              /* g_k: how much larger the files' pictures are */
static volatile LONG g_nsheets;              /* last to be raised: the sheets below it are whole */
static char g_file[MAX_FILES][MAX_PATH];
static int g_nfiles;
static SRWLOCK g_lock = SRWLOCK_INIT;

static struct { int sheet; uint32_t bp, bw, psm, lo, hi; } g_at[NAT];
static uint32_t g_alo, g_ahi;                /* around all of them: most draws are outside */

/* ---- the files ------------------------------------------------------------------------- */
static int take(const uint8_t *d, uint32_t size) {
    uint32_t hd[3];
    if (size < 20 || memcmp(d, "EPSHARP1", 8)) return 0;
    memcpy(hd, d + 8, 12);
    uint32_t k = hd[0], ns = hd[1], np = hd[2], s0 = (uint32_t)g_nsheets, p0 = g_nplaces;
    if (k < 2 || k > 16 || (g_k && k != g_k) || ns > MAX_SHEETS - s0 || np > MAX_PLACES - p0 ||
        size < 20 + 16 * ns + 40 * np)
        return 0;
    for (uint32_t i = 0; i < ns; i++) {
        Sheet *s = &g_sheet[s0 + i];
        memcpy(s, d + 20 + 16 * i, 16);
        s->psm = s->first >> 31 ? PSMT4 : PSMT8;
        s->first &= 0x7FFFFFFF;
        if (!s->w || !s->h || s->w > 2048 || s->h > 2048 || !s->n || s->first > np || s->n > np - s->first) return 0;
        for (uint32_t j = 0; j < s->n; j++) {
            uint32_t r[10];
            memcpy(r, d + 20 + 16 * ns + 40 * (s->first + j), 40);
            uint64_t area = (uint64_t)r[2] * r[3];
            if (!r[2] || !r[3] || r[2] > s->w || r[3] > s->h || r[0] > s->w - r[2] || r[1] > s->h - r[3] ||
                r[2] * k > 1024 || r[3] * k > 1024 || r[8] + area > size || r[9] + area * k * k * 4 > size)
                return 0;
            Place *p = &g_place[p0 + s->first + j];
            p->x = r[0]; p->y = r[1]; p->w = r[2]; p->h = r[3];
            memcpy(p->ref, r + 4, 16);
            p->idx = d + r[8];
            p->rgba = d + r[9];
        }
        s->first += p0;
    }
    g_k = k;
    g_nplaces = p0 + np;
    InterlockedExchange(&g_nsheets, (LONG)(s0 + ns));
    return (int)np;
}

void prompt_hi_load(const char *path) {
    AcquireSRWLockExclusive(&g_lock);
    int i = 0;
    while (i < g_nfiles && _stricmp(g_file[i], path)) i++;
    if (i == g_nfiles && g_nfiles < MAX_FILES) {
        snprintf(g_file[g_nfiles++], MAX_PATH, "%s", path);
        FILE *f = fopen(path, "rb");
        if (!f) gs_logf("prompts] %s is not there: what it holds stays at the game's size at 2x and up", path);
        else {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            uint8_t *d = n > 0 && n < (64 << 20) ? (uint8_t *)malloc((size_t)n) : NULL;
            int got = d && fread(d, 1, (size_t)n, f) == (size_t)n ? take(d, (uint32_t)n) : 0;
            fclose(f);
            if (got) gs_logf("prompts] %s: %d sharper places", path, got);   /* d stays: the places point into it */
            else { free(d); gs_logf("prompts] %s is damaged: not used", path); }
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}

/* ---- where the textures are --------------------------------------------------------------- */
void prompt_hi_drawn(uint32_t lo, uint32_t hi) {
    if (hi <= g_alo || lo >= g_ahi) return;
    for (int i = 0; i < NAT; i++)
        if (g_at[i].sheet && g_at[i].lo < hi && lo < g_at[i].hi) g_at[i].sheet = 0;
}

/* the sheet whose places all hold these palette indices (one a word, or one a byte), 0: none.
 * The most places win: with a prompt style, the words alone (mods/words) match its textures too */
static int match(uint32_t psm, uint32_t w, uint32_t h, const uint32_t *px, const uint8_t *px8) {
    LONG ns = g_nsheets;
    int best = 0;
    for (LONG i = 0; i < ns; i++) {
        const Sheet *s = &g_sheet[i];
        if (s->w != w || s->h != h || s->psm != psm || (best && s->n <= g_sheet[best - 1].n)) continue;
        int same = 1;
        for (uint32_t j = 0; j < s->n && same; j++) {
            const Place *p = &g_place[s->first + j];
            for (uint32_t r = 0; r < p->h && same; r++) {
                uint32_t at = (p->y + r) * w + p->x;
                const uint8_t *q = p->idx + r * p->w;
                if (px8) { same = !memcmp(px8 + at, q, p->w); continue; }
                for (uint32_t c = 0; c < p->w; c++)
                    if ((uint8_t)px[at + c] != q[c]) { same = 0; break; }
            }
        }
        if (same) best = (int)i + 1;
    }
    return best;
}

void prompt_hi_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                      const uint32_t *px) {
    if (!w || !n) return;
    uint32_t lo, hi;
    gs_buf_range(bp, bw, psm, x + w, y + (n + w - 1) / w, &lo, &hi);
    prompt_hi_drawn(lo, hi);
    if ((psm != PSMT8 && psm != PSMT4) || x || y || n % w) return;
    int sheet = match(psm, w, n / w, px, NULL), picture = picture_hi_match(psm, w, n, px);
    if (picture) picture += PICTURE;
    for (int k = 0; k < NAT && (sheet || picture); k++)
        if (!g_at[k].sheet) {
            g_at[k].sheet = sheet ? sheet : picture;
            g_at[k].bp = bp; g_at[k].bw = bw; g_at[k].psm = psm; g_at[k].lo = lo; g_at[k].hi = hi;
            if (g_ahi == 0 || lo < g_alo) g_alo = lo;
            if (hi > g_ahi) g_ahi = hi;
            if (sheet) sheet = 0; else picture = 0;
        }
}

void prompt_hi_copy(uint32_t dpsm, uint32_t dbp, uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    uint32_t lo, hi;
    gs_buf_range(dbp, dbw, dpsm, dx + w, dy + h, &lo, &hi);
    prompt_hi_drawn(lo, hi);
}

void prompt_hi_vram_loaded(void) { memset(g_at, 0, sizeof g_at); g_alo = g_ahi = 0; }

static int at(uint32_t tbp, uint32_t tbw, uint32_t tpsm, int picture) {
    if (tpsm != PSMT8 && tpsm != PSMT4) return 0;
    for (int i = 0; i < NAT; i++)
        if (g_at[i].sheet && (g_at[i].sheet > PICTURE) == picture && g_at[i].bp == tbp && g_at[i].bw == tbw && g_at[i].psm == tpsm) return g_at[i].sheet;
    return 0;
}

int prompt_hi_sheet(uint32_t tbp, uint32_t tbw, uint32_t tpsm) { return at(tbp, tbw, tpsm, 0); }

int prompt_hi_own_colours(int sheet, const uint32_t *pal, int n) {
    if (sheet < 1 || sheet > g_nsheets) return 0;
    const Sheet *s = &g_sheet[sheet - 1];
    for (uint32_t i = 0; i < s->n; i++) {
        const uint32_t *r = g_place[s->first + i].ref;
        if (r[0] >= (uint32_t)n || r[2] >= (uint32_t)n || pal[r[0]] != r[1] || pal[r[2]] != r[3]) return 0;
    }
    return 1;
}

int prompt_hi_picture_at(uint32_t tbp, uint32_t tbw, uint32_t tpsm) {
    int s = at(tbp, tbw, tpsm, 1);
    return s ? s - PICTURE : 0;
}

/* ---- the pictures at the renderer's scale --------------------------------------------------- */
#define ATLAS_W 2048
static uint8_t *g_atlas;
static uint32_t g_table[MAX_SHEETS * 2 + MAX_PLACES * PROMPT_HI_WORDS];
static int g_ah, g_as;
static LONG g_an;

/* area average: S times the texels from k times, S <= k (S = k: a copy) */
static void shrink(const Place *p, int S, uint8_t *out, int pitch) {
    int k = (int)g_k, sw = (int)p->w * k, dw = (int)p->w * S, dh = (int)p->h * S;
    for (int y = 0; y < dh; y++)
        for (int x = 0; x < dw; x++) {
            /* in units of 1 / S source pixels: [x k, (x + 1) k) */
            uint32_t sum[4] = {0, 0, 0, 0};
            for (int sy = y * k / S; sy * S < (y + 1) * k; sy++) {
                int a = sy * S > y * k ? sy * S : y * k, b = (sy + 1) * S < (y + 1) * k ? (sy + 1) * S : (y + 1) * k;
                for (int sx = x * k / S; sx * S < (x + 1) * k; sx++) {
                    int c = sx * S > x * k ? sx * S : x * k, d = (sx + 1) * S < (x + 1) * k ? (sx + 1) * S : (x + 1) * k;
                    const uint8_t *q = p->rgba + ((size_t)sy * (size_t)sw + (size_t)sx) * 4;
                    for (int i = 0; i < 4; i++) sum[i] += q[i] * (uint32_t)((b - a) * (d - c));
                }
            }
            uint8_t *o = out + ((size_t)y * (size_t)pitch + (size_t)x) * 4;
            for (int i = 0; i < 4; i++) o[i] = (uint8_t)((sum[i] + (uint32_t)(k * k / 2)) / (uint32_t)(k * k));
        }
}

static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

const uint8_t *prompt_hi_atlas(int scale, int *changed, int *w, int *h, const uint32_t **table, uint32_t *words,
                               uint32_t *places_at) {
    LONG ns = g_nsheets;
    *changed = 0;
    if (!ns || scale < 2) return NULL;
    if (scale != g_as || ns != g_an) {
        ULONGLONG t0 = GetTickCount64();
        int S = scale < (int)g_k ? scale : (int)g_k, x = 0, y = 0, row = 0;
        uint32_t np = g_sheet[ns - 1].first + g_sheet[ns - 1].n;
        for (LONG i = 0; i < ns; i++) { g_table[2 * i] = g_sheet[i].first; g_table[2 * i + 1] = g_sheet[i].n | (g_sheet[i].psm == PSMT4 ? 1u << 31 : 0); }
        for (uint32_t i = 0; i < np; i++) {              /* rows, left to right */
            const Place *p = &g_place[i];
            int pw = (int)p->w * S, ph = (int)p->h * S;
            if (x + pw > ATLAS_W) { x = 0; y += row; row = 0; }
            uint32_t *t = &g_table[2 * ns + i * PROMPT_HI_WORDS];
            t[0] = fb((float)p->x); t[1] = fb((float)p->y);
            t[2] = fb((float)(p->x + p->w)); t[3] = fb((float)(p->y + p->h));
            t[4] = (uint32_t)x | (uint32_t)y << 16;
            t[5] = (uint32_t)S;
            memcpy(t + 6, p->ref, 16);
            x += pw;
            if (ph > row) row = ph;
        }
        g_ah = y + row;
        free(g_atlas);
        g_atlas = (uint8_t *)calloc((size_t)ATLAS_W * (size_t)g_ah, 4);
        if (g_atlas)
            for (uint32_t i = 0; i < np; i++) {
                uint32_t a = g_table[2 * ns + i * PROMPT_HI_WORDS + 4];
                shrink(&g_place[i], S, g_atlas + ((size_t)(a >> 16) * ATLAS_W + (a & 0xFFFF)) * 4, ATLAS_W);
            }
        g_as = scale;
        g_an = ns;
        *changed = 1;
        gs_logf("prompts] %u places at %dx in %llu ms", np, S, (unsigned long long)(GetTickCount64() - t0));
    }
    *w = ATLAS_W;
    *h = g_ah;
    *table = g_table;
    *places_at = 2 * (uint32_t)g_an;
    *words = *places_at + (g_sheet[g_an - 1].first + g_sheet[g_an - 1].n) * PROMPT_HI_WORDS;
    return g_atlas;
}

/* ---- for the settings menu -------------------------------------------------------------------- */
int prompt_hi_match(int w, int h, const uint8_t *idx) {
    return w > 0 && h > 0 ? match(PSMT8, (uint32_t)w, (uint32_t)h, NULL, idx) : 0;
}

int prompt_hi_place(int sheet, int i, int *x, int *y, int *w, int *h) {
    if (sheet < 1 || sheet > g_nsheets || i < 0 || i >= (int)g_sheet[sheet - 1].n) return 0;
    const Place *p = &g_place[g_sheet[sheet - 1].first + (uint32_t)i];
    *x = (int)p->x; *y = (int)p->y; *w = (int)p->w; *h = (int)p->h;
    return 1;
}

void prompt_hi_picture(int sheet, int i, int S, uint8_t *out, int pitch) {
    shrink(&g_place[g_sheet[sheet - 1].first + (uint32_t)i], S, out, pitch);
}

void prompt_hi_picture_size(int sheet, int i, int dw, int dh, uint8_t *out, int pitch) {
    const Place *p = &g_place[g_sheet[sheet - 1].first + (uint32_t)i];
    int sw = (int)(p->w * g_k), sh = (int)(p->h * g_k);
    float fx = (float)sw / (float)dw, fy = (float)sh / (float)dh;
    for (int y = 0; y < dh; y++) {
        float y0 = (float)y * fy, y1 = y0 + fy;
        for (int x = 0; x < dw; x++) {
            float x0 = (float)x * fx, x1 = x0 + fx, sum[4] = {0, 0, 0, 0};
            for (int sy = (int)y0; sy < sh && (float)sy < y1; sy++) {
                float wy = ((float)(sy + 1) < y1 ? (float)(sy + 1) : y1) - ((float)sy > y0 ? (float)sy : y0);
                for (int sx = (int)x0; sx < sw && (float)sx < x1; sx++) {
                    float wx = ((float)(sx + 1) < x1 ? (float)(sx + 1) : x1) - ((float)sx > x0 ? (float)sx : x0);
                    const uint8_t *q = p->rgba + ((size_t)sy * (size_t)sw + (size_t)sx) * 4;
                    for (int k = 0; k < 4; k++) sum[k] += (float)q[k] * wx * wy;
                }
            }
            uint8_t *o = out + ((size_t)y * (size_t)pitch + (size_t)x) * 4;
            for (int k = 0; k < 4; k++) {
                float v = sum[k] / (fx * fy) + 0.5f;
                o[k] = (uint8_t)(v > 255 ? 255 : v);
            }
        }
    }
}
