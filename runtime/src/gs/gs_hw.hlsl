// The hardware renderer (docs/HARDWARE_RENDERER.md): GS triangles and sprites
// drawn by the graphics card's own rasterizer, depth test and blender into
// render targets; textures are read from GS memory in the pixel shader (the
// same code as the exact renderer, gs_mem.hlsl). Compiled after gs_mem.hlsl:
// with GS_PS defined for the vertex and pixel shaders (GS memory read-only),
// without it for the compute kernels that move a render target between GS
// memory and its texture (load, resolve). gs_hw.c is the CPU side.

#define REC_WORDS 20
// record words (gs_hw.c, rec_of): 0 tbp, 1 tbw, 2 tpsm, 3 tw, 4 th, 5 texmode (bits 18-19:
// the direct read mode, gs_mem.hlsl Tex.direct; bit 20: a letter of the sharper font, font_texel;
// bits 21-27: a texture with sharper button prompts, prompt_texel; bit 28: big_texel),
// 6-9 minu maxu minv maxv, 10 texa, 11 clut slot, 12 flags, 13 fog colour
// (bits 24-31: where the places start in prompt_tab),
// 14 alpha test (ate | atst << 1 | aref << 4), 15 blend: FIX | C << 8 | A << 10 | B << 12 |
// D << 14 | COLCLAMP << 16 | PABE << 17, 16-18 pack_texel (texmode bit 29): the part of the texture
// its picture stands for (u0 | v0 << 16, width | height << 16), how much larger it is (float)
#define H_TME 1u
#define H_FGE 2u
#define H_GOURAUD 4u
#define H_FBA 8u
#define H_STQ 16u          // s, t, q: divided per pixel (else u, v in texels)
#define H_C_AS 32u         // blend factor C = As (else FIX)
#define H_SPRITE 64u       // u, v from the pixel position, as the exact renderer (draw_sprite)
#define H_DATE 128u        // destination alpha test: bit 7 of the destination alpha must be DATM
#define H_DATM 256u
#define H_PRE 512u         // the shader blends: (A - B) * C >> 7 (+ D unless D = Cd: the blender)
#define H_SHB 1024u        // the shader blends, all of it, with the destination from dst_snap
#define H_C16 2048u        // a 16-bit frame: a float target holding c << 3 per channel, summed
                           // without clamping, alpha 0 or 128 (gs_hw.c, "16-bit frames")
#define H_TRI 4096u        // a triangle: everything from its set-up in tris (below)
#define H_ZOUT 8192u       // the triangle's depth matters (tested or written)
#define H_FLOOR 16384u     // the four common blend forms (gs_hw.c BM_FLOOR): the shader's term
                           // is given (0.5 - 1/256) levels less (more for Cd - Cs F), so the
                           // blender's rounding to nearest gives the GS's truncation

// triangles (gs_hw.c, gs_gpu_tri_setup): TRI_WORDS per triangle, the exact renderer's
// set-up (gs_gpu.hlsl draw_triangle): 0-1 pixel box origin, 2-4 edge functions there, 5-7
// their x steps, 8-10 y steps (ints, or floats with T_BIG), 11 1/area, 12 top-left bits
// 0-2 | T_BIG | T_ZCONST | T_Z16; then per vertex (in the set-up's order) 9 words:
// z, r, g, b, a, s (or u), t (or v), q (1 with u, v), f
#define TRI_WORDS 40
#define T_BIG 8u
#define T_ZCONST 16u
#define T_Z16 32u

cbuffer Hw : register(b1) {
    float2 hw_scale;       // 2 / render target size
    uint hw_rec_base;      // first record word of this batch
    uint hw_tri_base;      // first triangle word of this batch
    uint4 hw_a;            // load depth: zpsm, zbp, bw, scale
    float hw_off;          // 0.5 / scale: the GS samples pixel (x, y) at (x, y) (docs/HIGH_RESOLUTION.md)
    uint hw_s;             // the internal resolution scale S: S x S samples per GS pixel
    float2 hw_pad;
    uint4 big_ref;         // the larger picture (picture_hi.c): two palette entries of the game's
    float4 big_dim;        // texture (index, colour); that texture's size, the mip level, its alpha
};

