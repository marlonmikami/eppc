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
#include <xmmintrin.h>
#include "runtime.h"
#include "movie.h"
#include "texmap.h"
#include "game_info.h"
#include "frame_prof.h"
#include "gfxrec.h"
#include "watchdog.h"
#include "hw.h"
#include "gs.h"
#include "overlay.h"
#include "gif.h"
#include "vif.h"
#include "vu1.h"
#include "png.h"
#include "d3d.h"
#include "gs_gpu.h"
#include "gs_internal.h"
#include "perf_hud.h"
#include "thread_check.h"

const uint8_t *dma_ram_base(void) { return g_ram; }
const uint8_t *dma_spr_base(void) { return g_spr; }

/* ---- DMA channels ---------------------------------------------------------- */
static unsigned g_vif_dmas, g_gif_dmas;

static void path3_sink(const uint32_t *q, uint32_t qwc) {
    uint32_t done = 0;
    while (done < qwc) done += gif_transfer(3, q + done * 4, qwc - done);
}

static double g_gs_time;     /* host seconds spent in GIF/VIF/VU1/GS work */

/* ---- processing: where the VIF1/GIF/GS side receives its work ----------------
 * Called on the thread that does the graphics work (the EE thread, or the
 * feed thread with EP_ASYNC_GS); the stream recorder (gfxrec.h,
 * EP_GFX_RECORD) sits here, so a recording looks the same in both modes. */
static void flip_cb(void *arg);
static void display_cb(void *arg);
static void proc_vif1(const uint32_t *q, uint32_t qwc) {
    TC_ON(TC_GFX);
    if (g_gfxrec_on) gfxrec_item(GFXREC_VIF1, q, qwc * 16, 0);
    vif1_write(q, qwc);
    if (g_gfxrec_on) gfxrec_digest();
}
static void proc_path3(const uint32_t *q, uint32_t qwc) {
    TC_ON(TC_GFX);
    if (g_gfxrec_on) gfxrec_item(GFXREC_PATH3, q, qwc * 16, 0);
    path3_sink(q, qwc);
    if (g_gfxrec_on) gfxrec_digest();
}
static void proc_call(void (*fn)(void *), void *arg) {
    TC_ON(TC_GFX);
    if (g_gfxrec_on)
        gfxrec_item(GFXREC_CALL, NULL, 0, fn == flip_cb ? GFXREC_CALL_FLIP : fn == display_cb ? GFXREC_CALL_DISPLAY : GFXREC_CALL_OTHER);
    fn(arg);
    if (g_gfxrec_on) gfxrec_digest();
}

/* ---- the graphics feed thread --------------------------------------------------
 * As on the PS2, VIF1/VU1/GIF/GS work runs beside the EE: DMA kicks copy the
 * chain's data into a ring and complete at once; a thread runs VIF1 (and
 * the VU1 programs it starts), the GIF paths and the GS front end. EE-side
 * events that must stay in order with that work (display buffer flips,
 * display captures, diagnostics) travel through the same ring as calls.
 * EP_ASYNC_GS=1 enables it (default: on the EE thread). */
enum { FEED_WRAP = 0, FEED_VIF1 = 1, FEED_PATH3 = 3, FEED_CALL = 9 };
#define FEED_SIZE (8u << 20)
static uint8_t *g_feed;
static volatile uint64_t g_feed_w, g_feed_r;      /* bytes written / consumed (ever) */
static volatile LONG g_feed_sleeping;
static int g_async = 0;
/* The graphics API context (Direct3D 11's immediate context; a Vulkan queue
 * alike) is not thread-safe: with the feed thread (EP_ASYNC_GS) it draws
 * (GPU GS) while the EE thread presents. The feed thread
 * holds this while it works on an item, the EE thread while it presents. Never
 * hold it while waiting for the feed thread (feed_put, feed_drain). */
static SRWLOCK g_gpu_lock = SRWLOCK_INIT;
/* its holder is tracked for the thread checker (thread_check.h, TC_GPU) */
static void gpu_lock(void) { AcquireSRWLockExclusive(&g_gpu_lock); TC_LOCK(&g_tc_gpu); }
static void gpu_unlock(void) { TC_UNLOCK(&g_tc_gpu); ReleaseSRWLockExclusive(&g_gpu_lock); }

static void path3_sink(const uint32_t *q, uint32_t qwc);

static uint64_t g_feed_wait_cyc, g_feed_busy_cyc, g_feed_maxfill;
/* EP_FEED_CHECK=1 (diagnosis): every item carries a checksum of its bytes,
 * verified by the feed thread before use (ring corruption) */
static int g_feed_check = -1, g_feed_serial = -1;
/* EP_FEED_INLINE=1 (diagnosis): the ring is used, but its items are processed
 * at once on the EE thread (no feed thread): the ring path without threads */
static int g_feed_inline = -1;
static int feed_process_one(void);
static uint32_t feed_sum(const uint8_t *p, uint32_t n) {
    uint32_t h = 2166136261u;
    for (uint32_t k = 0; k < n; k++) { h ^= p[k]; h *= 16777619u; }
    return h;
}
/* Every item: header {kind | sequence << 8, bytes stored, bytes used, source}.
 * The sequence lets the feed thread check it reads exactly the next item
 * written (a ring bookkeeping error shows as a gap, not as garbage data);
 * source is where VIF1/GIF data came from in EE memory (diagnosis), or the
 * checksum with EP_FEED_CHECK. */
static uint32_t g_feed_seq_w, g_feed_seq_r;
static volatile LONG g_feed_drainers;        /* threads sleeping in feed_drain */
static volatile uint32_t g_feed_item_seq, g_feed_item_src;   /* the item being processed */
/* vif.c: where the data being parsed came from (a bad command names it) */
static void feed_item_context(char *out, size_t n) {
    snprintf(out, n, "feed item %u from EE %08x", g_feed_item_seq, g_feed_item_src);
}
static uint32_t feed_source(const void *p) {
    uintptr_t q = (uintptr_t)p, ram = (uintptr_t)g_ram, spr = (uintptr_t)g_spr;
    if (q >= ram && q < ram + 0x02000000) return (uint32_t)(q - ram);
    if (q >= spr && q < spr + 0x4000) return 0x70000000u | (uint32_t)(q - spr);
    return 0xFFFFFFFFu;             /* a local copy (FIFO write, DMA tag's VIF codes) */
}
static void feed_put(uint32_t type, const void *a, uint32_t na, const void *b, uint32_t nb) {
    uint32_t need = 16 + ((na + nb + 15) & ~15u);
    uint64_t t0 = __builtin_ia32_rdtsc();
    for (int tries = 0;; tries++) {
        uint64_t w = g_feed_w, r = __atomic_load_n(&g_feed_r, __ATOMIC_ACQUIRE);
        uint32_t off = (uint32_t)(w % FEED_SIZE), to_end = FEED_SIZE - off;
        uint32_t want = need + (to_end < need ? to_end : 0);
        if (w + want - r <= FEED_SIZE) {
            if (to_end < need) {           /* not enough room before the end: wrap */
                uint32_t hdr[4] = {FEED_WRAP, to_end, 0, 0};
                memcpy(g_feed + off, hdr, to_end < 16 ? to_end : 16);
                w += to_end;
                off = 0;
            }
            uint32_t hdr[4] = {type | (g_feed_seq_w++ << 8), na + nb, na, type == FEED_CALL ? 0 : feed_source(a)};
            if (na) memcpy(g_feed + off + 16, a, na);
            if (nb) memcpy(g_feed + off + 16 + na, b, nb);
            if (g_feed_check > 0) hdr[3] = feed_sum(g_feed + off + 16, na);
            memcpy(g_feed + off, hdr, 16);
            __atomic_store_n(&g_feed_w, w + need, __ATOMIC_RELEASE);
            if (g_feed_sleeping) WakeByAddressAll((void *)&g_feed_w);
            if (tries) { uint64_t dw = __builtin_ia32_rdtsc() - t0; g_feed_wait_cyc += dw; g_perf_ee_wait_cyc += dw; FP_POP(); }
            /* EP_FEED_SERIAL=1 (diagnosis): wait until the feed thread has done
             * this item: the work stays on that thread but never overlaps the EE */
            if (g_feed_inline > 0) { while (feed_process_one()) {} }
            else if (g_feed_serial > 0)
                while (__atomic_load_n(&g_feed_r, __ATOMIC_ACQUIRE) < w + need) SwitchToThread();
            if (w + need - r > g_feed_maxfill) g_feed_maxfill = w + need - r;
            return;
        }
        if (!tries) {                   /* the ring is full: the feed thread is behind */
            static int fp_cat = -1;
            if (fp_cat < 0) fp_cat = frame_prof_category("feed_full");
            FP_PUSH(fp_cat);
        }
        SwitchToThread();
    }
}

/* VIF1 data travels with the 16 bytes that follow it in memory: the
 * unpacker can read that far past the end (V3: the last vector's W, a
 * hardware quirk) and must see the same bytes as without the feed thread, not
 * whatever is next in the ring (possibly being written at that moment) */
static void feed_vif1(const uint32_t *q, uint32_t qwc) { feed_put(FEED_VIF1, q, qwc * 16, q + qwc * 4, 16); }
static void feed_path3(const uint32_t *q, uint32_t qwc) { feed_put(FEED_PATH3, q, qwc * 16, NULL, 0); }
static void feed_call(void (*fn)(void *), void *arg) {
    void *p[2] = {(void *)fn, arg};
    feed_put(FEED_CALL, p, sizeof p, NULL, 0);
}

