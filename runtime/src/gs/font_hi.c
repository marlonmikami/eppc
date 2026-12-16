/* The sharper dialog font (docs/HIGH_RESOLUTION.md 4.8).
 *
 * The game draws its English text from one 4-bit texture in GS memory (DATA/SYSTEM.DAT's
 * eng.dat: 256 x 288 texels at TBP 0x3dc0, width 4): two 2-bit fonts, the low bits for the
 * even character codes and the high bits for the odd ones, 24 x 24 cells, ten to a row; the
 * CLUT picks the font (CSA 0 or 1). Each letter is a sprite reading its cell with bilinear
 * filtering. At an internal resolution above 1 the hardware renderer can read such a sprite
 * from a replacement instead: the same cells, S times finer, drawn from a computer font
 * (Windows GDI), each letter sized and placed where the game's letter sits (the game's cap
 * height, its baseline, the centre of its ink; widths squeezed to the game's by one factor
 * per font). The shader turns the coverage back into colour through the game's own CLUT
 * (gs_hw.hlsl font_texel), so colours, shadows and fades stay the game's.
 *
 * A cell is replaced only while GS memory holds exactly the disc's letters there: a copy of
 * GS memory follows every upload and copy that reaches the font's blocks (the game puts
 * other pictures over its last rows in places), and each cell is compared with eng.dat. */
#include <windows.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "font_hi.h"

#define F_TBP 0x3dc0u
#define F_TBW 4u
#define CELL 24
#define PER_ROW 10
#define NCELL 112                           /* 224 codes, two to a cell */

static uint8_t g_ref[FONT_HI_H][FONT_HI_W];  /* eng.dat, a texel per byte */
static volatile int g_ref_ok;
static int g_base, g_cap;                    /* the baseline row in a cell, the height of H */
static uint32_t g_mirror[GS_VRAM_WORDS];     /* GS memory where the font's blocks are */
static uint32_t g_lo, g_hi;                  /* the font's blocks */
static int g_dirty = 1;
static uint8_t g_cell_ok[NCELL];
static char *volatile g_spec;                /* the font asked for (NULL: the game's) */

static void ranges(void) {
    if (!g_hi) gs_buf_range(F_TBP, F_TBW, PSMT4, FONT_HI_W, FONT_HI_H, &g_lo, &g_hi);
}

static void env_once(void) {
    static int done;
    if (done) return;
    done = 1;
    const char *f = getenv("GS_FONT");       /* gsreplay: the font, and the disc's eng.dat */
    if (f) font_hi_set_face(f);
    const char *r = getenv("GS_FONT_REF");
    if (r) {
        FILE *fp = fopen(r, "rb");
        static uint8_t buf[FONT_HI_W * FONT_HI_H / 2];
        if (fp) {
            size_t n = fread(buf, 1, sizeof buf, fp);
            fclose(fp);
            font_hi_set_reference(buf, n);
        }
    }
}

/* ---- the game's letters ---------------------------------------------------------------- */
static int level(int code, int x, int y) {   /* 0-3 at texel (x, y) of the code's cell */
    int k = code - 0x20, cell = k >> 1;
    int cx = (cell % PER_ROW) * CELL, cy = (cell / PER_ROW) * CELL;
    return (g_ref[cy + y][cx + x] >> ((k & 1) * 2)) & 3;
}

/* the letter's ink (level 1 and up) in its cell: 0 when it has none */
static int ink(int code, int *x0, int *x1, int *y0, int *y1) {
    *x0 = *y0 = CELL; *x1 = *y1 = -1;
    for (int y = 0; y < CELL; y++)
        for (int x = 0; x < CELL; x++)
            if (level(code, x, y)) {
                if (x < *x0) *x0 = x;
                if (x > *x1) *x1 = x;
                if (y < *y0) *y0 = y;
                if (y > *y1) *y1 = y;
            }
    return *x1 >= 0;
}

