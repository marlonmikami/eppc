/* gsreplay: render a PCSX2 GS dump (decompressed .gs) with the port's GS.
 *
 *   gsreplay dump.gs out_prefix
 *
 * Loads the dump's GS state and privileged registers, feeds every GIF
 * transfer, and writes the displayed picture at each vsync as
 * out_prefix_NN.png. Decompress .gs.zst first (tools/gsdump.py).
 *
 * Renderer: GS_GPU unset: software; 1: the exact GPU renderer; 2: both, compared;
 * 3: the hardware renderer (docs/HARDWARE_RENDERER.md; its counts at the end).
 * GS_SCALE=S (with GS_GPU=3): the hardware renderer at S times the resolution
 * (docs/HIGH_RESOLUTION.md); each frame also as out_prefix_NN_xS.png, the displayed
 * rectangle at that resolution (none when no surface of the renderer holds it).
 * GS_SCALE_SWITCH="frame:S,frame:S" (GS_GPU=3, without GS_SCALE): change the scale at those
 * frames as the game's [Video] resolution_scale does (gs_hw.c gs_hw_vblank; a check that
 * switching mid-scene leaves GS memory as at native).
 * EP_D3D_DEBUG=1: the Direct3D debug layer, messages printed (needs the Windows
 * optional feature "Graphics Tools").
 *
 * For comparing renderers (tools/gs_compare.py):
 *   GS_PRIM_LIMIT=N   draw only the first N primitives of the dump, stop after the
 *                     transfer that reaches N (the first-differing-draw search)
 *   GS_VRAM_OUT=file  at the end, write GS memory (4 MB, as the renderer left it)
 *   GS_NO_PNG=1       no PNG per frame
 *   GS_TIME=1         the GPU GS's busy time (EP_GS_STUDY's timestamp queries), summed
 *                     over the dump: "gpu busy X ms, draw Y ms" (renderer cost per scene)
 * Textures (tools/tile_seam.py):
 *   GS_TEX="tbp,tbw,psm,w,h" (hex tbp, psm)  at the end, that texture as out_prefix_tex.png
 *   GS_TEX_RAW=1      also out_prefix_tex.bin: the raw uint32 per texel (indices, or
 *                     colours with alpha); with GS_PRIM_LIMIT, memory as that draw saw it
 * The last line printed is "total prims N" (gs_compare.py reads it).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gif.h"
#include "gs_gpu.h"
#include "gs_study.h"

#include "png.h"
#include <windows.h>
static double now_s(void) { LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }

static double g_render_time;
static double g_busy_ms, g_draw_ms;
static void on_gpu_frame(double busy, double draw, int batches) { (void)batches; g_busy_ms += busy; g_draw_ms += draw; }
void gsm_tq_vblank(void), gsm_tq_begin_batch(void), gsm_tq_mark(int j);   /* gs_gpu_mem.c */
extern double g_gs_gpu_kind_ms[5];             /* gs_gpu_mem.c: GPU time per batch kind (GSM_TQ_*) */
extern uint32_t g_gs_prims_total, g_gs_prim_limit;     /* gs.c (tools only) */

/* GS_PROF=1: sample the main thread's instruction pointer every ~0.2 ms and
 * write "address count" lines to gsprof.txt (resolve with llvm-nm -n) */
static HANDLE g_main_thread;
static volatile int g_prof_stop;
#define PROF_MAX 65536
static uint64_t g_prof_pc[PROF_MAX];
static uint32_t g_prof_n[PROF_MAX];
static DWORD WINAPI prof_thread(LPVOID arg) {
    (void)arg;
    while (!g_prof_stop) {
        for (volatile int spin = 0; spin < 200000; spin++) {}
        if (SuspendThread(g_main_thread) == (DWORD)-1) break;
        CONTEXT ctx; ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(g_main_thread, &ctx)) {
            uint64_t pc = ctx.Rip;
            uint32_t h = (uint32_t)((pc * 0x9E3779B97F4A7C15ull) >> 48);
            while (g_prof_pc[h] && g_prof_pc[h] != pc) h = (h + 1) & (PROF_MAX - 1);
            g_prof_pc[h] = pc; g_prof_n[h]++;
        }
        ResumeThread(g_main_thread);
    }
    return 0;
}
static void prof_dump(void) {
    FILE *f = fopen("gsprof.txt", "w");
    if (!f) return;
    for (int i = 0; i < PROF_MAX; i++)
        if (g_prof_pc[i]) fprintf(f, "%llx %u\n", (unsigned long long)(g_prof_pc[i] - (uint64_t)GetModuleHandle(NULL) + 0x140000000ull), g_prof_n[i]);
    fclose(f);
}

