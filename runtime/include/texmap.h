/* EP_TEXMAP=1: the texture map (runtime/src/gs/texmap.c, docs/TEXTURE_MAP.md) */
#ifndef EP_TEXMAP_H
#define EP_TEXMAP_H
#include <stdint.h>

int texmap_on(void);
/* a file the game loaded (or part of it: pos = byte position in the file) */
void texmap_file(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n);
/* writes texmap_shot_<k>.json: the sprites of the last whole frame */
void texmap_shot(int k);

#endif