#ifdef GS_PS
// ---- drawing -----------------------------------------------------------------------
// a vertex buffer (gs_hw.c HwVert, input layout k_layout), not a buffer indexed by
// SV_VertexID: that does not include a draw's start vertex
struct HwVert {
    float3 pos : POSITION;     // GS pixels (12.4 / 16), depth (z / 2^24)
    float4 col : COLOR;        // 0-255
    float3 stq : TEXCOORD0;    // STQ, or u, v, 1 in texels; sprites: x1, y1 (12.4), 0
    float f : TEXCOORD1;       // fog
    uint rec : TEXCOORD2;      // record (relative to hw_rec_base / REC_WORDS)
    float4 su : TEXCOORD3;     // sprites: u0, u1, v0, v1 (texels)
    uint4 sx : TEXCOORD4;      // sprites: x0, y0 (12.4), 1 / dx, 1 / dy (float bits)
};
StructuredBuffer<uint> recs : register(t2);
StructuredBuffer<uint> tris : register(t4);
// dst_snap (t3, the target as it was) and tex_surf (t1, a drawn surface as the texture): gs_mem.hlsl

struct VOut {
    float4 pos : SV_Position;
    noperspective float4 col : COLOR0;            // Gouraud
    nointerpolation float4 fcol : COLOR1;         // flat (every vertex carries it)
    nointerpolation float3 stq : TEXCOORD0;      // triangles compute their own (H_TRI)
    noperspective float fog : TEXCOORD1;
    nointerpolation uint rec : TEXCOORD2;
    nointerpolation float4 su : TEXCOORD3;
    nointerpolation uint4 sx : TEXCOORD4;
};

VOut vs_draw(HwVert v) {
    VOut o;
    // the GS samples pixel (x, y) at (x, y), Direct3D at (x + 0.5, y + 0.5); at scale S the
    // sample (i, j) of GS pixel (x, y) is at (x + i/S, y + j/S): offset 0.5 / S
    o.pos = float4((v.pos.x + hw_off) * hw_scale.x - 1.0f, 1.0f - (v.pos.y + hw_off) * hw_scale.y, v.pos.z, 1.0f);
    o.col = v.col;
    o.fcol = v.col;
    o.stq = v.stq;
    o.fog = v.f;
    o.rec = v.rec;
    o.su = v.su;
    o.sx = v.sx;
    return o;
}

uint rw(uint r, uint k) { return recs[hw_rec_base + r * REC_WORDS + k]; }

uint tw(uint t, uint k) { return tris[hw_tri_base + t * TRI_WORDS + k]; }
float tf(uint t, uint k) { return asfloat(tw(t, k)); }
float tvf(uint t, uint v, uint k) { return tf(t, 13 + 9 * v + k); }

struct POut {
    float4 c : SV_Target0;
    float4 f : SV_Target1;     // .a: the blend factor C / 128 (dual-source blending)
    float z : SV_Depth;        // GS depth / 2^24 (exact in a 32-bit float)
};

// gs.c pixel() up to the blend; the blend, depth test and write mask are fixed-function
// the edge value at sample (si, sj) of the pixel, times S: S * w + sx * si + sy * sj, exactly,
// as a sign (-1, 0, 1): the 32-bit values would overflow, so the sum is kept in 16-bit halves
int edge_sign(int w, int sx, int sy, int s, int si, int sj) {
    int h = (w >> 16) * s + (sx >> 16) * si + (sy >> 16) * sj;
    int l = (w & 0xFFFF) * s + (sx & 0xFFFF) * si + (sy & 0xFFFF) * sj;
    h += l >> 16;
    l &= 0xFFFF;
    return h < 0 ? -1 : (h > 0 || l > 0) ? 1 : 0;
}

// the sharper dialog font (font_hi.c, docs/HIGH_RESOLUTION.md 4.8): the font's cells at scale S,
// the coverage of the even codes' letter (r) and of the odd codes' one (g), 0-1 for levels 0-3
Texture2D<float2> font_hi : register(t8);
SamplerState font_smp : register(s0);

// the font texel at (tu, tv) through the game's CLUT: the 4-bit index is the even letter's
// level | the odd one's << 2; between levels, the CLUT colours on either side, blended
uint font_texel(Tex T, float tu, float tv) {
    float2 lv = saturate(font_hi.SampleLevel(font_smp, float2(tu / 256.0f, tv / 288.0f), 0)) * 3.0f;
    uint2 a = min((uint2)lv, uint2(2, 2));
    float2 f = lv - (float2)a;
    uint wx = (uint)(f.x * 256.0f + 0.5f), wy = (uint)(f.y * 256.0f + 0.5f);
    uint cpsm = (T.texmode >> 4) & 15, csa = (T.texmode >> 8) & 31, i = a.x | (a.y << 2);
    uint c00 = clut_lookup(T.clut, i, cpsm, csa, true, T.texa), c10 = clut_lookup(T.clut, i + 1, cpsm, csa, true, T.texa);
    uint c01 = clut_lookup(T.clut, i + 4, cpsm, csa, true, T.texa), c11 = clut_lookup(T.clut, i + 5, cpsm, csa, true, T.texa);
    return lerp4(lerp4(c00, c10, wx), lerp4(c01, c11, wx), wy);
}

