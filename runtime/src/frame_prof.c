/* Frame profiler (see frame_prof.h, docs/FRAME_PROFILER.md). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "frame_prof.h"

/* the host hooks: the game clock (seconds) and the log */
double host_seconds(void);
void ep_log(const char *chan, const char *fmt, ...);

#define FP_MAX_CAT 16
#define FP_MAX_DEPTH 32

volatile int g_frame_prof_on;
static int g_enabled = -1;                  /* EP_FRAME_PROFILE given */
static double g_from, g_to;
static DWORD g_thread;                      /* the measured thread */
static const char *g_name[FP_MAX_CAT];
static int g_ncat;
static int g_stack[FP_MAX_DEPTH], g_sp;
static uint64_t g_last;                     /* tsc of the last switch */
static uint64_t g_cyc[FP_MAX_CAT];          /* this frame, exclusive */
static uint64_t g_frame_start;
static double g_tsc_per_ms;
/* per-frame rows, written as CSV at the end (all category names are known by
 * then: zones register themselves the first time their code runs) */
typedef struct { float game_s, wall_ms, ms[FP_MAX_CAT]; } FpRow;
static FpRow *g_rows;
static long g_nrows, g_caprows;
/* summary: all frames, and frames over the budget */
static uint64_t g_sum_all[FP_MAX_CAT], g_sum_slow[FP_MAX_CAT];
static double g_wall_all, g_wall_slow;
static long g_n_slow;
static double g_budget_ms = 1000.0 / 60.0 * 1.1;   /* "slow": over 110 % of a 60 Hz frame */

static double calibrate(void) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    uint64_t t0 = __builtin_ia32_rdtsc();
    Sleep(20);
    QueryPerformanceCounter(&b);
    uint64_t t1 = __builtin_ia32_rdtsc();
    double ms = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
    return (double)(t1 - t0) / ms;
}

void frame_prof_init(const char *base_name) {
    if (g_enabled >= 0) return;
    const char *e = getenv("EP_FRAME_PROFILE");
    g_enabled = e != NULL;
    g_name[0] = base_name ? base_name : "base";
    g_ncat = 1;
    if (!g_enabled) return;
    char *end;
    g_from = strtod(e, &end);
    g_to = *end == ',' ? strtod(end + 1, NULL) : 1e30;
    g_tsc_per_ms = calibrate();
    atexit(frame_prof_finish);
}

int frame_prof_category(const char *name) {
    for (int k = 0; k < g_ncat; k++)
        if (!strcmp(g_name[k], name)) return k;
    if (g_ncat >= FP_MAX_CAT) return 0;
    g_name[g_ncat] = name;
    return g_ncat++;
}

static void account(uint64_t now) {
    int cur = g_sp ? g_stack[g_sp - 1] : 0;
    g_cyc[cur] += now - g_last;
    g_last = now;
}

void frame_prof_push(int cat) {
    if (GetCurrentThreadId() != g_thread) return;
    uint64_t now = __builtin_ia32_rdtsc();
    account(now);
    if (g_sp < FP_MAX_DEPTH) g_stack[g_sp] = cat;
    g_sp++;
}

void frame_prof_pop(void) {
    if (GetCurrentThreadId() != g_thread) return;
    uint64_t now = __builtin_ia32_rdtsc();
    account(now);
    if (g_sp > 0) g_sp--;
}

void frame_prof_frame(void) {
    if (g_enabled <= 0) return;
    double t = host_seconds();
    uint64_t now = __builtin_ia32_rdtsc();
    if (!g_frame_prof_on) {
        if (t < g_from || t > g_to) return;
        /* the window starts: this thread is the measured one */
        g_thread = GetCurrentThreadId();
        memset(g_cyc, 0, sizeof g_cyc);
        g_sp = 0;
        g_last = g_frame_start = now;
        g_frame_prof_on = 1;
        ep_log("fprof", "frame profile from %.1f s -> frameprof.csv", t);
        return;
    }
    account(now);
    double wall = (double)(now - g_frame_start) / g_tsc_per_ms;
    int slow = wall > g_budget_ms;
    if (g_nrows == g_caprows) {
        g_caprows = g_caprows ? g_caprows * 2 : 4096;
        g_rows = (FpRow *)realloc(g_rows, (size_t)g_caprows * sizeof *g_rows);
    }
    if (g_rows) {
        FpRow *r = &g_rows[g_nrows++];
        memset(r, 0, sizeof *r);
        r->game_s = (float)t;
        r->wall_ms = (float)wall;
        for (int k = 0; k < g_ncat; k++) r->ms[k] = (float)((double)g_cyc[k] / g_tsc_per_ms);
    }
    for (int k = 0; k < g_ncat; k++) {
        g_sum_all[k] += g_cyc[k];
        if (slow) g_sum_slow[k] += g_cyc[k];
    }
    g_wall_all += wall;
    if (slow) { g_wall_slow += wall; g_n_slow++; }
    memset(g_cyc, 0, sizeof g_cyc);
    g_frame_start = now;
    if (t > g_to) frame_prof_finish();
}

void frame_prof_finish(void) {
    if (!g_frame_prof_on) return;
    g_frame_prof_on = 0;
    if (!g_nrows) return;
    FILE *csv = fopen("frameprof.csv", "w");
    if (csv) {
        fprintf(csv, "frame,game_s,wall_ms");
        for (int k = 0; k < g_ncat; k++) fprintf(csv, ",%s", g_name[k]);
        fprintf(csv, "\n");
        for (long i = 0; i < g_nrows; i++) {
            fprintf(csv, "%ld,%.3f,%.3f", i, g_rows[i].game_s, g_rows[i].wall_ms);
            for (int k = 0; k < g_ncat; k++) fprintf(csv, ",%.3f", g_rows[i].ms[k]);
            fprintf(csv, "\n");
        }
        fclose(csv);
    }
    char line[600];
    int n;
    ep_log("fprof", "%ld frames, %ld slow (over %.1f ms); average ms per frame:", g_nrows, g_n_slow, g_budget_ms);
    n = snprintf(line, sizeof line, "all frames  %6.2f wall =", g_wall_all / (double)g_nrows);
    for (int k = 0; k < g_ncat && n < 500; k++)
        n += snprintf(line + n, sizeof line - (size_t)n, " %s %.2f", g_name[k],
                      (double)g_sum_all[k] / g_tsc_per_ms / (double)g_nrows);
    ep_log("fprof", "%s", line);
    if (g_n_slow) {
        n = snprintf(line, sizeof line, "slow frames %6.2f wall =", g_wall_slow / (double)g_n_slow);
        for (int k = 0; k < g_ncat && n < 500; k++)
            n += snprintf(line + n, sizeof line - (size_t)n, " %s %.2f", g_name[k],
                          (double)g_sum_slow[k] / g_tsc_per_ms / (double)g_n_slow);
        ep_log("fprof", "%s", line);
    }
}
