/* EP_GS_STUDY=1: what the game does with GS memory, for planning rendering at
 * a higher resolution (docs/UPSCALING_STUDY.md). Measurement only: nothing is
 * changed. Every draw marks the 8 KB pages it writes (colour, and depth when
 * written) with the target that wrote them; every texture read, CLUT load,
 * copy, read-back and upload is checked against those marks. Counted:
 *
 *   targets   each (FBP, FBW, PSM) drawn to: draws, largest box, Z buffer
 *   rtt       textures read from rendered pages: the source target, same
 *             frame or older, format reinterpreted, feedback (reads the
 *             target it draws to), sprite / triangle, 1:1 or scaled
 *   clut      CLUT loads from rendered pages
 *   copy      local -> local transfers (from rendered pages or not)
 *   readback  local -> host transfers
 *   upload    host -> local transfers over rendered pages
 *   display   the buffers shown (DISPFB)
 *
 * Window lines every 5 s ("gsstudy] t ..."), the tables at exit and every 60 s.
 * Called from the GS front end (one thread: the feed thread, or the EE). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "gs_internal.h"
#include "gs_study.h"
#include "gs_gpu_mem.h"

static int g_gs_study;

#define NPAGES 512                  /* 4 MB / 8 KB */
static struct { uint32_t key; uint32_t frame; uint8_t kind; } g_page[NPAGES];   /* kind 0 none, 1 colour, 2 depth, 3 uploaded */

/* page geometry per format: width x height in pixels */
static void page_dims(uint32_t psm, int *pw, int *ph) {
    switch (psm) {
    case PSMCT16: case PSMCT16S: case PSMZ16: case PSMZ16S: *pw = 64; *ph = 64; break;
    case PSMT8: case PSMT8H: *pw = 128; *ph = 64; break;
    case PSMT4: case PSMT4HL: case PSMT4HH: *pw = 128; *ph = 128; break;
    default: *pw = 64; *ph = 32; break;       /* 32 / 24-bit colour and depth */
    }
    if (psm == PSMT8H || psm == PSMT4HL || psm == PSMT4HH) { *pw = 64; *ph = 32; }   /* in a 32-bit page */
}

/* calls fn(page) for the pages a rectangle (x0,y0)-(x1,y1) inclusive covers;
 * bp in 256-byte blocks, bw in 64-pixel units (block offsets inside a page ignored) */
static void for_pages(uint32_t bp, uint32_t bw, uint32_t psm, int x0, int y0, int x1, int y1,
                      void (*fn)(int page, void *arg), void *arg) {
    int pw, ph;
    page_dims(psm, &pw, &ph);
    if (bw == 0) bw = 1;
    int per_row = (int)(bw * 64) / pw;
    if (per_row < 1) per_row = 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 < x0 || y1 < y0) return;
    int base = (int)(bp / 32);
    for (int py = y0 / ph; py <= y1 / ph; py++)
        for (int px = x0 / pw; px <= x1 / pw && px < per_row; px++) fn((base + py * per_row + px) % NPAGES, arg);
}

/* ---- tables ---------------------------------------------------------------------- */
typedef struct { uint64_t key; uint64_t n; int w, h; uint64_t extra; } Row;
typedef struct { Row r[256]; int n; } Table;
static Table g_targets, g_rtt, g_clut, g_copy, g_readback, g_upload, g_display, g_pairs;

static Row *row(Table *t, uint64_t key) {
    for (int k = 0; k < t->n; k++) if (t->r[k].key == key) return &t->r[k];
    if (t->n == 256) return &t->r[255];       /* full: the last row collects the rest */
    Row *r = &t->r[t->n++];
    memset(r, 0, sizeof *r);
    r->key = key;
    return r;
}

static uint32_t g_frame;            /* game frames (display flips) */
static struct { uint64_t prims, rtt, rtt_same, rtt_fmt, feedback, clut_rt, copy, copy_rt, readback, upload_rt; } W, T;
static double g_w0, g_t60;

