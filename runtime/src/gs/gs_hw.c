/* The hardware renderer (docs/HARDWARE_RENDERER.md): GS triangles and sprites
 * drawn with the graphics card's own rasterizer, depth test and blender.
 * The exact renderer (gs_gpu.c) stays underneath: it keeps uploads, CLUT
 * loads, copies, the display and every primitive this file does not support
 * (gs_hw_prim returns 0), so the picture is right from the start and cases
 * move over to this path one at a time (tools/gs_compare.py --a 1 --b 3).
 *
 * Surfaces. A frame or depth buffer drawn here lives in a 1024x1024 texture
 * (a "surface": base, width, format, rows in use). Its pixels are in GS memory
 * (vram) and in the texture, and either can be the newer one:
 *   hw_valid = 0:   vram changed since the texture was loaded; load before drawing
 *   vram_valid = 0: drawn here since the last write-back; write back (resolve)
 *                   before the exact renderer, a texture read or the display
 *                   uses that memory
 * Before a surface is drawn to, other surfaces over the same memory are
 * written back and marked stale (hw_valid = 0).
 *
 * Order. Draws are queued (H) and the exact renderer queues its own work (B in
 * gs_gpu.c, transfers in gs_gpu_mem.c). hw_flush runs the exact renderer's
 * queue first, then the draws: the exact work queued after a draw can only
 * overtake it where they do not touch the same memory, which gs_hw_sync
 * ensures (a write to memory a queued draw reads as a texture flushes first;
 * draws write only their textures, never vram). Loads and write-backs flush
 * both queues first.
 */
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "gs_gpu.h"
#include "gs_gpu_mem.h"
#include "gs_hw.h"

extern const char g_gs_hw_hlsl[];           /* gs_hw.hlsl, embedded at build time */
extern const unsigned g_gs_hw_hlsl_size;

#define g_dev gsm_dev
#define g_ctx gsm_ctx

#define RT_SIZE 1024
#define NSURF 12                             /* per kind (frame, depth) */
#define REC_WORDS 16
#define MAX_VERTS 98304                      /* per batch */
#define MAX_RECS 16384
#define MAX_RUNS 4096
#define MAX_TREADS 32
#define RING_VERTS (1u << 18)
#define RING_RECS (1u << 20)                 /* words */

/* record flags (gs_hw.hlsl) */
enum { H_TME = 1, H_FGE = 2, H_GOURAUD = 4, H_FBA = 8, H_STQ = 16, H_C_AS = 32, H_SPRITE = 64, H_DATE = 128,
       H_DATM = 256, H_PRE = 512, H_SHB = 1024, H_C16 = 2048 };

/* blend modes past the 27 (A, B, D) forms: the shader computes (A - B) * C >> 7 itself (H_PRE)
 * and the blender adds it to Cd or takes it from Cd */
enum { BM_PRE_ADD = 28, BM_PRE_SUB = 29, BM_COUNT = 30 };

/* why a primitive went to the exact renderer */
enum { R_TYPE, R_FPSM, R_ZPSM, R_FBMSK, R_DATE, R_AFAIL, R_BLEND, R_SIZE, R_ALIAS, R_COUNT };
static const char *const k_reason[R_COUNT] = {"points/lines", "frame format", "depth format", "frame mask",
                                              "destination alpha on a 16-bit frame", "alpha fail mode", "blend",
                                              "size", "frame/depth overlap"};

typedef struct HwVert {
    float x, y, z, r, g, b, a, s, t, q, f;
    uint32_t rec;
    float su[4];                             /* sprites: u0 u1 v0 v1 */
    uint32_t sx[4];                          /* sprites: x0 y0 (12.4), 1/dx 1/dy (float bits) */
} HwVert;

typedef struct Surf {
    int used, depth;
    int f32;                                 /* a 16-bit frame: float texture (see "16-bit frames") */
    uint32_t bp, bw, psm, h;
    uint32_t lo, hi;                         /* GS memory blocks */
    int hw_valid, vram_valid;
    int dx0, dy0, dx1, dy1;                  /* drawn since the last write-back (inclusive; dx0 > dx1: none) */
    int pend, cx0, cy0, cx1, cy1;            /* load pending; covered by opaque fills since (lazy loads) */
    uint64_t last;
    ID3D11Texture2D *tex;
    ID3D11RenderTargetView *rtv;
    ID3D11DepthStencilView *dsv;
    ID3D11ShaderResourceView *srv;
    ID3D11UnorderedAccessView *uav;
} Surf;

static Surf g_col[NSURF], g_dep[NSURF];
static uint64_t g_clock;

typedef struct Run {
    Surf *rt, *ds;
    int blend, dstate;                       /* g_blend index, g_dss index */
    D3D11_RECT sc;
    uint32_t first, count;
} Run;

static struct {
    HwVert verts[MAX_VERTS];
    uint32_t recs[MAX_RECS * REC_WORDS];
    Run runs[MAX_RUNS];
    uint32_t nverts, nrecs, nruns;
    struct { uint32_t lo, hi; } treads[MAX_TREADS];   /* texture blocks the queued draws read */
    int ntreads;
} H;

static int g_ok;
static int g_dbg;                            /* GS_HW_DEBUG: each fallback and destination read on stderr */
static ID3D11VertexShader *vs_draw, *vs_full;
static ID3D11PixelShader *ps_draw, *ps_load_depth;
static ID3D11ComputeShader *cs_load_color, *cs_resolve_color, *cs_resolve_depth, *cs_load_c16, *cs_resolve_c16;
static ID3D11RasterizerState *g_rs;
static ID3D11BlendState *g_blend[BM_COUNT * 16];  /* [mode (0 off, 1 + a*9 + b*3 + d, BM_PRE_*)][write mask] */
static ID3D11DepthStencilState *g_dss[8];   /* [write * 4 + func (0 off, 1 always, 2 gequal, 3 greater)] */
static ID3D11Buffer *b_hw;                   /* cbuffer Hw */
static GsmRing r_recs;
static ID3D11Buffer *b_verts;                /* vertex buffer, filled as a ring */
static uint32_t g_vpos = RING_VERTS;
static ID3D11InputLayout *g_layout;

/* a copy of one colour surface for the pixel shader's destination reads (DATE, C = Ad,
 * shader blending). It matches the surface outside the rectangles drawn since it was taken
 * (colour, alpha); a primitive that reads where they are flushes and copies them again. A
 * load of the surface drops it. */
typedef struct Rect { int x0, y0, x1, y1; } Rect;   /* inclusive; x0 > x1: empty */
static ID3D11Texture2D *g_snap;
static ID3D11ShaderResourceView *g_snap_srv;
static const Surf *g_snap_of;
static Rect g_snap_rgb, g_snap_a;

static struct { uint64_t hw, fb[R_COUNT], loads, skipped, resolves, flushes, draws, snaps; } st;

static void hw_flush(void);

/* ---- set-up ------------------------------------------------------------------------ */
static void *shader(const char *entry, const char *profile, size_t *n) {
    const char *src[1] = {g_gs_hw_hlsl};
    unsigned size[1] = {g_gs_hw_hlsl_size};
    return gsm_shader_code(profile[0] == 'c' ? NULL : "#define GS_PS 1", src, size, 1, entry, profile, n);
}

