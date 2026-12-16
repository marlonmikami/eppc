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
#include "font_hi.h"
#include "prompt_hi.h"
#include "picture_hi.h"
#include "pack_hi.h"
#include "thread_check.h"

extern const char g_gs_hw_hlsl[];           /* gs_hw.hlsl, embedded at build time */
extern const unsigned g_gs_hw_hlsl_size;

#define g_dev gsm_dev
#define g_ctx gsm_ctx

#define RT_SIZE 1024
#define NSURF 12                             /* per kind (frame, depth) */
#define REC_WORDS 20
#define MAX_VERTS 98304                      /* per batch */
#define MAX_RECS 16384
#define MAX_RUNS 4096
#define MAX_TREADS 32
#define RING_VERTS (1u << 18)
#define RING_RECS (1u << 20)                 /* words */
#define TRI_WORDS 40                         /* gs_hw.hlsl, "triangles" */
#define MAX_TRIS 16384
#define RING_TRIS (1u << 21)                 /* words */

/* record flags (gs_hw.hlsl) */
enum { H_TME = 1, H_FGE = 2, H_GOURAUD = 4, H_FBA = 8, H_STQ = 16, H_C_AS = 32, H_SPRITE = 64, H_DATE = 128,
       H_DATM = 256, H_PRE = 512, H_SHB = 1024, H_C16 = 2048, H_TRI = 4096, H_ZOUT = 8192, H_FLOOR = 16384 };

/* blend modes past the 27 (A, B, D) forms: the shader computes (A - B) * C >> 7 itself (H_PRE)
 * and the blender adds it to Cd or takes it from Cd */
/* BM_FLOOR + k: the four common forms with the GS's truncation (H_FLOOR, gs_hw.hlsl):
 * 0 (Cs - Cd) F + Cd, 1 Cs F + Cd, 2 Cd - Cs F, 3 (Cd - Cs) F + Cs */
enum { BM_PRE_ADD = 28, BM_PRE_SUB = 29, BM_FLOOR = 30, BM_COUNT = 34 };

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
    int amax;                                /* the largest alpha drawn to it ("texture alpha") */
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
    void *pack;                              /* a texture pack's picture (t12), NULL: none read */
    D3D11_RECT sc;
    uint32_t first, count;
} Run;

static struct {
    HwVert verts[MAX_VERTS];
    uint32_t recs[MAX_RECS * REC_WORDS];
    uint32_t tris[MAX_TRIS * TRI_WORDS];
    Run runs[MAX_RUNS];
    uint32_t nverts, nrecs, nruns, ntris;
    struct { uint32_t lo, hi; } treads[MAX_TREADS];   /* texture blocks the queued draws read */
    int ntreads;
    struct Surf *tsurf;                      /* the surface the queued draws read directly (t1) */
    int big;                                 /* the larger picture they read (g_big index + 1), 0: none */
} H;

static int g_ok;
static int g_dbg;                            /* GS_HW_DEBUG: each fallback and destination read on stderr */
static int g_bbox;                           /* GS_HW_BBOX: triangles drawn as their pixel box (a check) */
static int g_no_floor;                       /* GS_HW_NO_FLOOR: the blender's own rounding (A/B checks) */
/* the internal resolution scale S (docs/HIGH_RESOLUTION.md): S x S samples per GS pixel; sample
 * (0, 0) is the GS's own, so what goes back to GS memory is the same at every scale.
 * GS_SCALE (tools, tests) or EP_RESOLUTION_SCALE; 1 to 8 */
static int g_scale = 1;
#define SC(v) ((v) * g_scale)
/* direct reads (docs/HIGH_RESOLUTION.md 4.3): a sprite whose texture is a drawn colour surface in
 * the same layout reads the surface (each texel's own sample) instead of GS memory after a
 * write-back, which at S > 1 would give the native picture. On at S > 1; GS_DIRECT=0/1 forces
 * it (1 at native: a check that it gives exactly the write-back's values) */
static int g_direct;
static ID3D11VertexShader *vs_draw, *vs_full;
static ID3D11PixelShader *ps_draw, *ps_load_depth;
static ID3D11ComputeShader *cs_load_color, *cs_resolve_color, *cs_resolve_depth, *cs_load_c16, *cs_resolve_c16,
    *cs_display_surf;
static ID3D11RasterizerState *g_rs;
static ID3D11BlendState *g_blend[BM_COUNT * 16];  /* [mode (0 off, 1 + a*9 + b*3 + d, BM_PRE_*)][write mask] */
static ID3D11DepthStencilState *g_dss[8];   /* [write * 4 + func (0 off, 1 always, 2 gequal, 3 greater)] */
static ID3D11Buffer *b_hw;                   /* cbuffer Hw */
static GsmRing r_recs, r_tris;
static ID3D11Buffer *b_verts;                /* vertex buffer, filled as a ring */
static uint32_t g_vpos = RING_VERTS;
static ID3D11InputLayout *g_layout;

/* a copy of one colour surface for the pixel shader's destination reads (DATE, C = Ad,
 * shader blending). It matches the surface outside the rectangles drawn since it was taken
 * (colour, alpha); a primitive that reads where they are flushes and copies them again. A
 * load of the surface drops it. */
typedef struct Rect { int x0, y0, x1, y1; } Rect;   /* inclusive; x0 > x1: empty */
static ID3D11Texture2D *g_snap;
/* the sharper dialog font (font_hi.c): its cells at scale S, read by font sprites (t8, s0) */
static ID3D11Texture2D *g_font_tex;
static ID3D11ShaderResourceView *g_font_srv;
static ID3D11SamplerState *g_font_smp;
static ID3D11SamplerState *g_pack_smp[4];    /* s1-s4: a pack's pictures, repeated across (1) and down (2) */
/* the sharper button prompts (prompt_hi.c): the pictures (t9) and their table (t10) */
static ID3D11Texture2D *g_prompt_tex;
static ID3D11ShaderResourceView *g_prompt_srv, *g_prompt_tab_srv;
static ID3D11Buffer *g_prompt_tab;
static uint32_t g_prompt_at;                 /* where the places start in the table */
/* larger pictures in place of whole textures (picture_hi.c): t11, one a batch */
typedef struct { ID3D11Texture2D *tex; ID3D11ShaderResourceView *srv; uint32_t w, h, ref[5], serial, pw; } BigPic;
static BigPic g_big[PICTURE_HI_N];
static ID3D11ShaderResourceView *g_snap_srv;
static const Surf *g_snap_of;
static Rect g_snap_rgb, g_snap_a;

static struct { uint64_t hw, fb[R_COUNT], loads, skipped, resolves, flushes, draws, snaps, direct; } st;

static void hw_flush(void);
static void alpha_from_vram(void);
static void alpha_merge(uint32_t lo, uint32_t hi, int a);

/* ---- set-up ------------------------------------------------------------------------ */
/* the vertex and pixel shaders: GS memory read-only, drawn surfaces as textures (gs_mem.hlsl) */
#define PS_DEFINES "#define GS_PS 1\n#define GS_HW_DIRECT 1"

static void *shader(const char *entry, const char *profile, size_t *n) {
    const char *src[1] = {g_gs_hw_hlsl};
    unsigned size[1] = {g_gs_hw_hlsl_size};
    return gsm_shader_code(profile[0] == 'c' ? NULL : PS_DEFINES, src, size, 1, entry, profile, n);
}

