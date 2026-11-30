/* GS local memory: 4 MB organised in 8 KB pages of 32 blocks of 256 bytes,
 * each block made of 4 columns. Where a pixel lands depends on its storage
 * mode. The 32- and 16-bit layouts are bit formulas; the 8- and 4-bit column
 * layouts are tables (hardware layout; cross-checked with PCSX2's tables). */
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"

uint32_t g_gs_vram[GS_VRAM_WORDS];

/* ---- block numbers within a page ---------------------------------------- */
/* 32-bit: 8 blocks across, 4 down */
static inline uint32_t blk32(uint32_t bx, uint32_t by) {
    return (bx & 1) | ((by & 1) << 1) | ((bx & 2) << 1) | ((by & 2) << 2) | ((bx & 4) << 2);
}
/* 16-bit: 4 across, 8 down */
static inline uint32_t blk16(uint32_t bx, uint32_t by) {
    return (by & 1) | ((bx & 1) << 1) | ((by & 2) << 1) | ((bx & 2) << 2) | ((by & 4) << 2);
}
static inline uint32_t blk16s(uint32_t bx, uint32_t by) {
    return (by & 1) | ((bx & 1) << 1) | (by & 4) | ((by & 2) << 2) | ((bx & 2) << 3);
}

/* ---- positions within a block -------------------------------------------- */
static inline uint32_t col32(uint32_t x, uint32_t y) {
    /* 8x8 pixels: 4 columns of 8x2 */
    return ((y >> 1) & 3) * 16 + (x & 1) + ((y & 1) << 1) + ((x & 6) << 1);
}
static inline uint32_t col16(uint32_t x, uint32_t y) {
    /* 16x8 pixels: 4 columns of 16x2 */
    return ((y >> 1) & 3) * 32 + ((x >> 3) & 1) + ((x & 1) << 1) + ((y & 1) << 2) + ((x & 2) << 2) + ((x & 4) << 2);
}

const uint8_t g_gs_col8[16][16] = {
    {  0,   4,  16,  20,  32,  36,  48,  52,   2,   6,  18,  22,  34,  38,  50,  54},
    {  8,  12,  24,  28,  40,  44,  56,  60,  10,  14,  26,  30,  42,  46,  58,  62},
    { 33,  37,  49,  53,   1,   5,  17,  21,  35,  39,  51,  55,   3,   7,  19,  23},
    { 41,  45,  57,  61,   9,  13,  25,  29,  43,  47,  59,  63,  11,  15,  27,  31},
    { 96, 100, 112, 116,  64,  68,  80,  84,  98, 102, 114, 118,  66,  70,  82,  86},
    {104, 108, 120, 124,  72,  76,  88,  92, 106, 110, 122, 126,  74,  78,  90,  94},
    { 65,  69,  81,  85,  97, 101, 113, 117,  67,  71,  83,  87,  99, 103, 115, 119},
    { 73,  77,  89,  93, 105, 109, 121, 125,  75,  79,  91,  95, 107, 111, 123, 127},
    {128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182},
    {136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190},
    {161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151},
    {169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159},
    {224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214},
    {232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222},
    {193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247},
    {201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255},
};