void font_hi_set_reference(const uint8_t *d, size_t n) {
    if (g_ref_ok || n < sizeof g_ref / 2) return;
    for (int i = 0; i < FONT_HI_W * FONT_HI_H / 2; i++) {
        g_ref[0][2 * i] = d[i] & 15;
        g_ref[0][2 * i + 1] = d[i] >> 4;
    }
    int x0, x1, y0, y1, a0, a1, b0, b1;
    if (!ink('H', &x0, &x1, &y0, &y1) || !ink('x', &a0, &a1, &b0, &b1) || ink(' ', &a0, &a1, &b0, &b1)) {
        gs_logf("font] eng.dat does not look like the English font: sharper text off");
        return;
    }
    ink('x', &a0, &a1, &b0, &b1);
    g_cap = y1 - y0 + 1;
    g_base = y1 + 1;
    if (g_cap < 12 || g_cap > 22 || b1 + 1 != g_base || b1 - b0 + 1 >= g_cap) {
        gs_logf("font] eng.dat: cap height %d, baseline %d: not the expected font, sharper text off", g_cap, g_base);
        return;
    }
    g_dirty = 1;
    MemoryBarrier();
    g_ref_ok = 1;
}

void font_hi_set_face(const char *spec) {
    char *s = NULL;
    if (spec && *spec && _stricmp(spec, "game") != 0) s = _strdup(spec);
    InterlockedExchangePointer((void *volatile *)&g_spec, s);   /* the old one stays: rare */
}

/* ---- GS memory over the font --------------------------------------------------------- */
static void mirror_write(const GsSurf *s, uint32_t x, uint32_t y, uint32_t v) {
    uint32_t a = gs_surf_addr(s, x, y);
    uint32_t *m = g_mirror;
    switch (s->psm) {
    case PSMCT32: case PSMZ32: m[a] = v; break;
    case PSMCT24: case PSMZ24: m[a] = (m[a] & 0xFF000000u) | (v & 0x00FFFFFFu); break;
    case PSMT8H: m[a] = (m[a] & 0x00FFFFFFu) | (v << 24); break;
    case PSMT4HL: m[a] = (m[a] & 0xF0FFFFFFu) | ((v & 15) << 24); break;
    case PSMT4HH: m[a] = (m[a] & 0x0FFFFFFFu) | ((v & 15) << 28); break;
    case PSMT8: ((uint8_t *)m)[a] = (uint8_t)v; break;
    case PSMT4: {
        uint8_t *p = &((uint8_t *)m)[a >> 1];
        *p = (a & 1) ? (uint8_t)((*p & 0x0F) | ((v & 15) << 4)) : (uint8_t)((*p & 0xF0) | (v & 15));
        break;
    }
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: ((uint16_t *)m)[a] = (uint16_t)v; break;
    default: break;
    }
}

void font_hi_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                    const uint32_t *px) {
    if (!w || !n) return;
    ranges();
    uint32_t lo, hi;
    gs_buf_range(bp, bw, psm, x + w, y + (n + w - 1) / w, &lo, &hi);
    if (hi <= g_lo || lo >= g_hi) return;
    GsSurf s;
    gs_surf_init(&s, psm, bp, bw);
    for (uint32_t i = 0; i < n; i++) mirror_write(&s, x + i % w, y + i / w, px[i]);
    g_dirty = 1;
}

void font_hi_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                  uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    ranges();
    uint32_t lo, hi;
    gs_buf_range(dbp, dbw, dpsm, dx + w, dy + h, &lo, &hi);
    if (hi <= g_lo || lo >= g_hi) return;
    /* the source as this copy knows it (only the font's blocks are followed: a cell filled
     * from elsewhere differs from eng.dat and keeps the game's letters) */
    GsSurf src, dst;
    gs_surf_init(&src, spsm, sbp, sbw);
    src.mem = g_mirror;
    gs_surf_init(&dst, dpsm, dbp, dbw);
    for (uint32_t j = 0; j < h; j++)
        for (uint32_t i = 0; i < w; i++) mirror_write(&dst, dx + i, dy + j, gs_surf_read(&src, sx + i, sy + j));
    g_dirty = 1;
}

void font_hi_vram_loaded(void) {
    memcpy(g_mirror, g_gs_vram, sizeof g_mirror);
    g_dirty = 1;
}

