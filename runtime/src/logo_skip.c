/* Skipping the company logos at start ([General] skip_logos), in the game's own
 * logo sequence (Eternal Poison, SLUS-21779; game-specific addresses below).
 *
 * The logo scene (f_00311760, set up by f_003119e8, which loads
 * /status/atluslogo, bnglogo and fplogo.tm2) keeps its state in a work area
 * whose address is at gp + 7768 (gp = 0x0055a3f0):
 *   +336 state: per logo 100 start, 101 fade in (1 s), 102 hold, 103 fade out (1 s);
 *        after the third 9000..9002 (end: frees the textures, the title loads)
 *   +340 logo 0..2 (3 after the last)
 *   +344 hold timer in frames (180 for the first logo, 120 for the others)
 * Measured with a per-vblank probe (2026-12-07): logos from 2.3 s to 15.5 s of
 * game time, title loads at 15.6 s.
 *
 * The skip: when the first logo starts fading in (state 101, logo 0; the screen
 * is still black) it becomes "third logo, hold about to end" (state 102, logo 2,
 * timer 1). The game then does what it does at that moment anyway: starts the
 * title music (bgm031), the fade to black (state 103, 60 frames) and the end
 * states, so no game code is bypassed; only the waiting goes. The third logo
 * (Flight Plan) would show in that frame and under the fade (it starts from
 * clear, and the hold state draws no fade at all): its sprite is not drawn
 * (below). Done once per run, at a vblank (the game thread is between frames there).
 */
#include <string.h>
#include "runtime.h"
#include "ps2cpu.h"

#define LOGO_WORK_PTR 0x0055c248u    /* gp 0x0055a3f0 + 7768: the logo scene's work area */

static int g_on = -1;

void logo_skip_enable(int on) { g_on = on; }

/* each vblank, on the game thread (hw.c) */
void logo_skip_vblank(void) {
    if (g_on <= 0) return;
    uint32_t base, state, index, timer;
    memcpy(&base, g_ram + LOGO_WORK_PTR, 4);
    if (!base || base >= 0x2000000u - 400) return;
    memcpy(&state, g_ram + base + 336, 4);
    memcpy(&index, g_ram + base + 340, 4);
    memcpy(&timer, g_ram + base + 344, 4);
    if (state != 101 || index != 0) return;
    state = 102; index = 2; timer = 1;
    memcpy(g_ram + base + 336, &state, 4);
    memcpy(g_ram + base + 340, &index, 4);
    memcpy(g_ram + base + 344, &timer, 4);
    /* the third logo is drawn in the hold's last frame and under the fade (which
     * starts from clear): its draw entry (work + 48, 96 bytes per logo) gets a null
     * +16, which the sprite draw (f_001ccda0) skips; the textures are freed through
     * their own handles (work + 0/12/24) at the end, as usual */
    uint32_t null = 0;
    memcpy(g_ram + base + 48 + 2 * 96 + 16, &null, 4);
    g_on = 0;                      /* once: the logos play only at boot */
    ep_log("boot", "logos skipped (%.1f s)", host_seconds());
}
