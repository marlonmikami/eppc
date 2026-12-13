/* The exact GPU renderer: the GS's drawing in compute shaders (see
 * docs/GPU_RENDERER.md, gs_gpu.hlsl). GS memory, uploads, CLUTs, copies and the
 * display are shared with the other GPU renderers (gs_gpu_mem.c).
 *
 * Work arrives in GS order and is collected into a batch:
 *   [snapshot copy] -> uploads (one dispatch each) -> CLUT loads (one
 *   dispatch) -> primitives (one dispatch, a thread group per 16x16 tile).
 * Running uploads and CLUT loads before the batch's primitives is only
 * correct when none of the batch's earlier primitives touched their memory,
 * and the tiles of one dispatch run in any order, so a batch is cut whenever
 * work could see another primitive's result through memory other than its
 * own pixel: the same rules the threaded software GS uses (gs.c submit).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "gs_gpu.h"
#include "gs_gpu_mem.h"
#include "gs_hw.h"
#include "gs_study.h"
#include "thread_check.h"

extern const char g_gs_gpu_hlsl[];          /* gs_gpu.hlsl, embedded at build time */
extern const unsigned g_gs_gpu_hlsl_size;

#define PRIM_WORDS 96
#define MAX_PRIMS 16384
#define TILES_X 128                          /* 2048 / 16 */
#define NTILES (TILES_X * TILES_X)
#define RING_PRIMS (4u << 20)                /* words */
#define RING_LIST (8u << 20)                 /* entries */
#define RING_TILES (1u << 18)                /* uint4 */

#define g_ctx gsm_ctx
static int g_ok;
static int g_hw;                            /* the hardware renderer draws what it can (gs_hw.c) */
static GsmRing r_prims, r_tiles, r_list;
static ID3D11ComputeShader *cs_draw;

/* ---- the batch ---------------------------------------------------------------- */
typedef struct Range { uint32_t lo, hi, bp, bw; int kind; } Range;
static struct {
    uint32_t prims[MAX_PRIMS * PRIM_WORDS];
    int nprims;
    int snapshot;
    uint32_t nlist;                          /* tile list entries so far */
    uint32_t snap_lo, snap_hi;
    Range reads[64], writes[64];
    int nreads, nwrites;
} B;

/* binning scratch */
static uint32_t g_tcount[NTILES], g_tstart[NTILES];
static uint32_t g_touched[NTILES];
static uint32_t *g_list;
static uint32_t g_list_cap;
static uint32_t g_tiles[NTILES * 4];

static void execute(void);

/* ---- set-up ------------------------------------------------------------------- */
int gs_gpu_ready(void) { return g_ok; }

int gs_gpu_compile_shaders(const char *dir) {
    gsm_set_cache_dir(dir);
    CreateDirectoryA(dir, NULL);
    static const char *const mem[] = {"cs_upload", "cs_copy", "cs_clut", "cs_display"};   /* gsm_init */
    int bad = 0;
    for (int k = 0; k < 4; k++) bad += !gsm_precompile(NULL, NULL, NULL, 0, mem[k], "cs_5_0");
    const char *src[1] = {g_gs_gpu_hlsl};
    unsigned size[1] = {g_gs_gpu_hlsl_size};
    bad += !gsm_precompile(NULL, src, size, 1, "cs_draw", "cs_5_0");
    bad += gs_hw_compile_shaders();
    gsm_set_cache_dir(NULL);
    return bad;
}

int gs_gpu_init(void *device, void *context) {
    if (g_ok) return 1;
    double t0 = (double)GetTickCount64();
    if (!gsm_init(device, context)) return 0;
    const char *src[1] = {g_gs_gpu_hlsl};
    unsigned size[1] = {g_gs_gpu_hlsl_size};
    cs_draw = gsm_compute_shader(src, size, 1, "cs_draw");
    if (!cs_draw) return 0;
    gs_logf("GPU renderer: shaders ready in %.0f ms", (double)GetTickCount64() - t0);
    if (!gsm_ring_init(&r_prims, 4, RING_PRIMS) || !gsm_ring_init(&r_tiles, 16, RING_TILES) ||
        !gsm_ring_init(&r_list, 4, RING_LIST))
        return 0;
    g_list_cap = RING_LIST / 2;
    g_list = (uint32_t *)malloc((size_t)g_list_cap * 4);
    if (!g_list) return 0;
    g_ok = 1;
    return 1;
}