/* the shaders gs_hw_init uses (keep the two lists together) */
int gs_hw_compile_shaders(void) {
    static const char *const gfx[][2] = {{"vs_draw", "vs_5_0"}, {"vs_full", "vs_5_0"}, {"ps_draw", "ps_5_0"},
                                         {"ps_load_depth", "ps_5_0"}};
    static const char *const cs[] = {"cs_load_color", "cs_resolve_color", "cs_resolve_depth", "cs_load_c16",
                                     "cs_resolve_c16"};
    const char *src[1] = {g_gs_hw_hlsl};
    unsigned size[1] = {g_gs_hw_hlsl_size};
    int bad = 0;
    for (int k = 0; k < 4; k++) bad += !gsm_precompile("#define GS_PS 1", src, size, 1, gfx[k][0], gfx[k][1]);
    for (int k = 0; k < 5; k++) bad += !gsm_precompile(NULL, src, size, 1, cs[k], "cs_5_0");
    return bad;
}

int gs_hw_init(void) {
    if (g_ok) return 1;
    g_dbg = getenv("GS_HW_DEBUG") != NULL;
    double t0 = (double)GetTickCount64();
    size_t n;
    void *c;
    if ((c = shader("vs_draw", "vs_5_0", &n))) {
        ID3D11Device_CreateVertexShader(g_dev, c, n, NULL, &vs_draw);
        static const D3D11_INPUT_ELEMENT_DESC k_layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 1, DXGI_FORMAT_R32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 2, DXGI_FORMAT_R32_UINT, 0, 44, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_UINT, 0, 64, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        ID3D11Device_CreateInputLayout(g_dev, k_layout, 7, c, n, &g_layout);
        free(c);
    }
    if ((c = shader("vs_full", "vs_5_0", &n))) { ID3D11Device_CreateVertexShader(g_dev, c, n, NULL, &vs_full); free(c); }
    if ((c = shader("ps_draw", "ps_5_0", &n))) { ID3D11Device_CreatePixelShader(g_dev, c, n, NULL, &ps_draw); free(c); }
    if ((c = shader("ps_load_depth", "ps_5_0", &n))) {
        ID3D11Device_CreatePixelShader(g_dev, c, n, NULL, &ps_load_depth);
        free(c);
    }
    const char *src[1] = {g_gs_hw_hlsl};
    unsigned size[1] = {g_gs_hw_hlsl_size};
    cs_load_color = gsm_compute_shader(src, size, 1, "cs_load_color");
    cs_resolve_color = gsm_compute_shader(src, size, 1, "cs_resolve_color");
    cs_resolve_depth = gsm_compute_shader(src, size, 1, "cs_resolve_depth");
    cs_load_c16 = gsm_compute_shader(src, size, 1, "cs_load_c16");
    cs_resolve_c16 = gsm_compute_shader(src, size, 1, "cs_resolve_c16");
    if (!vs_draw || !g_layout || !vs_full || !ps_draw || !ps_load_depth || !cs_load_color || !cs_resolve_color ||
        !cs_resolve_depth || !cs_load_c16 || !cs_resolve_c16)
        return 0;
    if (!gsm_ring_init(&r_recs, 4, RING_RECS)) return 0;
    D3D11_BUFFER_DESC d = {0};
    d.ByteWidth = RING_VERTS * sizeof(HwVert);
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_verts))) return 0;
    memset(&d, 0, sizeof d);
    d.ByteWidth = 32;
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_hw))) return 0;
    D3D11_RASTERIZER_DESC rd = {0};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE;
    if (FAILED(ID3D11Device_CreateRasterizerState(g_dev, &rd, &g_rs))) return 0;
    for (int k = 0; k < 8; k++) {
        D3D11_DEPTH_STENCIL_DESC dd = {0};
        static const D3D11_COMPARISON_FUNC fn[4] = {D3D11_COMPARISON_ALWAYS, D3D11_COMPARISON_ALWAYS,
                                                     D3D11_COMPARISON_GREATER_EQUAL, D3D11_COMPARISON_GREATER};
        dd.DepthEnable = (k & 3) != 0;
        dd.DepthWriteMask = (k >> 2) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        dd.DepthFunc = fn[k & 3];
        if (FAILED(ID3D11Device_CreateDepthStencilState(g_dev, &dd, &g_dss[k]))) return 0;
    }
    g_ok = 1;
    gs_logf("hardware renderer: shaders ready in %.0f ms", (double)GetTickCount64() - t0);
    return 1;
}

/* ---- blending -----------------------------------------------------------------------
 * GS: ((A - B) * C >> 7) + D, A/B/D = Cs, Cd or 0, C = As or FIX (C / 128 is the
 * pixel shader's second output, F below). Direct3D: src * SrcBlend op dst * DestBlend.
 * The cases that fit; the rest go to the exact renderer. */
static int blend_fn(int a, int b, int d, D3D11_BLEND *src, D3D11_BLEND *dst, D3D11_BLEND_OP *op) {
    const D3D11_BLEND Z = D3D11_BLEND_ZERO, O = D3D11_BLEND_ONE, F = D3D11_BLEND_SRC1_ALPHA,
                      IF = D3D11_BLEND_INV_SRC1_ALPHA;
    const D3D11_BLEND_OP ADD = D3D11_BLEND_OP_ADD, SUB = D3D11_BLEND_OP_SUBTRACT, REV = D3D11_BLEND_OP_REV_SUBTRACT;
#define FN(s_, d_, o_) do { *src = s_; *dst = d_; *op = o_; return 1; } while (0)
    if (a == b) {
        if (d == 1) FN(Z, O, ADD);       /* Cd */
        FN(Z, Z, ADD);                   /* 0 (d == 0 means no blending: not asked here) */
    }
    switch (a * 9 + b * 3 + d) {
    case 0 * 9 + 1 * 3 + 1: FN(F, IF, ADD);    /* (Cs - Cd) F + Cd */
    case 0 * 9 + 1 * 3 + 2: FN(F, F, SUB);     /* (Cs - Cd) F */
    case 0 * 9 + 2 * 3 + 1: FN(F, O, ADD);     /* Cs F + Cd */
    case 0 * 9 + 2 * 3 + 2: FN(F, Z, ADD);     /* Cs F */
    case 1 * 9 + 0 * 3 + 0: FN(IF, F, ADD);    /* (Cd - Cs) F + Cs */
    case 1 * 9 + 0 * 3 + 2: FN(F, F, REV);     /* (Cd - Cs) F */
    case 1 * 9 + 2 * 3 + 0: FN(O, F, ADD);     /* Cd F + Cs */
    case 1 * 9 + 2 * 3 + 2: FN(Z, F, ADD);     /* Cd F */
    case 2 * 9 + 0 * 3 + 0: FN(IF, Z, ADD);    /* Cs - Cs F */
    case 2 * 9 + 0 * 3 + 1: FN(F, O, REV);     /* Cd - Cs F */
    case 2 * 9 + 0 * 3 + 2: FN(Z, Z, ADD);     /* -Cs F, clamped: 0 */
    case 2 * 9 + 1 * 3 + 0: FN(O, F, SUB);     /* Cs - Cd F */
    case 2 * 9 + 1 * 3 + 1: FN(Z, IF, ADD);    /* Cd - Cd F */
    case 2 * 9 + 1 * 3 + 2: FN(Z, Z, ADD);     /* -Cd F, clamped: 0 */
    default: return 0;                         /* 2 Cs - ..., 2 Cd - ...: past what the blender adds */
    }
#undef FN
}

