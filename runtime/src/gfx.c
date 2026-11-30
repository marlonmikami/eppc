/* The game's graphics path into the GS, and the window.
 *
 *   DMA ch1 (VIF1) -> VIF1 -> VU1 -> XGKICK -> GIF PATH1 -> GS
 *   VIF1 DIRECT                         -> GIF PATH2 -> GS
 *   DMA ch2 (GIF) and the GIF FIFO        -> GIF PATH3 -> GS
 *
 * The GS privileged registers written by the game are mirrored into the
 * renderer; SIGNAL/FINISH latch in CSR and raise the GS interrupt unless IMR
 * masks them. Every vsync the displayed picture goes to a Win32 window
 * (GDI StretchDIBits: no extra libraries).
 */
#include <stdlib.h>
#include <windows.h>
#include "runtime.h"
#include "hw.h"
#include "gs.h"
#include "gif.h"
#include "vif.h"
#include "vu1.h"
#include "png.h"

const uint8_t *dma_ram_base(void) { return g_ram; }
const uint8_t *dma_spr_base(void) { return g_spr; }

/* ---- DMA channels ---------------------------------------------------------- */
static unsigned g_vif_dmas, g_gif_dmas;

static void path3_sink(const uint32_t *q, uint32_t qwc) {
    uint32_t done = 0;
    while (done < qwc) done += gif_transfer(3, q + done * 4, qwc - done);
}

static double g_gs_time;     /* host seconds spent in GIF/VIF/VU1/GS work */

static void dma_vif1(int ch) {
    double t0 = host_seconds();
    uint32_t chcr = *dma_reg(ch, 0x00), madr = *dma_reg(ch, 0x10), qwc = *dma_reg(ch, 0x20) & 0xFFFF;
    uint32_t tadr = *dma_reg(ch, 0x30);
    g_vif_dmas++;
    static int logged;
    if (logged++ < 5) ep_log("gfx", "VIF1 DMA chcr %08x madr %08x qwc %x tadr %08x", chcr, madr, qwc, tadr);
    if (chcr & 1)           /* DIR 1: from memory; to memory (VIF1 readback) is not modelled */
        dma_run_chain(chcr, madr, qwc, tadr, 1, vif1_write);
    *dma_reg(ch, 0x20) = 0;
    g_gs_time += host_seconds() - t0;
    dma_complete(ch);
}

static void dma_gif(int ch) {
    uint32_t chcr = *dma_reg(ch, 0x00), madr = *dma_reg(ch, 0x10), qwc = *dma_reg(ch, 0x20) & 0xFFFF;
    uint32_t tadr = *dma_reg(ch, 0x30);
    g_gif_dmas++;
    static int logged;
    if (logged++ < 5) ep_log("gfx", "GIF DMA chcr %08x madr %08x qwc %x tadr %08x", chcr, madr, qwc, tadr);
    double t0 = host_seconds();
    dma_run_chain(chcr, madr, qwc, tadr, 0, path3_sink);
    g_gs_time += host_seconds() - t0;
    *dma_reg(ch, 0x20) = 0;
    dma_complete(ch);
}

static void fifo(uint32_t a, U128 v) {
    if (a >= 0x10005000 && a < 0x10006000) vif1_write(v.uw, 1);
    else if (a >= 0x10006000 && a < 0x10007000) path3_sink(v.uw, 1);
}

/* ---- privileged registers and events ----------------------------------------- */
static void priv_write(uint32_t off, uint64_t v) {
    GsPriv *p = &g_gs_priv_regs;
    switch (off) {
    case 0x00: p->pmode = v; break;
    case 0x10: p->smode1 = v; break;
    case 0x20: p->smode2 = v; break;
    case 0x70: if (p->dispfb1 != v) gs_frame_flip(); p->dispfb1 = v; break;
    case 0x80: p->display1 = v; break;
    case 0x90: if (p->dispfb2 != v) gs_frame_flip(); p->dispfb2 = v; break;
    case 0xA0: p->display2 = v; break;
    case 0xE0: p->bgcolor = v; break;
    case 0x1010: p->imr = v; break;
    default: break;
    }
}

static unsigned g_gs_events[3];

/* how long after a SIGNAL/FINISH write the GS interrupt is raised (EP_GS_IRQ_DELAY ms) */
static double g_gs_irq_delay = 0.0005;

