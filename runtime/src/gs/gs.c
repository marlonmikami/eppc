/* The GS: register file, local-memory transfers, CLUT, vertex queue and a
 * software rasterizer implementing the GS pixel pipeline (texture, texture
 * function, fog, alpha/destination-alpha/depth tests, blending, masks). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <x86intrin.h>
#include <xmmintrin.h>
#include "gs.h"
#include "gs_internal.h"
#include "gs_gpu.h"
#include "font_hi.h"
#include "prompt_hi.h"
#include "pack_hi.h"
#include "gs_study.h"
#include "png.h"
#include "thread_check.h"

/* 0: software rasterizer, 1: GPU (gs_gpu.c), 2: both, comparing every displayed frame */
int g_gs_backend;
volatile int g_gs_no_deflicker;
static void fb_count(uint32_t fbp);
static int g_nworkers = -1;      /* GS worker threads (0: none; -1: not started yet) */
void gs_set_backend(int backend) {
    g_gs_backend = backend;
    if (backend) g_nworkers = 0;        /* no worker threads: GPU only, or a synchronous reference */
}

GsPriv g_gs_priv_regs;
GsStudyHooks g_gs_study_hooks;
void (*gs_event_hook)(int event);
uint32_t g_gs_event_count[3];       /* SIGNAL, FINISH, LABEL seen (gfxrec digests) */
uint32_t g_gs_prims, g_gs_pixels;
/* tools (gsreplay GS_PRIM_LIMIT): primitives drawn since start, and the number after which
 * the rest are dropped (0: no limit). Declared where used (not in gs.h: it rebuilds the game). */
uint32_t g_gs_prims_total, g_gs_prim_limit;
void (*gs_log_hook)(const char *line);
void gs_logf(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (gs_log_hook) gs_log_hook(buf);
    else fprintf(stderr, "%s\n", buf);
}
static int g_gs_frozen;      /* the limit was reached: later uploads, CLUT loads and copies are dropped too */
int g_gs_debug;
uint64_t g_gs_cyc[4];      /* rdtsc cycles: 0 sprites, 1 triangles, 2 uploads, 3 other prims */
int g_gs_probe_x = -1, g_gs_probe_y = -1;

typedef struct Ctx {
    uint64_t xyoffset, tex0, tex1, clamp, miptbp1, miptbp2, scissor, alpha, test, fba, frame, zbuf;
} Ctx;

static struct {
    uint64_t prim, prmode, prmodecont, texclut, scanmsk, texa, fogcol, dimx, dthe, colclamp, pabe;
    uint64_t bitbltbuf, trxpos, trxreg, trxdir, rgbaq, st, uv, fog, xyz;
    Ctx ctx[2];
    float q;
    uint32_t cbp0, cbp1;
} R;

/* CLUT copies: a load while queued primitives still use the current one
 * moves to the next copy instead of waiting for them */
#define CLUT_COPIES 64
static uint16_t g_cluts[CLUT_COPIES][512];
static int g_clut_cur, g_clut_used, g_clut_switches;
#define g_clut (g_cluts[0])
/* each worker keeps its own CLUT copy (index = worker id; the EE thread uses 0) */
static __thread int t_wid;
static void clut_prepare_write(void);
/* runs fn(arg) in queue order: after every primitive queued before it and
 * before every one queued after it (on the calling thread when there are no
 * workers); fn frees arg */
static void submit_serial(void (*fn)(void *), void *arg);
/* fn(arg) run by every worker on its own, in queue order, without waiting
 * for the others; arg is freed after the last one */
static void submit_each(void (*fn)(void *), void *arg);
/* fn(arg, part, parts) run by all workers together after everything before
 * it (a barrier), each doing its part; arg is freed after */
static void submit_parallel(void (*fn)(void *, int, int), void *arg);
static int vram_hazard(uint32_t lo, uint32_t hi);
static void queue_barrier(void);

/* ---- vertex queue ------------------------------------------------------------ */
static Vtx g_vq[3];
static int g_nvq, g_strip_n;

static void draw_prim(int type, const Vtx *v);

uint64_t gs_reg(int reg) {
    switch (reg) {
    case GS_PRIM: return R.prim;
    case GS_FRAME_1: return R.ctx[0].frame;
    case GS_FRAME_2: return R.ctx[1].frame;
    default: return 0;
    }
}

static void disp_lock_init(void);
void gs_reset(void) {
    disp_lock_init();
    static int tables;
    if (!tables) {
        tables = 1;
        int bad = gs_tables_init();
        if (bad) gs_logf("GS address tables: %d mismatches", bad);
    }
    gs_flush();
    memset(&R, 0, sizeof R);
    R.q = 1.0f;
    R.prmodecont = 1;
    g_nvq = 0;
}

/* ---- CLUT ---------------------------------------------------------------------- */
typedef struct ClutLoad {
    int prev, next;
    int t8;
    uint32_t cbp, cpsm_full, csm, csa, n, cbw, cou, cov;
} ClutLoad;

/* reads the CLUT from local memory into copy 'next' (starting from 'prev') */
static void clut_do(void *arg) {
    ClutLoad *L = (ClutLoad *)arg;
    uint16_t *clut = g_cluts[t_wid];
    for (uint32_t i = 0; i < L->n; i++) {
        if (L->csm == 0) {
            uint32_t x, y;
            if (L->t8) {
                uint32_t p = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
                x = p & 15; y = p >> 4;
            } else {
                x = i & 7; y = i >> 3;
            }
            uint32_t c = gs_read_pixel(L->cpsm_full, L->cbp, 1, x, y);
            if (L->cpsm_full == PSMCT32) {
                uint32_t k = L->t8 ? i : ((L->csa & 15) * 16 + i);
                clut[k & 255] = (uint16_t)c;
                clut[256 + (k & 255)] = (uint16_t)(c >> 16);
            } else {
                uint32_t k = L->t8 ? i : (L->csa * 16 + i);
                clut[k & 511] = (uint16_t)c;
            }
        } else {
            /* CSM2: a line of a 16-bit image at TEXCLUT's offset */
            clut[i & 511] = (uint16_t)gs_read_pixel(L->cpsm_full, L->cbp, L->cbw, L->cou + i, L->cov);
        }
    }
}

static void clut_load(uint64_t tex0) {
    uint32_t psm = BITS(tex0, 20, 6), cbp = BITS(tex0, 37, 14), cpsm = BITS(tex0, 51, 4);
    uint32_t csm = BITS(tex0, 55, 1), csa = BITS(tex0, 56, 5), cld = BITS(tex0, 61, 3);
    int t8 = psm == PSMT8 || psm == PSMT8H;
    int t4 = psm == PSMT4 || psm == PSMT4HL || psm == PSMT4HH;
    if (!t8 && !t4) return;
    switch (cld) {
    case 0: return;
    case 1: break;
    case 2: R.cbp0 = cbp; break;
    case 3: R.cbp1 = cbp; break;
    case 4: if (cbp == R.cbp0) return; R.cbp0 = cbp; break;
    case 5: if (cbp == R.cbp1) return; R.cbp1 = cbp; break;
    default: return;
    }
    if (g_gs_frozen) return;
    ClutLoad *L = (ClutLoad *)malloc(sizeof *L);
    L->t8 = t8;
    L->n = t8 ? 256 : 16;
    L->cbp = cbp; L->csm = csm; L->csa = csa;
    L->cpsm_full = cpsm == 0 ? PSMCT32 : cpsm == 2 ? PSMCT16 : PSMCT16S;
    L->cbw = BITS(R.texclut, 0, 6); L->cou = BITS(R.texclut, 6, 6) * 16; L->cov = BITS(R.texclut, 12, 10);
    if (g_gs_study_hooks.clut) g_gs_study_hooks.clut(cbp, L->cpsm_full, (int)csm, L->cbw, L->cou, L->cov);
    pack_hi_clut(t8, cbp, L->cpsm_full, csm, csa, L->n, L->cbw, L->cou, L->cov);
    if (g_gs_backend) gs_gpu_clut(L->t8, L->cbp, L->cpsm_full, L->csm, L->csa, L->n, L->cbw, L->cou, L->cov);
    if (g_gs_backend == 1) { free(L); return; }
    if (g_gs_debug)
        fprintf(stderr, "clut load: psm %02x cbp %05x cpsm %u csm %u csa %u cld %u (%u entries)\n", psm, cbp, cpsm,
                csm, csa, cld, L->n);
    /* each worker loads its own copy when it gets here in the queue (earlier
     * uploads are complete by then); a source drawn by queued primitives
     * needs them finished first */
    {
        uint32_t lo, hi;
        if (csm == 0) gs_buf_range(cbp, 1, L->cpsm_full, 16, 16, &lo, &hi);
        else gs_buf_range(cbp, L->cbw, L->cpsm_full, 1024, L->cov + 1, &lo, &hi);
        if (vram_hazard(lo, hi)) queue_barrier();
    }
    submit_each(clut_do, L);
}

