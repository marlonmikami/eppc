/* GS local memory on the GPU, shared by the GPU renderers (see gs_gpu_mem.h).
 *
 * Uploads and CLUT loads are queued and run together (gsm_run_transfers): one
 * dispatch per upload, one for all the CLUT loads, in GS order. When that may
 * run is the renderer's business: it knows which of its draws they could
 * overtake (gs_gpu.c: hazards and batch cuts).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "gs_gpu_mem.h"
#include <d3dcompiler.h>
#include "gs_study.h"
#include "thread_check.h"

extern const char g_gs_mem_hlsl[];          /* gs_mem.hlsl, embedded at build time */
extern const unsigned g_gs_mem_hlsl_size;

#define CLUT_SLOTS 4096
#define MAX_CLUTS 1000                       /* per batch */
#define MAX_UPLOADS 256                      /* per batch */
#define RING_DATA (8u << 20)                 /* words */

ID3D11Device *gsm_dev;
ID3D11DeviceContext *gsm_ctx;
#define g_dev gsm_dev
#define g_ctx gsm_ctx
static int g_ok;

static ID3D11Buffer *b_vram, *b_shadow, *b_cluts, *b_vram_stage;
static ID3D11UnorderedAccessView *u_vram, *u_cluts;
static ID3D11ShaderResourceView *s_shadow, *s_vram, *s_cluts;   /* s_vram, s_cluts: pixel shaders */
static ID3D11Buffer *b_coltab;              /* the 8- and 4-bit column tables (gs_mem.hlsl coltab) */
static ID3D11ShaderResourceView *s_coltab;
static GsmRing r_data;
static int g_no_overwrite;                   /* MAP_WRITE_NO_OVERWRITE allowed on SRV buffers */
static ID3D11Buffer *b_params;
static ID3D11ComputeShader *cs_upload, *cs_copy, *cs_clut, *cs_display;

uint64_t g_gpu_map_cyc[4], g_gpu_map_n[4];
uint64_t g_gpu_cycles;

/* the queued transfers */
static struct {
    uint32_t *data;                          /* uploads' pixels, then CLUT descriptors */
    uint32_t ndata, data_cap;
    struct { uint32_t psm, bp, bw, x, y, w, n, off; } up[MAX_UPLOADS];
    int nup;
    uint32_t clut[MAX_CLUTS * 12];
    int nclut;
} T;
static uint32_t g_slot;                      /* the CLUT slot primitives use now */

/* ---- GPU timing (EP_GS_STUDY): timestamp queries around each batch, read four
 * vblanks later without waiting ------------------------------------------------ */
#define TQ_FRAMES 4
#define TQ_PAIRS 1024
static struct { ID3D11Query *disjoint, *ts[TQ_PAIRS][3]; uint8_t kind[TQ_PAIRS]; int n, open; } g_tq[TQ_FRAMES];
static int g_tq_cur = -1;
int g_tq_kind;                               /* the kind of the next batch (GSM_TQ_*), reset after each */
double g_gs_gpu_kind_ms[GSM_TQ_KINDS];       /* GPU time per kind, summed over the run */
/* the performance overlay (runtime perf_hud.h): timing while it is shown, and shader compiles */
volatile int g_perf_gpu_want;
volatile float g_perf_gpu_ms;
volatile int64_t g_perf_shader_compiles;
void gsm_tq_begin_batch(void) {
    if ((!g_gs_study_hooks.gpu_frame && !g_perf_gpu_want) || !g_dev) return;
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
    if (q->n < TQ_PAIRS) { ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)q->ts[q->n][0]); q->kind[q->n] = (uint8_t)g_tq_kind; }
    g_tq_kind = 0;
}
void gsm_tq_mark(int j) {
    if (g_tq_cur < 0 || !g_tq[g_tq_cur].open) return;
    __typeof__(g_tq[0]) *q = &g_tq[g_tq_cur];
    if (q->n < TQ_PAIRS) ID3D11DeviceContext_End(g_ctx, (ID3D11Asynchronous *)q->ts[q->n][j]);
    if (j == 2) q->n++;
}
void gsm_tq_vblank(void) {
    if (!g_ok || g_tq_cur < 0) return;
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
            if (t[2] > t[0]) {
                sum += (double)(t[2] - t[0]);
                if (!dj.Disjoint && dj.Frequency) g_gs_gpu_kind_ms[r->kind[k]] += (double)(t[2] - t[0]) * 1000.0 / (double)dj.Frequency;
            }
            if (t[2] > t[1] && t[1] >= t[0]) draw += (double)(t[2] - t[1]);
        }
        if (!dj.Disjoint && dj.Frequency) {
            g_perf_gpu_ms = (float)(sum * 1000.0 / (double)dj.Frequency);
            if (g_gs_study_hooks.gpu_frame)
                g_gs_study_hooks.gpu_frame(sum * 1000.0 / (double)dj.Frequency, draw * 1000.0 / (double)dj.Frequency, r->n);
        }
        r->open = 0;
    }
}

