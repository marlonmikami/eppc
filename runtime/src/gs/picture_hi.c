/* Larger pictures in place of the game's: the list (picture_hi.h, docs/HIGH_RESOLUTION.md 4.11).
 * A texture is recognised when it is uploaded whole, by its palette indices; where it then is in
 * GS memory is followed with the prompts (prompt_hi.c). */
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "gs.h"
#include "gs_internal.h"
#include "picture_hi.h"

typedef struct {
    char file[MAX_PATH];
    uint64_t stamp, used;
    uint32_t w, h, psm, ref[5], serial;
    uint8_t *idx, *px;
    int pw, ph, asked;
} Pic;

static Pic g_pic[PICTURE_HI_N];
static SRWLOCK g_lock = SRWLOCK_INIT;
static uint64_t g_clock;
static uint32_t g_serial;
static volatile LONG g_any, g_scale_now = 1;
void (*g_picture_hi_read)(const char *file, int slot, uint32_t serial);

static void ask(int i) {                        /* lock held; only starts a thread */
    if (g_pic[i].asked || !g_picture_hi_read) return;
    g_pic[i].asked = 1;
    g_picture_hi_read(g_pic[i].file, i, g_pic[i].serial);
}

int picture_hi_add(const char *file, uint64_t stamp, uint32_t w, uint32_t h, uint32_t psm, uint8_t *idx,
                   const uint32_t ref[5]) {
    AcquireSRWLockExclusive(&g_lock);
    int at = -1;
    for (int i = 0; i < PICTURE_HI_N; i++)
        if (g_pic[i].idx && !_stricmp(g_pic[i].file, file)) at = i;
    int same = at >= 0 && g_pic[at].stamp == stamp && g_pic[at].w == w && g_pic[at].h == h && g_pic[at].psm == psm &&
               !memcmp(g_pic[at].idx, idx, (size_t)w * h) && !memcmp(g_pic[at].ref, ref, sizeof g_pic[at].ref);
    if (same) free(idx);
    else {
        if (at < 0) {
            at = 0;
            for (int i = 1; i < PICTURE_HI_N; i++)
                if (g_pic[i].used < g_pic[at].used) at = i;
        }
        Pic *p = &g_pic[at];
        free(p->idx); free(p->px);
        memset(p, 0, sizeof *p);
        snprintf(p->file, sizeof p->file, "%s", file);
        p->stamp = stamp; p->w = w; p->h = h; p->psm = psm; p->idx = idx;
        memcpy(p->ref, ref, sizeof p->ref);
        p->serial = ++g_serial;
    }
    g_pic[at].used = ++g_clock;
    if (g_scale_now > 1) ask(at);
    InterlockedExchange(&g_any, 1);
    ReleaseSRWLockExclusive(&g_lock);
    return at;
}

void picture_hi_pixels(int slot, uint32_t serial, uint8_t *rgba, int w, int h) {
    AcquireSRWLockExclusive(&g_lock);
    if (g_pic[slot].serial == serial && rgba) {
        g_pic[slot].px = rgba;
        g_pic[slot].pw = w;
        g_pic[slot].ph = h;
        rgba = NULL;
    }
    ReleaseSRWLockExclusive(&g_lock);
    free(rgba);                                 /* another picture took the slot meanwhile */
}

int picture_hi_match(uint32_t psm, uint32_t w, uint32_t n, const uint32_t *px) {
    if (!g_any) return 0;
    int hit = 0;
    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < PICTURE_HI_N && !hit; i++) {
        Pic *p = &g_pic[i];
        if (!p->idx || p->psm != psm || p->w != w || p->w * p->h != n) continue;
        uint32_t k = 0;
        while (k < n && (uint8_t)px[k] == p->idx[k]) k++;
        if (k == n) { hit = i + 1; p->used = ++g_clock; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return hit;
}

int picture_hi_get(int slot, PictureHi *out) {
    AcquireSRWLockExclusive(&g_lock);
    Pic *p = &g_pic[slot];
    int ok = p->idx != NULL;
    if (ok) {
        ask(slot);
        out->w = p->w; out->h = p->h; out->serial = p->serial;
        memcpy(out->ref, p->ref, sizeof out->ref);
        out->px = p->px; out->pw = p->pw; out->ph = p->ph;
        p->px = NULL;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return ok;
}

void picture_hi_scale(int scale) { g_scale_now = scale; }