/* the shaders gs_hw_init uses (keep the two lists together) */
int gs_hw_compile_shaders(void) {
    static const char *const gfx[][2] = {{"vs_draw", "vs_5_0"}, {"vs_full", "vs_5_0"}, {"ps_draw", "ps_5_0"},
                                         {"ps_load_depth", "ps_5_0"}};
    static const char *const cs[] = {"cs_load_color", "cs_resolve_color", "cs_resolve_depth", "cs_load_c16",
                                     "cs_resolve_c16", "cs_display_surf"};
    const char *src[1] = {g_gs_hw_hlsl};
    unsigned size[1] = {g_gs_hw_hlsl_size};
    int bad = 0;
    for (int k = 0; k < 4; k++) bad += !gsm_precompile(PS_DEFINES, src, size, 1, gfx[k][0], gfx[k][1]);
    for (int k = 0; k < 6; k++) bad += !gsm_precompile(NULL, src, size, 1, cs[k], "cs_5_0");
    return bad;
}

int gs_hw_init(void) {
    if (g_ok) return 1;
    g_dbg = getenv("GS_HW_DEBUG") != NULL;
    g_bbox = getenv("GS_HW_BBOX") != NULL;
    g_no_floor = getenv("GS_HW_NO_FLOOR") != NULL;
    const char *sc = getenv("GS_SCALE");
    if (!sc) sc = getenv("EP_RESOLUTION_SCALE");
    g_scale = sc ? atoi(sc) : 1;
    if (g_scale < 1) g_scale = 1;
    if (g_scale > 8) g_scale = 8;
    picture_hi_scale(g_scale);
    const char *dr = getenv("GS_DIRECT");
    g_direct = dr ? atoi(dr) != 0 : g_scale > 1;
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
    cs_display_surf = gsm_compute_shader(src, size, 1, "cs_display_surf");
    if (!vs_draw || !g_layout || !vs_full || !ps_draw || !ps_load_depth || !cs_load_color || !cs_resolve_color ||
        !cs_resolve_depth || !cs_load_c16 || !cs_resolve_c16 || !cs_display_surf)
        return 0;
    if (!gsm_ring_init(&r_recs, 4, RING_RECS) || !gsm_ring_init(&r_tris, 4, RING_TRIS)) return 0;
    D3D11_BUFFER_DESC d = {0};
    d.ByteWidth = RING_VERTS * sizeof(HwVert);
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_verts))) return 0;
    memset(&d, 0, sizeof d);
    d.ByteWidth = 80;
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
    alpha_from_vram();                       /* at start: GS memory as the CPU has it */
    gs_logf("hardware renderer: shaders ready in %.0f ms, scale %d%s", (double)GetTickCount64() - t0, g_scale,
            g_direct ? ", direct reads of drawn surfaces" : "");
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
    if (mode >= BM_FLOOR) {
        /* the GS truncates ((A - B) * C >> 7): the shader gives its term less (or for Cd - Cs F
         * more) just under half a level, so the blender's rounding to nearest lands there */
        static const D3D11_BLEND dst[4] = {D3D11_BLEND_INV_SRC1_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_ONE,
                                           D3D11_BLEND_SRC1_ALPHA};
        t->BlendEnable = TRUE;
        t->SrcBlend = D3D11_BLEND_ONE; t->DestBlend = dst[mode - BM_FLOOR];
        t->BlendOp = mode - BM_FLOOR == 2 ? D3D11_BLEND_OP_REV_SUBTRACT : D3D11_BLEND_OP_ADD;
    } else if (mode >= BM_PRE_ADD) {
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
static void cb_set(uint32_t rec_base, uint32_t tri_base, const uint32_t a[4]) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(1, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_hw, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))))
        return;
    float *f = (float *)m.pData;
    uint32_t *u = (uint32_t *)m.pData;
    f[0] = 2.0f / RT_SIZE; f[1] = 2.0f / RT_SIZE;
    u[2] = rec_base; u[3] = tri_base;
    for (int k = 0; k < 4; k++) u[4 + k] = a ? a[k] : 0;
    f[8] = 0.5f / (float)g_scale;
    u[9] = (uint32_t)g_scale;
    u[10] = u[11] = 0;
    const BigPic *b = H.big ? &g_big[H.big - 1] : NULL;
    for (int k = 0; k < 4; k++) u[12 + k] = b ? b->ref[k] : 0;
    f[16] = b ? (float)b->w : 1; f[17] = b ? (float)b->h : 1;
    float lod = b ? log2f((float)b->pw / (float)b->w / (float)g_scale) : 0;   /* smaller than it is: its mip levels */
    f[18] = lod > 0 ? lod : 0;
    f[19] = b ? (float)b->ref[4] : 0;
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_hw, 0);
}