// the sharper button prompts (prompt_hi.c, docs/HIGH_RESOLUTION.md 4.9): the pictures in one
// texture (premultiplied, alpha 255 = the GS's 128), and the table: per sheet its first place
// and their number (bit 31: a 4-bit texture), then 10 words per place: x0 y0 x1 y1 (floats, texels of the game's
// texture), the picture's corner in prompt_hi (x | y << 16), its scale, two palette entries
// of the icon (index, colour)
Texture2D<float4> prompt_hi : register(t9);
StructuredBuffer<uint> prompt_tab : register(t10);

// the texel at (tu, tv) when it is inside a prompt and the game draws it in its own colours
bool prompt_texel(Tex T, uint at, float tu, float tv, out uint tc) {
    tc = 0;
    uint sheet = ((T.texmode >> 21) & 127) - 1;
    uint first = prompt_tab[2 * sheet], n = prompt_tab[2 * sheet + 1] & 0x7FFFFFFF;
    for (uint i = 0; i < n; i++) {
        uint p = at + (first + i) * 10;
        float2 a = float2(asfloat(prompt_tab[p]), asfloat(prompt_tab[p + 1]));
        float2 b = float2(asfloat(prompt_tab[p + 2]), asfloat(prompt_tab[p + 3]));
        if (tu < a.x || tv < a.y || tu >= b.x || tv >= b.y) continue;
        uint cpsm = (T.texmode >> 4) & 15, csa = (T.texmode >> 8) & 31;
        bool t4 = (prompt_tab[2 * sheet + 1] >> 31) != 0;
        if (clut_lookup(T.clut, prompt_tab[p + 6], cpsm, csa, t4, T.texa) != prompt_tab[p + 7] ||
            clut_lookup(T.clut, prompt_tab[p + 8], cpsm, csa, t4, T.texa) != prompt_tab[p + 9])
            return false;
        float k = (float)prompt_tab[p + 5];
        // a sub-sample stands for the 1 / S of a pixel after it: its middle
        float2 q = (float2(tu, tv) - a) * k + 0.5f * k / (float)T.ss;
        q = clamp(q, float2(0.5f, 0.5f), (b - a) * k - 0.5f);
        uint w, h;
        prompt_hi.GetDimensions(w, h);
        float2 o = float2((float)(prompt_tab[p + 4] & 0xFFFF), (float)(prompt_tab[p + 4] >> 16));
        float4 c = prompt_hi.SampleLevel(font_smp, (o + q) / float2((float)w, (float)h), 0);
        float3 rgb = c.a > 0 ? saturate(c.rgb / c.a) : float3(0, 0, 0);
        uint4 v = uint4((uint3)(rgb * 255.0f + 0.5f), (uint)(c.a * 128.0f + 0.5f));
        tc = v.r | (v.g << 8) | (v.b << 16) | (v.a << 24);
        return true;
    }
    return false;
}

// a larger picture in place of the whole texture (picture_hi.c, docs/HIGH_RESOLUTION.md 4.11),
// premultiplied; alpha 255 = the most the game's texture has (128 or 255, big_dim.w); not with
// other colours in the palette
Texture2D<float4> big_pic : register(t11);
bool big_texel(Tex T, float tu, float tv, out uint tc) {
    tc = 0;
    // repeated (the title picture is mapped from 0 down to -1), else kept at its edge
    if (((T.texmode >> 14) & 3) == 0) tu -= floor(tu / (float)T.tw) * (float)T.tw;
    if (((T.texmode >> 16) & 3) == 0) tv -= floor(tv / (float)T.th) * (float)T.th;
    if (tu < 0 || tv < 0 || tu >= big_dim.x || tv >= big_dim.y) return false;
    uint cpsm = (T.texmode >> 4) & 15, csa = (T.texmode >> 8) & 31;
    bool t4 = T.tpsm == 0x14;
    if (clut_lookup(T.clut, big_ref.x, cpsm, csa, t4, T.texa) != big_ref.y ||
        clut_lookup(T.clut, big_ref.z, cpsm, csa, t4, T.texa) != big_ref.w)
        return false;
    float4 c = big_pic.SampleLevel(font_smp, (float2(tu, tv) + 0.5f / (float)T.ss) / big_dim.xy, big_dim.z);
    float3 rgb = c.a > 0 ? saturate(c.rgb / c.a) : float3(0, 0, 0);
    uint4 v = uint4((uint3)(rgb * 255.0f + 0.5f), (uint)(c.a * big_dim.w + 0.5f));
    tc = v.r | (v.g << 8) | (v.b << 16) | (v.a << 24);
    return true;
}

