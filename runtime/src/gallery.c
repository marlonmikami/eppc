/* The Gallery screen in the OPTIONS look (improved menuing): the port's frame drawn over the
 * game's Gallery (overlay.cpp draw_gallery), as the Jukebox screen has it.
 *
 * The game's Gallery screen object (its update f_002cd6b0, called each frame with the object
 * in a0: the improved_menus patch at 0x002cd6b0 calls gallery_tick) keeps its state at +4 and a
 * step at +8 (measured 2026-12-19):
 *   0     opening (steps 0-6, about 15 frames; the page drawn from step 3)
 *   100   the page of thumbnails
 *   200   L1 / R1: the next page cross-fading in over the last (steps 0-3, about 40 frames)
 *   300   a picture: steps 0-2 the page to black (30 frames), 3 the picture in from black,
 *         100 the picture, 9000 the picture to black, 9001 the page in from black (30 each)
 *   9000  leaving (steps 0-5: the page drawn to step 4, then black; then the title)
 * The fades are the black colour blend object at 0x55ec30 (pointer at 0x552f70, drawn while
 * the object's byte +20 is set): alpha from start +28 to target +44 over frames +52, frame +48
 * (docs/GAME_NAMES.md, the Load screen's).
 *
 * The picture on screen is a few vblanks older than the game's state (the graphics thread runs
 * behind: 4 vblanks in a lockstep test). Each update's answer is kept per vblank, and the frame
 * drawn over a picture follows the answer of that picture's vblank (gfx_shown_vblank), so it
 * darkens with the page it lies on. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "gallery.h"

#define GALLERY_FADE_PTR 0x552f70u
#define HIST 64

typedef struct { long vblank; int shown; long frames; float dark; } Answer;
static Answer g_hist[HIST];                 /* by vblank & (HIST - 1) */
static volatile uint32_t g_obj;             /* the Gallery screen object */
static volatile long g_seen = -1000000;     /* the vblank of its last update */
static volatile long g_opened = -1;        /* the vblank its page first showed, -1: not yet */

static float fade_alpha(uint32_t obj) {
    uint32_t f = ld32(GALLERY_FADE_PTR);
    if (!f || !ld8(obj + 20)) return 0;
    uint32_t w0 = ld32(f + 28), w1 = ld32(f + 44);
    float a0, a1;
    memcpy(&a0, &w0, 4);
    memcpy(&a1, &w1, 4);
    uint32_t fr = ld32(f + 48), frs = ld32(f + 52);
    float t = frs ? (float)fr / (float)frs : 1.0f;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    /* the rectangle's alpha is the colour's x 255 in the GS's terms (0x80 opaque): fully black
     * from 0.5 (measured: the game's picture black at 0.5, 2026-12-19) */
    float a = 2 * (a0 + (a1 - a0) * t);
    return a < 0 ? 0 : a > 1 ? 1 : a;
}

void gallery_tick(uint32_t obj) {
    extern volatile long g_vblank_count;
    long v = g_vblank_count;
    uint32_t st = ld32(obj + 4), step = ld32(obj + 8);
    /* the page is drawn from the opening's step 3 on (before it the screen is black: the frame
     * would stand alone); the frame's slide counts from there. Leaving (9000), the page stays
     * to step 4: the frame too (without it the game's own header and prompt bar showed
     * for 4 frames, owner 2026-12-19); a page turn (200) as well */
    int page = (st == 0 && step >= 3) || st == 100 || st == 200 || (st == 9000 && step <= 4) ||
               (st == 300 && (step <= 2 || step == 9001));
    if (v - g_seen > 2 || obj != g_obj) g_opened = -1;      /* a new visit */
    if (page && g_opened < 0) g_opened = v;
    g_obj = obj;
    g_seen = v;
    Answer *a = &g_hist[v & (HIST - 1)];
    a->shown = page && g_opened >= 0;
    a->frames = v - g_opened;
    a->dark = fade_alpha(obj);
    a->vblank = v;                          /* (last: the entry is whole once this is set) */
}

/* The frame to draw over the picture on screen: 0 none; else *frames since the page first
 * showed (this visit) and *dark, how far the game's black fade covers it (0..1: the frame darkens too). */
int gallery_frame(long *frames, float *dark) {
    extern volatile long g_vblank_count;
    long gfx_shown_vblank(void);
    /* the picture shown at a vblank is the one the game drew two updates before its latest:
     * measured 2026-12-19 (the page's brightness per frame through the fades against the fade's
     * value per update; the frame's matches the page's in both directions at -3) */
    static int offset = -1000;
    if (offset == -1000) { const char *e = getenv("EP_GALLERY_SYNC"); offset = e ? atoi(e) : -3; }
    if (!config_bool("General", "improved_menus")) return 0;
    long now = g_vblank_count;
    if (!g_obj || now - g_seen > 2 + HIST / 2) return 0;
    long v = gfx_shown_vblank() + offset;
    if (v > g_seen + 1) return 0;           /* past the Gallery's last update: it has closed */
    if (v > g_seen || v < now - HIST / 2) v = g_seen;       /* no answer for it: the newest */
    const Answer *a = &g_hist[v & (HIST - 1)];
    if (a->vblank != v) {                                   /* no update that vblank: the one before */
        a = &g_hist[(v - 1) & (HIST - 1)];
        if (a->vblank != v - 1) return 0;
    }
    if (!a->shown) return 0;
    *frames = a->frames;
    *dark = a->dark;
    return 1;
}