static void gs_event(int ev) {
    g_gs_events[ev]++;
    {
        int hw_timeline(void);
        if (ev == 1 && hw_timeline()) ep_log("tl", "%.6f FINISH written", host_seconds());
    }
    /* CSR bit and IMR mask bit for SIGNAL (0) / FINISH (1) / LABEL (none) */
    if (ev == 2) return;
    uint32_t bit = 1u << ev;
    hw_gs_csr_set(bit);
    /* IMR is set through the GsPutIMR syscall */
    static int off = -1;
    if (off < 0) {
        off = getenv("EP_NO_GS_IRQ") != NULL;
        if (getenv("EP_GS_IRQ_DELAY")) g_gs_irq_delay = atof(getenv("EP_GS_IRQ_DELAY")) / 1000.0;
    }
    /* the GS reports FINISH once it has drawn what came before: a few
     * milliseconds after the DMA that carried it, not during it */
    if (!off && !(gs_imr & (0x100u << ev))) hw_raise_intc_later(INTC_GS, g_gs_irq_delay);
}

/* ---- the window ----------------------------------------------------------------- */
static HWND g_wnd;
static int g_quit;

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CLOSE: g_quit = 1; DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    default: return DefWindowProcA(h, m, w, l);
    }
}

static void window_open(void) {
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.lpszClassName = "EternalPoisonPC";
    RegisterClassA(&wc);
    RECT r = {0, 0, 1280, 896};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_wnd = CreateWindowA(wc.lpszClassName, "Eternal Poison", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT,
                          CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
}

static unsigned g_black_presents, g_presents;
static void present(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    if (g_quit) { ep_log("gfx", "window closed"); exit(0); }
    /* the picture as of this vblank is captured in GS queue order; show the
     * newest capture (the EE does not wait for the GS) */
    gs_display_request();
    uint32_t *px; int w, h;
    if (!gs_display_lock(&px, &w, &h)) return;
    {
        /* count presented frames that are (almost) entirely black */
        uint32_t lit = 0;
        for (int k = 0; k < w * h; k += 97) lit |= px[k] & 0xF0F0F0u;
        g_black_presents += !lit;
        g_presents++;
    }
    if (!g_wnd) { gs_display_unlock(); return; }
    /* the GS writes RGBA (0xAABBGGRR); GDI wants BGRA */
    static uint32_t *bgra;
    static int cap;
    if (w * h > cap) { cap = w * h; bgra = (uint32_t *)realloc(bgra, (size_t)cap * 4); }
    for (int k = 0; k < w * h; k++) {
        uint32_t c = px[k];
        bgra[k] = (c & 0xFF00FF00u) | ((c & 0xFF) << 16) | ((c >> 16) & 0xFF);
    }
    gs_display_unlock();
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    RECT rc;
    GetClientRect(g_wnd, &rc);
    HDC dc = GetDC(g_wnd);
    StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, w, h, bgra, &bi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(g_wnd, dc);
}

/* EP_SHOT="12,20.5": save the displayed picture at those seconds (shot_N.png) */
static void screenshots(void) {
    static double times[16];
    static int n = -1, next;
    if (n < 0) {
        n = 0;
        const char *e = getenv("EP_SHOT");
        while (e && *e && n < 16) {
            char *end;
            times[n++] = strtod(e, &end);
            e = *end == ',' ? end + 1 : end;
            if (end == e && *e != 0) break;
        }
    }
    if (next >= n || host_seconds() < times[next]) return;
    uint32_t *px; int w, h;
    {   /* also the two frame buffers as stored, for diagnosis */
        static uint32_t img[640 * 448];
        for (int fbk = 0; fbk < 2; fbk++) {
            for (int y = 0; y < 448; y++)
                for (int x = 0; x < 640; x++)
                    img[y * 640 + x] = gs_debug_read(0, fbk ? 0x1400 : 0, 10, (uint32_t)x, (uint32_t)y) | 0xFF000000u;
            char fn[64];
            snprintf(fn, sizeof fn, "shot_%d_fb%d.png", next, fbk);
            write_png(fn, img, 640, 448);
        }
        ep_log("gfx", "display: PMODE %llx DISPFB2 %llx DISPLAY2 %llx DISPFB1 %llx DISPLAY1 %llx",
               (unsigned long long)g_gs_priv_regs.pmode, (unsigned long long)g_gs_priv_regs.dispfb2,
               (unsigned long long)g_gs_priv_regs.display2, (unsigned long long)g_gs_priv_regs.dispfb1,
               (unsigned long long)g_gs_priv_regs.display1);
    }
    /* the newest captured picture: what the window shows */
    if (gs_display_lock(&px, &w, &h)) {
        char name[64];
        snprintf(name, sizeof name, "shot_%d.png", next);
        write_png(name, px, w, h);
        gs_display_unlock();
        ep_log("gfx", "screenshot %s (%dx%d)", name, w, h);
    }
    next++;
}

/* EP_DUMP_RAM="3,6": write EE RAM to ram_N.bin at those seconds (to compare with savestates) */
static void ram_dumps(void) {
    static double times[16];
    static int n = -1, next;
    if (n < 0) {
        n = 0;
        const char *e = getenv("EP_DUMP_RAM");
        while (e && *e && n < 16) {
            char *end;
            times[n++] = strtod(e, &end);
            if (end == e) break;
            e = *end == ',' ? end + 1 : end;
        }
    }
    if (next >= n || host_seconds() < times[next]) return;
    char name[64];
    snprintf(name, sizeof name, "ram_%d.bin", next);
    FILE *f = fopen(name, "wb");
    if (f) { fwrite(g_ram, 1, 0x02000000, f); fclose(f); }
    ep_log("gfx", "EE RAM -> %s", name);
    next++;
}

/* frame rates, once a second, in the window title (and the log with EP_FPS=1):
 * vblanks per second, game frames (display buffer flips) and frames drawn and shown */
static void fps_counter(void) {
    extern volatile LONG g_gs_new_frames_shown;
    static double t0;
    static unsigned vblanks, flips;
    static uint64_t last_fb = ~0ull;
    static LONG shown0;
    static int log_fps = -1;
    if (log_fps < 0) log_fps = getenv("EP_FPS") != NULL;
    uint64_t fb = g_gs_priv_regs.dispfb2 ^ (g_gs_priv_regs.dispfb1 << 1);
    if (fb != last_fb) { flips++; last_fb = fb; }
    vblanks++;
    double now = host_seconds();
    if (t0 == 0) { t0 = now; shown0 = g_gs_new_frames_shown; return; }
    if (now - t0 < 1.0) return;
    double dt = now - t0;
    LONG shown = g_gs_new_frames_shown;
    char title[128];
    snprintf(title, sizeof title, "Eternal Poison  |  %.0f Hz  |  game %.0f fps  |  drawn %.0f fps", vblanks / dt,
             flips / dt, (shown - shown0) / dt);
    if (g_wnd) SetWindowTextA(g_wnd, title);
    if (log_fps) ep_log("fps", "%s", title + 17);
    t0 = now; vblanks = flips = 0; shown0 = shown;
}

static void vsync(void) {
    ram_dumps();
    static double exit_after = -2;
    if (exit_after == -2) exit_after = getenv("EP_EXIT_AFTER") ? atof(getenv("EP_EXIT_AFTER")) : -1;
    if (exit_after > 0 && host_seconds() >= exit_after) { ep_log("gfx", "EP_EXIT_AFTER reached"); exit(0); }
    static long debug_frame = -2;
    static long vs;
    if (debug_frame == -2) debug_frame = getenv("EP_GS_DEBUG_FRAME") ? atol(getenv("EP_GS_DEBUG_FRAME")) : -1;
    vs++;
    g_gs_debug = vs == debug_frame || vs == debug_frame + 1 ? 2 : 0;
    extern int g_vif_trace;
    static int vif_env = -1;
    if (vif_env < 0) vif_env = getenv("EP_TRACE_VIF") != NULL;
    g_vif_trace = vif_env || g_gs_debug;
    /* EP_DISPLAY_LOG="from,to" (seconds): each vsync's displayed buffer and its mean brightness */
    static double dl_from = -2, dl_to;
    if (dl_from == -2) {
        dl_from = -1;
        if (getenv("EP_DISPLAY_LOG")) sscanf(getenv("EP_DISPLAY_LOG"), "%lf,%lf", &dl_from, &dl_to);
    }
    double now_dl = host_seconds();
    if (dl_from >= 0 && now_dl >= dl_from && now_dl <= dl_to) {
        uint32_t *px; int w, h;
        if (gs_display(&px, &w, &h)) {
            uint64_t sum = 0;
            for (int k = 0; k < w * h; k++) sum += (px[k] & 0xFF) + ((px[k] >> 8) & 0xFF) + ((px[k] >> 16) & 0xFF);
            static uint32_t last_prims;
            static unsigned last_vif, last_gif;
            ep_log("display", "vsync %ld DISPFB2 %04x mean %.1f prims %u finish %u vif1 %u gif %u", vs,
                   (unsigned)(g_gs_priv_regs.dispfb2 & 0x1FF), (double)sum / (3.0 * w * h), g_gs_prims - last_prims,
                   g_gs_events[1], g_vif_dmas - last_vif, g_gif_dmas - last_gif);
            last_vif = g_vif_dmas; last_gif = g_gif_dmas;
            last_prims = g_gs_prims;
        }
    }
    present();
    fps_counter();
    screenshots();
    static uint64_t frames;
    if (++frames % 300 == 0) {
        static double last_t, last_gs;
        double now = host_seconds();
        extern uint64_t g_gs_flush_cycles, g_gs_flushes;
        ep_log("perf", "last 300 vsyncs: %.0f%% of the time in graphics; %llu waits for the GS workers, %.0f Mcycles",
               100.0 * (g_gs_time - last_gs) / (now - last_t), (unsigned long long)g_gs_flushes, g_gs_flush_cycles / 1e6);
        g_gs_flushes = g_gs_flush_cycles = 0;
        extern uint32_t g_gs_skipped_prims;
        if (g_presents) ep_log("perf", "presented %u frames, %u black; %u primitives skipped (GS behind)", g_presents,
                               g_black_presents, g_gs_skipped_prims);
        g_gs_skipped_prims = 0;
        {
            void gs_worker_stats(char *out, size_t n);
            char ws[512];
            gs_worker_stats(ws, sizeof ws);
            ep_log("perf", "GS %s", ws);
        }
        g_presents = g_black_presents = 0;
        last_t = now; last_gs = g_gs_time;
    }
    if (frames % 300 == 0)
        ep_log("gfx", "%llu vsyncs, %u primitives and %u pixels in the last frame, %llu VU1 steps, "
               "%u VIF1 / %u GIF DMAs so far, GS events S/F/L %u/%u/%u IMR %llx, PMODE %llx DISPFB1 %llx",
               (unsigned long long)frames, g_gs_prims, g_gs_pixels, (unsigned long long)vu1_steps(), g_vif_dmas,
               g_gif_dmas, g_gs_events[0], g_gs_events[1], g_gs_events[2], (unsigned long long)hw_gs_priv64(0x1010),
               (unsigned long long)g_gs_priv_regs.pmode, (unsigned long long)g_gs_priv_regs.dispfb1);
    g_gs_prims = g_gs_pixels = 0;
    /* EP_WATCH="487d48,4f1000": print those guest words every 300 vsyncs */
    static const char *watch = (const char *)1;
    if (watch == (const char *)1) watch = getenv("EP_WATCH");
    if (watch && frames % 300 == 0) {
        char line[512]; int n = 0;
        const char *w = watch;
        while (*w && n < 480) {
            char *end;
            uint32_t a = (uint32_t)strtoul(w, &end, 16);
            n += snprintf(line + n, sizeof line - (size_t)n, " [%08x]=%08x", a, ld32(a));
            w = *end == ',' ? end + 1 : end;
            if (end == w && *w) break;
        }
        ep_log("watch", "%s", line);
    }
}

extern int g_vif_trace;

void gfx_init(void) {
    g_vif_trace = getenv("EP_TRACE_VIF") != NULL;
    gs_reset();
    gif_reset();
    vif1_reset();
    vu1_reset();
    dma_handlers[DMA_VIF1] = dma_vif1;
    dma_handlers[DMA_GIF] = dma_gif;
    fifo_hook = fifo;
    gs_priv_hook = priv_write;
    gs_event_hook = gs_event;
    vsync_hook = vsync;
    if (!getenv("EP_HEADLESS")) window_open();
}
