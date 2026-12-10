/* The GS on the GPU: the CPU side (see docs/GPU_RENDERER.md, gs_gpu.hlsl).
 *
 * Work arrives in GS order and is collected into a batch:
 *   [snapshot copy] -> uploads (one dispatch each) -> CLUT loads (one
 *   dispatch) -> primitives (one dispatch, a thread group per 16x16 tile).
 * Running uploads and CLUT loads before the batch's primitives is only
 * correct when none of the batch's earlier primitives touched their memory,
 * and the tiles of one dispatch run in any order, so a batch is cut whenever
 * work could see another primitive's result through memory other than its
 * own pixel: the same rules the threaded software GS uses (gs.c submit).
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "gs_gpu.h"
#include "gs_study.h"

extern const char g_gs_gpu_hlsl[];          /* gs_gpu.hlsl, embedded at build time */
extern const unsigned g_gs_gpu_hlsl_size;

#define PRIM_WORDS 96
#define MAX_PRIMS 16384
#define TILES_X 128                          /* 2048 / 16 */
#define NTILES (TILES_X * TILES_X)
#define CLUT_SLOTS 4096
#define MAX_CLUTS 1000                       /* per batch */
#define MAX_UPLOADS 256                      /* per batch */
#define RING_PRIMS (4u << 20)                /* words */
#define RING_LIST (8u << 20)                 /* entries */
#define RING_TILES (1u << 18)                /* uint4 */
#define RING_DATA (8u << 20)                 /* words */

static ID3D11Device *g_dev;
static ID3D11DeviceContext *g_ctx;
static int g_ok;

static ID3D11Buffer *b_vram, *b_shadow, *b_cluts, *b_vram_stage;
static ID3D11UnorderedAccessView *u_vram, *u_cluts;
static ID3D11ShaderResourceView *s_shadow;
static ID3D11Buffer *b_coltab;              /* the 8- and 4-bit column tables (gs_gpu.hlsl coltab) */
static ID3D11ShaderResourceView *s_coltab;
static int g_disp_w, g_disp_h;

typedef struct Ring {
    ID3D11Buffer *buf;
    ID3D11ShaderResourceView *srv;
    uint32_t elem, cap, pos;                 /* element size in bytes, capacity and fill in elements */
} Ring;
static Ring r_prims, r_tiles, r_list, r_data;
static int g_no_overwrite;                   /* MAP_WRITE_NO_OVERWRITE allowed on SRV buffers */
static ID3D11Buffer *b_params;

static ID3D11ComputeShader *cs_draw, *cs_upload, *cs_copy, *cs_clut, *cs_display;

/* ---- the batch ---------------------------------------------------------------- */
typedef struct Range { uint32_t lo, hi, bp, bw; int kind; } Range;
static struct {
    uint32_t prims[MAX_PRIMS * PRIM_WORDS];
    int nprims;
    uint32_t *data;                          /* uploads' pixels, then CLUT descriptors */
    uint32_t ndata, data_cap;
    struct { uint32_t psm, bp, bw, x, y, w, n, off; } up[MAX_UPLOADS];
    int nup;
    uint32_t clut[MAX_CLUTS * 12];
    int nclut;
    int snapshot;
    uint32_t nlist;                          /* tile list entries so far */
    uint32_t snap_lo, snap_hi;
    Range reads[64], writes[64];
    int nreads, nwrites;
} B;
static uint32_t g_slot;                      /* the CLUT slot primitives use now */

/* binning scratch */
static uint32_t g_tcount[NTILES], g_tstart[NTILES];
static uint32_t g_touched[NTILES];
static uint32_t *g_list;
static uint32_t g_list_cap;
static uint32_t g_tiles[NTILES * 4];

static void execute(void);

/* EP_GS_STUDY: GPU time per vblank from timestamp queries around each batch,
 * read four vblanks later without waiting (g_gs_study_hooks.gpu_frame) */
#define TQ_FRAMES 4
#define TQ_PAIRS 1024
static struct { ID3D11Query *disjoint, *ts[TQ_PAIRS][3]; int n, open; } g_tq[TQ_FRAMES];
static int g_tq_cur = -1;
static void tq_begin_batch(void) {
    if (!g_gs_study_hooks.gpu_frame || !g_dev) return;
    if (g_tq_cur < 0) {
        D3D11_QUERY_DESC qd = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        for (int f = 0; f < TQ_FRAMES; f++) {
            ID3D11Device_CreateQuery(g_dev, &qd, &g_tq[f].disjoint);
            D3D11_QUERY_DESC td = {D3D11_QUERY_TIMESTAMP, 0};
            for (int k = 0; k < TQ_PAIRS; k++) {
                for (int j = 0; j < 3; j++) ID3D11Device_CreateQuery(g_dev, &td, &g_tq[f].ts[k][j]);
            }
        }
        g_tq_cur = 0;
    }
    __typeof__(g_tq[0]) *q = &g_tq[g_tq_cur];
    if (!q->open) { ID3D11DeviceContext_Begin(g_ctx, (ID3D11Asynchronous *)q->disjoint); q->open = 1; q->n = 0; }
    if (q->n < TQ_PAIRS) ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)q->ts[q->n][0]);
}
static void tq_mark(int j) {        /* 1: before the draw dispatch, 2: batch end */
    if (g_tq_cur < 0 || !g_tq[g_tq_cur].open) return;
    __typeof__(g_tq[0]) *q = &g_tq[g_tq_cur];
    if (q->n < TQ_PAIRS) ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)q->ts[q->n][j]);
    if (j == 2) q->n++;
}
static void tq_vblank(void) {
    if (g_tq_cur < 0) return;
    __typeof__(g_tq[0]) *q = &g_tq[g_tq_cur];
    if (!q->open) return;
    ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)q->disjoint);
    q->open = 2;            /* ended, to be read */
    g_tq_cur = (g_tq_cur + 1) % TQ_FRAMES;
    __typeof__(g_tq[0]) *r = &g_tq[g_tq_cur];         /* the oldest: read it (waits only if the GPU is 4 vblanks behind) */
    if (r->open == 2) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        while (ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)r->disjoint, &dj, sizeof dj, 0) == S_FALSE) {}
        double sum = 0, draw = 0;
        int n = r->n < TQ_PAIRS ? r->n : TQ_PAIRS;
        for (int k = 0; k < n; k++) {
            UINT64 t[3] = {0, 0, 0};
            for (int j = 0; j < 3; j++)
                while (ID3D11DeviceContext_GetData(g_ctx, (ID3D11Asynchronous *)r->ts[k][j], &t[j], sizeof t[j], 0) ==
                       S_FALSE) {}
            if (t[2] > t[0]) sum += (double)(t[2] - t[0]);
            if (t[2] > t[1] && t[1] >= t[0]) draw += (double)(t[2] - t[1]);
        }
        if (!dj.Disjoint && dj.Frequency)
            g_gs_study_hooks.gpu_frame(sum * 1000.0 / (double)dj.Frequency, draw * 1000.0 / (double)dj.Frequency, r->n);
        r->open = 0;
    }
}

