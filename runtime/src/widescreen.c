/* [Video] widescreen: the "widescreen" code patch set (config/code_patches.txt, from
 * the PCSX2 widescreen patch) plus a 16:9 picture (d3d.c), movies kept at 4:3.
 * Switched live: the setting is checked at each vblank (game thread, between
 * frames), as the settings menu changes it. */
#include "runtime.h"

static int g_wide, g_movie;
static volatile int g_test = -1;    /* a pad script "toggle" step: overrides the setting */

void widescreen_toggle(void) { g_test = !g_wide; }

int picture_wide(void) { return g_wide && !g_movie; }

void widescreen_vblank(void) {
    static int gen = -1;
    if (gen != config_generation() || g_test >= 0) {
        gen = config_generation();
        /* [Video] dialog_text_fix: the conversation text drawn after its box (the game's
         * own order puts the box's dark background over the text) */
        static int fix = -1;
        int f = config_bool("Video", "dialog_text_fix");
        if (f != fix) { code_patch_set("dialog_text", f); fix = f; }
        static int fmc = -1; int m = config_bool("General", "fast_memory_card");
        if (m != fmc) { code_patch_set("fast_memory_card", m); fmc = m; }
        int on = g_test >= 0 ? g_test : config_bool("Video", "widescreen");
        if (on != g_wide) {
            if (!code_patch_set("widescreen", on) && on)
                ep_log("patch", "widescreen: not in this build (generated without config/code_patches.txt)");
            g_wide = on;
        }
    }
    int ipu_movie_playing(void);
    int m = ipu_movie_playing();
    if (m != g_movie && g_wide) ep_log("gfx", "movie %s: picture %s", m ? "playing" : "over", m ? "4:3" : "16:9");
    g_movie = m;
}