static void pipe_begin(void) {
    gsm_bind_ps();
    ID3D11DeviceContext_IASetInputLayout(g_ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_RSSetState(g_ctx, g_rs);
    D3D11_VIEWPORT vp = {0, 0, (FLOAT)SC(RT_SIZE), (FLOAT)SC(RT_SIZE), 0, 1};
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

/* every surface texture (and the target copy) is g_rt_w x g_rt_h GS pixels times S: the
 * largest frame in use, not RT_SIZE squares (at 6x a 1024 square float surface is 604 MB).
 * One size for all: Direct3D wants the colour and depth targets of a draw equally large. The
 * viewport stays RT_SIZE * S (pixels past the texture are clipped). size_for grows it. */
static int g_rt_w, g_rt_h;

static int surf_tex(Surf *s, int depth, int f32) {
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = SC(g_rt_w); d.Height = SC(g_rt_h); d.MipLevels = 1; d.ArraySize = 1;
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
        g_tq_kind = GSM_TQ_HW_WRITEBACK;
        gsm_tq_begin_batch();
        gsm_tq_mark(1);
        gsm_bind();
        uint32_t a[4] = {s->psm, s->bp, s->bw, (uint32_t)g_scale};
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
    g_tq_kind = GSM_TQ_HW_LOAD;
    gsm_tq_begin_batch();
    gsm_tq_mark(1);
    uint32_t w = s->bw * 64, h = s->h;
    uint32_t a[4] = {s->psm, s->bp, s->bw, (uint32_t)g_scale};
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
        cb_set(0, 0, a);
        pipe_begin();
        D3D11_RECT sc = {0, 0, (LONG)SC(w), (LONG)SC(h)};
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

/* every surface written back and dropped: they come back, loaded from GS memory, at the new
 * size or scale when next drawn to */
static void drop_all(void) {
    hw_flush();
    for (int k = 0; k < 2 * NSURF; k++) {
        Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
        if (o->used) {
            finish_load(o);
            resolve(o);
            alpha_merge(o->lo, o->hi, o->amax);
            o->used = 0;
        }
        surf_release(o);
    }
    if (g_snap_srv) ID3D11ShaderResourceView_Release(g_snap_srv);
    if (g_snap) ID3D11Texture2D_Release(g_snap);
    g_snap = NULL; g_snap_srv = NULL; g_snap_of = NULL;
}

static void size_for(uint32_t w, uint32_t h) {
    if ((int)w <= g_rt_w && (int)h <= g_rt_h) return;
    int nw = g_rt_w > (int)w ? g_rt_w : (int)((w + 63) & ~63u), nh = g_rt_h > (int)h ? g_rt_h : (int)((h + 63) & ~63u);
    drop_all();
    g_rt_w = nw; g_rt_h = nh;
    gs_logf("hardware renderer: surfaces %dx%d (%dx%d at scale %d, %.0f MB each, %.0f MB a 16-bit one)", nw, nh, SC(nw),
            SC(nh), g_scale, SC(nw) * (double)SC(nh) * 4 / 1048576.0, SC(nw) * (double)SC(nh) * 16 / 1048576.0);
}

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
        if (!s) { s = lru; resolve(s); alpha_merge(s->lo, s->hi, s->amax); }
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
        s->amax = 0;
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
    D3D11_BOX box = {(UINT)SC(x0), (UINT)SC(y0), 0, (UINT)SC(x1 + 1), (UINT)SC(y1 + 1), 1};
    g_tq_kind = GSM_TQ_HW_COPY;
    gsm_tq_begin_batch();
    gsm_tq_mark(1);
    ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)g_snap, 0, box.left, box.top, 0,
                                              (ID3D11Resource *)s->tex, 0, &box);
    gsm_tq_mark(2);
    st.snaps++;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

/* the snapshot matches s inside *at (alpha only: its alpha), for the draws queued from here on */
static int snap_need(Surf *s, const Rect *at, int alpha_only) {
    if (!g_snap) {
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = SC(g_rt_w); d.Height = SC(g_rt_h); d.MipLevels = 1; d.ArraySize = 1;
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
    TC_GPU();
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
    for (int k = 0; k < 2 * NSURF; k++) (k < NSURF ? &g_col[k] : &g_dep[k - NSURF])->amax = 0;
    alpha_from_vram();                       /* g_gs_vram is the new memory */
}

/* ---- drawing --------------------------------------------------------------------------- */
static void hw_flush(void) {
    gs_gpu_execute();                        /* what the exact renderer queued comes first */
    if (!H.nverts) { H.ntreads = 0; H.tsurf = NULL; H.big = 0; return; }
    uint64_t c0 = __builtin_ia32_rdtsc();
    g_tq_kind = GSM_TQ_HW_DRAW;
    gsm_tq_begin_batch();
    uint32_t vb = put_verts();
    uint32_t rb = gsm_ring_put(&r_recs, H.recs, H.nrecs * REC_WORDS);
    uint32_t tb = H.ntris ? gsm_ring_put(&r_tris, H.tris, H.ntris * TRI_WORDS) : 0;
    cb_set(rb, tb, NULL);
    pipe_begin();
    UINT stride = sizeof(HwVert), offset = 0;
    ID3D11DeviceContext_IASetInputLayout(g_ctx, g_layout);
    ID3D11DeviceContext_IASetVertexBuffers(g_ctx, 0, 1, &b_verts, &stride, &offset);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 2, 1, &r_recs.srv);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 4, 1, &r_tris.srv);
    if (g_snap_srv) ID3D11DeviceContext_PSSetShaderResources(g_ctx, 3, 1, &g_snap_srv);
    if (H.tsurf) ID3D11DeviceContext_PSSetShaderResources(g_ctx, 1, 1, &H.tsurf->srv);
    if (g_font_srv) {
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 8, 1, &g_font_srv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_font_smp);
    }
    if (g_prompt_srv) {
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 9, 1, &g_prompt_srv);
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 10, 1, &g_prompt_tab_srv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_font_smp);
    }
    if (H.big) {
        ID3D11DeviceContext_PSSetShaderResources(g_ctx, 11, 1, &g_big[H.big - 1].srv);
        ID3D11DeviceContext_PSSetSamplers(g_ctx, 0, 1, &g_font_smp);
    }
    ID3D11DeviceContext_VSSetShader(g_ctx, vs_draw, NULL, 0);
    ID3D11DeviceContext_PSSetShader(g_ctx, ps_draw, NULL, 0);
    gsm_tq_mark(1);
    Surf *rt = NULL, *ds = NULL;
    int blend = -1, dss = -1, first = 1;
    void *pack = NULL;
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
        if (r->pack && r->pack != pack) {
            if (!pack) ID3D11DeviceContext_PSSetSamplers(g_ctx, 1, 4, g_pack_smp);
            pack = r->pack;
            ID3D11DeviceContext_PSSetShaderResources(g_ctx, 12, 1, (ID3D11ShaderResourceView **)&r->pack);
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
    H.nverts = H.nrecs = H.nruns = H.ntris = 0;
    H.ntreads = 0;
    H.tsurf = NULL;
    H.big = 0;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

void gs_hw_flush(void) {
    TC_GPU();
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

static void add_run(Surf *rt, Surf *ds, int blend, int dstate, const D3D11_RECT *sc, void *pack, uint32_t n) {
    Run *r = H.nruns ? &H.runs[H.nruns - 1] : NULL;
    if (r && r->rt == rt && r->ds == ds && r->blend == blend && r->dstate == dstate && !memcmp(&r->sc, sc, sizeof *sc) &&
        r->first + r->count == H.nverts && (!pack || !r->pack || pack == r->pack)) {
        r->count += n;
        if (pack) r->pack = pack;
    } else {
        r = &H.runs[H.nruns++];
        r->rt = rt; r->ds = ds; r->blend = blend; r->dstate = dstate; r->sc = *sc; r->pack = pack;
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
    gs_hw_mark_unknown(lo, hi);
    pack_hi_drawn(lo, hi);
    if (S->zte) {
        gs_buf_range(S->zbp, S->fbw, S->zpsm, (uint32_t)S->scax1 + 1, (uint32_t)S->scay1 + 1, &lo, &hi);
        gs_hw_sync(lo, hi, !S->zmsk);
        if (!S->zmsk) { gs_hw_mark_unknown(lo, hi); pack_hi_drawn(lo, hi); }
    }
    if (S->tme) {
        gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &lo, &hi);
        gs_hw_sync(lo, hi, 0);
    }
}

/* ---- texture alpha --------------------------------------------------------------------
 * The blender's factor stops at 1.0, so a blend with As above 128 needs the shader's blend
 * (a target snapshot: costly). Whether a texture's alpha can exceed 128 is known from the
 * data: uploads pass through here, so a shadow keeps the alpha byte of every word of GS
 * memory (as a 32-bit format reads it), 255 where the GPU wrote (draws, copies: unknown),
 * and the largest per block. A CLUT load takes the largest of its blocks. */
#define NBLK (GS_VRAM_WORDS / 64)
static uint8_t g_ash[GS_VRAM_WORDS], g_bmax[NBLK];
static uint8_t g_cmax[16];                   /* the CLUT buffer: per 16 entries (csa) */
static uint32_t g_agen;                      /* changes whenever g_bmax may have */

static void alpha_from_vram(void) {
    for (uint32_t b = 0; b < NBLK; b++) {
        uint8_t m = 0;
        for (uint32_t k = 0; k < 64; k++) {
            uint8_t a = (uint8_t)(g_gs_vram[b * 64 + k] >> 24);
            g_ash[b * 64 + k] = a;
            if (a > m) m = a;
        }
        g_bmax[b] = m;
    }
    memset(g_cmax, 255, sizeof g_cmax);
    g_agen++;
}

void gs_hw_mark_unknown(uint32_t lo, uint32_t hi) {
    if (hi > NBLK) hi = NBLK;
    if (lo >= hi) return;
    memset(g_ash + (size_t)lo * 64, 255, (size_t)(hi - lo) * 64);
    memset(g_bmax + lo, 255, hi - lo);
    g_agen++;
}

void gs_hw_upload_alpha(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                        const uint32_t *px) {
    if (!g_ok || !n || !w) return;
    if (psm == PSMCT24) return;                          /* the alpha byte stays */
    if (psm != PSMCT32) {                                /* other bits of the words: unknown */
        uint32_t lo, hi;
        gs_buf_range(bp, bw, psm, x + w, y + (n + w - 1) / w, &lo, &hi);
        gs_hw_mark_unknown(lo, hi);
        return;
    }
    static uint8_t touched[NBLK];
    static uint32_t list[NBLK];
    uint32_t nl = 0;
    GsSurf s;
    gs_surf_init(&s, PSMCT32, bp, bw);
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = gs_surf_addr(&s, x + i % w, y + i / w);
        g_ash[a] = (uint8_t)(px[i] >> 24);
        uint32_t b = a >> 6;
        if (!touched[b]) { touched[b] = 1; list[nl++] = b; }
    }
    for (uint32_t k = 0; k < nl; k++) {
        uint32_t b = list[k];
        uint8_t m = 0;
        for (uint32_t j = 0; j < 64; j++) if (g_ash[b * 64 + j] > m) m = g_ash[b * 64 + j];
        g_bmax[b] = m;
        touched[b] = 0;
    }
    g_agen++;
}

static void alpha_merge(uint32_t lo, uint32_t hi, int a) {
    if (hi > NBLK) hi = NBLK;
    if (lo >= hi || a <= 0) return;
    for (uint32_t b = lo; b < hi; b++) {
        if (g_bmax[b] >= a) {
            uint8_t *w = g_ash + (size_t)b * 64;
            for (int k = 0; k < 64; k++) if (w[k] < a) w[k] = (uint8_t)a;
        } else {
            memset(g_ash + (size_t)b * 64, a, 64);   /* every word was below a */
            g_bmax[b] = (uint8_t)a;
        }
    }
    g_agen++;
}

/* the shadow's largest alpha over blocks [lo, hi), with what surfaces there have drawn
 * (their pixels are on the GPU: the shadow keeps what was there before) */
static uint8_t range_max(uint32_t lo, uint32_t hi) {
    uint8_t m = 0;
    for (int k = 0; k < 2 * NSURF; k++) {
        const Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
        if (o->used && o->lo < hi && lo < o->hi && o->amax > m) m = (uint8_t)o->amax;
    }
    if (hi > NBLK) hi = NBLK;
    for (uint32_t b = lo; b < hi && m < 255; b++) if (g_bmax[b] > m) m = g_bmax[b];
    return m;
}

/* a GS copy: the destination gets the source's alpha (32-bit to 32-bit), else unknown */
void gs_hw_copy_alpha(uint32_t spsm, uint32_t slo, uint32_t shi, uint32_t dpsm, uint32_t dlo, uint32_t dhi) {
    if (!g_ok || dpsm == PSMCT24) return;
    alpha_merge(dlo, dhi, spsm == PSMCT32 && dpsm == PSMCT32 ? range_max(slo, shi) : 255);
}

void gs_hw_clut_alpha(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                      uint32_t cou, uint32_t cov) {
    if (!g_ok) return;
    uint8_t m = 255;
    (void)n; (void)cbw; (void)cou; (void)cov;
    uint32_t clo, chi;
    gs_buf_range(cbp, 1, PSMCT32, 16, 16, &clo, &chi);
    int drawn = 0;                           /* a surface there: its pixels are on the GPU */
    for (int k = 0; k < 2 * NSURF; k++) {
        const Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
        if (o->used && o->lo < chi && clo < o->hi && o->amax > drawn) drawn = o->amax;
    }
    if ((cpsm_full & 0xF) == PSMCT32 && csm == 0) {
        /* the words the load reads (gs.c ClutLoad, CSM1): 16 x 16, or 8 x 2 for 16 entries
         * (CSM2 is a line of a 16-bit image: its alpha comes from TEXA) */
        GsSurf s;
        gs_surf_init(&s, PSMCT32, cbp, 1);
        uint32_t w = t8 ? 16 : 8, h = t8 ? 16 : 2;
        m = 0;
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) { uint8_t a = g_ash[gs_surf_addr(&s, x, y)]; if (a > m) m = a; }
        if (drawn > m) m = (uint8_t)drawn;
    }
    if (t8) memset(g_cmax, m, sizeof g_cmax);
    else g_cmax[csa & 15] = m;
}