/* ---- set-up ------------------------------------------------------------------- */
/* Compiled shaders are cached in shader_cache next to the program, named by
 * a hash of the source: fxc takes seconds even without its optimizer (with
 * it, minutes; the driver optimizes the bytecode again anyway). */
static void cache_path(char *out, size_t n, const char *entry) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned k = 0; k < g_gs_gpu_hlsl_size; k++) { h ^= (uint8_t)g_gs_gpu_hlsl[k]; h *= 1099511628211ull; }
    char dir[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, dir, sizeof dir);
    char *slash = len ? strrchr(dir, '\\') : NULL;
    if (slash) strcpy(slash, "\\shader_cache"); else strcpy(dir, "shader_cache");
    CreateDirectoryA(dir, NULL);
    snprintf(out, n, "%s\\%s_%016llx.cso", dir, entry, (unsigned long long)h);
}

static ID3D11ComputeShader *compile(const char *entry) {
    char path[MAX_PATH + 64];
    cache_path(path, sizeof path, entry);
    ID3D11ComputeShader *cs = NULL;
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        void *buf = n > 0 ? malloc((size_t)n) : NULL;
        if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n)
            ID3D11Device_CreateComputeShader(g_dev, buf, (SIZE_T)n, NULL, &cs);
        free(buf);
        fclose(f);
        if (cs) return cs;
    }
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(g_gs_gpu_hlsl, g_gs_gpu_hlsl_size, "gs_gpu.hlsl", NULL, NULL, entry, "cs_5_0",
                            D3DCOMPILE_SKIP_OPTIMIZATION, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "gs_gpu: %s: %s\n", entry, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    ID3D11Device_CreateComputeShader(g_dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &cs);
    f = fopen(path, "wb");
    if (f) { fwrite(ID3D10Blob_GetBufferPointer(code), 1, ID3D10Blob_GetBufferSize(code), f); fclose(f); }
    ID3D10Blob_Release(code);
    return cs;
}

static ID3D11Buffer *raw_buffer(uint32_t bytes, int uav, int srv, const void *init) {
    D3D11_BUFFER_DESC d = {0};
    d.ByteWidth = bytes;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = (uav ? D3D11_BIND_UNORDERED_ACCESS : 0) | (srv ? D3D11_BIND_SHADER_RESOURCE : 0);
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    D3D11_SUBRESOURCE_DATA sd = {init, 0, 0};
    ID3D11Buffer *b = NULL;
    ID3D11Device_CreateBuffer(g_dev, &d, init ? &sd : NULL, &b);
    return b;
}

static int ring_init(Ring *r, uint32_t elem, uint32_t cap) {
    D3D11_BUFFER_DESC d = {0};
    d.ByteWidth = elem * cap;
    d.Usage = D3D11_USAGE_DYNAMIC;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    d.StructureByteStride = elem;
    if (FAILED(ID3D11Device_CreateBuffer(g_dev, &d, NULL, &r->buf))) return 0;
    D3D11_SHADER_RESOURCE_VIEW_DESC v = {0};
    v.Format = DXGI_FORMAT_UNKNOWN;
    v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    v.Buffer.FirstElement = 0;
    v.Buffer.NumElements = cap;
    if (FAILED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)r->buf, &v, &r->srv))) return 0;
    r->elem = elem; r->cap = cap; r->pos = cap;    /* the first write discards */
    return 1;
}

/* time spent in Map (waiting for the driver or the GPU), per kind:
 * 0 data rings, 1 parameters, 2 display read-back, 3 GS memory read-back */
uint64_t g_gpu_map_cyc[4], g_gpu_map_n[4];
#define TIMED_MAP(kind, call) ({ uint64_t c0_ = __builtin_ia32_rdtsc(); HRESULT hr_ = (call);     g_gpu_map_cyc[kind] += __builtin_ia32_rdtsc() - c0_; g_gpu_map_n[kind]++; hr_; })

/* copies n elements into the ring; returns their first element index */
static uint32_t ring_put(Ring *r, const void *src, uint32_t n) {
    if (!n) return 0;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (!g_no_overwrite || r->pos + n > r->cap) { mode = D3D11_MAP_WRITE_DISCARD; r->pos = 0; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(TIMED_MAP(0, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)r->buf, 0, mode, 0, &m)))) return 0;
    memcpy((uint8_t *)m.pData + (size_t)r->pos * r->elem, src, (size_t)n * r->elem);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)r->buf, 0);
    uint32_t at = r->pos;
    r->pos += n;
    return at;
}

int gs_gpu_ready(void) { return g_ok; }

