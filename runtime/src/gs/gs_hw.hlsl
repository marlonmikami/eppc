// The hardware renderer (docs/HARDWARE_RENDERER.md): GS triangles and sprites
// drawn by the graphics card's own rasterizer, depth test and blender into
// render targets; textures are read from GS memory in the pixel shader (the
// same code as the exact renderer, gs_mem.hlsl). Compiled after gs_mem.hlsl:
// with GS_PS defined for the vertex and pixel shaders (GS memory read-only),
// without it for the compute kernels that move a render target between GS
// memory and its texture (load, resolve). gs_hw.c is the CPU side.

#define REC_WORDS 16
// record words (gs_hw.c, rec_of): 0 tbp, 1 tbw, 2 tpsm, 3 tw, 4 th, 5 texmode,
// 6-9 minu maxu minv maxv, 10 texa, 11 clut slot, 12 flags, 13 fog colour,
// 14 alpha test (ate | atst << 1 | aref << 4), 15 blend FIX
#define H_TME 1u
#define H_FGE 2u
#define H_GOURAUD 4u
#define H_FBA 8u
#define H_STQ 16u          // s, t, q: divided per pixel (else u, v in texels)
#define H_C_AS 32u         // blend factor C = As (else FIX)
#define H_SPRITE 64u       // u, v from the pixel position, as the exact renderer (draw_sprite)

cbuffer Hw : register(b1) {
    float2 hw_scale;       // 2 / render target size
    uint hw_rec_base;      // first record word of this batch
    uint hw_pad;
    uint4 hw_a;            // load depth: zpsm, zbp, bw
};

#ifdef GS_PS
// ---- drawing -----------------------------------------------------------------------
// a vertex buffer (gs_hw.c HwVert, input layout k_layout), not a buffer indexed by
// SV_VertexID: that does not include a draw's start vertex
struct HwVert {
    float3 pos : POSITION;     // GS pixels (12.4 / 16), depth (z / 2^24)
    float4 col : COLOR;        // 0-255
    float3 stq : TEXCOORD0;    // STQ, or u, v, 1 in texels
    float f : TEXCOORD1;       // fog
    uint rec : TEXCOORD2;      // record (relative to hw_rec_base / REC_WORDS)
    float4 su : TEXCOORD3;     // sprites: u0, u1, v0, v1 (texels)
    uint4 sx : TEXCOORD4;      // sprites: x0, y0 (12.4), 1 / dx, 1 / dy (float bits)
};
StructuredBuffer<uint> recs : register(t2);

struct VOut {
    float4 pos : SV_Position;
    noperspective float4 col : COLOR0;            // Gouraud
    nointerpolation float4 fcol : COLOR1;         // flat (every vertex carries it)
    noperspective float3 stq : TEXCOORD0;
    noperspective float fog : TEXCOORD1;
    nointerpolation uint rec : TEXCOORD2;
    nointerpolation float4 su : TEXCOORD3;
    nointerpolation uint4 sx : TEXCOORD4;
};