/* the largest alpha the texture can give (before TFX): 8 bits from 32-bit colours and
 * palettes (from the shadow), TA0 / TA1 from 16- and 24-bit ones */
static int tex_alpha_max(const Setup *S) {
    int ta0 = (int)BITS(S->texa, 0, 8), ta1 = (int)BITS(S->texa, 32, 8);
    int pal = S->tpsm == PSMT8 || S->tpsm == PSMT4 || S->tpsm == PSMT8H || S->tpsm == PSMT4HL || S->tpsm == PSMT4HH;
    uint32_t fmt = pal ? S->cpsm : S->tpsm;
    if (fmt == PSMCT24) return ta0;
    if (fmt == PSMCT16 || fmt == PSMCT16S) return ta0 > ta1 ? ta0 : ta1;
    if (pal) {
        int t8 = S->tpsm == PSMT8 || S->tpsm == PSMT8H;
        uint8_t m = 0;
        for (int k = 0; k < 16; k++)
            if ((t8 || k == (int)(S->csa & 15)) && g_cmax[k] > m) m = g_cmax[k];
        return m;
    }
    static uint32_t c_tbp = ~0u, c_tbw, c_tw, c_th, c_gen;
    static int c_m;
    if (c_tbp != S->tbp || c_tbw != S->tbw || c_tw != S->tw || c_th != S->th || c_gen != g_agen) {
        uint32_t lo, hi;
        gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &lo, &hi);
        c_m = range_max(lo, hi);
        c_tbp = S->tbp; c_tbw = S->tbw; c_tw = S->tw; c_th = S->th; c_gen = g_agen;
    }
    return c_m;
}

