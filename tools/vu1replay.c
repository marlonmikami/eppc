/* vu1replay: rerun saved VU1 program runs offline, with the game's own VU1 core.
 *
 *   vu1replay [options] vu1run_0.bin [vu1run_1.bin ...]
 *     -k      list each XGKICK: GIF tags (primitive, loops, registers)
 *     -v      with -k: also every vertex (XYZ2/XYZF2 and RGBAQ)
 *     -t      trace: one line per instruction pair with the registers it changed
 *     -s      one summary line per file (default when several files are given)
 *
 * The runs come from the game: EP_VU1_SAVE_RUNS=n (with EP_VU1_SAVE_HASH,
 * EP_VU1_SAVE_ADDR, EP_VU1_SAVE_DEBUG filters, see runtime/src/gs/vu1.c) saves
 * the next n program runs as they start: entry address, image hash, VIF
 * TOP/ITOP, micro memory, data memory and the whole VU1 state. This tool
 * restores that state and runs vu1_step (runtime/src/gs/vu1_core.h), the
 * same code the interpreter and the recompiled programs use, so a run here
 * behaves exactly like the game's. Change the core, rebuild this tool (seconds),
 * rerun the saved runs: no game run needed to try a VU1 fix.
 *
 * A file is only valid for the build that saved it (Vu1State layout); the
 * tool checks the size. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vu1_core.h"
#include "vu1_compiled.h"

Vu1State g_v1;
uint8_t g_vu1_data[0x4000];
uint8_t g_vu1_code[0x4000];
static uint32_t s_top, s_itop;
uint32_t vif1_top(void) { return s_top; }
uint32_t vif1_itop(void) { return s_itop; }

static int o_kicks, o_verbose, o_trace;
static int s_nkicks, s_nprims;
/* -c / -b: a fingerprint of every XGKICK packet (compiled vs interpreted) */
static uint64_t s_klog[512];
static int s_nklog;

/* the recompiled code calls this at a jump to a pair it has no label for:
 * the interpreter runs on (as vu1_continue in runtime/src/gs/vu1.c, without
 * recording the target) */
static uint64_t s_fallbacks, s_fallback_pairs;   /* -b: how much ran in the interpreter fallback */
int vu1_continue(Vu1Run *st, uint32_t pc, uint32_t budget) {
    s_fallbacks++;
    uint64_t steps0 = st->t.steps;
    for (; budget; budget--) {
        uint32_t lo, hi;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        int next = vu1_step(st, pc, lo, hi);
        if (next < 0) { s_fallback_pairs += st->t.steps - steps0; vu1_run_end(st); return 1; }
        pc = (uint32_t)next;
    }
    s_fallback_pairs += st->t.steps - steps0;
    vu1_run_end(st);
    return 0;
}

/* GIF packet at VU1 data memory (qword address), as PATH1 sends it */
static void xgkick_print(uint32_t addr);
void vu1_xgkick(uint32_t addr) {
    /* fingerprint: the packet's quadwords, walked by its tags */
    uint32_t q = addr & 0x3FF, n = 0;
    uint64_t h = 1469598103934665603ull;
    for (int tags = 0; tags < 64; tags++) {
        uint64_t lo;
        memcpy(&lo, g_vu1_data + (q & 0x3FF) * 16, 8);
        uint32_t nloop = lo & 0x7FFF, eop = (lo >> 15) & 1, flg = (lo >> 58) & 3, nreg = (uint32_t)((lo >> 60) & 15);
        if (!nreg) nreg = 16;
        uint32_t size = 1 + (flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop);
        for (uint32_t i = 0; i < size && n < 0x400; i++, n++) {
            const uint8_t *p = g_vu1_data + ((q + i) & 0x3FF) * 16;
            for (int b = 0; b < 16; b++) { h ^= p[b]; h *= 1099511628211ull; }
        }
        q += size;
        if (eop) break;
    }
    if (s_nklog < 512) s_klog[s_nklog++] = h ^ addr;
    xgkick_print(addr);
}

