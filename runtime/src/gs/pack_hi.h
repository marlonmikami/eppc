/* A PCSX2 texture replacement pack (docs/HIGH_RESOLUTION.md 4.12): a folder of pictures named
 * after a texture's contents, drawn in place of the game's textures at an internal resolution
 * above 1. pack_hi.c finds and reads them; gs_hw.c draws. Everything but pack_hi_load is for
 * the thread that runs the GS. */
#ifndef EP_PACK_HI_H
#define EP_PACK_HI_H

#include <stdint.h>
#include "gs_internal.h"

/* reads the names in this folder and below it (not the pictures): how many it can use. Once,
 * before the game starts; a missing folder is fine */
int pack_hi_load(const char *dir);
extern int g_pack_hi_on;                     /* there is a pack */
/* 0: its pictures are not drawn ([Video] hd_pack, widescreen.c, any frame). What the game uploads
 * is followed all the same, so that the switch applies at once */
extern volatile int g_pack_hi_show;

/* GS memory and the CLUT buffer, followed on the CPU (gs.c, gs_hw.c) */
void pack_hi_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                    const uint32_t *px);
void pack_hi_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                  uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
void pack_hi_drawn(uint32_t lo, uint32_t hi);   /* blocks [lo, hi) drawn to */
void pack_hi_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                  uint32_t cou, uint32_t cov);
void pack_hi_vram_loaded(void);

/* the picture for this primitive's texture: a shader resource view, NULL when the pack has none
 * or it is still being read. r: the texels it stands for, u0 v0 width height; *pw its width */
void *pack_hi_find(const Setup *S, void *device, uint32_t r[4], uint32_t *pw);

/* once a picture, with nothing queued that reads one: lets go of the ones unused for long when
 * they take too much memory (returns 1 then; 0: nothing to do, and nothing needs to be flushed) */
int pack_hi_over(void);
void pack_hi_trim(void);
void pack_hi_log(void);
#endif
