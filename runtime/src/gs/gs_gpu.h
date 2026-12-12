/* The GS on the GPU: Direct3D 11 compute shaders working on a copy of GS
 * local memory (gs_gpu_mem.c + gs_mem.hlsl: memory, uploads, CLUTs, display;
 * gs_gpu.c + gs_gpu.hlsl: drawing). gs.c hands it the same work as the
 * software rasterizer (primitives, uploads, CLUT loads, copies, display). */
#ifndef EP_GS_GPU_H
#define EP_GS_GPU_H

#include <stdint.h>
#include "gs_internal.h"

/* device/context: an ID3D11Device / ID3D11DeviceContext to share, or NULL to
 * create one (tools). Returns 0 when compute is not available. */
int gs_gpu_init(void *device, void *context);
int gs_gpu_ready(void);
/* compiles every shader of both renderers into dir (no device; the package ships the
 * result so a first start does not wait for the compiler). Returns the number that
 * failed. */
int gs_gpu_compile_shaders(const char *dir);
/* the hardware renderer on top (docs/HARDWARE_RENDERER.md, gs_hw.c): triangles and
 * sprites it supports drawn with the graphics card's rasterizer, the rest by the exact
 * renderer. After gs_gpu_init; 0 when it cannot start. */
int gs_gpu_set_hw(int on);
int gs_gpu_hw_on(void);                     /* the hardware renderer is drawing */
/* the hardware renderer's internal resolution (GS_SCALE / EP_RESOLUTION_SCALE), and the
 * displayed rectangle at it into the display texture (gs_hw.c; 0 when no surface holds it) */
int gs_hw_scale(void);
int gs_hw_display_surface(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h);
/* 1: show the native picture even at a higher internal resolution (a shader preset is on,
 * docs/HIGH_RESOLUTION.md section 8; gsreplay's native PNG) */
void gs_gpu_display_native(int on);
/* the display texture's scale: 1 native, else the internal resolution */
int gs_gpu_display_scale(void);

void gs_gpu_prim(const Setup *S, int type, int gouraud, const Vtx *v);
void gs_gpu_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                   const uint32_t *px);
void gs_gpu_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                 uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
/* a CLUT load (the parameters of gs.c's ClutLoad) */
void gs_gpu_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                 uint32_t cou, uint32_t cov);
/* draws the displayed rectangle into the display texture (at the internal resolution when
 * the hardware renderer has the frame as a surface). keep_if_black: if the new picture is
 * black, keep showing the previous one (returns 0) */
int gs_gpu_display(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h, int keep_if_black);
/* the display texture (ID3D11ShaderResourceView *) and its size, or NULL */
void *gs_gpu_display_srv(int *w, int *h);
/* reads the display texture back (RGBA8); the buffer stays valid until the next call */
int gs_gpu_display_read(uint32_t **px, int *w, int *h);

void gs_gpu_submit(void);           /* hands queued work to the GPU (no wait) */
void gs_gpu_to_cpu(void);           /* g_gs_vram <- GPU memory (waits) */
void gs_gpu_from_cpu(void);         /* GPU memory <- g_gs_vram */

#endif
