/* EP_GS_STUDY=1: GS memory use measured for the upscaling study (gs_study.c,
 * in ep_runtime; it fills g_gs_study_hooks at start when the variable is set,
 * so ep_gs and the tools that link it alone need nothing from the runtime). */
#ifndef EP_GS_STUDY_H
#define EP_GS_STUDY_H
#include <stdint.h>

typedef struct GsStudyDraw {
    int type;                           /* GS primitive type (6 = sprite) */
    uint32_t fbp, fbw, fpsm, fbmsk;     /* fbp in 256-byte blocks */
    uint32_t zbp, zpsm;
    int ztest, zwrite;
    int x0, y0, x1, y1;                 /* the vertices' box, pixels */
    int sx0, sy0, sx1, sy1;             /* scissor */
    int tme;
    uint32_t tbp, tbw, tpsm;
    int u0, v0, u1, v1;                 /* texels read (box) */
    int rx0, ry0, rx1, ry1;             /* first two vertices, 12.4 */
    float ru0, rv0, ru1, rv1;           /* their texture coordinates, texels */
    int abe, ba, bb, bc, bd, fix, bilinear, tfx, tcc, ate, atst, aref, ztst;
    int r, g, b, a;                     /* the last vertex's colour */
} GsStudyDraw;

typedef struct GsStudyHooks {
    void (*draw)(const GsStudyDraw *d);
    void (*clut)(uint32_t cbp, uint32_t cpsm, int csm, uint32_t cbw, uint32_t cou, uint32_t cov);
    void (*trx)(int dir, uint32_t sbp, uint32_t sbw, uint32_t spsm, uint32_t ssx, uint32_t ssy, uint32_t dbp,
                uint32_t dbw, uint32_t dpsm, uint32_t dsx, uint32_t dsy, uint32_t w, uint32_t h);
    void (*gpu_frame)(double busy_ms, double draw_ms, int batches);   /* GPU GS: one vblank's GPU time */
    /* a host -> local upload as it lands: n pixels (w per row), one per word (texmap.c) */
    void (*upload)(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t sx, uint32_t sy, uint32_t w, uint32_t n,
                   const uint32_t *px);
} GsStudyHooks;

extern GsStudyHooks g_gs_study_hooks;   /* gs.c; all NULL unless EP_GS_STUDY or EP_TEXMAP is set */

#endif
