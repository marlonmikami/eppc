/* Shared by the GS's own source files. */
#ifndef EP_GS_INTERNAL_H
#define EP_GS_INTERNAL_H

#include <stdint.h>

uint32_t gs_addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int zflip);
uint32_t gs_addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int s, int zflip);
uint32_t gs_addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t gs_addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
uint32_t gs_read_pixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);
void gs_write_pixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v);
int gs_psm_bits(uint32_t psm);

#define BITS(v, lo, n) ((uint32_t)(((v) >> (lo)) & ((1ull << (n)) - 1)))

#endif
