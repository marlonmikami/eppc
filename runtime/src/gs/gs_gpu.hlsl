// The GS in compute shaders (docs/GPU_RENDERER.md). A port of the software
// GS (gs.c / gs_mem.c / gs_internal.h): local memory is a 4 MB buffer with
// the hardware layouts, so textures, CLUTs and render targets can alias the
// same memory exactly as on the PS2. Keep the two in step: the software GS is
// the reference (EP_GS_GPU_CHECK compares them).
//
// Drawing: the screen is cut into 16x16 tiles; one thread group per tile,
// one thread per pixel, walking the tile's primitives in submission order.
// A batch only contains primitives that cannot see each other's results
// through memory other than their own pixel (the C side splits batches).

#define GS_VRAM_WORDS (1u << 20)

#define PSMCT32 0x00
#define PSMCT24 0x01
#define PSMCT16 0x02
#define PSMCT16S 0x0A
#define PSMT8 0x13
#define PSMT4 0x14
#define PSMT8H 0x1B
#define PSMT4HL 0x24
#define PSMT4HH 0x2C
#define PSMZ32 0x30
#define PSMZ24 0x31
#define PSMZ16 0x32
#define PSMZ16S 0x3A

RWByteAddressBuffer vram : register(u0);
RWStructuredBuffer<uint> cluts : register(u1);       // 512 entries (16 bits each) per slot
RWTexture2D<unorm float4> display : register(u2);
ByteAddressBuffer shadow : register(t0);             // snapshot of vram for feedback primitives
StructuredBuffer<uint> prims : register(t1);         // PRIM_WORDS per primitive
StructuredBuffer<uint4> tiles : register(t2);        // tx, ty, first list entry, count
StructuredBuffer<uint> tile_list : register(t3);     // primitive indices
StructuredBuffer<uint> data : register(t4);          // upload pixels / clut load descriptors

cbuffer Params : register(b0) {
    uint p_base;       // first primitive word / data word
    uint p_tile_base;
    uint p_list_base;
    uint p_count;
    uint4 p_a;         // per-kernel parameters
    uint4 p_b;
};

#define PRIM_WORDS 96

// ---- addresses (gs_mem.c) -------------------------------------------------
static const uint col8[256] = {
    0, 4, 16, 20, 32, 36, 48, 52, 2, 6, 18, 22, 34, 38, 50, 54,
    8, 12, 24, 28, 40, 44, 56, 60, 10, 14, 26, 30, 42, 46, 58, 62,
    33, 37, 49, 53, 1, 5, 17, 21, 35, 39, 51, 55, 3, 7, 19, 23,
    41, 45, 57, 61, 9, 13, 25, 29, 43, 47, 59, 63, 11, 15, 27, 31,
    96, 100, 112, 116, 64, 68, 80, 84, 98, 102, 114, 118, 66, 70, 82, 86,
    104, 108, 120, 124, 72, 76, 88, 92, 106, 110, 122, 126, 74, 78, 90, 94,
    65, 69, 81, 85, 97, 101, 113, 117, 67, 71, 83, 87, 99, 103, 115, 119,
    73, 77, 89, 93, 105, 109, 121, 125, 75, 79, 91, 95, 107, 111, 123, 127,
    128, 132, 144, 148, 160, 164, 176, 180, 130, 134, 146, 150, 162, 166, 178, 182,
    136, 140, 152, 156, 168, 172, 184, 188, 138, 142, 154, 158, 170, 174, 186, 190,
    161, 165, 177, 181, 129, 133, 145, 149, 163, 167, 179, 183, 131, 135, 147, 151,
    169, 173, 185, 189, 137, 141, 153, 157, 171, 175, 187, 191, 139, 143, 155, 159,
    224, 228, 240, 244, 192, 196, 208, 212, 226, 230, 242, 246, 194, 198, 210, 214,
    232, 236, 248, 252, 200, 204, 216, 220, 234, 238, 250, 254, 202, 206, 218, 222,
    193, 197, 209, 213, 225, 229, 241, 245, 195, 199, 211, 215, 227, 231, 243, 247,
    201, 205, 217, 221, 233, 237, 249, 253, 203, 207, 219, 223, 235, 239, 251, 255};