int gs_gpu_init(void *device, void *context) {
    if (g_ok) return 1;
    if (device) {
        g_dev = (ID3D11Device *)device;
        g_ctx = (ID3D11DeviceContext *)context;
    } else {
        D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
        if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &want, 1, D3D11_SDK_VERSION, &g_dev, &got,
                                     &g_ctx))) {
            fprintf(stderr, "gs_gpu: no Direct3D 11 device\n");
            return 0;
        }
    }
    D3D11_FEATURE_DATA_D3D11_OPTIONS opt = {0};
    if (SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_dev, D3D11_FEATURE_D3D11_OPTIONS, &opt, sizeof opt)))
        g_no_overwrite = opt.MapNoOverwriteOnDynamicBufferSRV != FALSE;
    double t0 = (double)GetTickCount64();
    cs_draw = compile("cs_draw");
    cs_upload = compile("cs_upload");
    cs_copy = compile("cs_copy");
    cs_clut = compile("cs_clut");
    cs_display = compile("cs_display");
    if (!cs_draw || !cs_upload || !cs_copy || !cs_clut || !cs_display) return 0;
    fprintf(stderr, "gs_gpu: shaders compiled in %.0f ms\n", (double)GetTickCount64() - t0);

    b_vram = raw_buffer(GS_VRAM_WORDS * 4, 1, 0, g_gs_vram);
    b_shadow = raw_buffer(GS_VRAM_WORDS * 4, 0, 1, NULL);
    {
        D3D11_UNORDERED_ACCESS_VIEW_DESC u = {0};
        u.Format = DXGI_FORMAT_R32_TYPELESS;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = GS_VRAM_WORDS;
        u.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)b_vram, &u, &u_vram);
        D3D11_SHADER_RESOURCE_VIEW_DESC s = {0};
        s.Format = DXGI_FORMAT_R32_TYPELESS;
        s.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        s.BufferEx.NumElements = GS_VRAM_WORDS;
        s.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)b_shadow, &s, &s_shadow);
    }
    {
        D3D11_BUFFER_DESC d = {0};
        d.ByteWidth = CLUT_SLOTS * 512 * 4;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 4;
        ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_cluts);
        D3D11_UNORDERED_ACCESS_VIEW_DESC u = {0};
        u.Format = DXGI_FORMAT_UNKNOWN;
        u.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        u.Buffer.NumElements = CLUT_SLOTS * 512;
        ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)b_cluts, &u, &u_cluts);
        static const UINT zero[4] = {0, 0, 0, 0};
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(g_ctx, u_cluts, zero);
    }
    {
        D3D11_BUFFER_DESC d = {0};
        d.ByteWidth = GS_VRAM_WORDS * 4;
        d.Usage = D3D11_USAGE_STAGING;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_vram_stage);
    }
    if (!ring_init(&r_prims, 4, RING_PRIMS) || !ring_init(&r_tiles, 16, RING_TILES) || !ring_init(&r_list, 4, RING_LIST) ||
        !ring_init(&r_data, 4, RING_DATA))
        return 0;
    {
        D3D11_BUFFER_DESC d = {0};
        d.ByteWidth = 48;
        d.Usage = D3D11_USAGE_DYNAMIC;
        d.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_params);
    }
    {
        /* a buffer, not a static const array in the shader: unoptimized bytecode copies
         * such an array into per-thread scratch memory on every invocation */
        static uint32_t tab[256 + 512];
        const uint8_t (*c8)[16] = gs_col8();
        const uint16_t (*c4)[32] = gs_col4();
        for (int y = 0; y < 16; y++) {
            for (int x = 0; x < 16; x++) tab[y * 16 + x] = c8[y][x];
            for (int x = 0; x < 32; x++) tab[256 + y * 32 + x] = c4[y][x];
        }
        D3D11_BUFFER_DESC d = {0};
        d.ByteWidth = sizeof tab;
        d.Usage = D3D11_USAGE_IMMUTABLE;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 4;
        D3D11_SUBRESOURCE_DATA sd = {tab, 0, 0};
        ID3D11Device_CreateBuffer(g_dev, &d, &sd, &b_coltab);
        D3D11_SHADER_RESOURCE_VIEW_DESC v = {0};
        v.Format = DXGI_FORMAT_UNKNOWN;
        v.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        v.Buffer.NumElements = 256 + 512;
        if (b_coltab) ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)b_coltab, &v, &s_coltab);
    }
    if (!b_vram || !b_shadow || !b_cluts || !b_vram_stage || !u_vram || !u_cluts || !s_shadow || !b_params || !s_coltab)
        return 0;
    B.data_cap = RING_DATA / 2;
    B.data = (uint32_t *)malloc(((size_t)B.data_cap + MAX_CLUTS * 12) * 4);
    g_list_cap = RING_LIST / 2;
    g_list = (uint32_t *)malloc((size_t)g_list_cap * 4);
    g_ok = 1;
    return 1;
}

/* ---- dispatching -------------------------------------------------------------- */
static void params(uint32_t base, uint32_t tile_base, uint32_t list_base, uint32_t count, const uint32_t a[4],
                   const uint32_t b[4]) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(TIMED_MAP(1, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_params, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))) return;
    uint32_t *p = (uint32_t *)m.pData;
    p[0] = base; p[1] = tile_base; p[2] = list_base; p[3] = count;
    for (int k = 0; k < 4; k++) { p[4 + k] = a ? a[k] : 0; p[8 + k] = b ? b[k] : 0; }
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_params, 0);
}

static void bind(void) {
    ID3D11UnorderedAccessView *uavs[2] = {u_vram, u_cluts};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, uavs, NULL);
    ID3D11ShaderResourceView *srvs[6] = {s_shadow, r_prims.srv, r_tiles.srv, r_list.srv, r_data.srv, s_coltab};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 6, srvs);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &b_params);
}