static void cells_check(void) {
    GsSurf s;
    gs_surf_init(&s, PSMT4, F_TBP, F_TBW);
    s.mem = g_mirror;
    int n = 0;
    for (int c = 0; c < NCELL; c++) {
        int cx = (c % PER_ROW) * CELL, cy = (c / PER_ROW) * CELL, ok = 1;
        for (int y = 0; y < CELL && ok; y++)
            for (int x = 0; x < CELL; x++)
                if (gs_surf_read(&s, (uint32_t)(cx + x), (uint32_t)(cy + y)) != g_ref[cy + y][cx + x]) { ok = 0; break; }
        g_cell_ok[c] = (uint8_t)ok;
        n += ok;
    }
    static int last = -1;
    if (n != last) gs_logf("font] %d of %d letter cells hold the game's font", n, NCELL);
    last = n;
    g_dirty = 0;
}

int font_hi_sprite(uint32_t tbp, uint32_t tbw, uint32_t tpsm, float u0, float v0, float u1, float v1) {
    env_once();
    if (tbp != F_TBP || tbw != F_TBW || tpsm != PSMT4 || !g_ref_ok || !g_spec) return 0;
    float ua = u0 < u1 ? u0 : u1, ub = u0 < u1 ? u1 : u0, va = v0 < v1 ? v0 : v1, vb = v0 < v1 ? v1 : v0;
    int col = (int)floorf(ua / CELL), row = (int)floorf(va / CELL);
    if (col < 0 || col >= PER_ROW || row < 0 || ub > (float)((col + 1) * CELL) || vb > (float)((row + 1) * CELL))
        return 0;
    int c = row * PER_ROW + col;
    if (c >= NCELL) return 0;
    if (g_dirty) cells_check();
    return g_cell_ok[c];
}

/* ---- the replacement ----------------------------------------------------------------- */
typedef struct Atlas { uint8_t *px; int w, h; } Atlas;
static Atlas g_a;
static int g_ascale;
static const char *g_abuilt;                 /* the spec it was drawn for */
static int g_afailed;

static FIXED fx(double d) {
    FIXED f;
    LONG l = (LONG)lround(d * 65536.0);
    memcpy(&f, &l, sizeof f);
    return f;
}

typedef struct Glyph {
    GLYPHMETRICS gm;
    uint8_t *bits;                           /* 0-64, pitch (w + 3) & ~3 */
    int pitch, x0, x1, y0, y1;               /* its ink (coverage over a third) */
} Glyph;

static int render(HDC dc, wchar_t wc, double xs, double ys, Glyph *g) {
    MAT2 m = {fx(xs), fx(0), fx(0), fx(ys)};
    memset(g, 0, sizeof *g);
    DWORD n = GetGlyphOutlineW(dc, wc, GGO_GRAY8_BITMAP, &g->gm, 0, NULL, &m);
    if (n == GDI_ERROR || n == 0) return 0;
    g->bits = (uint8_t *)malloc(n);
    if (GetGlyphOutlineW(dc, wc, GGO_GRAY8_BITMAP, &g->gm, n, g->bits, &m) == GDI_ERROR) {
        free(g->bits);
        g->bits = NULL;
        return 0;
    }
    int w = (int)g->gm.gmBlackBoxX, h = (int)g->gm.gmBlackBoxY;
    g->pitch = (w + 3) & ~3;
    g->x0 = g->y0 = INT_MAX; g->x1 = g->y1 = -1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (g->bits[y * g->pitch + x] > 21) {
                if (x < g->x0) g->x0 = x;
                if (x > g->x1) g->x1 = x;
                if (y < g->y0) g->y0 = y;
                if (y > g->y1) g->y1 = y;
            }
    if (g->x1 < 0) { free(g->bits); g->bits = NULL; return 0; }
    return 1;
}

