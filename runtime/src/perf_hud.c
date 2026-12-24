/* The performance overlay's numbers (perf_hud.h). One record per vblank, on the game
 * thread: real time since the last vblank and how the game thread spent it (the game's own
 * code, graphics work done there, waiting for the graphics feed thread, presenting, idle
 * until the next event), the feed thread's busy time, the GPU's (4 vblanks late), new game
 * frames (the displayed buffer changed), presents and dropped presents, disc reads and
 * shader compiles. Cheap: a few counters per vblank; the GPU timing queries only run while
 * Detailed is shown. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "movie.h"
#include "gs.h"
#include "gs/gs_gpu.h"
#include "perf_hud.h"

volatile int64_t g_perf_disc_reads, g_perf_disc_bytes, g_perf_disc_slow;
volatile int64_t g_perf_sound_gaps;
volatile int64_t g_perf_present_drops;
volatile uint64_t g_perf_feed_cyc, g_perf_ee_wait_cyc;
extern uint64_t g_perf_gs_cyc;          /* the GS thread's work (gfx.c) */
uint64_t g_perf_gfx_cyc;
double g_perf_idle_s;

double perf_now(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* ---- the setting ---------------------------------------------------------------- */
int perf_level(void) {
    static int level, gen = -1;
    if (gen != config_generation()) {
        gen = config_generation();
        const char *s = config_str("Video", "show_fps");
        level = !_stricmp(s, "detailed") ? 2 : (!_stricmp(s, "true") || !strcmp(s, "1") || !_stricmp(s, "yes") || !_stricmp(s, "on")) ? 1 : 0;
    }
    return level;
}
const char *perf_level_next(void) {
    int l = perf_level();
    return l == 0 ? "true" : l == 1 ? "detailed" : "false";
}

/* ---- per vblank -------------------------------------------------------------------- */
typedef struct Rec {
    float dt, game, gfx, wait, present, idle, feed, gpu, gs;   /* ms */
    float frame_ms, game_ms;                                /* held values for the graph */
    uint8_t flip, shown, mark;
} Rec;
#define RING 256
static Rec g_rec[RING];
static unsigned g_nrec;                 /* records written */
static double g_tsc_per_ms = 3.0e6;

/* game frame lengths in vblanks, the last 60 frames: the usual one is the most common */
static uint8_t g_gap_hist[60];
static int g_ngap;

static int usual_gap(void) {
    int count[8] = {0};
    int n = g_ngap < 60 ? g_ngap : 60;
    for (int k = 0; k < n; k++) count[g_gap_hist[k] < 7 ? g_gap_hist[k] : 7]++;
    int best = 0;
    for (int g = 1; g < 8; g++)
        if (count[g] > count[best]) best = g;
    return n >= 10 ? best : 0;
}

/* one log line per event, at most 4 a second (the rest counted in the next line) */
static void perf_logf(const char *fmt, ...) {
    static double t0;
    static int n, held;
    double now = perf_now();
    if (now - t0 >= 1.0) { t0 = now; n = 0; }
    if (n >= 4) { held++; return; }
    n++;
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (held) { ep_log("perf", "%s (+%d not shown)", line, held); held = 0; }
    else ep_log("perf", "%s", line);
}

/* the game thread's time over the last k vblanks, for a log line */
static void breakdown(int k, char *out, size_t n) {
    float s[8] = {0};
    if (k > (int)g_nrec) k = (int)g_nrec;
    for (int j = 0; j < k; j++) {
        const Rec *r = &g_rec[(g_nrec - 1 - j) % RING];
        s[0] += r->dt; s[1] += r->game; s[2] += r->gfx; s[3] += r->wait; s[4] += r->present; s[5] += r->idle; s[6] += r->feed;
        s[7] += r->gs;
    }
    char gs[32] = "";
    if (g_perf_gs_cyc) snprintf(gs, sizeof gs, ", GS thread %.1f", s[7]);
    snprintf(out, n, "%d vblank%s %.1f ms: game %.1f, graphics %.1f, waiting for graphics %.1f, present %.1f, idle %.1f; feed thread %.1f%s; GPU %.1f",
             k, k == 1 ? "" : "s", s[0], s[1], s[2], s[3], s[4], s[5], s[6], gs, (double)g_perf_gpu_ms);
}

void perf_vblank(uint64_t dispfb, double present_s, int shown, uint32_t pic) {
    static uint32_t last_pic;
    static double last_t, last_shown_t, last_flip_t, last_idle;
    static uint64_t last_tsc, last_feed, last_wait, last_gfx, last_gs, last_fb = ~0ull;
    static int64_t last_drops, last_reads, last_bytes, last_slow, last_shaders, last_gaps;
    static float frame_ms, game_ms;
    static int since_flip;
    int level = perf_level();
    g_perf_gpu_want = level == 2;
    double now = perf_now();
    uint64_t tsc = __builtin_ia32_rdtsc();
    if (last_t == 0) {
        last_t = last_shown_t = last_flip_t = now; last_tsc = tsc; last_fb = dispfb;
        last_gfx = g_perf_gfx_cyc; last_idle = g_perf_idle_s;
        last_feed = g_perf_feed_cyc; last_wait = g_perf_ee_wait_cyc; last_gs = g_perf_gs_cyc;
        return;
    }
    double dt = (now - last_t) * 1000.0;
    if (dt > 1.0) g_tsc_per_ms = g_tsc_per_ms * 0.9 + 0.1 * (double)(tsc - last_tsc) / dt;
    Rec r;
    memset(&r, 0, sizeof r);
    r.dt = (float)dt;
    r.gfx = (float)((double)(g_perf_gfx_cyc - last_gfx) / g_tsc_per_ms);
    r.idle = (float)((g_perf_idle_s - last_idle) * 1000.0);
    r.wait = (float)((double)(g_perf_ee_wait_cyc - last_wait) / g_tsc_per_ms);
    r.feed = (float)((double)(g_perf_feed_cyc - last_feed) / g_tsc_per_ms);
    r.gs = (float)((double)(g_perf_gs_cyc - last_gs) / g_tsc_per_ms);
    r.present = (float)(present_s * 1000.0);
    r.game = r.dt - r.gfx - r.idle - r.wait - r.present;
    if (r.game < 0) r.game = 0;
    r.gpu = g_perf_gpu_ms;
    r.shown = (uint8_t)(shown != 0);
    if (shown) { frame_ms = (float)((now - last_shown_t) * 1000.0); last_shown_t = now; }
    since_flip++;
    int ff = fast_forward_running();
    if (dispfb != last_fb) {
        last_fb = dispfb;
        r.flip = 1;
        game_ms = (float)((now - last_flip_t) * 1000.0);
        last_flip_t = now;
        int usual = usual_gap();
        if (level == 2 && !ff && usual && since_flip > usual) {
            r.mark |= 8;
            char b[384];
            g_rec[g_nrec % RING] = r;       /* this vblank counts in the breakdown */
            g_nrec++;
            breakdown(since_flip, b, sizeof b);
            g_nrec--;
            perf_logf("uneven: a game frame lasted %d vblanks (usual %d), %.1f ms | over its %s", since_flip, usual,
                      (double)game_ms, b);
        }
        g_gap_hist[g_ngap++ % 60] = (uint8_t)(since_flip < 255 ? since_flip : 255);
        since_flip = 0;
    }
    /* skipped pictures: a finished picture that was never presented (the one before it
     * was shown late, or twice). Fast forward shows only some vblanks on purpose. */
    if (shown && pic) {
        if (last_pic && pic > last_pic + 1 && pic - last_pic < 60 && !ff) {
            r.mark |= 16;
            if (level == 2)
                perf_logf("skipped picture: %u finished picture%s never shown (the one before was shown late)",
                          pic - last_pic - 1, pic - last_pic - 1 == 1 ? "" : "s");
        }
        last_pic = pic;
    }
    int64_t drops = g_perf_present_drops, reads = g_perf_disc_reads, bytes = g_perf_disc_bytes, slow = g_perf_disc_slow,
            shaders = g_perf_shader_compiles, gaps = g_perf_sound_gaps;
    if (drops != last_drops) r.mark |= 1;
    if (reads != last_reads) r.mark |= 2;
    if (shaders != last_shaders) r.mark |= 4;
    if (gaps != last_gaps) r.mark |= 32;
    if (level == 2 && !ff) {
        char b[384];
        if (drops != last_drops || dt > 25.0) {
            g_rec[g_nrec % RING] = r;
            g_nrec++;
            breakdown(1, b, sizeof b);
            g_nrec--;
            perf_logf("%s%s | this %s%s%s", dt > 25.0 ? "long vblank" : "",
                      drops != last_drops ? (dt > 25.0 ? ", present dropped (Windows' queue full)" : "present dropped (Windows' queue full)") : "",
                      b, reads != last_reads ? "; disc read" : "", shaders != last_shaders ? "; shader compiled" : "");
        }
        if (slow != last_slow) perf_logf("slow disc read (%lld bytes read this vblank)", (long long)(bytes - last_bytes));
    }
    r.frame_ms = frame_ms;
    r.game_ms = game_ms;
    g_rec[g_nrec % RING] = r;
    g_nrec++;
    last_t = now; last_tsc = tsc; last_gfx = g_perf_gfx_cyc; last_idle = g_perf_idle_s;
    last_feed = g_perf_feed_cyc; last_wait = g_perf_ee_wait_cyc; last_gs = g_perf_gs_cyc;
    last_drops = drops; last_reads = reads; last_bytes = bytes; last_slow = slow; last_shaders = shaders;
    last_gaps = gaps;
}

/* ---- for drawing ------------------------------------------------------------------- */
void perf_view(PerfView *v) {
    memset(v, 0, sizeof *v);
    unsigned n = g_nrec < PERF_HIST ? g_nrec : PERF_HIST;
    v->n = (int)n;
    for (unsigned k = 0; k < n; k++) {
        const Rec *r = &g_rec[(g_nrec - n + k) % RING];
        v->frame_ms[k] = r->frame_ms;
        v->game_ms[k] = r->game_ms;
        v->mark[k] = r->mark;
        if (r->mark & 1) v->drops++;
        if (r->mark & 2) v->disc_reads++;
        if (r->mark & 4) v->shaders++;
        if (r->mark & 8) v->uneven++;
        if (r->mark & 16) v->skipped++;
        if (r->mark & 32) v->sound_gaps++;
    }
    /* the last second (real time) */
    double span = 0;
    int vbl = 0, shown = 0, flips = 0, nf = 0, since = 0, first_flip = 1;
    float fmin = 1e9f, fmax = 0, fsum = 0;
    double sums[8] = {0};
    for (unsigned k = 0; k < g_nrec && k < RING && span < 1000.0; k++) {
        const Rec *r = &g_rec[(g_nrec - 1 - k) % RING];
        span += r->dt;
        vbl++;
        sums[0] += r->game; sums[1] += r->gfx; sums[2] += r->wait; sums[3] += r->present; sums[4] += r->idle;
        sums[5] += r->feed; sums[6] += r->gpu; sums[7] += r->gs;
        if (r->shown) {
            shown++;
            if (r->frame_ms > 0) {
                nf++; fsum += r->frame_ms;
                if (r->frame_ms < fmin) fmin = r->frame_ms;
                if (r->frame_ms > fmax) fmax = r->frame_ms;
            }
        }
        /* game frames counted backwards: the vblanks between flips */
        since++;
        if (r->flip) {
            flips++;
            if (!first_flip) v->gaps[since <= 5 ? since - 1 : 5]++;
            first_flip = 0;
            since = 0;
        }
    }
    if (span > 0) {
        double sp = clock_speed();
        v->vps = (float)(vbl * 1000.0 / span);
        v->fps_shown = (float)(shown * 1000.0 / span);
        v->fps_game = (float)(flips * 1000.0 / span);
        v->speed = (float)(sp * 100.0);
        v->game_ms_avg = (float)(sums[0] / vbl); v->gfx_ms = (float)(sums[1] / vbl); v->wait_ms = (float)(sums[2] / vbl);
        v->present_ms = (float)(sums[3] / vbl); v->idle_ms = (float)(sums[4] / vbl); v->feed_ms = (float)(sums[5] / vbl);
        v->gpu_ms = (float)(sums[6] / vbl);
        v->gs_ms = (float)(sums[7] / vbl);
    }
    if (nf) { v->frame_avg = fsum / nf; v->frame_min = fmin; v->frame_max = fmax; }
    v->async = g_perf_feed_cyc != 0;
    v->split = g_perf_gs_cyc != 0;
    v->gpu = g_gs_backend != 0 && g_perf_gpu_ms > 0;
    if (g_gs_backend == 0) snprintf(v->renderer, sizeof v->renderer, "Software");
    else if (gs_gpu_hw_on()) {
        int s = gs_hw_scale();
        if (s > 1) snprintf(v->renderer, sizeof v->renderer, "GPU (fast) %dx, %dx%d", s, 640 * s, 448 * s);
        else snprintf(v->renderer, sizeof v->renderer, "GPU (fast), native");
    } else snprintf(v->renderer, sizeof v->renderer, "GPU (exact)");
}