/* ---- shaders ------------------------------------------------------------------ */
/* Compiled shaders are cached in shader_cache next to the program, named by the
 * entry point and a hash of the sources: fxc takes seconds even without its
 * optimizer (with it, minutes; the driver optimizes the bytecode again anyway). */
static const char *g_cache_dir;     /* gsm_set_cache_dir */
void gsm_set_cache_dir(const char *dir) { g_cache_dir = dir; }

static void cache_path(char *out, size_t n, const char *entry, uint64_t h) {
    char dir[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, dir, sizeof dir);
    char *slash = len ? strrchr(dir, '\\') : NULL;
    if (g_cache_dir) snprintf(dir, sizeof dir, "%s", g_cache_dir);
    else if (slash) strcpy(slash, "\\shader_cache"); else strcpy(dir, "shader_cache");
    CreateDirectoryA(dir, NULL);
    snprintf(out, n, "%s\\%s_%016llx.cso", dir, entry, (unsigned long long)h);
}

void *gsm_shader_code(const char *defines, const char *const *srcs, const unsigned *sizes, int nsrc, const char *entry,
                      const char *profile, size_t *size) {
    /* the sources joined: the defines, gs_mem.hlsl, the renderer's */
    size_t ndef = defines ? strlen(defines) : 0;
    size_t total = ndef + g_gs_mem_hlsl_size + 2;
    for (int k = 0; k < nsrc; k++) total += sizes[k] + 1;
    char *src = (char *)malloc(total);
    if (!src) return NULL;
    size_t at = 0;
    if (ndef) { memcpy(src, defines, ndef); at = ndef; src[at++] = '\n'; }
    memcpy(src + at, g_gs_mem_hlsl, g_gs_mem_hlsl_size); at += g_gs_mem_hlsl_size; src[at++] = '\n';
    for (int k = 0; k < nsrc; k++) { memcpy(src + at, srcs[k], sizes[k]); at += sizes[k]; src[at++] = '\n'; }
    uint64_t h = 1469598103934665603ull;
    for (size_t k = 0; k < at; k++) { h ^= (uint8_t)src[k]; h *= 1099511628211ull; }
    for (const char *p = profile; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ull; }

    char path[MAX_PATH + 64];
    cache_path(path, sizeof path, entry, h);
    FILE *f = fopen(path, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        void *buf = n > 0 ? malloc((size_t)n) : NULL;
        if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n) {
            fclose(f);
            free(src);
            *size = (size_t)n;
            return buf;
        }
        free(buf);
        fclose(f);
    }
    ID3DBlob *code = NULL, *err = NULL;
    g_perf_shader_compiles++;
    HRESULT hr = D3DCompile(src, at, "gs_mem.hlsl", NULL, NULL, entry, profile, D3DCOMPILE_SKIP_OPTIMIZATION, 0, &code,
                            &err);
    free(src);
    if (FAILED(hr)) {
        gs_logf("GPU renderer: shader %s does not compile: %s", entry, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
        if (err) ID3D10Blob_Release(err);
        return NULL;
    }
    if (err) ID3D10Blob_Release(err);
    *size = ID3D10Blob_GetBufferSize(code);
    void *out = malloc(*size);
    if (out) memcpy(out, ID3D10Blob_GetBufferPointer(code), *size);
    ID3D10Blob_Release(code);
    f = fopen(path, "wb");
    if (f && out) fwrite(out, 1, *size, f);
    if (f) fclose(f);
    return out;
}

