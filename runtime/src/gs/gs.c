/* The GS: register file, local-memory transfers, CLUT, vertex queue and a
 * software rasterizer implementing the GS pixel pipeline (texture, texture
 * function, fog, alpha/destination-alpha/depth tests, blending, masks). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"

GsPriv g_gs_priv_regs;
void (*gs_event_hook)(int event);
uint32_t g_gs_prims, g_gs_pixels;
int g_gs_debug;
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

static uint16_t g_clut[512];

/* ---- vertex queue ------------------------------------------------------------ */
typedef struct Vtx {
    int32_t x, y;       /* 12.4, window coordinates (offset applied) */
    uint32_t z;
    float r, g, b, a;
    float s, t, q;      /* STQ */
    float u, v;         /* UV in texels (FST) */
    float f;
} Vtx;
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

void gs_reset(void) {
    memset(&R, 0, sizeof R);
    R.q = 1.0f;
    R.prmodecont = 1;
    g_nvq = 0;
}

/* ---- CLUT ---------------------------------------------------------------------- */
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
    uint32_t n = t8 ? 256 : 16;
    uint32_t cpsm_full = cpsm == 0 ? PSMCT32 : cpsm == 2 ? PSMCT16 : PSMCT16S;
    if (g_gs_debug)
        fprintf(stderr, "clut load: psm %02x cbp %05x cpsm %u csm %u csa %u cld %u (%u entries)\n", psm, cbp, cpsm,
                csm, csa, cld, n);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t x, y;
        if (csm == 0) {
            if (t8) {
                uint32_t p = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
                x = p & 15; y = p >> 4;
            } else {
                x = i & 7; y = i >> 3;
            }
            uint32_t c = gs_read_pixel(cpsm_full, cbp, 1, x, y);
            if (cpsm_full == PSMCT32) {
                uint32_t k = t8 ? i : ((csa & 15) * 16 + i);
                g_clut[k & 255] = (uint16_t)c;
                g_clut[256 + (k & 255)] = (uint16_t)(c >> 16);
            } else {
                uint32_t k = t8 ? i : (csa * 16 + i);
                g_clut[k & 511] = (uint16_t)c;
            }
        } else {
            /* CSM2: a line of a 16-bit image at TEXCLUT's offset */
            uint32_t cbw = BITS(R.texclut, 0, 6), cou = BITS(R.texclut, 6, 6) * 16, cov = BITS(R.texclut, 12, 10);
            uint32_t c = gs_read_pixel(cpsm_full, cbp, cbw, cou + i, cov);
            g_clut[i & 511] = (uint16_t)c;
        }
    }
}

