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
 * darkens with the page it lies on.
 *
 * The Load / save screen (the title's Load Game, the camp's Save and Load) gets the same header
 * (owner, 2026-12-19): its update f_002f0a20 (a0 its object, each frame from its opening to its
 * close) calls card_screen_tick (improved_menus patch at 0x002f0a20); the banner's slides
 * (f_003136d0 from 0x002f2624 in, 0x002f25c0 out: menu_fade.c menu_slide_time) say when it is
 * up. The game's own banner, word and corners are not drawn then (jukebox.c: their texels made
 * clear as the sheets load).
 *
 * The Options screen (the title's and the camp's) gets the port's prompt bar the same way: its
 * update f_0028a998 (each frame from opening to close) calls options_screen_tick (patch at
 * 0x0028a998); its bar slides in from f_0028c180 (the call at 0x0028c288, mode 2; found by making
 * each of the screen's slides instant in turn, 2026-12-19) and is drawn until the close's step 5,
 * when the game's page goes. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "gallery.h"

#define GALLERY_FADE_PTR 0x552f70u
#define HIST 64

typedef struct { long vblank; int shown; long frames; float dark; int word; } Answer;
/* a screen followed per update: its answers by vblank & (HIST - 1) */
typedef struct { Answer hist[HIST]; volatile uint32_t obj; volatile long seen; } Track;
static Track g_gal = {.seen = -1000000};    /* the Gallery screen */
static Track g_card = {.seen = -1000000};   /* the Load / save screen */
static Track g_opt = {.seen = -1000000};    /* the Options screen */
static volatile long g_opened = -1;        /* the vblank the Gallery's page first showed, -1: not yet */

/* an update at vblank v: a new visit when the object changed or updates stopped for a while */
static int track_new_visit(const Track *t, uint32_t obj, long v) { return v - t->seen > 2 || obj != t->obj; }
static void track_put(Track *t, uint32_t obj, long v, int shown, long frames, float dark, int word) {
    t->obj = obj;
    t->seen = v;
    Answer *a = &t->hist[v & (HIST - 1)];
    a->shown = shown;
    a->frames = frames;
    a->dark = dark;
    a->word = word;
    a->vblank = v;                          /* (last: the entry is whole once this is set) */
}
/* the answer for the picture on screen, NULL: nothing to draw */
static const Answer *track_get(const Track *t) {
    extern volatile long g_vblank_count;
    long gfx_shown_vblank(void);
    /* the picture shown at a vblank is the one the game drew two updates before its latest:
     * measured 2026-12-19 (the page's brightness per frame through the fades against the fade's
     * value per update; the frame's matches the page's in both directions at -3) */
    static int offset = -1000;
    if (offset == -1000) { const char *e = getenv("EP_GALLERY_SYNC"); offset = e ? atoi(e) : -3; }
    if (!config_bool("General", "improved_menus")) return NULL;
    long now = g_vblank_count, seen = t->seen;
    if (!t->obj || now - seen > 2 + HIST / 2) return NULL;
    long v = gfx_shown_vblank() + offset;
    if (v > seen + 1) return NULL;          /* past the screen's last update: it has closed */
    if (v > seen || v < now - HIST / 2) v = seen;           /* no answer for it: the newest */
    const Answer *a = &t->hist[v & (HIST - 1)];
    if (a->vblank != v) {                                   /* no update that vblank: the one before */
        a = &t->hist[(v - 1) & (HIST - 1)];
        if (a->vblank != v - 1) return NULL;
    }
    return a->shown ? a : NULL;
}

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
    if (track_new_visit(&g_gal, obj, v)) g_opened = -1;
    if (page && g_opened < 0) g_opened = v;
    track_put(&g_gal, obj, v, page && g_opened >= 0, v - g_opened, fade_alpha(obj), 0);
}

/* The frame to draw over the picture on screen: 0 none; else *frames since the page first
 * showed (this visit) and *dark, how far the game's black fade covers it (0..1: the frame darkens too). */
int gallery_frame(long *frames, float *dark) {
    const Answer *a = track_get(&g_gal);
    if (!a) return 0;
    *frames = a->frames;
    *dark = a->dark;
    return 1;
}

/* ---- the Load / save screen's header ---------------------------------------------------- */
static volatile long g_card_in = -1;        /* the vblank its banner began sliding in, -1: not yet */
static volatile int g_card_out;             /* its banner has slid out */
static volatile int g_card_save;            /* SAVE (else LOAD) */

void card_screen_tick(uint32_t obj) {
    extern volatile long g_vblank_count;
    long v = g_vblank_count;
    if (track_new_visit(&g_card, obj, v)) { g_card_in = -1; g_card_out = 0; }
    long in = g_card_in;
    track_put(&g_card, obj, v, in >= 0 && !g_card_out, v - in, 0, g_card_save);
}

/* the banner's slides (menu_fade.c, from f_003136d0's hook): site the call's address, delay
 * its delay in frames */
void card_header_slide(uint32_t site, float delay) {
    extern volatile long g_vblank_count;
    if (site == 0x002f2624u) {                  /* in */
        /* the word as the banner's maker f_002f2428 picks it (0x002f2448): the object at
         * 0x55652c there with +24 clear: 1, LOAD (the title, the camp's Load); else 2, SAVE
         * (checked 2026-12-19: the title's Load Game, the camp's Save) */
        uint32_t p = ld32(0x0055652cu);
        g_card_save = !(p != 0 && ld32(p + 24) == 0);
        g_card_in = g_vblank_count + (long)(delay + 0.5f);
        g_card_out = 0;
        ep_log("menu", "Load / save screen: banner in (%s)", g_card_save ? "SAVE" : "LOAD");
    } else if (site == 0x002f25c0u)             /* out */
        g_card_out = 1;
}

/* the header to draw now: 0 none; else *frames since its banner began sliding in, *save SAVE */
int card_header_frame(long *frames, int *save) {
    const Answer *a = track_get(&g_card);
    if (!a) return 0;
    *frames = a->frames;
    *save = a->word;
    return 1;
}

/* ---- the Options screen's prompt bar ------------------------------------------------------ */
static volatile long g_opt_in = -1;         /* the vblank its bar began sliding in, -1: not yet */

void options_screen_tick(uint32_t obj) {
    extern volatile long g_vblank_count;
    long v = g_vblank_count;
    if (track_new_visit(&g_opt, obj, v)) g_opt_in = -1;
    long in = g_opt_in;
    /* the object: +4 its state (0x40 open, 9000 closing), +8 the step; the page is gone from
     * the close's step 5 (measured per frame against the game's own bar, 2026-12-19) */
    uint32_t st = ld32(obj + 4), step = ld32(obj + 8);
    int shown = in >= 0 && !(st == 9000 && step >= 5);
    track_put(&g_opt, obj, v, shown, v - in, 0, 0);
}

void options_bar_slide(uint32_t site, uint32_t mode, float delay) {
    extern volatile long g_vblank_count;
    /* (one vblank earlier than the call: the game's bar shows a frame before the count says) */
    if (site == 0x0028c288u && mode == 2) g_opt_in = g_vblank_count - 1 + (long)(delay + 0.5f);
}

/* the Options bar to draw now: 0 none; else *frames since it began sliding in */
int options_bar_frame(long *frames) {
    const Answer *a = track_get(&g_opt);
    if (!a) return 0;
    *frames = a->frames;
    return 1;
}