int gsm_precompile(const char *defines, const char *const *srcs, const unsigned *sizes, int nsrc, const char *entry,
                   const char *profile) {
    size_t n;
    void *code = gsm_shader_code(defines, srcs, sizes, nsrc, entry, profile, &n);
    free(code);
    return code != NULL;
}

ID3D11ComputeShader *gsm_compute_shader(const char *const *srcs, const unsigned *sizes, int nsrc, const char *entry) {
    size_t n;
    void *code = gsm_shader_code(NULL, srcs, sizes, nsrc, entry, "cs_5_0", &n);
    if (!code) return NULL;
    ID3D11ComputeShader *cs = NULL;
    ID3D11Device_CreateComputeShader(g_dev, code, (SIZE_T)n, NULL, &cs);
    free(code);
    return cs;
}

/* ---- buffers ------------------------------------------------------------------ */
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

int gsm_ring_init(GsmRing *r, uint32_t elem, uint32_t cap) {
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

uint32_t gsm_ring_put(GsmRing *r, const void *src, uint32_t n) {
    if (!n) return 0;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (!g_no_overwrite || r->pos + n > r->cap) { mode = D3D11_MAP_WRITE_DISCARD; r->pos = 0; }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(0, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)r->buf, 0, mode, 0, &m)))) return 0;
    memcpy((uint8_t *)m.pData + (size_t)r->pos * r->elem, src, (size_t)n * r->elem);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)r->buf, 0);
    uint32_t at = r->pos;
    r->pos += n;
    return at;
}

int gsm_init(void *device, void *context) {
    if (g_ok) return 1;
    if (device) {
        g_dev = (ID3D11Device *)device;
        g_ctx = (ID3D11DeviceContext *)context;
    } else {
        D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got;
        /* EP_D3D_DEBUG=1 (tools): the Direct3D debug layer; its messages go to the log (gsm_debug_messages) */
        UINT flags = getenv("EP_D3D_DEBUG") ? D3D11_CREATE_DEVICE_DEBUG : 0;
        if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, &want, 1, D3D11_SDK_VERSION, &g_dev, &got,
                                     &g_ctx))) {
            gs_logf("GPU renderer: no Direct3D 11 device");
            return 0;
        }
    }
    D3D11_FEATURE_DATA_D3D11_OPTIONS opt = {0};
    if (SUCCEEDED(ID3D11Device_CheckFeatureSupport(g_dev, D3D11_FEATURE_D3D11_OPTIONS, &opt, sizeof opt)))
        g_no_overwrite = opt.MapNoOverwriteOnDynamicBufferSRV != FALSE;
    /* gs_gpu_compile_shaders compiles the same list */
    cs_upload = gsm_compute_shader(NULL, NULL, 0, "cs_upload");
    cs_copy = gsm_compute_shader(NULL, NULL, 0, "cs_copy");
    cs_clut = gsm_compute_shader(NULL, NULL, 0, "cs_clut");
    cs_display = gsm_compute_shader(NULL, NULL, 0, "cs_display");
    if (!cs_upload || !cs_copy || !cs_clut || !cs_display) return 0;

    b_vram = raw_buffer(GS_VRAM_WORDS * 4, 1, 1, g_gs_vram);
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
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)b_vram, &s, &s_vram);
    }
    {
        D3D11_BUFFER_DESC d = {0};
        d.ByteWidth = CLUT_SLOTS * 512 * 4;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        d.StructureByteStride = 4;
        ID3D11Device_CreateBuffer(g_dev, &d, NULL, &b_cluts);
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {0};
        sv.Format = DXGI_FORMAT_UNKNOWN;
        sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sv.Buffer.NumElements = CLUT_SLOTS * 512;
        ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)b_cluts, &sv, &s_cluts);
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
    if (!gsm_ring_init(&r_data, 4, RING_DATA)) return 0;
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
    if (!b_vram || !b_shadow || !b_cluts || !b_vram_stage || !u_vram || !u_cluts || !s_shadow || !b_params || !s_coltab ||
        !s_vram || !s_cluts)
        return 0;
    T.data_cap = RING_DATA / 2;
    T.data = (uint32_t *)malloc(((size_t)T.data_cap + MAX_CLUTS * 12) * 4);
    if (!T.data) return 0;
    g_ok = 1;
    return 1;
}