static void xgkick_print(uint32_t addr) {
    uint32_t q = addr & 0x3FF;
    s_nkicks++;
    if (o_kicks) printf("  XGKICK at qw %03x\n", q);
    for (int tags = 0; tags < 64; tags++) {
        uint64_t lo, hi;
        memcpy(&lo, g_vu1_data + (q & 0x3FF) * 16, 8);
        memcpy(&hi, g_vu1_data + (q & 0x3FF) * 16 + 8, 8);
        uint32_t nloop = lo & 0x7FFF, eop = (lo >> 15) & 1, pre = (lo >> 46) & 1, prim = (lo >> 47) & 0x7FF;
        uint32_t flg = (lo >> 58) & 3, nreg = (uint32_t)((lo >> 60) & 15);
        if (!nreg) nreg = 16;
        if (pre && flg == 0) s_nprims += nloop;
        if (o_kicks) {
            printf("    tag qw %03x: nloop %u eop %u flg %u nreg %u regs %016llx", q, nloop, eop, flg, nreg,
                   (unsigned long long)hi);
            if (pre) printf(" prim %03x (type %u tme %u abe %u)", prim, prim & 7, (prim >> 4) & 1, (prim >> 6) & 1);
            printf("\n");
        }
        q++;
        uint32_t size = flg == 0 ? nloop * nreg : flg == 1 ? (nloop * nreg + 1) / 2 : nloop;
        if (o_verbose && flg == 0) {
            for (uint32_t i = 0; i < nloop * nreg && i < 400; i++) {
                uint32_t r = (uint32_t)(hi >> (4 * (i % nreg))) & 15, w[4];
                memcpy(w, g_vu1_data + ((q + i) & 0x3FF) * 16, 16);
                if (r == 0x1) printf("      rgbaq %u %u %u %u\n", w[0] & 255, w[1] & 255, w[2] & 255, w[3] & 255);
                else if (r == 0x4 || r == 0x5)
                    printf("      xyz%s %.2f %.2f z %08x\n", r == 4 ? "f2" : "2", (w[0] & 0xFFFF) / 16.0,
                           (w[1] & 0xFFFF) / 16.0, r == 4 ? (w[2] >> 4) & 0xFFFFFF : w[2]);
                else if (r == 0xE) printf("      a+d reg %02x = %08x%08x\n", w[2] & 0xFF, w[1], w[0]);
            }
        }
        q += size;
        if (eop) break;
    }
}

static void trace_pair(uint32_t pc, const Vu1State *before) {
    char line[1400];
    int n = snprintf(line, sizeof line, "%04x:", pc * 8);
    for (int r = 1; r < 32; r++)
        if (memcmp(&before->R.vf[r], &V1R.vf[r], 16) && n < 1200)
            n += snprintf(line + n, sizeof line - (size_t)n, " vf%d=(%g %g %g %g)", r, V1R.vf[r].f[0], V1R.vf[r].f[1],
                          V1R.vf[r].f[2], V1R.vf[r].f[3]);
    if (memcmp(&before->R.vacc, &V1R.vacc, 16) && n < 1200)
        n += snprintf(line + n, sizeof line - (size_t)n, " acc=(%g %g %g %g)", V1R.vacc.f[0], V1R.vacc.f[1],
                      V1R.vacc.f[2], V1R.vacc.f[3]);
    for (int r = 1; r < 32; r++)
        if (before->R.vi[r] != V1R.vi[r] && n < 1350)
            n += snprintf(line + n, sizeof line - (size_t)n, " vi%d=%x", r, V1R.vi[r]);
    if (before->mac != g_v1.mac && n < 1350) n += snprintf(line + n, sizeof line - (size_t)n, " MAC=%x", g_v1.mac);
    if (before->status != g_v1.status && n < 1350)
        n += snprintf(line + n, sizeof line - (size_t)n, " STATUS=%x", g_v1.status);
    printf("%s\n", line);
}