static inline uint32_t expand16(uint32_t c, uint64_t texa) {
    uint32_t r = (c & 31) << 3, g = ((c >> 5) & 31) << 3, b = ((c >> 10) & 31) << 3;
    uint32_t aem = BITS(texa, 15, 1), ta0 = BITS(texa, 0, 8), ta1 = BITS(texa, 32, 8);
    uint32_t a = (c & 0x8000) ? ta1 : (aem && !(c & 0x7FFF) ? 0 : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

static inline uint32_t clut_lookup(uint32_t idx, uint32_t cpsm, uint32_t csa, int t4, uint64_t texa) {
    if (cpsm == 0) {
        uint32_t k = t4 ? ((csa & 15) * 16 + idx) & 255 : idx & 255;
        return g_clut[k] | ((uint32_t)g_clut[256 + k] << 16);
    }
    uint32_t k = t4 ? (csa * 16 + idx) & 511 : idx & 255;
    return expand16(g_clut[k], texa);
}

/* ---- transfers ------------------------------------------------------------------ */
static struct {
    int active;
    uint32_t x, y, w, h, sx, sy;
    uint32_t bp, bw, psm;
    uint8_t carry[8];
    int ncarry;
} T;

static void trx_put(uint32_t v) {
    if (!T.active) return;
    gs_write_pixel(T.psm, T.bp, T.bw, T.sx + T.x, T.sy + T.y, v);
    if (++T.x >= T.w) {
        T.x = 0;
        if (++T.y >= T.h) T.active = 0;
    }
}

void gs_hwreg(uint64_t data) {
    if (!T.active) return;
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
}

static void trx_start(void) {
    uint32_t dir = BITS(R.trxdir, 0, 2);
    uint64_t b = R.bitbltbuf, p = R.trxpos, r = R.trxreg;
    uint32_t w = BITS(r, 0, 12), h = BITS(r, 32, 12);
    if (g_gs_debug)
        fprintf(stderr, "transfer dir %u: %ux%u to dbp %05x dbw %u dpsm %02x at %u,%u (from sbp %05x)\n", dir, w, h,
                BITS(b, 32, 14), BITS(b, 48, 6), BITS(b, 56, 6), BITS(p, 32, 11), BITS(p, 48, 11), BITS(b, 0, 14));
    if (dir == 0) {
        T.active = w && h;
        T.x = T.y = 0;
        T.w = w; T.h = h;
        T.sx = BITS(p, 32, 11); T.sy = BITS(p, 48, 11);
        T.bp = BITS(b, 32, 14); T.bw = BITS(b, 48, 6); T.psm = BITS(b, 56, 6);
        T.ncarry = 0;
    } else if (dir == 2) {
        uint32_t sbp = BITS(b, 0, 14), sbw = BITS(b, 16, 6), spsm = BITS(b, 24, 6);
        uint32_t dbp = BITS(b, 32, 14), dbw = BITS(b, 48, 6), dpsm = BITS(b, 56, 6);
        uint32_t ssx = BITS(p, 0, 11), ssy = BITS(p, 16, 11), dsx = BITS(p, 32, 11), dsy = BITS(p, 48, 11);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                gs_write_pixel(dpsm, dbp, dbw, dsx + x, dsy + y, gs_read_pixel(spsm, sbp, sbw, ssx + x, ssy + y));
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
    case GS_SIGNAL: if (gs_event_hook) gs_event_hook(0); break;
    case GS_FINISH: if (gs_event_hook) gs_event_hook(1); break;
    case GS_LABEL: if (gs_event_hook) gs_event_hook(2); break;
    default: break;
    }
}

/* ---- the pixel pipeline ---------------------------------------------------------------- */
typedef struct Setup {
    /* frame and depth */
    uint32_t fbp, fbw, fpsm, fbmsk, zbp, zpsm, zmsk;
    int32_t scax0, scax1, scay0, scay1;
    /* tests */
    int ate, atst, aref, afail, date, datm, zte, ztst;
    /* blending */
    int abe, ba, bb, bc, bd, fix, pabe, fba, colclamp;
    /* texture */
    int tme, fst, tfx, tcc, bilinear;
    uint32_t tbp, tbw, tpsm, tw, th, cpsm, csa;
    int wms, wmt;
    int32_t minu, maxu, minv, maxv;
    uint64_t texa;
    /* fog */
    int fge;
    uint32_t fogr, fogg, fogb;
} Setup;

static inline int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

static uint32_t tex_fetch(const Setup *S, int32_t u, int32_t v) {
    /* wrap modes */
    int32_t tw = (int32_t)S->tw, th = (int32_t)S->th;
    switch (S->wms) {
    case 0: u &= tw - 1; break;
    case 1: u = u < 0 ? 0 : u >= tw ? tw - 1 : u; break;
    case 2: u = u < S->minu ? S->minu : u > S->maxu ? S->maxu : u; break;
    case 3: u = (u & S->minu) | S->maxu; break;
    }
    switch (S->wmt) {
    case 0: v &= th - 1; break;
    case 1: v = v < 0 ? 0 : v >= th ? th - 1 : v; break;
    case 2: v = v < S->minv ? S->minv : v > S->maxv ? S->maxv : v; break;
    case 3: v = (v & S->minv) | S->maxv; break;
    }
    uint32_t c = gs_read_pixel(S->tpsm, S->tbp, S->tbw, (uint32_t)u, (uint32_t)v);
    switch (S->tpsm) {
    case PSMCT32: return c;
    case PSMCT24: {
        uint32_t aem = BITS(S->texa, 15, 1), ta0 = BITS(S->texa, 0, 8);
        uint32_t a = aem && !(c & 0xFFFFFF) ? 0 : ta0;
        return (c & 0xFFFFFF) | (a << 24);
    }
    case PSMCT16: case PSMCT16S: return expand16(c, S->texa);
    case PSMT8: return clut_lookup(c, S->cpsm, S->csa, 0, S->texa);
    case PSMT8H: return clut_lookup(c >> 24, S->cpsm, S->csa, 0, S->texa);
    case PSMT4: return clut_lookup(c, S->cpsm, S->csa, 1, S->texa);
    case PSMT4HL: return clut_lookup((c >> 24) & 15, S->cpsm, S->csa, 1, S->texa);
    case PSMT4HH: return clut_lookup(c >> 28, S->cpsm, S->csa, 1, S->texa);
    default: return c;
    }
}

/* texture coordinates in texels (float) -> RGBA */
static uint32_t tex_sample(const Setup *S, float fu, float fv) {
    if (!S->bilinear) return tex_fetch(S, (int32_t)floorf(fu), (int32_t)floorf(fv));
    fu -= 0.5f; fv -= 0.5f;
    float bu = floorf(fu), bv = floorf(fv);
    int32_t u0 = (int32_t)bu, v0 = (int32_t)bv;
    float wu = fu - bu, wv = fv - bv;
    uint32_t c00 = tex_fetch(S, u0, v0), c10 = tex_fetch(S, u0 + 1, v0);
    uint32_t c01 = tex_fetch(S, u0, v0 + 1), c11 = tex_fetch(S, u0 + 1, v0 + 1);
    uint32_t out = 0;
    for (int k = 0; k < 32; k += 8) {
        float a = (float)((c00 >> k) & 255) * (1 - wu) + (float)((c10 >> k) & 255) * wu;
        float b = (float)((c01 >> k) & 255) * (1 - wu) + (float)((c11 >> k) & 255) * wu;
        out |= (uint32_t)(a * (1 - wv) + b * wv + 0.5f) << k;
    }
    return out;
}

static inline uint32_t fb_read(const Setup *S, int x, int y) {
    uint32_t c = gs_read_pixel(S->fpsm, S->fbp, S->fbw, (uint32_t)x, (uint32_t)y);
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
        if (bit != S->datm) return;
    }
    /* depth test */
    if (S->zte) {
        uint32_t zmax = S->zpsm == PSMZ32 ? 0xFFFFFFFFu : S->zpsm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
        if (z > zmax) z = zmax;
        if (S->ztst != 1) {
            if (S->ztst == 0) return;
            uint32_t cur = gs_read_pixel(S->zpsm, S->zbp, S->fbw, (uint32_t)x, (uint32_t)y);
            if (S->zpsm == PSMZ24) cur &= 0xFFFFFF;
            if (probe)
                fprintf(stderr, "probe %d,%d prim %u: z %08x vs %08x (zbp %05x psm %02x) test %d -> %s\n", x, y,
                        g_gs_prims, z, cur, S->zbp, S->zpsm, S->ztst,
                        (S->ztst == 2 ? z < cur : z <= cur) ? "fail" : "pass");
            if (S->ztst == 2 ? z < cur : z <= cur) return;
        }
    }
    g_gs_pixels++;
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
        case PSMCT32: case PSMZ32: gs_write_pixel(S->fpsm, S->fbp, S->fbw, (uint32_t)x, (uint32_t)y, col); break;
        case PSMCT24: case PSMZ24: gs_write_pixel(S->fpsm, S->fbp, S->fbw, (uint32_t)x, (uint32_t)y, col & 0xFFFFFF); break;
        default: {
            uint32_t c16 = ((col >> 3) & 31) | (((col >> 11) & 31) << 5) | (((col >> 19) & 31) << 10) | ((col >> 31) << 15);
            gs_write_pixel(S->fpsm, S->fbp, S->fbw, (uint32_t)x, (uint32_t)y, c16);
            break;
        }
        }
    }
    if (S->zte && write_z) gs_write_pixel(S->zpsm, S->zbp, S->fbw, (uint32_t)x, (uint32_t)y, z);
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
    }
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
    float dx = (float)(x1 - x0), dy = (float)(y1 - y0);
    for (int y = py0; y < py1; y++) {
        float fy = dy > 0 ? ((float)(y * 16 - y0)) / dy : 0;
        float tv = v0t + (v1t - v0t) * fy;
        for (int x = px0; x < px1; x++) {
            float fx = dx > 0 ? ((float)(x * 16 - x0)) / dx : 0;
            float tu = u0 + (u1 - u0) * fx;
            pixel(S, x, y, v1->z, v1->r, v1->g, v1->b, v1->a, tu, tv, v1->f);
        }
    }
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
    double inv = 1.0 / (double)area;
    int zconst = v0->z == v1->z && v1->z == v2->z;
    for (int32_t y = miny; y <= maxy; y++) {
        int64_t py = (int64_t)y * 16;
        for (int32_t x = minx; x <= maxx; x++) {
            int64_t px = (int64_t)x * 16;
            /* edge functions; top-left rule: include edges on the top/left */
            int64_t w0 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
            int64_t w1 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
            int64_t w2 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            if (w0 == 0 && !((y2 - y1) < 0 || ((y2 - y1) == 0 && (x2 - x1) > 0))) continue;
            if (w1 == 0 && !((y0 - y2) < 0 || ((y0 - y2) == 0 && (x0 - x2) > 0))) continue;
            if (w2 == 0 && !((y1 - y0) < 0 || ((y1 - y0) == 0 && (x1 - x0) > 0))) continue;
            double b0 = w0 * inv, b1 = w1 * inv, b2 = w2 * inv;
            float r, g, b, a;
            if (gouraud) {
                r = (float)(v0->r * b0 + v1->r * b1 + v2->r * b2);
                g = (float)(v0->g * b0 + v1->g * b1 + v2->g * b2);
                b = (float)(v0->b * b0 + v1->b * b1 + v2->b * b2);
                a = (float)(v0->a * b0 + v1->a * b1 + v2->a * b2);
            } else {
                r = flat->r; g = flat->g; b = flat->b; a = flat->a;
            }
            /* depth: exact when constant (2D layers rely on equality), else rounded */
            uint32_t z;
            if (zconst) {
                z = v0->z;
            } else {
                double zf = (double)v0->z * b0 + (double)v1->z * b1 + (double)v2->z * b2 + 0.5;
                z = zf >= 4294967295.0 ? 0xFFFFFFFFu : zf <= 0 ? 0 : (uint32_t)zf;
            }
            float f = (float)(v0->f * b0 + v1->f * b1 + v2->f * b2);
            float tu = 0, tv = 0;
            if (persp) {
                double s = v0->s * b0 + v1->s * b1 + v2->s * b2;
                double t = v0->t * b0 + v1->t * b1 + v2->t * b2;
                double q = v0->q * b0 + v1->q * b1 + v2->q * b2;
                if (q == 0) q = 1e-10;
                tu = (float)(s / q * S->tw); tv = (float)(t / q * S->th);
            } else if (S->tme) {
                tu = (float)(tu0 * b0 + tu1 * b1 + tu2 * b2);
                tv = (float)(tv0 * b0 + tv1 * b1 + tv2 * b2);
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
        pixel(S, (int)(x0 + (x1 - x0) * t), (int)(y0 + (y1 - y0) * t), b->z, r, g, bl, al, tu, tv, b->f);
    }
}

static void draw_prim(int type, const Vtx *v) {
    uint64_t attr = BITS(R.prmodecont, 0, 1) ? R.prim : R.prmode;
    int ctx = BITS(attr, 9, 1);
    Setup S;
    setup(&S, ctx, attr);
    int gouraud = BITS(attr, 3, 1);
    g_gs_prims++;
    if (g_gs_debug)
        fprintf(stderr, "prim %u type %d ctx %d (%d,%d)-(%d,%d) tme %d fst %d tex psm %02x tbp %05x tbw %u %ux%u "
                "tfx %d tcc %d cpsm %u csa %u cld %u | abe %d alpha %d%d%d%d fix %d | test %08x | fb %05x psm %02x "
                "| rgba %.0f %.0f %.0f %.0f clamp %d%d sc %d-%d,%d-%d\n",
                g_gs_prims, type, ctx, v[0].x >> 4, v[0].y >> 4, v[1].x >> 4, v[1].y >> 4, S.tme, S.fst, S.tpsm,
                S.tbp, S.tbw, S.tw, S.th, S.tfx, S.tcc, S.cpsm, S.csa, BITS(R.ctx[ctx].tex0, 61, 3), S.abe,
                S.ba, S.bb, S.bc, S.bd, S.fix, (uint32_t)R.ctx[ctx].test, S.fbp, S.fpsm, v[1].r, v[1].g, v[1].b,
                v[1].a, S.wms, S.wmt, S.scax0, S.scax1, S.scay0, S.scay1);
    if (g_gs_debug > 1 && S.tme && (S.tpsm == PSMT8 || S.tpsm == PSMT4))
        fprintf(stderr, "    cbp %05x clut %08x %08x %08x %08x ... [32] %08x [128] %08x [255] %08x\n",
                BITS(R.ctx[ctx].tex0, 37, 14), clut_lookup(0, 0, 0, 0, 0), clut_lookup(1, 0, 0, 0, 0),
                clut_lookup(2, 0, 0, 0, 0), clut_lookup(3, 0, 0, 0, 0), clut_lookup(32, 0, 0, 0, 0),
                clut_lookup(128, 0, 0, 0, 0), clut_lookup(255, 0, 0, 0, 0));
    if (g_gs_debug > 1)
        for (int k = 0; k < (type == 3 ? 3 : type == 0 ? 1 : 2); k++)
            fprintf(stderr, "    v%d xy %.2f %.2f z %08x stq %g %g %g uv %.2f %.2f rgba %.0f %.0f %.0f %.0f\n", k,
                    v[k].x / 16.0, v[k].y / 16.0, v[k].z, v[k].s, v[k].t, v[k].q, v[k].u, v[k].v, v[k].r, v[k].g,
                    v[k].b, v[k].a);
    switch (type) {
    case 0: {
        float tu, tv;
        tex_coords(&S, v[0].s, v[0].t, v[0].q, v[0].u, v[0].v, &tu, &tv);
        pixel(&S, (v[0].x + 8) >> 4, (v[0].y + 8) >> 4, v[0].z, v[0].r, v[0].g, v[0].b, v[0].a, tu, tv, v[0].f);
        break;
    }
    case 1: draw_line(&S, &v[0], &v[1], gouraud); break;
    case 3: draw_triangle(&S, &v[0], &v[1], &v[2], gouraud); break;
    case 6: draw_sprite(&S, &v[0], &v[1]); break;
    default: break;
    }
}

/* ---- display ----------------------------------------------------------------------- */
int gs_display(uint32_t **pixels, int *width, int *height) {
    static uint32_t *buf;
    static int cap;
    uint64_t pmode = g_gs_priv_regs.pmode;
    int circuit = (pmode & 1) ? 1 : (pmode & 2) ? 2 : 0;
    if (!circuit) return 0;
    uint64_t fb = circuit == 1 ? g_gs_priv_regs.dispfb1 : g_gs_priv_regs.dispfb2;
    uint64_t dp = circuit == 1 ? g_gs_priv_regs.display1 : g_gs_priv_regs.display2;
    uint32_t fbp = BITS(fb, 0, 9) * 32, fbw = BITS(fb, 9, 6), psm = BITS(fb, 15, 5);
    uint32_t dbx = BITS(fb, 32, 11), dby = BITS(fb, 43, 11);
    uint32_t magh = BITS(dp, 23, 4) + 1, magv = BITS(dp, 27, 2) + 1;
    int w = (int)((BITS(dp, 32, 12) + 1) / magh), h = (int)((BITS(dp, 44, 11) + 1) / magv);
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) return 0;
    if (w * h > cap) { cap = w * h; buf = (uint32_t *)realloc(buf, (size_t)cap * 4); }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            uint32_t c = gs_read_pixel(psm, fbp, fbw, dbx + (uint32_t)x, dby + (uint32_t)y);
            if (psm == PSMCT16 || psm == PSMCT16S)
                c = ((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19) | 0xFF000000u;
            else
                c |= 0xFF000000u;
            buf[y * w + x] = c;
        }
    *pixels = buf; *width = w; *height = h;
    return 1;
}

/* ---- PCSX2 GS dump state (version 9) ----------------------------------------------- */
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
    return 1;
}