/* the debug layer's messages so far (EP_D3D_DEBUG), to the log */
void gsm_debug_messages(void) {
    static ID3D11InfoQueue *q;
    static int tried;
    if (!tried) {
        tried = 1;
        if (!getenv("EP_D3D_DEBUG") || FAILED(ID3D11Device_QueryInterface(g_dev, &IID_ID3D11InfoQueue, (void **)&q))) q = NULL;
    }
    if (!q) return;
    UINT64 n = ID3D11InfoQueue_GetNumStoredMessages(q);
    for (UINT64 i = 0; i < n && i < 50; i++) {
        SIZE_T len = 0;
        ID3D11InfoQueue_GetMessage(q, i, NULL, &len);
        D3D11_MESSAGE *m = (D3D11_MESSAGE *)malloc(len);
        if (m && SUCCEEDED(ID3D11InfoQueue_GetMessage(q, i, m, &len))) gs_logf("d3d: %.*s", (int)m->DescriptionByteLength, m->pDescription);
        free(m);
    }
    ID3D11InfoQueue_ClearStoredMessages(q);
}

/* ---- dispatching -------------------------------------------------------------- */
void gsm_params(uint32_t base, uint32_t tile_base, uint32_t list_base, uint32_t count, const uint32_t a[4],
                const uint32_t b[4]) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(1, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_params, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))))
        return;
    uint32_t *p = (uint32_t *)m.pData;
    p[0] = base; p[1] = tile_base; p[2] = list_base; p[3] = count;
    for (int k = 0; k < 4; k++) { p[4 + k] = a ? a[k] : 0; p[8 + k] = b ? b[k] : 0; }
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_params, 0);
}

void gsm_bind(void) {
    ID3D11UnorderedAccessView *uavs[2] = {u_vram, u_cluts};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 2, uavs, NULL);
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 0, 1, &s_shadow);
    ID3D11ShaderResourceView *srvs[2] = {r_data.srv, s_coltab};
    ID3D11DeviceContext_CSSetShaderResources(g_ctx, 4, 2, srvs);
    ID3D11DeviceContext_CSSetConstantBuffers(g_ctx, 0, 1, &b_params);
}

void gsm_bind_ps(void) {
    /* a buffer cannot be read by a pixel shader while it is bound for writing */
    ID3D11UnorderedAccessView *none[3] = {NULL, NULL, NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, none, NULL);
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 0, 1, &s_shadow);
    ID3D11ShaderResourceView *srvs[3] = {s_coltab, s_vram, s_cluts};
    ID3D11DeviceContext_PSSetShaderResources(g_ctx, 5, 3, srvs);
}

/* ---- transfers ---------------------------------------------------------------- */
int gsm_transfers_pending(void) { return T.nup || T.nclut; }
uint32_t gsm_upload_cap(void) { return T.data_cap; }
int gsm_upload_room(uint32_t n) { return T.nup < MAX_UPLOADS && T.ndata + n <= T.data_cap; }
int gsm_clut_room(void) { return T.nclut < MAX_CLUTS; }
uint32_t gsm_clut_slot(void) { return g_slot; }

void gsm_queue_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                      const uint32_t *px) {
    T.up[T.nup].psm = psm; T.up[T.nup].bp = bp; T.up[T.nup].bw = bw;
    T.up[T.nup].x = x; T.up[T.nup].y = y; T.up[T.nup].w = w; T.up[T.nup].n = n;
    T.up[T.nup].off = T.ndata;
    memcpy(T.data + T.ndata, px, (size_t)n * 4);
    T.ndata += n;
    T.nup++;
}