static const uint col4[512] = {
    0, 8, 32, 40, 64, 72, 96, 104, 2, 10, 34, 42, 66, 74, 98, 106, 4, 12, 36, 44, 68, 76, 100, 108, 6, 14, 38, 46, 70, 78, 102, 110,
    16, 24, 48, 56, 80, 88, 112, 120, 18, 26, 50, 58, 82, 90, 114, 122, 20, 28, 52, 60, 84, 92, 116, 124, 22, 30, 54, 62, 86, 94, 118, 126,
    65, 73, 97, 105, 1, 9, 33, 41, 67, 75, 99, 107, 3, 11, 35, 43, 69, 77, 101, 109, 5, 13, 37, 45, 71, 79, 103, 111, 7, 15, 39, 47,
    81, 89, 113, 121, 17, 25, 49, 57, 83, 91, 115, 123, 19, 27, 51, 59, 85, 93, 117, 125, 21, 29, 53, 61, 87, 95, 119, 127, 23, 31, 55, 63,
    192, 200, 224, 232, 128, 136, 160, 168, 194, 202, 226, 234, 130, 138, 162, 170, 196, 204, 228, 236, 132, 140, 164, 172, 198, 206, 230, 238, 134, 142, 166, 174,
    208, 216, 240, 248, 144, 152, 176, 184, 210, 218, 242, 250, 146, 154, 178, 186, 212, 220, 244, 252, 148, 156, 180, 188, 214, 222, 246, 254, 150, 158, 182, 190,
    129, 137, 161, 169, 193, 201, 225, 233, 131, 139, 163, 171, 195, 203, 227, 235, 133, 141, 165, 173, 197, 205, 229, 237, 135, 143, 167, 175, 199, 207, 231, 239,
    145, 153, 177, 185, 209, 217, 241, 249, 147, 155, 179, 187, 211, 219, 243, 251, 149, 157, 181, 189, 213, 221, 245, 253, 151, 159, 183, 191, 215, 223, 247, 255,
    256, 264, 288, 296, 320, 328, 352, 360, 258, 266, 290, 298, 322, 330, 354, 362, 260, 268, 292, 300, 324, 332, 356, 364, 262, 270, 294, 302, 326, 334, 358, 366,
    272, 280, 304, 312, 336, 344, 368, 376, 274, 282, 306, 314, 338, 346, 370, 378, 276, 284, 308, 316, 340, 348, 372, 380, 278, 286, 310, 318, 342, 350, 374, 382,
    321, 329, 353, 361, 257, 265, 289, 297, 323, 331, 355, 363, 259, 267, 291, 299, 325, 333, 357, 365, 261, 269, 293, 301, 327, 335, 359, 367, 263, 271, 295, 303,
    337, 345, 369, 377, 273, 281, 305, 313, 339, 347, 371, 379, 275, 283, 307, 315, 341, 349, 373, 381, 277, 285, 309, 317, 343, 351, 375, 383, 279, 287, 311, 319,
    448, 456, 480, 488, 384, 392, 416, 424, 450, 458, 482, 490, 386, 394, 418, 426, 452, 460, 484, 492, 388, 396, 420, 428, 454, 462, 486, 494, 390, 398, 422, 430,
    464, 472, 496, 504, 400, 408, 432, 440, 466, 474, 498, 506, 402, 410, 434, 442, 468, 476, 500, 508, 404, 412, 436, 444, 470, 478, 502, 510, 406, 414, 438, 446,
    385, 393, 417, 425, 449, 457, 481, 489, 387, 395, 419, 427, 451, 459, 483, 491, 389, 397, 421, 429, 453, 461, 485, 493, 391, 399, 423, 431, 455, 463, 487, 495,
    401, 409, 433, 441, 465, 473, 497, 505, 403, 411, 435, 443, 467, 475, 499, 507, 405, 413, 437, 445, 469, 477, 501, 509, 407, 415, 439, 447, 471, 479, 503, 511};

uint blk32(uint bx, uint by) { return (bx & 1) | ((by & 1) << 1) | ((bx & 2) << 1) | ((by & 2) << 2) | ((bx & 4) << 2); }
uint blk16(uint bx, uint by) { return (by & 1) | ((bx & 1) << 1) | ((by & 2) << 1) | ((bx & 2) << 2) | ((by & 4) << 2); }
uint blk16s(uint bx, uint by) { return (by & 1) | ((bx & 1) << 1) | (by & 4) | ((by & 2) << 2) | ((bx & 2) << 3); }
uint colp32(uint x, uint y) { return ((y >> 1) & 3) * 16 + (x & 1) + ((y & 1) << 1) + ((x & 6) << 1); }
uint colp16(uint x, uint y) { return ((y >> 1) & 3) * 32 + ((x >> 3) & 1) + ((x & 1) << 1) + ((y & 1) << 2) + ((x & 2) << 2) + ((x & 4) << 2); }

