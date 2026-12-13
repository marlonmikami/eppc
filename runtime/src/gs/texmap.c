/* EP_TEXMAP=1: the texture map (docs/TEXTURE_MAP.md, tools/texmap.py). For every
 * picture on screen: which file each drawn texture comes from and which part of
 * it. Measurement only: nothing is changed.
 *
 *   files     every file the game loads (texmap_file, from the file loader) is kept;
 *             TIM2 pictures inside are found by their headers
 *   uploads   each GS upload (host -> local) is matched by content to the bytes of
 *             a loaded file (any picture, any upload format: the bytes are the
 *             same); every GS memory byte it writes remembers its file offset
 *   draws     each textured draw looks up the owners of its first and last texel:
 *             file, picture, rectangle in the picture's pixels
 *   frames    a frame ends when the game draws to the other buffer of its frame
 *             buffer pair (same width and format, other address)
 *   shots     texmap_shot(N) (the script's screenshot step) writes
 *             texmap_shot_N.json: the last whole frame's sprites
 *
 * Uploads that match no file (made by the game at run time) are named by their
 * content hash; textures read from pages the GS drew to are "target:<fbp>".
 * Game-neutral: nothing here knows the game. */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "gs.h"
#include "gs_internal.h"
#include "gs_study.h"
#include "texmap.h"
#include "../watchdog.h"
#include "thread_check.h"

static int g_on;
/* cost, host cycles: uploads (hash, match, owner marks), draws; counts */
static uint64_t g_cyc_up, g_cyc_match, g_cyc_draw, g_n_up, g_n_match, g_n_fill, g_n_draw;
static SRWLOCK g_lock = SRWLOCK_INIT;

/* ---- files ------------------------------------------------------------------------ */
typedef struct { uint32_t img, imgsize, w, h, bpp; } Pic;
#define MAXPIC 32
typedef struct {
    char path[128];
    uint8_t *data;
    uint32_t size, cap, seq;
    int parsed, npic;
    Pic pic[MAXPIC];
} File;
#define MAXF 1024
static File g_files[MAXF];
static int g_nf;
static uint32_t g_seq;

static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint32_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }

/* Files arrive on the loader's thread and wait in a queue (its own small lock):
 * the loader never waits for the GS thread's searches, so loads finish when
 * they would without the map. The GS thread takes them in (take_files) under
 * the main lock. */
typedef struct Pending { struct Pending *next; char path[128]; uint32_t pos, n; uint8_t data[]; } Pending;
static SRWLOCK g_qlock = SRWLOCK_INIT;
static Pending *g_qhead, *g_qtail;

void texmap_file(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n) {
    if (!g_on || !n) return;
    Pending *q = (Pending *)malloc(sizeof(Pending) + n);
    if (!q) return;
    q->next = NULL;
    snprintf(q->path, sizeof q->path, "%s", path);
    q->pos = pos;
    q->n = n;
    memcpy(q->data, buf, n);
    AcquireSRWLockExclusive(&g_qlock);
    if (g_qtail) g_qtail->next = q;
    else g_qhead = q;
    g_qtail = q;
    ReleaseSRWLockExclusive(&g_qlock);
}

static void file_add(const Pending *q) {
    File *f = NULL;
    for (int k = 0; k < g_nf; k++)
        if (!strcmp(g_files[k].path, q->path)) { f = &g_files[k]; break; }
    if (!f) {
        if (g_nf < MAXF) f = &g_files[g_nf++];
        else {                                          /* the oldest goes */
            f = &g_files[0];
            for (int k = 1; k < MAXF; k++)
                if (g_files[k].seq < f->seq) f = &g_files[k];
        }
        free(f->data);
        memset(f, 0, sizeof *f);
        snprintf(f->path, sizeof f->path, "%s", q->path);
    }
    if (q->pos == 0) f->size = 0;
    if (q->pos + q->n > f->cap) {
        f->cap = q->pos + q->n;
        f->data = (uint8_t *)realloc(f->data, f->cap);
    }
    memcpy(f->data + q->pos, q->data, q->n);
    if (q->pos + q->n > f->size) f->size = q->pos + q->n;
    f->parsed = 0;
    f->seq = ++g_seq;
}

/* under the main lock */
static void take_files(void) {
    if (!g_qhead) return;                   /* a racy peek: the next call takes it */
    AcquireSRWLockExclusive(&g_qlock);
    Pending *q = g_qhead;
    g_qhead = g_qtail = NULL;
    ReleaseSRWLockExclusive(&g_qlock);
    while (q) {
        Pending *next = q->next;
        file_add(q);
        free(q);
        q = next;
    }
}