const uint16_t g_gs_col4[16][32] = {
    {  0,   8,  32,  40,  64,  72,  96, 104,   2,  10,  34,  42,  66,  74,  98, 106,
       4,  12,  36,  44,  68,  76, 100, 108,   6,  14,  38,  46,  70,  78, 102, 110},
    { 16,  24,  48,  56,  80,  88, 112, 120,  18,  26,  50,  58,  82,  90, 114, 122,
      20,  28,  52,  60,  84,  92, 116, 124,  22,  30,  54,  62,  86,  94, 118, 126},
    { 65,  73,  97, 105,   1,   9,  33,  41,  67,  75,  99, 107,   3,  11,  35,  43,
      69,  77, 101, 109,   5,  13,  37,  45,  71,  79, 103, 111,   7,  15,  39,  47},
    { 81,  89, 113, 121,  17,  25,  49,  57,  83,  91, 115, 123,  19,  27,  51,  59,
      85,  93, 117, 125,  21,  29,  53,  61,  87,  95, 119, 127,  23,  31,  55,  63},
    {192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170,
     196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174},
    {208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186,
     212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190},
    {129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235,
     133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239},
    {145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251,
     149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255},
    {256, 264, 288, 296, 320, 328, 352, 360, 258, 266, 290, 298, 322, 330, 354, 362,
     260, 268, 292, 300, 324, 332, 356, 364, 262, 270, 294, 302, 326, 334, 358, 366},
    {272, 280, 304, 312, 336, 344, 368, 376, 274, 282, 306, 314, 338, 346, 370, 378,
     276, 284, 308, 316, 340, 348, 372, 380, 278, 286, 310, 318, 342, 350, 374, 382},
    {321, 329, 353, 361, 257, 265, 289, 297, 323, 331, 355, 363, 259, 267, 291, 299,
     325, 333, 357, 365, 261, 269, 293, 301, 327, 335, 359, 367, 263, 271, 295, 303},
    {337, 345, 369, 377, 273, 281, 305, 313, 339, 347, 371, 379, 275, 283, 307, 315,
     341, 349, 373, 381, 277, 285, 309, 317, 343, 351, 375, 383, 279, 287, 311, 319},
    {448, 456, 480, 488, 384, 392, 416, 424, 450, 458, 482, 490, 386, 394, 418, 426,
     452, 460, 484, 492, 388, 396, 420, 428, 454, 462, 486, 494, 390, 398, 422, 430},
    {464, 472, 496, 504, 400, 408, 432, 440, 466, 474, 498, 506, 402, 410, 434, 442,
     468, 476, 500, 508, 404, 412, 436, 444, 470, 478, 502, 510, 406, 414, 438, 446},
    {385, 393, 417, 425, 449, 457, 481, 489, 387, 395, 419, 427, 451, 459, 483, 491,
     389, 397, 421, 429, 453, 461, 485, 493, 391, 399, 423, 431, 455, 463, 487, 495},
    {401, 409, 433, 441, 465, 473, 497, 505, 403, 411, 435, 443, 467, 475, 499, 507,
     405, 413, 437, 445, 469, 477, 501, 509, 407, 415, 439, 447, 471, 479, 503, 511},
};

/* ---- addresses ----------------------------------------------------------------- */
/* bp: base in 256-byte blocks; bw: buffer width in 64-pixel units */
uint32_t gs_addr32(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int zflip) {
    uint32_t page = (y >> 5) * bw + (x >> 6);
    uint32_t b = blk32((x >> 3) & 7, (y >> 3) & 3) ^ (zflip ? 0x18u : 0);
    return (page * 2048 + bp * 64 + b * 64 + col32(x & 7, y & 7)) & (GS_VRAM_WORDS - 1);
}

uint32_t gs_addr16(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, int s, int zflip) {
    uint32_t page = (y >> 6) * bw + (x >> 6);
    uint32_t bx = (x >> 4) & 3, by = (y >> 3) & 7;
    uint32_t b = (s ? blk16s(bx, by) : blk16(bx, by)) ^ (zflip ? 0x18u : 0);
    return (page * 4096 + bp * 128 + b * 128 + col16(x & 15, y & 7)) & (GS_VRAM_WORDS * 2 - 1);
}

uint32_t gs_addr8(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    uint32_t page = (y >> 6) * (bw >> 1) + (x >> 7);
    uint32_t b = blk32((x >> 4) & 7, (y >> 4) & 3);
    return (page * 8192 + bp * 256 + b * 256 + g_gs_col8[y & 15][x & 15]) & (GS_VRAM_WORDS * 4 - 1);
}

uint32_t gs_addr4(uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    uint32_t page = (y >> 7) * (bw >> 1) + (x >> 7);
    uint32_t b = blk16((x >> 5) & 3, (y >> 4) & 7);
    return (page * 16384 + bp * 512 + b * 512 + g_gs_col4[y & 15][x & 31]) & (GS_VRAM_WORDS * 8 - 1);
}

/* ---- separable address tables ---------------------------------------------
 * Every layout's address is base + ytab[y] + xtab[x] (for 8 and 4 bit, plus
 * the column table entry): the bits that come from x and from y never
 * overlap, not even after the Z formats' block XOR 0x18. Units: words for
 * 32-bit layouts, halfwords for 16-bit, bytes for 8-bit, nibbles for 4-bit. */
uint32_t g_gs_xtab[GL_COUNT][2048];
static uint32_t *g_gs_ytab[GL_COUNT][64];