int gs_gpu_set_hw(int on) {
    if (on && (!g_ok || !gs_hw_init())) return 0;
    if (!on && g_hw) gs_hw_sync_all();
    g_hw = on;
    return 1;
}

void gs_gpu_execute(void) { execute(); }

static void bind(void) {
    gsm_bind();
    ID3D11ShaderResourceView *srvs[3] = {r_prims.srv, r_tiles.srv, r_list.srv};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 1, 3, srvs);
}

/* ---- hazards (block ranges, as gs.c) ------------------------------------------------ */
static int overlaps(const Range *set, int n, uint32_t lo, uint32_t hi) {
    for (int i = 0; i < n; i++)
        if (lo < set[i].hi && set[i].lo < hi) return 1;
    return 0;
}

/* another primitive of the batch writes the same memory with a different
 * layout, base or width: a pixel there may belong to another tile */
static int write_alias(uint32_t lo, uint32_t hi, uint32_t bp, uint32_t bw, int kind) {
    for (int i = 0; i < B.nwrites; i++)
        if (lo < B.writes[i].hi && B.writes[i].lo < hi &&
            (B.writes[i].kind != kind || B.writes[i].bw != bw || B.writes[i].bp != bp))
            return 1;
    return 0;
}

static void add_range(Range *set, int *n, uint32_t lo, uint32_t hi, uint32_t bp, uint32_t bw, int kind) {
    for (int i = 0; i < *n; i++)
        if (set[i].kind == kind && set[i].bp == bp && set[i].bw == bw && lo <= set[i].hi && set[i].lo <= hi) {
            if (lo < set[i].lo) set[i].lo = lo;
            if (hi > set[i].hi) set[i].hi = hi;
            return;
        }
    if (*n == 64) { execute(); }
    set[(*n)++] = (Range){lo, hi, bp, bw, kind};
}

static int batch_empty(void) { return !B.nprims && !B.snapshot && !gsm_transfers_pending(); }

/* ---- work from gs.c ------------------------------------------------------------------- */
void gs_gpu_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                   const uint32_t *px) {
    if (!g_ok || !n || !w) return;
    uint32_t lo, hi, rows = (n + w - 1) / w, cap = gsm_upload_cap();
    gs_buf_range(bp, bw, psm, x + w, y + rows, &lo, &hi);
    if (g_hw) gs_hw_sync(lo, hi, 1);
    static int piece;               /* the pieces below: measured with the whole */
    if (g_hw && !piece) gs_hw_upload_alpha(psm, bp, bw, x, y, w, n, px);
    if (B.snapshot || !gsm_upload_room(n) || overlaps(B.reads, B.nreads, lo, hi) || overlaps(B.writes, B.nwrites, lo, hi))
        execute();
    if (n > cap) {                  /* bigger than a batch can carry: in pieces */
        uint32_t rows_per = cap / w;
        piece = 1;
        for (uint32_t r0 = 0; r0 < rows; r0 += rows_per) {
            uint32_t cnt = (rows - r0 < rows_per ? rows - r0 : rows_per) * w;
            if (r0 * w + cnt > n) cnt = n - r0 * w;
            gs_gpu_upload(psm, bp, bw, x, y + r0, w, cnt, px + (size_t)r0 * w);
        }
        piece = 0;
        return;
    }
    gsm_queue_upload(psm, bp, bw, x, y, w, n, px);
}

void gs_gpu_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                 uint32_t cou, uint32_t cov) {
    if (!g_ok) return;
    uint32_t lo, hi;
    if (csm == 0) gs_buf_range(cbp, 1, cpsm_full, 16, 16, &lo, &hi);
    else gs_buf_range(cbp, cbw, cpsm_full, 1024, cov + 1, &lo, &hi);
    if (g_hw) { gs_hw_sync(lo, hi, 0); gs_hw_clut_alpha(t8, cbp, cpsm_full, csm, csa, n, cbw, cou, cov); }
    if (overlaps(B.writes, B.nwrites, lo, hi) || !gsm_clut_room() || B.nreads > 60) execute();
    add_range(B.reads, &B.nreads, lo, hi, cbp, 0, -1);
    gsm_queue_clut(t8, cbp, cpsm_full, csm, csa, n, cbw, cou, cov);
}