/* 0: no blending, 1 + a*9 + b*3 + d, BM_PRE_*, or -1 when it does not fit. *pre: the
 * shader computes the blend (A and B are Cs or 0): exact for any C (FIX above 128, As above
 * 128, destination alpha) and, unless D = Cd, with COLCLAMP off */
static int blend_mode(const Setup *S, int *pre) {
    *pre = 0;
    if (!S->abe) return 0;
    if (S->ba == 3 || S->bb == 3 || S->bd == 3 || S->bc == 3) return -1;
    if (S->ba == S->bb && S->bd == 0) return 0;              /* the source colour */
    if (S->ba != S->bb && S->ba != 1 && S->bb != 1 && !S->pabe) {
        if (S->bd != 1) { *pre = 1; return 0; }
        if (!S->colclamp) return -1;
        *pre = 1;
        return S->ba == 0 ? BM_PRE_ADD : BM_PRE_SUB;
    }
    if (S->pabe || !S->colclamp) return -1;
    if (S->ba != S->bb) {
        if (S->bc == 1) return -1;                           /* C = destination alpha */
        if (S->bc != 0 && S->fix > 128) return -1;           /* F > 1 */
    }
    D3D11_BLEND s, d;
    D3D11_BLEND_OP o;
    if (!blend_fn(S->ba, S->bb, S->bd, &s, &d, &o)) return -1;
    return 1 + S->ba * 9 + S->bb * 3 + S->bd;
}

static ID3D11BlendState *blend_state(int idx) {
    if (g_blend[idx]) return g_blend[idx];
    int mode = idx >> 4, mask = idx & 15;
    D3D11_BLEND_DESC bd = {0};
    D3D11_RENDER_TARGET_BLEND_DESC *t = &bd.RenderTarget[0];
    t->RenderTargetWriteMask = (UINT8)mask;
    t->SrcBlend = D3D11_BLEND_ONE; t->DestBlend = D3D11_BLEND_ZERO; t->BlendOp = D3D11_BLEND_OP_ADD;
    t->SrcBlendAlpha = D3D11_BLEND_ONE; t->DestBlendAlpha = D3D11_BLEND_ZERO; t->BlendOpAlpha = D3D11_BLEND_OP_ADD;
    if (mode >= BM_PRE_ADD) {
        t->BlendEnable = TRUE;
        t->SrcBlend = D3D11_BLEND_ONE; t->DestBlend = D3D11_BLEND_ONE;
        t->BlendOp = mode == BM_PRE_ADD ? D3D11_BLEND_OP_ADD : D3D11_BLEND_OP_REV_SUBTRACT;
    } else if (mode) {
        int m = mode - 1;
        t->BlendEnable = TRUE;
        blend_fn(m / 9, (m / 3) % 3, m % 3, &t->SrcBlend, &t->DestBlend, &t->BlendOp);
    }
    ID3D11Device_CreateBlendState(g_dev, &bd, &g_blend[idx]);
    return g_blend[idx];
}

/* ---- the pipeline -------------------------------------------------------------------- */
static void cb_set(uint32_t rec_base, const uint32_t a[4]) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(1, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_hw, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))))
        return;
    float *f = (float *)m.pData;
    uint32_t *u = (uint32_t *)m.pData;
    f[0] = 2.0f / RT_SIZE; f[1] = 2.0f / RT_SIZE;
    u[2] = rec_base; u[3] = 0;
    for (int k = 0; k < 4; k++) u[4 + k] = a ? a[k] : 0;
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_hw, 0);
}

static void pipe_begin(void) {
    gsm_bind_ps();
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rs);
    D3D11_VIEWPORT vp = {0, 0, RT_SIZE, RT_SIZE, 0, 1};
    ID3D11DeviceContext_RSSetViewports(g_ctx, 1, &vp);
    ID3D11DeviceContext_VSSetConstantBuffers(g_ctx, 1, 1, &b_hw);
    ID3D11DeviceContext_PSSetConstantBuffers(g_ctx, 1, 1, &b_hw);
}

/* the presenter and the overlay set what they use, but not these */
static void pipe_end(void) {
    ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, NULL);
    ID3D11DeviceContext_OMSetBlendState(g_ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, NULL, 0);
    ID3D11DeviceContext_RSSetState(g_ctx, NULL);
    ID3D11ShaderResourceView *none[8] = {NULL};
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 8, none);
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11Buffer *nob = NULL;
    UINT zero = 0;
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &nob, &zero, &zero);
}

/* the batch's vertices into the vertex buffer: the first vertex's index */
static uint32_t put_verts(void) {
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (g_vpos + H.nverts > RING_VERTS) { mode = D3D11_MAP_WRITE_DISCARD; g_vpos = 0; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(0, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_verts, 0, mode, 0, &m)))) return 0;
    memcpy((HwVert *)m.pData + g_vpos, H.verts, (size_t)H.nverts * sizeof(HwVert));
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_verts, 0);
    uint32_t at = g_vpos;
    g_vpos += H.nverts;
    return at;
}

/* ---- surfaces -------------------------------------------------------------------------
 * 16-bit frames. The GS keeps 5 bits per channel: a blend's result is clamped (or, with
 * COLCLAMP off, wrapped modulo 256) and then truncated (>> 3). The one use here is the
 * shadow-volume mask: faces add and subtract a colour with COLCLAMP off, a count that wraps.
 * Such a surface is a float texture holding c << 3 per channel (alpha 0 or 128): the shader
 * rounds an amount added down and one subtracted up to a multiple of 8, the blender sums
 * without clamping (exact in float), and the write-back takes the sum modulo 256 and packs
 * 5:5:5:1. That is exactly the GS's wrapped count; what needs a clamp or the destination in
 * the shader goes to the exact renderer (none seen so far). */
static void surf_release(Surf *s) {
    if (s->rtv) ID3D11RenderTargetView_Release(s->rtv);
    if (s->uav) ID3D11UnorderedAccessView_Release(s->uav);
    if (s->srv) ID3D11ShaderResourceView_Release(s->srv);
    if (s->dsv) ID3D11DepthStencilView_Release(s->dsv);
    if (s->tex) ID3D11Texture2D_Release(s->tex);
    s->rtv = NULL; s->uav = NULL; s->srv = NULL; s->dsv = NULL; s->tex = NULL;
}