/* the TIM2 pictures in a file (at its start or packed inside another file) */
static void parse(File *f) {
    if (f->parsed) return;
    f->parsed = 1;
    f->npic = 0;
    for (uint32_t base = 0; base + 16 <= f->size && f->npic < MAXPIC; base += 16) {
        const uint8_t *d = f->data;
        if (memcmp(d + base, "TIM2", 4)) continue;
        uint32_t count = rd16(d + base + 6);
        uint32_t p = base + (d[base + 5] ? 128 : 16);
        for (uint32_t k = 0; k < count && p + 48 <= f->size && f->npic < MAXPIC; k++) {
            uint32_t total = rd32(d + p), imgsize = rd32(d + p + 8), hsz = rd16(d + p + 12);
            static const int bpp_of[] = {0, 16, 24, 32, 4, 8};
            int type = d[p + 19];
            Pic *pc = &f->pic[f->npic];
            pc->bpp = type >= 1 && type <= 5 ? (uint32_t)bpp_of[type] : 0;
            pc->w = rd16(d + p + 20);
            pc->h = rd16(d + p + 22);
            pc->img = p + hsz;
            pc->imgsize = imgsize;
            if (!total || !pc->bpp || pc->img + imgsize > f->size) break;
            f->npic++;
            p += total;
        }
    }
}

static int pic_at(File *f, uint32_t off) {
    parse(f);
    for (int k = 0; k < f->npic; k++)
        if (off >= f->pic[k].img && off < f->pic[k].img + f->pic[k].imgsize) return k;
    return -1;
}

/* ---- uploads ---------------------------------------------------------------------- */
/* uploads that match no file: content hash and size */
typedef struct { uint64_t hash; uint32_t psm, w, h; } Unk;
#define MAXU 4096
static Unk g_unk[MAXU];
static int g_nu;

/* matched uploads by content: hash -> file, start, stride (file -1: none) */
typedef struct { uint64_t hash; int file, unk; uint32_t start, stride, seq; } Match;
#define MCACHE 8192
static Match g_cache[MCACHE];

#define SRC_UNK 0x10000      /* sources: file index, or SRC_UNK + unmatched upload */

static uint64_t fnv(const uint8_t *p, size_t n, uint64_t h) {
    size_t k = 0;
    for (; k + 8 <= n; k += 8) {
        uint64_t w;
        memcpy(&w, p + k, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; k < n; k++) h = (h ^ p[k]) * 0x100000001b3ull;
    return h;
}

/* Uploads as rectangles, listed on the 8 KB pages of GS memory they cover,
 * newest first. A draw's texel is looked up on its page: the newest upload
 * whose rectangle holds that very address (checked) owns it. No per-byte work:
 * the game uploads textures again and again into shared pages. */
typedef struct { uint32_t id, psm, bp, bw, sx, sy, w, h, bits, rowbytes, start, stride; int src; } Up;
#define NUP 65536
static Up g_up[NUP];
static uint32_t g_nup;
#define NPAGE 512
#define PER_PAGE 24
static uint32_t g_pg[NPAGE][PER_PAGE];
static uint64_t g_lookups, g_misses;

static const uint8_t *find(const uint8_t *hay, size_t hn, const uint8_t *nd, size_t nn) {
    if (nn == 0 || hn < nn) return NULL;
    const uint8_t *end = hay + hn - nn;
    for (const uint8_t *p = hay; p <= end;) {
        p = (const uint8_t *)memchr(p, nd[0], (size_t)(end - p) + 1);
        if (!p) return NULL;
        if (!memcmp(p, nd, nn)) return p;
        p++;
    }
    return NULL;
}

/* the file holding these rows (contiguous, or rows of a wider picture) */
static int match(const uint8_t *px, uint32_t rowbytes, uint32_t rows, uint32_t *start, uint32_t *stride) {
    uint32_t key = rows;
    for (uint32_t r = 0; r < rows && key == rows; r++) {
        const uint8_t *row = px + (size_t)r * rowbytes;
        for (uint32_t j = 1; j < rowbytes; j++)
            if (row[j] != row[0]) { key = r; break; }
    }
    if (key == rows || rowbytes < 4) return -1;             /* one colour: anything matches */
    const uint8_t *kr = px + (size_t)key * rowbytes;
    /* search for the row from its first byte that differs, not from its start: a
     * dark row would otherwise stop at every dark byte of every file and compare a
     * whole row there (seen: a fade-in after the New Game movie took minutes) */
    uint32_t a0 = 1;
    while (kr[a0] == kr[0]) a0++;
    uint32_t alen = rowbytes - a0 < 16 ? rowbytes - a0 : 16;
    /* newest files first */
    static int order[MAXF];
    int n = 0;
    for (int k = 0; k < g_nf; k++) order[n++] = k;
    for (int a = 1; a < n; a++) {
        int t = order[a], b = a;
        while (b > 0 && g_files[order[b - 1]].seq < g_files[t].seq) { order[b] = order[b - 1]; b--; }
        order[b] = t;
    }
    for (int i = 0; i < n; i++) {
        File *f = &g_files[order[i]];
        const uint8_t *p = f->data;
        while ((p = find(p, f->size - (size_t)(p - f->data), kr + a0, alen))) {
            if ((size_t)(p - f->data) < a0 || (size_t)(p - f->data) - a0 + rowbytes > f->size ||
                memcmp(p - a0, kr, rowbytes)) { p++; continue; }
            uint32_t o = (uint32_t)(p - f->data) - a0;
            uint32_t cand[2] = {rowbytes, 0};
            int pk = pic_at(f, o);
            if (pk >= 0) cand[1] = f->pic[pk].w * f->pic[pk].bpp / 8;
            for (int c = 0; c < 2; c++) {
                uint32_t s = cand[c];
                if (!s || s < rowbytes || o < key * s) continue;
                uint32_t st = o - key * s;
                if ((uint64_t)st + (uint64_t)(rows - 1) * s + rowbytes > f->size) continue;
                uint32_t r = 0;
                for (; r < rows; r++)
                    if (memcmp(f->data + st + (size_t)r * s, px + (size_t)r * rowbytes, rowbytes)) break;
                if (r == rows) { *start = st; *stride = s; return order[i]; }
            }
            p++;
        }
    }
    return -1;
}

/* GS memory byte of texel (x, y) in a format; *nib: which half for 4-bit */
static int byte_addr(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t *a, int *nib) {
    *nib = 0;
    switch (psm) {
    case PSMCT32: case PSMCT24: *a = gs_addr32(bp, bw, x, y, 0) * 4; return 1;
    case PSMZ32: case PSMZ24: *a = gs_addr32(bp, bw, x, y, 1) * 4; return 1;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
        *a = gs_addr16(bp, bw, x, y, psm == PSMCT16S || psm == PSMZ16S, psm >= PSMZ32) * 2; return 1;
    case PSMT8: *a = gs_addr8(bp, bw, x, y); return 1;
    case PSMT4: { uint32_t n = gs_addr4(bp, bw, x, y); *a = n >> 1; *nib = (int)(n & 1); return 1; }
    case PSMT8H: case PSMT4HL: case PSMT4HH: *a = gs_addr32(bp, bw, x, y, 0) * 4 + 3; return 1;
    default: return 0;
    }
}

static void on_upload_(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t sx, uint32_t sy, uint32_t w, uint32_t n,
                       const uint32_t *px);
static void do_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t sx, uint32_t sy, uint32_t w, uint32_t n,
                      const uint32_t *px) {
    uint64_t c0 = __builtin_ia32_rdtsc();
    on_upload_(psm, bp, bw, sx, sy, w, n, px);
    g_cyc_up += __builtin_ia32_rdtsc() - c0;
    g_n_up++;
}