void gs_gpu_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                 uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    if (!g_ok || !w || !h) return;
    if (g_hw) {
        uint32_t lo, hi;
        uint32_t dlo, dhi;
        gs_buf_range(sbp, sbw, spsm, sx + w, sy + h, &lo, &hi);
        gs_hw_sync(lo, hi, 0);
        gs_buf_range(dbp, dbw, dpsm, dx + w, dy + h, &dlo, &dhi);
        gs_hw_sync(dlo, dhi, 1);
        gs_hw_copy_alpha(spsm, lo, hi, dpsm, dlo, dhi);
    }
    execute();
    gsm_copy(spsm, sbp, sbw, sx, sy, dpsm, dbp, dbw, dx, dy, w, h);
}

/* GS line: expanded into points exactly like gs.c draw_line */
static void prim_header(uint32_t *P, const Setup *S, int type, int gouraud) {
    memset(P, 0, PRIM_WORDS * 4);
    P[0] = S->fbp; P[1] = S->fbw; P[2] = S->fpsm; P[3] = S->fbmsk;
    P[4] = S->zbp; P[5] = S->zpsm; P[6] = S->zmsk;
    P[7] = (uint32_t)S->ate | ((uint32_t)S->atst << 1) | ((uint32_t)S->aref << 4) | ((uint32_t)S->afail << 12) |
           ((uint32_t)S->date << 14) | ((uint32_t)S->datm << 15) | ((uint32_t)S->zte << 16) | ((uint32_t)S->ztst << 17);
    P[8] = (uint32_t)S->scax0; P[9] = (uint32_t)S->scax1; P[10] = (uint32_t)S->scay0; P[11] = (uint32_t)S->scay1;
    P[12] = (uint32_t)S->ba | ((uint32_t)S->bb << 2) | ((uint32_t)S->bc << 4) | ((uint32_t)S->bd << 6) |
            ((uint32_t)S->fix << 8);
    P[13] = (S->abe ? 1u : 0) | (S->pabe ? 2u : 0) | (S->fba ? 4u : 0) | (S->colclamp ? 8u : 0) | (S->fge ? 16u : 0) |
            (S->tme ? 32u : 0) | (S->fst ? 64u : 0) | (gouraud ? 128u : 0);
    P[14] = S->tbp; P[15] = S->tbw; P[16] = S->tpsm; P[17] = S->tw; P[18] = S->th;
    P[19] = (uint32_t)S->tfx | ((uint32_t)S->tcc << 2) | (S->cpsm << 4) | (S->csa << 8) | ((uint32_t)S->bilinear << 13) |
            ((uint32_t)S->wms << 14) | ((uint32_t)S->wmt << 16);
    P[20] = (uint32_t)S->minu; P[21] = (uint32_t)S->maxu; P[22] = (uint32_t)S->minv; P[23] = (uint32_t)S->maxv;
    P[24] = BITS(S->texa, 0, 8) | (BITS(S->texa, 15, 1) << 8) | (BITS(S->texa, 32, 8) << 16);
    P[25] = S->fogr | (S->fogg << 8) | (S->fogb << 16);
    P[26] = gsm_clut_slot();
    P[27] = (uint32_t)type;
}
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void tex_coords(const Setup *S, float s, float t, float q, float u, float v, float *tu, float *tv) {
    if (S->fst) { *tu = u; *tv = v; return; }
    if (q == 0.0f) q = 1e-10f;
    *tu = s / q * (float)S->tw;
    *tv = t / q * (float)S->th;
}

