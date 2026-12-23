/* [Video] widescreen: the "widescreen" code patch set (config/code_patches.txt, from
 * the PCSX2 widescreen patch) plus a 16:9 picture (d3d.c), movies kept at 4:3.
 * Read once at start (owner, 2026-12-08: not every screen takes a change in the
 * middle of the game well); a pad script "toggle" step still switches it (tests:
 * 4:3 / 16:9 shots of the same moment). The other code patch settings here stay
 * live: checked at each vblank (game thread, between frames). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "gs.h"
#include "iso.h"
#include "font_hi.h"
#include "pack_hi.h"
#include "movie.h"

static int g_wide, g_movie;
static volatile int g_test = -1;    /* a pad script "toggle" step: overrides the setting */

void widescreen_toggle(void) { g_test = !g_wide; }

int picture_wide(void) { return g_wide && !g_movie; }

void widescreen_vblank(void) {
    static int gen = -1;
    if (gen != config_generation() || g_test >= 0) {
        gen = config_generation();
        /* the conversation text drawn after its box (the game's own order puts the box's
         * dark background over the text): always on since 2026-12-08 (owner: no reason to
         * offer the bug; was [Video] dialog_text_fix). EP_DIALOG_FIX=0 shows the game's
         * own order, for comparisons. */
        static int fix = -1;
        if (fix < 0) {
            const char *e = getenv("EP_DIALOG_FIX");
            fix = !(e && e[0] == '0');
            code_patch_set("dialog_text", fix);
            /* the game's reset combo (L1 + R1 + Select + Start) off: config/code_patches.txt */
            code_patch_set("no_reset_combo", 1);
            /* the message box lace tiles lined up (config/code_patches.txt) */
            code_patch_set("lace_seam", 1);
            /* the Uzaporium's border tiles lined up (config/code_patches.txt) */
            code_patch_set("uzaporium_seam", 1);
            /* the rope above the Uzaporium's cursor joins the gem (config/code_patches.txt) */
            code_patch_set("uzaporium_rope", 1);
            /* triangle while targeting opens STATUS (runtime/src/target_info.c) */
            code_patch_set("target_info", 1);
            /* the Jukebox entry's title code (runtime/src/jukebox.c; [General] jukebox decides per title load) */
            code_patch_set("jukebox", 1);
            /* the menu screens' fades (runtime/src/menu_fade.c; [General] improved_menus decides per fade) */
            code_patch_set("improved_menus", 1);
            /* the memory card read as fast as the PC answers (runtime/src/menu_fade.c) */
            code_patch_set("card_task", 1);
            /* the conversation lines for the dialogue log (runtime/src/dialogue_log.c) */
            code_patch_set("dialogue_log", 1);
        }
        /* [Video] flicker_filter = false: the game's anti-flicker pass is skipped (gs.c) */
        {
            int off = !config_bool("Video", "flicker_filter");
            if (off != g_gs_no_deflicker) {
                g_gs_no_deflicker = off;
                ep_log("gfx", "anti-flicker filter %s", off ? "off" : "on");
            }
        }
        /* [Video] resolution_scale: the hardware renderer takes it between frames (gs_hw.c) */
        {
            extern volatile int g_gs_scale_request;
            int sc = atoi(config_str("Video", "resolution_scale"));   /* read each frame: no log */
            sc = sc < 1 ? 1 : sc > 6 ? 6 : sc;
            if (sc != g_gs_scale_request) g_gs_scale_request = sc;
        }
        /* the sharper dialog font at internal resolution 2x and up (gs/font_hi.c): BIZ UDPGothic
         * Bold, no choice (owner, 2026-12-12); EP_TEXT_FONT for tests ("game": the game's own
         * letters). The disc's own font (eng.dat in DATA/SYSTEM.DAT) is read once to compare */
        {
            static int ref;
            if (!ref && iso_ready()) {
                static uint8_t eng[FONT_HI_W * FONT_HI_H / 2];
                IsoFile f;
                ref = 1;
                if (iso_find("/DATA/SYSTEM.DAT", &f) && !f.is_dir && f.size >= 0xf4000 + sizeof eng &&
                    iso_read(f.lsn, 0xf4000, sizeof eng, eng))
                    font_hi_set_reference(eng, sizeof eng);
            }
            static int face;
            if (!face) {
                const char *tf = getenv("EP_TEXT_FONT");
                if (!tf) tf = "BIZUDPGothic-Bold.ttf";
                face = 1;
                font_hi_set_face(tf);
                ep_log("gfx", "text font at internal resolution 2x and up: %s", tf);
            }
        }
        static int fdl = -1; int fd = config_bool("General", "fast_dialog");
        if (fd != fdl) { code_patch_set("fast_dialog", fd); fdl = fd; }
        /* [General] battle_fade_black: the 3D attack scenes fade to black, not to white */
        static int bfl = -1; int bf = config_bool("General", "battle_fade_black");
        if (bf != bfl) { code_patch_set("battle_fade", bf); bfl = bf; }
        /* [General] improved_menus: Cross starts the game at the title, as Start does, and Start
         * chooses on the title's menu (config/code_patches.txt title_cross) */
        static int imp = -1; int im = config_bool("General", "improved_menus");
        if (im != imp) { code_patch_set("title_cross", im); imp = im; }
        static int at_start = -1;
        if (at_start < 0) at_start = config_bool("Video", "widescreen");
        int on = g_test >= 0 ? g_test : at_start;
        if (on != g_wide) {
            if (!code_patch_set("widescreen", on) && on)
                ep_log("patch", "widescreen: not in this build (generated without config/code_patches.txt)");
            g_wide = on;
        }
    }
    /* [Video] hd_pack: an installed texture pack's pictures drawn or not (gs/pack_hi.c) */
    if (g_pack_hi_on) {
        static int pgen = -1, set;
        static double later = -1;            /* EP_HD_PACK_LATER=<s> (tests): the other way from then on */
        if (later < 0) { const char *e = getenv("EP_HD_PACK_LATER"); later = e ? atof(e) : 1e300; }
        if (pgen != config_generation()) { pgen = config_generation(); set = config_bool("Video", "hd_pack"); }
        int show = set ^ (host_seconds() >= later);
        if (show != g_pack_hi_show) {
            g_pack_hi_show = show;
            ep_log("gfx", "HD texture pack %s", show ? "on" : "off");
        }
    }
    movie_vblank();                        /* movie.c: the movie over? */
    int ipu_movie_playing(void);
    int m = ipu_movie_playing();
    if (m != g_movie && g_wide) ep_log("gfx", "movie %s: picture %s", m ? "playing" : "over", m ? "4:3" : "16:9");
    g_movie = m;
}