static inline uint32_t expand16(uint32_t c, uint64_t texa) {
    uint32_t r = (c & 31) << 3, g = ((c >> 5) & 31) << 3, b = ((c >> 10) & 31) << 3;
    uint32_t aem = BITS(texa, 15, 1), ta0 = BITS(texa, 0, 8), ta1 = BITS(texa, 32, 8);
    uint32_t a = (c & 0x8000) ? ta1 : (aem && !(c & 0x7FFF) ? 0 : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

static inline uint32_t clut_lookup(const uint16_t *clut, uint32_t idx, uint32_t cpsm, uint32_t csa, int t4,
                                   uint64_t texa) {
    if (cpsm == 0) {
        uint32_t k = t4 ? ((csa & 15) * 16 + idx) & 255 : idx & 255;
        return clut[k] | ((uint32_t)clut[256 + k] << 16);
    }
    uint32_t k = t4 ? (csa * 16 + idx) & 511 : idx & 255;
    return expand16(clut[k], texa);
}

/* ---- transfers ------------------------------------------------------------------ */
static struct {
    int active;
    uint32_t x, y, w, h, sx, sy;
    uint32_t bp, bw, psm;
    uint8_t carry[8];
    int ncarry;
    GsSurf dst;
    uint32_t *stage;        /* pixels of the transfer so far (w*h) */
} T;

typedef struct Upload {
    GsSurf dst;
    uint32_t sx, sy, w, n;
    uint32_t px[];
} Upload;

static void upload_do(void *arg, int part, int parts) {
    Upload *u = (Upload *)arg;
    uint32_t rows = (u->n + u->w - 1) / u->w;
    /* rows go to the workers in groups of 16 (a block's height, from row 0 of GS
     * memory): a 4-bit texel is written as half a byte, and a byte's two texels can
     * come from different rows of the same column. One row per worker let two
     * workers rewrite the same byte at once and lose a texel (the threaded
     * renderer's speckles, found 2026-12-11). */
    for (uint32_t y = 0; y < rows; y++) {
        if ((((u->sy + y) >> 4) % (uint32_t)parts) != (uint32_t)part) continue;
        const uint32_t *p = u->px + (size_t)y * u->w;
        uint32_t cnt = u->n - y * u->w < u->w ? u->n - y * u->w : u->w;
        for (uint32_t x = 0; x < cnt; x++) gs_surf_write(&u->dst, u->sx + x, u->sy + y, p[x]);
    }
}

/* hands the staged pixels to the queue (the whole transfer, or what arrived) */
static void trx_submit(void) {
    uint32_t n = g_gs_frozen ? 0 : T.y * T.w + T.x;
    if (T.stage && n && g_gs_study_hooks.upload) g_gs_study_hooks.upload(T.psm, T.bp, T.bw, T.sx, T.sy, T.w, n, T.stage);
    if (T.stage && n) font_hi_upload(T.psm, T.bp, T.bw, T.sx, T.sy, T.w, n, T.stage);   /* the sharper font */
    if (T.stage && n) prompt_hi_upload(T.psm, T.bp, T.bw, T.sx, T.sy, T.w, n, T.stage);   /* and prompts */
    if (T.stage && n) pack_hi_upload(T.psm, T.bp, T.bw, T.sx, T.sy, T.w, n, T.stage);   /* and a texture pack */
    if (T.stage && n && g_gs_backend) gs_gpu_upload(T.psm, T.bp, T.bw, T.sx, T.sy, T.w, n, T.stage);
    if (T.stage && n && g_gs_backend != 1) {
        Upload *u = (Upload *)malloc(sizeof(Upload) + (size_t)n * 4);
        u->dst = T.dst; u->sx = T.sx; u->sy = T.sy; u->w = T.w; u->n = n;
        memcpy(u->px, T.stage, (size_t)n * 4);
        submit_parallel(upload_do, u);
    }
    free(T.stage);
    T.stage = NULL;
}

static void trx_put(uint32_t v) {
    if (!T.active) return;
    T.stage[T.y * T.w + T.x] = v;
    if (++T.x >= T.w) {
        T.x = 0;
        if (++T.y >= T.h) { T.active = 0; trx_submit(); }
    }
}

/* IMAGE data in bulk: whole quadwords; returns how many were taken */
uint32_t gs_image(const uint32_t *q, uint32_t qwc) {
    TC_ON(TC_GFX);
    if (!T.active) return qwc;
    int bits = gs_psm_bits(T.psm);
    if (bits != 8 && bits != 32 && bits != 16) {
        for (uint32_t k = 0; k < qwc; k++) {
            gs_hwreg((uint64_t)q[4 * k] | ((uint64_t)q[4 * k + 1] << 32));
            gs_hwreg((uint64_t)q[4 * k + 2] | ((uint64_t)q[4 * k + 3] << 32));
        }
        return qwc;
    }
    uint32_t per = 128 / (uint32_t)bits;                    /* pixels per quadword */
    uint32_t pos = T.y * T.w + T.x, total = T.w * T.h;
    uint32_t n = qwc * per;
    if (n > total - pos) n = total - pos;
    uint32_t *dst = T.stage + pos;
    if (bits == 8) { const uint8_t *b = (const uint8_t *)q; for (uint32_t k = 0; k < n; k++) dst[k] = b[k]; }
    else if (bits == 16) { const uint16_t *h = (const uint16_t *)q; for (uint32_t k = 0; k < n; k++) dst[k] = h[k]; }
    else memcpy(dst, q, (size_t)n * 4);
    pos += n;
    T.y = pos / T.w; T.x = pos % T.w;
    if (pos >= total) { T.active = 0; trx_submit(); }
    return qwc;
}

void gs_hwreg(uint64_t data) {
    TC_ON(TC_GFX);
    if (!T.active) return;
    uint64_t c0 = __builtin_ia32_rdtsc();
    switch (gs_psm_bits(T.psm)) {
    case 32: trx_put((uint32_t)data); trx_put((uint32_t)(data >> 32)); break;
    case 24: {
        for (int k = 0; k < 8; k++) {
            T.carry[T.ncarry++] = (uint8_t)(data >> (8 * k));
            if (T.ncarry == 3) {
                trx_put(T.carry[0] | (T.carry[1] << 8) | ((uint32_t)T.carry[2] << 16));
                T.ncarry = 0;
            }
        }
        break;
    }
    case 16: for (int k = 0; k < 4; k++) trx_put((uint32_t)(data >> (16 * k)) & 0xFFFF); break;
    case 8: for (int k = 0; k < 8; k++) trx_put((uint32_t)(data >> (8 * k)) & 0xFF); break;
    case 4: for (int k = 0; k < 16; k++) trx_put((uint32_t)(data >> (4 * k)) & 0xF); break;
    }
    g_gs_cyc[2] += __builtin_ia32_rdtsc() - c0;
}

static void trx_start(void) {
    if (T.active) { T.active = 0; trx_submit(); }     /* an unfinished upload */
    uint32_t dir = BITS(R.trxdir, 0, 2);
    if (dir != 0 && g_gs_backend != 1) gs_flush();
    uint64_t b = R.bitbltbuf, p = R.trxpos, r = R.trxreg;
    uint32_t w = BITS(r, 0, 12), h = BITS(r, 32, 12);
    static int trx_log = -1;
    if (trx_log < 0) trx_log = getenv("EP_GS_TRX") != NULL;
    if (g_gs_study_hooks.trx)
        g_gs_study_hooks.trx((int)dir, BITS(b, 0, 14), BITS(b, 16, 6), BITS(b, 24, 6), BITS(p, 0, 11), BITS(p, 16, 11),
                             BITS(b, 32, 14), BITS(b, 48, 6), BITS(b, 56, 6), BITS(p, 32, 11), BITS(p, 48, 11), w, h);
    if (g_gs_debug || trx_log)
        fprintf(stderr, "transfer dir %u: %ux%u to dbp %05x dbw %u dpsm %02x at %u,%u (from sbp %05x)\n", dir, w, h,
                BITS(b, 32, 14), BITS(b, 48, 6), BITS(b, 56, 6), BITS(p, 32, 11), BITS(p, 48, 11), BITS(b, 0, 14));
    if (dir == 0) {
        T.active = w && h;
        T.x = T.y = 0;
        T.w = w; T.h = h;
        T.sx = BITS(p, 32, 11); T.sy = BITS(p, 48, 11);
        T.bp = BITS(b, 32, 14); T.bw = BITS(b, 48, 6); T.psm = BITS(b, 56, 6);
        T.ncarry = 0;
        gs_surf_init(&T.dst, T.psm, T.bp, T.bw);
        if (T.active) T.stage = (uint32_t *)malloc((size_t)w * h * 4);
    } else if (dir == 2) {
        uint32_t sbp = BITS(b, 0, 14), sbw = BITS(b, 16, 6), spsm = BITS(b, 24, 6);
        uint32_t dbp = BITS(b, 32, 14), dbw = BITS(b, 48, 6), dpsm = BITS(b, 56, 6);
        uint32_t ssx = BITS(p, 0, 11), ssy = BITS(p, 16, 11), dsx = BITS(p, 32, 11), dsy = BITS(p, 48, 11);
        if (g_gs_frozen) return;
        font_hi_copy(spsm, sbp, sbw, ssx, ssy, dpsm, dbp, dbw, dsx, dsy, w, h);
        prompt_hi_copy(dpsm, dbp, dbw, dsx, dsy, w, h);
        pack_hi_copy(spsm, sbp, sbw, ssx, ssy, dpsm, dbp, dbw, dsx, dsy, w, h);
        if (g_gs_backend) gs_gpu_copy(spsm, sbp, sbw, ssx, ssy, dpsm, dbp, dbw, dsx, dsy, w, h);
        if (g_gs_backend == 1) return;
        GsSurf src, dst;
        gs_surf_init(&src, spsm, sbp, sbw);
        gs_surf_init(&dst, dpsm, dbp, dbw);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                gs_surf_write(&dst, dsx + x, dsy + y, gs_surf_read(&src, ssx + x, ssy + y));
    }
}

/* ---- register writes ---------------------------------------------------------------- */
static void kick(int draw) {
    Vtx v;
    int ctx = BITS(R.prmodecont, 0, 1) ? BITS(R.prim, 9, 1) : BITS(R.prmode, 9, 1);
    uint64_t off = R.ctx[ctx].xyoffset;
    v.x = (int32_t)BITS(R.xyz, 0, 16) - (int32_t)BITS(off, 0, 16);
    v.y = (int32_t)BITS(R.xyz, 16, 16) - (int32_t)BITS(off, 32, 16);
    v.z = (uint32_t)(R.xyz >> 32);
    v.r = (float)BITS(R.rgbaq, 0, 8); v.g = (float)BITS(R.rgbaq, 8, 8);
    v.b = (float)BITS(R.rgbaq, 16, 8); v.a = (float)BITS(R.rgbaq, 24, 8);
    uint32_t sbits = (uint32_t)R.st, tbits = (uint32_t)(R.st >> 32);
    memcpy(&v.s, &sbits, 4); memcpy(&v.t, &tbits, 4);
    v.q = R.q;
    v.u = BITS(R.uv, 0, 14) / 16.0f;
    v.v = BITS(R.uv, 16, 14) / 16.0f;
    v.f = (float)BITS(R.fog, 56, 8);
    int type = BITS(R.prim, 0, 3);
    if (!draw && g_gs_debug > 1)
        fprintf(stderr, "no-draw vertex (prim type %d): xy %.2f %.2f z %08x stq %g %g %g\n", type, v.x / 16.0, v.y / 16.0,
                v.z, v.s, v.t, v.q);
    switch (type) {
    case 0:     /* point */
        if (draw) draw_prim(0, &v);
        break;
    case 1:     /* line */
    case 6:     /* sprite */
        g_vq[g_nvq++] = v;
        if (g_nvq == 2) { if (draw) draw_prim(type, g_vq); g_nvq = 0; }
        break;
    case 2:     /* line strip */
        if (g_nvq < 2) g_vq[g_nvq++] = v;
        else { g_vq[0] = g_vq[1]; g_vq[1] = v; }
        if (g_nvq == 2 && draw) draw_prim(1, g_vq);
        break;
    case 3:     /* triangle */
        g_vq[g_nvq++] = v;
        if (g_nvq == 3) { if (draw) draw_prim(3, g_vq); g_nvq = 0; }
        break;
    case 4:     /* triangle strip */
        if (g_nvq < 3) g_vq[g_nvq++] = v;
        else { g_vq[0] = g_vq[1]; g_vq[1] = g_vq[2]; g_vq[2] = v; }
        if (g_nvq == 3 && draw) draw_prim(3, g_vq);
        break;
    case 5:     /* triangle fan: vertex 0 stays */
        if (g_nvq < 3) g_vq[g_nvq++] = v;
        else { g_vq[1] = g_vq[2]; g_vq[2] = v; }
        if (g_nvq == 3 && draw) draw_prim(3, g_vq);
        break;
    default:
        break;
    }
}

void gs_set_q(float q) { R.q = q; }

void gs_write_packed_rgbaq(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    uint32_t qb; memcpy(&qb, &R.q, 4);
    R.rgbaq = (r & 0xFF) | ((g & 0xFF) << 8) | ((b & 0xFF) << 16) | ((uint64_t)(a & 0xFF) << 24) | ((uint64_t)qb << 32);
}

void gs_write(int reg, uint64_t v) {
    TC_ON(TC_GFX);
    switch (reg) {
    case GS_PRIM: R.prim = v; g_nvq = 0; g_strip_n = 0; break;
    case GS_RGBAQ: {
        R.rgbaq = v;
        uint32_t qb = (uint32_t)(v >> 32);
        memcpy(&R.q, &qb, 4);
        break;
    }
    case GS_ST: R.st = v; break;
    case GS_UV: R.uv = v; break;
    case GS_XYZF2:
        R.xyz = (v & 0xFFFFFFFFull) | ((uint64_t)BITS(v, 32, 24) << 32);
        R.fog = (uint64_t)BITS(v, 56, 8) << 56;
        kick(1);
        break;
    case GS_XYZ2: R.xyz = v; kick(1); break;
    case GS_XYZF3:
        R.xyz = (v & 0xFFFFFFFFull) | ((uint64_t)BITS(v, 32, 24) << 32);
        R.fog = (uint64_t)BITS(v, 56, 8) << 56;
        kick(0);
        break;
    case GS_XYZ3: R.xyz = v; kick(0); break;
    case GS_FOG: R.fog = v; break;
    case GS_TEX0_1: case GS_TEX0_2: R.ctx[reg - GS_TEX0_1].tex0 = v; clut_load(v); break;
    case GS_TEX2_1: case GS_TEX2_2: {
        Ctx *c = &R.ctx[reg - GS_TEX2_1];
        const uint64_t mask = (0x3Full << 20) | (0x3FFFFFFFFull << 37);
        c->tex0 = (c->tex0 & ~mask) | (v & mask);
        clut_load(c->tex0);
        break;
    }
    case GS_CLAMP_1: case GS_CLAMP_2: R.ctx[reg - GS_CLAMP_1].clamp = v; break;
    case GS_TEX1_1: case GS_TEX1_2: R.ctx[reg - GS_TEX1_1].tex1 = v; break;
    case GS_XYOFFSET_1: case GS_XYOFFSET_2: R.ctx[reg - GS_XYOFFSET_1].xyoffset = v; break;
    case GS_PRMODECONT: R.prmodecont = v; break;
    case GS_PRMODE: R.prmode = v; break;
    case GS_TEXCLUT: R.texclut = v; break;
    case GS_SCANMSK: R.scanmsk = v; break;
    case GS_MIPTBP1_1: case GS_MIPTBP1_2: R.ctx[reg - GS_MIPTBP1_1].miptbp1 = v; break;
    case GS_MIPTBP2_1: case GS_MIPTBP2_2: R.ctx[reg - GS_MIPTBP2_1].miptbp2 = v; break;
    case GS_TEXA: R.texa = v; break;
    case GS_FOGCOL: R.fogcol = v; break;
    case GS_TEXFLUSH: break;
    case GS_SCISSOR_1: case GS_SCISSOR_2: R.ctx[reg - GS_SCISSOR_1].scissor = v; break;
    case GS_ALPHA_1: case GS_ALPHA_2: R.ctx[reg - GS_ALPHA_1].alpha = v; break;
    case GS_DIMX: R.dimx = v; break;
    case GS_DTHE: R.dthe = v; break;
    case GS_COLCLAMP: R.colclamp = v; break;
    case GS_TEST_1: case GS_TEST_2: R.ctx[reg - GS_TEST_1].test = v; break;
    case GS_PABE: R.pabe = v; break;
    case GS_FBA_1: case GS_FBA_2: R.ctx[reg - GS_FBA_1].fba = v; break;
    case GS_FRAME_1: case GS_FRAME_2: R.ctx[reg - GS_FRAME_1].frame = v; break;
    case GS_ZBUF_1: case GS_ZBUF_2: R.ctx[reg - GS_ZBUF_1].zbuf = v; break;
    case GS_BITBLTBUF: R.bitbltbuf = v; break;
    case GS_TRXPOS: R.trxpos = v; break;
    case GS_TRXREG: R.trxreg = v; break;
    case GS_TRXDIR: R.trxdir = v; trx_start(); break;
    case GS_HWREG: gs_hwreg(v); break;
    case GS_SIGNAL: g_gs_event_count[0]++; if (gs_event_hook) gs_event_hook(0); break;
    case GS_FINISH: g_gs_event_count[1]++; if (gs_event_hook) gs_event_hook(1); break;
    case GS_LABEL: g_gs_event_count[2]++; if (gs_event_hook) gs_event_hook(2); break;
    default: break;
    }
}

/* ---- the pixel pipeline ---------------------------------------------------------------- */

static __thread uint32_t t_pixels;
static inline int row_mine(const Setup *S, int y) {
    return S->bands <= 1 || (int)(((uint32_t)y >> 3) % (uint32_t)S->bands) == t_wid;
}

static inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static inline int32_t wrap_u(const Setup *S, int32_t u) {
    int32_t tw = (int32_t)S->tw;
    switch (S->wms) {
    case 0: return u & (tw - 1);
    case 1: return u < 0 ? 0 : u >= tw ? tw - 1 : u;
    case 2: return u < S->minu ? S->minu : u > S->maxu ? S->maxu : u;
    default: return (u & S->minu) | S->maxu;
    }
}
static inline int32_t wrap_v(const Setup *S, int32_t v) {
    int32_t th = (int32_t)S->th;
    switch (S->wmt) {
    case 0: return v & (th - 1);
    case 1: return v < 0 ? 0 : v >= th ? th - 1 : v;
    case 2: return v < S->minv ? S->minv : v > S->maxv ? S->maxv : v;
    default: return (v & S->minv) | S->maxv;
    }
}

/* texel at already wrapped coordinates -> RGBA */
static inline uint32_t tex_texel(const Setup *S, int32_t u, int32_t v) {
    uint32_t c = gs_surf_read(&S->tx, (uint32_t)u, (uint32_t)v);
    switch (S->tpsm) {
    case PSMCT32: return c;
    case PSMCT24: {
        uint32_t aem = BITS(S->texa, 15, 1), ta0 = BITS(S->texa, 0, 8);
        uint32_t a = aem && !(c & 0xFFFFFF) ? 0 : ta0;
        return (c & 0xFFFFFF) | (a << 24);
    }
    case PSMCT16: case PSMCT16S: return expand16(c, S->texa);
    case PSMT8: return clut_lookup(g_cluts[t_wid], c, S->cpsm, S->csa, 0, S->texa);
    case PSMT8H: return clut_lookup(g_cluts[t_wid], c >> 24, S->cpsm, S->csa, 0, S->texa);
    case PSMT4: return clut_lookup(g_cluts[t_wid], c, S->cpsm, S->csa, 1, S->texa);
    case PSMT4HL: return clut_lookup(g_cluts[t_wid], (c >> 24) & 15, S->cpsm, S->csa, 1, S->texa);
    case PSMT4HH: return clut_lookup(g_cluts[t_wid], c >> 28, S->cpsm, S->csa, 1, S->texa);
    default: return c;
    }
}

static inline uint32_t tex_fetch(const Setup *S, int32_t u, int32_t v) {
    return tex_texel(S, wrap_u(S, u), wrap_v(S, v));
}

/* per-channel c0 + (c1 - c0) * w / 256, two channels at a time */
static inline uint32_t lerp4(uint32_t c0, uint32_t c1, uint32_t w) {
    uint32_t iw = 256 - w;
    uint32_t rb = (((c0 & 0x00FF00FFu) * iw + (c1 & 0x00FF00FFu) * w + 0x00800080u) >> 8) & 0x00FF00FFu;
    uint32_t ag = ((((c0 >> 8) & 0x00FF00FFu) * iw + ((c1 >> 8) & 0x00FF00FFu) * w + 0x00800080u)) & 0xFF00FF00u;
    return rb | ag;
}

/* texture coordinates in texels (float) -> RGBA */
static uint32_t tex_sample(const Setup *S, float fu, float fv) {
    if (!S->bilinear) return tex_fetch(S, (int32_t)floorf(fu), (int32_t)floorf(fv));
    fu -= 0.5f; fv -= 0.5f;
    float bu = floorf(fu), bv = floorf(fv);
    int32_t u0 = (int32_t)bu, v0 = (int32_t)bv;
    uint32_t wu = (uint32_t)((fu - bu) * 256.0f + 0.5f), wv = (uint32_t)((fv - bv) * 256.0f + 0.5f);
    int32_t ua = wrap_u(S, u0), ub = wrap_u(S, u0 + 1), va = wrap_v(S, v0), vb = wrap_v(S, v0 + 1);
    uint32_t c00 = tex_texel(S, ua, va), c10 = tex_texel(S, ub, va);
    uint32_t c01 = tex_texel(S, ua, vb), c11 = tex_texel(S, ub, vb);
    return lerp4(lerp4(c00, c10, wu), lerp4(c01, c11, wu), wv);
}

static inline uint32_t fb_read(const Setup *S, int x, int y) {
    uint32_t c = gs_surf_read(&S->fb, (uint32_t)x, (uint32_t)y);
    switch (S->fpsm) {
    case PSMCT24: case PSMZ24: return (c & 0xFFFFFF) | 0x80000000u;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
        return ((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19) | ((c & 0x8000) ? 0x80000000u : 0);
    default: return c;
    }
}

static void pixel(const Setup *S, int x, int y, uint32_t z, float r, float g, float b, float a,
                  float tu, float tv, float fog) {
    if (x < S->scax0 || x > S->scax1 || y < S->scay0 || y > S->scay1) return;
    int cr = (int)r, cg = (int)g, cb = (int)b, ca = (int)a;
    int probe = g_gs_probe_x == x && g_gs_probe_y == y;
    if (S->tme) {
        uint32_t t = tex_sample(S, tu, tv);
        if (probe)
            fprintf(stderr, "probe %d,%d prim %u: tex %.2f,%.2f -> %08x (index %u) vtx rgba %d %d %d %d\n", x, y,
                    g_gs_prims, tu, tv, t,
                    gs_read_pixel(S->tpsm, S->tbp, S->tbw, (uint32_t)((int)floorf(tu) & (S->tw - 1)),
                                  (uint32_t)((int)floorf(tv) & (S->th - 1))), cr, cg, cb, ca);
        int tr = t & 255, tg = (t >> 8) & 255, tb = (t >> 16) & 255, ta = (t >> 24) & 255;
        switch (S->tfx) {
        case 0:     /* modulate */
            cr = clamp255((tr * cr) >> 7); cg = clamp255((tg * cg) >> 7); cb = clamp255((tb * cb) >> 7);
            if (S->tcc) ca = clamp255((ta * ca) >> 7);
            break;
        case 1:     /* decal */
            cr = tr; cg = tg; cb = tb;
            if (S->tcc) ca = ta;
            break;
        case 2:     /* highlight */
            cr = clamp255(((tr * cr) >> 7) + ca); cg = clamp255(((tg * cg) >> 7) + ca);
            cb = clamp255(((tb * cb) >> 7) + ca);
            if (S->tcc) ca = clamp255(ta + ca);
            break;
        default:    /* highlight2 */
            cr = clamp255(((tr * cr) >> 7) + ca); cg = clamp255(((tg * cg) >> 7) + ca);
            cb = clamp255(((tb * cb) >> 7) + ca);
            if (S->tcc) ca = ta;
            break;
        }
    }
    if (S->fge) {
        int f = (int)fog;
        cr = (f * cr + (255 - f) * (int)S->fogr) >> 8;
        cg = (f * cg + (255 - f) * (int)S->fogg) >> 8;
        cb = (f * cb + (255 - f) * (int)S->fogb) >> 8;
    }
    /* alpha test */
    int write_fb = 1, write_z = !S->zmsk, write_alpha = 1;
    if (S->ate) {
        int pass;
        switch (S->atst) {
        case 0: pass = 0; break;
        case 1: pass = 1; break;
        case 2: pass = ca < S->aref; break;
        case 3: pass = ca <= S->aref; break;
        case 4: pass = ca == S->aref; break;
        case 5: pass = ca >= S->aref; break;
        case 6: pass = ca > S->aref; break;
        default: pass = ca != S->aref; break;
        }
        if (!pass) {
            switch (S->afail) {
            case 0: return;
            case 1: write_z = 0; break;
            case 2: write_fb = 0; break;
            default: write_z = 0; write_alpha = 0; break;
            }
        }
    }
    uint32_t dst = 0;
    int have_dst = 0;
    /* destination alpha test */
    if (S->date && (S->fpsm == PSMCT32 || S->fpsm == PSMCT16 || S->fpsm == PSMCT16S)) {
        dst = fb_read(S, x, y); have_dst = 1;
        int bit = (dst >> 31) & 1;
        if (probe) fprintf(stderr, "probe %d,%d prim %u: date dst %08x datm %d -> %s\n", x, y, g_gs_prims, dst, S->datm,
                           bit != S->datm ? "fail" : "pass");
        if (bit != S->datm) return;
    }
    /* depth test */
    if (S->zte) {
        uint32_t zmax = S->zpsm == PSMZ32 ? 0xFFFFFFFFu : S->zpsm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
        if (z > zmax) z = zmax;
        if (S->ztst != 1) {
            if (S->ztst == 0) return;
            uint32_t cur = gs_surf_read(&S->zb, (uint32_t)x, (uint32_t)y);
            if (S->zpsm == PSMZ24) cur &= 0xFFFFFF;
            if (probe)
                fprintf(stderr, "probe %d,%d prim %u: z %08x vs %08x (zbp %05x psm %02x) test %d -> %s\n", x, y,
                        g_gs_prims, z, cur, S->zbp, S->zpsm, S->ztst,
                        (S->ztst == 2 ? z < cur : z <= cur) ? "fail" : "pass");
            if (S->ztst == 2 ? z < cur : z <= cur) return;
        }
    }
    t_pixels++;
    if (write_fb) {
        if (!have_dst && (S->abe || S->fbmsk)) { dst = fb_read(S, x, y); have_dst = 1; }
        if (S->abe && (!S->pabe || ca >= 0x80)) {
            int dr = dst & 255, dg = (dst >> 8) & 255, db = (dst >> 16) & 255, da = (dst >> 24) & 255;
            int sel_c = S->bc == 0 ? ca : S->bc == 1 ? da : S->fix;
            int av[3][3] = {{cr, cg, cb}, {dr, dg, db}, {0, 0, 0}};
            int *A = av[S->ba > 2 ? 2 : S->ba], *B = av[S->bb > 2 ? 2 : S->bb], *D = av[S->bd > 2 ? 2 : S->bd];
            int o[3];
            for (int k = 0; k < 3; k++) {
                o[k] = (((A[k] - B[k]) * sel_c) >> 7) + D[k];
                o[k] = S->colclamp ? clamp255(o[k]) : (o[k] & 255);
            }
            cr = o[0]; cg = o[1]; cb = o[2];
        } else if (!S->colclamp) {
            cr &= 255; cg &= 255; cb &= 255;
        }
        uint32_t out_a = (uint32_t)ca & 255;
        if (S->fba) out_a |= 0x80;
        uint32_t col = (uint32_t)cr | ((uint32_t)cg << 8) | ((uint32_t)cb << 16) | (out_a << 24);
        uint32_t mask = S->fbmsk;
        if (!write_alpha) mask |= 0xFF000000u;
        if (mask) col = (col & ~mask) | (dst & mask);
        switch (S->fpsm) {
        case PSMCT32: case PSMZ32: gs_surf_write(&S->fb, (uint32_t)x, (uint32_t)y, col); break;
        case PSMCT24: case PSMZ24: gs_surf_write(&S->fb, (uint32_t)x, (uint32_t)y, col & 0xFFFFFF); break;
        default: {
            uint32_t c16 = ((col >> 3) & 31) | (((col >> 11) & 31) << 5) | (((col >> 19) & 31) << 10) | ((col >> 31) << 15);
            gs_surf_write(&S->fb, (uint32_t)x, (uint32_t)y, c16);
            break;
        }
        }
    }
    if (S->zte && write_z) gs_surf_write(&S->zb, (uint32_t)x, (uint32_t)y, z);
    if (probe) fprintf(stderr, "probe %d,%d prim %u: write fb %d (%08x) z %d alpha %d\n", x, y, g_gs_prims, write_fb,
                       write_fb ? fb_read(S, x, y) : 0, S->zte && write_z, write_alpha);
}

static void setup(Setup *S, int ctx, uint64_t attr) {
    const Ctx *c = &R.ctx[ctx];
    memset(S, 0, sizeof *S);
    S->fbp = BITS(c->frame, 0, 9) * 32;
    S->fbw = BITS(c->frame, 16, 6);
    S->fpsm = BITS(c->frame, 24, 6);
    S->fbmsk = (uint32_t)(c->frame >> 32);
    S->zbp = BITS(c->zbuf, 0, 9) * 32;
    S->zpsm = BITS(c->zbuf, 24, 4) | 0x30;
    S->zmsk = BITS(c->zbuf, 32, 1);
    S->scax0 = (int32_t)BITS(c->scissor, 0, 11); S->scax1 = (int32_t)BITS(c->scissor, 16, 11);
    S->scay0 = (int32_t)BITS(c->scissor, 32, 11); S->scay1 = (int32_t)BITS(c->scissor, 48, 11);
    S->ate = BITS(c->test, 0, 1); S->atst = BITS(c->test, 1, 3); S->aref = BITS(c->test, 4, 8);
    S->afail = BITS(c->test, 12, 2); S->date = BITS(c->test, 14, 1); S->datm = BITS(c->test, 15, 1);
    S->zte = BITS(c->test, 16, 1); S->ztst = BITS(c->test, 17, 2);
    S->abe = BITS(attr, 6, 1);
    S->ba = BITS(c->alpha, 0, 2); S->bb = BITS(c->alpha, 2, 2); S->bc = BITS(c->alpha, 4, 2);
    S->bd = BITS(c->alpha, 6, 2); S->fix = BITS(c->alpha, 32, 8);
    S->pabe = BITS(R.pabe, 0, 1); S->fba = BITS(c->fba, 0, 1); S->colclamp = BITS(R.colclamp, 0, 1);
    S->tme = BITS(attr, 4, 1); S->fst = BITS(attr, 8, 1);
    S->fge = BITS(attr, 5, 1);
    S->fogr = BITS(R.fogcol, 0, 8); S->fogg = BITS(R.fogcol, 8, 8); S->fogb = BITS(R.fogcol, 16, 8);
    if (S->tme) {
        uint64_t t = c->tex0;
        S->tbp = BITS(t, 0, 14); S->tbw = BITS(t, 14, 6); S->tpsm = BITS(t, 20, 6);
        uint32_t tw = BITS(t, 26, 4), th = BITS(t, 30, 4);
        S->tw = 1u << (tw > 10 ? 10 : tw); S->th = 1u << (th > 10 ? 10 : th);
        S->tcc = BITS(t, 34, 1); S->tfx = BITS(t, 35, 2);
        S->cpsm = BITS(t, 51, 4); S->csa = BITS(t, 56, 5);
        S->bilinear = BITS(c->tex1, 5, 1);     /* MMAG */
        S->wms = BITS(c->clamp, 0, 2); S->wmt = BITS(c->clamp, 2, 2);
        S->minu = (int32_t)BITS(c->clamp, 4, 10); S->maxu = (int32_t)BITS(c->clamp, 14, 10);
        S->minv = (int32_t)BITS(c->clamp, 24, 10); S->maxv = (int32_t)BITS(c->clamp, 34, 10);
        S->texa = R.texa;
        gs_surf_init(&S->tx, S->tpsm, S->tbp, S->tbw);
        S->clut = g_clut;
    }
    gs_surf_init(&S->fb, S->fpsm, S->fbp, S->fbw);
    gs_surf_init(&S->zb, S->zpsm, S->zbp, S->fbw);
}

/* ---- primitives ---------------------------------------------------------------------- */
static void tex_coords(const Setup *S, float s, float t, float q, float u, float v, float *tu, float *tv) {
    if (S->fst) { *tu = u; *tv = v; return; }
    if (q == 0.0f) q = 1e-10f;
    *tu = s / q * (float)S->tw;
    *tv = t / q * (float)S->th;
}

static void draw_sprite(const Setup *S, const Vtx *a, const Vtx *b) {
    const Vtx *v0 = a, *v1 = b;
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
    /* 1/dx and 1/dy once: per pixel only exact IEEE multiplies and adds,
     * so the GPU GS (gs_gpu.hlsl, same formula) gets the same texels */
    float idx = x1 > x0 ? 1.0f / (float)(x1 - x0) : 0, idy = y1 > y0 ? 1.0f / (float)(y1 - y0) : 0;
    if (px1 <= px0 || py1 <= py0) return;
    /* texture u per column, computed once (same formula as per pixel) */
    static __thread float tus[2048];
    int w = px1 - px0;
    if (w > 2048) w = 2048;
    if (S->tme)
        for (int i = 0; i < w; i++) {
            float fx = (float)((px0 + i) * 16 - x0) * idx;
            tus[i] = u0 + (u1 - u0) * fx;
        }
    for (int y = py0; y < py1; y++) {
        if (!row_mine(S, y)) continue;
        float fy = (float)(y * 16 - y0) * idy;
        float tv = v0t + (v1t - v0t) * fy;
        for (int i = 0; i < w; i++)
            pixel(S, px0 + i, y, v1->z, v1->r, v1->g, v1->b, v1->a, S->tme ? tus[i] : 0, tv, v1->f);
    }
}

/* narrows [lo, hi] to the k where w + s*k >= 0; 0 if none */
static inline int span_clip(int64_t w, int64_t s, int64_t *lo, int64_t *hi) {
    if (s == 0) return w >= 0;
    if (s > 0) {
        if (w < 0) {
            int64_t k = (-w + s - 1) / s;     /* ceil(-w / s) */
            if (k > *lo) *lo = k;
        }
    } else {
        if (w < 0) return 0;
        int64_t k = w / -s;                   /* floor(w / -s) */
        if (k < *hi) *hi = k;
    }
    return *lo <= *hi;
}

static void draw_triangle(const Setup *S, const Vtx *v0, const Vtx *v1, const Vtx *v2, int gouraud) {
    const Vtx *flat = v2;      /* flat shading uses the last vertex given */
    int64_t x0 = v0->x, y0 = v0->y, x1 = v1->x, y1 = v1->y, x2 = v2->x, y2 = v2->y;
    int64_t area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    if (area == 0) return;
    if (area < 0) { const Vtx *t = v1; v1 = v2; v2 = t; int64_t tx = x1, ty = y1; x1 = x2; y1 = y2; x2 = tx; y2 = ty; area = -area; }
    int32_t minx = (int32_t)((x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2)) + 15) >> 4;
    int32_t maxx = (int32_t)((x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2))) >> 4;
    int32_t miny = (int32_t)((y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2)) + 15) >> 4;
    int32_t maxy = (int32_t)((y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2))) >> 4;
    if (minx < S->scax0) minx = S->scax0;
    if (miny < S->scay0) miny = S->scay0;
    if (maxx > S->scax1) maxx = S->scax1;
    if (maxy > S->scay1) maxy = S->scay1;
    if (minx > maxx || miny > maxy) return;
    /* attributes per vertex, in the order v0 v1 v2 */
    float tu0 = 0, tv0 = 0, tu1 = 0, tv1 = 0, tu2 = 0, tv2 = 0;
    int persp = S->tme && !S->fst;
    if (S->tme && S->fst) { tu0 = v0->u; tv0 = v0->v; tu1 = v1->u; tv1 = v1->v; tu2 = v2->u; tv2 = v2->v; }
    float inv = (float)(1.0 / (double)area);
    int zconst = v0->z == v1->z && v1->z == v2->z;
    /* edge functions, stepped incrementally; top-left rule: include edges on the top/left */
    int tl0 = (y2 - y1) < 0 || ((y2 - y1) == 0 && (x2 - x1) > 0);
    int tl1 = (y0 - y2) < 0 || ((y0 - y2) == 0 && (x0 - x2) > 0);
    int tl2 = (y1 - y0) < 0 || ((y1 - y0) == 0 && (x1 - x0) > 0);
    int64_t sx0 = -(y2 - y1) * 16, sx1 = -(y0 - y2) * 16, sx2 = -(y1 - y0) * 16;
    for (int32_t y = miny; y <= maxy; y++) {
        if (!row_mine(S, y)) continue;
        int64_t py = (int64_t)y * 16, px = (int64_t)minx * 16;
        int64_t w0 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
        int64_t w1 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
        int64_t w2 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
        /* the columns where all three edge functions are >= 0 */
        int64_t lo = 0, hi = (int64_t)maxx - minx;
        if (!span_clip(w0, sx0, &lo, &hi) || !span_clip(w1, sx1, &lo, &hi) || !span_clip(w2, sx2, &lo, &hi)) continue;
        w0 += sx0 * lo; w1 += sx1 * lo; w2 += sx2 * lo;
        for (int32_t x = minx + (int32_t)lo; x <= minx + (int32_t)hi; x++, w0 += sx0, w1 += sx1, w2 += sx2) {
            if ((w0 | w1 | w2) < 0) continue;
            if (w0 == 0 && !tl0) continue;
            if (w1 == 0 && !tl1) continue;
            if (w2 == 0 && !tl2) continue;
            /* single precision, in the same order as gs_gpu.hlsl (draw_triangle):
             * the GPU GS must be able to produce the same values */
            float b0 = (float)w0 * inv, b1 = (float)w1 * inv, b2 = (float)w2 * inv;
            float r, g, b, a;
            if (gouraud) {
                r = v0->r * b0 + v1->r * b1 + v2->r * b2;
                g = v0->g * b0 + v1->g * b1 + v2->g * b2;
                b = v0->b * b0 + v1->b * b1 + v2->b * b2;
                a = v0->a * b0 + v1->a * b1 + v2->a * b2;
            } else {
                r = flat->r; g = flat->g; b = flat->b; a = flat->a;
            }
            /* depth: exact when constant (2D layers rely on equality), else z0 plus
             * the rounded interpolated difference, clamped */
            uint32_t z;
            if (zconst) {
                z = v0->z;
            } else {
                float d1 = (float)(int32_t)(v1->z - v0->z), d2 = (float)(int32_t)(v2->z - v0->z);
                int32_t off = (int32_t)floorf(d1 * b1 + d2 * b2 + 0.5f);
                if (off < 0) z = (uint32_t)(-(int64_t)off) > v0->z ? 0 : v0->z - (uint32_t)(-(int64_t)off);
                else z = v0->z + (uint32_t)off < v0->z ? 0xFFFFFFFFu : v0->z + (uint32_t)off;
            }
            float f = S->fge ? v0->f * b0 + v1->f * b1 + v2->f * b2 : 0;
            float tu = 0, tv = 0;
            if (persp) {
                float s = v0->s * b0 + v1->s * b1 + v2->s * b2;
                float t = v0->t * b0 + v1->t * b1 + v2->t * b2;
                float q = v0->q * b0 + v1->q * b1 + v2->q * b2;
                if (q == 0) q = 1e-10f;
                tu = s / q * (float)S->tw; tv = t / q * (float)S->th;
            } else if (S->tme) {
                tu = tu0 * b0 + tu1 * b1 + tu2 * b2;
                tv = tv0 * b0 + tv1 * b1 + tv2 * b2;
            }
            pixel(S, x, y, z, r, g, b, a, tu, tv, f);
        }
    }
}

