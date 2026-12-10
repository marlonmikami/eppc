// The exact GPU renderer: the GS's drawing in compute shaders
// (docs/GPU_RENDERER.md). A port of the software GS (gs.c / gs_internal.h);
// compiled after gs_mem.hlsl (GS memory, addresses, the memory kernels). Keep
// the two in step: the software GS is the reference (EP_GS_GPU_CHECK compares
// them).
//
// Drawing: the screen is cut into 16x16 tiles; one thread group per tile,
// one thread per pixel, walking the tile's primitives in submission order.
// A batch only contains primitives that cannot see each other's results
// through memory other than their own pixel (the C side splits batches).

StructuredBuffer<uint> prims : register(t1);         // PRIM_WORDS per primitive
StructuredBuffer<uint4> tiles : register(t2);        // tx, ty, first list entry, count
StructuredBuffer<uint> tile_list : register(t3);     // primitive indices

#define PRIM_WORDS 96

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