void gsm_queue_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                    uint32_t cou, uint32_t cov) {
    uint32_t *d = &T.clut[T.nclut * 12];
    uint32_t next = (g_slot + 1) % CLUT_SLOTS;
    d[0] = g_slot; d[1] = next; d[2] = (uint32_t)t8; d[3] = cbp; d[4] = cpsm_full; d[5] = csm; d[6] = csa;
    d[7] = n; d[8] = cbw; d[9] = cou; d[10] = cov; d[11] = 0;
    g_slot = next;
    T.nclut++;
}

void gsm_run_transfers(void) {
    TC_GPU();
    if (!T.nup && !T.nclut) return;
    gsm_bind();
    /* the data (pixels and CLUT descriptors) in one go */
    uint32_t clut_off = T.ndata;
    if (T.nclut) memcpy(T.data + T.ndata, T.clut, (size_t)T.nclut * 48);
    uint32_t data_base = gsm_ring_put(&r_data, T.data, T.ndata + (uint32_t)T.nclut * 12);
    for (int k = 0; k < T.nup; k++) {
        uint32_t a[4] = {T.up[k].psm, T.up[k].bp, T.up[k].bw, T.up[k].w}, b[4] = {T.up[k].x, T.up[k].y, T.up[k].n, 0};
        gsm_params(data_base + T.up[k].off, 0, 0, 0, a, b);
        ID3D11DeviceContext_CSSetShader(g_ctx, cs_upload, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, (T.up[k].n + 255) / 256, 1, 1);
    }
    if (T.nclut) {
        gsm_params(data_base + clut_off, 0, 0, (uint32_t)T.nclut, NULL, NULL);
        ID3D11DeviceContext_CSSetShader(g_ctx, cs_clut, NULL, 0);
        ID3D11DeviceContext_Dispatch(g_ctx, 1, 1, 1);
    }
    T.nup = 0; T.nclut = 0; T.ndata = 0;
}

void gsm_snapshot(uint32_t lo, uint32_t hi) {
    TC_GPU();
    D3D11_BOX box = {lo * 256, 0, 0, hi * 256, 1, 1};
    if (box.right > GS_VRAM_WORDS * 4) box.right = GS_VRAM_WORDS * 4;
    if (box.left < box.right)
        ID3D11DeviceContext_CopySubresourceRegion(g_ctx, (ID3D11Resource *)b_shadow, 0, box.left, 0, 0,
                                                  (ID3D11Resource *)b_vram, 0, &box);
}

void gsm_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
              uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    gsm_bind();
    uint32_t a[4] = {spsm, sbp, sbw, dpsm}, b[4] = {dbp, dbw, w, h};
    gsm_params(sx, sy, dx, dy, a, b);
    ID3D11DeviceContext_CSSetShader(g_ctx, cs_copy, NULL, 0);
    ID3D11DeviceContext_Dispatch(g_ctx, (w + 15) / 16, (h + 15) / 16, 1);
}

/* ---- display and CPU access ------------------------------------------------------------
 * Two display textures: the picture is drawn into the back one and becomes
 * the front (shown) one when accepted, so a rejected picture never shows. */
static ID3D11Texture2D *t_dsp[2], *t_dsp_stage;
static ID3D11UnorderedAccessView *u_dsp[2];
static ID3D11ShaderResourceView *s_dsp[2];
static int g_front;
static int g_disp_w, g_disp_h;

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

static int g_disp_scale = 1;                 /* the front picture's scale */

static int read_from(ID3D11Texture2D *t, ID3D11Texture2D *stage, int w, int h, uint32_t **px) {
    static uint32_t *buf;
    static int cap;
    if (!t || !stage) return 0;
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)stage, (ID3D11Resource *)t);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(2, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)stage, 0, D3D11_MAP_READ, 0, &m))))
        return 0;
    if (w * h > cap) { cap = w * h; buf = (uint32_t *)realloc(buf, (size_t)cap * 4); }
    for (int y = 0; y < h; y++)
        memcpy(buf + (size_t)y * w, (uint8_t *)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)stage, 0);
    *px = buf;
    return 1;
}

static int read_tex(int k, uint32_t **px) { return read_from(t_dsp[k], t_dsp_stage, g_disp_w, g_disp_h, px); }