static void draw_line(const Setup *S, const Vtx *a, const Vtx *b, int gouraud) {
    float x0 = a->x / 16.0f, y0 = a->y / 16.0f, x1 = b->x / 16.0f, y1 = b->y / 16.0f;
    int steps = (int)fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
    if (steps == 0) steps = 1;
    for (int k = 0; k <= steps; k++) {
        float t = (float)k / steps;
        const Vtx *c = gouraud ? NULL : b;
        float r = c ? c->r : a->r + (b->r - a->r) * t, g = c ? c->g : a->g + (b->g - a->g) * t;
        float bl = c ? c->b : a->b + (b->b - a->b) * t, al = c ? c->a : a->a + (b->a - a->a) * t;
        float tu, tv;
        tex_coords(S, a->s + (b->s - a->s) * t, a->t + (b->t - a->t) * t, a->q + (b->q - a->q) * t,
                   a->u + (b->u - a->u) * t, a->v + (b->v - a->v) * t, &tu, &tv);
        int py = (int)(y0 + (y1 - y0) * t);
        if (!row_mine(S, py)) continue;
        pixel(S, (int)(x0 + (x1 - x0) * t), py, b->z, r, g, bl, al, tu, tv, b->f);
    }
}

enum { JOB_SERIAL = 100, JOB_EACH = 101, JOB_PARALLEL = 102 };
typedef struct Job {
    Setup S;
    Vtx v[3];
    int type, gouraud;
    void (*fn)(void *);         /* JOB_SERIAL, JOB_EACH */
    void (*fnp)(void *, int, int);  /* JOB_PARALLEL */
    void *arg;
    volatile LONG arrived, finished;
} Job;
static void submit(const Setup *S, int type, int gouraud, const Vtx *v);
static void enqueue(const Job *j);
static void workers_start(void);