// a texture pack's picture (pack_hi.c, docs/HIGH_RESOLUTION.md 4.12), one a draw call; its colours
// as the GS's (alpha 128 opaque, not premultiplied). d: what (tu, tv) changes by across the
// screen (dx, dy): the picture's smaller levels where it is drawn smaller
Texture2D<float4> pack_pic : register(t12);
SamplerState pack_cc : register(s1);
SamplerState pack_rc : register(s2);
SamplerState pack_cr : register(s3);
SamplerState pack_rr : register(s4);
uint pack_texel(Tex T, uint at, uint size, float tu, float tv, float4 d) {
    float2 o = float2((float)(at & 0xFFFF), (float)(at >> 16)), n = float2((float)(size & 0xFFFF), (float)(size >> 16));
    float2 q = (float2(tu, tv) - o) / n;
    float2 dx = d.xy / n, dy = d.zw / n;
    uint wms = (T.texmode >> 14) & 3, wmt = (T.texmode >> 16) & 3;
    bool ru = wms == 0 || wms == 3, rv = wmt == 0 || wmt == 3;
    if (wms == 3) q.x = tu / n.x;              // the part is a power of two wide: repeated from 0
    if (wmt == 3) q.y = tv / n.y;
    float4 c;
    if (ru) {
        if (rv) c = pack_pic.SampleGrad(pack_rr, q, dx, dy);
        else c = pack_pic.SampleGrad(pack_rc, q, dx, dy);
    } else {
        if (rv) c = pack_pic.SampleGrad(pack_cr, q, dx, dy);
        else c = pack_pic.SampleGrad(pack_cc, q, dx, dy);
    }
    uint4 v = (uint4)(c * 255.0f + 0.5f);
    return v.r | (v.g << 8) | (v.b << 16) | (v.a << 24);
}

// the range a sprite's sub-samples may read on one axis, from its outermost native sample
// coordinates (4.7): bilinear reads texels floor(c - 0.5) and the next, so the far one's centre
// is the limit; nearest reads floor(c)
float tex_lo(float c, bool bil) { return bil ? floor(c - 0.5f) + 0.5f : floor(c); }
float tex_hi(float c, bool bil) {
    if (!bil) return floor(c) + 0.99f;
    float f = floor(c - 0.5f);
    return (c - 0.5f > f ? f + 1.0f : f) + 0.5f;
}