/* ---- the GS thread ([Video] gs_thread, EP_GS_SPLIT) --------------------------------------------------
 * The feed thread's work in two: it runs VIF1 and the VU1 programs; what goes to the GS (the
 * GIF's three paths: XGKICK, VIF1 DIRECT, GIF DMA) and the ordered calls (display flip,
 * display registers) go on in this queue, in their order, to the GS thread, which runs the GIF,
 * the GS front end and the renderer (with g_gpu_lock). On the PS2 VU1 and the GS work side by
 * side too. The feed thread needs only how much of each transfer a path takes (gif.c follows
 * the tags for that); nothing comes back. feed_drain waits for both. */
enum { GSQ_WRAP = 0, GSQ_GIF = 1, GSQ_CALL = 2 };
#define GSQ_SIZE (8u << 20)
static uint8_t *g_gsq;
static volatile uint64_t g_gsq_w, g_gsq_r;
static volatile LONG g_gsq_sleeping;
static int g_split;
static uint64_t g_gsq_full_cyc;                 /* the feed thread waited for room */
static uint64_t g_gsq_lock_cyc, g_gsq_call_cyc, g_gsq_call_n;   /* the GS thread waited for the GPU lock; its calls */
extern uint64_t g_perf_gs_cyc;                  /* the GS thread's work (perf_hud.c) */
uint64_t g_perf_gs_cyc;
extern int g_gif_split;
extern void (*gif_split_hook)(int path, const void *data, uint32_t qwc);
uint32_t gif_execute(int path, const void *data, uint32_t qwc);

static void gsq_put(uint32_t kind, uint32_t arg, const void *a, uint32_t na) {
    uint32_t need = 16 + ((na + 15) & ~15u);
    uint64_t t0 = 0;
    for (int tries = 0;; tries++) {
        uint64_t w = g_gsq_w, r = __atomic_load_n(&g_gsq_r, __ATOMIC_ACQUIRE);
        uint32_t off = (uint32_t)(w % GSQ_SIZE), to_end = GSQ_SIZE - off;
        uint32_t want = need + (to_end < need ? to_end : 0);
        if (w + want - r <= GSQ_SIZE) {
            if (to_end < need) {
                uint32_t hdr[4] = {GSQ_WRAP, 0, 0, 0};
                memcpy(g_gsq + off, hdr, to_end < 16 ? to_end : 16);
                w += to_end;
                off = 0;
            }
            uint32_t hdr[4] = {kind, arg, na, 0};
            if (na) memcpy(g_gsq + off + 16, a, na);
            memcpy(g_gsq + off, hdr, 16);
            __atomic_store_n(&g_gsq_w, w + need, __ATOMIC_RELEASE);
            if (g_gsq_sleeping) WakeByAddressAll((void *)&g_gsq_w);
            if (tries) g_gsq_full_cyc += __builtin_ia32_rdtsc() - t0;
            return;
        }
        if (!tries) t0 = __builtin_ia32_rdtsc();
        SwitchToThread();
    }
}
static void gsq_gif(int path, const void *data, uint32_t qwc) { gsq_put(GSQ_GIF, (uint32_t)path, data, qwc * 16); }

static int gsq_process_one(void) {
    uint64_t r = g_gsq_r;
    uint64_t w = __atomic_load_n(&g_gsq_w, __ATOMIC_ACQUIRE);
    if (r == w) return 0;
    uint32_t off = (uint32_t)(r % GSQ_SIZE), hdr[4];
    if (GSQ_SIZE - off < 16) { __atomic_store_n(&g_gsq_r, r + (GSQ_SIZE - off), __ATOMIC_RELEASE); return 1; }
    memcpy(hdr, g_gsq + off, 16);
    if (hdr[0] == GSQ_WRAP) { __atomic_store_n(&g_gsq_r, r + (GSQ_SIZE - off), __ATOMIC_RELEASE); return 1; }
    const uint8_t *data = g_gsq + off + 16;
    uint64_t c0 = __builtin_ia32_rdtsc();
    gpu_lock();
    uint64_t c1 = __builtin_ia32_rdtsc();
    g_gsq_lock_cyc += c1 - c0;
    if (hdr[0] == GSQ_GIF) gif_execute((int)hdr[1], data, hdr[2] / 16);
    else if (hdr[0] == GSQ_CALL) {
        g_gsq_call_n++;
        void *p[2];
        memcpy(p, data, sizeof p);
        ((void (*)(void *))p[0])(p[1]);
    }
    uint64_t c2 = __builtin_ia32_rdtsc();
    if (hdr[0] != GSQ_GIF) g_gsq_call_cyc += c2 - c1;
    gpu_unlock();
    g_perf_gs_cyc += c2 - c0;
    __atomic_store_n(&g_gsq_r, r + 16 + ((hdr[2] + 15) & ~15u), __ATOMIC_SEQ_CST);
    if (g_feed_drainers) WakeByAddressAll((void *)&g_gsq_r);
    return 1;
}

static DWORD WINAPI gsq_thread(LPVOID arg) {
    (void)arg;
    tc_thread(TC_GFX, "GS");
    { void prof_target_this_thread(const char *who); prof_target_this_thread("gs"); }
    _mm_setcsr(_mm_getcsr() | 0x8040);
    frame_prof_thread("gs", "idle");
    wd_register_thread("GS");
    for (;;) {
        if (gsq_process_one()) continue;
        uint64_t r = g_gsq_r;
        int spins = 0;
        while (__atomic_load_n(&g_gsq_w, __ATOMIC_ACQUIRE) == r && spins < 20000) { __builtin_ia32_pause(); spins++; }
        if (__atomic_load_n(&g_gsq_w, __ATOMIC_ACQUIRE) != r) continue;
        InterlockedIncrement(&g_gsq_sleeping);
        if (__atomic_load_n(&g_gsq_w, __ATOMIC_SEQ_CST) == r) {
            uint64_t seen = r;
            WaitOnAddress((volatile void *)&g_gsq_w, &seen, sizeof seen, 20);
        }
        InterlockedDecrement(&g_gsq_sleeping);
    }
    return 0;
}

/* processes the oldest item of the ring, if any (returns 0 when empty) */
static int g_fp_work = -1;
static int feed_process_one(void) {
    uint64_t r = g_feed_r;
    uint64_t w = __atomic_load_n(&g_feed_w, __ATOMIC_ACQUIRE);
    if (r == w) return 0;
    uint32_t off = (uint32_t)(r % FEED_SIZE);
    uint32_t hdr[4];
    memcpy(hdr, g_feed + off, FEED_SIZE - off < 16 ? FEED_SIZE - off : 16);
    if (FEED_SIZE - off < 16 || hdr[0] == FEED_WRAP) {
        __atomic_store_n(&g_feed_r, r + (FEED_SIZE - off), __ATOMIC_RELEASE);
        return 1;
    }
    const uint8_t *data = g_feed + off + 16;
    uint32_t kind = hdr[0] & 0xFF, seq = hdr[0] >> 8;
    if (seq != (g_feed_seq_r & 0xFFFFFFu) || (kind != FEED_VIF1 && kind != FEED_PATH3 && kind != FEED_CALL) ||
        hdr[2] > hdr[1] || hdr[1] > FEED_SIZE) {
        static int told;
        if (told++ < 5)
            ep_log("feed", "RING ERROR at item %u: header %08x %08x %08x %08x (kind %u seq %u) at offset %u, r %llu w %llu",
                   g_feed_seq_r, hdr[0], hdr[1], hdr[2], hdr[3], kind, seq, off, (unsigned long long)r, (unsigned long long)w);
    }
    g_feed_seq_r++;
    g_feed_item_seq = g_feed_seq_r - 1;
    g_feed_item_src = hdr[3];
    if (g_feed_check > 0 && kind != FEED_CALL) {
        static uint64_t items, bad;
        items++;
        if (feed_sum(data, hdr[2]) != hdr[3] && bad++ < 10)
            ep_log("feed", "item %llu (kind %u, %u bytes at ring offset %u) CORRUPT: checksum %08x, written %08x",
                   (unsigned long long)items, hdr[0], hdr[2], off, feed_sum(data, hdr[2]), hdr[3]);
    }
    uint64_t c0 = __builtin_ia32_rdtsc();
    if (g_fp_work < 0) g_fp_work = frame_prof_category("vif1_dma");   /* exclusive of the VU1 runs and kicks inside */
    FP_PUSH(g_fp_work);
    if (!g_split) gpu_lock();           /* split: only the GS thread uses the GPU */
    switch (kind) {
    case FEED_VIF1: proc_vif1((const uint32_t *)data, hdr[2] / 16); break;
    case FEED_PATH3: proc_path3((const uint32_t *)data, hdr[2] / 16); break;
    case FEED_CALL: {
        void *p[2];
        memcpy(p, data, sizeof p);
        if (g_split) gsq_put(GSQ_CALL, 0, p, sizeof p);
        else proc_call((void (*)(void *))p[0], p[1]);
        break;
    }
    default: break;
    }
    if (!g_split) gpu_unlock();
    FP_POP();
    uint64_t busy = __builtin_ia32_rdtsc() - c0;
    g_feed_busy_cyc += busy;
    g_perf_feed_cyc += busy;
    __atomic_store_n(&g_feed_r, r + 16 + ((hdr[1] + 15) & ~15u), __ATOMIC_SEQ_CST);
    if (g_feed_drainers) WakeByAddressAll((void *)&g_feed_r);     /* an EE thread waits in feed_drain */
    return 1;
}