/* the primitive's memory: hazards and batch cuts */
static void prim_memory(const Setup *S, uint32_t *P, uint32_t nprims, uint32_t ntiles) {
    /* room for what follows, before its memory is recorded in the batch */
    if (B.nprims + nprims > MAX_PRIMS || B.nlist + ntiles > RING_LIST / 2 || B.nreads > 60 || B.nwrites > 60)
        execute();
    uint32_t flo, fhi, zlo = 0, zhi = 0, tlo = 0, thi = 0;
    uint32_t h = (uint32_t)S->scay1 + 1, w = (uint32_t)S->scax1 + 1;
    gs_buf_range(S->fbp, S->fbw, S->fpsm, w, h, &flo, &fhi);
    int zw = S->zte && !S->zmsk;
    if (zw) gs_buf_range(S->zbp, S->fbw, S->zpsm, w, h, &zlo, &zhi);
    if (S->tme) gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &tlo, &thi);
    int fk = gs_layout_of(S->fpsm), zk = zw ? gs_layout_of(S->zpsm) : 0;
    int feedback = S->tme && ((tlo < fhi && flo < thi) || (zw && tlo < zhi && zlo < thi));
    if (feedback) {
        /* reads what it writes: a snapshot of the texture as it was before */
        execute();
        B.snapshot = 1; B.snap_lo = tlo; B.snap_hi = thi;
        P[13] |= 256u;      /* F_SHADOW */
    } else if ((S->tme && overlaps(B.writes, B.nwrites, tlo, thi)) || overlaps(B.reads, B.nreads, flo, fhi) ||
               (zw && overlaps(B.reads, B.nreads, zlo, zhi)) || write_alias(flo, fhi, S->fbp, S->fbw, fk) ||
               (zw && write_alias(zlo, zhi, S->zbp, S->fbw, zk))) {
        execute();
    }
    if (S->tme && !feedback) add_range(B.reads, &B.nreads, tlo, thi, S->tbp, S->tbw, 100 + gs_layout_of(S->tpsm));
    add_range(B.writes, &B.nwrites, flo, fhi, S->fbp, S->fbw, fk);
    if (zw) add_range(B.writes, &B.nwrites, zlo, zhi, S->zbp, S->fbw, zk);
}

static void push_prim(const uint32_t *P) {
    B.nlist += ((P[30] >> 4) - (P[28] >> 4) + 1) * ((P[31] >> 4) - (P[29] >> 4) + 1);
    memcpy(&B.prims[(size_t)B.nprims * PRIM_WORDS], P, PRIM_WORDS * 4);
    B.nprims++;
    static int serial = -1;          /* EP_GPU_SERIAL=1: one primitive per batch (to find batching bugs) */
    if (serial < 0) serial = getenv("EP_GPU_SERIAL") != NULL;
    if (serial) execute();
}

static void point(const Setup *S, const uint32_t *hdr, int x, int y, uint32_t z, float r, float g, float b, float a,
                  float tu, float tv, float f) {
    if (x < 0 || y < 0 || x > 2047 || y > 2047) return;
    uint32_t P[PRIM_WORDS];
    memcpy(P, hdr, sizeof P);
    P[27] = 0;
    P[28] = P[30] = (uint32_t)x; P[29] = P[31] = (uint32_t)y;
    P[32] = z; P[33] = fbits(r); P[34] = fbits(g); P[35] = fbits(b); P[36] = fbits(a);
    P[37] = fbits(tu); P[38] = fbits(tv); P[39] = fbits(f);
    (void)S;
    push_prim(P);
}

/* a triangle's words 32-85 of the record (gs_gpu.hlsl draw_triangle; the hardware
 * renderer uses the same, gs_hw.c), its pixel box (scissored) and F_ZCONST / F_BIG in
 * *flags. 0: no pixels */