uint addr32(uint bp, uint bw, uint x, uint y, bool zf) {
    uint page = (y >> 5) * bw + (x >> 6);
    uint b = blk32((x >> 3) & 7, (y >> 3) & 3) ^ (zf ? 0x18u : 0u);
    return (page * 2048 + bp * 64 + b * 64 + colp32(x & 7, y & 7)) & (GS_VRAM_WORDS - 1);
}
uint addr16(uint bp, uint bw, uint x, uint y, bool s, bool zf) {
    uint page = (y >> 6) * bw + (x >> 6);
    uint bx = (x >> 4) & 3, by = (y >> 3) & 7;
    uint b = (s ? blk16s(bx, by) : blk16(bx, by)) ^ (zf ? 0x18u : 0u);
    return (page * 4096 + bp * 128 + b * 128 + colp16(x & 15, y & 7)) & (GS_VRAM_WORDS * 2 - 1);
}
uint addr8(uint bp, uint bw, uint x, uint y) {
    uint page = (y >> 6) * (bw >> 1) + (x >> 7);
    uint b = blk32((x >> 4) & 7, (y >> 4) & 3);
    return (page * 8192 + bp * 256 + b * 256 + col8[(y & 15) * 16 + (x & 15)]) & (GS_VRAM_WORDS * 4 - 1);
}
uint addr4(uint bp, uint bw, uint x, uint y) {
    uint page = (y >> 7) * (bw >> 1) + (x >> 7);
    uint b = blk16((x >> 5) & 3, (y >> 4) & 7);
    return (page * 16384 + bp * 512 + b * 512 + col4[(y & 15) * 32 + (x & 31)]) & (GS_VRAM_WORDS * 8 - 1);
}

int psm_kind(uint psm) {   // 0: 32-bit layout, 1: 16, 2: 8, 3: 4
    if (psm == PSMCT16 || psm == PSMCT16S || psm == PSMZ16 || psm == PSMZ16S) return 1;
    if (psm == PSMT8) return 2;
    if (psm == PSMT4) return 3;
    return 0;
}

// address in the layout's units (words, halfwords, bytes, nibbles)
uint psm_addr(uint psm, uint bp, uint bw, uint x, uint y) {
    x &= 2047; y &= 2047;
    switch (psm_kind(psm)) {
    case 0: return addr32(bp, bw, x, y, psm == PSMZ32 || psm == PSMZ24);
    case 1: return addr16(bp, bw, x, y, psm == PSMCT16S || psm == PSMZ16S, psm >= PSMZ32);
    case 2: return addr8(bp, bw, x, y);
    default: return addr4(bp, bw, x, y);
    }
}

uint word_at(bool from_shadow, uint w) { return from_shadow ? shadow.Load(w * 4) : vram.Load(w * 4); }

// raw stored value (the whole word for the 32-bit-layout formats)
uint read_raw(uint psm, uint bp, uint bw, uint x, uint y, bool from_shadow) {
    uint a = psm_addr(psm, bp, bw, x, y);
    switch (psm_kind(psm)) {
    case 0: return word_at(from_shadow, a);
    case 1: return (word_at(from_shadow, a >> 1) >> ((a & 1) * 16)) & 0xFFFF;
    case 2: return (word_at(from_shadow, a >> 2) >> ((a & 3) * 8)) & 0xFF;
    default: return (word_at(from_shadow, a >> 3) >> ((a & 7) * 4)) & 15;
    }
}

void masked_word(uint w, uint mask, uint v) {
    // other bits of the word may belong to another thread's pixel: atomic
    uint dummy;
    vram.InterlockedAnd(w * 4, ~mask, dummy);
    vram.InterlockedOr(w * 4, v & mask, dummy);
}

// gs_surf_write / gs_write_pixel
void write_px(uint psm, uint bp, uint bw, uint x, uint y, uint v) {
    uint a = psm_addr(psm, bp, bw, x, y);
    switch (psm) {
    case PSMCT32: case PSMZ32: vram.Store(a * 4, v); break;
    case PSMCT24: case PSMZ24: vram.Store(a * 4, (vram.Load(a * 4) & 0xFF000000u) | (v & 0x00FFFFFFu)); break;
    case PSMT8H: vram.Store(a * 4, (vram.Load(a * 4) & 0x00FFFFFFu) | (v << 24)); break;
    case PSMT4HL: vram.Store(a * 4, (vram.Load(a * 4) & 0xF0FFFFFFu) | ((v & 15) << 24)); break;
    case PSMT4HH: vram.Store(a * 4, (vram.Load(a * 4) & 0x0FFFFFFFu) | ((v & 15) << 28)); break;
    case PSMT8: masked_word(a >> 2, 0xFFu << ((a & 3) * 8), (v & 0xFF) << ((a & 3) * 8)); break;
    case PSMT4: masked_word(a >> 3, 0xFu << ((a & 7) * 4), (v & 15) << ((a & 7) * 4)); break;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
        masked_word(a >> 1, 0xFFFFu << ((a & 1) * 16), (v & 0xFFFF) << ((a & 1) * 16)); break;
    default: break;
    }
}

// ---- primitive record (matches GpuPrim in gs_gpu.c) ------------------------
struct Prim {
    uint fbp, fbw, fpsm, fbmsk;
    uint zbp, zpsm, zmsk, test;
    int scax0, scax1, scay0, scay1;
    uint alpha, flags, tbp, tbw;
    uint tpsm, tw, th, texmode;
    int minu, maxu, minv, maxv;
    uint texa, fogcol, clut, type;
    int bx0, by0, bx1, by1;
};
// flags
#define F_ABE 1u
#define F_PABE 2u
#define F_FBA 4u
#define F_COLCLAMP 8u
#define F_FGE 16u
#define F_TME 32u
#define F_FST 64u
#define F_GOURAUD 128u
#define F_SHADOW 256u
#define F_ZCONST 512u
#define F_BIG 1024u

