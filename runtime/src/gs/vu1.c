/* VU1: runs microprograms, recompiled when available, else interpreted.
 *
 * The semantics live in vu1_core.h (vu1_step). Whenever MPG has changed the
 * micro memory, it is matched against the recompiled programs (generated/vu1,
 * tools/vu1gen.py: the programs on the disc, and any images saved earlier;
 * vu1_compiled.h). A run uses the longest matched program that holds its
 * start; with none it is interpreted and the image is saved for the generator
 * (EP_VU1_CAPTURE, default vu1_images next to the program; game code: never
 * commit it).
 *
 * Switches: EP_VU1_INTERP=1 always interpret; EP_VU1_CHECK=1 run both on
 * the same state and report any difference (registers, VU memory, kicks);
 * EP_VU1_TRACE / EP_VU1_DUMP with EP_GS_DEBUG_FRAME (interpreter only).
 */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include "hw.h"
#include "gif.h"
#include "gs.h"
#include "vu1_core.h"
#include "../frame_prof.h"
#include "vu1_compiled.h"
#include "thread_check.h"

Vu1State g_v1;
uint64_t g_vu1_cycles;      /* host cycles spent in VU1 (statistics) */
uint64_t g_vu1_kick_cycles; /* of which in XGKICK (GIF + GS front end) */
volatile int g_vu1_runaways;  /* programs stopped at the step limit (the watchdog reads it) */

uint32_t vu1_tpc(void) { return g_v1.tpc * 8; }
uint64_t vu1_steps(void) { return g_v1.t.steps; }

/* ---- the code image ---------------------------------------------------------- */
static int g_code_dirty = 1;
static uint64_t g_code_hash;            /* of the whole 16 KB (names saved images) */
static Vu1CompiledFn g_code_fn;         /* the program picked for the current run */
static const Vu1Compiled *g_match[8];   /* recompiled programs the memory holds */
static int g_nmatch;
static int g_flags_used_all;            /* the whole memory reads MAC/status flags */

uint64_t g_vu1_mpg_n, g_vu1_mpg_new;    /* VIF MPG uploads; those that changed the code */
void vu1_code_changed(uint32_t byte_addr, uint32_t bytes) {
    (void)byte_addr; (void)bytes;
    g_code_dirty = 1;
}

/* where images (and recorded jump targets) go: EP_VU1_CAPTURE or vu1_images
 * next to the program */
static void image_dir(char *dir, size_t size) {
    const char *env = getenv("EP_VU1_CAPTURE");
    if (env) {
        snprintf(dir, size, "%s", env);
    } else {
        DWORD n = GetModuleFileNameA(NULL, dir, (DWORD)size);
        char *slash = n ? strrchr(dir, '\\') : NULL;
        if (slash) strcpy(slash, "\\vu1_images"); else strcpy(dir, "vu1_images");
    }
    CreateDirectoryA(dir, NULL);
}

static void capture_image(uint64_t h) {
    static int disabled = -1;
    static uint64_t saved[64];
    static int nsaved;
    if (disabled < 0) disabled = getenv("EP_VU1_NO_CAPTURE") != NULL;
    if (disabled) return;
    for (int k = 0; k < nsaved; k++) if (saved[k] == h) return;
    if (nsaved < 64) saved[nsaved++] = h;
    char dir[MAX_PATH];
    image_dir(dir, sizeof dir);
    char path[MAX_PATH + 32];
    snprintf(path, sizeof path, "%s\\%016llx.bin", dir, (unsigned long long)h);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
    FILE *f = fopen(path, "wb");
    if (f) { fwrite(g_vu1_code, 1, 0x4000, f); fclose(f); }
    ep_log("vu1", "new micro image %016llx saved to %s (run tools/vu1gen.py to recompile it)",
           (unsigned long long)h, path);
}

/* pairs the recompiled code had to hand to the interpreter, per image (the
 * game re-uploads the same images all the time: remember them by hash) */
static struct { uint64_t hash; uint8_t seen[2048]; } g_targets[16];