static int replay(const char *path, int summary) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "%s: cannot open\n", path); return 1; }
    uint32_t hdr[8];
    if (fread(hdr, sizeof hdr, 1, f) != 1 || hdr[0] != 0x43315556u) {
        fprintf(stderr, "%s: not a VU1 run file\n", path);
        fclose(f);
        return 1;
    }
    if (hdr[5] != sizeof(Vu1State)) {
        fprintf(stderr, "%s: saved by another build (state %u bytes, this tool %u)\n", path, hdr[5],
                (unsigned)sizeof(Vu1State));
        fclose(f);
        return 1;
    }
    uint32_t addr = hdr[2];
    s_top = hdr[3];
    s_itop = hdr[4];
    if (fread(g_vu1_code, 0x4000, 1, f) != 1 || fread(g_vu1_data, 0x4000, 1, f) != 1 ||
        fread(&g_v1, sizeof g_v1, 1, f) != 1) {
        fprintf(stderr, "%s: truncated\n", path);
        fclose(f);
        return 1;
    }
    fclose(f);
    s_nkicks = s_nprims = 0;
    if (!summary)
        printf("%s: program %04x of image %08x%08x, TOP %03x ITOP %03x\n", path, addr, hdr[7], hdr[6], s_top, s_itop);
    V1R.vf[0].f[0] = V1R.vf[0].f[1] = V1R.vf[0].f[2] = 0.0f;
    V1R.vf[0].f[3] = 1.0f;
    Vu1Run st;
    vu1_run_begin(&st);
    uint32_t pc = (addr / 8) & 0x7FF, steps = 0;
    int ended = 0;
    static Vu1State before;
    for (; steps < 4000000; steps++) {
        uint32_t lo, hi;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        if (o_trace) before = g_v1;
        int next = vu1_step(&st, pc, lo, hi);
        if (o_trace) trace_pair(pc, &before);
        if (next < 0) { ended = 1; break; }
        pc = (uint32_t)next;
    }
    vu1_run_end(&st);
    printf("%s%s: program %04x, %u pairs, %s, %d XGKICKs, %d tagged primitives (loops)\n", summary ? "" : "  ",
           path, addr, steps + 1, ended ? "ended" : "STEP LIMIT", s_nkicks, s_nprims);
    return 0;
}

/* ---- -c / -b: the recompiled images (generated/vu1) against the interpreter ---- */
static struct {
    uint8_t code[0x4000], data[0x4000];
    Vu1State v1;
    uint32_t addr, top, itop;
    uint64_t hash;
} S;

static int load(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "%s: cannot open\n", path); return 0; }
    uint32_t hdr[8];
    int ok = fread(hdr, sizeof hdr, 1, f) == 1 && hdr[0] == 0x43315556u && hdr[5] == sizeof(Vu1State) &&
             fread(S.code, 0x4000, 1, f) == 1 && fread(S.data, 0x4000, 1, f) == 1 && fread(&S.v1, sizeof S.v1, 1, f) == 1;
    fclose(f);
    if (!ok) { fprintf(stderr, "%s: not a VU1 run file of this build\n", path); return 0; }
    S.addr = hdr[2]; S.top = hdr[3]; S.itop = hdr[4];
    S.hash = hdr[6] | (uint64_t)hdr[7] << 32;
    return 1;
}

static void restore(void) {
    memcpy(g_vu1_code, S.code, sizeof S.code);
    memcpy(g_vu1_data, S.data, sizeof S.data);
    g_v1 = S.v1;
    s_top = S.top; s_itop = S.itop;
    s_nklog = 0;
    V1R.vf[0].f[0] = V1R.vf[0].f[1] = V1R.vf[0].f[2] = 0.0f;
    V1R.vf[0].f[3] = 1.0f;
}