/* the largest source alpha the primitive can have (vertex alpha, texture alpha from the shadow) */
static int alpha_bound(const Setup *S, int type, int gouraud, const Vtx *v) {
    int af = type == 6 ? v[1].a : v[2].a;
    if (type == 3 && gouraud)
        for (int k = 0; k < 2; k++)
            if (v[k].a > af) af = v[k].a;
    if (!S->tme || !S->tcc) return af;
    /* up to 255, not 128 (the damage splash in the 3D attack, found with long dumps 2026-12-11) */
    int at = tex_alpha_max(S);
    switch (S->tfx) {
    case 0: return (at * af) >> 7;           /* modulate: At * Af >> 7 */
    case 2: return at + af;                  /* highlight: At + Af */
    default: return at;                      /* decal, highlight 2: At */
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

/* direct reads: the texel range a sprite reads on one axis (a, b: its ends in 12.4, ta, tb: their
 * texture coordinates, p0..p1: the pixels it covers), with the wrap mode; 0 when it can leave the
 * texture or the surface (lo..hi < size and < lim) */
static int axis_texels(int32_t a, int32_t b, float ta, float tb, int p0, int p1, int bil, int wm, int size, int mn,
                       int mx, int lim, int *lo, int *hi) {
    if (wm > 2) return 0;                    /* region repeat: not seen on drawn surfaces */
    float f0 = b > a ? (float)(p0 * 16 - a) / (float)(b - a) : 0, f1 = b > a ? (float)(p1 * 16 - a) / (float)(b - a) : 0;
    /* the shader's own float maths can differ in the last bits: a little margin, except where
     * the coordinate is exact (f = 0: the sprite's own end) */
    float e0 = f0 == 0 ? 0 : 1.0f / 64, e1 = f1 == 0 ? 0 : 1.0f / 64;
    float t0 = ta + (tb - ta) * f0, t1 = ta + (tb - ta) * f1;
    if (t0 > t1) { float t = t0; t0 = t1; t1 = t; t = e0; e0 = e1; e1 = t; }
    if (bil) { t0 -= 0.5f; t1 += 0.5f; }
    int l = (int)floorf(t0 - e0), h = (int)floorf(t1 + e1) + (bil ? 1 : 0);
    if (wm == 1) { if (l < 0) l = 0; if (h > size - 1) h = size - 1; }
    if (wm == 2) { if (l < mn) l = mn; if (h > mx) h = mx; if (l > h) l = h; }
    if (l < 0 || (wm < 2 && h >= size) || h >= lim) return 0;
    *lo = l; *hi = h;
    return 1;
}

/* the texels a sprite reads (r: u0 v0 u1 v1, inclusive), inside w x h; 0 when not known or outside */
static int sprite_texels(const Setup *S, const Vtx *v, int bx0, int by0, int bx1, int by1, int w, int h, int *r) {
    float u0 = 0, u1 = 0, t0 = 0, t1 = 0;
    tex_coords(S, v[0].s, v[0].t, v[1].q, v[0].u, v[0].v, &u0, &t0);
    tex_coords(S, v[1].s, v[1].t, v[1].q, v[1].u, v[1].v, &u1, &t1);
    if (axis_texels(v[0].x, v[1].x, u0, u1, bx0, bx1, S->bilinear, S->wms, (int)S->tw, S->minu, S->maxu, w, &r[0], &r[2]) &&
        axis_texels(v[0].y, v[1].y, t0, t1, by0, by1, S->bilinear, S->wmt, (int)S->th, S->minv, S->maxv, h, &r[1], &r[3]))
        return 1;
    if (g_dbg)
        fprintf(stderr, "hw texels: unknown (u %g..%g v %g..%g, xy %d,%d-%d,%d (12.4), box %d,%d-%d,%d, wrap %d %d, "
                "tex %ux%u, inside %dx%d)\n", u0, u1, t0, t1, v[0].x, v[0].y, v[1].x, v[1].y, bx0, by0, bx1, by1, S->wms,
                S->wmt, S->tw, S->th, w, h);
    return 0;
}

/* the colour surface a sprite can read directly as its texture, with the shader's mode
 * (gs_mem.hlsl Tex.direct: 1 8-bit, 2 16-bit float, 3 the target itself through the snapshot) */
static Surf *direct_surf(const Setup *S, const Vtx *v, int bx0, int by0, int bx1, int by1, int *mode) {
    uint32_t tp = S->tpsm;
    if (tp != PSMCT32 && tp != PSMCT24 && tp != PSMCT16 && tp != PSMCT16S) return NULL;
    Surf *o = NULL;
    for (int i = 0; i < NSURF && !o; i++) {
        Surf *c = &g_col[i];
        if (!c->used || !c->hw_valid || c->bp != S->tbp || c->bw != S->tbw) continue;
        if (c->psm == tp || (c->psm == PSMCT32 && tp == PSMCT24)) o = c;
    }
    if (!o) {
        if (g_dbg)
            for (int i = 0; i < NSURF; i++)
                if (g_col[i].used && g_col[i].bp == S->tbp)
                    fprintf(stderr, "hw direct: no (surface %05x/%u psm %02x hw_valid %d, tex /%u psm %02x)\n", g_col[i].bp,
                            g_col[i].bw, g_col[i].psm, g_col[i].hw_valid, S->tbw, tp);
        return NULL;
    }
    int r[4];
    if (!sprite_texels(S, v, bx0, by0, bx1, by1, (int)(o->bw * 64), (int)o->h, r)) return NULL;
    if (o->bp == S->fbp && o->bw == S->fbw && o->psm == S->fpsm) {
        if (o->f32) return NULL;             /* feedback on a 16-bit frame: the snapshot is 8-bit */
        *mode = 3;
    } else *mode = o->f32 ? 2 : 1;
    return o;
}

static int pack_samplers(void) {
    for (int k = 0; k < 4; k++) {
        if (g_pack_smp[k]) continue;
        D3D11_SAMPLER_DESC s = {0};
        s.Filter = D3D11_FILTER_ANISOTROPIC;
        s.MaxAnisotropy = 8;
        s.AddressU = k & 1 ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
        s.AddressV = k & 2 ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
        s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.MaxLOD = D3D11_FLOAT32_MAX;
        ID3D11Device_CreateSamplerState(g_dev, &s, &g_pack_smp[k]);
    }
    return g_pack_smp[0] && g_pack_smp[1] && g_pack_smp[2] && g_pack_smp[3];
}

static void linear_sampler(void) {
    if (g_font_smp) return;
    D3D11_SAMPLER_DESC s = {0};
    s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11Device_CreateSamplerState(g_dev, &s, &g_font_smp);
}

/* the font replacement as a texture, made again when font_hi.c draws it again (another font or
 * scale): 1 when there is one */
static int font_ready(void) {
    int changed = 0, w = 0, h = 0;
    const uint8_t *a = font_hi_atlas(g_scale, &changed, &w, &h);
    if (changed) {
        hw_flush();                          /* queued draws keep the one they were made with */
        if (g_font_srv) { ID3D11ShaderResourceView_Release(g_font_srv); g_font_srv = NULL; }
        if (g_font_tex) { ID3D11Texture2D_Release(g_font_tex); g_font_tex = NULL; }
        if (a) {
            D3D11_TEXTURE2D_DESC d = {0};
            d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8_UNORM; d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd = {a, (UINT)w * 2, 0};
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, &sd, &g_font_tex)))
                ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_font_tex, NULL, &g_font_srv);
        }
        linear_sampler();
    }
    return a && g_font_srv && g_font_smp;
}

/* the sharper prompts as a texture and their table, made again at another scale or with
 * another style's pictures: 1 when there are some */