uint pw(uint p, uint k) { return prims[p_base + p * PRIM_WORDS + k]; }
float pf(uint p, uint k) { return asfloat(pw(p, k)); }
int pi(uint p, uint k) { return asint(pw(p, k)); }

Prim load_prim(uint p) {
    Prim P;
    P.fbp = pw(p, 0); P.fbw = pw(p, 1); P.fpsm = pw(p, 2); P.fbmsk = pw(p, 3);
    P.zbp = pw(p, 4); P.zpsm = pw(p, 5); P.zmsk = pw(p, 6); P.test = pw(p, 7);
    P.scax0 = pi(p, 8); P.scax1 = pi(p, 9); P.scay0 = pi(p, 10); P.scay1 = pi(p, 11);
    P.alpha = pw(p, 12); P.flags = pw(p, 13); P.tbp = pw(p, 14); P.tbw = pw(p, 15);
    P.tpsm = pw(p, 16); P.tw = pw(p, 17); P.th = pw(p, 18); P.texmode = pw(p, 19);
    P.minu = pi(p, 20); P.maxu = pi(p, 21); P.minv = pi(p, 22); P.maxv = pi(p, 23);
    P.texa = pw(p, 24); P.fogcol = pw(p, 25); P.clut = pw(p, 26); P.type = pw(p, 27);
    P.bx0 = pi(p, 28); P.by0 = pi(p, 29); P.bx1 = pi(p, 30); P.by1 = pi(p, 31);
    return P;
}
// words 32..95 depend on the type (see gs_gpu.c, GpuPrim)

int clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

// ---- textures --------------------------------------------------------------
uint expand16(uint c, uint texa) {
    uint r = (c & 31) << 3, g = ((c >> 5) & 31) << 3, b = ((c >> 10) & 31) << 3;
    uint aem = (texa >> 8) & 1, ta0 = texa & 255, ta1 = (texa >> 16) & 255;
    uint a = (c & 0x8000) ? ta1 : ((aem != 0 && (c & 0x7FFF) == 0) ? 0 : ta0);
    return r | (g << 8) | (b << 16) | (a << 24);
}

uint clut_lookup(uint slot, uint idx, uint cpsm, uint csa, bool t4, uint texa) {
    uint base = slot * 512;
    if (cpsm == 0) {
        uint k = t4 ? ((csa & 15) * 16 + idx) & 255 : idx & 255;
        return (cluts[base + k] & 0xFFFF) | ((cluts[base + 256 + k] & 0xFFFF) << 16);
    }
    uint k2 = t4 ? (csa * 16 + idx) & 511 : idx & 255;
    return expand16(cluts[base + k2] & 0xFFFF, texa);
}

int wrap_c(int u, uint size, uint mode, int mn, int mx) {
    int s = (int)size;
    switch (mode) {
    case 0: return u & (s - 1);
    case 1: return u < 0 ? 0 : u >= s ? s - 1 : u;
    case 2: return u < mn ? mn : u > mx ? mx : u;
    default: return (u & mn) | mx;
    }
}

uint tex_texel(Prim P, int u, int v) {
    uint c = read_raw(P.tpsm, P.tbp, P.tbw, (uint)u, (uint)v, (P.flags & F_SHADOW) != 0);
    uint cpsm = (P.texmode >> 4) & 15, csa = (P.texmode >> 8) & 31;
    switch (P.tpsm) {
    case PSMCT32: return c;
    case PSMCT24: {
        uint aem = (P.texa >> 8) & 1, ta0 = P.texa & 255;
        uint a = (aem != 0 && (c & 0xFFFFFF) == 0) ? 0 : ta0;
        return (c & 0xFFFFFF) | (a << 24);
    }
    case PSMCT16: case PSMCT16S: return expand16(c, P.texa);
    case PSMT8: return clut_lookup(P.clut, c, cpsm, csa, false, P.texa);
    case PSMT8H: return clut_lookup(P.clut, c >> 24, cpsm, csa, false, P.texa);
    case PSMT4: return clut_lookup(P.clut, c, cpsm, csa, true, P.texa);
    case PSMT4HL: return clut_lookup(P.clut, (c >> 24) & 15, cpsm, csa, true, P.texa);
    case PSMT4HH: return clut_lookup(P.clut, c >> 28, cpsm, csa, true, P.texa);
    default: return c;
    }
}