/* frame skipping (see gs_display_request) */
static int g_skip_now, g_skipped_cur, g_skipped_prev, g_skipped_prev2;
static int g_frame_skipped, g_flip_new, g_flip_ok, g_vblanks_since_flip = 100, g_noskip = -1;
static volatile LONG g_disp_pending;
uint32_t g_gs_skipped_prims;

/* EP_GS_STUDY: what this draw writes and reads (gs_study.c) */
static void study_draw(const Setup *S, int type, const Vtx *v) {
    GsStudyDraw d;
    int n = type == 0 ? 1 : type == 3 ? 3 : 2;
    d.type = type;
    d.fbp = S->fbp; d.fbw = S->fbw; d.fpsm = S->fpsm; d.fbmsk = S->fbmsk;
    d.zbp = S->zbp; d.zpsm = S->zpsm; d.ztest = S->zte; d.zwrite = S->zte && !S->zmsk;
    d.sx0 = S->scax0; d.sy0 = S->scay0; d.sx1 = S->scax1; d.sy1 = S->scay1;
    d.x0 = d.y0 = 1 << 30; d.x1 = d.y1 = -(1 << 30);
    float u0 = 1e30f, v0 = 1e30f, u1 = -1e30f, v1 = -1e30f;
    for (int k = 0; k < n; k++) {
        int x = v[k].x >> 4, y = v[k].y >> 4;
        if (x < d.x0) d.x0 = x;
        if (x > d.x1) d.x1 = x;
        if (y < d.y0) d.y0 = y;
        if (y > d.y1) d.y1 = y;
        if (S->tme) {
            float tu, tv;
            tex_coords(S, v[k].s, v[k].t, type == 6 ? v[1].q : v[k].q, v[k].u, v[k].v, &tu, &tv);
            if (tu < u0) u0 = tu;
            if (tu > u1) u1 = tu;
            if (tv < v0) v0 = tv;
            if (tv > v1) v1 = tv;
        }
    }
    if (type == 6 || type == 1) { d.x1--; d.y1--; }       /* end-exclusive */
    d.rx0 = v[0].x; d.ry0 = v[0].y; d.rx1 = v[1].x; d.ry1 = v[1].y;
    d.ru0 = d.rv0 = d.ru1 = d.rv1 = 0;
    if (S->tme) {
        tex_coords(S, v[0].s, v[0].t, type == 6 ? v[1].q : v[0].q, v[0].u, v[0].v, &d.ru0, &d.rv0);
        tex_coords(S, v[1].s, v[1].t, v[1].q, v[1].u, v[1].v, &d.ru1, &d.rv1);
    }
    d.abe = S->abe; d.ba = S->ba; d.bb = S->bb; d.bc = S->bc; d.bd = S->bd; d.fix = S->fix;
    d.bilinear = S->bilinear; d.tfx = S->tfx; d.tcc = S->tcc; d.ate = S->ate; d.atst = S->atst; d.aref = S->aref;
    d.ztst = S->ztst;
    {
        const Vtx *l = &v[n - 1];
        d.r = (int)l->r; d.g = (int)l->g; d.b = (int)l->b; d.a = (int)l->a;
    }
    d.tme = S->tme;
    d.tbp = S->tbp; d.tbw = S->tbw; d.tpsm = S->tpsm;
    if (S->tme) {
        if (!(u0 >= 0)) u0 = 0;
        if (!(v0 >= 0)) v0 = 0;
        if (!(u1 < (float)S->tw)) u1 = (float)S->tw;
        if (!(v1 < (float)S->th)) v1 = (float)S->th;
        d.u0 = (int)u0; d.v0 = (int)v0; d.u1 = (int)u1 - 1; d.v1 = (int)v1 - 1;
        if (d.u1 < d.u0) d.u1 = d.u0;
        if (d.v1 < d.v0) d.v1 = d.v0;
    } else d.u0 = d.v0 = d.u1 = d.v1 = 0;
    g_gs_study_hooks.draw(&d);
}

