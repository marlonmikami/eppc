/* Larger pictures in place of the game's: mods/hd/<game path>.png (hd_pictures.c) */
#ifndef EP_HD_PICTURES_H
#define EP_HD_PICTURES_H
#include <stdint.h>
/* the game loaded this file, as it got it; any thread but one at a time (the EE's) */
void hd_picture_loaded(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n);
#endif