static int surf_tex(Surf *s, int depth, int f32) {
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = RT_SIZE; d.Height = RT_SIZE; d.MipLevels = 1; d.ArraySize = 1;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    s->f32 = f32;
    if (!depth) {
        d.Format = f32 ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &s->tex))) return 0;
        ID3D11Device_CreateRenderTargetView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->rtv);
        ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->uav);
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)s->tex, NULL, &s->srv);
        return s->rtv && s->uav && s->srv;
    }
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &s->tex))) return 0;
    D3D11_DEPTH_STENCIL_VIEW_DESC dv = {0};
    dv.Format = DXGI_FORMAT_D32_FLOAT;
    dv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    ID3D11Device_CreateDepthStencilView(g_dev, (ID3D11Resource *)s->tex, &dv, &s->dsv);
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0};
    sv.Format = DXGI_FORMAT_R32_FLOAT;
    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)s->tex, &sv, &s->srv);
    return s->dsv && s->srv;
}

static void dirty_none(Surf *s) { s->dx0 = s->dy0 = INT_MAX; s->dx1 = s->dy1 = INT_MIN; }

/* render target -> GS memory (the part drawn since the last time) */
static void finish_load(Surf *s);

static void resolve(Surf *s) {
    if (!s->used || s->vram_valid) return;
    finish_load(s);
    hw_flush();
    if (s->dx0 <= s->dx1 && s->dy0 <= s->dy1) {
        uint64_t c0 = __builtin_ia32_rdtsc();
        gsm_tq_begin_batch();
        gsm_tq_mark(1);
        gsm_bind();
        uint32_t a[4] = {s->psm, s->bp, s->bw, 0};
        uint32_t b[4] = {(uint32_t)s->dx0, (uint32_t)s->dy0, (uint32_t)(s->dx1 - s->dx0 + 1),
                         (uint32_t)(s->dy1 - s->dy0 + 1)};
        gsm_params(0, 0, 0, 0, a, b);
        UINT slot = s->depth ? 2 : s->f32 ? 3 : 1;
        ID3D11DeviceContext_CSSetShaderResources(g_ctx, slot, 1, &s->srv);
        ID3D11DeviceContext_CSSetShader(g_ctx, s->depth ? cs_resolve_depth : s->f32 ? cs_resolve_c16 : cs_resolve_color,
                                        NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, (b[2] + 15) / 16, (b[3] + 15) / 16, 1);
        ID3D11ShaderResourceView *none = NULL;
        ID3D11DeviceContext_CSSetShaderResources(g_ctx, slot, 1, &none);
        gsm_tq_mark(2);
        st.resolves++;
        g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
    }
    s->vram_valid = 1;
    dirty_none(s);
}

/* GS memory -> render target (all rows in use, but colour pixels covered by fills since: lazy loads) */
static void load(Surf *s) {
    hw_flush();
    uint32_t ex[4] = {0, 0, 0, 0};
    if (s->pend) { ex[0] = (uint32_t)s->cx0; ex[1] = (uint32_t)s->cy0; ex[2] = (uint32_t)s->cx1 + 1; ex[3] = (uint32_t)s->cy1 + 1; }
    s->pend = 0;
    uint64_t c0 = __builtin_ia32_rdtsc();
    gsm_tq_begin_batch();
    gsm_tq_mark(1);
    uint32_t w = s->bw * 64, h = s->h;
    uint32_t a[4] = {s->psm, s->bp, s->bw, 0};
    if (!s->depth) {
        gsm_bind();
        uint32_t b[4] = {0, 0, w, h};
        gsm_params(ex[0], ex[1], ex[2], ex[3], a, b);
        UINT slot = s->f32 ? 4 : 3;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, slot, 1, &s->uav, NULL);
        ID3D11DeviceContext_CSSetShader(g_ctx, s->f32 ? cs_load_c16 : cs_load_color, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, (w + 15) / 16, (h + 15) / 16, 1);
        ID3D11UnorderedAccessView *none = NULL;
        ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, slot, 1, &none, NULL);
    } else {
        cb_set(0, a);
        pipe_begin();
        D3D11_RECT sc = {0, 0, (LONG)w, (LONG)h};
        ID3D11DeviceContext_RSSetScissorRects(g_ctx, 1, &sc);
        ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 0, NULL, s->dsv);
        ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_dss[4 + 1], 0);
        ID3D11DeviceContext_OMSetBlendState(g_ctx, NULL, NULL, 0xFFFFFFFFu);
        ID3D11DeviceContext_VSSetShader(g_ctx, vs_full, NULL, 0);
        ID3D11DeviceContext_PSSetShader(g_ctx, ps_load_depth, NULL, 0);
        ID3D11DeviceContext_Draw(g_ctx, 3, 0);
        pipe_end();
    }
    gsm_tq_mark(2);
    s->hw_valid = 1;
    if (g_snap_of == s) g_snap_of = NULL;
    st.loads++;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

static void surf_range(Surf *s) { gs_buf_range(s->bp, s->bw, s->psm, s->bw * 64, s->h, &s->lo, &s->hi); }

static Surf *get_surf(int depth, uint32_t bp, uint32_t bw, uint32_t psm, uint32_t h) {
    Surf *set = depth ? g_dep : g_col, *s = NULL, *lru = NULL;
    for (int i = 0; i < NSURF && !s; i++)
        if (set[i].used && set[i].bp == bp && set[i].bw == bw && set[i].psm == psm) s = &set[i];
    if (s && h > s->h) {                     /* more rows: reload with them */
        resolve(s);
        s->hw_valid = 0;
        s->h = h;
        surf_range(s);
    }
    if (!s) {
        for (int i = 0; i < NSURF && !s; i++) {
            if (!set[i].used) s = &set[i];
            else if (!lru || set[i].last < lru->last) lru = &set[i];
        }
        if (!s) { s = lru; resolve(s); }
        int f32 = !depth && (psm == PSMCT16 || psm == PSMCT16S);
        if (s->tex && s->f32 != f32) {
            hw_flush();                      /* queued draws may still use the old texture */
            if (g_snap_of == s) g_snap_of = NULL;
            surf_release(s);
        }
        if (!s->tex && !surf_tex(s, depth, f32)) { s->used = 0; return NULL; }
        s->used = 1; s->depth = depth;
        s->bp = bp; s->bw = bw; s->psm = psm; s->h = h;
        s->hw_valid = 0; s->vram_valid = 1; s->pend = 0;
        dirty_none(s);
        surf_range(s);
    }
    s->last = ++g_clock;
    return s;
}

/* Lazy loads. A stale colour surface (GS memory changed) is not loaded before an opaque fill
 * (a sprite that writes every pixel of its rectangle, all channels, reading nothing): the
 * filled rectangle grows instead, and the first draw that keeps older pixels (or a
 * write-back, a snapshot) loads only the pixels outside it, or nothing when the fills
 * covered the surface. Each frame the game clears the shadow mask this way after
 * uploading textures over its memory. */
static void finish_load(Surf *s) {
    if (!s->pend) return;
    if (s->cx0 <= 0 && s->cy0 <= 0 && s->cx1 >= (int)(s->bw * 64) - 1 && s->cy1 >= (int)s->h - 1) {
        s->pend = 0;                         /* all of it drawn since: nothing to load */
        st.skipped++;
        return;
    }
    load(s);
}

/* s is about to be drawn to: other surfaces over its memory are written back and go stale.
 * fill: the primitive is an opaque fill of this rectangle */