/* The anti-flicker pass PS2 games draw for interlaced TVs: a sprite over the whole
 * frame buffer, textured from that same buffer shifted by about a line, blended
 * (Cs - Cd) * As + Cd at partial alpha, colour only (FBMSK ff000000). Each line
 * becomes a mix of itself and the next one: softer on a progressive screen.
 * Eternal Poison: 640x448, offset (-0.5, -1.25), alpha 48 (37.5 %), every frame
 * (docs/UPSCALING_STUDY.md 2.2). Skipped when g_gs_no_deflicker is set. */
static int is_deflicker_pass(int type, const Setup *S, const Vtx *v) {
    if (type != 6 || !S->tme || !S->abe || S->tbp != S->fbp || S->tpsm != S->fpsm) return 0;
    if (S->ba != 0 || S->bb != 1 || S->bc != 0 || S->bd != 1) return 0;     /* (Cs - Cd) * As + Cd */
    if (S->fbmsk != 0xFF000000u || v[1].a >= 128) return 0;
    int w = (v[1].x > v[0].x ? v[1].x - v[0].x : v[0].x - v[1].x) >> 4;
    int h = (v[1].y > v[0].y ? v[1].y - v[0].y : v[0].y - v[1].y) >> 4;
    int fw = (int)S->fbw * 64;
    return w >= fw - 2 && w <= fw + 2 && h >= 400 && (v[0].x & 15 || v[0].y & 15);   /* whole screen, off the grid */
}

/* The title screen's copyright lines (owner, 2026-12-09: "pixels off to the side of
 * some letters"): /dmap/title/title_1.tm2, an 8-bit texture of 512x256 whose strip
 * (0,0)-(513,64) the game draws 600x64 at the bottom of the screen, 17% wider, with
 * nearest sampling (its TEX1 asks for no filtering, so a PS2 does the same; a TV's blur
 * hid it). Every sixth or seventh texel column came out twice, the letters' soft grey
 * edges included: stray pixels and uneven strokes. Drawn bilinear instead (this
 * sprite only), the columns blend evenly. Matched by its exact shape. */
static int is_title_copyright(const Setup *S, const Vtx *v) {
    if (S->tpsm != PSMT8 || S->tw != 512 || S->th != 256 || S->fst) return 0;
    int w = (v[1].x > v[0].x ? v[1].x - v[0].x : v[0].x - v[1].x), h = (v[1].y > v[0].y ? v[1].y - v[0].y : v[0].y - v[1].y);
    if (w != 600 * 16 || h != 64 * 16) return 0;
    float u0, v0t, u1, v1t;
    tex_coords(S, v[0].s, v[0].t, v[1].q, v[0].u, v[0].v, &u0, &v0t);
    tex_coords(S, v[1].s, v[1].t, v[1].q, v[1].u, v[1].v, &u1, &v1t);
    return fabsf(u0) < 0.5f && fabsf(v0t) < 0.5f && fabsf(u1 - 513.0f) < 0.5f && fabsf(v1t - 64.0f) < 0.5f;
}

static void draw_prim(int type, const Vtx *v) {
    if (g_skip_now) { g_skipped_cur = 1; g_frame_skipped = 1; g_gs_skipped_prims++; return; }
    uint64_t attr = BITS(R.prmodecont, 0, 1) ? R.prim : R.prmode;
    int ctx = BITS(attr, 9, 1);
    Setup S;
    setup(&S, ctx, attr);
    int gouraud = BITS(attr, 3, 1);
    if (g_gs_no_deflicker && is_deflicker_pass(type, &S, v)) {
        static int logged;
        if (!logged) { logged = 1; gs_logf("anti-flicker pass skipped (flicker_filter off)"); }
        return;
    }
    if (g_gs_prim_limit && g_gs_prims_total >= g_gs_prim_limit) return;
    if (++g_gs_prims_total == g_gs_prim_limit) g_gs_frozen = 1;
    g_gs_prims++;
    if (type == 6 && S.tme && !S.bilinear && is_title_copyright(&S, v)) S.bilinear = 1;
    if (g_gs_debug)
        fprintf(stderr, "prim %u (#%u) type %d ctx %d (%d,%d)-(%d,%d) tme %d fst %d tex psm %02x tbp %05x tbw %u %ux%u "
                "tfx %d tcc %d cpsm %u csa %u cld %u | abe %d alpha %d%d%d%d fix %d | test %08x | fb %05x psm %02x "
                "| rgba %.0f %.0f %.0f %.0f clamp %d%d sc %d-%d,%d-%d | z %05x psm %02x zte %d ztst %d zmsk %d fbmsk %08x\n",
                g_gs_prims, g_gs_prims_total, type, ctx, v[0].x >> 4, v[0].y >> 4, v[1].x >> 4, v[1].y >> 4, S.tme, S.fst, S.tpsm,
                S.tbp, S.tbw, S.tw, S.th, S.tfx, S.tcc, S.cpsm, S.csa, BITS(R.ctx[ctx].tex0, 61, 3), S.abe,
                S.ba, S.bb, S.bc, S.bd, S.fix, (uint32_t)R.ctx[ctx].test, S.fbp, S.fpsm, v[1].r, v[1].g, v[1].b,
                v[1].a, S.wms, S.wmt, S.scax0, S.scax1, S.scay0, S.scay1, S.zbp, S.zpsm, S.zte, S.ztst, S.zmsk, S.fbmsk);
    if (g_gs_debug > 1 && S.tme && (S.tpsm == PSMT8 || S.tpsm == PSMT4))
        fprintf(stderr, "    cbp %05x clut %08x %08x %08x %08x ... [32] %08x [128] %08x [255] %08x\n",
                BITS(R.ctx[ctx].tex0, 37, 14), clut_lookup(g_clut, 0, 0, 0, 0, 0), clut_lookup(g_clut, 1, 0, 0, 0, 0),
                clut_lookup(g_clut, 2, 0, 0, 0, 0), clut_lookup(g_clut, 3, 0, 0, 0, 0), clut_lookup(g_clut, 32, 0, 0, 0, 0),
                clut_lookup(g_clut, 128, 0, 0, 0, 0), clut_lookup(g_clut, 255, 0, 0, 0, 0));
    if (g_gs_debug > 1)
        for (int k = 0; k < (type == 3 ? 3 : type == 0 ? 1 : 2); k++)
            fprintf(stderr, "    v%d xy %.2f %.2f z %08x stq %g %g %g uv %.2f %.2f rgba %.0f %.0f %.0f %.0f\n", k,
                    v[k].x / 16.0, v[k].y / 16.0, v[k].z, v[k].s, v[k].t, v[k].q, v[k].u, v[k].v, v[k].r, v[k].g,
                    v[k].b, v[k].a);
    if (g_gs_study_hooks.draw) study_draw(&S, type, v);
    submit(&S, type, gouraud, v);
}