static int prompts_ready(void) {
    int changed = 0, w = 0, h = 0;
    const uint32_t *tab = NULL;
    uint32_t words = 0, at = 0;
    const uint8_t *a = prompt_hi_atlas(g_scale, &changed, &w, &h, &tab, &words, &at);
    if (changed) {
        hw_flush();                          /* queued draws keep the ones they were made with */
        if (g_prompt_srv) { ID3D11ShaderResourceView_Release(g_prompt_srv); g_prompt_srv = NULL; }
        if (g_prompt_tex) { ID3D11Texture2D_Release(g_prompt_tex); g_prompt_tex = NULL; }
        if (g_prompt_tab_srv) { ID3D11ShaderResourceView_Release(g_prompt_tab_srv); g_prompt_tab_srv = NULL; }
        if (g_prompt_tab) { ID3D11Buffer_Release(g_prompt_tab); g_prompt_tab = NULL; }
        if (a) {
            D3D11_TEXTURE2D_DESC d = {0};
            d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1;
            d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd = {a, (UINT)w * 4, 0};
            D3D11_BUFFER_DESC b = {0};
            b.ByteWidth = words * 4; b.Usage = D3D11_USAGE_IMMUTABLE; b.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            b.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; b.StructureByteStride = 4;
            D3D11_SUBRESOURCE_DATA bd = {tab, 0, 0};
            if (SUCCEEDED(ID3D11Device_CreateBuffer(g_dev, &b, &bd, &g_prompt_tab)))
                ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_prompt_tab, NULL, &g_prompt_tab_srv);
            if (g_prompt_tab_srv && SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, &sd, &g_prompt_tex)))
                ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)g_prompt_tex, NULL, &g_prompt_srv);
        }
        linear_sampler();
    }
    g_prompt_at = at;
    return a && g_prompt_srv && g_font_smp;
}

/* a larger picture as a texture with its mip levels, made when its pixels arrive: 1 when there */
static int big_ready(int slot) {
    BigPic *b = &g_big[slot];
    PictureHi p;
    if (!picture_hi_get(slot, &p)) return 0;
    if (p.serial != b->serial || p.px) {
        hw_flush();                          /* queued draws keep the one they were made with */
        if (b->srv) ID3D11ShaderResourceView_Release(b->srv);
        if (b->tex) ID3D11Texture2D_Release(b->tex);
        memset(b, 0, sizeof *b);
        b->serial = p.serial; b->w = p.w; b->h = p.h; b->pw = (uint32_t)p.pw;
        memcpy(b->ref, p.ref, sizeof b->ref);
    }
    if (p.px) {
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = (UINT)p.pw; d.Height = (UINT)p.ph; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &b->tex)) &&
            SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)b->tex, NULL, &b->srv))) {
            ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)b->tex, 0, NULL, p.px, (UINT)p.pw * 4, 0);
            ID3D11DeviceContext_GenerateMips(g_ctx, b->srv);
        }
        free(p.px);
        linear_sampler();
    }
    return b->srv && g_font_smp;
}