static void on_upload_(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t sx, uint32_t sy, uint32_t w, uint32_t n,
                       const uint32_t *px) {
    int bits;
    switch (psm) {
    case PSMCT32: case PSMZ32: bits = 32; break;
    case PSMCT24: case PSMZ24: bits = 24; break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: bits = 16; break;
    case PSMT8: bits = 8; break;
    case PSMT4: bits = 4; break;
    default: return;
    }
    uint32_t h = n / w;
    if (!w || !h || (bits == 4 && (w & 1))) return;
    uint32_t rowbytes = w * (uint32_t)bits / 8;
    uint8_t *b = (uint8_t *)malloc((size_t)rowbytes * h);
    for (uint32_t y = 0; y < h; y++) {
        const uint32_t *s = px + (size_t)y * w;
        uint8_t *d = b + (size_t)y * rowbytes;
        switch (bits) {
        case 32: memcpy(d, s, (size_t)w * 4); break;
        case 24: for (uint32_t x = 0; x < w; x++) { d[3 * x] = (uint8_t)s[x]; d[3 * x + 1] = (uint8_t)(s[x] >> 8); d[3 * x + 2] = (uint8_t)(s[x] >> 16); } break;
        case 16: for (uint32_t x = 0; x < w; x++) { d[2 * x] = (uint8_t)s[x]; d[2 * x + 1] = (uint8_t)(s[x] >> 8); } break;
        case 8: for (uint32_t x = 0; x < w; x++) d[x] = (uint8_t)s[x]; break;
        case 4: for (uint32_t x = 0; x < w; x += 2) d[x / 2] = (uint8_t)((s[x] & 15) | ((s[x + 1] & 15) << 4)); break;
        }
    }
    uint64_t hash = fnv(b, (size_t)rowbytes * h, 0xcbf29ce484222325ull ^ ((uint64_t)w << 40) ^ psm);
    AcquireSRWLockExclusive(&g_lock);
    take_files();
    Match *m = &g_cache[hash % MCACHE];
    if (m->hash != hash || (m->file >= 0 && m->seq != g_files[m->file].seq)) {
        m->hash = hash;
        m->unk = -1;
        uint64_t c1 = __builtin_ia32_rdtsc();
        m->file = match(b, rowbytes, h, &m->start, &m->stride);
        uint64_t dc = __builtin_ia32_rdtsc() - c1;
        g_cyc_match += dc;
        if (dc > 200000000ull) {                         /* a slow search: say which upload */
            uint64_t tot = 0;
            for (int k = 0; k < g_nf; k++) tot += g_files[k].size;
            ep_log("texmap", "slow search: %llu Mcycles, upload psm %02x %ux%u at %04x, %d files %llu KB, found %d",
                   (unsigned long long)(dc / 1000000), psm, w, h, bp, g_nf, (unsigned long long)(tot / 1024), m->file);
        }
        g_n_match++;
        if (m->file >= 0) {
            m->seq = g_files[m->file].seq;
            if (getenv("EP_TEXMAP_TRACE"))
                ep_log("texmap", "upload %ux%u psm %02x to %04x bw %u at %u,%u: %s +%u", w, h, psm, bp, bw, sx, sy,
                       g_files[m->file].path, m->start);
        }
        else {
            for (int k = 0; k < g_nu; k++)
                if (g_unk[k].hash == hash) { m->unk = k; break; }
            if (m->unk < 0 && g_nu < MAXU) {
                if (getenv("EP_TEXMAP_TRACE"))
                    ep_log("texmap", "upload %ux%u psm %02x to %04x bw %u at %u,%u: no file (%016llx)", w, h, psm, bp, bw, sx, sy,
                           (unsigned long long)hash);
                m->unk = g_nu;
                g_unk[g_nu++] = (Unk){hash, psm, w, h};
            }
        }
    }
    /* the pages it covers: a rectangle's pages lie between its corners' pages */
    uint32_t pmin = NPAGE, pmax = 0;
    {
        uint32_t cx[2] = {sx, sx + w - 1}, cy[2] = {sy, sy + h - 1};
        for (int i = 0; i < 2; i++)
            for (int j = 0; j < 2; j++) {
                uint32_t a;
                int nib;
                if (!byte_addr(psm, bp, bw, cx[i], cy[j], &a, &nib)) continue;
                uint32_t pg = (a >> 13) & (NPAGE - 1);
                if (pg < pmin) pmin = pg;
                if (pg > pmax) pmax = pg;
            }
    }
    int src = m->file >= 0 ? m->file : m->unk >= 0 ? SRC_UNK + m->unk : -1;
    uint32_t start = m->file >= 0 ? m->start : 0, stride = m->file >= 0 ? m->stride : rowbytes;
    if (pmin <= pmax && src >= 0) {
        /* the same upload again, already the newest there: nothing to do */
        uint32_t top = g_pg[pmin][0];
        Up *t = top ? &g_up[top % NUP] : NULL;
        if (!(t && t->id == top && t->src == src && t->start == start && t->psm == psm && t->bp == bp && t->bw == bw &&
              t->sx == sx && t->sy == sy && t->w == w && t->h == h)) {
            uint32_t id = ++g_nup;
            if (id % NUP == 0) id = ++g_nup;            /* 0 means empty */
            g_up[id % NUP] = (Up){id, psm, bp, bw, sx, sy, w, h, (uint32_t)bits, rowbytes, start, stride, src};
            for (uint32_t pg = pmin; pg <= pmax; pg++) {
                memmove(&g_pg[pg][1], &g_pg[pg][0], (PER_PAGE - 1) * sizeof(uint32_t));
                g_pg[pg][0] = id;
            }
        }
    }
    g_n_fill++;
    ReleaseSRWLockExclusive(&g_lock);
    free(b);
}

