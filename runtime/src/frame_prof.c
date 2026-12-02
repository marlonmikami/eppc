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
#define FP_MAX_THREADS 4

volatile int g_frame_prof_on;
static int g_enabled = -1;                  /* EP_FRAME_PROFILE given */
static double g_from, g_to;
static const char *g_name[FP_MAX_CAT];
static int g_ncat;
static double g_tsc_per_ms;

/* Per measured thread: a zone stack and cycle totals. Thread 0 is the one
 * that calls frame_prof_frame (the frame's owner); others are registered with
 * frame_prof_thread and only ever write their own slot. Their totals are read
 * by thread 0 at each frame end (cumulative, so a frame's share is the
 * difference; a zone still open at that moment is counted when it closes). */
typedef struct {
    volatile DWORD id;
    const char *name;
    int base;                               /* category of time outside zones */
    int stack[FP_MAX_DEPTH], sp;
    uint64_t last;
    volatile uint64_t total[FP_MAX_CAT];    /* cumulative cycles */
    uint64_t seen[FP_MAX_CAT];              /* thread 0: totals at the last frame end */
    char pad[64];
} FpThread;
static FpThread g_th[FP_MAX_THREADS];
static volatile LONG g_nth = 1;

/* per-frame rows, written as CSV at the end (all category names are known by
 * then: zones register themselves the first time their code runs) */
typedef struct { float game_s, wall_ms, ms[FP_MAX_THREADS][FP_MAX_CAT]; } FpRow;
static FpRow *g_rows;
static long g_nrows, g_caprows;
static uint64_t g_frame_start;
/* summary: all frames, and frames over the budget */
static double g_sum_all[FP_MAX_THREADS][FP_MAX_CAT], g_sum_slow[FP_MAX_THREADS][FP_MAX_CAT];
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
    g_th[0].name = "";
    if (!g_enabled) return;
    char *end;
    g_from = strtod(e, &end);
    g_to = *end == ',' ? strtod(end + 1, NULL) : 1e30;
    g_tsc_per_ms = calibrate();
    atexit(frame_prof_finish);
}

int frame_prof_category(const char *name) {
    static SRWLOCK lock = SRWLOCK_INIT;     /* threads register zones concurrently */
    AcquireSRWLockExclusive(&lock);
    int r = 0;
    for (int k = 0; k < g_ncat; k++)
        if (!strcmp(g_name[k], name)) { r = k; goto out; }
    if (g_ncat < FP_MAX_CAT) { g_name[g_ncat] = name; r = g_ncat++; }
out:
    ReleaseSRWLockExclusive(&lock);
    return r;
}

void frame_prof_thread(const char *name, const char *base_name) {
    if (g_enabled <= 0) return;
    LONG k = InterlockedIncrement(&g_nth) - 1;
    if (k >= FP_MAX_THREADS) return;
    FpThread *t = &g_th[k];
    t->name = name;
    t->base = frame_prof_category(base_name);
    t->last = __builtin_ia32_rdtsc();
    __atomic_store_n(&t->id, GetCurrentThreadId(), __ATOMIC_RELEASE);
}

static FpThread *this_thread(void) {
    DWORD id = GetCurrentThreadId();
    int n = g_nth < FP_MAX_THREADS ? (int)g_nth : FP_MAX_THREADS;
    for (int k = 0; k < n; k++)
        if (g_th[k].id == id) return &g_th[k];
    return NULL;
}

static void account(FpThread *t, uint64_t now) {
    int cur = t->sp ? t->stack[t->sp - 1 < FP_MAX_DEPTH ? t->sp - 1 : FP_MAX_DEPTH - 1] : t->base;
    __atomic_store_n(&t->total[cur], t->total[cur] + (now - t->last), __ATOMIC_RELAXED);
    t->last = now;
}

void frame_prof_push(int cat) {
    FpThread *t = this_thread();
    if (!t) return;
    account(t, __builtin_ia32_rdtsc());
    if (t->sp < FP_MAX_DEPTH) t->stack[t->sp] = cat;
    t->sp++;
}

void frame_prof_pop(void) {
    FpThread *t = this_thread();
    if (!t) return;
    account(t, __builtin_ia32_rdtsc());
    if (t->sp > 0) t->sp--;
}