static DWORD WINAPI feed_thread(LPVOID arg) {
    tc_thread(TC_GFX, "graphics feed");
    (void)arg;
    _mm_setcsr(_mm_getcsr() | 0x8040);      /* flush-to-zero + denormals-are-zero, as the EE */
    { void prof_target_this_thread(const char *who); prof_target_this_thread("feed"); }
    frame_prof_thread("feed", "idle");
    wd_register_thread("graphics feed");
    for (;;) {
        if (feed_process_one()) continue;
        uint64_t r = g_feed_r;
        int spins = 0;
        while (__atomic_load_n(&g_feed_w, __ATOMIC_ACQUIRE) == r && spins < 20000) { __builtin_ia32_pause(); spins++; }
        if (__atomic_load_n(&g_feed_w, __ATOMIC_ACQUIRE) != r) continue;
        InterlockedIncrement(&g_feed_sleeping);
        if (__atomic_load_n(&g_feed_w, __ATOMIC_SEQ_CST) == r) {
            uint64_t seen = r;
            WaitOnAddress((volatile void *)&g_feed_w, &seen, sizeof seen, 20);
        }
        InterlockedDecrement(&g_feed_sleeping);
    }
    return 0;
}

/* runs fn(arg) in order with the graphics work (at once when synchronous) */
static void gfx_ordered(void (*fn)(void *), void *arg) {
    if (g_async) feed_call(fn, arg); else proc_call(fn, arg);
}

/* waits until the feed thread has done everything queued so far */
static void feed_drain(void) {
    if (!g_async) return;
    uint64_t w = g_feed_w;
    if (__atomic_load_n(&g_feed_r, __ATOMIC_ACQUIRE) >= w &&
        (!g_split || __atomic_load_n(&g_gsq_r, __ATOMIC_ACQUIRE) >= __atomic_load_n(&g_gsq_w, __ATOMIC_ACQUIRE))) return;
    static int fp_cat = -1;
    if (fp_cat < 0) fp_cat = frame_prof_category("feed_drain");
    FP_PUSH(fp_cat);
    /* sleep, do not spin: a spinning EE thread on the feed thread's core
     * twin (SMT) slows the feed thread down by a third. The feed thread
     * wakes us when it advances (feed_process_one). */
    uint64_t t0 = __builtin_ia32_rdtsc();
    InterlockedIncrement(&g_feed_drainers);
    for (;;) {
        uint64_t r = __atomic_load_n(&g_feed_r, __ATOMIC_SEQ_CST);
        if (r >= w) break;
        WaitOnAddress((volatile void *)&g_feed_r, &r, sizeof r, 2);
    }
    if (g_split) {                      /* and what it passed on to the GS thread */
        uint64_t gw = __atomic_load_n(&g_gsq_w, __ATOMIC_SEQ_CST);
        for (;;) {
            uint64_t r = __atomic_load_n(&g_gsq_r, __ATOMIC_SEQ_CST);
            if (r >= gw) break;
            WaitOnAddress((volatile void *)&g_gsq_r, &r, sizeof r, 2);
        }
    }
    InterlockedDecrement(&g_feed_drainers);
    g_perf_ee_wait_cyc += __builtin_ia32_rdtsc() - t0;
    FP_POP();
}

/* The EE thread does graphics work itself (screenshots, GS dumps): once the
 * feed thread has done everything queued, it is idle until the EE queues more,
 * so the work and the graphics API context are the EE thread's meanwhile. For
 * the thread checker (thread_check.h) the EE thread then has the graphics role;
 * gfx_return gives it back. */
static unsigned gfx_borrow(void) { feed_drain(); return tc_borrow(TC_GFX); }
static void gfx_return(unsigned saved) { tc_return(saved); }

/* the EE reads or writes VU1 memory directly: finish the queued VU1 work first */
static void vu1_access_sync(void) {
    static unsigned n;
    if (n++ < 3) ep_log("gfx", "EE accesses VU1 memory directly (waits for the feed thread)");
    feed_drain();
}

/* At each vblank: the graphics work may lag the EE by at most N frames
 * (EP_FEED_FRAMES, default 1), as on the PS2 where a frame's drawing overlaps
 * the next frame's game logic and no more. Without a bound the ring lets the
 * game run several frames ahead of the picture (input lag). */
static void feed_frame_bound(void) {
    if (!g_async) return;
    static int frames = -1;
    static uint64_t marks[8];
    static unsigned n;
    if (frames < 0) {
        frames = getenv("EP_FEED_FRAMES") ? atoi(getenv("EP_FEED_FRAMES")) : 0;   /* the vblank sync bounds it */
        if (frames < 0) frames = 0;
        if (frames > 7) frames = 7;
    }
    if (!frames) return;                    /* EP_FEED_FRAMES=0: no bound */
    marks[n++ & 7] = g_feed_w;
    if (n <= (unsigned)frames) return;
    uint64_t need = marks[(n - 1 - (unsigned)frames) & 7];
    if (__atomic_load_n(&g_feed_r, __ATOMIC_ACQUIRE) >= need) return;
    static int fp_cat = -1;
    if (fp_cat < 0) fp_cat = frame_prof_category("feed_behind");
    FP_PUSH(fp_cat);
    for (int sp = 0; __atomic_load_n(&g_feed_r, __ATOMIC_ACQUIRE) < need; sp++) {
        if (sp < 2000) __builtin_ia32_pause(); else SwitchToThread();
    }
    FP_POP();
}

/* EP_VIF1_DMA_DELAY_US=n (experiment): start the VIF1 DMA n microseconds after
 * the game kicks it, as on hardware where the chain takes time and the EE keeps
 * working meanwhile (games fill later parts of a chain after kicking it) */
static void dma_vif1_run(int ch);
static double g_vif1_delay = -1, g_vif1_due;
static int g_vif1_pending = -1;
static void vif1_poll(double now) {
    if (g_vif1_pending >= 0 && now >= g_vif1_due) { int ch = g_vif1_pending; g_vif1_pending = -1; dma_vif1_run(ch); }
}
static double vif1_next(void) { return g_vif1_pending >= 0 ? g_vif1_due : 1e30; }

static void dma_vif1(int ch) {
    if (g_vif1_delay < 0) {
        g_vif1_delay = getenv("EP_VIF1_DMA_DELAY_US") ? atof(getenv("EP_VIF1_DMA_DELAY_US")) / 1e6 : 0;
        if (g_vif1_delay > 0) { hw_poll_hook = vif1_poll; hw_next_hook = vif1_next; }
    }
    if (g_vif1_delay > 0) {
        if (g_vif1_pending >= 0) dma_vif1_run(g_vif1_pending);     /* never two at once */
        g_vif1_pending = ch;
        g_vif1_due = host_seconds() + g_vif1_delay;
        return;
    }
    dma_vif1_run(ch);
}

static void dma_vif1_run_body(int ch);
static void dma_vif1_run(int ch) {
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("vif1_dma");
    FP_PUSH(fp_cat);
    dma_vif1_run_body(ch);
    FP_POP();
}

static void dma_vif1_run_body(int ch) {
    TC_ON(TC_EE);
    double t0 = host_seconds();
    uint64_t c0 = __builtin_ia32_rdtsc();
    uint32_t chcr = *dma_reg(ch, 0x00), madr = *dma_reg(ch, 0x10), qwc = *dma_reg(ch, 0x20) & 0xFFFF;
    uint32_t tadr = *dma_reg(ch, 0x30);
    g_vif_dmas++;
    WD_EVENT(WD_DMA_KICK, 1, madr, tadr);
    { int hw_timeline(void); if (hw_timeline()) ep_log("tl", "%.6f VIF1 DMA %u kicked (madr %08x tadr %08x)", host_seconds(), g_vif_dmas, madr, tadr); }
    static int logged;
    if (logged++ < 5) ep_log("gfx", "VIF1 DMA chcr %08x madr %08x qwc %x tadr %08x", chcr, madr, qwc, tadr);
    if (chcr & 1) {         /* DIR 1: from memory; to memory (VIF1 readback) is not modelled */
        uint32_t et, em;
        dma_run_chain(chcr, madr, qwc, tadr, 1, g_async ? feed_vif1 : proc_vif1, &et, &em);
        *dma_reg(ch, 0x30) = et;     /* as the hardware leaves them: a "continue" restart */
        *dma_reg(ch, 0x10) = em;     /* must not re-send the finished chain (vif.h) */
    }
    *dma_reg(ch, 0x20) = 0;
    g_gs_time += host_seconds() - t0;
    g_perf_gfx_cyc += __builtin_ia32_rdtsc() - c0;
    dma_complete(ch);
}

static void dma_gif_body(int ch);
static void dma_gif(int ch) {
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("gif_dma");
    FP_PUSH(fp_cat);
    dma_gif_body(ch);
    FP_POP();
}

static void dma_gif_body(int ch) {
    TC_ON(TC_EE);
    uint32_t chcr = *dma_reg(ch, 0x00), madr = *dma_reg(ch, 0x10), qwc = *dma_reg(ch, 0x20) & 0xFFFF;
    uint32_t tadr = *dma_reg(ch, 0x30);
    g_gif_dmas++;
    WD_EVENT(WD_DMA_KICK, 2, madr, tadr);
    { int hw_timeline(void); if (hw_timeline()) ep_log("tl", "%.6f GIF DMA %u kicked (madr %08x tadr %08x)", host_seconds(), g_gif_dmas, madr, tadr); }
    static int logged;
    if (logged++ < 5) ep_log("gfx", "GIF DMA chcr %08x madr %08x qwc %x tadr %08x", chcr, madr, qwc, tadr);
    double t0 = host_seconds();
    uint64_t c0 = __builtin_ia32_rdtsc();
    uint32_t et, em;
    dma_run_chain(chcr, madr, qwc, tadr, 0, g_async ? feed_path3 : proc_path3, &et, &em);
    *dma_reg(ch, 0x30) = et;
    *dma_reg(ch, 0x10) = em;
    g_gs_time += host_seconds() - t0;
    g_perf_gfx_cyc += __builtin_ia32_rdtsc() - c0;
    *dma_reg(ch, 0x20) = 0;
    dma_complete(ch);
}