static void load_priv(const uint8_t *r) {
    GsPriv *p = &g_gs_priv_regs;
#define PR(field, off) memcpy(&p->field, r + (off), 8)
    PR(pmode, 0x00); PR(smode1, 0x10); PR(smode2, 0x20); PR(srfsh, 0x30); PR(synch1, 0x40);
    PR(synch2, 0x50); PR(syncv, 0x60); PR(dispfb1, 0x70); PR(display1, 0x80); PR(dispfb2, 0x90);
    PR(display2, 0xA0); PR(extbuf, 0xB0); PR(extdata, 0xC0); PR(extwrite, 0xD0); PR(bgcolor, 0xE0);
    PR(csr, 0x1000); PR(imr, 0x1010); PR(busdir, 0x1040); PR(siglblid, 0x1080);
#undef PR
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: gsreplay dump.gs out_prefix\n"); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)n);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "short read\n"); return 1; }
    fclose(f);
    uint32_t magic, hlen, ssize;
    memcpy(&magic, d, 4); memcpy(&hlen, d + 4, 4); memcpy(&ssize, d + 12, 4);
    if (magic != 0xFFFFFFFFu) { fprintf(stderr, "not a new-format GS dump\n"); return 1; }
    const uint8_t *p = d + 8 + hlen;
    /* GS_GPU=1: draw with the GPU GS; GS_GPU=2: both, comparing every frame;
     * GS_GPU=3: the hardware renderer (docs/HARDWARE_RENDERER.md) on the GPU GS */
    int hw = getenv("GS_GPU") && atoi(getenv("GS_GPU")) == 3;
    if (getenv("GS_GPU")) {
        if (!gs_gpu_init(NULL, NULL)) { fprintf(stderr, "no GPU GS\n"); return 1; }
        gs_set_backend(hw ? 1 : atoi(getenv("GS_GPU")));
        if (hw && !gs_gpu_set_hw(1)) { fprintf(stderr, "no hardware renderer\n"); return 1; }
    }
    if (!gs_load_pcsx2_state(p, ssize)) { fprintf(stderr, "unsupported GS state version\n"); return 1; }
    p += ssize;
    load_priv(p);
    p += 8192;
    gif_reset();
    g_gs_debug = getenv("GS_DEBUG") ? atoi(getenv("GS_DEBUG")) : 0;
    extern volatile int g_gs_no_deflicker;   /* GS_NO_DEFLICKER=1: as [Video] flicker_filter = false */
    if (getenv("GS_NO_DEFLICKER")) g_gs_no_deflicker = 1;
    if (getenv("GS_PROBE")) sscanf(getenv("GS_PROBE"), "%d,%d", &g_gs_probe_x, &g_gs_probe_y);
    int frame = 0;
    unsigned transfers = 0;
    if (getenv("GS_PRIM_LIMIT")) g_gs_prim_limit = (uint32_t)strtoul(getenv("GS_PRIM_LIMIT"), NULL, 0);
    int no_png = getenv("GS_NO_PNG") != NULL;
    int timing = getenv("GS_TIME") != NULL && getenv("GS_GPU");
    if (timing) g_gs_study_hooks.gpu_frame = on_gpu_frame;
    HANDLE prof = NULL;
    if (getenv("GS_PROF")) {
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread, 0, FALSE,
                        DUPLICATE_SAME_ACCESS);
        prof = CreateThread(NULL, 0, prof_thread, NULL, 0, NULL);
    }
    while (p < d + n) {
        uint8_t type = *p++;
        if (type == 0) {
            uint8_t path = *p;
            uint32_t size; memcpy(&size, p + 1, 4);
            const uint8_t *data = p + 5;
            uint32_t qwc = size / 16, done = 0;
            double t0 = now_s();
            if (g_gs_debug) fprintf(stderr, "transfer path %u, %u qwords\n", path, qwc);
            while (done < qwc) done += gif_transfer(path, data + done * 16, qwc - done);
            g_render_time += now_s() - t0;
            p += 5 + size;
            transfers++;
            if (g_gs_prim_limit && g_gs_prims_total >= g_gs_prim_limit) break;
        } else if (type == 1) {
            p++;
            if (getenv("GS_SCALE_SWITCH")) {
                extern volatile int g_gs_scale_request;
                void gs_hw_vblank(void);
                for (const char *q = getenv("GS_SCALE_SWITCH"); q && *q;) {
                    int f = atoi(q), sc = 0;
                    const char *c = strchr(q, ':');
                    if (c) sc = atoi(c + 1);
                    if (f == frame && sc > 0) g_gs_scale_request = sc;
                    q = strchr(q, ',');
                    if (q) q++;
                }
                gs_hw_vblank();
            }
            uint32_t *px; int w, h;
            double td = now_s();
            if (g_gs_backend == 2) gs_display_request();
            else if (g_gs_backend == 1) gs_gpu_to_cpu();   /* waits for the GPU (timing) */
            else gs_flush();
            if (timing) gsm_tq_vblank();
            g_render_time += now_s() - td;
            int scaled = hw && gs_hw_scale() > 1;
            if (scaled) gs_gpu_display_native(1);           /* out_NN.png: native, as at 1x */
            if (!no_png && gs_display(&px, &w, &h)) {
                char name[512];
                snprintf(name, sizeof name, "%s_%02d.png", argv[2], frame);
                write_png(name, px, w, h);
                if (scaled) {
                    /* the game's own display path at scale (gs_gpu_display): out_NN_xS.png, when
                     * a surface holds the displayed frame */
                    gs_gpu_display_native(0);
                    uint32_t *sp; int sw2, sh2;
                    if (gs_display(&sp, &sw2, &sh2) && sw2 > w) {
                        snprintf(name, sizeof name, "%s_%02d_x%d.png", argv[2], frame, gs_hw_scale());
                        write_png(name, sp, sw2, sh2);
                    }
                }
                printf("frame %d: %dx%d, %u transfers, %u prims, %u pixels, %.1f ms -> %s\n", frame, w, h,
                       transfers, g_gs_prims, g_gs_pixels, g_render_time * 1000, name);
                g_render_time = 0;
                extern uint64_t g_gs_cyc[4];
                printf("   Mcycles: sprites %.1f triangles %.1f uploads %.1f other %.1f\n", g_gs_cyc[0] / 1e6,
                       g_gs_cyc[1] / 1e6, g_gs_cyc[2] / 1e6, g_gs_cyc[3] / 1e6);
                for (int k = 0; k < 4; k++) g_gs_cyc[k] = 0;
            }
            /* GS_DEBUG: the end of each frame in the primitive listing (stderr), which stdout's
             * buffered "frame N" lines cannot mark */
            if (g_gs_debug) fprintf(stderr, "end of frame %d\n", frame);
            frame++;
            g_gs_prims = g_gs_pixels = 0;
            transfers = 0;
        } else if (type == 2) {
            p += 4;
        } else if (type == 3) {
            load_priv(p);
            p += 8192;
        } else {
            fprintf(stderr, "unknown packet %u\n", type);
            break;
        }
    }
    if (prof) { g_prof_stop = 1; WaitForSingleObject(prof, INFINITE); prof_dump(); }
    if (timing) {
        for (int k = 0; k < 5; k++) {   /* the last frames' queries are read 4 vblanks later: empty frames */
            gsm_tq_begin_batch(); gsm_tq_mark(1); gsm_tq_mark(2);
            gsm_tq_vblank();
        }
        printf("gpu busy %.3f ms, draw %.3f ms\n", g_busy_ms, g_draw_ms);
        printf("gpu by kind: exact/memory %.3f, hw draw %.3f, write-back %.3f, load %.3f, target copy %.3f ms\n",
               g_gs_gpu_kind_ms[0], g_gs_gpu_kind_ms[1], g_gs_gpu_kind_ms[2], g_gs_gpu_kind_ms[3], g_gs_gpu_kind_ms[4]);
    }
    const char *vout = getenv("GS_VRAM_OUT");
    if (vout) {
        if (g_gs_backend == 1) gs_gpu_to_cpu();
        else gs_flush();
        FILE *o = fopen(vout, "wb");
        if (!o || fwrite(g_gs_vram, 4, GS_VRAM_WORDS, o) != GS_VRAM_WORDS) { perror(vout); return 1; }
        fclose(o);
    }
    /* GS_TEX="tbp,tbw,psm,w,h" (hex tbp and psm): write that texture's raw
     * values (indices as grey, colours as is) to out_prefix_tex.png */
    const char *tex = getenv("GS_TEX");
    if (tex) {
        unsigned tbp, tbw, psm, w, h;
        if (sscanf(tex, "%x,%u,%x,%u,%u", &tbp, &tbw, &psm, &w, &h) == 5) {
            uint32_t *img = (uint32_t *)malloc((size_t)w * h * 4);
            for (unsigned y = 0; y < h; y++)
                for (unsigned x = 0; x < w; x++) {
                    uint32_t v = gs_debug_read(psm, tbp, tbw, x, y);
                    if (psm == 0x13) v = v * 0x010101u;
                    else if (psm == 0x14) v = (v * 17) * 0x010101u;
                    img[y * w + x] = v;
                }
            char name[512];
            snprintf(name, sizeof name, "%s_tex.png", argv[2]);
            write_png(name, img, (int)w, (int)h);
            printf("texture -> %s\n", name);
            if (getenv("GS_TEX_RAW")) {
                /* GS_TEX_RAW=1: also the raw values (indices, or colours with their alpha),
                 * little-endian uint32 per texel, row by row: out_prefix_tex.bin */
                for (unsigned y = 0; y < h; y++)
                    for (unsigned x = 0; x < w; x++) img[y * w + x] = gs_debug_read(psm, tbp, tbw, x, y);
                snprintf(name, sizeof name, "%s_tex.bin", argv[2]);
                FILE *o = fopen(name, "wb");
                if (o) { fwrite(img, 4, (size_t)w * h, o); fclose(o); }
            }
        }
    }
    if (hw) { extern void gs_hw_log_stats(void); gs_hw_log_stats(); }
    printf("total prims %u\n", g_gs_prims_total);
    return 0;
}