void frame_prof_frame(void) {
    if (g_enabled <= 0) return;
    double t = host_seconds();
    uint64_t now = __builtin_ia32_rdtsc();
    FpThread *m = &g_th[0];
    int nth = g_nth < FP_MAX_THREADS ? (int)g_nth : FP_MAX_THREADS;
    if (!g_frame_prof_on) {
        if (t < g_from || t > g_to) return;
        /* the window starts: this thread is the frame's owner */
        m->id = GetCurrentThreadId();
        m->sp = 0;
        m->last = g_frame_start = now;
        for (int k = 0; k < nth; k++)
            for (int c = 0; c < FP_MAX_CAT; c++) g_th[k].seen[c] = g_th[k].total[c];
        g_frame_prof_on = 1;
        ep_log("fprof", "frame profile from %.1f s -> frameprof.csv", t);
        return;
    }
    account(m, now);
    double wall = (double)(now - g_frame_start) / g_tsc_per_ms;
    int slow = wall > g_budget_ms;
    if (g_nrows == g_caprows) {
        g_caprows = g_caprows ? g_caprows * 2 : 4096;
        g_rows = (FpRow *)realloc(g_rows, (size_t)g_caprows * sizeof *g_rows);
    }
    FpRow *r = g_rows ? &g_rows[g_nrows++] : NULL;
    if (r) { memset(r, 0, sizeof *r); r->game_s = (float)t; r->wall_ms = (float)wall; }
    for (int k = 0; k < nth; k++)
        for (int c = 0; c < g_ncat; c++) {
            uint64_t tot = __atomic_load_n(&g_th[k].total[c], __ATOMIC_RELAXED);
            double ms = (double)(tot - g_th[k].seen[c]) / g_tsc_per_ms;
            g_th[k].seen[c] = tot;
            if (r) r->ms[k][c] = (float)ms;
            g_sum_all[k][c] += ms;
            if (slow) g_sum_slow[k][c] += ms;
        }
    g_wall_all += wall;
    if (slow) { g_wall_slow += wall; g_n_slow++; }
    g_frame_start = now;
    if (t > g_to) frame_prof_finish();
}

/* the columns: every (thread, category) that was ever non-zero */
static int used(int k, int c) { return g_sum_all[k][c] > 0; }

static void summary_line(const char *what, double wall, double sum[FP_MAX_THREADS][FP_MAX_CAT], double n) {
    char line[900];
    int len = snprintf(line, sizeof line, "%-11s %6.2f wall =", what, wall / n);
    int nth = g_nth < FP_MAX_THREADS ? (int)g_nth : FP_MAX_THREADS;
    for (int k = 0; k < nth; k++) {
        if (k && len < 800) len += snprintf(line + len, sizeof line - (size_t)len, " | %s:", g_th[k].name);
        for (int c = 0; c < g_ncat && len < 800; c++)
            if (used(k, c))
                len += snprintf(line + len, sizeof line - (size_t)len, " %s %.2f", g_name[c], sum[k][c] / n);
    }
    ep_log("fprof", "%s", line);
}

void frame_prof_finish(void) {
    if (!g_frame_prof_on) return;
    g_frame_prof_on = 0;
    if (!g_nrows) return;
    int nth = g_nth < FP_MAX_THREADS ? (int)g_nth : FP_MAX_THREADS;
    FILE *csv = fopen("frameprof.csv", "w");
    if (csv) {
        fprintf(csv, "frame,game_s,wall_ms");
        for (int k = 0; k < nth; k++)
            for (int c = 0; c < g_ncat; c++)
                if (used(k, c)) fprintf(csv, k ? ",%s.%s" : ",%s%s", g_th[k].name, g_name[c]);
        fprintf(csv, "\n");
        for (long i = 0; i < g_nrows; i++) {
            fprintf(csv, "%ld,%.3f,%.3f", i, g_rows[i].game_s, g_rows[i].wall_ms);
            for (int k = 0; k < nth; k++)
                for (int c = 0; c < g_ncat; c++)
                    if (used(k, c)) fprintf(csv, ",%.3f", g_rows[i].ms[k][c]);
            fprintf(csv, "\n");
        }
        fclose(csv);
    }
    ep_log("fprof", "%ld frames, %ld slow (over %.1f ms); average ms per frame:", g_nrows, g_n_slow, g_budget_ms);
    summary_line("all frames", g_wall_all, g_sum_all, (double)g_nrows);
    if (g_n_slow) summary_line("slow frames", g_wall_slow, g_sum_slow, (double)g_n_slow);
}