static uint32_t xpart(int kind, uint32_t x) {
    uint32_t bx;
    switch (kind) {
    case GL_32: case GL_32Z:
        bx = (x >> 3) & 7;
        return (x >> 6) * 2048 + ((blk32(bx, 0) ^ (kind == GL_32Z ? 0x10u : 0)) * 64) + ((x & 1) + ((x & 6) << 1));
    case GL_16: case GL_16Z:
        bx = (x >> 4) & 3;
        return (x >> 6) * 4096 + ((blk16(bx, 0) ^ (kind == GL_16Z ? 0x08u : 0)) * 128) +
               (((x >> 3) & 1) + ((x & 1) << 1) + ((x & 2) << 2) + ((x & 4) << 2));
    case GL_16S: case GL_16SZ:
        bx = (x >> 4) & 3;
        return (x >> 6) * 4096 + ((blk16s(bx, 0) ^ (kind == GL_16SZ ? 0x10u : 0)) * 128) +
               (((x >> 3) & 1) + ((x & 1) << 1) + ((x & 2) << 2) + ((x & 4) << 2));
    case GL_8: return (x >> 7) * 8192 + blk32((x >> 4) & 7, 0) * 256;
    default: return (x >> 7) * 16384 + blk16((x >> 5) & 3, 0) * 512;
    }
}

static uint32_t ypart(int kind, uint32_t bw, uint32_t y) {
    uint32_t by;
    switch (kind) {
    case GL_32: case GL_32Z:
        by = (y >> 3) & 3;
        return (y >> 5) * bw * 2048 + ((blk32(0, by) ^ (kind == GL_32Z ? 0x08u : 0)) * 64) +
               (((y >> 1) & 3) * 16 + ((y & 1) << 1));
    case GL_16: case GL_16Z:
        by = (y >> 3) & 7;
        return (y >> 6) * bw * 4096 + ((blk16(0, by) ^ (kind == GL_16Z ? 0x10u : 0)) * 128) +
               (((y >> 1) & 3) * 32 + ((y & 1) << 2));
    case GL_16S: case GL_16SZ:
        by = (y >> 3) & 7;
        return (y >> 6) * bw * 4096 + ((blk16s(0, by) ^ (kind == GL_16SZ ? 0x08u : 0)) * 128) +
               (((y >> 1) & 3) * 32 + ((y & 1) << 2));
    case GL_8: return (y >> 6) * (bw >> 1) * 8192 + blk32(0, (y >> 4) & 3) * 256;
    default: return (y >> 7) * (bw >> 1) * 16384 + blk16(0, (y >> 4) & 7) * 512;
    }
}

const uint32_t *gs_ytab(int kind, uint32_t bw) {
    bw &= 63;
    uint32_t *t = g_gs_ytab[kind][bw];
    if (!t) {
        t = (uint32_t *)malloc(2048 * sizeof *t);
        for (uint32_t y = 0; y < 2048; y++) t[y] = ypart(kind, bw, y);
        g_gs_ytab[kind][bw] = t;
    }
    return t;
}

const uint8_t (*gs_col8(void))[16] { return g_gs_col8; }
const uint16_t (*gs_col4(void))[32] { return g_gs_col4; }

int gs_layout_of(uint32_t psm) {
    switch (psm) {
    case PSMCT32: case PSMCT24: case PSMT8H: case PSMT4HL: case PSMT4HH: return GL_32;
    case PSMZ32: case PSMZ24: return GL_32Z;
    case PSMCT16: return GL_16;
    case PSMCT16S: return GL_16S;
    case PSMZ16: return GL_16Z;
    case PSMZ16S: return GL_16SZ;
    case PSMT8: return GL_8;
    default: return GL_4;
    }
}

/* builds the x tables and checks the separable form against the reference
 * address functions; returns the number of mismatches (0 expected) */
int gs_tables_init(void) {
    for (int k = 0; k < GL_COUNT; k++)
        for (uint32_t x = 0; x < 2048; x++) g_gs_xtab[k][x] = xpart(k, x);
    int bad = 0;
    static const uint32_t psms[] = {PSMCT32, PSMZ32, PSMCT16, PSMCT16S, PSMZ16, PSMZ16S, PSMT8, PSMT4};
    for (int i = 0; i < 8; i++) {
        uint32_t psm = psms[i];
        int k = gs_layout_of(psm);
        for (uint32_t bw = 2; bw <= 16; bw += 2) {
            const uint32_t *yt = gs_ytab(k, bw);
            for (uint32_t y = 0; y < 512; y += 7)
                for (uint32_t x = 0; x < 1024; x += 5) {
                    uint32_t bp = 0x40, ref, got = bp * (k <= GL_32Z ? 64 : k <= GL_16SZ ? 128 : k == GL_8 ? 256 : 512)
                                                  + yt[y] + g_gs_xtab[k][x];
                    switch (k) {
                    case GL_32: case GL_32Z: ref = gs_addr32(bp, bw, x, y, k == GL_32Z); got &= GS_VRAM_WORDS - 1; break;
                    case GL_8: ref = gs_addr8(bp, bw, x, y); got = (got + g_gs_col8[y & 15][x & 15]) & (GS_VRAM_WORDS * 4 - 1); break;
                    case GL_4: ref = gs_addr4(bp, bw, x, y); got = (got + g_gs_col4[y & 15][x & 31]) & (GS_VRAM_WORDS * 8 - 1); break;
                    default: ref = gs_addr16(bp, bw, x, y, k == GL_16S || k == GL_16SZ, k == GL_16Z || k == GL_16SZ);
                             got &= GS_VRAM_WORDS * 2 - 1; break;
                    }
                    if (ref != got) bad++;
                }
        }
    }
    return bad;
}