int gs_hw_prim(const Setup *S, int type, int gouraud, const Vtx *v) {
    TC_GPU();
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
        if (g_dbg)
            fprintf(stderr, "hw alpha > 128: tex %05x psm %02x cpsm %02x csa %u tfx %d tcc %d texa %llx at %d\n",
                    S->tbp, S->tpsm, S->cpsm, S->csa, S->tfx, S->tcc, (unsigned long long)S->texa, tex_alpha_max(S));
        static uint32_t seen[64];            /* GS_HW_ALPHALOG: each kind once in the game's log */
        static int nseen;
        if (getenv("GS_HW_ALPHALOG") && nseen < 64) {
            uint32_t key = (S->tme ? S->tbp << 8 | S->tpsm : 0xFFFFFFu) ^ ((uint32_t)type << 28);
            int k = 0;
            while (k < nseen && seen[k] != key) k++;
            if (k == nseen) {
                seen[nseen++] = key;
                gs_logf("hw alpha > 128: type %d tme %d tex %05x psm %02x cpsm %02x csa %u tfx %d gouraud %d bound %d at %d",
                        type, S->tme, S->tbp, S->tpsm, S->cpsm, S->csa, S->tfx, gouraud, alpha_bound(S, type, gouraud, v),
                        S->tme ? tex_alpha_max(S) : -1);
            }
        }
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

    if (S->tme && type == 6) {
        /* a sprite: the memory of the texels it reads, not of the whole texture (which can reach
         * over other surfaces: the frame read at 0x1400 as 1024 x 512 covers the depth buffer) */
        int tr[4];
        if (sprite_texels(S, v, bx0, by0, bx1, by1, (int)S->tw, (int)S->th, tr))
            gs_buf_range(S->tbp, S->tbw, S->tpsm, (uint32_t)tr[2] + 1, (uint32_t)tr[3] + 1, &tlo, &thi);
    }
    /* a letter of the dialog font: read from the sharper replacement (font_hi.c) */
    int font = 0;
    if (S->tme && type == 6 && g_scale > 1) {
        float u0, v0t, u1, v1t;
        tex_coords(S, v[0].s, v[0].t, v[1].q, v[0].u, v[0].v, &u0, &v0t);
        tex_coords(S, v[1].s, v[1].t, v[1].q, v[1].u, v[1].v, &u1, &v1t);
        font = font_hi_sprite(S->tbp, S->tbw, S->tpsm, u0, v0t, u1, v1t) && font_ready();
    }
    /* a texture with button prompts: those from their larger pictures (prompt_hi.c) */
    int prompts = 0;
    if (S->tme && g_scale > 1) {
        prompts = prompt_hi_sheet(S->tbp, S->tbw, S->tpsm);
        if (prompts && !prompts_ready()) prompts = 0;
    }
    int big = 0;                             /* a texture with a larger picture (picture_hi.c) */
    if (S->tme && g_scale > 1) {
        big = prompt_hi_picture_at(S->tbp, S->tbw, S->tpsm);
        if (big && !big_ready(big - 1)) big = 0;
    }
    void *pack = NULL;                       /* a texture pack's picture for it (pack_hi.c) */
    uint32_t pack_r[4] = {0}, pack_w = 0;
    if (S->tme && g_scale > 1 && g_pack_hi_on && g_pack_hi_show && !font && !big) {
        pack = pack_hi_find(S, g_dev, pack_r, &pack_w);
        if (pack && !pack_samplers()) pack = NULL;
    }
    size_for(S->fbw * 64, h);                /* before either surface: growing drops them all */
    Surf *rt = get_surf(0, S->fbp, S->fbw, S->fpsm, h);
    Surf *ds = need_z ? get_surf(1, S->zbp, S->fbw, S->zpsm, h) : NULL;
    if (!rt || (need_z && !ds)) { st.hw--; fallback(S, R_SIZE); return 0; }
    /* an opaque fill: a sprite writing every pixel of its rectangle, all channels, reading nothing */
    int fill[4] = {bx0, by0, bx1, by1};
    int is_fill = type == 6 && bmode == 0 && !pre && !shb && wmask == 15 && !(S->date && S->fpsm != PSMCT24) &&
                  !(S->ate && S->atst != 1) && !(S->zte && S->ztst >= 2);
    claim(rt, is_fill ? fill : NULL);
    if (ds) claim(ds, NULL);
    Surf *tsurf = NULL;
    int dmode = 0;
    if (S->tme && g_direct && type == 6) {
        tsurf = direct_surf(S, v, bx0, by0, bx1, by1, &dmode);
        if (tsurf) finish_load(tsurf);
    }
    if (S->tme && !tsurf) {
        for (int k = 0; k < 2 * NSURF; k++) {                /* textures drawn here: written back */
            Surf *o = k < NSURF ? &g_col[k] : &g_dep[k - NSURF];
            if (o->used && !o->vram_valid && o->lo < thi && tlo < o->hi) {
                if (g_scale > 1) {                           /* the texture is the native picture */
                    static int said;
                    if (said++ < 8)
                        gs_logf("hwgs] native-resolution read of a drawn surface: type %d tex %05x/%u psm %02x %ux%u "
                                "bilinear %d wrap %d %d, surface %05x/%u psm %02x", type, S->tbp, S->tbw, S->tpsm, S->tw,
                                S->th, S->bilinear, S->wms, S->wmt, o->bp, o->bw, o->psm);
                }
                resolve(o);
            }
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
    if (dmode == 3) {                        /* the target read as the texture: the snapshot, all of it */
        Rect all = {0, 0, (int)(rt->bw * 64) - 1, (int)rt->h - 1};
        if (!snap_need(rt, &all, 0)) { st.hw--; fallback(S, R_BLEND); return 0; }
    }
    /* the batch binds one surface as a texture for all its draws (hw_flush): a new one starts a
     * batch (queued draws may render to it), and so does a draw into the bound one */
    if (H.tsurf && rt == H.tsurf) hw_flush();
    else if ((dmode == 1 || dmode == 2) && tsurf != H.tsurf && H.nverts) hw_flush();
    if (big && H.big != big && H.nverts) hw_flush();
    if (H.nverts + 6 > MAX_VERTS || H.nrecs >= MAX_RECS || H.nruns >= MAX_RUNS || H.ntris >= MAX_TRIS) hw_flush();
    if (dmode == 1 || dmode == 2) H.tsurf = tsurf;
    if (big) H.big = big;
    if (dmode) st.direct++;
    if (S->tme) add_tread(tlo, thi);
    if (wmask & 8) {                         /* the alpha written: As (| 0x80 with FBA) */
        int wa = rt->psm == PSMCT24 ? 0 : c16 ? 255 : alpha_bound(S, type, gouraud, v);
        if (S->fba && wa < 128) wa += 128;
        if (wa > 255) wa = 255;
        if (wa > rt->amax) { rt->amax = wa; g_agen++; }
    }
    {                                        /* a picture drawn over a texture with prompts: gone */
        uint32_t a, b;
        gs_buf_range(S->fbp, S->fbw, S->fpsm, (uint32_t)bx1 + 1, (uint32_t)by1 + 1, &a, &b);
        if (wmask) { prompt_hi_drawn(a, b); pack_hi_drawn(a, b); }
        if (zwrite) {
            gs_buf_range(S->zbp, S->fbw, S->zpsm, (uint32_t)bx1 + 1, (uint32_t)by1 + 1, &a, &b);
            prompt_hi_drawn(a, b);
            pack_hi_drawn(a, b);
        }
    }
    rt->vram_valid = 0;
    if (bx0 < rt->dx0) rt->dx0 = bx0;
    if (by0 < rt->dy0) rt->dy0 = by0;
    if (bx1 > rt->dx1) rt->dx1 = bx1;
    if (by1 > rt->dy1) rt->dy1 = by1;
    if (zwrite) {
        if (S->zpsm != PSMZ24 && ds->amax < 255) { ds->amax = 255; g_agen++; }   /* Z24 keeps the top byte */
        ds->vram_valid = 0;
        if (bx0 < ds->dx0) ds->dx0 = bx0;
        if (by0 < ds->dy0) ds->dy0 = by0;
        if (bx1 > ds->dx1) ds->dx1 = bx1;
        if (by1 > ds->dy1) ds->dy1 = by1;
    }

    if (!c16 && !g_no_floor) {
        if (bmode == 1 + 0 * 9 + 1 * 3 + 1) bmode = BM_FLOOR;            /* (Cs - Cd) F + Cd */
        else if (bmode == 1 + 0 * 9 + 2 * 3 + 1) bmode = BM_FLOOR + 1;   /* Cs F + Cd */
        else if (bmode == 1 + 2 * 9 + 0 * 3 + 1) bmode = BM_FLOOR + 2;   /* Cd - Cs F */
        else if (bmode == 1 + 1 * 9 + 0 * 3 + 0) bmode = BM_FLOOR + 3;   /* (Cd - Cs) F + Cs */
    }
    /* the record: what the pixel shader needs besides the vertices */
    uint32_t rec[REC_WORDS] = {0};
    uint32_t flags = (S->fge ? H_FGE : 0) | (S->fba ? H_FBA : 0) | (type == 3 && gouraud ? H_GOURAUD : 0) |
                     (S->bc == 0 ? H_C_AS : 0) | (date ? H_DATE : 0) | (date && S->datm ? H_DATM : 0) |
                     (pre ? H_PRE : 0) | (shb ? H_SHB : 0) | (c16 ? H_C16 : 0) | (type == 3 ? H_TRI : 0) |
                     (type == 3 && need_z ? H_ZOUT : 0) |
                     (bmode >= BM_FLOOR ? H_FLOOR : 0);
    if (S->tme) {
        flags |= H_TME | (type == 6 ? H_SPRITE : S->fst ? 0 : H_STQ);
        rec[0] = S->tbp; rec[1] = S->tbw; rec[2] = S->tpsm; rec[3] = S->tw; rec[4] = S->th;
        rec[5] = (uint32_t)S->tfx | ((uint32_t)S->tcc << 2) | (S->cpsm << 4) | (S->csa << 8) |
                 ((uint32_t)S->bilinear << 13) | ((uint32_t)S->wms << 14) | ((uint32_t)S->wmt << 16) |
                 ((uint32_t)dmode << 18) | ((uint32_t)font << 20) | ((uint32_t)prompts << 21) |
                 (big ? 1u << 28 : 0) | (pack ? 1u << 29 : 0);
        if (pack) {
            rec[16] = pack_r[0] | pack_r[1] << 16;
            rec[17] = pack_r[2] | pack_r[3] << 16;
            rec[18] = fbits((float)pack_w / (float)pack_r[2]);   /* its scale */
        }
        if (prompts) rec[13] = g_prompt_at << 24;
        rec[6] = (uint32_t)S->minu; rec[7] = (uint32_t)S->maxu; rec[8] = (uint32_t)S->minv; rec[9] = (uint32_t)S->maxv;
        rec[10] = BITS(S->texa, 0, 8) | (BITS(S->texa, 15, 1) << 8) | (BITS(S->texa, 32, 8) << 16);
        rec[11] = gsm_clut_slot();
    }
    rec[12] = flags;
    if (S->fge) rec[13] |= S->fogr | (S->fogg << 8) | (S->fogb << 16);
    if (S->ate && S->atst != 1) rec[14] = 1u | ((uint32_t)S->atst << 1) | ((uint32_t)S->aref << 4);
    /* FIX, and for H_PRE and H_SHB: C (0 As, 1 Ad, 2 FIX), A, B, D, COLCLAMP, PABE */
    uint32_t bc = S->bc == 1 && !c_ad ? 2 : (uint32_t)S->bc, fix = S->bc == 1 && !c_ad ? 128 : (uint32_t)S->fix;
    rec[15] = (fix & 255) | (bc << 8) | ((uint32_t)S->ba << 10) | ((uint32_t)S->bb << 12) | ((uint32_t)S->bd << 14) |
              ((uint32_t)S->colclamp << 16) | ((uint32_t)S->pabe << 17);
    uint32_t ri = add_rec(rec);

    HwVert *o = &H.verts[H.nverts];
    uint32_t n;
    if (type == 3) {
        /* the pixel shader computes coverage, colour, depth, fog and texture coordinates as
         * the exact renderer does (draw_triangle), from its set-up: the rasterizer's own
         * interpolation differs in the last bits, which texture sampling and the depth test
         * can turn into visible differences */
        uint32_t P[96], tfl = 0;
        int32_t tbox[4];
        if (!gs_gpu_tri_setup(S, v, P, tbox, &tfl)) return 1;    /* no pixels (a line: zero area) */
        uint32_t *T = &H.tris[H.ntris * TRI_WORDS];
        T[0] = (uint32_t)tbox[0]; T[1] = (uint32_t)tbox[1];
        for (int k = 0; k < 9; k++) T[2 + k] = P[76 + k];
        T[11] = P[75];
        T[12] = P[85] | ((tfl & 1024u) ? 8u : 0) | ((tfl & 512u) ? 16u : 0) | (S->zpsm == PSMZ24 ? 0 : 32u);
        for (int k = 0; k < 3; k++) {
            const uint32_t *q = &P[32 + 13 * k];
            uint32_t *w = &T[13 + 9 * k];
            w[0] = q[2];                                         /* z */
            w[1] = q[3]; w[2] = q[4]; w[3] = q[5]; w[4] = q[6];  /* r g b a */
            if (S->fst) { w[5] = q[10]; w[6] = q[11]; w[7] = fbits(1.0f); }
            else { w[5] = q[7]; w[6] = q[8]; w[7] = q[9]; }
            w[8] = q[12];                                        /* f */
        }
        uint32_t ti = H.ntris++;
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
            q->sx[0] = ti;
        }
        n = 3;
        if (g_bbox) {
            /* GS_HW_BBOX=1 (a check): the pixel box as two triangles, so only the shader's
             * coverage test decides; pictures identical to the normal path mean the
             * rasterizer never leaves out a pixel the GS draws */
            HwVert base = o[0];
            float x0 = (float)tbox[0] - 0.5f, x1 = (float)tbox[2] + 0.5f;
            float y0 = (float)tbox[1] - 0.5f, y1 = (float)tbox[3] + 0.5f;
            static const int corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};
            for (int k = 0; k < 6; k++) {
                o[k] = base;
                o[k].x = corner[k][0] ? x1 : x0;
                o[k].y = corner[k][1] ? y1 : y0;
            }
            n = 6;
        }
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
        base.s = (float)x1; base.t = (float)y1;     /* the far edges: the shader's sample clamp */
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
    D3D11_RECT sc = {SC(S->scax0), SC(S->scay0), SC(S->scax1 + 1), SC(S->scay1 + 1)};
    int dstate = ds ? (zwrite ? 4 : 0) + S->ztst : 0;
    add_run(rt, ds, bmode * 16 + (int)wmask, dstate, &sc, pack, n);
    if (g_snap_of == rt) {                                   /* the snapshot no longer matches here */
        if (wmask & 7) rect_add(&g_snap_rgb, &box);
        if (wmask & 8) rect_add(&g_snap_a, &box);
    }
    return 1;
}

/* ---- the picture at scale ------------------------------------------------------------- */
/* the displayed rectangle at the internal resolution into the display texture
 * (docs/HIGH_RESOLUTION.md 4.5), from the colour surface over it, with no write-back: 0 when
 * no surface holds it (then the native picture from GS memory). A surface the exact
 * renderer or an upload changed is loaded first (its pixels replicated). */
int gs_hw_display_surface(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h) {
    if (!g_ok || g_scale < 2) return 0;
    Surf *s = NULL;
    for (int i = 0; i < NSURF && !s; i++)
        if (g_col[i].used && !g_col[i].f32 && g_col[i].bp == fbp && g_col[i].bw == fbw && g_col[i].psm == psm)
            s = &g_col[i];
    if (!s || x + (uint32_t)w > s->bw * 64 || y + (uint32_t)h > s->h) return 0;
    if (!s->hw_valid) load(s);
    else finish_load(s);
    hw_flush();
    ID3D11UnorderedAccessView *uav = (ID3D11UnorderedAccessView *)gsm_display_target(SC(w), SC(h));
    if (!uav) return 0;
    uint64_t c0 = __builtin_ia32_rdtsc();
    g_tq_kind = GSM_TQ_HW_COPY;
    gsm_tq_begin_batch();
    gsm_tq_mark(1);
    gsm_bind();
    uint32_t a[4] = {0, 0, 0, 0}, b[4] = {(uint32_t)SC(x), (uint32_t)SC(y), (uint32_t)SC(w), (uint32_t)SC(h)};
    gsm_params(0, 0, 0, 0, a, b);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 1, 1, &s->srv);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 2, 1, &uav, NULL);
    ID3D11DeviceContext_CSSetShader(g_ctx, cs_display_surf, NULL, 0);
    ID3D11DeviceContext_Dispatch(g_ctx, (b[2] + 15) / 16, (b[3] + 15) / 16, 1);
    ID3D11ShaderResourceView *nos = NULL;
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 1, 1, &nos);
    ID3D11UnorderedAccessView *none[3] = {NULL, NULL, NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, none, NULL);
    gsm_tq_mark(2);
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
    gsm_display_show(g_scale);
    return 1;
}