/* ---- hazards (block ranges, as gs.c) ------------------------------------------------ */
static int overlaps(const Range *set, int n, uint32_t lo, uint32_t hi) {
    for (int i = 0; i < n; i++)
        if (lo < set[i].hi && set[i].lo < hi) return 1;
    return 0;
}

/* another primitive of the batch writes the same memory with a different
 * layout, base or width: a pixel there may belong to another tile */
static int write_alias(uint32_t lo, uint32_t hi, uint32_t bp, uint32_t bw, int kind) {
    for (int i = 0; i < B.nwrites; i++)
        if (lo < B.writes[i].hi && B.writes[i].lo < hi &&
            (B.writes[i].kind != kind || B.writes[i].bw != bw || B.writes[i].bp != bp))
            return 1;
    return 0;
}

static void add_range(Range *set, int *n, uint32_t lo, uint32_t hi, uint32_t bp, uint32_t bw, int kind) {
    for (int i = 0; i < *n; i++)
        if (set[i].kind == kind && set[i].bp == bp && set[i].bw == bw && lo <= set[i].hi && set[i].lo <= hi) {
            if (lo < set[i].lo) set[i].lo = lo;
            if (hi > set[i].hi) set[i].hi = hi;
            return;
        }
    if (*n == 64) { execute(); }
    set[(*n)++] = (Range){lo, hi, bp, bw, kind};
}

static int batch_empty(void) { return !B.nprims && !B.nup && !B.nclut && !B.snapshot; }

/* ---- work from gs.c ------------------------------------------------------------------- */
void gs_gpu_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                   const uint32_t *px) {
    if (!g_ok || !n || !w) return;
    uint32_t lo, hi, rows = (n + w - 1) / w;
    gs_buf_range(bp, bw, psm, x + w, y + rows, &lo, &hi);
    if (B.snapshot || B.nup == MAX_UPLOADS || overlaps(B.reads, B.nreads, lo, hi) ||
        overlaps(B.writes, B.nwrites, lo, hi) || B.ndata + n > B.data_cap)
        execute();
    if (n > B.data_cap) {           /* bigger than a batch can carry: in pieces */
        uint32_t rows_per = B.data_cap / w;
        for (uint32_t r0 = 0; r0 < rows; r0 += rows_per) {
            uint32_t cnt = (rows - r0 < rows_per ? rows - r0 : rows_per) * w;
            if (r0 * w + cnt > n) cnt = n - r0 * w;
            gs_gpu_upload(psm, bp, bw, x, y + r0, w, cnt, px + (size_t)r0 * w);
        }
        return;
    }
    B.up[B.nup].psm = psm; B.up[B.nup].bp = bp; B.up[B.nup].bw = bw;
    B.up[B.nup].x = x; B.up[B.nup].y = y; B.up[B.nup].w = w; B.up[B.nup].n = n;
    B.up[B.nup].off = B.ndata;
    memcpy(B.data + B.ndata, px, (size_t)n * 4);
    B.ndata += n;
    B.nup++;
}

void gs_gpu_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                 uint32_t cou, uint32_t cov) {
    if (!g_ok) return;
    uint32_t lo, hi;
    if (csm == 0) gs_buf_range(cbp, 1, cpsm_full, 16, 16, &lo, &hi);
    else gs_buf_range(cbp, cbw, cpsm_full, 1024, cov + 1, &lo, &hi);
    if (overlaps(B.writes, B.nwrites, lo, hi) || B.nclut == MAX_CLUTS || B.nreads > 60) execute();
    add_range(B.reads, &B.nreads, lo, hi, cbp, 0, -1);
    uint32_t *d = &B.clut[B.nclut * 12];
    uint32_t next = (g_slot + 1) % CLUT_SLOTS;
    d[0] = g_slot; d[1] = next; d[2] = (uint32_t)t8; d[3] = cbp; d[4] = cpsm_full; d[5] = csm; d[6] = csa;
    d[7] = n; d[8] = cbw; d[9] = cou; d[10] = cov; d[11] = 0;
    g_slot = next;
    B.nclut++;
}

void gs_gpu_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                 uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    if (!g_ok || !w || !h) return;
    execute();
    bind();
    uint32_t a[4] = {spsm, sbp, sbw, dpsm}, b[4] = {dbp, dbw, w, h};
    params(sx, sy, dx, dy, a, b);
    ID3D11DeviceContext_CSSetShader(g_ctx, cs_copy, NULL, 0);
    ID3D11DeviceContext_Dispatch(g_ctx, (w + 15) / 16, (h + 15) / 16, 1);
}

