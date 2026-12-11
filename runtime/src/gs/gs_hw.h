/* The hardware renderer (docs/HARDWARE_RENDERER.md, gs_hw.c): between gs_gpu.c
 * (the exact renderer, which keeps everything it does not draw itself) and
 * gs_hw.c. Not for other files: the game and the tools switch it on with
 * gs_gpu_set_hw (gs_gpu.h). */
#ifndef EP_GS_HW_H
#define EP_GS_HW_H

#include <stdint.h>
#include "gs_internal.h"

int gs_hw_init(void);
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
void gs_hw_flush(void);              /* the queued draws to the GPU */
void gs_hw_vblank(void);             /* statistics */
void gs_hw_log_stats(void);          /* the counts so far, to the log */

/* gs_gpu.c: runs the exact renderer's queued work (before anything that must
 * come after it) */
void gs_gpu_execute(void);

#endif