int gs_hw_scale(void) { return g_scale; }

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
            "%llu write-backs, %llu target copies, %llu direct surface reads, %llu batches, %llu draw calls",
            (unsigned long long)st.hw, (unsigned long long)fb, at ? why : "-", (unsigned long long)st.loads,
            (unsigned long long)st.skipped, (unsigned long long)st.resolves, (unsigned long long)st.snaps, (unsigned long long)st.direct,
            (unsigned long long)st.flushes,
            (unsigned long long)st.draws);
}

/* [Video] resolution_scale (widescreen.c reads it each frame; 0: none asked): applied here,
 * between frames on the GS thread. EP_RESOLUTION_SCALE / GS_SCALE at the start win */
volatile int g_gs_scale_request;

void gs_hw_vblank(void) {
    TC_GPU();
    static int n, env = -1;
    if (env < 0) env = getenv("GS_SCALE") || getenv("EP_RESOLUTION_SCALE");
    int want = g_gs_scale_request;
    if (g_ok && !env && want >= 1 && want <= 8 && want != g_scale) {
        drop_all();
        gs_logf("hardware renderer: scale %d -> %d", g_scale, want);
        g_scale = want;
        picture_hi_scale(g_scale);
        const char *dr = getenv("GS_DIRECT");
        g_direct = dr ? atoi(dr) != 0 : g_scale > 1;
        gs_logf("hardware renderer: surfaces %dx%d at scale %d (%.0f MB each, %.0f MB a 16-bit one)", g_rt_w, g_rt_h,
                g_scale, SC(g_rt_w) * (double)SC(g_rt_h) * 4 / 1048576.0, SC(g_rt_w) * (double)SC(g_rt_h) * 16 / 1048576.0);
    }
    if (g_ok && pack_hi_over()) { hw_flush(); pack_hi_trim(); }
    if (++n % 600 == 0) {                    /* every ten seconds or so */
        gs_hw_log_stats();
        pack_hi_log();
        memset(&st, 0, sizeof st);
    }
}
