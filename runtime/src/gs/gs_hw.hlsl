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
// 14 alpha test (ate | atst << 1 | aref << 4), 15 blend: FIX | C << 8 | A << 10 | B << 12 |
// D << 14 | COLCLAMP << 16 | PABE << 17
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
Texture2D<unorm float4> dst_snap : register(t3);   // the target as it was (gs_hw.c snap_take): alpha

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

// loads skip [p_base, p_list_base) x [p_tile_base, p_count): pixels drawn since (gs_hw.c, lazy loads)
bool load_skip(uint x, uint y) { return x >= p_base && x < p_list_base && y >= p_tile_base && y < p_count; }

[numthreads(16, 16, 1)]
void cs_load_color(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    if (load_skip(x, y)) return;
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

// 16-bit frames as float targets (gs_hw.c, "16-bit frames")
RWTexture2D<float4> rt_out16 : register(u4);
Texture2D<float4> rt_in16 : register(t3);

[numthreads(16, 16, 1)]
void cs_load_c16(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    if (load_skip(x, y)) return;
    uint c = read_raw(p_a.x, p_a.y, p_a.z, x, y, false);
    rt_out16[uint2(x, y)] = float4((c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3, (c & 0x8000) ? 128 : 0);
}

[numthreads(16, 16, 1)]
void cs_resolve_c16(uint3 id : SV_DispatchThreadID) {
    if (id.x >= p_b.z || id.y >= p_b.w) return;
    uint x = p_b.x + id.x, y = p_b.y + id.y;
    int4 v = (int4)round(rt_in16[uint2(x, y)]);
    uint4 u = (uint4)(v & 255);                                  // the wrapped count
    write_px(p_a.x, p_a.y, p_a.z, x, y, (u.r >> 3) | ((u.g >> 3) << 5) | ((u.b >> 3) << 10) | ((u.a >> 7) << 15));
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