static int cmp_d(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

/* a font file's family name (name 1, Windows) and weight (OS/2) */
static int file_face(const wchar_t *path, wchar_t *face, int n, int *weight) {
    FILE *fp = _wfopen(path, L"rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *d = sz > 12 && sz < (64 << 20) ? (uint8_t *)malloc((size_t)sz) : NULL;
    int ok = d && fread(d, 1, (size_t)sz, fp) == (size_t)sz;
    fclose(fp);
    if (!ok) { free(d); return 0; }
#define U16(p) ((uint32_t)(p)[0] << 8 | (p)[1])
#define U32(p) (U16(p) << 16 | U16((p) + 2))
    uint32_t nt = U16(d + 4), name = 0, os2 = 0;
    for (uint32_t i = 0; i < nt && 12 + 16 * i + 16 <= (uint32_t)sz; i++) {
        const uint8_t *r = d + 12 + 16 * i;
        if (!memcmp(r, "name", 4)) name = U32(r + 8);
        if (!memcmp(r, "OS/2", 4)) os2 = U32(r + 8);
    }
    *weight = os2 && os2 + 6 <= (uint32_t)sz ? (int)U16(d + os2 + 4) : FW_NORMAL;
    int found = 0, best = -1;
    if (name && name + 6 <= (uint32_t)sz) {
        uint32_t cnt = U16(d + name + 2), str = name + U16(d + name + 4);
        for (uint32_t i = 0; i < cnt && name + 6 + 12 * i + 12 <= (uint32_t)sz; i++) {
            const uint8_t *r = d + name + 6 + 12 * i;
            if (U16(r) != 3 || U16(r + 6) != 1) continue;
            int pri = U16(r + 4) == 0x409 ? 2 : 1;
            uint32_t len = U16(r + 8), off = str + U16(r + 10);
            if (pri <= best || off + len > (uint32_t)sz || len / 2 >= (uint32_t)n) continue;
            for (uint32_t k = 0; k < len / 2; k++) face[k] = (wchar_t)U16(d + off + 2 * k);
            face[len / 2] = 0;
            best = pri;
            found = 1;
        }
    }
#undef U16
#undef U32
    free(d);
    return found;
}

static HFONT make_font(const wchar_t *face, int weight, int size) {
    return CreateFontW(-size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS,
                       ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
}

/* the game's letter, its bilinear look at S (a code the font lacks) */
static void put_native(Atlas *at, int code, int S, int cx, int cy, int plane) {
    for (int Y = 0; Y < CELL * S; Y++)
        for (int X = 0; X < CELL * S; X++) {
            float px = ((float)X + 0.5f) / (float)S - 0.5f, py = ((float)Y + 0.5f) / (float)S - 0.5f;
            if (px < 0) px = 0;
            if (py < 0) py = 0;
            if (px > CELL - 1) px = CELL - 1;
            if (py > CELL - 1) py = CELL - 1;
            int x0 = (int)px, y0 = (int)py, x1 = x0 < CELL - 1 ? x0 + 1 : x0, y1 = y0 < CELL - 1 ? y0 + 1 : y0;
            float fxp = px - (float)x0, fyp = py - (float)y0;
            float a = (float)level(code, x0, y0) * (1 - fxp) + (float)level(code, x1, y0) * fxp;
            float b = (float)level(code, x0, y1) * (1 - fxp) + (float)level(code, x1, y1) * fxp;
            float v = (a * (1 - fyp) + b * fyp) / 3.0f;
            at->px[((size_t)(cy * S + Y) * (size_t)at->w + (size_t)(cx * S + X)) * 2 + plane] = (uint8_t)lroundf(v * 255.0f);
        }
}

static int build(Atlas *at, const char *spec, int S) {
    wchar_t face[LF_FACESIZE] = {0}, path[MAX_PATH];
    int weight = FW_NORMAL, file = 0;
    size_t sl = strlen(spec);
    const char *ext = sl > 4 ? spec + sl - 4 : "";
    if (!_stricmp(ext, ".ttf") || !_stricmp(ext, ".otf")) {
        wchar_t w[MAX_PATH];
        MultiByteToWideChar(CP_UTF8, 0, spec, -1, w, MAX_PATH);
        if (strchr(spec, '/') || strchr(spec, '\\') || strchr(spec, ':')) {
            wcscpy(path, w);
        } else {                                             /* the fonts folder next to the program */
            GetModuleFileNameW(NULL, path, MAX_PATH);
            wchar_t *e = wcsrchr(path, L'\\');
            if (e) e[1] = 0;
            if (wcslen(path) + wcslen(w) + 7 >= MAX_PATH) return 0;
            wcscat(path, L"fonts\\");
            wcscat(path, w);
        }
        if (!file_face(path, face, LF_FACESIZE, &weight) || !AddFontResourceExW(path, FR_PRIVATE, 0)) {
            gs_logf("font] %s: not found or not a font", spec);
            return 0;
        }
        file = 1;
    } else {                                                 /* "Name" or "Name:weight" */
        char nm[LF_FACESIZE * 3];
        snprintf(nm, sizeof nm, "%s", spec);
        char *c = strrchr(nm, ':');
        if (c) { weight = atoi(c + 1); *c = 0; }
        MultiByteToWideChar(CP_UTF8, 0, nm, -1, face, LF_FACESIZE);
    }
    HDC dc = CreateCompatibleDC(NULL);
    int cap = g_cap * S, size = cap, ok = 0;
    HFONT f = NULL;
    GLYPHMETRICS gm;
    MAT2 id = {fx(1), fx(0), fx(0), fx(1)};
    for (; size < cap * 3; size++) {                         /* H as tall as the game's */
        f = make_font(face, weight, size);
        HGDIOBJ old = SelectObject(dc, f);
        if (size == cap) {
            wchar_t got[LF_FACESIZE];
            GetTextFaceW(dc, LF_FACESIZE, got);
            if (_wcsicmp(got, face) != 0) {
                gs_logf("font] %s: not installed (Windows offers %ls)", spec, got);
                SelectObject(dc, old);
                DeleteObject(f);
                f = NULL;
                break;
            }
        }
        if (GetGlyphOutlineW(dc, L'H', GGO_METRICS, &gm, 0, NULL, &id) != GDI_ERROR && (int)gm.gmBlackBoxY >= cap) {
            ok = 1;
            break;
        }
        SelectObject(dc, old);
        DeleteObject(f);
        f = NULL;
    }
    if (!ok) {
        if (f) DeleteObject(f);
        DeleteDC(dc);
        if (file) RemoveFontResourceExW(path, FR_PRIVATE, 0);
        return 0;
    }
    /* one horizontal squeeze for the font: the game's ink widths over the font's, the median */
    static const char k_set[] = "abcdeghnopqsuvxyzABCDEGHNOPRSUVXZ";
    double r[sizeof k_set];
    int nr = 0;
    for (const char *p = k_set; *p; p++) {
        int x0, x1, y0, y1;
        Glyph g;
        if (!ink(*p, &x0, &x1, &y0, &y1) || !render(dc, (wchar_t)*p, 1, 1, &g)) continue;
        r[nr++] = (double)(x1 - x0 + 1) * S / (double)(g.x1 - g.x0 + 1);
        free(g.bits);
    }
    qsort(r, (size_t)nr, sizeof r[0], cmp_d);
    double xs = nr ? r[nr / 2] : 1.0;
    size_t bytes = (size_t)FONT_HI_W * S * FONT_HI_H * S * 2;
    free(at->px);
    at->px = (uint8_t *)calloc(1, bytes);
    at->w = FONT_HI_W * S;
    at->h = FONT_HI_H * S;
    int drawn = 0, native = 0;
    for (int code = 0x20; code <= 0xFF; code++) {
        int k = code - 0x20, plane = k & 1, cell = k >> 1;
        int cx = (cell % PER_ROW) * CELL, cy = (cell / PER_ROW) * CELL;
        int gx0, gx1, gy0, gy1;
        if (!ink(code, &gx0, &gx1, &gy0, &gy1)) continue;    /* a space */
        char b = (char)code;
        wchar_t wc = 0;
        MultiByteToWideChar(1252, 0, &b, 1, &wc, 1);
        if (code == 0xBC) wc = 0x2191;                       /* the game's arrows (1/4, 1/2 in 1252) */
        if (code == 0xBD) wc = 0x2193;
        WORD gi = 0xFFFF;
        Glyph g = {0};
        int have = wc >= 0x20 && !(wc >= 0x7F && wc < 0xA0) &&
                   GetGlyphIndicesW(dc, &wc, 1, &gi, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR && gi != 0xFFFF &&
                   render(dc, wc, xs, 1, &g);
        if (!have) { put_native(at, code, S, cx, cy, plane); native++; continue; }
        /* wider than the game's letter (+ a texel): narrower; over the cell's top or bottom: as
         * tall as the game's ink, from its top */
        double xs2 = xs, ys2 = 1;
        int tw = g.x1 - g.x0 + 1, maxw = (gx1 - gx0 + 2) * S;
        if (tw > maxw) xs2 = xs * maxw / tw;
        int top = g_base * S - g.gm.gmptGlyphOrigin.y, fit = 0;
        if (top + g.y0 < 0 || top + g.y1 >= CELL * S) {
            ys2 = (double)((gy1 - gy0 + 1) * S) / (double)(g.y1 - g.y0 + 1);
            fit = 1;
        }
        if (xs2 != xs || fit) {
            free(g.bits);
            if (!render(dc, wc, xs2, ys2, &g)) { put_native(at, code, S, cx, cy, plane); native++; continue; }
            top = fit ? gy0 * S - g.y0 : g_base * S - g.gm.gmptGlyphOrigin.y;
        }
        int left = (int)lround((gx0 + gx1 + 1) * 0.5 * S - (g.x0 + g.x1 + 1) * 0.5);
        int w = (int)g.gm.gmBlackBoxX, h = (int)g.gm.gmBlackBoxY;
        for (int y = 0; y < h; y++) {
            int Y = top + y;
            if (Y < 0 || Y >= CELL * S) continue;
            for (int x = 0; x < w; x++) {
                int X = left + x;
                if (X < 0 || X >= CELL * S) continue;
                int v = g.bits[y * g.pitch + x];
                at->px[((size_t)(cy * S + Y) * (size_t)at->w + (size_t)(cx * S + X)) * 2 + plane] =
                    (uint8_t)(v >= 64 ? 255 : v * 4);
            }
        }
        free(g.bits);
        drawn++;
    }
    SelectObject(dc, GetStockObject(SYSTEM_FONT));
    DeleteObject(f);
    DeleteDC(dc);
    if (file) RemoveFontResourceExW(path, FR_PRIVATE, 0);
    gs_logf("font] %s at %dx: size %d, width x%.3f, %d letters drawn, %d kept from the game", spec, S, size, xs, drawn,
            native);
    return 1;
}

const uint8_t *font_hi_atlas(int scale, int *changed, int *w, int *h) {
    env_once();
    *changed = 0;
    const char *spec = g_spec;
    if (!spec || !g_ref_ok || scale < 2) return NULL;
    if (spec != g_abuilt || scale != g_ascale) {
        g_abuilt = spec;
        g_ascale = scale;
        double t0 = (double)GetTickCount64();
        g_afailed = !build(&g_a, spec, scale);
        if (!g_afailed) gs_logf("font] drawn in %.0f ms", (double)GetTickCount64() - t0);
        *changed = 1;
    }
    if (g_afailed) return NULL;
    *w = g_a.w;
    *h = g_a.h;
    return g_a.px;
}

/* the settings menu's letters (overlay.cpp): its text and its titles are two sizes, so the last
 * two scales are kept. Its own copies: the menu is drawn on another thread than the game */
int font_hi_letter(int code, int scale, uint8_t *out) {
    static struct { Atlas a; int scale, ok; const char *spec; } kept[2];
    static int next;
    const char *spec = g_spec;
    if (!spec || !g_ref_ok || scale < 2 || scale > 12 || code < 0x20 || code > 0xFF) return 0;
    int i = 0;
    while (i < 2 && !(kept[i].scale == scale && kept[i].spec == spec)) i++;
    if (i == 2) {
        i = next;
        next ^= 1;
        kept[i].scale = scale;
        kept[i].spec = spec;
        kept[i].ok = build(&kept[i].a, spec, scale);
    }
    if (!kept[i].ok) return 0;
    int k = code - 0x20, cell = k >> 1, n = CELL * scale;
    const uint8_t *p = kept[i].a.px + ((size_t)(cell / PER_ROW * n) * (size_t)kept[i].a.w + (size_t)(cell % PER_ROW * n)) * 2 + (k & 1);
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++) out[y * n + x] = p[((size_t)y * (size_t)kept[i].a.w + (size_t)x) * 2];
    return 1;
}
