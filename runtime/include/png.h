#ifndef EP_PNG_H
#define EP_PNG_H
#include <stdint.h>
/* rgba: 0xAABBGGRR pixels; writes RGB */
int write_png(const char *path, const uint32_t *rgba, int w, int h);
#endif