/* ---- pixel access in a storage mode ----------------------------------------------- */
uint32_t gs_read_pixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    switch (psm) {
    case PSMCT32: case PSMCT24: case PSMT8H: case PSMT4HL: case PSMT4HH:
        return g_gs_vram[gs_addr32(bp, bw, x, y, 0)];
    case PSMZ32: case PSMZ24:
        return g_gs_vram[gs_addr32(bp, bw, x, y, 1)];
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: {
        uint32_t a = gs_addr16(bp, bw, x, y, psm == PSMCT16S || psm == PSMZ16S, psm >= PSMZ32);
        return ((const uint16_t *)g_gs_vram)[a];
    }
    case PSMT8:
        return ((const uint8_t *)g_gs_vram)[gs_addr8(bp, bw, x, y)];
    case PSMT4: {
        uint32_t a = gs_addr4(bp, bw, x, y);
        return (((const uint8_t *)g_gs_vram)[a >> 1] >> ((a & 1) * 4)) & 15;
    }
    default:
        return 0;
    }
}

void gs_write_pixel(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t v) {
    switch (psm) {
    case PSMCT32:
        g_gs_vram[gs_addr32(bp, bw, x, y, 0)] = v;
        break;
    case PSMZ32:
        g_gs_vram[gs_addr32(bp, bw, x, y, 1)] = v;
        break;
    case PSMCT24: case PSMZ24: {
        uint32_t *p = &g_gs_vram[gs_addr32(bp, bw, x, y, psm == PSMZ24)];
        *p = (*p & 0xFF000000u) | (v & 0x00FFFFFFu);
        break;
    }
    case PSMT8H: {
        uint32_t *p = &g_gs_vram[gs_addr32(bp, bw, x, y, 0)];
        *p = (*p & 0x00FFFFFFu) | (v << 24);
        break;
    }
    case PSMT4HL: {
        uint32_t *p = &g_gs_vram[gs_addr32(bp, bw, x, y, 0)];
        *p = (*p & 0xF0FFFFFFu) | ((v & 15) << 24);
        break;
    }
    case PSMT4HH: {
        uint32_t *p = &g_gs_vram[gs_addr32(bp, bw, x, y, 0)];
        *p = (*p & 0x0FFFFFFFu) | ((v & 15) << 28);
        break;
    }
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: {
        uint32_t a = gs_addr16(bp, bw, x, y, psm == PSMCT16S || psm == PSMZ16S, psm >= PSMZ32);
        ((uint16_t *)g_gs_vram)[a] = (uint16_t)v;
        break;
    }
    case PSMT8:
        ((uint8_t *)g_gs_vram)[gs_addr8(bp, bw, x, y)] = (uint8_t)v;
        break;
    case PSMT4: {
        uint32_t a = gs_addr4(bp, bw, x, y);
        uint8_t *p = &((uint8_t *)g_gs_vram)[a >> 1];
        if (a & 1) *p = (uint8_t)((*p & 0x0F) | ((v & 15) << 4));
        else *p = (uint8_t)((*p & 0xF0) | (v & 15));
        break;
    }
    default:
        break;
    }
}

int gs_psm_bits(uint32_t psm) {
    switch (psm) {
    case PSMCT32: case PSMZ32: return 32;
    case PSMCT24: case PSMZ24: return 24;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: return 16;
    case PSMT8: case PSMT8H: return 8;
    case PSMT4: case PSMT4HL: case PSMT4HH: return 4;
    default: return 32;
    }
}

uint32_t gs_debug_read(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y) {
    gs_flush();
    return gs_read_pixel(psm, bp, bw, x, y);
}