static const char *psm_name(uint32_t p) {
    switch (p) {
    case PSMCT32: return "C32"; case PSMCT24: return "C24"; case PSMCT16: return "C16"; case PSMCT16S: return "C16S";
    case PSMT8: return "T8"; case PSMT4: return "T4"; case PSMT8H: return "T8H"; case PSMT4HL: return "T4HL";
    case PSMT4HH: return "T4HH"; case PSMZ32: return "Z32"; case PSMZ24: return "Z24"; case PSMZ16: return "Z16";
    case PSMZ16S: return "Z16S"; default: return "?";
    }
}

static int cmp_rows(const void *a, const void *b) {
    const Row *x = (const Row *)a, *y = (const Row *)b;
    return x->n < y->n ? 1 : x->n > y->n ? -1 : 0;
}

static void dump_tables(const char *why) {
    ep_log("gsstudy", "==== tables (%s): %llu draws, %llu texture reads of rendered pages (%llu same frame, %llu "
           "format reinterpreted, %llu feedback), %llu CLUT loads from rendered pages, %llu copies (%llu from "
           "rendered), %llu read-backs, %llu uploads over rendered pages", why,
           (unsigned long long)T.prims, (unsigned long long)T.rtt, (unsigned long long)T.rtt_same,
           (unsigned long long)T.rtt_fmt, (unsigned long long)T.feedback, (unsigned long long)T.clut_rt,
           (unsigned long long)T.copy, (unsigned long long)T.copy_rt, (unsigned long long)T.readback,
           (unsigned long long)T.upload_rt);
    Table *tabs[] = {&g_targets, &g_rtt, &g_clut, &g_copy, &g_readback, &g_upload, &g_display, &g_pairs};
    const char *names[] = {"target", "rtt", "clut", "copy", "readback", "upload", "display", "pair"};
    for (int t = 0; t < 8; t++) {
        Table c = *tabs[t];
        qsort(c.r, (size_t)c.n, sizeof c.r[0], cmp_rows);
        for (int k = 0; k < c.n && k < 48; k++) {
            const Row *r = &c.r[k];
            uint64_t K = r->key;
            if (t == 0)         /* fbp fbw psm | zbp zpsm (or none) */
                ep_log("gsstudy", "target fbp %05llx fbw %2llu %-4s | z %s%05llx %-4s : %8llu draws, box up to %dx%d, "
                       "%llu sprites", K & 0x3FFF, (K >> 14) & 63, psm_name((uint32_t)(K >> 20) & 63),
                       (K >> 47) & 1 ? "" : "none ", (K >> 26) & 0x3FFF, psm_name((uint32_t)(K >> 40) & 63),
                       (unsigned long long)r->n, r->w, r->h, (unsigned long long)r->extra);
            else if (t == 1)    /* tex tbp tpsm | source fbp spsm | flags */
                ep_log("gsstudy", "rtt tex %05llx %-4s <- drawn as %05llx %-4s%s%s%s%s%s : %8llu reads, texture up "
                       "to %dx%d", K & 0x3FFF, psm_name((uint32_t)(K >> 14) & 63), (K >> 20) & 0x3FFF,
                       psm_name((uint32_t)(K >> 34) & 63), (K >> 40) & 1 ? " same-frame" : " older",
                       (K >> 41) & 1 ? " FORMAT" : "", (K >> 42) & 1 ? " FEEDBACK" : "", (K >> 43) & 1 ? " sprite" : " tri",
                       (K >> 44) & 1 ? " 1:1" : " scaled", (unsigned long long)r->n, r->w, r->h);
            else if (t == 2)
                ep_log("gsstudy", "clut cbp %05llx %-4s <- drawn as %05llx %-4s : %llu loads", K & 0x3FFF,
                       psm_name((uint32_t)(K >> 14) & 63), (K >> 20) & 0x3FFF, psm_name((uint32_t)(K >> 34) & 63),
                       (unsigned long long)r->n);
            else if (t == 3 || t == 4 || t == 5)
                ep_log("gsstudy", "%s %05llx %-4s -> %05llx %-4s%s : %llu, up to %dx%d", names[t], K & 0x3FFF,
                       psm_name((uint32_t)(K >> 14) & 63), (K >> 20) & 0x3FFF, psm_name((uint32_t)(K >> 34) & 63),
                       (K >> 40) & 1 ? " (rendered source/destination)" : "", (unsigned long long)r->n, r->w, r->h);
            else if (t == 7)    /* target fbp fpsm | tex tbp tpsm | tme type */
                ep_log("gsstudy", "pair %05llx %-4s <- %s %05llx %-4s %s : %llu draws, box up to %dx%d", K & 0x3FFF,
                       psm_name((uint32_t)(K >> 14) & 63), (K >> 40) & 1 ? "tex" : "no tex", (K >> 20) & 0x3FFF,
                       psm_name((uint32_t)(K >> 34) & 63), (K >> 41 & 7) == 6 ? "sprite" : (K >> 41 & 7) == 3 ? "tri" : "line/pt",
                       (unsigned long long)r->n, r->w, r->h);
            else
                ep_log("gsstudy", "display fbp %05llx fbw %llu %-4s : %llu frames, %dx%d", K & 0x3FFF, (K >> 14) & 63,
                       psm_name((uint32_t)(K >> 20) & 63), (unsigned long long)r->n, r->w, r->h);
        }
    }
}