uint lerp4(uint c0, uint c1, uint w) {
    uint iw = 256 - w;
    uint rb = (((c0 & 0x00FF00FFu) * iw + (c1 & 0x00FF00FFu) * w + 0x00800080u) >> 8) & 0x00FF00FFu;
    uint ag = ((((c0 >> 8) & 0x00FF00FFu) * iw + ((c1 >> 8) & 0x00FF00FFu) * w + 0x00800080u)) & 0xFF00FF00u;
    return rb | ag;
}

uint tex_sample(Prim P, float fu, float fv) {
    uint wms = (P.texmode >> 14) & 3, wmt = (P.texmode >> 16) & 3;
    if (((P.texmode >> 13) & 1) == 0) {
        int u = wrap_c((int)floor(fu), P.tw, wms, P.minu, P.maxu), v = wrap_c((int)floor(fv), P.th, wmt, P.minv, P.maxv);
        return tex_texel(P, u, v);
    }
    precise float gu = fu - 0.5f, gv = fv - 0.5f;
    precise float bu = floor(gu), bv = floor(gv);
    int u0 = (int)bu, v0 = (int)bv;
    precise float fwu = (gu - bu) * 256.0f + 0.5f, fwv = (gv - bv) * 256.0f + 0.5f;
    uint wu = (uint)fwu, wv = (uint)fwv;
    int ua = wrap_c(u0, P.tw, wms, P.minu, P.maxu), ub = wrap_c(u0 + 1, P.tw, wms, P.minu, P.maxu);
    int va = wrap_c(v0, P.th, wmt, P.minv, P.maxv), vb = wrap_c(v0 + 1, P.th, wmt, P.minv, P.maxv);
    uint c00 = tex_texel(P, ua, va), c10 = tex_texel(P, ub, va);
    uint c01 = tex_texel(P, ua, vb), c11 = tex_texel(P, ub, vb);
    return lerp4(lerp4(c00, c10, wu), lerp4(c01, c11, wu), wv);
}