static void run_job(const Job *j) {
    const Setup *S = &j->S;
    const Vtx *v = j->v;
    uint64_t c0 = __builtin_ia32_rdtsc();
    switch (j->type) {
    case 0: {
        float tu, tv;
        if (!row_mine(S, (v[0].y + 8) >> 4)) break;
        tex_coords(S, v[0].s, v[0].t, v[0].q, v[0].u, v[0].v, &tu, &tv);
        pixel(S, (v[0].x + 8) >> 4, (v[0].y + 8) >> 4, v[0].z, v[0].r, v[0].g, v[0].b, v[0].a, tu, tv, v[0].f);
        break;
    }
    case 1: draw_line(S, &v[0], &v[1], j->gouraud); break;
    case 3: draw_triangle(S, &v[0], &v[1], &v[2], j->gouraud); break;
    case 6: draw_sprite(S, &v[0], &v[1]); break;
    default: break;
    }
    if (S->bands <= 1) {       /* statistics only when drawn on the calling thread */
        uint64_t dc = __builtin_ia32_rdtsc() - c0;
        g_gs_cyc[j->type == 6 ? 0 : j->type == 3 ? 1 : 3] += dc;
        if (g_gs_debug == -1)
            fprintf(stderr, "STAT type %d tme %d psm %02x bil %d tfx %d abe %d ate %d zte %d ztst %d date %d fge %d "
                    "fpsm %02x msk %08x kcyc %llu\n", j->type, S->tme, S->tpsm, S->bilinear, S->tfx, S->abe, S->ate,
                    S->zte, S->ztst, S->date, S->fge, S->fpsm, S->fbmsk, (unsigned long long)(dc / 1000));
    }
}

/* ---- worker threads -------------------------------------------------------------------
 * Primitives are queued; each worker draws every primitive but only the
 * 8-row bands it owns, so a pixel has a single writer and keeps primitive
 * order. The queue is drained (gs_flush) before anything else touches local
 * memory, and before a primitive reads memory drawn earlier in the queue or
 * writes it in another layout. */
#define JOB_RING 32768
#define MAX_WORKERS 16
static Job *g_jobs;

static volatile int64_t g_head;                     /* jobs published */
static volatile int64_t g_done[MAX_WORKERS][8];     /* jobs finished per worker (padded) */
static volatile LONG g_sleepers;
static volatile LONG g_pix_acc;

typedef struct Range { uint32_t lo, hi, bw; int kind; } Range;
static Range g_dirty[64];
static int g_ndirty;

/* blocks [lo, hi) that a w x h buffer can touch */
void gs_buf_range(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t w, uint32_t h, uint32_t *lo, uint32_t *hi) {
    int k = gs_layout_of(psm);
    uint32_t pw = 64, ph = 32;
    if (k == GL_16 || k == GL_16S || k == GL_16Z || k == GL_16SZ) ph = 64;
    else if (k == GL_8) { pw = 128; ph = 64; }
    else if (k == GL_4) { pw = 128; ph = 128; }
    uint32_t bwp = k >= GL_8 ? bw / 2 : bw;
    if (!bwp) bwp = 1;
    uint32_t px = (w + pw - 1) / pw, py = (h + ph - 1) / ph;
    if (px < bwp) px = bwp;
    if (!py) py = 1;
    *lo = bp;
    *hi = bp + px * py * 32;
}

/* texture ranges read by queued primitives since the last barrier: a later
 * write there must wait for them (write after read) */
static Range g_reads[64];
static int g_nreads;

static int read_conflict(uint32_t lo, uint32_t hi) {
    for (int i = 0; i < g_nreads; i++)
        if (lo < g_reads[i].hi && g_reads[i].lo < hi) return 1;
    return 0;
}

static void mark_read(uint32_t lo, uint32_t hi) {
    for (int i = 0; i < g_nreads; i++)
        if (lo >= g_reads[i].lo && hi <= g_reads[i].hi) return;
    if (g_nreads == 64) { g_nreads = 0; g_reads[0] = (Range){0, 0x7FFFFFFF, 0, 0}; g_nreads = 1; return; }
    g_reads[g_nreads++] = (Range){lo, hi, 0, 0};
}

static int vram_hazard(uint32_t lo, uint32_t hi) {
    for (int i = 0; i < g_ndirty; i++)
        if (lo < g_dirty[i].hi && g_dirty[i].lo < hi) return 1;
    return 0;
}

static int write_conflict(uint32_t lo, uint32_t hi, int kind, uint32_t bw) {
    for (int i = 0; i < g_ndirty; i++)
        if (lo < g_dirty[i].hi && g_dirty[i].lo < hi && (g_dirty[i].kind != kind || g_dirty[i].bw != bw)) return 1;
    return 0;
}

static void mark_dirty(uint32_t lo, uint32_t hi, int kind, uint32_t bw) {
    for (int i = 0; i < g_ndirty; i++)
        if (g_dirty[i].kind == kind && g_dirty[i].bw == bw && lo < g_dirty[i].hi && g_dirty[i].lo < hi) {
            if (lo < g_dirty[i].lo) g_dirty[i].lo = lo;
            if (hi > g_dirty[i].hi) g_dirty[i].hi = hi;
            return;
        }
    if (g_ndirty == 64) gs_flush();
    g_dirty[g_ndirty++] = (Range){lo, hi, bw, kind};
}

static int64_t min_done(void) {
    int64_t m = g_head;
    for (int w = 0; w < g_nworkers; w++) {
        int64_t d = __atomic_load_n(&g_done[w][0], __ATOMIC_ACQUIRE);
        if (d < m) m = d;
    }
    return m;
}

uint64_t g_gs_flush_cycles, g_gs_flushes;
void gs_flush(void) {
    TC_ON(TC_GFX);
    if (g_gs_backend == 1) { gs_gpu_to_cpu(); return; }     /* g_gs_vram up to date */
    if (g_nworkers > 0) {
        int64_t head = g_head;
        uint64_t c0 = __builtin_ia32_rdtsc();
        if (min_done() < head) {
            g_gs_flushes++;
            if (getenv("EP_FLUSH_SITES")) {
                static uintptr_t site[16]; static unsigned cnt[16];
                uintptr_t ra = (uintptr_t)__builtin_return_address(0) - (uintptr_t)GetModuleHandle(NULL) + 0x140000000u;
                int k = 0;
                while (k < 16 && site[k] && site[k] != ra) k++;
                if (k < 16) { site[k] = ra; cnt[k]++; }
                if (g_gs_flushes % 500 == 0)
                    for (k = 0; k < 16 && site[k]; k++) fprintf(stderr, "flush site %llx: %u\n", (unsigned long long)site[k], cnt[k]);
            }
        }
        for (int spins = 0; min_done() < head; spins++) {
            if (spins < 4000) __builtin_ia32_pause();
            else SwitchToThread();
        }
        g_gs_pixels += (uint32_t)InterlockedExchange(&g_pix_acc, 0);
        g_gs_flush_cycles += __builtin_ia32_rdtsc() - c0;
    }
    g_ndirty = 0;
    g_nreads = 0;
    g_clut_switches = 0;
    g_clut_used = 0;
}

/* CLUT loads run in queue order (submit_serial), so one table serves:
 * primitives before a load see the old entries, those after see the new */
static void clut_prepare_write(void) {}

static void nop_job(void *arg) { (void)arg; }

/* the workers finish everything queued so far before going on; the EE
 * thread does not wait */
static void queue_barrier(void) {
    submit_serial(nop_job, NULL);
    g_ndirty = 0;
    g_nreads = 0;
}

typedef struct Snapshot { uint32_t lo, hi; } Snapshot;
static uint32_t *g_shadow;
static void snapshot_do(void *arg) {
    Snapshot *sn = (Snapshot *)arg;
    if (sn->hi > GS_VRAM_WORDS / 64) memcpy(g_shadow, g_gs_vram, GS_VRAM_WORDS * 4);
    else memcpy(g_shadow + sn->lo * 64, g_gs_vram + sn->lo * 64, (size_t)(sn->hi - sn->lo) * 256);
    free(sn);
}

/* worker statistics (cycles), read and reset by gs_worker_stats */
static struct { uint64_t draw, barrier, pad[6]; } g_wstat[MAX_WORKERS];
static uint64_t g_wstat_serial, g_wstat_serialwork, g_wstat_kind[5], g_wstat_kindc[5];
void gs_worker_stats(char *out, size_t n) {
    uint64_t d = 0, b = 0;
    for (int w = 0; w < g_nworkers; w++) { d += g_wstat[w].draw; b += g_wstat[w].barrier; g_wstat[w].draw = g_wstat[w].barrier = 0; }
    int nw = g_nworkers > 0 ? g_nworkers : 1;
    snprintf(out, n, "per worker: drawing %.0f Mcycles, at barriers %.0f Mcycles; %llu serial jobs (%.0f Mcycles of work)",
             d / 1e6 / nw, b / 1e6 / nw, (unsigned long long)g_wstat_serial, g_wstat_serialwork / 1e6);
    g_wstat_serial = g_wstat_serialwork = 0;
    size_t l = strlen(out);
    static const char *nm[5] = {"clut", "upload", "snapshot", "barrier", "display"};
    for (int k = 0; k < 5; k++) {
        l += (size_t)snprintf(out + l, n - l, " | %s %llu (%.0f Mc)", nm[k], (unsigned long long)g_wstat_kind[k], g_wstat_kindc[k] / 1e6);
        g_wstat_kind[k] = g_wstat_kindc[k] = 0;
    }
}