static void claim(Surf *s, const int *fill) {
    for (int k = 0; k < 2 * NSURF; k++) {
        Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
        if (o == s || !o->used || !(o->lo < s->hi && s->lo < o->hi)) continue;
        resolve(o);
        o->hw_valid = 0;
    }
    if (!s->hw_valid) {
        s->pend = 0;
        if (fill && !s->depth) {
            s->pend = 1; s->hw_valid = 1;
            s->cx0 = fill[0]; s->cy0 = fill[1]; s->cx1 = fill[2]; s->cy1 = fill[3];
            if (g_snap_of == s) g_snap_of = NULL;
        } else load(s);
    } else if (s->pend) {
        if (!fill) { finish_load(s); return; }
        /* the covered area stays one rectangle: a fill inside it, or one that extends it along a
         * whole side; any other shape loads first */
        int x0 = fill[0], y0 = fill[1], x1 = fill[2], y1 = fill[3];
        if (x0 >= s->cx0 && x1 <= s->cx1 && y0 >= s->cy0 && y1 <= s->cy1) return;
        if (y0 <= s->cy0 && y1 >= s->cy1 && x0 <= s->cx1 + 1 && x1 >= s->cx0 - 1) {
            if (x0 < s->cx0) s->cx0 = x0;
            if (x1 > s->cx1) s->cx1 = x1;
            if (y0 < s->cy0) s->cy0 = y0;
            if (y1 > s->cy1) s->cy1 = y1;
        } else if (x0 <= s->cx0 && x1 >= s->cx1 && y0 <= s->cy1 + 1 && y1 >= s->cy0 - 1) {
            if (y0 < s->cy0) s->cy0 = y0;
            if (y1 > s->cy1) s->cy1 = y1;
            if (x0 < s->cx0) s->cx0 = x0;
            if (x1 > s->cx1) s->cx1 = x1;
        } else finish_load(s);
    }
}

static const Rect k_empty = {INT_MAX, INT_MAX, INT_MIN, INT_MIN};
static int rect_empty(const Rect *r) { return r->x0 > r->x1 || r->y0 > r->y1; }
static int rect_meets(const Rect *a, const Rect *b) {
    return !rect_empty(a) && !rect_empty(b) && a->x0 <= b->x1 && b->x0 <= a->x1 && a->y0 <= b->y1 && b->y0 <= a->y1;
}
static void rect_add(Rect *a, const Rect *b) {
    if (b->x0 < a->x0) a->x0 = b->x0;
    if (b->y0 < a->y0) a->y0 = b->y0;
    if (b->x1 > a->x1) a->x1 = b->x1;
    if (b->y1 > a->y1) a->y1 = b->y1;
}

static void snap_copy(Surf *s, int x0, int y0, int x1, int y1) {
    uint64_t c0 = __builtin_ia32_rdtsc();
    D3D11_BOX box = {(UINT)x0, (UINT)y0, 0, (UINT)x1 + 1, (UINT)y1 + 1, 1};
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_snap, 0, (UINT)x0, (UINT)y0, 0,
                                              (ID3D11Resource *)s->tex, 0, &box);
    st.snaps++;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

/* the snapshot matches s inside *at (alpha only: its alpha), for the draws queued from here on */
static int snap_need(Surf *s, const Rect *at, int alpha_only) {
    if (!g_snap) {
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = RT_SIZE; d.Height = RT_SIZE; d.MipLevels = 1; d.ArraySize = 1;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &g_snap))) return 0;
        if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_snap, NULL, &g_snap_srv))) {
            ID3D11Texture2D_Release(g_snap);
            g_snap = NULL;
            return 0;
        }
    }
    finish_load(s);
    if (g_snap_of != s) {
        hw_flush();
        snap_copy(s, 0, 0, (int)(s->bw * 64) - 1, (int)s->h - 1);
        g_snap_of = s;
        g_snap_rgb = g_snap_a = k_empty;
    } else if (rect_meets(at, &g_snap_a) || (!alpha_only && rect_meets(at, &g_snap_rgb))) {
        hw_flush();
        Rect r = g_snap_rgb;
        rect_add(&r, &g_snap_a);
        snap_copy(s, r.x0, r.y0, r.x1, r.y1);
        g_snap_rgb = g_snap_a = k_empty;
    }
    return 1;
}

/* ---- the exact renderer's memory accesses -------------------------------------------- */
void gs_hw_sync(uint32_t lo, uint32_t hi, int write) {
    if (!g_ok) return;
    for (int k = 0; k < 2 * NSURF; k++) {
        Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
        if (!o->used || !(o->lo < hi && lo < o->hi)) continue;
        resolve(o);
        if (write) o->hw_valid = 0;
    }
    if (write)
        for (int i = 0; i < H.ntreads; i++)
            if (lo < H.treads[i].hi && H.treads[i].lo < hi) { hw_flush(); break; }
}

void gs_hw_sync_all(void) {
    if (!g_ok) return;
    for (int k = 0; k < NSURF; k++) { resolve(&g_col[k]); resolve(&g_dep[k]); }
    hw_flush();
}

void gs_hw_reset(void) {
    if (!g_ok) return;
    hw_flush();
    for (int k = 0; k < 2 * NSURF; k++) {
        Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
        o->hw_valid = 0; o->vram_valid = 1; o->pend = 0;
        dirty_none(o);
    }
    g_snap_of = NULL;
}

/* ---- drawing --------------------------------------------------------------------------- */
static void hw_flush(void) {
    gs_gpu_execute();                        /* what the exact renderer queued comes first */
    if (!H.nverts) { H.ntreads = 0; return; }
    uint64_t c0 = __builtin_ia32_rdtsc();
    gsm_tq_begin_batch();
    uint32_t vb = put_verts();
    uint32_t rb = gsm_ring_put(&r_recs, H.recs, H.nrecs * REC_WORDS);
    cb_set(rb, NULL);
    pipe_begin();
    UINT stride = sizeof(HwVert), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout);
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &b_verts, &stride, &offset);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 2, 1, &r_recs.srv);
    if (g_snap_srv) ID3D11DeviceContext_PSSetShaderResources(g_ctx, 3, 1, &g_snap_srv);
    ID3D11DeviceContext_VSSetShader(g_ctx, vs_draw, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, ps_draw, NULL, 0);
    gsm_tq_mark(1);
    Surf *rt = NULL, *ds = NULL;
    int blend = -1, dss = -1, first = 1;
    D3D11_RECT sc = {0, 0, 0, 0};
    for (uint32_t i = 0; i < H.nruns; i++) {
        const Run *r = &H.runs[i];
        if (first || r->rt != rt || r->ds != ds) {
            ID3D11DeviceContext_OMSetRenderTargets(g_ctx, 1, &r->rt->rtv, r->ds ? r->ds->dsv : NULL);
            rt = r->rt; ds = r->ds;
        }
        if (r->blend != blend) {
            static const float zero[4] = {0, 0, 0, 0};
            ID3D11DeviceContext_OMSetBlendState(g_ctx, blend_state(r->blend), zero, 0xFFFFFFFFu);
            blend = r->blend;
        }
        if (r->dstate != dss) {
            ID3D11DeviceContext_OMSetDepthStencilState(g_ctx, g_dss[r->dstate], 0);
            dss = r->dstate;
        }
        if (first || memcmp(&r->sc, &sc, sizeof sc)) {
            ID3D11DeviceContext_RSSetScissorRects(g_ctx, 1, &r->sc);
            sc = r->sc;
        }
        first = 0;
        ID3D11DeviceContext_Draw(g_ctx, r->count, vb + r->first);
    }
    gsm_tq_mark(2);
    pipe_end();
    gsm_debug_messages();
    st.flushes++;
    st.draws += H.nruns;
    H.nverts = H.nrecs = H.nruns = 0;
    H.ntreads = 0;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