// ---- the pixel pipeline (gs.c: pixel) --------------------------------------------
uint fb_read(Prim P, int x, int y) {
    uint c = read_raw(P.fpsm, P.fbp, P.fbw, (uint)x, (uint)y, false);
    switch (P.fpsm) {
    case PSMCT24: case PSMZ24: return (c & 0xFFFFFF) | 0x80000000u;
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S:
        return ((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19) | ((c & 0x8000) ? 0x80000000u : 0);
    default: return c;
    }
}

void pixel(Prim P, int x, int y, uint z, float r, float g, float b, float a, float tu, float tv, float fog) {
    if (x < P.scax0 || x > P.scax1 || y < P.scay0 || y > P.scay1) return;
    int cr = (int)r, cg = (int)g, cb = (int)b, ca = (int)a;
    if (P.flags & F_TME) {
        uint t = tex_sample(P, tu, tv);
        int tr = t & 255, tg = (t >> 8) & 255, tb = (t >> 16) & 255, ta = (t >> 24) & 255;
        uint tfx = P.texmode & 3, tcc = (P.texmode >> 2) & 1;
        if (tfx == 0) {
            cr = clamp255((tr * cr) >> 7); cg = clamp255((tg * cg) >> 7); cb = clamp255((tb * cb) >> 7);
            if (tcc) ca = clamp255((ta * ca) >> 7);
        } else if (tfx == 1) {
            cr = tr; cg = tg; cb = tb;
            if (tcc) ca = ta;
        } else if (tfx == 2) {
            cr = clamp255(((tr * cr) >> 7) + ca); cg = clamp255(((tg * cg) >> 7) + ca);
            cb = clamp255(((tb * cb) >> 7) + ca);
            if (tcc) ca = clamp255(ta + ca);
        } else {
            cr = clamp255(((tr * cr) >> 7) + ca); cg = clamp255(((tg * cg) >> 7) + ca);
            cb = clamp255(((tb * cb) >> 7) + ca);
            if (tcc) ca = ta;
        }
    }
    if (P.flags & F_FGE) {
        int f = (int)fog;
        cr = (f * cr + (255 - f) * (int)(P.fogcol & 255)) >> 8;
        cg = (f * cg + (255 - f) * (int)((P.fogcol >> 8) & 255)) >> 8;
        cb = (f * cb + (255 - f) * (int)((P.fogcol >> 16) & 255)) >> 8;
    }
    bool write_fb = true, write_z = P.zmsk == 0, write_alpha = true;
    uint ate = P.test & 1, atst = (P.test >> 1) & 7, aref = (P.test >> 4) & 255, afail = (P.test >> 12) & 3;
    if (ate) {
        bool ok;
        switch (atst) {
        case 0: ok = false; break;
        case 1: ok = true; break;
        case 2: ok = ca < (int)aref; break;
        case 3: ok = ca <= (int)aref; break;
        case 4: ok = ca == (int)aref; break;
        case 5: ok = ca >= (int)aref; break;
        case 6: ok = ca > (int)aref; break;
        default: ok = ca != (int)aref; break;
        }
        if (!ok) {
            if (afail == 0) return;
            if (afail == 1) write_z = false;
            else if (afail == 2) write_fb = false;
            else { write_z = false; write_alpha = false; }
        }
    }
    uint dst = 0;
    bool have_dst = false;
    uint date = (P.test >> 14) & 1, datm = (P.test >> 15) & 1;
    if (date && (P.fpsm == PSMCT32 || P.fpsm == PSMCT16 || P.fpsm == PSMCT16S)) {
        dst = fb_read(P, x, y); have_dst = true;
        if (((dst >> 31) & 1) != datm) return;
    }
    uint zte = (P.test >> 16) & 1, ztst = (P.test >> 17) & 3;
    if (zte) {
        uint zmax = P.zpsm == PSMZ32 ? 0xFFFFFFFFu : P.zpsm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
        if (z > zmax) z = zmax;
        if (ztst != 1) {
            if (ztst == 0) return;
            uint cur = read_raw(P.zpsm, P.zbp, P.fbw, (uint)x, (uint)y, false);
            if (P.zpsm == PSMZ24) cur &= 0xFFFFFF;
            if (ztst == 2 ? z < cur : z <= cur) return;
        }
    }
    if (write_fb) {
        bool abe = (P.flags & F_ABE) != 0;
        if (!have_dst && (abe || P.fbmsk != 0)) { dst = fb_read(P, x, y); have_dst = true; }
        bool colclamp = (P.flags & F_COLCLAMP) != 0;
        if (abe && (!(P.flags & F_PABE) || ca >= 0x80)) {
            int dr = dst & 255, dg = (dst >> 8) & 255, db = (dst >> 16) & 255, da = (dst >> 24) & 255;
            uint ba = P.alpha & 3, bb = (P.alpha >> 2) & 3, bc = (P.alpha >> 4) & 3, bd = (P.alpha >> 6) & 3;
            int fix = (P.alpha >> 8) & 255;
            int sel_c = bc == 0 ? ca : bc == 1 ? da : fix;
            int3 cs = int3(cr, cg, cb), cd = int3(dr, dg, db), zero = int3(0, 0, 0);
            int3 A = ba == 0 ? cs : ba == 1 ? cd : zero;
            int3 B = bb == 0 ? cs : bb == 1 ? cd : zero;
            int3 D = bd == 0 ? cs : bd == 1 ? cd : zero;
            int3 o = (((A - B) * sel_c) >> 7) + D;
            if (colclamp) o = clamp(o, 0, 255); else o &= 255;
            cr = o.x; cg = o.y; cb = o.z;
        } else if (!colclamp) {
            cr &= 255; cg &= 255; cb &= 255;
        }
        uint out_a = (uint)ca & 255;
        if (P.flags & F_FBA) out_a |= 0x80;
        uint col = (uint)cr | ((uint)cg << 8) | ((uint)cb << 16) | (out_a << 24);
        uint mask = P.fbmsk;
        if (!write_alpha) mask |= 0xFF000000u;
        if (mask) col = (col & ~mask) | (dst & mask);
        switch (P.fpsm) {
        case PSMCT32: case PSMZ32: write_px(P.fpsm, P.fbp, P.fbw, (uint)x, (uint)y, col); break;
        case PSMCT24: case PSMZ24: write_px(P.fpsm, P.fbp, P.fbw, (uint)x, (uint)y, col & 0xFFFFFF); break;
        default: {
            uint c16 = ((col >> 3) & 31) | (((col >> 11) & 31) << 5) | (((col >> 19) & 31) << 10) | ((col >> 31) << 15);
            write_px(P.fpsm, P.fbp, P.fbw, (uint)x, (uint)y, c16);
            break;
        }
        }
    }
    if (zte && write_z) write_px(P.zpsm, P.zbp, P.fbw, (uint)x, (uint)y, z);
}


// ---- primitives -------------------------------------------------------------------
// Words 32..95 per type, written by gs_gpu.c:
//  sprite:   x0 y0 x1 y1 (12.4, sorted) u0 v0 u1 v1 (texels) z r g b a f 1/dx 1/dy
//  point:    z r g b a tu tv f           (lines are expanded into points)
//  triangle: 3 vertices of 13 words (x y z r g b a s t q u v f) in drawing
//            order, flat r g b a, 1/area, edge functions at the bounding box
//            origin c[3], their x steps sx[3] and y steps sy[3], top-left bits
#define T_V 32
#define T_FLAT 71
#define T_INV 75
#define T_C 76
#define T_SX 79
#define T_SY 82
#define T_TL 85
#define VZ 2
#define VR 3
#define VG 4
#define VB 5
#define VA 6
#define VS 7
#define VT 8
#define VQ 9
#define VU 10
#define VV 11
#define VF 12

void draw_sprite(uint p, Prim P, int x, int y) {
    int x0 = pi(p, 32), y0 = pi(p, 33), x1 = pi(p, 34), y1 = pi(p, 35);
    float u0 = pf(p, 36), v0 = pf(p, 37), u1 = pf(p, 38), v1 = pf(p, 39);
    float idx = pf(p, 46), idy = pf(p, 47);     // 1/dx, 1/dy from the CPU (as gs.c)
    precise float tu = 0;
    if (P.flags & F_TME) {
        precise float fx = (float)(x * 16 - x0) * idx;
        tu = u0 + (u1 - u0) * fx;
    }
    precise float fy = (float)(y * 16 - y0) * idy;
    precise float tv = v0 + (v1 - v0) * fy;
    pixel(P, x, y, pw(p, 40), pf(p, 41), pf(p, 42), pf(p, 43), pf(p, 44), tu, tv, pf(p, 45));
}

void draw_point(uint p, Prim P, int x, int y) {
    pixel(P, x, y, pw(p, 32), pf(p, 33), pf(p, 34), pf(p, 35), pf(p, 36), pf(p, 37), pf(p, 38), pf(p, 39));
}

float tv_f(uint p, uint k, uint f) { return pf(p, T_V + 13 * k + f); }

void draw_triangle(uint p, Prim P, int x, int y) {
    int dx = x - P.bx0, dy = y - P.by0;
    uint tl = pw(p, T_TL);
    precise float b0, b1, b2;
    float inv = pf(p, T_INV);
    if (P.flags & F_BIG) {
        // edge values too large for 32 bits: floats (inexact on the edges)
        float w0 = pf(p, T_C + 0) + pf(p, T_SX + 0) * dx + pf(p, T_SY + 0) * dy;
        float w1 = pf(p, T_C + 1) + pf(p, T_SX + 1) * dx + pf(p, T_SY + 1) * dy;
        float w2 = pf(p, T_C + 2) + pf(p, T_SX + 2) * dx + pf(p, T_SY + 2) * dy;
        if (w0 < 0 || w1 < 0 || w2 < 0) return;
        if ((w0 == 0 && !(tl & 1)) || (w1 == 0 && !(tl & 2)) || (w2 == 0 && !(tl & 4))) return;
        b0 = w0 * inv; b1 = w1 * inv; b2 = w2 * inv;
    } else {
        int w0 = pi(p, T_C + 0) + pi(p, T_SX + 0) * dx + pi(p, T_SY + 0) * dy;
        int w1 = pi(p, T_C + 1) + pi(p, T_SX + 1) * dx + pi(p, T_SY + 1) * dy;
        int w2 = pi(p, T_C + 2) + pi(p, T_SX + 2) * dx + pi(p, T_SY + 2) * dy;
        if ((w0 | w1 | w2) < 0) return;
        if ((w0 == 0 && !(tl & 1)) || (w1 == 0 && !(tl & 2)) || (w2 == 0 && !(tl & 4))) return;
        b0 = (float)w0 * inv; b1 = (float)w1 * inv; b2 = (float)w2 * inv;
    }
    precise float r, g, b, a;
    if (P.flags & F_GOURAUD) {
        r = tv_f(p, 0, VR) * b0 + tv_f(p, 1, VR) * b1 + tv_f(p, 2, VR) * b2;
        g = tv_f(p, 0, VG) * b0 + tv_f(p, 1, VG) * b1 + tv_f(p, 2, VG) * b2;
        b = tv_f(p, 0, VB) * b0 + tv_f(p, 1, VB) * b1 + tv_f(p, 2, VB) * b2;
        a = tv_f(p, 0, VA) * b0 + tv_f(p, 1, VA) * b1 + tv_f(p, 2, VA) * b2;
    } else {
        r = pf(p, T_FLAT); g = pf(p, T_FLAT + 1); b = pf(p, T_FLAT + 2); a = pf(p, T_FLAT + 3);
    }
    uint z0 = pw(p, T_V + VZ), z;
    if (P.flags & F_ZCONST) {
        z = z0;
    } else {
        // z0 + the rounded interpolated difference, clamped like the C version
        float d1 = (float)asint(pw(p, T_V + 13 + VZ) - z0), d2 = (float)asint(pw(p, T_V + 26 + VZ) - z0);
        precise float zr = d1 * b1 + d2 * b2 + 0.5f;
        int off = (int)floor(zr);
        if (off < 0) z = (uint)(-off) > z0 ? 0 : z0 - (uint)(-off);
        else z = z0 + (uint)off < z0 ? 0xFFFFFFFFu : z0 + (uint)off;
    }
    precise float f = (P.flags & F_FGE) ? tv_f(p, 0, VF) * b0 + tv_f(p, 1, VF) * b1 + tv_f(p, 2, VF) * b2 : 0;
    precise float tu = 0, tvv = 0;
    if (P.flags & F_TME) {
        if (P.flags & F_FST) {
            tu = tv_f(p, 0, VU) * b0 + tv_f(p, 1, VU) * b1 + tv_f(p, 2, VU) * b2;
            tvv = tv_f(p, 0, VV) * b0 + tv_f(p, 1, VV) * b1 + tv_f(p, 2, VV) * b2;
        } else {
            precise float s = tv_f(p, 0, VS) * b0 + tv_f(p, 1, VS) * b1 + tv_f(p, 2, VS) * b2;
            precise float t = tv_f(p, 0, VT) * b0 + tv_f(p, 1, VT) * b1 + tv_f(p, 2, VT) * b2;
            precise float q = tv_f(p, 0, VQ) * b0 + tv_f(p, 1, VQ) * b1 + tv_f(p, 2, VQ) * b2;
            if (q == 0) q = 1e-10f;
            tu = s / q * (float)P.tw;
            tvv = t / q * (float)P.th;
        }
    }
    pixel(P, x, y, z, r, g, b, a, tu, tvv, f);
}

// ---- kernels -------------------------------------------------------------------------
[numthreads(16, 16, 1)]
void cs_draw(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID) {
    uint4 t = tiles[p_tile_base + gid.x];
    int x = (int)(t.x * 16 + tid.x), y = (int)(t.y * 16 + tid.y);
    for (uint i = 0; i < t.w; i++) {
        uint p = tile_list[p_list_base + t.z + i];
        Prim P = load_prim(p);
        if (x < P.bx0 || x > P.bx1 || y < P.by0 || y > P.by1) continue;
        if (P.type == 3) draw_triangle(p, P, x, y);
        else if (P.type == 6) draw_sprite(p, P, x, y);
        else draw_point(p, P, x, y);
    }
}

// upload: p_a = psm, bp, bw, width; p_b = x, y, pixels; data from p_base
[numthreads(256, 1, 1)]
void cs_upload(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= p_b.z) return;
    uint x = p_b.x + i % p_a.w, y = p_b.y + i / p_a.w;
    write_px(p_a.x, p_a.y, p_a.z, x, y, data[p_base + i]);
}