static double g_all_sum, g_all_draw, g_all_max;
static long g_all_n;
static void at_exit(void) {
    if (g_gs_study <= 0) return;
    dump_tables("exit");
    if (g_all_n)
        ep_log("gsstudy", "gpu all: %ld vblanks, GS busy %.2f ms average (draw dispatches %.2f), %.2f max", g_all_n,
               g_all_sum / g_all_n, g_all_draw / g_all_n, g_all_max);
    if (g_all_n)
        ep_log("gsstudy", "gpu by kind, ms per vblank: exact renderer and GS memory %.3f, hw draw %.3f, write-back %.3f, "
               "load %.3f, target copy %.3f", g_gs_gpu_kind_ms[0] / g_all_n, g_gs_gpu_kind_ms[1] / g_all_n,
               g_gs_gpu_kind_ms[2] / g_all_n, g_gs_gpu_kind_ms[3] / g_all_n, g_gs_gpu_kind_ms[4] / g_all_n);
}


static void window(void) {
    double now = host_seconds();
    if (g_w0 == 0) { g_w0 = now; g_t60 = now; }
    if (now - g_w0 >= 5) {
        ep_log("gsstudy", "t %.0f: %llu draws, rtt %llu (same frame %llu, format %llu, feedback %llu), clut-rt %llu, "
               "copies %llu (rt %llu), read-backs %llu, uploads-over-rt %llu", now, (unsigned long long)W.prims,
               (unsigned long long)W.rtt, (unsigned long long)W.rtt_same, (unsigned long long)W.rtt_fmt,
               (unsigned long long)W.feedback, (unsigned long long)W.clut_rt, (unsigned long long)W.copy,
               (unsigned long long)W.copy_rt, (unsigned long long)W.readback, (unsigned long long)W.upload_rt);
        memset(&W, 0, sizeof W);
        g_w0 = now;
    }
    if (now - g_t60 >= 60) { dump_tables("60 s"); g_t60 = now; }
}

static void new_frame(void) {
    extern volatile long g_game_flips;
    uint32_t f = (uint32_t)g_game_flips;
    if (f == g_frame) return;
    g_frame = f;
    uint64_t pm = g_gs_priv_regs.pmode, fb = (pm & 2) ? g_gs_priv_regs.dispfb2 : g_gs_priv_regs.dispfb1;
    uint64_t dp = (pm & 2) ? g_gs_priv_regs.display2 : g_gs_priv_regs.display1;
    Row *r = row(&g_display, (fb & 0x1FF) * 32 | ((fb >> 9) & 63) << 14 | ((fb >> 15) & 31) << 20);
    r->n++;
    int mag = (int)((dp >> 23) & 15) + 1;
    r->w = (int)((dp >> 32) & 0xFFF) / mag + 1;
    r->h = (int)((dp >> 44) & 0x7FF) + 1;
}

/* ---- the hooks ----------------------------------------------------------------- */
typedef struct { uint32_t key; uint32_t frame; uint8_t kind; } Mark;
static void mark_page(int p, void *arg) { const Mark *m = (const Mark *)arg; g_page[p].key = m->key; g_page[p].frame = m->frame; g_page[p].kind = m->kind; }