/* GS line: expanded into points exactly like gs.c draw_line */
static void prim_header(uint32_t *P, const Setup *S, int type, int gouraud) {
    memset(P, 0, PRIM_WORDS * 4);
    P[0] = S->fbp; P[1] = S->fbw; P[2] = S->fpsm; P[3] = S->fbmsk;
    P[4] = S->zbp; P[5] = S->zpsm; P[6] = S->zmsk;
    P[7] = (uint32_t)S->ate | ((uint32_t)S->atst << 1) | ((uint32_t)S->aref << 4) | ((uint32_t)S->afail << 12) |
           ((uint32_t)S->date << 14) | ((uint32_t)S->datm << 15) | ((uint32_t)S->zte << 16) | ((uint32_t)S->ztst << 17);
    P[8] = (uint32_t)S->scax0; P[9] = (uint32_t)S->scax1; P[10] = (uint32_t)S->scay0; P[11] = (uint32_t)S->scay1;
    P[12] = (uint32_t)S->ba | ((uint32_t)S->bb << 2) | ((uint32_t)S->bc << 4) | ((uint32_t)S->bd << 6) |
            ((uint32_t)S->fix << 8);
    P[13] = (S->abe ? 1u : 0) | (S->pabe ? 2u : 0) | (S->fba ? 4u : 0) | (S->colclamp ? 8u : 0) | (S->fge ? 16u : 0) |
            (S->tme ? 32u : 0) | (S->fst ? 64u : 0) | (gouraud ? 128u : 0);
    P[14] = S->tbp; P[15] = S->tbw; P[16] = S->tpsm; P[17] = S->tw; P[18] = S->th;
    P[19] = (uint32_t)S->tfx | ((uint32_t)S->tcc << 2) | (S->cpsm << 4) | (S->csa << 8) | ((uint32_t)S->bilinear << 13) |
            ((uint32_t)S->wms << 14) | ((uint32_t)S->wmt << 16);
    P[20] = (uint32_t)S->minu; P[21] = (uint32_t)S->maxu; P[22] = (uint32_t)S->minv; P[23] = (uint32_t)S->maxv;
    P[24] = BITS(S->texa, 0, 8) | (BITS(S->texa, 15, 1) << 8) | (BITS(S->texa, 32, 8) << 16);
    P[25] = S->fogr | (S->fogg << 8) | (S->fogb << 16);
    P[26] = g_slot;
    P[27] = (uint32_t)type;
}
static inline uint32_t fbits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void tex_coords(const Setup *S, float s, float t, float q, float u, float v, float *tu, float *tv) {
    if (S->fst) { *tu = u; *tv = v; return; }
    if (q == 0.0f) q = 1e-10f;
    *tu = s / q * (float)S->tw;
    *tv = t / q * (float)S->th;
}

/* the primitive's memory: hazards and batch cuts */
static void prim_memory(const Setup *S, uint32_t *P, uint32_t nprims, uint32_t ntiles) {
    /* room for what follows, before its memory is recorded in the batch */
    if (B.nprims + nprims > MAX_PRIMS || B.nlist + ntiles > RING_LIST / 2 || B.nreads > 60 || B.nwrites > 60)
        execute();
    uint32_t flo, fhi, zlo = 0, zhi = 0, tlo = 0, thi = 0;
    uint32_t h = (uint32_t)S->scay1 + 1, w = (uint32_t)S->scax1 + 1;
    gs_buf_range(S->fbp, S->fbw, S->fpsm, w, h, &flo, &fhi);
    int zw = S->zte && !S->zmsk;
    if (zw) gs_buf_range(S->zbp, S->fbw, S->zpsm, w, h, &zlo, &zhi);
    if (S->tme) gs_buf_range(S->tbp, S->tbw, S->tpsm, S->tw, S->th, &tlo, &thi);
    int fk = gs_layout_of(S->fpsm), zk = zw ? gs_layout_of(S->zpsm) : 0;
    int feedback = S->tme && ((tlo < fhi && flo < thi) || (zw && tlo < zhi && zlo < thi));
    if (feedback) {
        /* reads what it writes: a snapshot of the texture as it was before */
        execute();
        B.snapshot = 1; B.snap_lo = tlo; B.snap_hi = thi;
        P[13] |= 256u;      /* F_SHADOW */
    } else if ((S->tme && overlaps(B.writes, B.nwrites, tlo, thi)) || overlaps(B.reads, B.nreads, flo, fhi) ||
               (zw && overlaps(B.reads, B.nreads, zlo, zhi)) || write_alias(flo, fhi, S->fbp, S->fbw, fk) ||
               (zw && write_alias(zlo, zhi, S->zbp, S->fbw, zk))) {
        execute();
    }
    if (S->tme && !feedback) add_range(B.reads, &B.nreads, tlo, thi, S->tbp, S->tbw, 100 + gs_layout_of(S->tpsm));
    add_range(B.writes, &B.nwrites, flo, fhi, S->fbp, S->fbw, fk);
    if (zw) add_range(B.writes, &B.nwrites, zlo, zhi, S->zbp, S->fbw, zk);
}

static void push_prim(const uint32_t *P) {
    B.nlist += ((P[30] >> 4) - (P[28] >> 4) + 1) * ((P[31] >> 4) - (P[29] >> 4) + 1);
    memcpy(&B.prims[(size_t)B.nprims * PRIM_WORDS], P, PRIM_WORDS * 4);
    B.nprims++;
    static int serial = -1;          /* EP_GPU_SERIAL=1: one primitive per batch (to find batching bugs) */
    if (serial < 0) serial = getenv("EP_GPU_SERIAL") != NULL;
    if (serial) execute();
}

static void point(const Setup *S, const uint32_t *hdr, int x, int y, uint32_t z, float r, float g, float b, float a,
                  float tu, float tv, float f) {
    if (x < 0 || y < 0 || x > 2047 || y > 2047) return;
    uint32_t P[PRIM_WORDS];
    memcpy(P, hdr, sizeof P);
    P[27] = 0;
    P[28] = P[30] = (uint32_t)x; P[29] = P[31] = (uint32_t)y;
    P[32] = z; P[33] = fbits(r); P[34] = fbits(g); P[35] = fbits(b); P[36] = fbits(a);
    P[37] = fbits(tu); P[38] = fbits(tv); P[39] = fbits(f);
    (void)S;
    push_prim(P);
}