POut ps_draw(VOut i) {
    uint r = i.rec;
    // the GS pixel and the sample in it (docs/HIGH_RESOLUTION.md 4.2); sample (0, 0) is the
    // GS's own sampling point and gets exactly the native result
    int S = (int)max(hw_s, 1u);
    int gx = (int)i.pos.x / S, gy = (int)i.pos.y / S;
    int si = (int)i.pos.x - gx * S, sj = (int)i.pos.y - gy * S;
    uint flags = rw(r, 12);
    float4 c = (flags & H_GOURAUD) ? i.col : i.fcol;
    float fogv = i.fog, depth = i.pos.z;
    float3 stq = i.stq;
    if (flags & H_TRI) {
        // gs_gpu.hlsl draw_triangle: coverage (the rasterizer's own rule can differ on edges),
        // then every value from the same barycentric weights
        uint t = i.sx.x;
        int dx = gx - asint(tw(t, 0)), dy = gy - asint(tw(t, 1));
        precise float fdx = (float)dx + (float)si / (float)S, fdy = (float)dy + (float)sj / (float)S;
        uint tb = tw(t, 12);
        precise float b0, b1, b2;
        float inv = tf(t, 11);
        if (tb & T_BIG) {
            float w0 = tf(t, 2) + tf(t, 5) * fdx + tf(t, 8) * fdy;
            float w1 = tf(t, 3) + tf(t, 6) * fdx + tf(t, 9) * fdy;
            float w2 = tf(t, 4) + tf(t, 7) * fdx + tf(t, 10) * fdy;
            if (w0 < 0 || w1 < 0 || w2 < 0) discard;
            if ((w0 == 0 && !(tb & 1)) || (w1 == 0 && !(tb & 2)) || (w2 == 0 && !(tb & 4))) discard;
            b0 = w0 * inv; b1 = w1 * inv; b2 = w2 * inv;
        } else {
            int w0 = asint(tw(t, 2)) + asint(tw(t, 5)) * dx + asint(tw(t, 8)) * dy;
            int w1 = asint(tw(t, 3)) + asint(tw(t, 6)) * dx + asint(tw(t, 9)) * dy;
            int w2 = asint(tw(t, 4)) + asint(tw(t, 7)) * dx + asint(tw(t, 10)) * dy;
            if (S == 1) {
                if ((w0 | w1 | w2) < 0) discard;
                if ((w0 == 0 && !(tb & 1)) || (w1 == 0 && !(tb & 2)) || (w2 == 0 && !(tb & 4))) discard;
                b0 = (float)w0 * inv; b1 = (float)w1 * inv; b2 = (float)w2 * inv;
            } else {
                int e0 = edge_sign(w0, asint(tw(t, 5)), asint(tw(t, 8)), S, si, sj);
                int e1 = edge_sign(w1, asint(tw(t, 6)), asint(tw(t, 9)), S, si, sj);
                int e2 = edge_sign(w2, asint(tw(t, 7)), asint(tw(t, 10)), S, si, sj);
                if (e0 < 0 || e1 < 0 || e2 < 0) discard;
                if ((e0 == 0 && !(tb & 1)) || (e1 == 0 && !(tb & 2)) || (e2 == 0 && !(tb & 4))) discard;
                // (w + (sx si + sy sj) / S) / area: at sample (0, 0) exactly the native weights
                precise float f0 = (float)w0 + ((float)asint(tw(t, 5)) * si + (float)asint(tw(t, 8)) * sj) / (float)S;
                precise float f1 = (float)w1 + ((float)asint(tw(t, 6)) * si + (float)asint(tw(t, 9)) * sj) / (float)S;
                precise float f2 = (float)w2 + ((float)asint(tw(t, 7)) * si + (float)asint(tw(t, 10)) * sj) / (float)S;
                b0 = f0 * inv; b1 = f1 * inv; b2 = f2 * inv;
            }
        }
        if (flags & H_GOURAUD) {
            precise float4 g = float4(tvf(t, 0, 1), tvf(t, 0, 2), tvf(t, 0, 3), tvf(t, 0, 4)) * b0;
            // per channel in the exact renderer's order: v0 * b0 + v1 * b1 + v2 * b2
            precise float4 g1 = float4(tvf(t, 1, 1), tvf(t, 1, 2), tvf(t, 1, 3), tvf(t, 1, 4)) * b1;
            precise float4 g2 = float4(tvf(t, 2, 1), tvf(t, 2, 2), tvf(t, 2, 3), tvf(t, 2, 4)) * b2;
            c = g + g1 + g2;
        }
        if (flags & H_ZOUT) {
            uint z0 = tw(t, 13), z;
            if (tb & T_ZCONST) {
                z = z0;
            } else {
                float d1 = (float)asint(tw(t, 22) - z0), d2 = (float)asint(tw(t, 31) - z0);
                precise float zr = d1 * b1 + d2 * b2 + 0.5f;
                int off = (int)floor(zr);
                if (off < 0) z = (uint)(-off) > z0 ? 0 : z0 - (uint)(-off);
                else z = z0 + (uint)off < z0 ? 0xFFFFFFFFu : z0 + (uint)off;
            }
            uint zmax = (tb & T_Z16) ? 0xFFFFu : 0xFFFFFFu;
            depth = (float)min(z, zmax) / 16777216.0f;
        }
        if (flags & H_FGE) {
            precise float f = tvf(t, 0, 8) * b0 + tvf(t, 1, 8) * b1 + tvf(t, 2, 8) * b2;
            fogv = f;
        }
        if (flags & H_TME) {
            precise float s0 = tvf(t, 0, 5) * b0 + tvf(t, 1, 5) * b1 + tvf(t, 2, 5) * b2;
            precise float t0 = tvf(t, 0, 6) * b0 + tvf(t, 1, 6) * b1 + tvf(t, 2, 6) * b2;
            precise float q0 = (flags & H_STQ) ? tvf(t, 0, 7) * b0 + tvf(t, 1, 7) * b1 + tvf(t, 2, 7) * b2 : 1.0f;
            stq = float3(s0, t0, q0);
        }
    }
    int cr = (int)c.r, cg = (int)c.g, cb = (int)c.b, ca = (int)c.a;
    Tex T = (Tex)0;
    float tu = 0, tv = 0;
    float pu = 0, pv = 0;                    // for a prompt: within the texels, as a letter
    float2 uv = float2(0, 0);                // not held within them (how fast they go by)
    if (flags & H_TME) {
        T.tbp = rw(r, 0); T.tbw = rw(r, 1); T.tpsm = rw(r, 2); T.tw = rw(r, 3); T.th = rw(r, 4);
        T.texmode = rw(r, 5);
        T.minu = asint(rw(r, 6)); T.maxu = asint(rw(r, 7)); T.minv = asint(rw(r, 8)); T.maxv = asint(rw(r, 9));
        T.texa = rw(r, 10); T.clut = rw(r, 11); T.shadow = false;
        // a drawn surface read directly (gs_hw.c, direct reads; sprites only): the texel from the
        // GS pixel's own position (sample 0, 0), as at native, then that texel's sample (si, sj)
        T.direct = (T.texmode >> 18) & 3; T.si = si; T.sj = sj; T.ss = S;
        int ti = T.direct ? 0 : si, tj = T.direct ? 0 : sj;
        tu = stq.x; tv = stq.y;
        if (flags & H_SPRITE) {
            // the exact renderer's formula: hardware interpolation can land a hair
            // below a texel edge and take the neighbour
            int x0 = asint(i.sx.x), y0 = asint(i.sx.y);
            precise float fx = ((float)(gx * 16 - x0) + 16.0f * (float)ti / (float)S) * asfloat(i.sx.z);
            precise float fy = ((float)(gy * 16 - y0) + 16.0f * (float)tj / (float)S) * asfloat(i.sx.w);
            precise float su = i.su.x + (i.su.y - i.su.x) * fx;
            precise float sv = i.su.z + (i.su.w - i.su.z) * fy;
            tu = su; tv = sv;
            pu = su; pv = sv;
            uv = float2(su, sv);
            if (S > 1) {
                // sub-samples read no texel the native pixels do not: the coordinate stops at
                // the centre of the outermost texel the first and last GS pixels read (bilinear)
                // or inside it (nearest); a letter does not take the top of the one below it in
                // the font, and its edge still fades smoothly (docs/HIGH_RESOLUTION.md 4.7)
                // (the sharper font: within the texels, as its letters fill them)
                bool bil = ((T.texmode >> 13) & 1) != 0 && ((T.texmode >> 20) & 1) == 0;
                int px0 = (x0 + 15) >> 4, px1 = (((int)i.stq.x + 15) >> 4) - 1;
                int py0 = (y0 + 15) >> 4, py1 = (((int)i.stq.y + 15) >> 4) - 1;
                if (px1 >= px0) {
                    precise float a0 = i.su.x + (i.su.y - i.su.x) * ((float)(px0 * 16 - x0) * asfloat(i.sx.z));
                    precise float a1 = i.su.x + (i.su.y - i.su.x) * ((float)(px1 * 16 - x0) * asfloat(i.sx.z));
                    tu = clamp(tu, tex_lo(min(a0, a1), bil), tex_hi(max(a0, a1), bil));
                    pu = clamp(pu, tex_lo(min(a0, a1), false), tex_hi(max(a0, a1), false));
                }
                if (py1 >= py0) {
                    precise float b0 = i.su.z + (i.su.w - i.su.z) * ((float)(py0 * 16 - y0) * asfloat(i.sx.w));
                    precise float b1 = i.su.z + (i.su.w - i.su.z) * ((float)(py1 * 16 - y0) * asfloat(i.sx.w));
                    tv = clamp(tv, tex_lo(min(b0, b1), bil), tex_hi(max(b0, b1), bil));
                    pv = clamp(pv, tex_lo(min(b0, b1), false), tex_hi(max(b0, b1), false));
                }
            }
        } else if (flags & H_STQ) {
            precise float q = stq.z;
            if (q == 0) q = 1e-10f;
            precise float su = stq.x / q * (float)T.tw, sv = stq.y / q * (float)T.th;
            tu = su; tv = sv;
        }
        if (!(flags & H_SPRITE)) { pu = tu; pv = tv; uv = float2(tu, tv); }
    }
    float4 duv = float4(ddx(uv), ddy(uv));   // outside the branches: neighbours must do it too
    if (flags & H_TME) {
        uint tc = 0;
        bool got = false;                    // one at a time: && calls both sides in HLSL
        if (((T.texmode >> 21) & 127) != 0) got = prompt_texel(T, rw(r, 13) >> 24, pu, pv, tc);
        if (!got && ((T.texmode >> 28) & 1) != 0) got = big_texel(T, pu, pv, tc);
        if (!got && ((T.texmode >> 29) & 1) != 0) {
            tc = pack_texel(T, rw(r, 16), rw(r, 17), pu, pv, duv);
            got = true;
        }
        if (!got) tc = ((T.texmode >> 20) & 1) ? font_texel(T, tu, tv) : tex_sample(T, tu, tv);
        tex_function(tc, T.texmode, cr, cg, cb, ca);
    }
    if (flags & H_FGE) fog_apply((int)fogv, rw(r, 13), cr, cg, cb);
    uint bw = rw(r, 15);
    int4 dst = int4(0, 0, 0, 0);
    if ((flags & (H_DATE | H_SHB)) || ((flags & H_PRE) && ((bw >> 8) & 3) == 1))
        dst = (int4)round(dst_snap[uint2(i.pos.xy)] * 255.0f);
    int ad = dst.a;
    if ((flags & H_DATE) && ((uint)ad >> 7) != ((flags & H_DATM) ? 1u : 0u)) discard;
    uint test = rw(r, 14);
    if (test & 1) {
        // only AFAIL = KEEP gets here: a failing pixel writes nothing
        uint atst = (test >> 1) & 7;
        int aref = (int)((test >> 4) & 255);
        bool ok;
        switch (atst) {
        case 0: ok = false; break;
        case 1: ok = true; break;
        case 2: ok = ca < aref; break;
        case 3: ok = ca <= aref; break;
        case 4: ok = ca == aref; break;
        case 5: ok = ca >= aref; break;
        case 6: ok = ca > aref; break;
        default: ok = ca != aref; break;
        }
        if (!ok) discard;
    }
    if (flags & H_SHB) {
        // gs.c blend, all of it
        uint bc = (bw >> 8) & 3, ba = (bw >> 10) & 3, bb = (bw >> 12) & 3, bd = (bw >> 14) & 3;
        bool clampc = ((bw >> 16) & 1) != 0, pabe = ((bw >> 17) & 1) != 0;
        int3 cs = int3(cr, cg, cb), cd = dst.rgb;
        if (!pabe || ca >= 0x80) {
            int C = bc == 0 ? ca : bc == 1 ? ad : (int)(bw & 255);
            int3 A = ba == 0 ? cs : ba == 1 ? cd : int3(0, 0, 0);
            int3 B = bb == 0 ? cs : bb == 1 ? cd : int3(0, 0, 0);
            int3 D = bd == 0 ? cs : bd == 1 ? cd : int3(0, 0, 0);
            int3 x = ((A - B) * C >> 7) + D;
            x = clampc ? clamp(x, 0, 255) : (x & 255);
            cr = x.r; cg = x.g; cb = x.b;
        }
    } else if (flags & H_PRE) {
        // A and B are Cs or 0 (gs.c blend, in its integer arithmetic)
        uint bc = (bw >> 8) & 3, ba = (bw >> 10) & 3, bb = (bw >> 12) & 3, bd = (bw >> 14) & 3;
        int C = bc == 0 ? ca : bc == 1 ? ad : (int)(bw & 255);
        int3 cs = int3(cr, cg, cb);
        int3 x = (((ba == 0) ? cs : int3(0, 0, 0)) - ((bb == 0) ? cs : int3(0, 0, 0))) * C >> 7;
        if (bd == 1) {
            // the blender adds it to Cd or takes it from Cd. 16-bit (COLCLAMP off): Cd is a
            // multiple of 8, so ((Cd + x) & 255) >> 3 = (Cd / 8 + x >> 3) mod 32 and
            // ((Cd - x) & 255) >> 3 = (Cd / 8 - ceil(x / 8)) mod 32: the float sum is exact
            x = abs(x);
            if (flags & H_C16) x = ba == 0 ? (x & ~7) : ((x + 7) & ~7);
            else x = min(x, 255);
        } else {
            if (bd == 0) x += cs;
            x = ((bw >> 16) & 1) ? clamp(x, 0, 255) : (x & 255);
        }
        cr = x.r; cg = x.g; cb = x.b;
    }
    uint out_a = (uint)ca & 255;
    if (flags & H_FBA) out_a |= 0x80;
    if (flags & H_C16) {
        if (!((flags & H_PRE) && ((bw >> 14) & 3) == 1)) { cr &= ~7; cg &= ~7; cb &= ~7; }
        out_a &= 0x80;
    }
    POut o;
    if (flags & H_C16) o.c = float4(cr, cg, cb, out_a);      // a float target: the values themselves
    else o.c = float4(cr & 255, cg & 255, cb & 255, out_a) / 255.0f;
    int sel = (flags & H_C_AS) ? ca : (int)rw(r, 15);
    o.f = float4(0, 0, 0, (float)sel / 128.0f);
    if (flags & H_FLOOR) {
        // gs_hw.c BM_FLOOR: D + floor((A - B) C / 128). The fraction is a multiple of 1/128, so
        // the blender's sum less 0.5 - 1/256 levels rounds to it. The shader's term (Cs F,
        // Cs (1 - F), or Cs F taken away) carries that; a term under it clamps to 0 (off by one
        // at most, as before)
        uint fa = (bw >> 10) & 3, fb = (bw >> 12) & 3;
        precise float3 cs = float3(cr & 255, cg & 255, cb & 255);
        precise float3 v;
        if (fa == 1) v = cs * ((float)(128 - sel) / 128.0f) - (0.5f - 1.0f / 256.0f);       // (Cd - Cs) F + Cs
        else if (fa == 2) v = cs * ((float)sel / 128.0f) + (0.5f - 1.0f / 256.0f);         // Cd - Cs F
        else v = cs * ((float)sel / 128.0f) - (0.5f - 1.0f / 256.0f);                        // (Cs - Cd) F + Cd, Cs F + Cd
        o.c.rgb = saturate(v / 255.0f);
    }
    o.z = depth;
    return o;
}