typedef struct { int rendered; uint32_t key; uint32_t frame; uint8_t kind; int fb_hit; uint32_t fbp_lo, fbp_hi; } Probe;
static void probe_page(int p, void *arg) {
    Probe *q = (Probe *)arg;
    if (g_page[p].kind == 1 || g_page[p].kind == 2) {
        if (!q->rendered || g_page[p].frame > q->frame) { q->key = g_page[p].key; q->frame = g_page[p].frame; q->kind = g_page[p].kind; }
        q->rendered = 1;
    }
    if ((uint32_t)p >= q->fbp_lo && (uint32_t)p <= q->fbp_hi) q->fb_hit = 1;
}

static int same_class(uint32_t a, uint32_t b) {
    int ca = (a == PSMCT32 || a == PSMCT24 || a == PSMZ32 || a == PSMZ24) ? 32 : (a == PSMCT16 || a == PSMCT16S ||
             a == PSMZ16 || a == PSMZ16S) ? 16 : (int)a;
    int cb = (b == PSMCT32 || b == PSMCT24 || b == PSMZ32 || b == PSMZ24) ? 32 : (b == PSMCT16 || b == PSMCT16S ||
             b == PSMZ16 || b == PSMZ16S) ? 16 : (int)b;
    return ca == cb;
}

static void gs_study_draw(const GsStudyDraw *d) {
    new_frame();
    window();
    W.prims++; T.prims++;
    int x0 = d->x0 > d->sx0 ? d->x0 : d->sx0, y0 = d->y0 > d->sy0 ? d->y0 : d->sy0;
    int x1 = d->x1 < d->sx1 ? d->x1 : d->sx1, y1 = d->y1 < d->sy1 ? d->y1 : d->sy1;
    if (x1 < x0 || y1 < y0) return;
    uint32_t fkey = d->fbp | d->fpsm << 14;
    /* the texture first: it is read before this draw writes */
    if (d->tme) {
        Probe q = {0};
        int pw, ph;
        page_dims(d->fpsm, &pw, &ph);
        int per_row = (int)(d->fbw ? d->fbw : 1) * 64 / pw;
        q.fbp_lo = d->fbp / 32;
        q.fbp_hi = q.fbp_lo + (uint32_t)((y1 / ph + 1) * (per_row ? per_row : 1));
        for_pages(d->tbp, d->tbw, d->tpsm, d->u0, d->v0, d->u1, d->v1, probe_page, &q);
        if (q.rendered) {
            uint32_t spsm = q.key >> 14 & 63, sfbp = q.key & 0x3FFF;
            int same = q.frame == g_frame, fmt = !same_class(spsm, d->tpsm), fbk = q.fb_hit;
            int sprite = d->type == 6;
            int one = sprite && (d->u1 - d->u0) == (x1 - x0) && (d->v1 - d->v0) == (y1 - y0);
            uint64_t key = (uint64_t)d->tbp | (uint64_t)d->tpsm << 14 | (uint64_t)sfbp << 20 | (uint64_t)spsm << 34 |
                           (uint64_t)same << 40 | (uint64_t)fmt << 41 | (uint64_t)fbk << 42 | (uint64_t)sprite << 43 |
                           (uint64_t)one << 44;
            Row *r = row(&g_rtt, key);
            r->n++;
            if (d->u1 - d->u0 + 1 > r->w) r->w = d->u1 - d->u0 + 1;
            if (d->v1 - d->v0 + 1 > r->h) r->h = d->v1 - d->v0 + 1;
            W.rtt++; T.rtt++;
            if (same) { W.rtt_same++; T.rtt_same++; }
            if (fmt) { W.rtt_fmt++; T.rtt_fmt++; }
            if (fbk) { W.feedback++; T.feedback++; }
        }
    }
    /* target x texture */
    {
        uint64_t pk = (uint64_t)d->fbp | (uint64_t)d->fpsm << 14 | (uint64_t)(d->tme ? d->tbp : 0) << 20 |
                      (uint64_t)(d->tme ? d->tpsm : 0) << 34 | (uint64_t)(d->tme != 0) << 40 | (uint64_t)(d->type & 7) << 41;
        Row *r = row(&g_pairs, pk);
        if (r->n < 2 || (r->n < 400 && r->n % 100 == 0))
            ep_log("gsstudy", "sample: frame %u type %d fb %05x %s fbw %u msk %08x box %d,%d-%d,%d sc %d,%d-%d,%d | "
                   "tex %s %05x %s tbw %u uv %d,%d-%d,%d | z %05x %s test %d (%d) write %d | xy %.4g,%.4g %.4g,%.4g "
                   "uv %.4g,%.4g %.4g,%.4g | abe %d (%d%d%d%d fix %d) bil %d tfx %d tcc %d ate %d atst %d aref %d "
                   "rgba %d %d %d %d", g_frame, d->type, d->fbp,
                   psm_name(d->fpsm), d->fbw, d->fbmsk, d->x0, d->y0, d->x1, d->y1, d->sx0, d->sy0, d->sx1, d->sy1,
                   d->tme ? "on" : "off", d->tbp, psm_name(d->tpsm), d->tbw, d->u0, d->v0, d->u1, d->v1, d->zbp,
                   psm_name(d->zpsm), d->ztest, d->ztst, d->zwrite, d->rx0 / 16.0, d->ry0 / 16.0, d->rx1 / 16.0,
                   d->ry1 / 16.0, d->ru0, d->rv0, d->ru1, d->rv1, d->abe, d->ba, d->bb, d->bc, d->bd, d->fix,
                   d->bilinear, d->tfx, d->tcc, d->ate, d->atst, d->aref, d->r, d->g, d->b, d->a);
        r->n++;
        if (x1 - x0 + 1 > r->w) r->w = x1 - x0 + 1;
        if (y1 - y0 + 1 > r->h) r->h = y1 - y0 + 1;
    }
    /* the target */
    uint64_t tkey = (uint64_t)d->fbp | (uint64_t)d->fbw << 14 | (uint64_t)d->fpsm << 20 |
                    (uint64_t)d->zbp << 26 | (uint64_t)d->zpsm << 40 | (uint64_t)(d->zwrite || d->ztest) << 47;
    Row *t = row(&g_targets, tkey);
    t->n++;
    if (x1 + 1 > t->w) t->w = x1 + 1;
    if (y1 + 1 > t->h) t->h = y1 + 1;
    if (d->type == 6) t->extra++;
    Mark m = {fkey, g_frame, 1};
    if (d->fbmsk != 0xFFFFFFFFu) for_pages(d->fbp, d->fbw, d->fpsm, x0, y0, x1, y1, mark_page, &m);
    if (d->zwrite) {
        Mark z = {d->zbp | d->zpsm << 14, g_frame, 2};
        for_pages(d->zbp, d->fbw, d->zpsm, x0, y0, x1, y1, mark_page, &z);
    }
}