void gs_gpu_prim(const Setup *S, int type, int gouraud, const Vtx *v) {
    if (!g_ok) return;
    uint32_t P[PRIM_WORDS];
    prim_header(P, S, type, gouraud);
    int32_t bx0, by0, bx1, by1;
    switch (type) {
    case 0: {
        float tu, tv;
        tex_coords(S, v[0].s, v[0].t, v[0].q, v[0].u, v[0].v, &tu, &tv);
        prim_memory(S, P, 1, 1);
        point(S, P, (v[0].x + 8) >> 4, (v[0].y + 8) >> 4, v[0].z, v[0].r, v[0].g, v[0].b, v[0].a, tu, tv, v[0].f);
        return;
    }
    case 1: {
        const Vtx *a = &v[0], *b = &v[1];
        float x0 = a->x / 16.0f, y0 = a->y / 16.0f, x1 = b->x / 16.0f, y1 = b->y / 16.0f;
        int steps = (int)fmaxf(fabsf(x1 - x0), fabsf(y1 - y0));
        if (steps == 0) steps = 1;
        prim_memory(S, P, (uint32_t)steps + 1, (uint32_t)steps + 1);
        for (int k = 0; k <= steps; k++) {
            float t = (float)k / steps;
            const Vtx *c = gouraud ? NULL : b;
            float r = c ? c->r : a->r + (b->r - a->r) * t, g = c ? c->g : a->g + (b->g - a->g) * t;
            float bl = c ? c->b : a->b + (b->b - a->b) * t, al = c ? c->a : a->a + (b->a - a->a) * t;
            float tu, tv;
            tex_coords(S, a->s + (b->s - a->s) * t, a->t + (b->t - a->t) * t, a->q + (b->q - a->q) * t,
                       a->u + (b->u - a->u) * t, a->v + (b->v - a->v) * t, &tu, &tv);
            point(S, P, (int)(x0 + (x1 - x0) * t), (int)(y0 + (y1 - y0) * t), b->z, r, g, bl, al, tu, tv, b->f);
        }
        return;
    }
    case 6: {
        const Vtx *v0 = &v[0], *v1 = &v[1];
        int32_t x0 = v0->x, x1 = v1->x, y0 = v0->y, y1 = v1->y;
        float u0, v0t, u1, v1t;
        tex_coords(S, v0->s, v0->t, v1->q, v0->u, v0->v, &u0, &v0t);
        tex_coords(S, v1->s, v1->t, v1->q, v1->u, v1->v, &u1, &v1t);
        if (x0 > x1) { int32_t t = x0; x0 = x1; x1 = t; float f = u0; u0 = u1; u1 = f; }
        if (y0 > y1) { int32_t t = y0; y0 = y1; y1 = t; float f = v0t; v0t = v1t; v1t = f; }
        int px0 = (x0 + 15) >> 4, px1 = (x1 + 15) >> 4, py0 = (y0 + 15) >> 4, py1 = (y1 + 15) >> 4;
        if (px0 < S->scax0) px0 = S->scax0;
        if (py0 < S->scay0) py0 = S->scay0;
        if (px1 > S->scax1 + 1) px1 = S->scax1 + 1;
        if (py1 > S->scay1 + 1) py1 = S->scay1 + 1;
        if (px1 <= px0 || py1 <= py0) return;
        bx0 = px0; by0 = py0; bx1 = px1 - 1; by1 = py1 - 1;
        P[32] = (uint32_t)x0; P[33] = (uint32_t)y0; P[34] = (uint32_t)x1; P[35] = (uint32_t)y1;
        P[36] = fbits(u0); P[37] = fbits(v0t); P[38] = fbits(u1); P[39] = fbits(v1t);
        P[40] = v1->z; P[41] = fbits(v1->r); P[42] = fbits(v1->g); P[43] = fbits(v1->b); P[44] = fbits(v1->a);
        P[45] = fbits(v1->f);
        P[46] = fbits(x1 > x0 ? 1.0f / (float)(x1 - x0) : 0); P[47] = fbits(y1 > y0 ? 1.0f / (float)(y1 - y0) : 0);
        break;
    }
    case 3: {
        const Vtx *v0 = &v[0], *v1 = &v[1], *v2 = &v[2];
        const Vtx *flat = v2;
        int64_t x0 = v0->x, y0 = v0->y, x1 = v1->x, y1 = v1->y, x2 = v2->x, y2 = v2->y;
        int64_t area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
        if (area == 0) return;
        if (area < 0) {
            const Vtx *t = v1; v1 = v2; v2 = t;
            int64_t tx = x1, ty = y1; x1 = x2; y1 = y2; x2 = tx; y2 = ty; area = -area;
        }
        int32_t minx = (int32_t)((x0 < x1 ? (x0 < x2 ? x0 : x2) : (x1 < x2 ? x1 : x2)) + 15) >> 4;
        int32_t maxx = (int32_t)((x0 > x1 ? (x0 > x2 ? x0 : x2) : (x1 > x2 ? x1 : x2))) >> 4;
        int32_t miny = (int32_t)((y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2)) + 15) >> 4;
        int32_t maxy = (int32_t)((y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2))) >> 4;
        if (minx < S->scax0) minx = S->scax0;
        if (miny < S->scay0) miny = S->scay0;
        if (maxx > S->scax1) maxx = S->scax1;
        if (maxy > S->scay1) maxy = S->scay1;
        if (minx > maxx || miny > maxy) return;
        bx0 = minx; by0 = miny; bx1 = maxx; by1 = maxy;
        const Vtx *vv[3] = {v0, v1, v2};
        for (int k = 0; k < 3; k++) {
            uint32_t *q = &P[32 + 13 * k];
            q[0] = (uint32_t)vv[k]->x; q[1] = (uint32_t)vv[k]->y; q[2] = vv[k]->z;
            q[3] = fbits(vv[k]->r); q[4] = fbits(vv[k]->g); q[5] = fbits(vv[k]->b); q[6] = fbits(vv[k]->a);
            q[7] = fbits(vv[k]->s); q[8] = fbits(vv[k]->t); q[9] = fbits(vv[k]->q);
            q[10] = fbits(vv[k]->u); q[11] = fbits(vv[k]->v); q[12] = fbits(vv[k]->f);
        }
        P[71] = fbits(flat->r); P[72] = fbits(flat->g); P[73] = fbits(flat->b); P[74] = fbits(flat->a);
        P[75] = fbits((float)(1.0 / (double)area));
        /* edge functions at the bounding box origin, and their steps per pixel */
        int64_t px = (int64_t)minx * 16, py = (int64_t)miny * 16;
        int64_t c[3] = {(x2 - x1) * (py - y1) - (y2 - y1) * (px - x1), (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2),
                        (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0)};
        int64_t sx[3] = {-(y2 - y1) * 16, -(y0 - y2) * 16, -(y1 - y0) * 16};
        int64_t sy[3] = {(x2 - x1) * 16, (x0 - x2) * 16, (x1 - x0) * 16};
        int big = 0;
        int64_t W = maxx - minx, H = maxy - miny;
        for (int k = 0; k < 3; k++) {
            int64_t m = llabs(c[k]) + llabs(sx[k]) * W + llabs(sy[k]) * H;
            if (m >= 0x7FFFFFFFll || llabs(sx[k]) >= 0x7FFFFFFFll || llabs(sy[k]) >= 0x7FFFFFFFll) big = 1;
        }
        for (int k = 0; k < 3; k++) {
            if (big) { P[76 + k] = fbits((float)c[k]); P[79 + k] = fbits((float)sx[k]); P[82 + k] = fbits((float)sy[k]); }
            else { P[76 + k] = (uint32_t)(int32_t)c[k]; P[79 + k] = (uint32_t)(int32_t)sx[k]; P[82 + k] = (uint32_t)(int32_t)sy[k]; }
        }
        int tl0 = (y2 - y1) < 0 || ((y2 - y1) == 0 && (x2 - x1) > 0);
        int tl1 = (y0 - y2) < 0 || ((y0 - y2) == 0 && (x0 - x2) > 0);
        int tl2 = (y1 - y0) < 0 || ((y1 - y0) == 0 && (x1 - x0) > 0);
        P[85] = (uint32_t)(tl0 | (tl1 << 1) | (tl2 << 2));
        if (v0->z == v1->z && v1->z == v2->z) P[13] |= 512u;     /* F_ZCONST */
        if (big) P[13] |= 1024u;                                  /* F_BIG */
        break;
    }
    default:
        return;
    }
    if (bx0 < 0) bx0 = 0;
    if (by0 < 0) by0 = 0;
    if (bx1 > 2047) bx1 = 2047;
    if (by1 > 2047) by1 = 2047;
    if (bx0 > bx1 || by0 > by1) return;
    P[28] = (uint32_t)bx0; P[29] = (uint32_t)by0; P[30] = (uint32_t)bx1; P[31] = (uint32_t)by1;
    prim_memory(S, P, 1, (uint32_t)(((bx1 >> 4) - (bx0 >> 4) + 1) * ((by1 >> 4) - (by0 >> 4) + 1)));
    P[26] = g_slot;
    push_prim(P);
}