static DWORD WINAPI worker_main(LPVOID arg) {
    tc_thread(TC_GSW, "GS worker");
    int id = (int)(intptr_t)arg;
    _mm_setcsr(_mm_getcsr() | 0x8040);      /* flush-to-zero + denormals-are-zero */
    t_wid = id;
    int64_t mine = 0;
    for (;;) {
        int64_t head = __atomic_load_n(&g_head, __ATOMIC_ACQUIRE);
        if (mine < head) {
            Job *jb = &g_jobs[mine % JOB_RING];
            uint64_t c0 = __rdtsc();
            if (jb->type == JOB_SERIAL) {
                if (id == 0) g_wstat_serial++;
                /* every worker gets here only after its earlier jobs; worker 0
                 * runs it once all have arrived, the others wait for it */
                InterlockedIncrement(&jb->arrived);
                if (id == 0) {
                    for (int sp = 0; jb->arrived < g_nworkers; sp++) { if (sp < 4000) __builtin_ia32_pause(); else SwitchToThread(); }
                    uint64_t c1 = __rdtsc();
                    jb->fn(jb->arg);
                    uint64_t dc = __rdtsc() - c1;
                    g_wstat_serialwork += dc;
                    int kind = jb->fn == (void (*)(void *))clut_do ? 0 : 0 ? 1
                             : jb->fn == (void (*)(void *))snapshot_do ? 2 : jb->fn == (void (*)(void *))nop_job ? 3 : 4;
                    g_wstat_kind[kind]++; g_wstat_kindc[kind] += dc;
                    InterlockedExchange(&jb->finished, 1);
                } else {
                    for (int sp = 0; !jb->finished; sp++) { if (sp < 4000) __builtin_ia32_pause(); else SwitchToThread(); }
                }
                g_wstat[id].barrier += __rdtsc() - c0;
            } else if (jb->type == JOB_EACH) {
                jb->fn(jb->arg);
                if (InterlockedIncrement(&jb->finished) == g_nworkers) free(jb->arg);
            } else if (jb->type == JOB_PARALLEL) {
                if (id == 0) { g_wstat_serial++; g_wstat_kind[1]++; }   /* uploads, the only parallel jobs */
                InterlockedIncrement(&jb->arrived);
                for (int sp = 0; jb->arrived < g_nworkers; sp++) { if (sp < 4000) __builtin_ia32_pause(); else SwitchToThread(); }
                jb->fnp(jb->arg, id, g_nworkers);
                LONG f = InterlockedIncrement(&jb->finished);
                if (f == g_nworkers) { free(jb->arg); InterlockedExchange(&jb->arrived, -1000); }
                for (int sp = 0; jb->finished < g_nworkers; sp++) { if (sp < 4000) __builtin_ia32_pause(); else SwitchToThread(); }
                g_wstat[id].barrier += __rdtsc() - c0;
            } else {
                run_job(jb);
                g_wstat[id].draw += __rdtsc() - c0;
            }
            mine++;
            __atomic_store_n(&g_done[id][0], mine, __ATOMIC_RELEASE);
            if (t_pixels) { InterlockedExchangeAdd(&g_pix_acc, (LONG)t_pixels); t_pixels = 0; }
            continue;
        }
        int spins = 0;
        while (__atomic_load_n(&g_head, __ATOMIC_ACQUIRE) == head && spins < 20000) { __builtin_ia32_pause(); spins++; }
        if (__atomic_load_n(&g_head, __ATOMIC_ACQUIRE) != head) continue;
        InterlockedIncrement(&g_sleepers);
        if (__atomic_load_n(&g_head, __ATOMIC_SEQ_CST) == head) {
            int64_t seen = head;
            WaitOnAddress((volatile void *)&g_head, &seen, sizeof seen, 50);
        }
        InterlockedDecrement(&g_sleepers);
    }
    return 0;
}

static void workers_start(void) {
    const char *e = getenv("EP_GS_THREADS");
    /* the processors this program may use (EP_CPU_MASK, or a player's affinity setting) */
    DWORD_PTR pm = 0, sm = 0;
    int procs = GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm) ? __builtin_popcountll((unsigned long long)pm) : 0;
    if (procs <= 0) { SYSTEM_INFO si; GetSystemInfo(&si); procs = (int)si.dwNumberOfProcessors; }
    int n = e ? atoi(e) : procs - 2;
    if (n > 8 && !e) n = 8;
    if (n > MAX_WORKERS) n = MAX_WORKERS;
    if (n < 2) n = 0;
    g_nworkers = n;
    if (!n) return;
    g_jobs = (Job *)calloc(JOB_RING, sizeof(Job));
    for (int i = 0; i < n; i++) CreateThread(NULL, 0, worker_main, (LPVOID)(intptr_t)i, 0, NULL);
    gs_logf("%d worker threads", n);
}

static void submit(const Setup *S0, int type, int gouraud, const Vtx *v) {
    if (g_gs_backend) {
        fb_count(S0->fbp);
        gs_gpu_prim(S0, type, gouraud, v);
        if (g_gs_backend == 1) return;
    }
    if (g_nworkers < 0) workers_start();
    Job j;
    j.S = *S0;
    j.type = type;
    j.gouraud = gouraud;
    memcpy(j.v, v, sizeof j.v);
    if (g_nworkers == 0) {
        j.S.bands = 1;
        run_job(&j);
        g_gs_pixels += t_pixels; t_pixels = 0;
        return;
    }
    const Setup *S = &j.S;
    /* what this primitive reads and writes */
    uint32_t flo, fhi, zlo = 0, zhi = 0, tlo = 0, thi = 0;
    uint32_t h = (uint32_t)S->scay1 + 1, w = (uint32_t)S->scax1 + 1;
    gs_buf_range(S->fbp, S->fbw, S->fpsm, w, h, &flo, &fhi);
    int zw = S->zte && !S->zmsk;
    if (zw) gs_buf_range(S->zbp, S->fbw, S->zpsm, w, h, &zlo, &zhi);
    if (S->tme) gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &tlo, &thi);
    int self = (S->tme && ((tlo < fhi && flo < thi) || (zw && tlo < zhi && zlo < thi))) ||
               (zw && zlo < fhi && flo < zhi) || T.active;
    if (g_gs_debug == -2)
        fprintf(stderr, "SUBMIT self %d tme %d tex %05x-%05x fb %05x-%05x psm %02x z %05x-%05x hz %d wc %d %d T %d\n", self,
                S->tme, tlo, thi, flo, fhi, S->fpsm, zlo, zhi, S->tme && vram_hazard(tlo, thi),
                write_conflict(flo, fhi, gs_layout_of(S->fpsm), S->fbw),
                zw && write_conflict(zlo, zhi, gs_layout_of(S->zpsm), S->fbw), T.active);
    if (T.active) {
        /* a transfer is in progress: draw it here, alone */
        gs_flush();
        j.S.bands = 1;
        run_job(&j);
        g_gs_pixels += t_pixels; t_pixels = 0;
        return;
    }
    if (self && S->tme) {
        /* reads what it writes (feedback effects): give it a snapshot of the
         * texture as it was before the primitive, as the texture cache would */
        if (!g_shadow) g_shadow = (uint32_t *)malloc(GS_VRAM_WORDS * 4);
        /* taken in queue order, after everything before (including the
         * previous primitive that read the snapshot) */
        Snapshot *sn = (Snapshot *)malloc(sizeof *sn);
        sn->lo = tlo; sn->hi = thi;
        submit_serial(snapshot_do, sn);
        g_ndirty = 0;
        j.S.tx.mem = g_shadow;
    } else if (self) {
        gs_flush();     /* frame and depth overlap: still one writer per row */
    }
    int fk = gs_layout_of(S->fpsm), zk = zw ? gs_layout_of(S->zpsm) : 0;
    if ((S->tme && vram_hazard(tlo, thi)) || write_conflict(flo, fhi, fk, S->fbw) ||
        (zw && write_conflict(zlo, zhi, zk, S->fbw)) || read_conflict(flo, fhi) ||
        (zw && read_conflict(zlo, zhi)))
        queue_barrier();
    if (S->tme && j.S.tx.mem == g_gs_vram) mark_read(tlo, thi);
    mark_dirty(flo, fhi, fk, S->fbw);
    if (zw) mark_dirty(zlo, zhi, zk, S->fbw);
    if (S->tme) g_clut_used = 1;
    j.S.bands = g_nworkers;
    j.fn = NULL; j.arg = NULL; j.arrived = j.finished = 0;
    enqueue(&j);
}

static void enqueue(const Job *j) {
    while (g_head - min_done() >= JOB_RING) __builtin_ia32_pause();
    g_jobs[g_head % JOB_RING] = *j;
    __atomic_store_n(&g_head, g_head + 1, __ATOMIC_SEQ_CST);
    if (g_sleepers) WakeByAddressAll((void *)&g_head);
}

static void submit_each(void (*fn)(void *), void *arg) {
    if (g_nworkers < 0) workers_start();
    if (g_nworkers == 0) { fn(arg); free(arg); return; }
    static Job j;
    j.type = JOB_EACH;
    j.fn = fn; j.fnp = NULL; j.arg = arg;
    j.arrived = j.finished = 0;
    enqueue(&j);
}

static void submit_parallel(void (*fn)(void *, int, int), void *arg) {
    if (g_nworkers < 0) workers_start();
    if (g_nworkers == 0) { fn(arg, 0, 1); free(arg); return; }
    static Job j;
    j.type = JOB_PARALLEL;
    j.fn = NULL; j.fnp = fn; j.arg = arg;
    j.arrived = j.finished = 0;
    enqueue(&j);
    g_ndirty = 0;           /* also a barrier */
    g_nreads = 0;
}

static void submit_serial(void (*fn)(void *), void *arg) {
    if (g_nworkers < 0) workers_start();
    if (g_nworkers == 0) { fn(arg); return; }
    static Job j;           /* only fn/arg matter; the Setup stays unused */
    j.type = JOB_SERIAL;
    j.fn = fn; j.arg = arg;
    j.arrived = j.finished = 0;
    enqueue(&j);
    g_ndirty = 0;           /* a serial job is also a barrier */
    g_nreads = 0;
}

/* ---- display ----------------------------------------------------------------------- */
typedef struct DispReq { uint32_t fbp, fbw, psm, dbx, dby; int w, h; } DispReq;

/* which buffer the display circuits show and its size; 0 when off */
static int disp_params(DispReq *d) {
    uint64_t pmode = g_gs_priv_regs.pmode;
    int circuit = (pmode & 1) ? 1 : (pmode & 2) ? 2 : 0;
    if (!circuit) return 0;
    uint64_t fb = circuit == 1 ? g_gs_priv_regs.dispfb1 : g_gs_priv_regs.dispfb2;
    uint64_t dp = circuit == 1 ? g_gs_priv_regs.display1 : g_gs_priv_regs.display2;
    d->fbp = BITS(fb, 0, 9) * 32; d->fbw = BITS(fb, 9, 6); d->psm = BITS(fb, 15, 5);
    d->dbx = BITS(fb, 32, 11); d->dby = BITS(fb, 43, 11);
    uint32_t magh = BITS(dp, 23, 4) + 1, magv = BITS(dp, 27, 2) + 1;
    d->w = (int)((BITS(dp, 32, 12) + 1) / magh); d->h = (int)((BITS(dp, 44, 11) + 1) / magv);
    return d->w > 0 && d->h > 0 && d->w <= 2048 && d->h <= 2048;
}