VOut vs_draw(HwVert v) {
    VOut o;
    // the GS samples pixel (x, y) at (x, y), Direct3D at (x + 0.5, y + 0.5)
    o.pos = float4((v.pos.x + 0.5f) * hw_scale.x - 1.0f, 1.0f - (v.pos.y + 0.5f) * hw_scale.y, v.pos.z, 1.0f);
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

struct POut {
    float4 c : SV_Target0;
    float4 f : SV_Target1;     // .a: the blend factor C / 128 (dual-source blending)
};

// gs.c pixel() up to the blend; the blend, depth test and write mask are fixed-function
POut ps_draw(VOut i) {
    uint r = i.rec;
    uint flags = rw(r, 12);
    float4 c = (flags & H_GOURAUD) ? i.col : i.fcol;
    int cr = (int)c.r, cg = (int)c.g, cb = (int)c.b, ca = (int)c.a;
    if (flags & H_TME) {
        Tex T;
        T.tbp = rw(r, 0); T.tbw = rw(r, 1); T.tpsm = rw(r, 2); T.tw = rw(r, 3); T.th = rw(r, 4);
        T.texmode = rw(r, 5);
        T.minu = asint(rw(r, 6)); T.maxu = asint(rw(r, 7)); T.minv = asint(rw(r, 8)); T.maxv = asint(rw(r, 9));
        T.texa = rw(r, 10); T.clut = rw(r, 11); T.shadow = false;
        float tu = i.stq.x, tv = i.stq.y;
        if (flags & H_SPRITE) {
            // the exact renderer's formula: hardware interpolation can land a hair
            // below a texel edge and take the neighbour
            int px = (int)i.pos.x, py = (int)i.pos.y;
            precise float fx = (float)(px * 16 - asint(i.sx.x)) * asfloat(i.sx.z);
            precise float fy = (float)(py * 16 - asint(i.sx.y)) * asfloat(i.sx.w);
            precise float su = i.su.x + (i.su.y - i.su.x) * fx;
            precise float sv = i.su.z + (i.su.w - i.su.z) * fy;
            tu = su; tv = sv;
        } else if (flags & H_STQ) {
            float q = i.stq.z;
            if (q == 0) q = 1e-10f;
            tu = i.stq.x / q * (float)T.tw;
            tv = i.stq.y / q * (float)T.th;
        }
        tex_function(tex_sample(T, tu, tv), T.texmode, cr, cg, cb, ca);
    }
    if (flags & H_FGE) fog_apply((int)i.fog, rw(r, 13), cr, cg, cb);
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
    uint out_a = (uint)ca & 255;
    if (flags & H_FBA) out_a |= 0x80;
    POut o;
    o.c = float4(cr & 255, cg & 255, cb & 255, out_a) / 255.0f;
    int sel = (flags & H_C_AS) ? ca : (int)rw(r, 15);
    o.f = float4(0, 0, 0, (float)sel / 128.0f);
    return o;
}

// ---- loading a depth buffer from GS memory: a full-screen triangle -------------------------
float4 vs_full(uint vid : SV_VertexID) : SV_Position {
    float2 p = float2((vid << 1) & 2, vid & 2);
    return float4(p.x * 2.0f - 1.0f, 1.0f - p.y * 2.0f, 0, 1);
}

float ps_load_depth(float4 pos : SV_Position) : SV_Depth {
    uint z = read_raw(hw_a.x, hw_a.y, hw_a.z, (uint)pos.x, (uint)pos.y, false);
    if (hw_a.x == PSMZ24) z &= 0xFFFFFF;
    return (float)z / 16777216.0f;
}

#else
// ---- render targets <-> GS memory (compute) --------------------------------------------
// p_a = psm, bp, bw; p_b = x0, y0, width, height
RWTexture2D<unorm float4> rt_out : register(u3);
Texture2D<unorm float4> rt_in : register(t1);
Texture2D<float> depth_in : register(t2);

[numthreads(16, 16, 1)]
void cs_load_color(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    uint c = read_raw(p_a.x, p_a.y, p_a.z, x, y, false);
    if (p_a.x == PSMCT24) c = (c & 0xFFFFFF) | 0x80000000u;     // as fb_read
    rt_out[uint2(x, y)] = float4(c & 255, (c >> 8) & 255, (c >> 16) & 255, c >> 24) / 255.0f;
}

[numthreads(16, 16, 1)]
void cs_resolve_color(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    uint4 u = (uint4)round(rt_in[uint2(x, y)] * 255.0f);
    write_px(p_a.x, p_a.y, p_a.z, x, y, u.r | (u.g << 8) | (u.b << 16) | (u.a << 24));
}

[numthreads(16, 16, 1)]
void cs_resolve_depth(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    float d = round(depth_in[uint2(x, y)] * 16777216.0f);
    uint zmax = p_a.x == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
    uint z = d <= 0 ? 0 : d >= (float)zmax ? zmax : (uint)d;
    write_px(p_a.x, p_a.y, p_a.z, x, y, z);
}
#endif