/* as interpret() in vu1.c */
/* -p: how often each pair runs, per image (the hot code) */
static uint32_t *s_prof;            /* [image slot][2048] */
static uint64_t s_prof_hash[32];
static int s_nprof, s_prof_slot = -1;

static int run_interp(void) {
    Vu1Run st;
    vu1_run_begin(&st);
    uint32_t pc = (S.addr / 8) & 0x7FF;
    for (uint32_t steps = 0; steps < 4000000; steps++) {
        uint32_t lo, hi;
        if (s_prof_slot >= 0) s_prof[s_prof_slot * 2048 + pc]++;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        int next = vu1_step(&st, pc, lo, hi);
        if (next < 0) { vu1_run_end(&st); return 1; }
        pc = (uint32_t)next;
    }
    vu1_run_end(&st);
    return 0;
}

/* the recompiled program for the loaded run (as code_pick in vu1.c) */
static Vu1CompiledFn find_fn(void) {
    const Vu1Compiled *m[8];
    uint64_t full;
    int n = vu1_compiled_match(S.code, m, 8, &full);
    const Vu1Compiled *e = vu1_compiled_pick(m, n, (S.addr / 8) & 0x7FF);
    return e ? e->run : NULL;
}

/* -c: both from the same snapshot, compare what the next run sees (pending
 * flag updates committed), every part (as EP_VU1_CHECK, runtime/src/gs/vu1.c) */
static int check(const char *path, int *diffs) {
    if (!load(path)) return 1;
    Vu1CompiledFn fn = find_fn();
    if (!fn) return 0;                              /* no recompiled image: nothing to compare */
    static Vu1State s1;
    static uint8_t d1[0x4000];
    static uint64_t k1[512];
    restore();
    run_interp();
    v1_commit_pending(&g_v1.t);
    v1_commit_flags(&g_v1.t, 1);
    s1 = g_v1; memcpy(d1, g_vu1_data, sizeof d1);
    int n1 = s_nklog; memcpy(k1, s_klog, sizeof k1);
    restore();
    fn(S.addr);
    v1_commit_pending(&g_v1.t);
    v1_commit_flags(&g_v1.t, 1);
    char what[200] = "";
    int nw = 0;
#define DIFF(cond, name) if (cond) nw += snprintf(what + nw, sizeof what - (size_t)nw, "%s%s", nw ? ", " : "", name)
    DIFF(memcmp(&s1.R.vf, &g_v1.R.vf, sizeof s1.R.vf), "VF registers");
    DIFF(memcmp(&s1.R.vi, &g_v1.R.vi, sizeof s1.R.vi), "VI/control registers");
    DIFF(memcmp(&s1.R.vacc, &g_v1.R.vacc, sizeof s1.R.vacc), "ACC");
    DIFF(s1.t.cycle != g_v1.t.cycle, "cycle count");
    DIFF(s1.t.steps != g_v1.t.steps, "pair count");
    DIFF(s1.mac != g_v1.mac || s1.status != g_v1.status, "MAC/status");
    DIFF(s1.tpc != g_v1.tpc, "TPC");
    DIFF(memcmp(d1, g_vu1_data, sizeof d1), "VU1 data memory");
    DIFF(n1 != s_nklog || memcmp(k1, s_klog, (size_t)n1 * 8), "XGKICK packets");
#undef DIFF
    if (nw) {
        if ((*diffs)++ < 20) {
            printf("DIFF %s: program %04x of image %016llx: %s\n", path, S.addr, (unsigned long long)S.hash, what);
            for (int k = 0; k < 32; k++)
                if (s1.R.vi[k] != g_v1.R.vi[k])
                    printf("  vi[%d] interpreter %08x recompiled %08x\n", k, s1.R.vi[k], g_v1.R.vi[k]);
        }
    }
    return 0;
}