void gs_hw_flush(void) {
    if (g_ok) hw_flush();
}

static void add_tread(uint32_t lo, uint32_t hi) {
    for (int i = 0; i < H.ntreads; i++)
        if (lo <= H.treads[i].hi && H.treads[i].lo <= hi) {
            if (lo < H.treads[i].lo) H.treads[i].lo = lo;
            if (hi > H.treads[i].hi) H.treads[i].hi = hi;
            return;
        }
    if (H.ntreads == MAX_TREADS) {           /* full: one range over everything (flushes more often) */
        for (int i = 1; i < H.ntreads; i++) {
            if (H.treads[i].lo < H.treads[0].lo) H.treads[0].lo = H.treads[i].lo;
            if (H.treads[i].hi > H.treads[0].hi) H.treads[0].hi = H.treads[i].hi;
        }
        H.ntreads = 1;
    }
    H.treads[H.ntreads].lo = lo;
    H.treads[H.ntreads].hi = hi;
    H.ntreads++;
}

static void add_run(Surf *rt, Surf *ds, int blend, int dstate, const D3D11_RECT *sc, uint32_t n) {
    Run *r = H.nruns ? &H.runs[H.nruns - 1] : NULL;
    if (r && r->rt == rt && r->ds == ds && r->blend == blend && r->dstate == dstate && !memcmp(&r->sc, sc, sizeof *sc) &&
        r->first + r->count == H.nverts) {
        r->count += n;
    } else {
        r = &H.runs[H.nruns++];
        r->rt = rt; r->ds = ds; r->blend = blend; r->dstate = dstate; r->sc = *sc;
        r->first = H.nverts; r->count = n;
    }
    H.nverts += n;
}

static uint32_t add_rec(const uint32_t *rec) {
    if (H.nrecs && !memcmp(&H.recs[(H.nrecs - 1) * REC_WORDS], rec, REC_WORDS * 4)) return H.nrecs - 1;
    memcpy(&H.recs[H.nrecs * REC_WORDS], rec, REC_WORDS * 4);
    return H.nrecs++;
}

static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static float zdepth(uint32_t z, uint32_t zpsm) {
    uint32_t m = zpsm == PSMZ24 ? 0xFFFFFFu : 0xFFFFu;
    return (float)(z > m ? m : z) / 16777216.0f;
}

static void tex_coords(const Setup *S, float s, float t, float q, float u, float v, float *tu, float *tv) {
    if (S->fst) { *tu = u; *tv = v; return; }
    if (q == 0.0f) q = 1e-10f;
    *tu = s / q * (float)S->tw;
    *tv = t / q * (float)S->th;
}

/* the memory the exact renderer will use for this primitive: made current */
static void fallback(const Setup *S, int why) {
    st.fb[why]++;
    if (g_dbg)
        fprintf(stderr, "hw fallback %s: fb %05x/%u psm %02x msk %08x z %05x psm %02x zte %d ztst %d zmsk %d sc %d,%d-%d,%d "
                        "tme %d tex %05x/%u psm %02x %ux%u abe %d %d%d%d%d fix %d date %d datm %d ate %d atst %d afail %d\n",
                k_reason[why], S->fbp, S->fbw, S->fpsm, S->fbmsk, S->zbp, S->zpsm, S->zte, S->ztst, S->zmsk, S->scax0,
                S->scay0, S->scax1, S->scay1, S->tme, S->tbp, S->tbw, S->tpsm, S->tw, S->th, S->abe, S->ba, S->bb, S->bc,
                S->bd, S->fix, S->date, S->datm, S->ate, S->atst, S->afail);
    if (!g_ok) return;
    uint32_t lo, hi;
    gs_buf_range(S->fbp, S->fbw, S->fpsm, (uint32_t)S->scax1 + 1, (uint32_t)S->scay1 + 1, &lo, &hi);
    gs_hw_sync(lo, hi, 1);
    if (S->zte) {
        gs_buf_range(S->zbp, S->fbw, S->zpsm, (uint32_t)S->scax1 + 1, (uint32_t)S->scay1 + 1, &lo, &hi);
        gs_hw_sync(lo, hi, !S->zmsk);
    }
    if (S->tme) {
        gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &lo, &hi);
        gs_hw_sync(lo, hi, 0);
    }
}

/* the largest source alpha the primitive can have, assuming texture alpha up to 0x80 (the PS2
 * convention: the renderer has no cheap way to know a texture's alpha) */
static int alpha_bound(const Setup *S, int type, int gouraud, const Vtx *v) {
    int af = type == 6 ? v[1].a : v[2].a;
    if (type == 3 && gouraud)
        for (int k = 0; k < 2; k++)
            if (v[k].a > af) af = v[k].a;
    if (!S->tme || !S->tcc) return af;
    switch (S->tfx) {
    case 0: return af;                       /* modulate: At * Af >> 7 */
    case 2: return 128 + af;                 /* highlight: At + Af */
    default: return 128;                     /* decal, highlight 2: At */
    }
}

static int unsupported(const Setup *S, int type, int need_z, int *bmode, int *pre, int *shb) {
    if (type != 3 && type != 6) return R_TYPE;
    if (S->fpsm != PSMCT32 && S->fpsm != PSMCT24 &&
        S->fpsm != PSMCT16 && S->fpsm != PSMCT16S)
        return R_FPSM;
    if (need_z && S->zpsm != PSMZ24 && S->zpsm != PSMZ16 && S->zpsm != PSMZ16S) return R_ZPSM;
    if (S->fbmsk != 0 && S->fbmsk != 0xFF000000u && S->fbmsk != 0xFFFFFFFFu) return R_FBMSK;
    if (S->ate && S->atst != 1 && S->afail != 0) return R_AFAIL;
    if (!S->fbw || S->fbw * 64 > RT_SIZE || S->scax0 < 0 || S->scay0 < 0 || S->scax1 >= (int32_t)(S->fbw * 64) ||
        S->scay1 >= RT_SIZE)
        return R_SIZE;
    /* a blend the blender cannot do: the shader blends, reading the target's snapshot */
    if ((*bmode = blend_mode(S, pre)) < 0) {
        *bmode = 0;
        *shb = 1;
    }
    return -1;
}