/* ---- frames ----------------------------------------------------------------------- */
typedef struct {
    int src, pic, prim;             /* src: file index, SRC_UNK + n, -2 target, -3 unknown memory */
    uint32_t key2;                  /* target fbp / tbp for -2 / -3 */
    int x0, y0, x1, y1;             /* in the picture (or upload) */
    int sx0, sy0, sx1, sy1;         /* screen box, all draws */
    uint32_t psm, n;
    int pw, ph;                     /* picture (or upload) size */
} Rec;
#define FRAME_MAX 8192
#define FRAME_HASH 16384
typedef struct { Rec r[FRAME_MAX]; int n; uint32_t fbp; long vblank; int16_t idx[FRAME_HASH]; } Frame;
static Frame g_fr[2];
static int g_cur;
static struct { uint32_t fbp, fbw, psm; int set; } g_main;

/* render targets recently drawn: their block ranges */
static struct { uint32_t fbp, end; } g_tgt[8];

static void target_note(const GsStudyDraw *d) {
    int ph = (d->fpsm == PSMCT16 || d->fpsm == PSMCT16S || d->fpsm == PSMZ16 || d->fpsm == PSMZ16S) ? 64 : 32;
    uint32_t pages_y = (uint32_t)(d->y1 < 0 ? 0 : d->y1) / (uint32_t)ph + 1;
    uint32_t end = d->fbp + pages_y * (d->fbw ? d->fbw : 1) * 32;
    for (int k = 0; k < 8; k++)
        if (g_tgt[k].fbp == d->fbp) { if (end > g_tgt[k].end) g_tgt[k].end = end; return; }
    memmove(&g_tgt[1], &g_tgt[0], 7 * sizeof g_tgt[0]);
    g_tgt[0].fbp = d->fbp;
    g_tgt[0].end = end;
}

