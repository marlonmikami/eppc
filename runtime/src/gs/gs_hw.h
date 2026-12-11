/* The hardware renderer (docs/HARDWARE_RENDERER.md, gs_hw.c): between gs_gpu.c
 * (the exact renderer, which keeps everything it does not draw itself) and
 * gs_hw.c. Not for other files: the game and the tools switch it on with
 * gs_gpu_set_hw (gs_gpu.h). */
#ifndef EP_GS_HW_H
#define EP_GS_HW_H

#include <stdint.h>
#include "gs_internal.h"

int gs_hw_init(void);
/* gs_gpu.c: the exact renderer's triangle set-up, shared (words 32-85 of its record) */
int gs_gpu_tri_setup(const Setup *S, const Vtx *v, uint32_t *P, int32_t box[4], uint32_t *flags);
int gs_hw_compile_shaders(void);    /* gs_gpu_compile_shaders: the number that failed */

/* draws the primitive (1), or makes GS memory current for the exact renderer
 * to draw it (0) */
int gs_hw_prim(const Setup *S, int type, int gouraud, const Vtx *v);

/* the exact renderer is about to read (write = 0) or write (1) GS memory
 * blocks [lo, hi): render targets there are written back first, and after a
 * write reloaded before they are drawn to again */
void gs_hw_sync(uint32_t lo, uint32_t hi, int write);
void gs_hw_sync_all(void);           /* everything written back (gs_gpu_to_cpu) */
void gs_hw_reset(void);              /* GS memory replaced (gs_gpu_from_cpu) */
/* the alpha shadow ("texture alpha" in gs_hw.c): an upload's pixels, a CLUT load, and a
 * range written on the GPU (copies, the exact renderer's draws) */
void gs_hw_upload_alpha(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                        const uint32_t *px);
void gs_hw_clut_alpha(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                      uint32_t cou, uint32_t cov);
void gs_hw_mark_unknown(uint32_t lo, uint32_t hi);
void gs_hw_copy_alpha(uint32_t spsm, uint32_t slo, uint32_t shi, uint32_t dpsm, uint32_t dlo, uint32_t dhi);
void gs_hw_flush(void);              /* the queued draws to the GPU */
void gs_hw_vblank(void);             /* statistics */
void gs_hw_log_stats(void);          /* the counts so far, to the log */

/* gs_gpu.c: runs the exact renderer's queued work (before anything that must
 * come after it) */
void gs_gpu_execute(void);

#endif