/* the displayed rectangle decoded from GS memory into uav (w x h) */
static void decode(ID3D11UnorderedAccessView *uav, uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y,
                   int w, int h) {
    gsm_bind();
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 2, 1, &uav, NULL);
    uint32_t a[4] = {fbp, fbw, psm, x}, b[4] = {y, (uint32_t)w, (uint32_t)h, 0};
    gsm_params(0, 0, 0, 0, a, b);
    ID3D11DeviceContext_CSSetShader(g_ctx, cs_display, NULL, 0);
    ID3D11DeviceContext_Dispatch(g_ctx, ((uint32_t)w + 15) / 16, ((uint32_t)h + 15) / 16, 1);
    /* the texture is read by the presenter next: unbind it */
    ID3D11UnorderedAccessView *none[3] = {NULL, NULL, NULL};
    ID3D11DeviceContext_CSSetUnorderedAccessViews(g_ctx, 0, 3, none, NULL);
}

static int lit_of(const uint32_t *px, int n) {
    uint32_t lit = 0;
    for (int k = 0; k < n; k += 31) lit |= px[k] & 0xF0F0F0u;
    return lit != 0;
}

int gsm_display(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h, int keep_if_black) {
    TC_GPU();
    disp_size(w, h);
    int back = g_front ^ 1;
    decode(u_dsp[back], fbp, fbw, psm, x, y, w, h);
    if (keep_if_black) {
        uint32_t *px;
        if (!read_tex(back, &px) || !lit_of(px, w * h)) return 0;   /* the previous picture stays */
    }
    g_front = back;
    g_disp_scale = 1;
    return 1;
}

/* a native texture of its own for the check, so a picture at scale is not read back */
int gsm_display_lit(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h) {
    static ID3D11Texture2D *t, *st;
    static ID3D11UnorderedAccessView *u;
    static int cw, ch;
    if (!t || w != cw || h != ch) {
        if (u) ID3D11UnorderedAccessView_Release(u);
        if (t) ID3D11Texture2D_Release(t);
        if (st) ID3D11Texture2D_Release(st);
        t = st = NULL; u = NULL;
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &t);
        if (t) ID3D11Device_CreateUnorderedAccessView(g_dev, (ID3D11Resource *)t, NULL, &u);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Device_CreateTexture2D(g_dev, &d, NULL, &st);
        cw = w; ch = h;
        if (!t || !u || !st) return 1;
    }
    decode(u, fbp, fbw, psm, x, y, w, h);
    uint32_t *px;
    return !read_from(t, st, w, h, &px) || lit_of(px, w * h);
}

void *gsm_display_target(int w, int h) {
    disp_size(w, h);
    return u_dsp[g_front ^ 1];
}

void gsm_display_show(int scale) {
    TC_GPU();
    g_front ^= 1;
    g_disp_scale = scale;
}

int gsm_display_scale(void) { return g_disp_scale; }

void *gsm_display_srv(int *w, int *h) {
    if (!s_dsp[g_front]) return NULL;
    *w = g_disp_w; *h = g_disp_h;
    return s_dsp[g_front];
}

int gsm_display_read(uint32_t **px, int *w, int *h) {
    TC_GPU();
    if (!read_tex(g_front, px)) return 0;
    *w = g_disp_w; *h = g_disp_h;
    return 1;
}

void gsm_to_cpu(void) {
    TC_GPU();
    ID3D11DeviceContext_CopyResource(g_ctx, (ID3D11Resource *)b_vram_stage, (ID3D11Resource *)b_vram);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(GSM_TIMED_MAP(3, ID3D11DeviceContext_Map(g_ctx, (ID3D11Resource *)b_vram_stage, 0, D3D11_MAP_READ, 0, &m))))
        return;
    memcpy(g_gs_vram, m.pData, GS_VRAM_WORDS * 4);
    ID3D11DeviceContext_Unmap(g_ctx, (ID3D11Resource *)b_vram_stage, 0);
}

void gsm_from_cpu(void) {
    TC_GPU();
    ID3D11DeviceContext_UpdateSubresource(g_ctx, (ID3D11Resource *)b_vram, 0, NULL, g_gs_vram, 0, 0);
}