static void gs_study_clut(uint32_t cbp, uint32_t cpsm, int csm, uint32_t cbw, uint32_t cou, uint32_t cov) {
    Probe q = {0};
    q.fbp_lo = q.fbp_hi = ~0u;
    if (csm == 0) for_pages(cbp, 1, cpsm, 0, 0, 15, 15, probe_page, &q);
    else for_pages(cbp, cbw, cpsm, (int)cou, (int)cov, (int)cou + 255, (int)cov, probe_page, &q);
    if (!q.rendered) return;
    Row *r = row(&g_clut, (uint64_t)cbp | (uint64_t)cpsm << 14 | (uint64_t)(q.key & 0x3FFF) << 20 |
                          (uint64_t)(q.key >> 14 & 63) << 34);
    r->n++;
    W.clut_rt++; T.clut_rt++;
}

static void gs_study_trx(int dir, uint32_t sbp, uint32_t sbw, uint32_t spsm, uint32_t ssx, uint32_t ssy, uint32_t dbp,
                  uint32_t dbw, uint32_t dpsm, uint32_t dsx, uint32_t dsy, uint32_t w, uint32_t h) {
    if (!w || !h) return;
    Probe q = {0};
    q.fbp_lo = q.fbp_hi = ~0u;
    Table *t;
    int rendered = 0;
    if (dir == 0) {             /* host -> local: over rendered pages? then they become uploaded */
        for_pages(dbp, dbw, dpsm, (int)dsx, (int)dsy, (int)(dsx + w - 1), (int)(dsy + h - 1), probe_page, &q);
        rendered = q.rendered;
        Mark m = {dbp | dpsm << 14, g_frame, 3};
        for_pages(dbp, dbw, dpsm, (int)dsx, (int)dsy, (int)(dsx + w - 1), (int)(dsy + h - 1), mark_page, &m);
        if (!rendered) return;
        t = &g_upload;
        W.upload_rt++; T.upload_rt++;
    } else {                    /* 1: local -> host, 2: local -> local */
        for_pages(sbp, sbw, spsm, (int)ssx, (int)ssy, (int)(ssx + w - 1), (int)(ssy + h - 1), probe_page, &q);
        rendered = q.rendered;
        if (dir == 1) { t = &g_readback; W.readback++; T.readback++; }
        else {
            t = &g_copy; W.copy++; T.copy++;
            if (rendered) { W.copy_rt++; T.copy_rt++; }
            Mark m = {rendered ? q.key : (dbp | dpsm << 14), g_frame, (uint8_t)(rendered ? q.kind : 3)};
            for_pages(dbp, dbw, dpsm, (int)dsx, (int)dsy, (int)(dsx + w - 1), (int)(dsy + h - 1), mark_page, &m);
        }
    }
    Row *r = row(t, (uint64_t)(dir == 0 ? dbp : sbp) | (uint64_t)(dir == 0 ? dpsm : spsm) << 14 |
                    (uint64_t)(dir == 1 ? 0 : dbp) << 20 | (uint64_t)(dir == 1 ? 0 : dpsm) << 34 |
                    (uint64_t)rendered << 40);
    r->n++;
    if ((int)w > r->w) r->w = (int)w;
    if ((int)h > r->h) r->h = (int)h;
}