static int profile(const char *path) {
    if (!load(path)) return 1;
    if (!s_prof) s_prof = (uint32_t *)calloc(32 * 2048, 4);
    s_prof_slot = -1;
    for (int k = 0; k < s_nprof; k++) if (s_prof_hash[k] == S.hash) s_prof_slot = k;
    if (s_prof_slot < 0 && s_nprof < 32) { s_prof_slot = s_nprof; s_prof_hash[s_nprof++] = S.hash; }
    restore();
    run_interp();
    s_prof_slot = -1;
    return 0;
}

/* writes <dir>/vu1prof_<hash>.txt: pair index and count, hottest first, and
 * the image's code to vu1prof_<hash>.bin (for tools/vudis.py) */
static void profile_write(void) {
    for (int k = 0; k < s_nprof; k++) {
        char name[96];
        snprintf(name, sizeof name, "vu1prof_%016llx.txt", (unsigned long long)s_prof_hash[k]);
        FILE *f = fopen(name, "w");
        if (!f) continue;
        uint32_t *c = s_prof + k * 2048;
        uint64_t total = 0;
        for (int pc = 0; pc < 2048; pc++) total += c[pc];
        fprintf(f, "image %016llx: %llu pairs run\n", (unsigned long long)s_prof_hash[k], (unsigned long long)total);
        for (int n = 0; n < 2048; n++) {            /* hottest first (selection: small n) */
            int best = -1;
            for (int pc = 0; pc < 2048; pc++) if (c[pc] && (best < 0 || c[pc] > c[best])) best = pc;
            if (best < 0) break;
            fprintf(f, "%03x %10u %5.2f%%\n", best, c[best], 100.0 * c[best] / (double)total);
            c[best] = 0;
        }
        fclose(f);
        printf("%s: %llu pairs\n", name, (unsigned long long)total);
    }
}

/* -b N: host cycles per instruction pair, recompiled and interpreted, per image */
typedef struct { uint64_t hash, pairs, comp_cyc, interp_cyc; int runs, compiled; } BenchImg;
static BenchImg s_bench[32];
static int s_nbench;

static int bench(const char *path, int reps, int with_interp) {
    if (!load(path)) return 1;
    Vu1CompiledFn fn = find_fn();
    BenchImg *b = NULL;
    for (int k = 0; k < s_nbench; k++) if (s_bench[k].hash == S.hash) b = &s_bench[k];
    if (!b && s_nbench < 32) { b = &s_bench[s_nbench++]; memset(b, 0, sizeof *b); b->hash = S.hash; }
    if (!b) return 0;
    if (fn) b->compiled = 1;
    /* the fastest of the repetitions: clock changes and interruptions only
     * ever add time, so the minimum is the stable measure */
    uint64_t steps0 = S.v1.t.steps, pairs = 0, best = ~0ull, best_i = ~0ull;
    for (int r = 0; r < reps; r++) {
        restore();
        uint64_t t0 = __builtin_ia32_rdtsc();
        if (fn) fn(S.addr); else run_interp();
        uint64_t dt = __builtin_ia32_rdtsc() - t0;
        if (dt < best) best = dt;
        pairs = g_v1.t.steps - steps0;
    }
    b->comp_cyc += best;
    if (with_interp) {
        for (int r = 0; r < reps; r++) {
            restore();
            uint64_t t0 = __builtin_ia32_rdtsc();
            run_interp();
            uint64_t dt = __builtin_ia32_rdtsc() - t0;
            if (dt < best_i) best_i = dt;
        }
        b->interp_cyc += best_i;
    }
    b->pairs += pairs;
    b->runs++;
    return 0;
}

#include <sys/stat.h>
#include <windows.h>
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && (st.st_mode & S_IFDIR); }