int gs_gpu_tri_setup(const Setup *S, const Vtx *v, uint32_t *P, int32_t box[4], uint32_t *flags) {
    const Vtx *v0 = &v[0], *v1 = &v[1], *v2 = &v[2];
    const Vtx *flat = v2;
    int64_t x0 = v0->x, y0 = v0->y, x1 = v1->x, y1 = v1->y, x2 = v2->x, y2 = v2->y;
    int64_t area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0) return 0;
    if (area < 0) {
        const Vtx *t = v1; v1 = v2; v2 = t;
        int64_t tx = x1, ty = y1; x1 = x2; y1 = y2; x2 = tx; y2 = ty; area = -area;
    }
    int32_t minx = (int32_t)((x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2)) + 15) >> 4;
    int32_t maxx = (int32_t)((x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2))) >> 4;
    int32_t miny = (int32_t)((y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2)) + 15) >> 4;
    int32_t maxy = (int32_t)((y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2))) >> 4;
    if (minx < S->scax0) minx = S->scax0;
    if (miny < S->scay0) miny = S->scay0;
    if (maxx > S->scax1) maxx = S->scax1;
    if (maxy > S->scay1) maxy = S->scay1;
    if (minx > maxx || miny > maxy) return 0;
    box[0] = minx; box[1] = miny; box[2] = maxx; box[3] = maxy;
    const Vtx *vv[3] = {v0, v1, v2};
    for (int k = 0; k < 3; k++) {
        uint32_t *q = &P[32 + 13 * k];
        q[0] = (uint32_t)vv[k]->x; q[1] = (uint32_t)vv[k]->y; q[2] = vv[k]->z;
        q[3] = fbits(vv[k]->r); q[4] = fbits(vv[k]->g); q[5] = fbits(vv[k]->b); q[6] = fbits(vv[k]->a);
        q[7] = fbits(vv[k]->s); q[8] = fbits(vv[k]->t); q[9] = fbits(vv[k]->q);
        q[10] = fbits(vv[k]->u); q[11] = fbits(vv[k]->v); q[12] = fbits(vv[k]->f);
    }
    P[71] = fbits(flat->r); P[72] = fbits(flat->g); P[73] = fbits(flat->b); P[74] = fbits(flat->a);
    P[75] = fbits((float)(1.0 / (double)area));
    /* edge functions at the bounding box origin, and their steps per pixel */
    int64_t px = (int64_t)minx * 16, py = (int64_t)miny * 16;
    int64_t c[3] = {(x2 - x1) * (py - y1) - (y2 - y1) * (px - x1), (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2),
                    (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0)};
    int64_t sx[3] = {-(y2 - y1) * 16, -(y0 - y2) * 16, -(y1 - y0) * 16};
    int64_t sy[3] = {(x2 - x1) * 16, (x0 - x2) * 16, (x1 - x0) * 16};
    int big = 0;
    int64_t W = maxx - minx, H = maxy - miny;
    for (int k = 0; k < 3; k++) {
        int64_t m = llabs(c[k]) + llabs(sx[k]) * W + llabs(sy[k]) * H;
        if (m >= 0x7FFFFFFFll || llabs(sx[k]) >= 0x7FFFFFFFll || llabs(sy[k]) >= 0x7FFFFFFFll) big = 1;
    }
    for (int k = 0; k < 3; k++) {
        if (big) { P[76 + k] = fbits((float)c[k]); P[79 + k] = fbits((float)sx[k]); P[82 + k] = fbits((float)sy[k]); }
        else { P[76 + k] = (uint32_t)(int32_t)c[k]; P[79 + k] = (uint32_t)(int32_t)sx[k]; P[82 + k] = (uint32_t)(int32_t)sy[k]; }
    }
    int tl0 = (y2 - y1) < 0 || ((y2 - y1) == 0 && (x2 - x1) > 0);
    int tl1 = (y0 - y2) < 0 || ((y0 - y2) == 0 && (x0 - x2) > 0);
    int tl2 = (y1 - y0) < 0 || ((y1 - y0) == 0 && (x1 - x0) > 0);
    P[85] = (uint32_t)(tl0 | (tl1 << 1) | (tl2 << 2));
    if (v0->z == v1->z && v1->z == v2->z) *flags |= 512u;    /* F_ZCONST */
    if (big) *flags |= 1024u;                                 /* F_BIG */
    return 1;
}