static int target_of(uint32_t tbp) {
    for (int k = 0; k < 8; k++)
        if (g_tgt[k].end && tbp >= g_tgt[k].fbp && tbp < g_tgt[k].end) return k;
    return -1;
}

static void page_dims(uint32_t psm, uint32_t *pw, uint32_t *ph) {
    switch (psm) {
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: *pw = 64; *ph = 64; break;
    case PSMT8: *pw = 128; *ph = 64; break;
    case PSMT4: *pw = 128; *ph = 128; break;
    default: *pw = 64; *ph = 32; break;
    }
}

static int psm_bits(uint32_t psm) {
    switch (psm) {
    case PSMCT32: case PSMZ32: return 32;
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    case PSMT8: return 8;
    case PSMT4: return 4;
    default: return 0;
    }
}

/* owner of a texel -> source, picture, x, y */
static int locate(uint32_t psm, uint32_t tbp, uint32_t tbw, int u, int v, int *src, int *pic, int *x, int *y, int *pw, int *ph) {
    uint32_t a;
    int nib;
    if (!byte_addr(psm, tbp, tbw, (uint32_t)u, (uint32_t)v, &a, &nib)) return 0;
    g_lookups++;
    uint32_t pg = (a >> 13) & (NPAGE - 1);
    int bits = psm_bits(psm);
    for (int k = 0; k < PER_PAGE; k++) {
        uint32_t id = g_pg[pg][k];
        if (!id) break;
        Up *r = &g_up[id % NUP];
        if (r->id != id || (int)r->bits != bits || r->psm != psm) continue;
        /* the texel in the upload's buffer: the same base, or whole pages further */
        uint32_t bx = (uint32_t)u, by = (uint32_t)v;
        if (tbp != r->bp) {
            uint32_t pw, ph;
            page_dims(psm, &pw, &ph);
            uint32_t d = tbp - r->bp, ppr = r->bw * 64 / pw;
            if (tbp < r->bp || d % 32 || tbw != r->bw || !ppr) continue;
            bx += (d / 32) % ppr * pw;
            by += (d / 32) / ppr * ph;
        }
        if (bx < r->sx || by < r->sy || bx >= r->sx + r->w || by >= r->sy + r->h) continue;
        uint32_t a2;
        int nib2;
        if (!byte_addr(r->psm, r->bp, r->bw, bx, by, &a2, &nib2) || a2 != a || nib2 != nib) continue;
        uint32_t ux = bx - r->sx, uy = by - r->sy;
        uint32_t off = r->start + uy * r->stride + (bits == 4 ? ux / 2 : ux * (uint32_t)bits / 8);
        File *f = r->src >= SRC_UNK ? NULL : &g_files[r->src];
        int pk = f ? pic_at(f, off) : -1;
        if (pk < 0) {           /* made at run time, or a file of raw pixels (e.g. a font): as uploaded */
            *src = r->src; *pic = -1; *x = (int)ux; *y = (int)uy; *pw = (int)r->w; *ph = (int)r->h;
            return 1;
        }
        Pic *p = &f->pic[pk];
        *pw = (int)p->w; *ph = (int)p->h;
        uint64_t idx = (uint64_t)(off - p->img) * 8 / p->bpp + (p->bpp == 4 && bits == 4 ? (ux & 1) : 0);
        *src = r->src; *pic = pk;
        *x = (int)(idx % p->w); *y = (int)(idx / p->w);
        return 1;
    }
    g_misses++;
    return 0;
}

static uint32_t rec_hash(const Rec *r) {
    uint32_t h = 2166136261u;
    int f[9] = {r->src, r->pic, (int)r->key2, r->x0, r->y0, r->x1, r->y1, r->prim, 0};
    for (int k = 0; k < 8; k++) h = (h ^ (uint32_t)f[k]) * 16777619u;
    return h;
}

static void frame_reset(Frame *fr) {
    fr->n = 0;
    memset(fr->idx, 0xFF, sizeof fr->idx);
}

