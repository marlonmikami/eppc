/* The sharper dialog font (docs/HIGH_RESOLUTION.md 4.8): the game's English font redrawn
 * from a computer font at the hardware renderer's internal resolution. font_hi.c. */
#ifndef EP_FONT_HI_H
#define EP_FONT_HI_H

#include <stddef.h>
#include <stdint.h>

/* the game's font file (eng.dat: 256 x 288 texels, 4 bits each), as read from the disc;
 * checked (cap and x heights), copied */
void font_hi_set_reference(const uint8_t *eng_dat, size_t n);
/* the font to draw with: NULL, "" or "game" for the game's own; a Windows font name
 * ("MS Gothic"); a file in the fonts folder next to the program ("Kosugi-Regular.ttf") or
 * a path. Any thread; taken between draws */
void font_hi_set_face(const char *spec);

/* GS memory writes (gs.c), to follow what the font's blocks hold */
void font_hi_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                    const uint32_t *px);
void font_hi_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                  uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);
void font_hi_vram_loaded(void);         /* g_gs_vram replaced (a GS dump's start) */

/* a sprite reading texels u0-u1, v0-v1 of this texture: 1 when they are one letter cell of the
 * game's font, unchanged in GS memory, and the replacement is on */
int font_hi_sprite(uint32_t tbp, uint32_t tbw, uint32_t tpsm, float u0, float v0, float u1, float v1);
/* the replacement at scale S: 256 S x 288 S texels, two bytes each (coverage of the even and the
 * odd character codes' letters, 0-255); *changed when it differs from the last call's. NULL when
 * off */
const uint8_t *font_hi_atlas(int scale, int *changed, int *w, int *h);

/* one letter (a code of the game's font, 0x20-0xFF) at this scale, 24 scale x 24 scale bytes of
 * coverage, for the settings menu: 0 when off. One thread (the one that draws the menu) */
int font_hi_letter(int code, int scale, uint8_t *out);

#define FONT_HI_W 256
#define FONT_HI_H 288

#endif
