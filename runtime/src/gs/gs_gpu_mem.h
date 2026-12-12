/* GS local memory on the GPU, shared by the GPU renderers (docs/GPU_RENDERER.md,
 * docs/HARDWARE_RENDERER.md): the Direct3D 11 device, the 4 MB of GS memory in
 * the PS2 layouts, CLUT slots, uploads, CLUT loads, local copies, the display
 * textures, CPU sync, shader compiling and GPU timing. The renderers draw on top
 * of it (gs_gpu.c: the exact compute renderer).
 *
 * Shader resources owned here (gs_mem.hlsl): u0 vram, u1 cluts, u2 display,
 * t0 shadow (vram snapshot), t4 data, t5 coltab, b0 Params; for pixel shaders
 * t6 vram and t7 cluts (read-only). A renderer binds its own resources in the
 * other slots.
 */
#pragma once
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>

extern ID3D11Device *gsm_dev;
extern ID3D11DeviceContext *gsm_ctx;

/* the device (NULL: create one), the memory buffers and the memory kernels */
int gsm_init(void *device, void *context);

/* ---- helpers for the renderers ---- */
/* compiled bytecode of `entry` from the concatenated sources (defines, e.g.
 * "#define GS_PS 1", or NULL; gs_mem.hlsl; then srcs), cached in shader_cache next
 * to the program; free() the result */
void *gsm_shader_code(const char *defines, const char *const *srcs, const unsigned *sizes, int nsrc, const char *entry,
                      const char *profile, size_t *size);
/* the cache folder (default: shader_cache next to the program) */
void gsm_set_cache_dir(const char *dir);
/* compiles a shader into the cache without a device; 0 when it does not compile */
int gsm_precompile(const char *defines, const char *const *srcs, const unsigned *sizes, int nsrc, const char *entry,
                   const char *profile);
ID3D11ComputeShader *gsm_compute_shader(const char *const *srcs, const unsigned *sizes, int nsrc, const char *entry);

typedef struct GsmRing {
    ID3D11Buffer *buf;
    ID3D11ShaderResourceView *srv;
    uint32_t elem, cap, pos;                 /* element size in bytes, capacity and fill in elements */
} GsmRing;
int gsm_ring_init(GsmRing *r, uint32_t elem, uint32_t cap);
uint32_t gsm_ring_put(GsmRing *r, const void *src, uint32_t n);   /* first element index */

void gsm_params(uint32_t base, uint32_t tile_base, uint32_t list_base, uint32_t count, const uint32_t a[4],
                const uint32_t b[4]);
void gsm_bind(void);                         /* the shared compute resources */
void gsm_debug_messages(void);               /* EP_D3D_DEBUG=1: the debug layer's messages, to the log */
/* GS memory for pixel shaders (gs_mem.hlsl with GS_PS): t0 shadow, t5 coltab, t6 vram,
 * t7 cluts. Unbinds the compute shaders' writable views (u0-u2) first. */
void gsm_bind_ps(void);

/* time spent in Map (waiting for the driver or the GPU), per kind:
 * 0 data rings, 1 parameters, 2 display read-back, 3 GS memory read-back */
extern uint64_t g_gpu_map_cyc[4], g_gpu_map_n[4];
#define GSM_TIMED_MAP(kind, call)                                                                                     \
    ({                                                                                                                \
        uint64_t c0_ = __builtin_ia32_rdtsc();                                                                        \
        HRESULT hr_ = (call);                                                                                         \
        g_gpu_map_cyc[kind] += __builtin_ia32_rdtsc() - c0_;                                                          \
        g_gpu_map_n[kind]++;                                                                                          \
        hr_;                                                                                                          \
    })
extern uint64_t g_gpu_cycles;                /* host cycles in the renderers' GPU work (statistics) */

/* ---- transfers: queued, then run in order by gsm_run_transfers ---- */
int gsm_transfers_pending(void);
uint32_t gsm_upload_cap(void);               /* the most pixels one batch of uploads can carry */
int gsm_upload_room(uint32_t n);             /* another upload of n pixels fits */
void gsm_queue_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                      const uint32_t *px);
int gsm_clut_room(void);
void gsm_queue_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                    uint32_t cou, uint32_t cov);
uint32_t gsm_clut_slot(void);                /* the CLUT slot primitives use now */
void gsm_run_transfers(void);                /* uploads, then CLUT loads */

void gsm_snapshot(uint32_t lo, uint32_t hi); /* copy vram blocks [lo, hi) to the shadow buffer */
void gsm_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
              uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h);

/* ---- display and CPU access (transfers and drawing already run) ---- */
int gsm_display(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h, int keep_if_black);
/* the late black frame check alone (gsm_display's keep_if_black), at native: 1 when lit */
int gsm_display_lit(uint32_t fbp, uint32_t fbw, uint32_t psm, uint32_t x, uint32_t y, int w, int h);
/* a picture drawn by someone else (the hardware renderer at its scale): the back display
 * texture at w x h (an ID3D11UnorderedAccessView *), then shown with its scale */
void *gsm_display_target(int w, int h);
void gsm_display_show(int scale);
int gsm_display_scale(void);                 /* the shown picture's scale (1: native) */
void *gsm_display_srv(int *w, int *h);
int gsm_display_read(uint32_t **px, int *w, int *h);
void gsm_to_cpu(void);
void gsm_from_cpu(void);

/* ---- EP_GS_STUDY GPU time per vblank (g_gs_study_hooks.gpu_frame) ---- */
enum { GSM_TQ_EXACT, GSM_TQ_HW_DRAW, GSM_TQ_HW_WRITEBACK, GSM_TQ_HW_LOAD, GSM_TQ_HW_COPY, GSM_TQ_KINDS };
extern int g_tq_kind;                        /* set just before gsm_tq_begin_batch: what the batch is */
extern double g_gs_gpu_kind_ms[GSM_TQ_KINDS];
void gsm_tq_begin_batch(void);
void gsm_tq_mark(int j);                     /* 1: before the draw work, 2: batch end */
void gsm_tq_vblank(void);