static void add(Frame *fr, const Rec *r, const GsStudyDraw *d) {
    uint32_t slot = rec_hash(r) & (FRAME_HASH - 1);
    for (; fr->idx[slot] >= 0; slot = (slot + 1) & (FRAME_HASH - 1)) {
        Rec *e = &fr->r[fr->idx[slot]];
        if (e->src == r->src && e->pic == r->pic && e->key2 == r->key2 && e->x0 == r->x0 && e->y0 == r->y0 && e->x1 == r->x1 &&
            e->y1 == r->y1 && e->prim == r->prim) {
            e->n++;
            if (d->x0 < e->sx0) e->sx0 = d->x0;
            if (d->y0 < e->sy0) e->sy0 = d->y0;
            if (d->x1 > e->sx1) e->sx1 = d->x1;
            if (d->y1 > e->sy1) e->sy1 = d->y1;
            return;
        }
    }
    if (fr->n >= FRAME_MAX) return;
    fr->idx[slot] = (int16_t)fr->n;
    Rec *e = &fr->r[fr->n++];
    *e = *r;
    e->n = 1;
    e->sx0 = d->x0; e->sy0 = d->y0; e->sx1 = d->x1; e->sy1 = d->y1;
}

/* EP_TEXMAP_WATCH=<file>:x,y,w,h (with EP_TEXMAP=1): log each second in which a draw
 * uses that part of a file whose game path contains <file> (e.g.
 * sysicn.tm2:72,48,48,24, a sheet's cell), with where it went on screen; the window's
 * picture is saved the first three times (present_shot_900..902.png). Finds whether
 * and where a sprite is ever drawn (2026-12-12: the SELECT prompt). */
static char g_watch_file[64];
static int g_watch_r[4], g_watch_on, g_watch_shots;
static long g_watch_last = -1000;
static unsigned long long g_watch_n;

static void watch_check(const Rec *r, const GsStudyDraw *d) {
    if (!g_watch_on || r->src < 0 || r->src >= g_nf || !strstr(g_files[r->src].path, g_watch_file)) return;
    if (r->x1 < g_watch_r[0] || r->x0 >= g_watch_r[0] + g_watch_r[2] || r->y1 < g_watch_r[1] ||
        r->y0 >= g_watch_r[1] + g_watch_r[3])
        return;
    extern volatile long g_vblank_count;
    g_watch_n++;
    long vb = g_vblank_count;
    if (vb - g_watch_last < 60) return;
    g_watch_last = vb;
    ep_log("texmap", "WATCH %s (%d,%d)-(%d,%d) drawn at screen (%d,%d)-(%d,%d), vblank %ld (%llu draws so far)",
           g_files[r->src].path, r->x0, r->y0, r->x1, r->y1, d->x0, d->y0, d->x1, d->y1, vb, g_watch_n);
    if (g_watch_shots < 3) {
        extern volatile int g_present_shot;
        g_present_shot = 900 + g_watch_shots + 1;
        g_watch_shots++;
    }
}

static void on_draw_(const GsStudyDraw *d);
static void do_draw(const GsStudyDraw *d) {
    uint64_t c0 = __builtin_ia32_rdtsc();
    on_draw_(d);
    g_cyc_draw += __builtin_ia32_rdtsc() - c0;
    g_n_draw++;
}

static void on_draw_(const GsStudyDraw *d) {
    AcquireSRWLockExclusive(&g_lock);
    /* a frame ends when the game draws to the other buffer of its pair */
    if (d->fbw >= 8) {
        if (!g_main.set) { g_main.set = 1; g_main.fbp = d->fbp; g_main.fbw = d->fbw; g_main.psm = d->fpsm; }
        else if (d->fbw == g_main.fbw && d->fpsm == g_main.psm && d->fbp != g_main.fbp) {
            extern volatile long g_vblank_count;
            g_fr[g_cur].fbp = g_main.fbp;
            g_fr[g_cur].vblank = g_vblank_count;
            g_cur ^= 1;
            frame_reset(&g_fr[g_cur]);
            g_main.fbp = d->fbp;
        }
    }
    if (d->tme) {
        Rec r;
        memset(&r, 0, sizeof r);
        r.prim = d->type;
        r.psm = d->tpsm;
        /* the uploaded file first: the game draws masks into the same pages it
         * streams textures through; else a page the GS drew to (e.g. the
         * anti-flicker pass reads its frame buffer) */
        int t;
        int s0, p0, x0, y0, s1, p1, x1, y1, w0, h0, w1, h1;
        if (locate(d->tpsm, d->tbp, d->tbw, d->u0, d->v0, &s0, &p0, &x0, &y0, &w0, &h0)) {
            r.pw = w0; r.ph = h0;
            if (!locate(d->tpsm, d->tbp, d->tbw, d->u1, d->v1, &s1, &p1, &x1, &y1, &w1, &h1) || s1 != s0 || p1 != p0) {
                x1 = x0; y1 = y0;
            }
            r.src = s0; r.pic = p0;
            r.x0 = x0 < x1 ? x0 : x1; r.x1 = x0 < x1 ? x1 : x0;
            r.y0 = y0 < y1 ? y0 : y1; r.y1 = y0 < y1 ? y1 : y0;
            add(&g_fr[g_cur], &r, d);
            watch_check(&r, d);
        } else if ((t = target_of(d->tbp)) >= 0) {
            r.src = -2; r.key2 = g_tgt[t].fbp;
            r.x0 = d->u0; r.y0 = d->v0; r.x1 = d->u1; r.y1 = d->v1;
            add(&g_fr[g_cur], &r, d);
        } else {
            r.src = -3; r.key2 = d->tbp;
            r.x0 = d->u0; r.y0 = d->v0; r.x1 = d->u1; r.y1 = d->v1;
            add(&g_fr[g_cur], &r, d);
        }
    }
    target_note(d);
    ReleaseSRWLockExclusive(&g_lock);
}

