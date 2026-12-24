/* The performance overlay ([Video] show_fps = detailed; F3 cycles Off / FPS / Detailed):
 * what each vblank cost and how evenly frames came, for spotting why something feels
 * choppy (docs/PORT_FEATURES.md). perf_hud.c collects one record per vblank on the game
 * thread (where the overlay is drawn too); overlay.cpp draws it. While Detailed is on,
 * uneven game frames, dropped presents and long vblanks are written to game.log
 * ("perf" lines) with their breakdown. */
#ifndef PERF_HUD_H
#define PERF_HUD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 0 off, 1 the FPS counter, 2 detailed ([Video] show_fps: false / true / detailed) */
int perf_level(void);
const char *perf_level_next(void);          /* the value F3 sets: off -> FPS -> detailed -> off */

/* counters fed from elsewhere (any thread unless noted) */
extern volatile int64_t g_perf_disc_reads, g_perf_disc_bytes, g_perf_disc_slow;   /* iso.c */
extern volatile int64_t g_perf_present_drops;                                     /* d3d.c */
extern volatile int64_t g_perf_sound_gaps;     /* the sound output ran dry (audio.c) */
extern volatile uint64_t g_perf_feed_cyc;       /* graphics feed thread busy (gfx.c) */
extern volatile uint64_t g_perf_ee_wait_cyc;    /* game thread waiting for the feed thread (gfx.c) */
extern uint64_t g_perf_gfx_cyc;                 /* game thread doing graphics DMA work (gfx.c; that thread) */
extern double g_perf_idle_s;                    /* game thread idle, waiting for the next event (kernel.c; that thread) */
/* gs library (gs_gpu_mem.c): GPU timing while wanted, and shader compiles */
extern volatile int g_perf_gpu_want;
extern volatile float g_perf_gpu_ms;            /* GPU time of a recent vblank (read 4 vblanks late) */
extern volatile int64_t g_perf_shader_compiles;

double perf_now(void);                          /* real seconds (not the game clock) */

/* once per vblank on the game thread, after the present: dispfb identifies the displayed
 * buffer (a change is a new game frame), present_s this vblank's present, shown whether a
 * frame was presented, pic the number of the presented picture (gs_picture_id: a gap
 * means a finished picture never reached the screen) */
void perf_vblank(uint64_t dispfb, double present_s, int shown, uint32_t pic);

/* for drawing (overlay.cpp) */
#define PERF_HIST 240                           /* vblanks in the graph (4 s) */
typedef struct PerfView {
    int n;                                      /* samples in the arrays, oldest first */
    float frame_ms[PERF_HIST];                  /* real time between shown frames (held between) */
    float game_ms[PERF_HIST];                   /* time the current game frame stayed (held) */
    uint8_t mark[PERF_HIST];                    /* 1 dropped present, 2 disc read, 4 shader compile, 8 uneven,
                                                   16 skipped picture, 32 sound gap */
    /* the last second */
    float fps_shown, fps_game, vps, speed;
    float frame_avg, frame_min, frame_max;      /* ms between shown frames */
    float game_ms_avg, gfx_ms, wait_ms, present_ms, idle_ms, feed_ms, gpu_ms;   /* per vblank */
    int gaps[6];                                /* game frames lasting 1..5 vblanks, 6: more */
    int uneven, drops, disc_reads, disc_slow, shaders, skipped, sound_gaps;   /* over the graph's span */
    int async, gpu;                             /* feed thread on; GPU time known */
    char renderer[64];
    float gs_ms;                                /* the GS thread's busy time per vblank */
    int split;                                  /* the GS thread is on (gfx.c, EP_GS_SPLIT) */
} PerfView;
void perf_view(PerfView *v);

#ifdef __cplusplus
}
#endif
#endif