static void fifo(uint32_t a, U128 v) {
    if (a >= 0x10005000 && a < 0x10006000) { if (g_async) feed_vif1(v.uw, 1); else proc_vif1(v.uw, 1); }
    else if (a >= 0x10006000 && a < 0x10007000) { if (g_async) feed_path3(v.uw, 1); else proc_path3(v.uw, 1); }
}

/* ---- privileged registers and events ----------------------------------------- */
static void flip_cb(void *arg) { (void)arg; gs_frame_flip(); }
/* game frames: the game switched the displayed buffer (the circuit PMODE
 * shows: 2 if enabled, else 1). Counted at the register write, so two frames
 * finished within one vblank count twice. The pad-script clock (iop_pad.c). */
volatile long g_game_flips;
/* The privileged registers as the EE wrote them (priv_write). The display
 * registers reach the GS side (g_gs_priv_regs, read by gs.c disp_params) with
 * the display call, in queue order: the GS shows what the registers said at
 * that vblank, as the PS2's display does. Read directly, a flip the game made
 * after the vblank but before the graphics thread ran the call was shown a
 * vblank early (found by the thread checker in fast forward, 2026-12-12;
 * docs/THREADS.md). */
static GsPriv g_ee_priv;
typedef struct { uint64_t pmode, dispfb1, display1, dispfb2, display2; long vblank; } DispRegs;
/* the game vblank whose display call the graphics thread ran last: the picture on screen is
 * that vblank's (what the port draws over it can follow the game's state of then: gallery.c) */
static volatile long g_shown_vblank;
long gfx_shown_vblank(void) { return g_shown_vblank; }
static void display_cb(void *arg) {
    const DispRegs *d = (const DispRegs *)arg;
    GsPriv *p = &g_gs_priv_regs;
    p->pmode = d->pmode; p->dispfb1 = d->dispfb1; p->display1 = d->display1;
    p->dispfb2 = d->dispfb2; p->display2 = d->display2;
    g_shown_vblank = d->vblank;
    free(arg);
    gs_display_request();
}
static void *display_arg(void) {
    DispRegs *d = (DispRegs *)malloc(sizeof *d);
    const GsPriv *p = &g_ee_priv;
    d->pmode = p->pmode; d->dispfb1 = p->dispfb1; d->display1 = p->display1;
    d->dispfb2 = p->dispfb2; d->display2 = p->display2;
    { extern volatile long g_vblank_count; d->vblank = g_vblank_count; }
    return d;
}

