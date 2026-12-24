/* The GIF: GIF tags and their PACKED / REGLIST / IMAGE data, turned into GS
 * register writes. Each of the three paths keeps its own tag state, since a
 * path can be interrupted between transfers. */
#include <string.h>
#include "gs.h"
#include "gif.h"
#include "gs_internal.h"
#include "thread_check.h"

typedef struct GifPath {
    uint32_t nloop;     /* loops left in the current tag (0: expecting a tag) */
    uint32_t flg, nreg, eop;
    uint64_t regs;
    uint32_t reg;       /* register index within the loop */
} GifPath;

static GifPath g_path[4];
/* With the GS thread (gfx.c, EP_GS_SPLIT): the paths as the graphics feed thread follows them,
 * only to know how much of each transfer a path takes (gif_transfer); the GS thread runs the
 * same data through g_path (gif_execute). Same code, same data: the two stay in step. */
static GifPath g_front[4];
int g_gif_split;
void (*gif_split_hook)(int path, const void *data, uint32_t qwc);

void gif_reset(void) { memset(g_path, 0, sizeof g_path); memset(g_front, 0, sizeof g_front); }

int gif_path_idle(int path) { return (g_gif_split ? g_front : g_path)[path & 3].nloop == 0; }

static void packed(int reg, const uint32_t w[4]) {
    uint64_t lo = (uint64_t)w[0] | ((uint64_t)w[1] << 32);
    switch (reg) {
    case 0x0: gs_write(GS_PRIM, w[0] & 0x7FF); break;
    case 0x1: gs_write_packed_rgbaq(w[0], w[1], w[2], w[3]); break;
    case 0x2: {
        gs_write(GS_ST, lo);
        float q; memcpy(&q, &w[2], 4);
        gs_set_q(q);
        break;
    }
    case 0x3: gs_write(GS_UV, (w[0] & 0x3FFF) | ((uint64_t)(w[1] & 0x3FFF) << 16)); break;
    case 0x4: {
        uint64_t v = (w[0] & 0xFFFF) | ((uint64_t)(w[1] & 0xFFFF) << 16) |
                     ((uint64_t)((w[2] >> 4) & 0xFFFFFF) << 32) | ((uint64_t)((w[3] >> 4) & 0xFF) << 56);
        gs_write((w[3] >> 15) & 1 ? GS_XYZF3 : GS_XYZF2, v);
        break;
    }
    case 0x5: {
        uint64_t v = (w[0] & 0xFFFF) | ((uint64_t)(w[1] & 0xFFFF) << 16) | ((uint64_t)w[2] << 32);
        gs_write((w[3] >> 15) & 1 ? GS_XYZ3 : GS_XYZ2, v);
        break;
    }
    case 0x6: case 0x7: case 0x8: case 0x9: case 0xC: case 0xD:
        gs_write(reg, lo);
        break;
    case 0xA: gs_write(GS_FOG, (uint64_t)((w[3] >> 4) & 0xFF) << 56); break;
    case 0xE: gs_write((int)(w[2] & 0xFF), lo); break;     /* A+D */
    default: break;                                         /* 0xB, 0xF: no-op */
    }
}

void (*gif_record_hook)(int path, const void *data, uint32_t qwc);

static uint32_t gif_transfer_run(GifPath *p, int dry, const void *data, uint32_t qwc);
/* the transfer into the GS: what the path takes of it, parsed and written to the GS registers */
uint32_t gif_execute(int path, const void *data, uint32_t qwc) {
    TC_ON(TC_GFX);
    uint32_t used = gif_transfer_run(&g_path[path & 3], 0, data, qwc);
    if (gif_record_hook && used) gif_record_hook(path, data, used);
    return used;
}

uint32_t gif_transfer(int path, const void *data, uint32_t qwc) {
    TC_ON(TC_GFX);
    if (!g_gif_split) return gif_execute(path, data, qwc);
    /* the GS thread does it: here only how much the path takes, then the data goes in its queue */
    uint32_t used = gif_transfer_run(&g_front[path & 3], 1, data, qwc);
    if (used) gif_split_hook(path, data, used);
    return used;
}

/* dry: follows the tags only (no GS writes) */
static uint32_t gif_transfer_run(GifPath *p, int dry, const void *data, uint32_t qwc) {
    const uint32_t *q = (const uint32_t *)data;
    uint32_t used = 0;
    while (used < qwc) {
        const uint32_t *w = q + used * 4;
        if (p->nloop == 0) {
            uint64_t tag = (uint64_t)w[0] | ((uint64_t)w[1] << 32);
            p->regs = (uint64_t)w[2] | ((uint64_t)w[3] << 32);
            p->nloop = BITS(tag, 0, 15);
            p->eop = BITS(tag, 15, 1);
            p->flg = BITS(tag, 58, 2);
            p->nreg = BITS(tag, 60, 4);
            if (p->nreg == 0) p->nreg = 16;
            p->reg = 0;
            if (!dry && BITS(tag, 46, 1) && p->flg == 0) gs_write(GS_PRIM, BITS(tag, 47, 11));
            used++;
            if (p->nloop == 0 && p->eop) return used;
            continue;
        }
        switch (p->flg) {
        case 0:     /* PACKED: one register per qword */
            if (!dry) packed((int)((p->regs >> (4 * p->reg)) & 15), w);
            if (++p->reg == p->nreg) { p->reg = 0; p->nloop--; }
            used++;
            break;
        case 1:     /* REGLIST: two 64-bit registers per qword */
            for (int h = 0; h < 2; h++) {
                uint64_t v = (uint64_t)w[2 * h] | ((uint64_t)w[2 * h + 1] << 32);
                int reg = (int)((p->regs >> (4 * p->reg)) & 15);
                if (!dry && reg != 0xE && reg != 0xF) gs_write(reg == 0x0 ? GS_PRIM : reg, v);
                if (++p->reg == p->nreg) {
                    p->reg = 0;
                    if (--p->nloop == 0) break;
                }
            }
            used++;
            break;
        default: {  /* IMAGE (and the disabled format 3): in bulk */
            uint32_t n = qwc - used < p->nloop ? qwc - used : p->nloop;
            if (!dry) gs_image(w, n);
            p->nloop -= n;
            used += n;
            break;
        }
        }
        if (p->nloop == 0 && p->eop) return used;
    }
    return used;
}