static void disp_read(const DispReq *d, uint32_t *buf) {
    GsSurf src;
    gs_surf_init(&src, d->psm, d->fbp, d->fbw);
    for (int y = 0; y < d->h; y++)
        for (int x = 0; x < d->w; x++) {
            uint32_t c = gs_surf_read(&src, d->dbx + (uint32_t)x, d->dby + (uint32_t)y);
            if (d->psm == PSMCT16 || d->psm == PSMCT16S)
                c = ((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19) | 0xFF000000u;
            else
                c |= 0xFF000000u;
            buf[y * d->w + x] = c;
        }
}

int gs_display(uint32_t **pixels, int *width, int *height) {
    TC_ON(TC_GFX);
    static uint32_t *buf;
    static int cap;
    DispReq d;
    if (!disp_params(&d)) return 0;
    if (g_gs_backend == 1) {
        gs_gpu_display(d.fbp, d.fbw, d.psm, d.dbx, d.dby, d.w, d.h, 0);
        return gs_gpu_display_read(pixels, width, height);
    }
    gs_flush();
    if (d.w * d.h > cap) { cap = d.w * d.h; buf = (uint32_t *)realloc(buf, (size_t)cap * 4); }
    disp_read(&d, buf);
    *pixels = buf; *width = d.w; *height = d.h;
    return 1;
}

/* ---- asynchronous display: the picture is captured in queue order where the
 * vblank happened, so the EE never waits for the GS to show a frame ---- */
static CRITICAL_SECTION g_disp_lock;
static uint32_t *g_disp_img[2];
static int g_disp_cap[2], g_disp_w, g_disp_h, g_disp_front = -1;
static uint32_t g_disp_pic[2], g_pic_next, g_gpu_pic;     /* gs_picture_id */

volatile LONG g_gs_new_frames_shown;     /* captures of a different buffer than the previous one */
static void disp_capture(void *arg) {
    DispReq *d = (DispReq *)arg;
    static uint32_t last_fbp = 0xFFFFFFFFu;
    if (d->fbp != last_fbp) { last_fbp = d->fbp; InterlockedIncrement(&g_gs_new_frames_shown); }
    int back = g_disp_front == 0 ? 1 : 0;      /* only this job writes 'back' */
    if (d->w * d->h > g_disp_cap[back]) {
        g_disp_cap[back] = d->w * d->h;
        g_disp_img[back] = (uint32_t *)realloc(g_disp_img[back], (size_t)g_disp_cap[back] * 4);
    }
    disp_read(d, g_disp_img[back]);
    InterlockedDecrement(&g_disp_pending);
    EnterCriticalSection(&g_disp_lock);
    g_disp_pic[back] = ++g_pic_next;
    g_disp_front = back; g_disp_w = d->w; g_disp_h = d->h;
    LeaveCriticalSection(&g_disp_lock);
    free(d);
}

/* Frame skipping. The GS is behind when the capture asked for earlier has
 * not been reached yet. Double-buffered games: decided per game frame at
 * each display-buffer flip (skip the frame about to be drawn; show a flipped
 * in buffer only if it was drawn completely). Without flips (static or
 * single-buffered screens): decided per vblank, showing a picture only after
 * two complete intervals. The game itself is never held up. */
/* the [Video] frame_skip setting (EP_NO_FRAMESKIP still forces it off) */
void gs_set_frame_skip(int on) { g_noskip = !on || getenv("EP_NO_FRAMESKIP") != NULL; }

void gs_frame_flip(void) {
    TC_ON(TC_GFX);
    if (g_noskip < 0) g_noskip = getenv("EP_NO_FRAMESKIP") != NULL;
    g_flip_ok = !g_frame_skipped;
    g_frame_skipped = 0;
    g_flip_new = 1;
    g_vblanks_since_flip = 0;
    g_skip_now = !g_noskip && g_nworkers > 0 && g_disp_pending > 0;
}

/* primitives drawn into each frame buffer since it was last shown */
static struct { uint32_t fbp, n; } g_fbn[8];
static void fb_count(uint32_t fbp) {
    for (int k = 0; k < 8; k++) if (g_fbn[k].fbp == fbp && g_fbn[k].n) { g_fbn[k].n++; return; }
    for (int k = 0; k < 8; k++) if (!g_fbn[k].n) { g_fbn[k].fbp = fbp; g_fbn[k].n = 1; return; }
}
static uint32_t fb_take(uint32_t fbp) {
    for (int k = 0; k < 8; k++)
        if (g_fbn[k].fbp == fbp && g_fbn[k].n) { uint32_t n = g_fbn[k].n; g_fbn[k].n = 0; return n; }
    return 0;
}

/* EP_GS_GPU_CHECK: the software picture against the GPU's, every displayed frame */
static void gpu_check(const DispReq *d) {
    static uint32_t *sw;
    static int cap, frame, saved;
    static uint64_t frames_bad, frames;
    if (d->w * d->h > cap) { cap = d->w * d->h; sw = (uint32_t *)realloc(sw, (size_t)cap * 4); }
    disp_read(d, sw);
    gs_gpu_display(d->fbp, d->fbw, d->psm, d->dbx, d->dby, d->w, d->h, 0);
    uint32_t *gp; int w, h;
    if (!gs_gpu_display_read(&gp, &w, &h) || w != d->w || h != d->h) return;
    uint32_t bad = 0, maxd = 0;
    for (int k = 0; k < w * h; k++) {
        uint32_t a = sw[k] & 0xFFFFFF, b = gp[k] & 0xFFFFFF;
        if (a == b) continue;
        bad++;
        for (int c = 0; c < 24; c += 8) {
            int dd = (int)((a >> c) & 255) - (int)((b >> c) & 255);
            if (dd < 0) dd = -dd;
            if ((uint32_t)dd > maxd) maxd = (uint32_t)dd;
        }
    }
    frames++;
    if (bad) frames_bad++;
    if (bad && saved < 8 && bad * 1000u > (uint32_t)(w * h)) {     /* more than 0.1 %: keep both pictures */
        char name[64];
        snprintf(name, sizeof name, "gpucheck_%d_sw.png", saved); write_png(name, sw, w, h);
        for (int k = 0; k < w * h; k++) gp[k] |= 0xFF000000u;
        snprintf(name, sizeof name, "gpucheck_%d_gpu.png", saved); write_png(name, gp, w, h);
        saved++;
    }
    if (bad || frame % 60 == 0)
        gs_logf("gpu check frame %d: %u of %d pixels differ (max %u per channel); %llu of %llu frames differ",
                frame, bad, w * h, maxd, (unsigned long long)frames_bad, (unsigned long long)frames);
    frame++;
}

/* GPU display, once per vblank. A frame the game drew while running late
 * (it then skips its scene and flips a black buffer, see docs/GPU_RENDERER.md)
 * is recognised by far fewer primitives than the frame before; if it is also
 * black, the previous picture stays up for up to four vblanks. */
static void gpu_display_request(void) {
    DispReq d;
    if (!disp_params(&d)) { gs_gpu_submit(); return; }
    static uint32_t last_fbp = 0xFFFFFFFFu, last_drawn;
    static int hold;
    static int diag = -1, keep = -1;
    if (diag < 0) diag = getenv("EP_DISP_DIAG") != NULL;
    if (keep < 0) keep = getenv("EP_KEEP_BLACK") == NULL;     /* EP_KEEP_BLACK=1: show them */
    if (d.fbp != last_fbp) {
        /* a new buffer is shown */
        last_fbp = d.fbp;
        InterlockedIncrement(&g_gs_new_frames_shown);
        uint32_t drawn = fb_take(d.fbp);
        int suspect = keep && last_drawn >= 16 && drawn * 10 < last_drawn * 6;
        int shown = gs_gpu_display(d.fbp, d.fbw, d.psm, d.dbx, d.dby, d.w, d.h, suspect && hold < 4);
        if (diag) fprintf(stderr, "disp fbp %05x: %u prims (before %u)%s\n", d.fbp, drawn, last_drawn,
                          suspect ? (shown ? ", few but lit" : ", black: previous picture kept") : "");
        if (shown) { hold = 0; last_drawn = drawn; g_gpu_pic = ++g_pic_next; }
        else hold++;
    } else if (hold > 0 && hold < 4) {
        hold++;                         /* still holding the previous picture */
    } else {
        if (gs_gpu_display(d.fbp, d.fbw, d.psm, d.dbx, d.dby, d.w, d.h, 0)) g_gpu_pic = ++g_pic_next;
        hold = 0;
    }
    gs_gpu_submit();
}

void gs_display_request(void) {
    TC_ON(TC_GFX);
    if (g_gs_backend == 1) { gpu_display_request(); return; }
    if (g_gs_backend == 2) {
        DispReq d;
        if (disp_params(&d)) gpu_check(&d);
    }
    if (g_noskip < 0) g_noskip = getenv("EP_NO_FRAMESKIP") != NULL;
    g_skipped_prev2 = g_skipped_prev;
    g_skipped_prev = g_skipped_cur;
    g_skipped_cur = 0;
    int want;
    if (++g_vblanks_since_flip <= 3) {
        /* flipping: one capture per flip, of a completely drawn frame */
        want = g_flip_new && g_flip_ok;
        g_flip_new = 0;
    } else {
        g_skip_now = !g_noskip && g_nworkers > 0 && g_disp_pending > 0;
        want = !g_skipped_prev && !g_skipped_prev2;
    }
    if (!want) return;
    DispReq *d = (DispReq *)malloc(sizeof *d);
    if (!disp_params(d)) { free(d); return; }
    InterlockedIncrement(&g_disp_pending);
    submit_serial(disp_capture, d);
}

static void disp_lock_init(void) {
    static int init;
    if (!init) { init = 1; InitializeCriticalSection(&g_disp_lock); }
}

int gs_display_lock(uint32_t **pixels, int *width, int *height) {
    if (g_gs_backend == 1) return gs_gpu_display_read(pixels, width, height);
    EnterCriticalSection(&g_disp_lock);
    if (g_disp_front < 0) { LeaveCriticalSection(&g_disp_lock); return 0; }
    *pixels = g_disp_img[g_disp_front]; *width = g_disp_w; *height = g_disp_h;
    return 1;
}

uint32_t gs_picture_id(void) {
    if (g_gs_backend == 1) return g_gpu_pic;
    return g_disp_front < 0 ? 0 : g_disp_pic[g_disp_front];
}

void gs_display_unlock(void) { if (g_gs_backend != 1) LeaveCriticalSection(&g_disp_lock); }

/* ---- PCSX2 GS dump state (version 9) ----------------------------------------------- */
/* writes the GS state as a PCSX2 version-9 state block (what
 * gs_load_pcsx2_state reads; VRAM at byte 425); returns its size. Call
 * gs_flush first (the GPU GS keeps VRAM on the GPU). */
uint32_t gs_save_pcsx2_state(FILE *f) {
    TC_ON(TC_GFX);
    uint8_t *d = (uint8_t *)calloc(1, 441 + GS_VRAM_WORDS * 4);
    uint32_t ver = 9;
    memcpy(d, &ver, 4);
    uint8_t *p = d + 4;
#define WR(src) do { memcpy(p, &(src), 8); p += 8; } while (0)
    uint64_t zero = 0;
    WR(R.prim); WR(R.prmodecont); WR(R.texclut); WR(R.scanmsk); WR(R.texa); WR(R.fogcol); WR(R.dimx);
    WR(R.dthe); WR(R.colclamp); WR(R.pabe); WR(R.bitbltbuf); WR(R.trxdir); WR(R.trxpos); WR(R.trxreg);
    WR(zero);
    for (int i = 0; i < 2; i++) {
        Ctx *c = &R.ctx[i];
        WR(c->xyoffset); WR(c->tex0); WR(c->tex1); WR(c->clamp); WR(c->miptbp1); WR(c->miptbp2);
        WR(c->scissor); WR(c->alpha); WR(c->test); WR(c->fba); WR(c->frame); WR(c->zbuf);
    }
    WR(R.rgbaq); WR(R.st); WR(R.uv); WR(R.fog); WR(R.xyz);
#undef WR
    memcpy(d + 425, g_gs_vram, GS_VRAM_WORDS * 4);
    uint32_t size = 441 + GS_VRAM_WORDS * 4;
    fwrite(d, 1, size, f);
    free(d);
    return size;
}

int gs_load_pcsx2_state(const uint8_t *d, uint32_t size) {
    if (size < 441 + GS_VRAM_WORDS * 4) return 0;
    uint32_t ver; memcpy(&ver, d, 4);
    if (ver != 9) return 0;
    gs_reset();
    const uint8_t *p = d + 4;
#define RD(dst) do { memcpy(&(dst), p, 8); p += 8; } while (0)
    uint64_t dummy;
    RD(R.prim); RD(R.prmodecont); RD(R.texclut); RD(R.scanmsk); RD(R.texa); RD(R.fogcol); RD(R.dimx);
    RD(R.dthe); RD(R.colclamp); RD(R.pabe); RD(R.bitbltbuf); RD(R.trxdir); RD(R.trxpos); RD(R.trxreg);
    RD(dummy);
    for (int i = 0; i < 2; i++) {
        Ctx *c = &R.ctx[i];
        RD(c->xyoffset); RD(c->tex0); RD(c->tex1); RD(c->clamp); RD(c->miptbp1); RD(c->miptbp2);
        RD(c->scissor); RD(c->alpha); RD(c->test); RD(c->fba); RD(c->frame); RD(c->zbuf);
    }
    RD(R.rgbaq); RD(R.st); RD(R.uv); RD(R.fog); RD(R.xyz);
#undef RD
    R.prmode = R.prim;
    /* VRAM follows the registers and the transfer state */
    uint32_t vram_off = getenv("GS_VRAM_OFF") ? (uint32_t)atoi(getenv("GS_VRAM_OFF")) : 425;
    memcpy(g_gs_vram, d + vram_off, GS_VRAM_WORDS * 4);
    font_hi_vram_loaded();
    prompt_hi_vram_loaded();
    pack_hi_vram_loaded();
    if (g_gs_backend) gs_gpu_from_cpu();
    return 1;
}