/* ---- the worker ----------------------------------------------------------------------
 * The hooks run on the GS front end, which may be the game's own thread: they
 * only copy the draw or upload into a queue, and a worker thread does the rest.
 * The game's timing stays as it is without the map (scripted routes replay the
 * same). texmap_shot waits until the worker has caught up. */
typedef struct { int kind; GsStudyDraw d; uint32_t psm, bp, bw, sx, sy, w, n; uint32_t *px; } Ev;
static SRWLOCK g_evlock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_evcv = CONDITION_VARIABLE_INIT, g_donecv = CONDITION_VARIABLE_INIT;
static Ev *g_ev;
static size_t g_evn, g_evcap;
static uint64_t g_pushed, g_done, g_cyc_push;

static void push(const Ev *e) {
    uint64_t c0 = __builtin_ia32_rdtsc();
    AcquireSRWLockExclusive(&g_evlock);
    if (g_evn == g_evcap) {
        size_t cap = g_evcap ? g_evcap * 2 : 65536;
        Ev *n = (Ev *)realloc(g_ev, cap * sizeof(Ev));
        if (!n) { ReleaseSRWLockExclusive(&g_evlock); free(e->px); return; }
        g_ev = n;
        g_evcap = cap;
    }
    int wake = g_evn == 0;
    g_ev[g_evn++] = *e;
    g_pushed++;
    ReleaseSRWLockExclusive(&g_evlock);
    if (wake) WakeConditionVariable(&g_evcv);
    g_cyc_push += __builtin_ia32_rdtsc() - c0;
}

/* EP_TEXMAP_TRACE: copies inside GS memory (they move textures without an upload) */
static void on_trx(int dir, uint32_t sbp, uint32_t sbw, uint32_t spsm, uint32_t ssx, uint32_t ssy, uint32_t dbp, uint32_t dbw,
                   uint32_t dpsm, uint32_t dsx, uint32_t dsy, uint32_t w, uint32_t h) {
    if (dir == 2)
        ep_log("texmap", "copy %ux%u from %04x bw %u psm %02x at %u,%u to %04x bw %u psm %02x at %u,%u", w, h, sbp, sbw, spsm, ssx,
               ssy, dbp, dbw, dpsm, dsx, dsy);
}

static void on_draw(const GsStudyDraw *d) {
    Ev e;
    e.kind = 0;
    e.d = *d;
    e.px = NULL;
    push(&e);
}

static void on_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t sx, uint32_t sy, uint32_t w, uint32_t n,
                      const uint32_t *px) {
    Ev e;
    e.kind = 1;
    e.psm = psm; e.bp = bp; e.bw = bw; e.sx = sx; e.sy = sy; e.w = w; e.n = n;
    e.px = (uint32_t *)malloc((size_t)n * 4);
    if (!e.px) return;
    memcpy(e.px, px, (size_t)n * 4);
    push(&e);
}

static DWORD WINAPI worker(LPVOID arg) {
    tc_thread(TC_TEXMAP, "texture map");
    (void)arg;
    wd_register_thread("texture map");
    Ev *mine = NULL;
    size_t mycap = 0;
    for (;;) {
        AcquireSRWLockExclusive(&g_evlock);
        while (!g_evn) SleepConditionVariableSRW(&g_evcv, &g_evlock, INFINITE, 0);
        Ev *b = g_ev;
        size_t n = g_evn, cap = g_evcap;
        g_ev = mine; g_evcap = mycap; g_evn = 0;
        mine = b; mycap = cap;
        ReleaseSRWLockExclusive(&g_evlock);
        for (size_t i = 0; i < n; i++) {
            Ev *e = &mine[i];
            if (e->kind == 0) do_draw(&e->d);
            else { do_upload(e->psm, e->bp, e->bw, e->sx, e->sy, e->w, e->n, e->px); free(e->px); }
        }
        AcquireSRWLockExclusive(&g_evlock);
        g_done += n;
        ReleaseSRWLockExclusive(&g_evlock);
        WakeAllConditionVariable(&g_donecv);
    }
    return 0;
}