static void record_target(uint32_t pc) {
    int k = 0;
    while (k < 16 && g_targets[k].hash && g_targets[k].hash != g_code_hash) k++;
    if (k == 16) return;
    g_targets[k].hash = g_code_hash;
    if (g_targets[k].seen[pc & 0x7FF]) return;
    g_targets[k].seen[pc & 0x7FF] = 1;
    ep_log("vu1", "image %016llx: jump to pair %03x without a label (or outside the program), interpreted",
           (unsigned long long)g_code_hash, pc & 0x7FF);
    if (getenv("EP_VU1_NO_CAPTURE")) return;
    char dir[MAX_PATH], path[MAX_PATH + 40];
    image_dir(dir, sizeof dir);
    snprintf(path, sizeof path, "%s\\%016llx.targets", dir, (unsigned long long)g_code_hash);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "%03x\n", pc & 0x7FF); fclose(f); }
}

int vu1_continue(Vu1Run *st, uint32_t pc, uint32_t budget) {
    record_target(pc);
    for (; budget; budget--) {
        uint32_t lo, hi;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        int next = vu1_step(st, pc, lo, hi);
        if (next < 0) { vu1_run_end(st); return 1; }
        pc = (uint32_t)next;
    }
    vu1_run_end(st);
    return 0;
}

static void code_update(void) {
    g_code_dirty = 0;
    g_nmatch = vu1_compiled_match(g_vu1_code, g_match, 8, &g_code_hash);
    /* flags are only computed when some code can read them (FSxx / FMxx) */
    g_flags_used_all = 0;
    for (uint32_t pc = 0; pc < 2048 && !g_flags_used_all; pc++) {
        uint32_t lo, hi;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        uint32_t op = lo >> 25;
        if (!(hi & 0x80000000u) && ((op >= 0x14 && op <= 0x18) || op == 0x1A || op == 0x1B)) g_flags_used_all = 1;
    }
}

/* the program for a run from byte address addr: the recompiled one (its own
 * "flags used", as its code was generated with), else the interpreter (the
 * whole memory's) and the image is saved once */
static void code_pick(uint32_t addr) {
    static uint64_t captured;
    const Vu1Compiled *e = vu1_compiled_pick(g_match, g_nmatch, (addr / 8) & 0x7FF);
    g_code_fn = e ? e->run : NULL;
    g_v1.flags_used = e ? e->flags_used : g_flags_used_all;
    if (!e && captured != g_code_hash) {
        captured = g_code_hash;
        ep_log("vu1", "image %016llx: no recompiled program holds pair %03x, interpreted",
               (unsigned long long)g_code_hash, (addr / 8) & 0x7FF);
        capture_image(g_code_hash);
    }
}

/* ---- XGKICK ------------------------------------------------------------------- */
/* check mode: 1 = record kicks without sending them, 2 = record and send */
static int g_kick_mode;
static uint64_t g_kick_log[256];
static int g_nkicks;

static void vu1_xgkick_body(uint32_t addr);
void vu1_xgkick(uint32_t addr) {
    TC_ON(TC_GFX);
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("gs_kick");
    FP_PUSH(fp_cat);
    vu1_xgkick_body(addr);
    FP_POP();
}

static void vu1_xgkick_body(uint32_t addr) {
    /* PATH1 reads VU1 memory from addr until the end of the packet (EOP),
     * wrapping at the end of the 16 KB */
    static uint32_t buf[0x4000 / 4];
    uint32_t start = (addr * 16) & 0x3FF0;
    memcpy(buf, g_vu1_data + start, 0x4000 - start);
    memcpy((uint8_t *)buf + (0x4000 - start), g_vu1_data, start);
    if (g_kick_mode) {
        /* a fingerprint of the packet: address and the first 64 quadwords */
        uint64_t h = 1469598103934665603ull ^ start;
        for (int k = 0; k < 256; k++) { h ^= buf[k]; h *= 1099511628211ull; }
        if (g_nkicks < 256) g_kick_log[g_nkicks++] = h;
        if (g_kick_mode == 1) return;
    }
    if (g_gs_debug && getenv("EP_VU1_DUMP")) {
        static int dumped;
        if (!dumped++) {
            FILE *f = fopen("vu1_code.bin", "wb");
            if (f) { fwrite(g_vu1_code, 1, 0x4000, f); fclose(f); }
            f = fopen("vu1_data.bin", "wb");
            if (f) { fwrite(g_vu1_data, 1, 0x4000, f); fclose(f); }
        }
    }
    uint64_t kc0 = __builtin_ia32_rdtsc();
    uint32_t used = gif_transfer(1, buf, 0x400);
    g_vu1_kick_cycles += __builtin_ia32_rdtsc() - kc0;
    if (g_gs_debug)
        ep_log("vu1", "XGKICK %04x: tag %08x %08x %08x %08x, %u qwords", start, buf[0], buf[1], buf[2], buf[3], used);
    if (g_gs_debug > 1 && used <= 32)
        for (uint32_t k = 1; k < used; k++)
            ep_log("vu1", "   qw %2u: %08x %08x %08x %08x", k, buf[4 * k], buf[4 * k + 1], buf[4 * k + 2], buf[4 * k + 3]);
}