void gs_gpu_prim(const Setup *S, int type, int gouraud, const Vtx *v) {
    TC_GPU();
    if (!g_ok) return;
    if (g_hw && gs_hw_prim(S, type, gouraud, v)) return;
    uint32_t P[PRIM_WORDS];
    prim_header(P, S, type, gouraud);
    int32_t bx0, by0, bx1, by1;
    switch (type) {
    case 0: {
        float tu, tv;
        tex_coords(S, v[0].s, v[0].t, v[0].q, v[0].u, v[0].v, &tu, &tv);
        prim_memory(S, P, 1, 1);
        point(S, P, (v[0].x + 8) >> 4, (v[0].y + 8) >> 4, v[0].z, v[0].r, v[0].g, v[0].b, v[0].a, tu, tv, v[0].f);
        return;
    }
    case 1: {
        const Vtx *a = &v[0], *b = &v[1];
        float x0 = a->x / 16.0f, y0 = a->y / 16.0f, x1 = b->x / 16.0f, y1 = b->y / 16.0f;
        int steps = (int)fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
        if (steps == 0) steps = 1;
        prim_memory(S, P, (uint32_t)steps + 1, (uint32_t)steps + 1);
        for (int k = 0; k <= steps; k++) {
            float t = (float)k / steps;
            const Vtx *c = gouraud ? NULL : b;
            float r = c ? c->r : a->r + (b->r - a->r) * t, g = c ? c->g : a->g + (b->g - a->g) * t;
            float bl = c ? c->b : a->b + (b->b - a->b) * t, al = c ? c->a : a->a + (b->a - a->a) * t;
            float tu, tv;
            tex_coords(S, a->s + (b->s - a->s) * t, a->t + (b->t - a->t) * t, a->q + (b->q - a->q) * t,
                       a->u + (b->u - a->u) * t, a->v + (b->v - a->v) * t, &tu, &tv);
            point(S, P, (int)(x0 + (x1 - x0) * t), (int)(y0 + (y1 - y0) * t), b->z, r, g, bl, al, tu, tv, b->f);
        }
        return;
    }
    case 6: {
        const Vtx *v0 = &v[0], *v1 = &v[1];
        int32_t x0 = v0->x, x1 = v1->x, y0 = v0->y, y1 = v1->y;
        float u0, v0t, u1, v1t;
        tex_coords(S, v0->s, v0->t, v1->q, v0->u, v0->v, &u0, &v0t);
        tex_coords(S, v1->s, v1->t, v1->q, v1->u, v1->v, &u1, &v1t);
        if (x0 > x1) { int32_t t = x0; x0 = x1; x1 = t; float f = u0; u0 = u1; u1 = f; }
        if (y0 > y1) { int32_t t = y0; y0 = y1; y1 = t; float f = v0t; v0t = v1t; v1t = f; }
        int px0 = (x0 + 15) >> 4, px1 = (x1 + 15) >> 4, py0 = (y0 + 15) >> 4, py1 = (y1 + 15) >> 4;
        if (px0 < S->scax0) px0 = S->scax0;
        if (py0 < S->scay0) py0 = S->scay0;
        if (px1 > S->scax1 + 1) px1 = S->scax1 + 1;
        if (py1 > S->scay1 + 1) py1 = S->scay1 + 1;
        if (px1 <= px0 || py1 <= py0) return;
        bx0 = px0; by0 = py0; bx1 = px1 - 1; by1 = py1 - 1;
        P[32] = (uint32_t)x0; P[33] = (uint32_t)y0; P[34] = (uint32_t)x1; P[35] = (uint32_t)y1;
        P[36] = fbits(u0); P[37] = fbits(v0t); P[38] = fbits(u1); P[39] = fbits(v1t);
        P[40] = v1->z; P[41] = fbits(v1->r); P[42] = fbits(v1->g); P[43] = fbits(v1->b); P[44] = fbits(v1->a);
        P[45] = fbits(v1->f);
        P[46] = fbits(x1 > x0 ? 1.0f / (float)(x1 - x0) : 0); P[47] = fbits(y1 > y0 ? 1.0f / (float)(y1 - y0) : 0);
        break;
    }
    case 3: {
        int32_t box[4];
        uint32_t fl = 0;
        if (!gs_gpu_tri_setup(S, v, P, box, &fl)) return;
        P[13] |= fl;
        bx0 = box[0]; by0 = box[1]; bx1 = box[2]; by1 = box[3];
        break;
    }
    default:
        return;
    }
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > 2047) bx1 = 2047;
    if (by1 > 2047) by1 = 2047;
    if (bx0 > bx1 || by0 > by1) return;
    P[28] = (uint32_t)bx0; P[29] = (uint32_t)by0; P[30] = (uint32_t)bx1; P[31] = (uint32_t)by1;
    prim_memory(S, P, 1, (uint32_t)(((bx1 >> 4) - (bx0 >> 4) + 1) * ((by1 >> 4) - (by0 >> 4) + 1)));
    P[26] = gsm_clut_slot();
    push_prim(P);
}