/* ---- running a batch --------------------------------------------------------------- */
uint64_t g_gpu_cycles;                       /* host cycles in execute and submit (statistics) */
static void execute(void) {
    if (!g_ok || batch_empty()) return;
    uint64_t c0 = __builtin_ia32_rdtsc();
    tq_begin_batch();
    bind();
    if (B.snapshot) {
        D3D11_BOX box = {B.snap_lo * 256, 0, 0, B.snap_hi * 256, 1, 1};
        if (box.right > GS_VRAM_WORDS * 4) box.right = GS_VRAM_WORDS * 4;
        if (box.left < box.right)
            ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)b_shadow, 0, box.left, 0, 0,
                                                      (ID3D11Resource *)b_vram, 0, &box);
    }
    /* the data (pixels and CLUT descriptors) in one go */
    uint32_t clut_off = B.ndata;
    if (B.nclut) { memcpy(B.data + B.ndata, B.clut, (size_t)B.nclut * 48); }
    uint32_t data_base = ring_put(&r_data, B.data, B.ndata + (uint32_t)B.nclut * 12);
    for (int k = 0; k < B.nup; k++) {
        uint32_t a[4] = {B.up[k].psm, B.up[k].bp, B.up[k].bw, B.up[k].w}, b[4] = {B.up[k].x, B.up[k].y, B.up[k].n, 0};
        params(data_base + B.up[k].off, 0, 0, 0, a, b);
        ID3D11DeviceContext_CSSetShader(g_ctx, cs_upload, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, (B.up[k].n + 255) / 256, 1, 1);
    }
    if (B.nclut) {
        params(data_base + clut_off, 0, 0, (uint32_t)B.nclut, NULL, NULL);
        ID3D11DeviceContext_CSSetShader(g_ctx, cs_clut, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, 1, 1, 1);
    }
    if (B.nprims) {
        /* binning: count, place, fill */
        uint32_t ntouched = 0, total = 0;
        for (int i = 0; i < B.nprims; i++) {
            const uint32_t *P = &B.prims[(size_t)i * PRIM_WORDS];
            uint32_t tx0 = P[28] >> 4, ty0 = P[29] >> 4, tx1 = P[30] >> 4, ty1 = P[31] >> 4;
            for (uint32_t ty = ty0; ty <= ty1; ty++)
                for (uint32_t tx = tx0; tx <= tx1; tx++) {
                    uint32_t t = ty * TILES_X + tx;
                    if (!g_tcount[t]++) g_touched[ntouched++] = t;
                }
        }
        for (uint32_t k = 0; k < ntouched; k++) {
            uint32_t t = g_touched[k];
            g_tstart[t] = total;
            g_tiles[k * 4 + 0] = t % TILES_X; g_tiles[k * 4 + 1] = t / TILES_X;
            g_tiles[k * 4 + 2] = total; g_tiles[k * 4 + 3] = g_tcount[t];
            total += g_tcount[t];
        }
        if (total > g_list_cap) {
            g_list_cap = total * 2;
            g_list = (uint32_t *)realloc(g_list, (size_t)g_list_cap * 4);
        }
        for (int i = 0; i < B.nprims; i++) {
            const uint32_t *P = &B.prims[(size_t)i * PRIM_WORDS];
            uint32_t tx0 = P[28] >> 4, ty0 = P[29] >> 4, tx1 = P[30] >> 4, ty1 = P[31] >> 4;
            for (uint32_t ty = ty0; ty <= ty1; ty++)
                for (uint32_t tx = tx0; tx <= tx1; tx++) g_list[g_tstart[ty * TILES_X + tx]++] = (uint32_t)i;
        }
        for (uint32_t k = 0; k < ntouched; k++) g_tcount[g_touched[k]] = 0;
        uint32_t prim_base = ring_put(&r_prims, B.prims, (uint32_t)B.nprims * PRIM_WORDS);
        uint32_t tile_base = ring_put(&r_tiles, g_tiles, ntouched);
        uint32_t list_base = ring_put(&r_list, g_list, total);
        params(prim_base, tile_base, list_base, 0, NULL, NULL);
        tq_mark(1);
        ID3D11DeviceContext_CSSetShader(g_ctx, cs_draw, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, ntouched, 1, 1);
    }
    else tq_mark(1);
    tq_mark(2);
    B.nprims = 0; B.nup = 0; B.nclut = 0; B.ndata = 0; B.snapshot = 0; B.nlist = 0;
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
    B.nreads = 0; B.nwrites = 0;
}