/* ---- the interpreter ----------------------------------------------------------- */
static int interpret(uint32_t addr) {
    uint32_t pc = (addr / 8) & 0x7FF;
    Vu1Run st;
    vu1_run_begin(&st);
    /* EP_VU1_TRACE=1 with EP_GS_DEBUG_FRAME: every register change of the
     * frame's first program (or the one at a hex address), one line per pair */
    /* EP_VU1_TRACE_HASH=<image hash>: only runs of that micro image (the game
     * swaps images within a frame); EP_VU1_TRACE_COUNT=n: trace n runs (1) */
    static int trace_done, trace_max = -1;
    static uint64_t trace_hash;
    if (trace_max < 0) {
        trace_max = getenv("EP_VU1_TRACE_COUNT") ? atoi(getenv("EP_VU1_TRACE_COUNT")) : 1;
        trace_hash = getenv("EP_VU1_TRACE_HASH") ? strtoull(getenv("EP_VU1_TRACE_HASH"), NULL, 16) : 0;
    }
    const char *tr = g_gs_debug ? getenv("EP_VU1_TRACE") : NULL;
    int trace = tr && trace_done < trace_max && (!trace_hash || trace_hash == g_code_hash) &&
                (!strcmp(tr, "1") || strtoul(tr, NULL, 16) == addr);
    if (trace) { trace_done++; ep_log("vu1", "trace of program %04x (image %016llx)", addr, (unsigned long long)g_code_hash); }
    U128 tvf[32], tacc;
    uint32_t tvi[32];
    for (uint32_t steps = 0; steps < 4000000; steps++) {
        uint32_t lo, hi;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        if (trace) { memcpy(tvf, V1R.vf, sizeof tvf); memcpy(tvi, V1R.vi, sizeof tvi); tacc = V1R.vacc; }
        int next = vu1_step(&st, pc, lo, hi);
        if (trace) {
            char line[1024];
            int n = snprintf(line, sizeof line, "%04x:", pc * 8);
            for (int r = 1; r < 32; r++)
                if (memcmp(&tvf[r], &V1R.vf[r], 16) && n < 900)
                    n += snprintf(line + n, sizeof line - (size_t)n, " vf%d=(%g %g %g %g)", r, V1R.vf[r].f[0],
                                  V1R.vf[r].f[1], V1R.vf[r].f[2], V1R.vf[r].f[3]);
            if (memcmp(&tacc, &V1R.vacc, 16) && n < 900)
                n += snprintf(line + n, sizeof line - (size_t)n, " acc=(%g %g %g %g)", V1R.vacc.f[0], V1R.vacc.f[1],
                              V1R.vacc.f[2], V1R.vacc.f[3]);
            for (int r = 1; r < 32; r++)
                if (tvi[r] != V1R.vi[r] && n < 980) n += snprintf(line + n, sizeof line - (size_t)n, " vi%d=%x", r, V1R.vi[r]);
            ep_log("vu1", "%s", line);
        }
        if (next < 0) { vu1_run_end(&st); return 1; }
        pc = (uint32_t)next;
    }
    vu1_run_end(&st);
    return 0;
}