static void priv_write(uint32_t off, uint64_t v) {
    TC_ON(TC_EE);
    GsPriv *p = &g_ee_priv;
    switch (off) {
    case 0x00: p->pmode = v; break;
    case 0x10: p->smode1 = v; break;
    case 0x20: p->smode2 = v; break;
    case 0x70:
        if (p->dispfb1 != v) { gfx_ordered(flip_cb, NULL); if (!(p->pmode & 2)) { g_game_flips++; WD_EVENT(WD_FLIP, (uint32_t)g_game_flips, 0, 0); } }
        p->dispfb1 = v;
        break;
    case 0x80: p->display1 = v; break;
    case 0x90:
        { static int tr = -1; if (tr < 0) tr = getenv("EP_TRACE_DISPFB") != NULL;   /* each DISPFB2 write with the vblank count */
          if (tr) { extern volatile long g_vblank_count; ep_log("dispfb", "DISPFB2 %04x -> %04x at vblank %ld", (unsigned)(p->dispfb2 & 0x1FF), (unsigned)(v & 0x1FF), g_vblank_count); } }
        if (p->dispfb2 != v) { gfx_ordered(flip_cb, NULL); if (p->pmode & 2) { g_game_flips++; WD_EVENT(WD_FLIP, (uint32_t)g_game_flips, 0, 0); } }
        p->dispfb2 = v;
        break;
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
    WD_EVENT(WD_GS_EVENT, (uint32_t)ev, 0, 0);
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
    else if (!off) {    /* latched in CSR; raised when the game unmasks it (GsPutIMR) */
        static int n;
        if (n++ < 5) ep_log("gfx", "GS %s while masked (IMR %04x): pending until unmasked", ev ? "FINISH" : "SIGNAL", gs_imr);
    }
}

/* ---- the window ----------------------------------------------------------------- */
static HWND g_wnd;
static int g_quit;
static int g_d3d;       /* presenting with Direct3D 11 (else GDI) */

/* Borderless fullscreen: F11 or Alt+Enter toggle it, [Video] fullscreen = true
 * starts in it. The window becomes a frameless popup covering the monitor it
 * is on (no exclusive fullscreen: DXGI's own Alt+Enter is off, d3d.c); the
 * presenter follows the new client size. */
static int g_fullscreen;
static WINDOWPLACEMENT g_wp;
static void fullscreen_set(int on) {
    if (!g_wnd || on == g_fullscreen) return;
    LONG style = GetWindowLongA(g_wnd, GWL_STYLE);
    if (on) {
        MONITORINFO mi;
        memset(&mi, 0, sizeof mi);
        mi.cbSize = sizeof mi;
        g_wp.length = sizeof g_wp;
        if (!GetWindowPlacement(g_wnd, &g_wp) ||
            !GetMonitorInfoA(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi))
            return;
        SetWindowLongA(g_wnd, GWL_STYLE, (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(g_wnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    } else {
        SetWindowLongA(g_wnd, GWL_STYLE, (style & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_wnd, &g_wp);
        SetWindowPos(g_wnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    g_fullscreen = on;
    ep_log("gfx", "fullscreen %s", on ? "on" : "off");
}

/* The mouse pointer is hidden over the picture: always in fullscreen, in a window
 * after 2 s without moving (the game has no mouse use); never while the settings
 * menu is open. */
static double g_mouse_moved;
static LPARAM g_mouse_at = -1;
static int cursor_hidden(void) {
    if (overlay_active()) return 0;
    return g_fullscreen || GetTickCount64() / 1000.0 - g_mouse_moved > 2.0;
}
static void cursor_update(void) {               /* each vblank: hide it once the 2 s have passed */
    static int was;
    int now = cursor_hidden();
    if (now == was || !g_wnd) return;
    was = now;
    POINT p;
    RECT rc;
    if (!GetCursorPos(&p) || WindowFromPoint(p) != g_wnd) return;
    ScreenToClient(g_wnd, &p);
    GetClientRect(g_wnd, &rc);
    if (PtInRect(&rc, p)) SetCursor(now ? NULL : LoadCursorA(NULL, (LPCSTR)IDC_ARROW));
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (overlay_wndproc(h, m, w, l)) return 0;     /* the settings menu (F1 / Esc, and its input) */
    switch (m) {
    case WM_MOUSEMOVE:
        if (l != g_mouse_at) {                  /* Windows also sends it without a move */
            g_mouse_at = l;
            g_mouse_moved = GetTickCount64() / 1000.0;
            if (!g_fullscreen) SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_ARROW));
        }
        break;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT && cursor_hidden()) { SetCursor(NULL); return TRUE; }
        break;
    case WM_CLOSE: g_quit = 1; DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_KEYDOWN:
        if (w == VK_F11 && !(l & (1 << 30))) { fullscreen_set(!g_fullscreen); return 0; }
        if (w == VK_F8 && !(l & (1 << 30))) { void shaders_toggle(void); shaders_toggle(); return 0; }
        break;
    case WM_SYSKEYDOWN:                         /* Alt+Enter (bit 29: Alt held) */
        if (w == VK_RETURN && (l & (1 << 29))) { if (!(l & (1 << 30))) fullscreen_set(!g_fullscreen); return 0; }
        break;
    case WM_SYSCHAR:
        if (w == VK_RETURN) return 0;           /* no beep for Alt+Enter */
        break;
    }
    return DefWindowProcA(h, m, w, l);
}

static int test_window_hidden(void) {
    return getenv("EP_PAD_SCRIPT") && !getenv("EP_SHOW_WINDOW");
}

static void window_open(void) {
    WNDCLASSA wc = {0};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    wc.hIcon = LoadIconA(wc.hInstance, MAKEINTRESOURCEA(1));   /* the program icon (assets/ep_icon.ico) */
    wc.lpszClassName = GAME_WINDOW_CLASS;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);     /* never a white window */
    RegisterClassA(&wc);
    RECT r = {0, 0, 1280, 896};
    /* tests: EP_WINDOW_SIZE=WxH, e.g. 3840x2160 for shaders at 4K (the back buffer
     * keeps the size the window was created with while it is minimised) */
    if (getenv("EP_WINDOW_SIZE")) {
        int w, h;
        if (sscanf(getenv("EP_WINDOW_SIZE"), "%dx%d", &w, &h) == 2 && w > 0 && h > 0) { r.right = w; r.bottom = h; }
    }
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    /* created hidden, shown by window_show once Direct3D has presented a black
     * picture: shown at once, it was white for a moment at start (owner, 2026-12-07).
     * Scripted test runs open minimised and without taking the focus;
     * EP_SHOW_WINDOW=1 shows them */
    DWORD style = WS_OVERLAPPEDWINDOW;
    /* EP_WINDOW_TITLE: test runs name themselves (tools/parallel_runs.py: speed, run, script),
     * so a test window the owner opens can be told apart */
    const char *wt = getenv("EP_WINDOW_TITLE");
    g_wnd = CreateWindowA(wc.lpszClassName, wt && *wt ? wt : GAME_PORT_NAME, style, CW_USEDEFAULT,
                          CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
}

static int g_shown;         /* shown to the player (not a hidden test window) */
static void window_show(void) {
    if (g_wnd && test_window_hidden()) { ShowWindow(g_wnd, SW_SHOWMINNOACTIVE); return; }
    if (!g_wnd) return;
    g_shown = 1;
    /* RecompLauncher's Big Picture mode (a controller on the couch): always fullscreen */
    const char *rl_mode = getenv("RECOMPLAUNCHER_MODE");
    if (config_bool("Video", "fullscreen") || (rl_mode && !strcmp(rl_mode, "bigpicture"))) fullscreen_set(1);
    if (g_d3d) d3d_present_srv(NULL, 0, 0);     /* black (or "Compiling shader...") before it shows */
    ShowWindow(g_wnd, SW_SHOW);
    if (g_d3d) d3d_present_srv(NULL, 0, 0);
    /* in front of everything (the taskbar): a normal start has the foreground anyway.
     * After the menu's Restart the old copy has already closed (we wait for it), so
     * its AllowSetForegroundWindow is gone and Windows refuses: it opened behind the
     * taskbar (owner, 2026-12-07). Only then: a synthetic Alt press makes this program
     * the one with the last input, which Windows lets take the foreground. */
    SetForegroundWindow(g_wnd);
    extern int g_restarted;
    if (g_restarted && GetForegroundWindow() != g_wnd) {
        INPUT in[2] = {0};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_MENU;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
        SetForegroundWindow(g_wnd);
        ep_log("gfx", "after restart: window brought to the front (%s)", GetForegroundWindow() == g_wnd ? "ok" : "refused");
    }
}

static unsigned g_black_presents, g_presents;
static uint32_t g_present_pic;   /* gs_picture_id of the last presented picture (performance overlay) */
static uint64_t g_present_cyc;   /* host cycles presenting since the last vblank */
/* the present's parts, per 5 s perf window: waiting for the graphics threads (feed_drain),
 * for the GPU lock, and the Direct3D present call itself (which waits when the GPU is behind) */
static uint64_t g_pres_drain_cyc, g_pres_lock_cyc, g_pres_call_cyc, g_pres_max_call_cyc;
/* Before the game starts: wait for the [Video] shader to finish compiling
 * (shaders.c), showing "Compiling shader..." and keeping the window alive.
 * The game would otherwise reach the title, its music playing, behind that
 * message (owner, 2026-12-07). The game clock starts after this. */
void gfx_wait_shader(void) {
    int shaders_pending(void);
    if (!g_d3d || !shaders_pending()) return;
    ULONGLONG t0 = GetTickCount64();
    while (shaders_pending() && GetTickCount64() - t0 < 120000) {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (g_quit) { ep_log("gfx", "window closed"); exit(0); }
        gpu_lock();
        d3d_present_srv(NULL, 0, 0);
        gpu_unlock();
        Sleep(16);
    }
    ep_log("gfx", "waited %.1f s for the shader before starting the game", (GetTickCount64() - t0) / 1000.0);
}

/* The settings menu is open: the game stands still here (inside its vblank)
 * with its clock stopped and the audio silent, while the last picture and the
 * menu are drawn at about 60 Hz (overlay.cpp). */
static void gfx_overlay_loop(void) {
    feed_drain();
    clock_pause(1);
    void audio_pause(int on);
    audio_pause(1);
    while (overlay_active()) {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (g_quit) { ep_log("gfx", "window closed"); exit(0); }
        overlay_poll_pad();
        int tour = overlay_tour_frame();
        if (tour >= 0) { extern volatile int g_present_shot; g_present_shot = 100 + tour + 1; }
        if (!overlay_active()) break;
        gpu_lock();
        if (g_gs_backend == 1) {
            int w, h;
            void *srv = gs_gpu_display_srv(&w, &h);
            d3d_present_srv(srv, w, h);
        } else {
            d3d_present();
        }
        gpu_unlock();
        Sleep(15);
    }
    audio_pause(0);
    clock_pause(0);
    extern volatile int g_pad_hold_off;
    g_pad_hold_off = 1;          /* the buttons that closed the menu do not reach the game */
}

/* [General] in_background: what the game does while another window has the focus
 * (alt-tab, a click elsewhere, minimised): pause (default: stands still like with
 * the settings menu open, "Paused" shown), mute (goes on silently) or run. Not in
 * scripted test runs (their window never has the focus). */
static int background_mode(void) {         /* 0 run, 1 pause, 2 mute; re-read every second (the menu changes it) */
    static int mode = -1, n;
    if (mode < 0 || ++n >= 60) {
        n = 0;
        const char *s = config_str("General", "in_background");
        mode = !_stricmp(s, "run") ? 0 : !_stricmp(s, "mute") ? 2 : 1;
    }
    return mode;
}
static ULONGLONG g_test_away_until;     /* pad script "away" step: tests without a focus */
static int window_away(void) {
    if (g_test_away_until) {
        if (GetTickCount64() < g_test_away_until) return 1;
        g_test_away_until = 0;
    }
    return g_shown && GetForegroundWindow() != g_wnd;
}
static void background_check(void) {
    void audio_mute(int on);
    extern volatile int g_away_request;
    if (g_away_request) { g_test_away_until = GetTickCount64() + (ULONGLONG)g_away_request * 100; g_away_request = 0; }
    if (!g_d3d || !g_wnd) return;
    int away = window_away();
    int mode = background_mode();
    static int muted;
    if ((away && mode == 2) != muted) {
        muted = away && mode == 2;
        audio_mute(muted);
        ep_log("gfx", "in the background: %s", muted ? "muted" : "sound back");
    }
    if (!away || mode != 1) return;
    ep_log("gfx", "in the background: paused");
    ULONGLONG paused_at = GetTickCount64();
    feed_drain();
    clock_pause(1);
    void audio_pause(int on);
    audio_pause(1);
    while (window_away() && background_mode() == 1) {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (g_quit) { ep_log("gfx", "window closed"); exit(0); }
        overlay_toast("Paused", 0.5);
        if (!IsIconic(g_wnd)) {
            gpu_lock();
            if (g_gs_backend == 1) {
                int w, h;
                void *srv = gs_gpu_display_srv(&w, &h);
                d3d_present_srv(srv, w, h);
            } else {
                d3d_present();
            }
            gpu_unlock();
        }
        Sleep(30);
    }
    overlay_toast(NULL, 0);
    audio_pause(0);
    clock_pause(0);
    ep_log("gfx", "in the background: going on after %.1f s", (GetTickCount64() - paused_at) / 1000.0);
    extern volatile int g_pad_hold_off;
    g_pad_hold_off = 1;          /* buttons held while away do not reach the game */
}

/* EP_PRESENT_LOG=<first vblank>: a test tool. From that vblank on, each vblank's
 * presented picture goes to present_log.raw as a 160x112 grey thumbnail after an
 * 8-byte header (vblank number, 1 = a picture was presented, 0 = none): the
 * pictures the window really showed, for comparing renderers frame by frame. */
static void present_log(const uint32_t *px, int w, int h) {
    static int on = -1;
    static long first;
    static FILE *f;
    static long vb;
    if (on < 0) {
        const char *e = getenv("EP_PRESENT_LOG");
        on = e && *e;
        first = on ? atol(e) : 0;
    }
    if (!on) return;
    long n = vb++;
    if (n < first) return;
    if (!f) f = fopen("present_log.raw", "wb");
    if (!f) { on = 0; return; }
    uint32_t hdr[2] = {(uint32_t)n, px && w >= 160 && h >= 112};
    fwrite(hdr, 4, 2, f);
    static uint8_t th[160 * 112];
    memset(th, 0, sizeof th);
    if (hdr[1])
        for (int y = 0; y < 112; y++)
            for (int x = 0; x < 160; x++) {
                const uint32_t *q = px + (size_t)(y * h / 112) * w + (size_t)(x * w / 160);
                uint32_t c = *q;
                th[y * 160 + x] = (uint8_t)(((c & 255) * 77 + ((c >> 8) & 255) * 150 + ((c >> 16) & 255) * 29) >> 8);
            }
    fwrite(th, 1, sizeof th, f);
    fflush(f);
}

static void present_body(void);
static void present(void) {
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("present");
    FP_PUSH(fp_cat);
    present_body();
    FP_POP();
}

static void present_body(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    if (g_quit) { ep_log("gfx", "window closed"); exit(0); }
    /* the picture as of this vblank is captured in GS queue order; show the
     * newest capture (the EE does not wait for the GS) */
    gfx_ordered(display_cb, display_arg());
    uint32_t *px; int w, h;
    /* fast forward: the game runs N vblanks per 1/60 s; show about 60 of them */
    static double ff_acc;
    if (fast_forward_running()) {
        ff_acc += 1.0 / clock_speed();
        if (ff_acc < 1.0) return;
        ff_acc -= 1.0;
    }
    if (g_d3d && g_gs_backend == 1) {
        /* the picture is already on the GPU: no copy, no statistics.
         * With the feed thread, wait for this vblank's display request first:
         * presenting at once raced it, so a picture was sometimes shown one
         * vblank late and the next one skipped (uneven motion while walking,
         * town stairs, owner 2026-12-12). The frame's drawing was already
         * waited for at the vblank (vblank_sync_hook): this is the display
         * copy only. */
        /* EP_PRESENT_NO_WAIT=1: the old behaviour, to test the overlay's skipped pictures */
        static int no_wait = -1;
        if (no_wait < 0) no_wait = getenv("EP_PRESENT_NO_WAIT") != NULL;
        uint64_t cd = __builtin_ia32_rdtsc();
        if (!no_wait) feed_drain();
        uint64_t c0 = __builtin_ia32_rdtsc();
        g_pres_drain_cyc += c0 - cd;
        gpu_lock();
        uint64_t cl = __builtin_ia32_rdtsc();
        g_pres_lock_cyc += cl - c0;
        void *srv = gs_gpu_display_srv(&w, &h);
        if (srv) { d3d_present_srv(srv, w, h); g_presents++; g_present_pic = gs_picture_id(); }
        {
            uint64_t call = __builtin_ia32_rdtsc() - cl;
            g_pres_call_cyc += call;
            if (call > g_pres_max_call_cyc) g_pres_max_call_cyc = call;
        }
        if (getenv("EP_PRESENT_LOG")) {
            uint32_t *lp = NULL; int lw = 0, lh = 0;
            if (!srv || !gs_gpu_display_read(&lp, &lw, &lh)) lp = NULL;
            present_log(lp, lw, lh);
        }
        gpu_unlock();
        g_present_cyc += __builtin_ia32_rdtsc() - c0;
        return;
    }
    /* lock order: g_gpu_lock before the display lock, as on the feed thread (its
     * display capture takes the display lock while it holds g_gpu_lock): the other
     * order deadlocked with EP_GS_GPU_CHECK (2026-12-10) */
    int d3d = g_d3d && g_wnd;
    if (d3d) gpu_lock();
    if (!gs_display_lock(&px, &w, &h)) {
        present_log(NULL, 0, 0);
        if (d3d) gpu_unlock();
        return;
    }
    present_log(px, w, h);
    g_present_pic = gs_picture_id();
    {
        /* count presented frames that are (almost) entirely black */
        uint32_t lit = 0;
        for (int k = 0; k < w * h; k += 97) lit |= px[k] & 0xF0F0F0u;
        g_black_presents += !lit;
        g_presents++;
    }
    if (!g_wnd) { gs_display_unlock(); return; }
    if (d3d) {
        d3d_upload_frame(px, w, h);
        gs_display_unlock();
        d3d_present();
        gpu_unlock();
        return;
    }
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
    extern volatile int g_shot_request;
    if (g_shot_request) { g_shot_request = 0; }
    else if (next >= n || host_seconds() < times[next]) return;
    uint32_t *px; int w, h;
    unsigned tc = gfx_borrow();
    {   /* also the two frame buffers as stored, for diagnosis */
        static uint32_t img[640 * 448];
        gs_flush();                     /* once: with the GPU GS this copies its memory back */
        for (int fbk = 0; fbk < 2; fbk++) {
            for (int y = 0; y < 448; y++)
                for (int x = 0; x < 640; x++)
                    img[y * 640 + x] = gs_read_pixel(0, fbk ? 0x1400 : 0, 10, (uint32_t)x, (uint32_t)y) | 0xFF000000u;
            char fn[64];
            snprintf(fn, sizeof fn, "shot_%d_fb%d.png", next, fbk);
            write_png(fn, img, 640, 448);
        }
        ep_log("gfx", "display: PMODE %llx DISPFB2 %llx DISPLAY2 %llx DISPFB1 %llx DISPLAY1 %llx",
               (unsigned long long)g_ee_priv.pmode, (unsigned long long)g_ee_priv.dispfb2,
               (unsigned long long)g_ee_priv.display2, (unsigned long long)g_ee_priv.dispfb1,
               (unsigned long long)g_ee_priv.display1);
    }
    gfx_return(tc);
    /* the newest captured picture: what the window shows */
    if (gs_display_lock(&px, &w, &h)) {
        char name[64];
        snprintf(name, sizeof name, "shot_%d.png", next);
        write_png(name, px, w, h);
        gs_display_unlock();
        ep_log("gfx", "screenshot %s (%dx%d)", name, w, h);
    }
    { extern volatile int g_present_shot; g_present_shot = next + 1; }   /* the window's picture too (d3d.c) */
    texmap_shot(next);                  /* EP_TEXMAP: the sprites of this picture */
    next++;
}

/* the picture the window shows, as a PNG (the watchdog: which screen a stuck
 * run was on). EE thread. */
void gfx_save_display(const char *name) {
    uint32_t *px; int w, h;
    feed_drain();
    if (gs_display_lock(&px, &w, &h)) {
        write_png(name, px, w, h);
        gs_display_unlock();
        ep_log("gfx", "screenshot %s (%dx%d)", name, w, h);
    }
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
    extern volatile int g_ram_request;           /* a "ram" step of a pad script */
    static int script_n;
    if (g_ram_request) {
        g_ram_request = 0;
        char name[64];
        snprintf(name, sizeof name, "ram_step_%d.bin", script_n);
        FILE *f = fopen(name, "wb");
        if (f) { fwrite(g_ram, 1, 0x02000000, f); fclose(f); }
        /* and VU1 data memory (compare with a PCSX2 savestate's vu1Memory.bin) */
        feed_drain();
        snprintf(name, sizeof name, "vu1_step_%d.bin", script_n++);
        f = fopen(name, "wb");
        if (f) { fwrite(g_vu1_data, 1, 0x4000, f); fclose(f); }
        ep_log("gfx", "EE RAM and VU1 data -> ram/vu1_step_%d.bin", script_n - 1);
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
 * vblanks per second, game frames (display buffer flips) and frames drawn and shown.
 * The on-screen counter ([Video] show_fps, overlay.cpp) reads the last second's. */
volatile float g_fps_shown, g_fps_game;
static void fps_counter(void) {
    extern volatile LONG g_gs_new_frames_shown;
    static double t0;
    static unsigned vblanks, flips;
    static uint64_t last_fb = ~0ull;
    static LONG shown0;
    static int log_fps = -1;
    if (log_fps < 0) log_fps = getenv("EP_FPS") != NULL;
    uint64_t fb = g_ee_priv.dispfb2 ^ (g_ee_priv.dispfb1 << 1);
    if (fb != last_fb) { flips++; last_fb = fb; }
    vblanks++;
    double now = host_seconds();
    if (t0 == 0) { t0 = now; shown0 = g_gs_new_frames_shown; return; }
    if (now - t0 < 1.0) return;
    double dt = now - t0;
    LONG shown = g_gs_new_frames_shown;
    char stats[128];
    /* per real second (the game clock runs faster in fast forward) */
    double sp = clock_speed();
    snprintf(stats, sizeof stats, "%.0f Hz  |  game %.0f fps  |  drawn %.0f fps%s", vblanks / dt * sp,
             flips / dt * sp, (shown - shown0) / dt * sp, fast_forward_running() ? "  |  FAST FORWARD" : "");
    g_fps_shown = (float)((shown - shown0) / dt * sp);
    g_fps_game = (float)(flips / dt * sp);
    /* the window title is the program's name (the version is on the About page; owner,
     * 2026-12-09); EP_TITLE_STATS=1 adds these
     * numbers (the FPS counter in the settings shows the frame rate to players) */
    static int title_stats = -1;
    if (title_stats < 0) title_stats = getenv("EP_TITLE_STATS") != NULL;
    if (g_wnd && title_stats) {
        char title[192];
        const char *wt = getenv("EP_WINDOW_TITLE");
        snprintf(title, sizeof title, "%s  |  %s", wt && *wt ? wt : GAME_PORT_NAME, stats);
        SetWindowTextA(g_wnd, title);
    }
    if (log_fps) ep_log("fps", "%s", stats);
    t0 = now; vblanks = flips = 0; shown0 = shown;
}

/* F12 in the window: a screenshot for the player (screenshots\<name> <date time>.png,
 * the picture as shown: d3d_screenshot). Shift+F12, for development: save EE RAM
 * and the current picture (debug\ram_F12_<n>.bin, debug\shot_F12_<n>.png; n after
 * the ones already there) for comparing with
 * an emulator savestate. Both mark a "shot" step in an F9 recording. */
static void player_screenshot(void) {
    CreateDirectoryA("screenshots", NULL);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char name[MAX_PATH];
    for (int k = 1; k < 100; k++) {
        snprintf(name, sizeof name, "screenshots\\" GAME_TITLE " %04d-%02d-%02d %02d-%02d-%02d%s%.0d.png", t.wYear,
                 t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, k > 1 ? " " : "", k > 1 ? k : 0);
        if (GetFileAttributesA(name) == INVALID_FILE_ATTRIBUTES) break;
    }
    if (g_d3d) {
        d3d_screenshot(name);
    } else {
        uint32_t *px; int w, h;
        feed_drain();
        if (gs_display_lock(&px, &w, &h)) {
            write_png(name, px, w, h);
            gs_display_unlock();
            ep_log("gfx", "screenshot %s (%dx%d)", name, w, h);
        }
    }
    overlay_toast("Screenshot saved", 1.5);
}

/* F12's RAM dump: a copy of EE RAM written by a background thread. Written in
 * place, one F12 on a loading screen held the game 6.6 s (owner, 2026-12-07; the
 * other 17 took 0.06 s: the disk or a virus scan of the new 32 MB file) */
static DWORD WINAPI ram_save_thread(LPVOID arg) {
    tc_thread(TC_JOB, "RAM save");
    char *name = (char *)arg;
    FILE *f = fopen(name, "wb");
    if (f) { fwrite(name + 64, 1, 0x02000000, f); fclose(f); }
    free(name);
    return 0;
}
static void ram_save_async(const char *name) {
    char *buf = (char *)malloc(64 + 0x02000000);
    if (!buf) return;
    snprintf(buf, 64, "%s", name);
    memcpy(buf + 64, g_ram, 0x02000000);
    HANDLE t = CreateThread(NULL, 0, ram_save_thread, buf, 0, NULL);
    if (t) CloseHandle(t); else free(buf);
}

static void f12_dump(void) {
    static int down, n;
    if (!g_wnd || GetForegroundWindow() != g_wnd) return;
    if (getenv("EP_PAD_SCRIPT")) return;        /* scripted runs ignore the keyboard */
    int now = (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
    if (now && !down && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
        player_screenshot();
        { extern volatile int g_record_shot; g_record_shot = 1; }     /* a "shot" step in an F9 recording */
    } else if (now && !down) {
        feed_drain();                   /* the picture read below uses Direct3D (see g_gpu_lock) */
        char name[64];
        CreateDirectoryA("debug", NULL);
        for (;; n++) {                  /* never over an earlier session's */
            snprintf(name, sizeof name, "debug\\ram_F12_%d.bin", n);
            if (GetFileAttributesA(name) == INVALID_FILE_ATTRIBUTES) break;
        }
        ram_save_async(name);           /* the game does not wait for the disk */
        uint32_t *px; int w, h;
        if (gs_display_lock(&px, &w, &h)) {
            snprintf(name, sizeof name, "debug\\shot_F12_%d.png", n);
            write_png(name, px, w, h);
            gs_display_unlock();
        }
        ep_log("gfx", "F12: saved debug\\ram_F12_%d.bin and debug\\shot_F12_%d.png", n, n);
        { void kernel_dump_threads(const char *why); kernel_dump_threads("F12"); }
        { extern volatile int g_record_shot; g_record_shot = 1; }     /* a "shot" step in an F9 recording */
        n++;
    }
    down = now;
}

/* hitches: a vblank handled more than 25 ms (real time) after the previous
 * one means the emulation thread stalled; the game then runs late and the
 * sound may stutter. Logged with the slow disc reads (iso.c) around it. */
extern uint64_t g_gpu_cycles, g_vu1_cycles;
static void hitch_check(void) {
    static uint64_t vu1_last, tsc_last, thr_last;
    ULONG64 thr = 0;
    QueryThreadCycleTime(GetCurrentThread(), &thr);       /* cycles this thread really ran */
    static double tsc_per_ms = 3.0e6;
    static LARGE_INTEGER freq, last;
    LARGE_INTEGER now;
    uint64_t tsc = __builtin_ia32_rdtsc();
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    if (last.QuadPart) {
        double ms = (double)(now.QuadPart - last.QuadPart) * 1000.0 / (double)freq.QuadPart;
        if (ms > 1.0) tsc_per_ms = tsc_per_ms * 0.9 + 0.1 * (double)(tsc - tsc_last) / ms;
        if (ms > 25.0)
            ep_log("hitch", "%.1f ms between vblanks (game time %.1f s): thread ran %.1f ms; present %.1f ms, GPU GS %.1f ms, VU1 %.1f ms",
                   ms, host_seconds(), (double)(thr - thr_last) / tsc_per_ms, g_present_cyc / tsc_per_ms, g_gpu_cycles / tsc_per_ms,
                   (double)(g_vu1_cycles >= vu1_last ? g_vu1_cycles - vu1_last : g_vu1_cycles) / tsc_per_ms);
    }
    last = now;
    tsc_last = tsc;
    thr_last = thr;
    g_present_cyc = 0;
    g_gpu_cycles = 0;
    vu1_last = g_vu1_cycles;
}

volatile long g_vblank_count;      /* emulated vblanks so far (pad scripts count time in frames) */

/* GS dumps in PCSX2's format (gsdump_N.gs): a "gsdump" pad-script step or
 * EP_GS_DUMP_AT=<vblank> starts one at the next vsync, EP_GS_DUMP_EVERY=<seconds> one
 * every that many seconds of vblanks (tools/gs_corpus.py --recording); EP_GS_DUMP_FRAMES vsyncs
 * (default 4: our game can draw two frames in one vsync after a late one). Layout: 0xFFFFFFFF, header length, header (state version,
 * state size, serial offset/length, CRC, no screenshot) + serial, the GS state
 * (gs_save_pcsx2_state), 8 KB privileged registers, then packets: 0 = transfer
 * (u8 path, u32 bytes, data; paths numbered as PCSX2: VU1 3, VIF 1, GIF DMA 2),
 * 3 = privileged registers (8 KB), 1 = vsync (u8 field). Replay with gsreplay,
 * or open in PCSX2's GS dump runner, next to a dump PCSX2 made of the same scene. */
static FILE *g_gsdump;
static int g_gsdump_left, g_gsdump_n;
static SRWLOCK g_gsdump_lock = SRWLOCK_INIT;
static void gsdump_record(int path, const void *data, uint32_t qwc) {
    static const uint8_t pcsx2_path[4] = {3, 3, 1, 2};
    AcquireSRWLockExclusive(&g_gsdump_lock);
    if (g_gsdump) {
        uint8_t hdr[6] = {0, pcsx2_path[path & 3]};
        uint32_t bytes = qwc * 16;
        memcpy(hdr + 2, &bytes, 4);
        fwrite(hdr, 1, 6, g_gsdump);
        fwrite(data, 1, bytes, g_gsdump);
    }
    ReleaseSRWLockExclusive(&g_gsdump_lock);
}
static void gsdump_vsync(void) {
    extern volatile int g_gsdump_request;
    const uint32_t *hw_gs_priv_block(void);
    static long start_at = -2, every = -1;
    if (start_at == -2) {
        start_at = getenv("EP_GS_DUMP_AT") ? atol(getenv("EP_GS_DUMP_AT")) : -1;
        every = getenv("EP_GS_DUMP_EVERY") ? (long)(atof(getenv("EP_GS_DUMP_EVERY")) * 60) : -1;
        if (every > 0 && start_at < 0) start_at = every;
    }
    extern volatile long g_vblank_count;
    if (!g_gsdump && (g_gsdump_request || (start_at >= 0 && g_vblank_count >= start_at))) {
        g_gsdump_request = 0;
        start_at = every > 0 ? g_vblank_count + every : -1;
        unsigned tc = gfx_borrow();
        gs_flush();                     /* VRAM back from the GPU */
        char name[64];
        snprintf(name, sizeof name, "gsdump_%d.gs", g_gsdump_n++);
        FILE *f = fopen(name, "wb");
        if (!f) { gfx_return(tc); return; }
        static const char serial[] = GAME_SERIAL;
        uint32_t slen = (uint32_t)sizeof serial - 1;
        uint32_t hdr[9] = {9, 441 + GS_VRAM_WORDS * 4, 36, slen, GAME_CRC, 0, 0, 0, 0};
        uint32_t magic = 0xFFFFFFFFu, hlen = (uint32_t)sizeof hdr + slen;
        fwrite(&magic, 4, 1, f);
        fwrite(&hlen, 4, 1, f);
        fwrite(hdr, sizeof hdr, 1, f);
        fwrite(serial, 1, slen, f);
        gs_save_pcsx2_state(f);
        gfx_return(tc);
        fwrite(hw_gs_priv_block(), 1, 8192, f);
        const char *e = getenv("EP_GS_DUMP_FRAMES");
        g_gsdump_left = e ? atoi(e) : 4;
        AcquireSRWLockExclusive(&g_gsdump_lock);
        g_gsdump = f;
        ReleaseSRWLockExclusive(&g_gsdump_lock);
        gif_record_hook = gsdump_record;
        ep_log("gfx", "GS dump -> %s (%d frames)", name, g_gsdump_left);
        return;
    }
    if (!g_gsdump) return;
    feed_drain();                       /* everything of this frame is recorded */
    AcquireSRWLockExclusive(&g_gsdump_lock);
    uint8_t t3 = 3, t1[2] = {1, 0};
    fwrite(&t3, 1, 1, g_gsdump);
    fwrite(hw_gs_priv_block(), 1, 8192, g_gsdump);
    fwrite(t1, 1, 2, g_gsdump);
    if (--g_gsdump_left <= 0) {
        fclose(g_gsdump);
        g_gsdump = NULL;
        gif_record_hook = NULL;
        ep_log("gfx", "GS dump done");
    }
    ReleaseSRWLockExclusive(&g_gsdump_lock);
}

int g_force_gs_debug;               /* frames to trace (set by EP_TRACE_TAG_NEXT in vif.c) */

static void vsync(void) {
    TC_ON(TC_EE);
    frame_prof_frame();        /* the frame profiler: one line per frame */
    feed_frame_bound();
    g_vblank_count++;
    gsdump_vsync();
    hitch_check();
    ram_dumps();
    f12_dump();
    static double exit_after = -2;
    if (exit_after == -2) exit_after = getenv("EP_EXIT_AFTER") ? atof(getenv("EP_EXIT_AFTER")) : -1;
    if (exit_after > 0 && host_seconds() >= exit_after) {
        ep_log("gfx", "EP_EXIT_AFTER reached");
        feed_drain();
        { void vif1_log_state(void); vif1_log_state(); }
        void kernel_dump_threads(const char *why);
        kernel_dump_threads("exit");
        exit(0);
    }
    static long debug_frame = -2;
    static long vs;
    if (debug_frame == -2) debug_frame = getenv("EP_GS_DEBUG_FRAME") ? atol(getenv("EP_GS_DEBUG_FRAME")) : -1;
    vs++;
    g_gs_debug = vs == debug_frame || vs == debug_frame + 1 ? 2 : 0;
    if (g_force_gs_debug > 0) { g_force_gs_debug--; g_gs_debug = 2; }   /* EP_TRACE_TAG_NEXT */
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
        unsigned tc = gfx_borrow();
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
        gfx_return(tc);
    }
    {
        unsigned presents0 = g_presents;
        double tp = perf_now();
        present();
        perf_vblank(g_ee_priv.dispfb2 ^ (g_ee_priv.dispfb1 << 1), perf_now() - tp, g_presents != presents0,
                    g_present_pic);
    }
    overlay_poll_pad();
    overlay_first_start();
    { extern volatile int g_menu_request; if (g_menu_request) { g_menu_request = 0; overlay_tour_start(); } }
    if (g_d3d && overlay_active()) gfx_overlay_loop();
    background_check();
    cursor_update();
    {   /* pad script steps for the player features (tests) */
        extern volatile int g_playershot_request, g_crash_request;
        if (g_playershot_request) { g_playershot_request = 0; player_screenshot(); }
        if (g_crash_request) { g_crash_request = 0; *(volatile int *)(uintptr_t)8 = 1; }
    }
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
        {   /* driver / GPU waits in the GPU GS (Map calls) */
            extern uint64_t g_gpu_map_cyc[4], g_gpu_map_n[4];
            static uint64_t c_last[4], n_last[4];
            ep_log("perf", "GPU GS waits (Mcycles / calls): rings %.0f/%llu, params %.0f/%llu, display read %.0f/%llu, memory read %.0f/%llu",
                   (g_gpu_map_cyc[0] - c_last[0]) / 1e6, (unsigned long long)(g_gpu_map_n[0] - n_last[0]),
                   (g_gpu_map_cyc[1] - c_last[1]) / 1e6, (unsigned long long)(g_gpu_map_n[1] - n_last[1]),
                   (g_gpu_map_cyc[2] - c_last[2]) / 1e6, (unsigned long long)(g_gpu_map_n[2] - n_last[2]),
                   (g_gpu_map_cyc[3] - c_last[3]) / 1e6, (unsigned long long)(g_gpu_map_n[3] - n_last[3]));
            memcpy(c_last, g_gpu_map_cyc, sizeof c_last);
            memcpy(n_last, g_gpu_map_n, sizeof n_last);
        }
        if (g_presents) ep_log("perf", "presented %u frames, %u black; %u primitives skipped (GS behind)", g_presents,
                               g_black_presents, g_gs_skipped_prims);
        g_gs_skipped_prims = 0;
        {
            void gs_worker_stats(char *out, size_t n);
            char ws[512];
            gs_worker_stats(ws, sizeof ws);
            ep_log("perf", "GS %s", ws);
            extern uint64_t g_vu1_cycles;
            static uint64_t last_steps;
            uint64_t steps = vu1_steps();
            extern uint64_t g_vu1_kick_cycles;
            ep_log("perf", "VU1: %.1f M pairs, %.0f host cycles per pair (%.0f without XGKICK)", (steps - last_steps) / 1e6,
                   steps > last_steps ? (double)g_vu1_cycles / (double)(steps - last_steps) : 0.0,
                   steps > last_steps ? (double)(g_vu1_cycles - g_vu1_kick_cycles) / (double)(steps - last_steps) : 0.0);
            g_vu1_kick_cycles = 0;
            last_steps = steps;
            {   /* microcode uploads (VIF MPG), and those that changed the code */
                extern uint64_t g_vu1_mpg_n, g_vu1_mpg_new;
                static uint64_t last_n, last_new;
                uint64_t n = g_vu1_mpg_n, nw = g_vu1_mpg_new;
                ep_log("perf", "VU1 code uploads: %llu, %llu of them changed the code", (unsigned long long)(n - last_n),
                       (unsigned long long)(nw - last_new));
                last_n = n; last_new = nw;
            }
            ep_log("perf", "feed: thread busy %.0f Mcycles (VU1 %.0f), EE waited %.0f Mcycles for room, max fill %.1f MB",
                   g_feed_busy_cyc / 1e6, g_vu1_cycles / 1e6, g_feed_wait_cyc / 1e6, g_feed_maxfill / 1048576.0);
            g_vu1_cycles = 0;
            g_feed_busy_cyc = g_feed_wait_cyc = g_feed_maxfill = 0;
            if (g_split) {
                static uint64_t last_gs_cyc;
                ep_log("perf", "GS thread: busy %.0f Mcycles (waiting for the GPU lock %.0f, %llu calls %.0f); the feed thread waited %.0f Mcycles for room in its queue",
                       (g_perf_gs_cyc - last_gs_cyc) / 1e6, g_gsq_lock_cyc / 1e6, (unsigned long long)g_gsq_call_n,
                       g_gsq_call_cyc / 1e6, g_gsq_full_cyc / 1e6);
                last_gs_cyc = g_perf_gs_cyc;
                g_gsq_full_cyc = g_gsq_lock_cyc = g_gsq_call_cyc = g_gsq_call_n = 0;
            }
            ep_log("perf", "present: waited %.0f Mcycles for the graphics threads, %.0f for the GPU lock; "
                   "the Direct3D present %.0f (longest %.1f Mcycles)",
                   g_pres_drain_cyc / 1e6, g_pres_lock_cyc / 1e6, g_pres_call_cyc / 1e6, g_pres_max_call_cyc / 1e6);
            g_pres_drain_cyc = g_pres_lock_cyc = g_pres_call_cyc = g_pres_max_call_cyc = 0;
        }
        g_presents = g_black_presents = 0;
        last_t = now; last_gs = g_gs_time;
    }
    if (frames % 300 == 0)
        ep_log("gfx", "%llu vsyncs, %u primitives and %u pixels in the last frame, %llu VU1 steps, "
               "%u VIF1 / %u GIF DMAs so far, GS events S/F/L %u/%u/%u IMR %llx, PMODE %llx DISPFB1 %llx",
               (unsigned long long)frames, g_gs_prims, g_gs_pixels, (unsigned long long)vu1_steps(), g_vif_dmas,
               g_gif_dmas, g_gs_events[0], g_gs_events[1], g_gs_events[2], (unsigned long long)hw_gs_priv64(0x1010),
               (unsigned long long)g_ee_priv.pmode, (unsigned long long)g_ee_priv.dispfb1);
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

/* the GS library's messages (gs_logf) into game.log */
static void gs_log_line(const char *line) { ep_log("gs", "%s", line); }

void gfx_init(void) {
    gs_log_hook = gs_log_line;
    g_vif_trace = getenv("EP_TRACE_VIF") != NULL;
    gs_reset();
    gs_set_frame_skip(config_bool("Video", "frame_skip"));
    gif_reset();
    vif1_reset();
    vu1_reset();
    gfxrec_init();
    dma_handlers[DMA_VIF1] = dma_vif1;
    dma_handlers[DMA_GIF] = dma_gif;
    fifo_hook = fifo;
    gs_priv_hook = priv_write;
    gs_event_hook = gs_event;
    vsync_hook = vsync;
    if (!getenv("EP_HEADLESS")) {
        window_open();
        g_d3d = g_wnd && !getenv("EP_GDI") && d3d_init(g_wnd);
        window_show();
        if (!g_d3d) ep_log("gfx", "presenting with GDI");
        if (g_d3d) { void *dev, *ctx; d3d_device(&dev, &ctx); overlay_init(g_wnd, dev, ctx); }   /* settings menu */
        /* the renderer: [Video] renderer = gpu | hardware | software; EP_GS_GPU_CHECK=1
         * runs the exact GPU and the software GS and compares every displayed frame
         * (slow; for testing). hardware: docs/HARDWARE_RENDERER.md, on top of gpu */
        const char *ren = config_str("Video", "renderer");
        int check = getenv("EP_GS_GPU_CHECK") != NULL;
        int hw = !check && !_stricmp(ren, "hardware");
        if (g_d3d && (check || hw || !_stricmp(ren, "gpu"))) {
            void *dev, *ctx;
            d3d_device(&dev, &ctx);
            if (gs_gpu_init(dev, ctx)) {
                gs_set_backend(check ? 2 : 1);
                if (hw && !gs_gpu_set_hw(1)) {
                    hw = 0;
                    ep_log("gfx", "hardware renderer not available: exact GPU renderer");
                }
                ep_log("gfx", "GS on the GPU%s",
                       check ? ", compared with the software GS" : hw ? " (hardware renderer)" : "");
            } else {
                ep_log("gfx", "GPU GS not available: software GS");
            }
        } else {
            ep_log("gfx", "software GS");
        }
    }
    /* The feed thread: on by default since 2026-12-07 ([Video] graphics_thread;
     * EP_ASYNC_GS=0/1 overrides for tests). With the VU1 speedups it holds the
     * 3D attack at 60 fps; each frame's work is done by the next vblank
     * (vblank_sync_hook), so there is no extra input lag. */
    /* not in lockstep: the feed thread's timing would reach the game (GS interrupts).
     * EP_FEED_IN_LOCKSTEP=1 (measuring): on all the same, for timing a lockstep replay */
    if (config_bool("Video", "graphics_thread") && (!clock_lockstep() || getenv("EP_FEED_IN_LOCKSTEP"))) {
        g_feed = (uint8_t *)malloc(FEED_SIZE);
        g_feed_check = getenv("EP_FEED_CHECK") != NULL;
        g_feed_serial = getenv("EP_FEED_SERIAL") != NULL;
        extern void (*vif_context_hook)(char *out, size_t n);
        vif_context_hook = feed_item_context;
        g_feed_inline = getenv("EP_FEED_INLINE") != NULL;
        /* the hardware's guarantee: a frame's graphics work is done by the next vblank */
        if (!getenv("EP_FEED_NO_VBLANK_SYNC")) vblank_sync_hook = feed_drain;
        g_async = 1;
        extern void (*mem_vu1_access_hook)(void);
        mem_vu1_access_hook = vu1_access_sync;
        /* [Video] gs_thread (EP_GS_SPLIT): the GS side on a thread of its own (not with the stream
         * recorder: one writer, items in processing order; nor with the diagnosis modes) */
        if (config_bool("Video", "gs_thread") && !g_feed_inline && g_feed_serial <= 0 && !g_gfxrec_on) {
            g_gsq = (uint8_t *)malloc(GSQ_SIZE);
            if (g_gsq) {
                gif_split_hook = gsq_gif;
                g_gif_split = 1;
                g_split = 1;
                CreateThread(NULL, 0, gsq_thread, NULL, 0, NULL);
            }
        }
        if (!g_feed_inline) {
            CreateThread(NULL, 0, feed_thread, NULL, 0, NULL);
            tc_return(tc_borrow(0) & ~TC_GFX);      /* the feed thread does the graphics work now */
        }
        ep_log("gfx", "graphics feed thread started%s", g_split ? ", with a GS thread ([Video] gs_thread)" : "");
    }
}