void gs_gpu_submit(void) {
    execute();
    if (g_gs_study_hooks.gpu_frame && g_ok) tq_vblank();
    uint64_t c0 = __builtin_ia32_rdtsc();
    if (g_ok) ID3D11DeviceContext_Flush(g_ctx);
    g_gpu_cycles += __builtin_ia32_rdtsc() - c0;
}

/* ---- display and CPU access ------------------------------------------------------------
 * Two display textures: the picture is drawn into the back one and becomes
 * the front (shown) one when accepted, so a rejected picture never shows. */
static ID3D11Texture2D *t_dsp[2], *t_dsp_stage;
static ID3D11UnorderedAccessView *u_dsp[2];
static ID3D11ShaderResourceView *s_dsp[2];
static int g_front;

static void disp_size(int w, int h) {
    if (w == g_disp_w && h == g_disp_h && t_dsp[0]) return;
    for (int k = 0; k < 2; k++) {
        if (u_dsp[k]) ID3D11UnorderedAccessView_Release(u_dsp[k]);
        if (s_dsp[k]) ID3D11ShaderResourceView_Release(s_dsp[k]);
        if (t_dsp[k]) ID3D11Texture2D_Release(t_dsp[k]);
        u_dsp[k] = NULL; s_dsp[k] = NULL; t_dsp[k] = NULL;
    }
    if (t_dsp_stage) ID3D11Texture2D_Release(t_dsp_stage);
    t_dsp_stage = NULL;
    D3D11_TEXTURE2D_DESC d = {0};
    d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    for (int k = 0; k < 2; k++) {
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t_dsp[k]);
        ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)t_dsp[k], NULL, &u_dsp[k]);
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t_dsp[k], NULL, &s_dsp[k]);
    }
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t_dsp_stage);
    g_disp_w = w; g_disp_h = h;
    g_front = 0;
}

static int read_tex(int k, uint32_t **px) {
    static uint32_t *buf;
    static int cap;
    if (!t_dsp[k]) return 0;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)t_dsp_stage, (ID3D11Resource *)t_dsp[k]);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(TIMED_MAP(2, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)t_dsp_stage, 0, D3D11_MAP_READ, 0, &m)))) return 0;
    if (g_disp_w * g_disp_h > cap) { cap = g_disp_w * g_disp_h; buf = (uint32_t *)realloc(buf, (size_t)cap * 4); }
    for (int y = 0; y < g_disp_h; y++)
        memcpy(buf + (size_t)y * g_disp_w, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)g_disp_w * 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)t_dsp_stage, 0);
    *px = buf;
    return 1;
}

int gs_gpu_display(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h, int keep_if_black) {
    if (!g_ok || w <= 0 || h <= 0) return 0;
    execute();
    disp_size(w, h);
    int back = g_front ^ 1;
    bind();
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 2, 1, &u_dsp[back], NULL);
    uint32_t a[4] = {fbp, fbw, psm, x}, b[4] = {y, (uint32_t)w, (uint32_t)h, 0};
    params(0, 0, 0, 0, a, b);
    ID3D11DeviceContext_CSSetShader(g_ctx, cs_display, NULL, 0);
    ID3D11DeviceContext_Dispatch(g_ctx, ((uint32_t)w + 15) / 16, ((uint32_t)h + 15) / 16, 1);
    /* the texture is read by the presenter next: unbind it */
    ID3D11UnorderedAccessView *none[3] = {NULL, NULL, NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, none, NULL);
    if (keep_if_black) {
        uint32_t *px, lit = 0;
        if (read_tex(back, &px))
            for (int k = 0; k < w * h; k += 31) lit |= px[k] & 0xF0F0F0u;
        if (!lit) return 0;            /* the previous picture stays */
    }
    g_front = back;
    return 1;
}

void *gs_gpu_display_srv(int *w, int *h) {
    if (!s_dsp[g_front]) return NULL;
    *w = g_disp_w; *h = g_disp_h;
    return s_dsp[g_front];
}

int gs_gpu_display_read(uint32_t **px, int *w, int *h) {
    if (!read_tex(g_front, px)) return 0;
    *w = g_disp_w; *h = g_disp_h;
    return 1;
}

void gs_gpu_to_cpu(void) {
    if (!g_ok) return;
    execute();
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)b_vram_stage, (ID3D11Resource *)b_vram);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(TIMED_MAP(3, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_vram_stage, 0, D3D11_MAP_READ, 0, &m)))) return;
    memcpy(g_gs_vram, m.pData, GS_VRAM_WORDS * 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_vram_stage, 0);
}

void gs_gpu_from_cpu(void) {
    if (!g_ok) return;
    execute();
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)b_vram, 0, NULL, g_gs_vram, 0, 0);
}