// ---- loading a depth buffer from GS memory: a full-screen triangle -------------------------
float4 vs_full(uint vid : SV_VertexID) : SV_Position {
    float2 p = float2((vid << 1) & 2, vid & 2);
    return float4(p.x * 2.0f - 1.0f, 1.0f - p.y * 2.0f, 0, 1);
}

float ps_load_depth(float4 pos : SV_Position) : SV_Depth {
    uint s = max(hw_a.w, 1u);
    uint z = read_raw(hw_a.x, hw_a.y, hw_a.z, (uint)pos.x / s, (uint)pos.y / s, false);
    if (hw_a.x == PSMZ24) z &= 0xFFFFFF;
    return (float)z / 16777216.0f;
}

#else
// ---- render targets <-> GS memory (compute) --------------------------------------------
// p_a = psm, bp, bw; p_b = x0, y0, width, height
RWTexture2D<unorm float4> rt_out : register(u3);
Texture2D<unorm float4> rt_in : register(t1);
Texture2D<float> depth_in : register(t2);

// loads skip [p_base, p_list_base) x [p_tile_base, p_count): pixels drawn since (gs_hw.c, lazy loads)
bool load_skip(uint x, uint y) { return x >= p_base && x < p_list_base && y >= p_tile_base && y < p_count; }