/* ---- check mode: both ways from the same state ----------------------------------- */
static void check_run(uint32_t addr) {
    static Vu1State s0, s1;
    static uint8_t d0[0x4000], d1[0x4000];
    static uint64_t k1[256];
    static int reported, runs;
    s0 = g_v1;
    memcpy(d0, g_vu1_data, sizeof d0);
    g_kick_mode = 1; g_nkicks = 0;
    interpret(addr);
    s1 = g_v1;
    memcpy(d1, g_vu1_data, sizeof d1);
    int n1 = g_nkicks;
    memcpy(k1, g_kick_log, sizeof k1);
    g_v1 = s0;
    memcpy(g_vu1_data, d0, sizeof d0);
    g_kick_mode = 2; g_nkicks = 0;
    g_code_fn(addr);
    g_kick_mode = 0;
    runs++;
    s1.t.steps = g_v1.t.steps;
    /* compare what the next run sees: it starts by committing every pending
     * flag update (vu1_run_begin), so flags still in flight at the end may
     * differ in timing without being observable (skipped updates, fskip) */
    {   /* and pending Q/P results due by now: vu1_run_body commits them right
         * after the run (the recompiled code commits only where Q/P are read) */
        Vu1State save = g_v1;
        g_v1 = s1; v1_commit_pending(&g_v1.t); v1_commit_flags(&g_v1.t, 1); s1 = g_v1;
        g_v1 = save; v1_commit_pending(&g_v1.t); v1_commit_flags(&g_v1.t, 1);
    }
    char what[160] = "";
    int nw = 0;
#define DIFF(cond, name) if (cond) nw += snprintf(what + nw, sizeof what - (size_t)nw, "%s%s", nw ? ", " : "", name)
    DIFF(memcmp(&s1.R.vf, &g_v1.R.vf, sizeof s1.R.vf), "VF registers");
    DIFF(memcmp(&s1.R.vi, &g_v1.R.vi, sizeof s1.R.vi), "VI/control registers");
    DIFF(memcmp(&s1.R.vacc, &g_v1.R.vacc, sizeof s1.R.vacc), "ACC");
    DIFF(s1.t.cycle != g_v1.t.cycle, "cycle count");
    DIFF(s1.mac != g_v1.mac || s1.status != g_v1.status, "MAC/status");
    DIFF(s1.tpc != g_v1.tpc, "TPC");
    DIFF(memcmp(d1, g_vu1_data, sizeof d1), "VU1 data memory");
    DIFF(n1 != g_nkicks || memcmp(k1, g_kick_log, (size_t)n1 * 8), "XGKICK packets");
#undef DIFF
    if (nw && reported++ < 20) {
        ep_log("vu1", "CHECK: program %04x of image %016llx differs in %s (run %d)", addr,
               (unsigned long long)g_code_hash, what, runs);
        for (int k = 0; k < 32; k++)          /* which VI/control register, interpreter vs recompiled */
            if (s1.R.vi[k] != g_v1.R.vi[k])
                ep_log("vu1", "CHECK:   vi[%d] interpreter %08x recompiled %08x", k, s1.R.vi[k], g_v1.R.vi[k]);
    }
    if (runs % 20000 == 0) ep_log("vu1", "CHECK: %d runs compared, %d differences", runs, reported);
}

/* ---- running a program ------------------------------------------------------------ */
/* EP_TRACE_MPG=from,to (game seconds): log microcode uploads (vif.c), image
 * changes and every program start with its image, in that window: shows the
 * order of uploads and calls (a program run against the wrong microcode) */
int vu1_trace_mpg(void) {
    static double from = -2, to;
    if (from == -2) {
        from = -1;
        const char *e = getenv("EP_TRACE_MPG");
        if (e) { char *end; from = strtod(e, &end); to = *end == ',' ? strtod(end + 1, NULL) : 1e30; }
    }
    if (from < 0) return 0;
    if (from == 0 && to == 0) return g_gs_debug != 0;     /* EP_TRACE_MPG=0,0: in debug frames */
    double now = host_seconds();
    return now >= from && now <= to;
}

/* EP_VU1_SAVE_RUNS=n: save the next n program runs (as they start) to
 * vu1run_<k>.bin for tools/vu1replay: entry, image hash, VIF TOP/ITOP, micro
 * memory, data memory and the whole VU1 state (Vu1State, this build's layout).
 * Filters: EP_VU1_SAVE_HASH=<image>, EP_VU1_SAVE_ADDR=<entry>,
 * EP_VU1_SAVE_DEBUG=1 (only in debug frames: EP_GS_DEBUG_FRAME or the
 * EP_TRACE_TAG_NEXT trigger). */