int gs_hw_prim(const Setup *S, int type, int gouraud, const Vtx *v) {
    if (!g_ok) return 0;
    if (S->zte && S->ztst == 0) { st.hw++; return 1; }      /* the depth test never passes */
    int need_z = S->zte && (S->ztst >= 2 || !S->zmsk);
    int bmode = 0, pre = 0, shb = 0, why = unsupported(S, type, need_z, &bmode, &pre, &shb);
    /* the blender's factor stops at 1.0: a source alpha above 128 as C with Cd in the sum
     * (A or B = Cd) needs the shader's blend */
    int c16 = S->fpsm == PSMCT16 || S->fpsm == PSMCT16S;
    if (why < 0 && c16) {
        /* 16-bit frames: no blending, A = B, or the shader's (A - B) * C (pre); added to Cd
         * only with COLCLAMP off (the float sum wraps at the write-back, it never clamps) */
        int ab = S->abe && S->ba != S->bb;
        int cs_only = ab && S->ba != 1 && S->bb != 1 && S->ba != 3 && S->bb != 3 && S->bd != 3 && S->bc != 3 && !S->pabe;
        if (ab && cs_only && S->bd == 1 && !S->colclamp) {
            pre = 1; shb = 0;
            bmode = S->ba == 0 ? BM_PRE_ADD : BM_PRE_SUB;
        } else if (ab && (!cs_only || S->bd == 1)) why = R_BLEND;
        else if (shb) why = R_BLEND;
        if (why < 0 && (S->date || (S->abe && S->bc == 1 && ab))) why = R_DATE;
    }
    if (why < 0 && !c16 && bmode >= 1 && bmode <= 27 && S->ba != S->bb && (S->ba == 1 || S->bb == 1) &&
        S->bc == 0 && alpha_bound(S, type, gouraud, v) > 128) {
        bmode = 0;
        shb = 1;
    }
    uint32_t h = (uint32_t)S->scay1 + 1, flo = 0, fhi = 0, zlo = 0, zhi = 0, tlo = 0, thi = 0;
    if (why < 0) {
        gs_buf_range(S->fbp, S->fbw, S->fpsm, S->fbw * 64, h, &flo, &fhi);
        if (need_z) gs_buf_range(S->zbp, S->fbw, S->zpsm, S->fbw * 64, h, &zlo, &zhi);
        if (need_z && flo < zhi && zlo < fhi) why = R_ALIAS;
        /* a texture over the frame or depth buffer (feedback) is fine: textures are read from
         * GS memory, which the surface is written back to first, so the primitive sees the
         * picture from before it, as the exact renderer's snapshot */
        else if (S->tme) {
            gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &tlo, &thi);
            /* a pass over the target itself (the soften pass, full screen, once a frame): blended
             * exactly by the shader, as the blender's rounding would show over the whole picture */
            if (tlo < fhi && flo < thi && bmode >= 1 && bmode <= 27) { bmode = 0; shb = 1; }
        }
    }
    if (why >= 0) { fallback(S, why); return 0; }

    /* the pixels it can touch (for the write-back), as the exact renderer's bounding box */
    int32_t bx0, by0, bx1, by1;
    if (type == 6) {
        int32_t x0 = v[0].x < v[1].x ? v[0].x : v[1].x, x1 = v[0].x < v[1].x ? v[1].x : v[0].x;
        int32_t y0 = v[0].y < v[1].y ? v[0].y : v[1].y, y1 = v[0].y < v[1].y ? v[1].y : v[0].y;
        bx0 = (x0 + 15) >> 4; bx1 = ((x1 + 15) >> 4) - 1;
        by0 = (y0 + 15) >> 4; by1 = ((y1 + 15) >> 4) - 1;
    } else {
        int32_t mnx = v[0].x, mxx = v[0].x, mny = v[0].y, mxy = v[0].y;
        for (int k = 1; k < 3; k++) {
            if (v[k].x < mnx) mnx = v[k].x;
            if (v[k].x > mxx) mxx = v[k].x;
            if (v[k].y < mny) mny = v[k].y;
            if (v[k].y > mxy) mxy = v[k].y;
        }
        bx0 = (mnx + 15) >> 4; bx1 = mxx >> 4; by0 = (mny + 15) >> 4; by1 = mxy >> 4;
    }
    if (bx0 < S->scax0) bx0 = S->scax0;
    if (by0 < S->scay0) by0 = S->scay0;
    if (bx1 > S->scax1) bx1 = S->scax1;
    if (by1 > S->scay1) by1 = S->scay1;
    st.hw++;
    if (bx0 > bx1 || by0 > by1) return 1;                    /* no pixels */
    uint32_t wmask = S->fbmsk == 0 ? 15 : S->fbmsk == 0xFF000000u ? 7 : 0;
    int zwrite = need_z && !S->zmsk;
    if (!wmask && !zwrite) return 1;                         /* writes nothing */

    Surf *rt = get_surf(0, S->fbp, S->fbw, S->fpsm, h);
    Surf *ds = need_z ? get_surf(1, S->zbp, S->fbw, S->zpsm, h) : NULL;
    if (!rt || (need_z && !ds)) { st.hw--; fallback(S, R_SIZE); return 0; }
    /* an opaque fill: a sprite writing every pixel of its rectangle, all channels, reading nothing */
    int fill[4] = {bx0, by0, bx1, by1};
    int is_fill = type == 6 && bmode == 0 && !pre && !shb && wmask == 15 && !(S->date && S->fpsm != PSMCT24) &&
                  !(S->ate && S->atst != 1) && !(S->zte && S->ztst >= 2);
    claim(rt, is_fill ? fill : NULL);
    if (ds) claim(ds, NULL);
    if (S->tme) {
        for (int k = 0; k < 2 * NSURF; k++) {                /* textures drawn here: written back */
            Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
            if (o->used && !o->vram_valid && o->lo < thi && tlo < o->hi) resolve(o);
        }
    }
    /* destination reads: DATE, C = Ad (a 24-bit frame has no alpha: C = 128 then, DATE passes),
     * shader blending */
    int date = S->date && S->fpsm != PSMCT24, c_ad = (pre || shb) && S->bc == 1 && S->fpsm != PSMCT24;
    Rect box = {bx0, by0, bx1, by1};
    if (g_dbg && (date || c_ad || shb))
        fprintf(stderr, "hw snap use: fb %05x psm %02x date %d c_ad %d shb %d pre %d bmode %d blend %d%d%d%d fix %d tme %d box %d,%d-%d,%d\n",
                S->fbp, S->fpsm, date, c_ad, shb, pre, bmode, S->ba, S->bb, S->bc, S->bd, S->fix, S->tme, bx0, by0, bx1, by1);
    if ((date || c_ad || shb) && !snap_need(rt, &box, !shb)) { st.hw--; fallback(S, R_BLEND); return 0; }
    if (H.nverts + 6 > MAX_VERTS || H.nrecs >= MAX_RECS || H.nruns >= MAX_RUNS) hw_flush();
    if (S->tme) add_tread(tlo, thi);
    rt->vram_valid = 0;
    if (bx0 < rt->dx0) rt->dx0 = bx0;
    if (by0 < rt->dy0) rt->dy0 = by0;
    if (bx1 > rt->dx1) rt->dx1 = bx1;
    if (by1 > rt->dy1) rt->dy1 = by1;
    if (zwrite) {
        ds->vram_valid = 0;
        if (bx0 < ds->dx0) ds->dx0 = bx0;
        if (by0 < ds->dy0) ds->dy0 = by0;
        if (bx1 > ds->dx1) ds->dx1 = bx1;
        if (by1 > ds->dy1) ds->dy1 = by1;
    }

    /* the record: what the pixel shader needs besides the vertices */
    uint32_t rec[REC_WORDS] = {0};
    uint32_t flags = (S->fge ? H_FGE : 0) | (S->fba ? H_FBA : 0) | (type == 3 && gouraud ? H_GOURAUD : 0) |
                     (S->bc == 0 ? H_C_AS : 0) | (date ? H_DATE : 0) | (date && S->datm ? H_DATM : 0) |
                     (pre ? H_PRE : 0) | (shb ? H_SHB : 0) | (c16 ? H_C16 : 0);
    if (S->tme) {
        flags |= H_TME | (type == 6 ? H_SPRITE : S->fst ? 0 : H_STQ);
        rec[0] = S->tbp; rec[1] = S->tbw; rec[2] = S->tpsm; rec[3] = S->tw; rec[4] = S->th;
        rec[5] = (uint32_t)S->tfx | ((uint32_t)S->tcc << 2) | (S->cpsm << 4) | (S->csa << 8) |
                 ((uint32_t)S->bilinear << 13) | ((uint32_t)S->wms << 14) | ((uint32_t)S->wmt << 16);
        rec[6] = (uint32_t)S->minu; rec[7] = (uint32_t)S->maxu; rec[8] = (uint32_t)S->minv; rec[9] = (uint32_t)S->maxv;
        rec[10] = BITS(S->texa, 0, 8) | (BITS(S->texa, 15, 1) << 8) | (BITS(S->texa, 32, 8) << 16);
        rec[11] = gsm_clut_slot();
    }
    rec[12] = flags;
    if (S->fge) rec[13] = S->fogr | (S->fogg << 8) | (S->fogb << 16);
    if (S->ate && S->atst != 1) rec[14] = 1u | ((uint32_t)S->atst << 1) | ((uint32_t)S->aref << 4);
    /* FIX, and for H_PRE and H_SHB: C (0 As, 1 Ad, 2 FIX), A, B, D, COLCLAMP, PABE */
    uint32_t bc = S->bc == 1 && !c_ad ? 2 : (uint32_t)S->bc, fix = S->bc == 1 && !c_ad ? 128 : (uint32_t)S->fix;
    rec[15] = (fix & 255) | (bc << 8) | ((uint32_t)S->ba << 10) | ((uint32_t)S->bb << 12) | ((uint32_t)S->bd << 14) |
              ((uint32_t)S->colclamp << 16) | ((uint32_t)S->pabe << 17);
    uint32_t ri = add_rec(rec);

    HwVert *o = &H.verts[H.nverts];
    uint32_t n;
    if (type == 3) {
        const Vtx *fl = &v[2];
        for (int k = 0; k < 3; k++) {
            const Vtx *c = gouraud ? &v[k] : fl;
            HwVert *q = &o[k];
            memset(q, 0, sizeof *q);
            q->x = (float)v[k].x / 16.0f; q->y = (float)v[k].y / 16.0f;
            q->z = need_z ? zdepth(v[k].z, S->zpsm) : 0;
            q->r = c->r; q->g = c->g; q->b = c->b; q->a = c->a;
            if (S->fst) { q->s = v[k].u; q->t = v[k].v; q->q = 1; }
            else { q->s = v[k].s; q->t = v[k].t; q->q = v[k].q; }
            q->f = v[k].f;
            q->rec = ri;
        }
        n = 3;
    } else {
        const Vtx *v0 = &v[0], *v1 = &v[1];
        int32_t x0 = v0->x, x1 = v1->x, y0 = v0->y, y1 = v1->y;
        float u0 = 0, v0t = 0, u1 = 0, v1t = 0;
        if (S->tme) {
            tex_coords(S, v0->s, v0->t, v1->q, v0->u, v0->v, &u0, &v0t);
            tex_coords(S, v1->s, v1->t, v1->q, v1->u, v1->v, &u1, &v1t);
        }
        if (x0 > x1) { int32_t t = x0; x0 = x1; x1 = t; float f = u0; u0 = u1; u1 = f; }
        if (y0 > y1) { int32_t t = y0; y0 = y1; y1 = t; float f = v0t; v0t = v1t; v1t = f; }
        HwVert base;
        memset(&base, 0, sizeof base);
        base.z = need_z ? zdepth(v1->z, S->zpsm) : 0;
        base.r = v1->r; base.g = v1->g; base.b = v1->b; base.a = v1->a;
        base.f = v1->f;
        base.rec = ri;
        base.su[0] = u0; base.su[1] = u1; base.su[2] = v0t; base.su[3] = v1t;
        base.sx[0] = (uint32_t)x0; base.sx[1] = (uint32_t)y0;
        base.sx[2] = fbits(x1 > x0 ? 1.0f / (float)(x1 - x0) : 0);
        base.sx[3] = fbits(y1 > y0 ? 1.0f / (float)(y1 - y0) : 0);
        static const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
        for (int k = 0; k < 6; k++) {
            o[k] = base;
            o[k].x = (float)(corner[k][0] ? x1 : x0) / 16.0f;
            o[k].y = (float)(corner[k][1] ? y1 : y0) / 16.0f;
        }
        n = 6;
    }
    D3D11_RECT sc = {S->scax0, S->scay0, S->scax1 + 1, S->scay1 + 1};
    int dstate = ds ? (zwrite ? 4 : 0) + S->ztst : 0;
    add_run(rt, ds, bmode * 16 + (int)wmask, dstate, &sc, n);
    if (g_snap_of == rt) {                                   /* the snapshot no longer matches here */
        if (wmask & 7) rect_add(&g_snap_rgb, &box);
        if (wmask & 8) rect_add(&g_snap_a, &box);
    }
    return 1;
}

/* ---- statistics ---------------------------------------------------------------------- */
void gs_hw_log_stats(void) {
    uint64_t fb = 0;
    char why[512];
    int at = 0;
    why[0] = 0;
    for (int k = 0; k < R_COUNT; k++) {
        fb += st.fb[k];
        if (st.fb[k] && at < (int)sizeof why - 64)
            at += snprintf(why + at, sizeof why - (size_t)at, "%s%s %llu", at ? ", " : "", k_reason[k],
                           (unsigned long long)st.fb[k]);
    }
    gs_logf("hardware renderer: %llu primitives drawn, %llu by the exact renderer (%s); %llu loads (%llu not needed), "
            "%llu write-backs, %llu target copies, %llu batches, %llu draw calls",
            (unsigned long long)st.hw, (unsigned long long)fb, at ? why : "-", (unsigned long long)st.loads,
            (unsigned long long)st.skipped, (unsigned long long)st.resolves, (unsigned long long)st.snaps, (unsigned long long)st.flushes,
            (unsigned long long)st.draws);
}

void gs_hw_vblank(void) {
    static int n;
    if (++n % 600 == 0) {                    /* every ten seconds or so */
        gs_hw_log_stats();
        memset(&st, 0, sizeof st);
    }
}