int main(int argc, char **argv) {
    int nfiles = 0, summary = 0, bad = 0, o_check = 0, o_bench = 0, o_interp = 0, o_prof = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-k")) o_kicks = 1;
        else if (!strcmp(argv[i], "-v")) o_verbose = o_kicks = 1;
        else if (!strcmp(argv[i], "-t")) o_trace = 1;
        else if (!strcmp(argv[i], "-s")) summary = 1;
        else if (!strcmp(argv[i], "-c")) o_check = 1;
        else if (!strcmp(argv[i], "-i")) o_interp = 1;
        else if (!strcmp(argv[i], "-p")) o_prof = 1;
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) { o_bench = atoi(argv[++i]); if (o_bench < 1) o_bench = 1; }
        else nfiles++;
    }
    if (!nfiles) {
        fprintf(stderr, "usage: vu1replay [-k] [-v] [-t] [-s] vu1run_N.bin ...\n"
                        "       vu1replay -c <runs>          recompiled vs interpreter, every part\n"
                        "       vu1replay -b N [-i] <runs>   host cycles per pair (recompiled; -i: also interpreted)\n"
                        "  <runs>: vu1run_N.bin files or folders of them\n");
        return 2;
    }
    if (o_bench) {          /* one core, high priority: steadier timings */
        SetThreadAffinityMask(GetCurrentThread(), 1u << 2);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    }
    if (o_check || o_bench || o_prof) {
        int diffs = 0, files = 0;
        for (int i = 1; i < argc; i++) {
            if (argv[i][0] == '-') { if (!strcmp(argv[i], "-b")) i++; continue; }
            /* a folder: its vu1run_N.bin files, in capture order (thousands of
             * names do not fit on a Windows command line) */
            char path[1024];
            int nmax = is_dir(argv[i]) ? 1000000 : 1;
            for (int n = 0; n < nmax; n++) {
                if (nmax == 1) snprintf(path, sizeof path, "%s", argv[i]);
                else {
                    snprintf(path, sizeof path, "%s/vu1run_%d.bin", argv[i], n);
                    FILE *t = fopen(path, "rb");
                    if (!t) break;
                    fclose(t);
                }
                files++;
                if (o_check) bad |= check(path, &diffs);
                if (o_bench) bad |= bench(path, o_bench, o_interp);
                if (o_prof) bad |= profile(path);
            }
        }
        if (o_prof) profile_write();
        if (o_check) printf("check: %d runs, %d with differences\n", files, diffs);
        if (o_bench) {
            uint64_t tp = 0, tc = 0, ti = 0;
            for (int k = 0; k < s_nbench; k++) {
                BenchImg *b = &s_bench[k];
                printf("image %016llx: %4d runs, %10llu pairs: %6.2f host cycles per pair recompiled%s",
                       (unsigned long long)b->hash, b->runs, (unsigned long long)b->pairs,
                       b->pairs ? (double)b->comp_cyc / (double)b->pairs : 0.0, b->compiled ? "" : " (no image: interpreted)");
                if (o_interp) printf(", %6.2f interpreted", b->pairs ? (double)b->interp_cyc / (double)b->pairs : 0.0);
                printf("\n");
                tp += b->pairs; tc += b->comp_cyc; ti += b->interp_cyc;
            }
            printf("all: %llu pairs, %.2f host cycles per pair recompiled", (unsigned long long)tp, tp ? (double)tc / (double)tp : 0.0);
            if (o_interp) printf(", %.2f interpreted", tp ? (double)ti / (double)tp : 0.0);
            printf(" (XGKICK packets fingerprinted, not sent to a GS)\n");
            /* the recompiled code hands a run to the interpreter at a jump to a
             * pair it has no label for: exact, but slow; should be ~0 */
            printf("interpreter fallback: %llu times, %llu pairs (%.2f%% of the pairs run)\n",
                   (unsigned long long)s_fallbacks, (unsigned long long)s_fallback_pairs,
                   tp ? 100.0 * (double)s_fallback_pairs / (double)(tp * (uint64_t)o_bench) : 0.0);
        }
        return bad;
    }
    if (nfiles > 1 && !o_kicks && !o_trace) summary = 1;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-') bad |= replay(argv[i], summary);
    return bad;
}
