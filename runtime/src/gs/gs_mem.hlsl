// GS local memory in compute shaders, shared by the GPU renderers
// (gs_gpu_mem.c; docs/GPU_RENDERER.md): the 4 MB buffer in the PS2 layouts,
// addresses, reads and writes, and the memory kernels (upload, local copy,
// CLUT load, display). A port of gs_mem.c: keep the two in step. The
// renderers' shaders are compiled after this file, in the same source.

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
StructuredBuffer<uint> data : register(t4);          // upload pixels / clut load descriptors
StructuredBuffer<uint> coltab : register(t5);       // column tables (see addr8, addr4)

cbuffer Params : register(b0) {
    uint p_base;       // first primitive word / data word
    uint p_tile_base;
    uint p_list_base;
    uint p_count;
    uint4 p_a;         // per-kernel parameters
    uint4 p_b;
};

// ---- addresses (gs_mem.c) -------------------------------------------------
// The 8- and 4-bit column tables (gs_mem.c g_gs_col8, g_gs_col4) live in a buffer:
// a static const array indexed at run time becomes a per-thread scratch copy in
// unoptimized bytecode (768 entries written by every thread before it draws),
// which made integrated AMD GPUs ~200 ms per frame (2026-12-10).
// coltab 0-255: the 8-bit table (16 x 16); 256-767: the 4-bit table (32 x 16).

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
    return (page * 8192 + bp * 256 + b * 256 + coltab[(y & 15) * 16 + (x & 15)]) & (GS_VRAM_WORDS * 4 - 1);
}
uint addr4(uint bp, uint bw, uint x, uint y) {
    uint page = (y >> 7) * (bw >> 1) + (x >> 7);
    uint b = blk16((x >> 5) & 3, (y >> 4) & 7);
    return (page * 16384 + bp * 512 + b * 512 + coltab[256 + (y & 15) * 32 + (x & 31)]) & (GS_VRAM_WORDS * 8 - 1);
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

// ---- memory kernels ------------------------------------------------------------------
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