// local copy: p_a = src psm, bp, bw, dst psm; p_b = dst bp, bw, width, height;
// source x, y, destination x, y in p_base, p_tile_base, p_list_base, p_count
[numthreads(16, 16, 1)]
void cs_copy(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint v = read_raw(p_a.x, p_a.y, p_a.z, p_base + id.x, p_tile_base + id.y, false);
    write_px(p_a.w, p_b.x, p_b.y, p_list_base + id.x, p_count + id.y, v);
}

// CLUT loads in order, one group: p_count descriptors of 12 words from p_base
// {previous slot, slot, t8, cbp, cpsm (full PSM), csm, csa, entries, cbw, cou, cov, 0}
[numthreads(512, 1, 1)]
void cs_clut(uint3 tid : SV_GroupThreadID) {
    uint i = tid.x;
    for (uint l = 0; l < p_count; l++) {
        uint d = p_base + l * 12;
        uint prev = data[d], slot = data[d + 1], t8 = data[d + 2], cbp = data[d + 3], cpsm = data[d + 4];
        uint csm = data[d + 5], csa = data[d + 6], n = data[d + 7], cbw = data[d + 8], cou = data[d + 9], cov = data[d + 10];
        cluts[slot * 512 + i] = cluts[prev * 512 + i];
        DeviceMemoryBarrierWithGroupSync();
        if (i < n) {
            if (csm == 0) {
                uint x, y;
                if (t8) {
                    uint q = (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
                    x = q & 15; y = q >> 4;
                } else {
                    x = i & 7; y = i >> 3;
                }
                uint c = read_raw(cpsm, cbp, 1, x, y, false);
                if (cpsm == PSMCT32) {
                    uint k = t8 ? i : ((csa & 15) * 16 + i);
                    cluts[slot * 512 + (k & 255)] = c & 0xFFFF;
                    cluts[slot * 512 + 256 + (k & 255)] = c >> 16;
                } else {
                    uint k2 = t8 ? i : (csa * 16 + i);
                    cluts[slot * 512 + (k2 & 511)] = c & 0xFFFF;
                }
            } else {
                cluts[slot * 512 + (i & 511)] = read_raw(cpsm, cbp, cbw, cou + i, cov, false);
            }
        }
        DeviceMemoryBarrierWithGroupSync();
    }
}

// the displayed picture: p_a = fbp, fbw, psm, x; p_b = y, width, height
[numthreads(16, 16, 1)]
void cs_display(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.y || id.y >= p_b.z) return;
    uint c = read_raw(p_a.z, p_a.x, p_a.y, p_a.w + id.x, p_b.x + id.y, false);
    if (p_a.z == PSMCT16 || p_a.z == PSMCT16S)
        c = ((c & 31) << 3) | (((c >> 5) & 31) << 11) | (((c >> 10) & 31) << 19);
    display[id.xy] = float4(c & 255, (c >> 8) & 255, (c >> 16) & 255, 255) / 255.0;
}
