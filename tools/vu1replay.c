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

Vu1State g_v1;
uint8_t g_vu1_data[0x4000];
uint8_t g_vu1_code[0x4000];
static uint32_t s_top, s_itop;
uint32_t vif1_top(void) { return s_top; }
uint32_t vif1_itop(void) { return s_itop; }

static int o_kicks, o_verbose, o_trace;
static int s_nkicks, s_nprims;

/* GIF packet at VU1 data memory (qword address), as PATH1 sends it */
void vu1_xgkick(uint32_t addr) {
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

int main(int argc, char **argv) {
    int nfiles = 0, summary = 0, bad = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-k")) o_kicks = 1;
        else if (!strcmp(argv[i], "-v")) o_verbose = o_kicks = 1;
        else if (!strcmp(argv[i], "-t")) o_trace = 1;
        else if (!strcmp(argv[i], "-s")) summary = 1;
        else nfiles++;
    }
    if (!nfiles) {
        fprintf(stderr, "usage: vu1replay [-k] [-v] [-t] [-s] vu1run_N.bin ...\n");
        return 2;
    }
    if (nfiles > 1 && !o_kicks && !o_trace) summary = 1;
    for (int i = 1; i < argc; i++)
        if (argv[i][0] != '-') bad |= replay(argv[i], summary);
    return bad;
}
