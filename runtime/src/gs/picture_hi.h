/* Larger pictures in place of the game's (docs/HIGH_RESOLUTION.md 4.11): the player's own PNG
 * for a whole texture, drawn at an internal resolution above 1. picture_hi.c keeps them and
 * finds their textures; hd_pictures.c reads the files; gs_hw.c draws. */
#ifndef EP_PICTURE_HI_H
#define EP_PICTURE_HI_H

#include <stdint.h>

/* the game loaded a texture that has a larger picture: its size, GS format (PSMT8, PSMT4),
 * palette indices (one a byte, malloc'd: taken over), two palette entries (index, colour, index,
 * colour) and its largest alpha (what the picture's opaque parts get). stamp: the file's date (the same again: what is there is kept). The slot. */
int picture_hi_add(const char *file, uint64_t stamp, uint32_t w, uint32_t h, uint32_t psm, uint8_t *idx,
                   const uint32_t ref[5]);
/* asked when the picture is wanted: reads the file on a thread, then picture_hi_pixels */
extern void (*g_picture_hi_read)(const char *file, int slot, uint32_t serial);
/* premultiplied RGBA, malloc'd (taken over); NULL: the file cannot be read */
void picture_hi_pixels(int slot, uint32_t serial, uint8_t *rgba, int w, int h);

/* the picture whose texture holds these palette indices (one a word), slot + 1; 0: none */
int picture_hi_match(uint32_t psm, uint32_t w, uint32_t n, const uint32_t *px);

/* for the renderer: the picture of a slot; serial changes when it is another one. px: its
 * pixels, once, when they are there (the caller frees them); else NULL */
typedef struct { uint32_t w, h, ref[5], serial; uint8_t *px; int pw, ph; } PictureHi;
#define PICTURE_HI_N 8
int picture_hi_get(int slot, PictureHi *out);
void picture_hi_scale(int scale);            /* the internal resolution: at 1 no file is read */
#endif