/* GPU GS time per vblank: busy time (sum over batches) */
static double g_gpu_sum, g_gpu_max, g_gpu_draw;
static long g_gpu_n, g_gpu_batches;
static double g_gpu_t0;
static double g_gpu_hist[8];        /* frames by busy time: <1 <2 <4 <8 <12 <16 <24 >=24 ms */
static void gs_study_gpu(double ms, double draw, int batches) {
    g_gpu_sum += ms; g_gpu_draw += draw; g_gpu_n++; g_gpu_batches += batches;
    g_all_sum += ms; g_all_draw += draw; g_all_n++;
    if (ms > g_all_max) g_all_max = ms;
    if (ms > g_gpu_max) g_gpu_max = ms;
    static const double lim[7] = {1, 2, 4, 8, 12, 16, 24};
    int k = 0;
    while (k < 7 && ms >= lim[k]) k++;
    g_gpu_hist[k]++;
    double now = host_seconds();
    if (g_gpu_t0 == 0) g_gpu_t0 = now;
    if (now - g_gpu_t0 >= 5 && g_gpu_n) {
        ep_log("gsstudy", "gpu t %.0f: %ld vblanks, GS busy %.2f ms average (draw dispatches %.2f), %.2f max, %.1f batches; frames <1 <2 <4 <8 "
               "<12 <16 <24 >=24 ms: %.0f %.0f %.0f %.0f %.0f %.0f %.0f %.0f", now, g_gpu_n, g_gpu_sum / g_gpu_n,
               g_gpu_draw / g_gpu_n, g_gpu_max, (double)g_gpu_batches / g_gpu_n, g_gpu_hist[0], g_gpu_hist[1], g_gpu_hist[2],
               g_gpu_hist[3], g_gpu_hist[4], g_gpu_hist[5], g_gpu_hist[6], g_gpu_hist[7]);
        g_gpu_sum = g_gpu_max = g_gpu_draw = 0; g_gpu_n = g_gpu_batches = 0; g_gpu_t0 = now;
        memset(g_gpu_hist, 0, sizeof g_gpu_hist);
    }
}

__attribute__((constructor)) static void gs_study_init(void) {
    if (!getenv("EP_GS_STUDY")) return;
    g_gs_study = 1;
    g_gs_study_hooks.draw = gs_study_draw;
    g_gs_study_hooks.clut = gs_study_clut;
    g_gs_study_hooks.trx = gs_study_trx;
    g_gs_study_hooks.gpu_frame = gs_study_gpu;
    atexit(at_exit);
}