[numthreads(16, 16, 1)]
void cs_load_color(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    if (load_skip(x, y)) return;
    uint c = read_raw(p_a.x, p_a.y, p_a.z, x, y, false);
    if (p_a.x == PSMCT24) c = (c & 0xFFFFFF) | 0x80000000u;     // as fb_read
    float4 v = float4(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24) / 255.0f;
    uint s = max(p_a.w, 1u);                                     // every sample of the pixel
    for (uint j = 0; j < s; j++) for (uint k = 0; k < s; k++) rt_out[uint2(x * s + k, y * s + j)] = v;
}

[numthreads(16, 16, 1)]
void cs_resolve_color(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    uint s = max(p_a.w, 1u);                                     // sample (0, 0): the native value
    uint4 u = (uint4)round(rt_in[uint2(x * s, y * s)] * 255.0f);
    write_px(p_a.x, p_a.y, p_a.z, x, y, u.r | (u.g << 8) | (u.b << 16) | (u.a << 24));
}

// 16-bit frames as float targets (gs_hw.c, "16-bit frames")
RWTexture2D<float4> rt_out16 : register(u4);
Texture2D<float4> rt_in16 : register(t3);

[numthreads(16, 16, 1)]
void cs_load_c16(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    if (load_skip(x, y)) return;
    uint c = read_raw(p_a.x, p_a.y, p_a.z, x, y, false);
    float4 v = float4((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3, (c & 0x8000) ? 128 : 0);
    uint s = max(p_a.w, 1u);
    for (uint j = 0; j < s; j++) for (uint k = 0; k < s; k++) rt_out16[uint2(x * s + k, y * s + j)] = v;
}

[numthreads(16, 16, 1)]
void cs_resolve_c16(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    uint s = max(p_a.w, 1u);
    int4 v = (int4)round(rt_in16[uint2(x * s, y * s)]);
    uint4 u = (uint4)(v & 255);                                  // the wrapped count
    write_px(p_a.x, p_a.y, p_a.z, x, y, (u.r >> 3) | ((u.g >> 3) << 5) | ((u.b >> 3) << 10) | ((u.a >> 7) << 15));
}

// the displayed rectangle at the internal resolution (gs_hw.c gs_hw_display_surface):
// p_b = x0, y0 (scaled), width, height (scaled); opaque, as cs_display
[numthreads(16, 16, 1)]
void cs_display_surf(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    display[id.xy] = float4(rt_in[uint2(p_b.x + id.x, p_b.y + id.y)].rgb, 1);
}

[numthreads(16, 16, 1)]
void cs_resolve_depth(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    uint s = max(p_a.w, 1u);
    float d = round(depth_in[uint2(x * s, y * s)] * 16777216.0f);
    uint zmax = p_a.x == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
    uint z = d <= 0 ? 0 : d >= (float)zmax ? zmax : (uint)d;
    write_px(p_a.x, p_a.y, p_a.z, x, y, z);
}
#endif