static void catch_up(void) {
    AcquireSRWLockExclusive(&g_evlock);
    uint64_t target = g_pushed;
    while (g_done < target)
        if (!SleepConditionVariableSRW(&g_donecv, &g_evlock, 1000, 0))
            ep_log("texmap", "waiting for the worker: pushed %llu done %llu queued %zu", (unsigned long long)target,
                   (unsigned long long)g_done, g_evn);
    ReleaseSRWLockExclusive(&g_evlock);
}

/* ---- output ----------------------------------------------------------------------- */
static void json_str(FILE *o, const char *s) {
    fputc('"', o);
    for (; *s; s++) {
        if (*s == '"' || *s == '\\') fputc('\\', o);
        if ((unsigned char)*s >= 32) fputc(*s, o);
    }
    fputc('"', o);
}

void texmap_shot(int k) {
    if (!g_on) return;
    char name[64];
    snprintf(name, sizeof name, "texmap_shot_%d.json", k);
    FILE *o = fopen(name, "w");
    if (!o) return;
    catch_up();
    AcquireSRWLockExclusive(&g_lock);
    Frame *fr = g_fr[g_cur ^ 1].n ? &g_fr[g_cur ^ 1] : &g_fr[g_cur];
    extern volatile long g_vblank_count;
    fprintf(o, "{\"shot\": %d, \"vblank\": %ld, \"frame_vblank\": %ld, \"fbp\": %u, \"sprites\": [\n", k, g_vblank_count, fr->vblank,
            fr->fbp);
    for (int i = 0; i < fr->n; i++) {
        Rec *r = &fr->r[i];
        fprintf(o, "  {\"src\": ");
        char buf[160];
        if (r->src == -2) snprintf(buf, sizeof buf, "target:%04x", r->key2);
        else if (r->src == -3) snprintf(buf, sizeof buf, "vram:%04x", r->key2);
        else if (r->src >= SRC_UNK) {
            Unk *u = &g_unk[r->src - SRC_UNK];
            snprintf(buf, sizeof buf, "upload:%016llx:%ux%u", (unsigned long long)u->hash, u->w, u->h);
        } else snprintf(buf, sizeof buf, "%s", g_files[r->src].path);
        json_str(o, buf);
        int pw = r->pw, ph = r->ph;
        fprintf(o, ", \"pic\": %d, \"pic_size\": [%d, %d], \"rect\": [%d, %d, %d, %d], \"screen\": [%d, %d, %d, %d], \"n\": %u, "
                   "\"prim\": %d, \"psm\": %u}%s\n",
                r->pic, pw, ph, r->x0, r->y0, r->x1 - r->x0 + 1, r->y1 - r->y0 + 1, r->sx0, r->sy0, r->sx1 - r->sx0 + 1,
                r->sy1 - r->sy0 + 1, r->n, r->prim, r->psm, i + 1 < fr->n ? "," : "");
    }
    fprintf(o, "]}\n");
    ReleaseSRWLockExclusive(&g_lock);
    fclose(o);
    ep_log("texmap", "%s: %d sprites; game thread Mcycles %.0f; worker Mcycles uploads %.0f (%llu; match %.0f in %llu, recorded %llu), draws %.0f (%llu; texel lookups %llu, not found %llu)",
           name, fr->n, g_cyc_push / 1e6, g_cyc_up / 1e6, (unsigned long long)g_n_up, g_cyc_match / 1e6, (unsigned long long)g_n_match,
           (unsigned long long)g_n_fill, g_cyc_draw / 1e6, (unsigned long long)g_n_draw,
           (unsigned long long)g_lookups, (unsigned long long)g_misses);
}

int texmap_on(void) { return g_on; }

__attribute__((constructor)) static void texmap_init(void) {
    const char *e = getenv("EP_TEXMAP");
    if (!e || !*e || *e == '0') return;
    if (getenv("EP_GS_STUDY")) { fprintf(stderr, "texmap: EP_GS_STUDY is set; one at a time\n"); return; }
    frame_reset(&g_fr[0]);
    frame_reset(&g_fr[1]);
    HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
    if (!t) return;
    CloseHandle(t);
    g_on = 1;
    g_gs_study_hooks.draw = on_draw;
    g_gs_study_hooks.upload = on_upload;
    if (getenv("EP_TEXMAP_TRACE")) g_gs_study_hooks.trx = on_trx;
    const char *w = getenv("EP_TEXMAP_WATCH");
    if (w && sscanf(w, "%63[^:]:%d,%d,%d,%d", g_watch_file, &g_watch_r[0], &g_watch_r[1], &g_watch_r[2],
                    &g_watch_r[3]) == 5) {
        g_watch_on = 1;
    }
}
