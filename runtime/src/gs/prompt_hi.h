/* Sharper button prompts (docs/HIGH_RESOLUTION.md 4.9): the prompt icons the setup pasted
 * into the game's textures, drawn from pictures SHARP times larger at an internal
 * resolution above 1. prompt_hi.c. */
#ifndef EP_PROMPT_HI_H
#define EP_PROMPT_HI_H

#include <stdint.h>

/* a prompt style's sharp.bin (tools/prompt_paste.py), read once; a missing one is fine (a
 * setup from before it existed). Any thread; call before the game gets the style's textures */
void prompt_hi_load(const char *path);

/* GS memory writes (gs.c), to know where the textures are */
void prompt_hi_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                      const uint32_t *px);
void prompt_hi_copy(uint32_t dpsm, uint32_t dbp, uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
void prompt_hi_drawn(uint32_t lo, uint32_t hi);   /* blocks [lo, hi) drawn to */
void prompt_hi_vram_loaded(void);

/* the sheet this texture is (1 and up), 0 when it is none of them */
int prompt_hi_sheet(uint32_t tbp, uint32_t tbw, uint32_t tpsm);

/* 1 when the palette (256 or 16 colours) has the sheet's icons in their own colours (not faded) */
int prompt_hi_own_colours(int sheet, const uint32_t *pal, int n);

/* the larger picture (picture_hi.h) this texture has, slot + 1; 0: none */
int prompt_hi_picture_at(uint32_t tbp, uint32_t tbw, uint32_t tpsm);

/* the pictures at scale S in one RGBA texture (premultiplied) and the table the shader reads
 * (gs_hw.hlsl prompt_texel): per sheet 2 words (first place, places), from sheet 1 at word 0,
 * then per place PROMPT_HI_WORDS at *places_at; *changed when they differ from the last call's.
 * NULL: nothing */
#define PROMPT_HI_WORDS 10
const uint8_t *prompt_hi_atlas(int scale, int *changed, int *w, int *h, const uint32_t **table, uint32_t *words,
                               uint32_t *places_at);

/* the settings menu's copy of such a texture (menu_art.c): the sheet with these palette indices
 * (0: none), its place i (0: no more), and that place at scale S into out, RGBA premultiplied,
 * pitch in pixels */
int prompt_hi_match(int w, int h, const uint8_t *idx);
int prompt_hi_place(int sheet, int i, int *x, int *y, int *w, int *h);
void prompt_hi_picture(int sheet, int i, int S, uint8_t *out, int pitch);
/* ... or at any size dw x dh (each pixel the average of the large picture's area under it) */
void prompt_hi_picture_size(int sheet, int i, int dw, int dh, uint8_t *out, int pitch);
#endif
