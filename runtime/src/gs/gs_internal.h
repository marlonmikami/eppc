/* Shared by the GS's own source files. */
#ifndef EP_GS_INTERNAL_H
#define EP_GS_INTERNAL_H

#include <stdint.h>
#include "gs.h"

uint32_t gs_addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int zflip);
uint32_t gs_addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int s, int zflip);
uint32_t gs_addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t gs_addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t gs_read_pixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
void gs_write_pixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v);
int gs_psm_bits(uint32_t psm);

enum { GL_32, GL_32Z, GL_16, GL_16S, GL_16Z, GL_16SZ, GL_8, GL_4, GL_COUNT };
extern uint32_t g_gs_xtab[GL_COUNT][2048];
const uint32_t *gs_ytab(int kind, uint32_t bw);
const uint8_t (*gs_col8(void))[16];
const uint16_t (*gs_col4(void))[32];
int gs_layout_of(uint32_t psm);
int gs_tables_init(void);

#define BITS(v, lo, n) ((uint32_t)(((v) >> (lo)) & ((1ull << (n)) - 1)))

extern const uint8_t g_gs_col8[16][16];
extern const uint16_t g_gs_col4[16][32];

/* A buffer in local memory resolved once per primitive: the address of
 * (x, y) is base + yt[y] + xt[x] (+ column table for 8/4 bit), in the
 * layout's units, wrapped by mask. */
typedef struct GsSurf {
    uint32_t base, mask;
    const uint32_t *yt, *xt;
    uint32_t psm;
    int kind;
    const uint32_t *mem;    /* what reads come from: local memory, or a snapshot of it */
} GsSurf;

static inline void gs_surf_init(GsSurf *s, uint32_t psm, uint32_t bp, uint32_t bw) {
    static const uint32_t unit[GL_COUNT] = {64, 64, 128, 128, 128, 128, 256, 512};
    static const uint32_t mask[GL_COUNT] = {GS_VRAM_WORDS - 1,     GS_VRAM_WORDS - 1,     GS_VRAM_WORDS * 2 - 1,
                                            GS_VRAM_WORDS * 2 - 1, GS_VRAM_WORDS * 2 - 1, GS_VRAM_WORDS * 2 - 1,
                                            GS_VRAM_WORDS * 4 - 1, GS_VRAM_WORDS * 8 - 1};
    int k = gs_layout_of(psm);
    s->kind = k;
    s->psm = psm;
    s->base = bp * unit[k];
    s->mask = mask[k];
    s->yt = gs_ytab(k, bw);
    s->xt = g_gs_xtab[k];
    s->mem = g_gs_vram;
}

static inline uint32_t gs_surf_addr(const GsSurf *s, uint32_t x, uint32_t y) {
    x &= 2047; y &= 2047;
    uint32_t a = s->base + s->yt[y] + s->xt[x];
    if (s->kind == GL_8) a += g_gs_col8[y & 15][x & 15];
    else if (s->kind == GL_4) a += g_gs_col4[y & 15][x & 31];
    return a & s->mask;
}

/* raw stored value (the whole word for the 32-bit-layout formats) */
static inline uint32_t gs_surf_read(const GsSurf *s, uint32_t x, uint32_t y) {
    uint32_t a = gs_surf_addr(s, x, y);
    switch (s->kind) {
    case GL_32: case GL_32Z: return s->mem[a];
    case GL_8: return ((const uint8_t *)s->mem)[a];
    case GL_4: return (((const uint8_t *)s->mem)[a >> 1] >> ((a & 1) * 4)) & 15;
    default: return ((const uint16_t *)s->mem)[a];
    }
}

static inline void gs_surf_write(const GsSurf *s, uint32_t x, uint32_t y, uint32_t v) {
    uint32_t a = gs_surf_addr(s, x, y);
    switch (s->psm) {
    case PSMCT32: case PSMZ32: g_gs_vram[a] = v; break;
    case PSMCT24: case PSMZ24: g_gs_vram[a] = (g_gs_vram[a] & 0xFF000000u) | (v & 0x00FFFFFFu); break;
    case PSMT8H: g_gs_vram[a] = (g_gs_vram[a] & 0x00FFFFFFu) | (v << 24); break;
    case PSMT4HL: g_gs_vram[a] = (g_gs_vram[a] & 0xF0FFFFFFu) | ((v & 15) << 24); break;
    case PSMT4HH: g_gs_vram[a] = (g_gs_vram[a] & 0x0FFFFFFFu) | ((v & 15) << 28); break;
    case PSMT8: ((uint8_t *)g_gs_vram)[a] = (uint8_t)v; break;
    case PSMT4: {
        uint8_t *p = &((uint8_t *)g_gs_vram)[a >> 1];
        *p = (a & 1) ? (uint8_t)((*p & 0x0F) | ((v & 15) << 4)) : (uint8_t)((*p & 0xF0) | (v & 15));
        break;
    }
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: ((uint16_t *)g_gs_vram)[a] = (uint16_t)v; break;
    default: break;
    }
}

/* a vertex as queued by the GS (gs.c) */
typedef struct Vtx {
    int32_t x, y;       /* 12.4, window coordinates (offset applied) */
    uint32_t z;
    float r, g, b, a;
    float s, t, q;      /* STQ */
    float u, v;         /* UV in texels (FST) */
    float f;
} Vtx;

/* everything a primitive needs from the registers, resolved once (gs.c: setup) */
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
    GsSurf fb, zb, tx;
    const uint16_t *clut;
    int bands;          /* row bands interleaved between workers (1: all rows) */
} Setup;

/* the buffer blocks [lo, hi) a w x h buffer can touch (gs.c) */
void gs_buf_range(uint32_t bp, uint32_t bw, uint32_t psm, uint32_t w, uint32_t h, uint32_t *lo, uint32_t *hi);

/* messages worth keeping (results, errors): to gs_log_hook (the game sets it: game.log,
 * channel "gs"), else stderr (the tools). Per-primitive debug output stays on stderr. */
extern void (*gs_log_hook)(const char *line);
void gs_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* the number of the picture the presenter would show now (each finished display
 * picture gets the next number; 0: none yet). A gap between two presented numbers is
 * a finished picture that never reached the screen (the performance overlay's
 * "skipped pictures"). Read while holding what the present holds (the GPU lock, or
 * gs_display_lock). */
uint32_t gs_picture_id(void);

#endif