/* ---- running a batch --------------------------------------------------------------- */
static void execute(void) {
    if (!g_ok || batch_empty()) return;
    uint64_t c0 = __builtin_ia32_rdtsc();
    gsm_tq_begin_batch();
    if (B.snapshot) gsm_snapshot(B.snap_lo, B.snap_hi);
    gsm_run_transfers();
    if (B.nprims) {
        /* binning: count, place, fill */
        uint32_t ntouched = 0, total = 0;
        for (int i = 0; i < B.nprims; i++) {
            const uint32_t *P = &B.prims[(size_t)i * PRIM_WORDS];
            uint32_t tx0 = P[28] >> 4, ty0 = P[29] >> 4, tx1 = P[30] >> 4, ty1 = P[31] >> 4;
            for (uint32_t ty = ty0; ty <= ty1; ty++)
                for (uint32_t tx = tx0; tx <= tx1; tx++) {
                    uint32_t t = ty * TILES_X + tx;
                    if (!g_tcount[t]++) g_touched[ntouched++] = t;
                }
        }
        for (uint32_t k = 0; k < ntouched; k++) {
            uint32_t t = g_touched[k];
            g_tstart[t] = total;
            g_tiles[k * 4 + 0] = t % TILES_X; g_tiles[k * 4 + 1] = t / TILES_X;
            g_tiles[k * 4 + 2] = total; g_tiles[k * 4 + 3] = g_tcount[t];
            total += g_tcount[t];
        }
        if (total > g_list_cap) {
            g_list_cap = total * 2;
            g_list = (uint32_t *)realloc(g_list, (size_t)g_list_cap * 4);
        }
        for (int i = 0; i < B.nprims; i++) {
            const uint32_t *P = &B.prims[(size_t)i * PRIM_WORDS];
            uint32_t tx0 = P[28] >> 4, ty0 = P[29] >> 4, tx1 = P[30] >> 4, ty1 = P[31] >> 4;
            for (uint32_t ty = ty0; ty <= ty1; ty++)
                for (uint32_t tx = tx0; tx <= tx1; tx++) g_list[g_tstart[ty * TILES_X + tx]++] = (uint32_t)i;
        }
        for (uint32_t k = 0; k < ntouched; k++) g_tcount[g_touched[k]] = 0;
        uint32_t prim_base = gsm_ring_put(&r_prims, B.prims, (uint32_t)B.nprims * PRIM_WORDS);
        uint32_t tile_base = gsm_ring_put(&r_tiles, g_tiles, ntouched);
        uint32_t list_base = gsm_ring_put(&r_list, g_list, total);
        bind();
        gsm_params(prim_base, tile_base, list_base, 0, NULL, NULL);
        gsm_tq_mark(1);
        ID3D11DeviceContext_CSSetShader(g_ctx, cs_draw, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, ntouched, 1, 1);
    }
    else gsm_tq_mark(1);
    gsm_tq_mark(2);
    B.nprims = 0; B.snapshot = 0; B.nlist = 0;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
    B.nreads = 0; B.nwrites = 0;
}

void gs_gpu_submit(void) {
    TC_GPU();
    if (g_hw) { gs_hw_flush(); gs_hw_vblank(); }
    execute();
    gsm_tq_vblank();
    uint64_t c0 = __builtin_ia32_rdtsc();
    if (g_ok) ID3D11DeviceContext_Flush(g_ctx);
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

/* ---- display and CPU access ---------------------------------------------------------- */
static volatile int g_disp_native;

int gs_gpu_hw_on(void) { return g_ok && g_hw; }

void gs_gpu_display_native(int on) { g_disp_native = on; }

int gs_gpu_display_scale(void) { return gsm_display_scale(); }

int gs_gpu_display(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h, int keep_if_black) {
    TC_GPU();
    if (!g_ok || w <= 0 || h <= 0) return 0;
    uint32_t lo = 0, hi = 0;
    if (g_hw) gs_buf_range(fbp, fbw, psm, x + (uint32_t)w, y + (uint32_t)h, &lo, &hi);
    if (g_hw && gs_hw_scale() > 1 && !g_disp_native) {
        /* the picture at scale from the frame's surface (docs/HIGH_RESOLUTION.md 4.5); the
         * late black frame check stays native (it reads the written-back frame) */
        if (keep_if_black) {
            gs_hw_sync(lo, hi, 0);
            execute();
            if (!gsm_display_lit(fbp, fbw, psm, x, y, w, h)) return 0;
        }
        execute();
        if (gs_hw_display_surface(fbp, fbw, psm, x, y, w, h)) return 1;
    }
    if (g_hw) gs_hw_sync(lo, hi, 0);
    execute();
    return gsm_display(fbp, fbw, psm, x, y, w, h, keep_if_black);
}

void *gs_gpu_display_srv(int *w, int *h) { return gsm_display_srv(w, h); }

int gs_gpu_display_read(uint32_t **px, int *w, int *h) { return gsm_display_read(px, w, h); }

void gs_gpu_to_cpu(void) {
    TC_GPU();
    if (!g_ok) return;
    if (g_hw) gs_hw_sync_all();
    execute();
    gsm_to_cpu();
}

void gs_gpu_from_cpu(void) {
    TC_GPU();
    if (!g_ok) return;
    if (g_hw) gs_hw_reset();
    execute();
    gsm_from_cpu();
}