#define VU1RUN_MAGIC 0x43315556u        /* "VU1C" */
static void vu1_save_run(uint32_t addr) {
    static int left = -1, k;
    static uint64_t want_hash;
    static int64_t want_addr = -1;
    static int only_debug, every = 1;
    static double from;
    static uint64_t seen;
    if (left < 0) {
        /* EP_VU1_SAVE_FROM=<game s> / EP_VU1_SAVE_EVERY=<n>: start then, keep
         * every n-th matching run (a sample across a scene: tools/vu1replay -b) */
        from = getenv("EP_VU1_SAVE_FROM") ? atof(getenv("EP_VU1_SAVE_FROM")) : 0;
        every = getenv("EP_VU1_SAVE_EVERY") ? atoi(getenv("EP_VU1_SAVE_EVERY")) : 1;
        if (every < 1) every = 1;
        left = getenv("EP_VU1_SAVE_RUNS") ? atoi(getenv("EP_VU1_SAVE_RUNS")) : 0;
        want_hash = getenv("EP_VU1_SAVE_HASH") ? strtoull(getenv("EP_VU1_SAVE_HASH"), NULL, 16) : 0;
        if (getenv("EP_VU1_SAVE_ADDR")) want_addr = (int64_t)strtoul(getenv("EP_VU1_SAVE_ADDR"), NULL, 16);
        only_debug = getenv("EP_VU1_SAVE_DEBUG") != NULL;
    }
    if (left <= 0 || (want_hash && want_hash != g_code_hash) || (want_addr >= 0 && want_addr != (int64_t)addr) ||
        (only_debug && !g_gs_debug))
        return;
    if (from > 0 && host_seconds() < from) return;
    if (seen++ % (uint64_t)every) return;
    char name[64];
    snprintf(name, sizeof name, "vu1run_%d.bin", k);
    FILE *f = fopen(name, "wb");
    if (!f) return;
    uint32_t hdr[8] = {VU1RUN_MAGIC, 1, addr, vif1_top(), vif1_itop(), (uint32_t)sizeof(Vu1State),
                       (uint32_t)g_code_hash, (uint32_t)(g_code_hash >> 32)};
    fwrite(hdr, sizeof hdr, 1, f);
    fwrite(g_vu1_code, 0x4000, 1, f);
    fwrite(g_vu1_data, 0x4000, 1, f);
    fwrite(&g_v1, sizeof g_v1, 1, f);
    fclose(f);
    if (k < 5 || left == 1)
        ep_log("vu1", "run %d saved: program %04x of image %016llx -> %s", k, addr, (unsigned long long)g_code_hash, name);
    k++;
    left--;
}

static void vu1_run_body(uint32_t addr);
void vu1_run(uint32_t addr) {
    TC_ON(TC_GFX);
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("vu1");
    FP_PUSH(fp_cat);
    vu1_run_body(addr);
    FP_POP();
}

static void vu1_run_body(uint32_t addr) {
    uint64_t host_c0 = __builtin_ia32_rdtsc();
    static int mode = -1;     /* 0 normal, 1 interpret only, 2 check */
    if (mode < 0) mode = getenv("EP_VU1_CHECK") ? 2 : getenv("EP_VU1_INTERP") ? 1 : 0;
    V1R.vf[0].f[0] = V1R.vf[0].f[1] = V1R.vf[0].f[2] = 0.0f;
    V1R.vf[0].f[3] = 1.0f;
    if (g_code_dirty) {
        code_update();
        if (vu1_trace_mpg()) ep_log("mpg", "image now %016llx", (unsigned long long)g_code_hash);
    }
    code_pick(addr);
    if (vu1_trace_mpg()) ep_log("mpg", "program %04x (image %016llx)", addr, (unsigned long long)g_code_hash);
    vu1_save_run(addr);
    int tracing = g_gs_debug && getenv("EP_VU1_TRACE");
    int ended;
    if (g_code_fn && mode == 2) { check_run(addr); ended = 1; }
    else if (g_code_fn && mode == 0 && !tracing) ended = g_code_fn(addr);
    else ended = interpret(addr);
    v1_commit_pending(&g_v1.t);
    g_vu1_cycles += __builtin_ia32_rdtsc() - host_c0;
    static int warned;
    if (!ended) g_vu1_runaways++;
    if (g_gs_debug || (!ended && warned++ < 5))
        ep_log("vu1", "program %04x: %s", addr, ended ? "ended" : "STEP LIMIT");
}

void vu1_reset(void) {
    memset(&g_v1, 0, sizeof g_v1);
    V1R.vf[0].f[3] = 1.0f;
    g_code_dirty = 1;
}
