/* The dialogue log (owner, 2026-12-21; docs/DIALOGUE_LOG_PLAN.md).
 *
 * The conversation lines so far, each with who said it, opened with Triangle while a line
 * waits for Cross (the page: overlay.cpp draw_dlog; the game paused meanwhile, as with the
 * settings menu). Conversations only: shops and menus do not use these functions.
 *
 * Code patches (config/code_patches.txt, set "dialogue_log", always on):
 *   f_00265898(box, name, text)  shows a line: a1 the speaker's name as the name plate shows
 *                                it ("???" before a character is introduced), a2 the text
 *                                (one box, up to three lines, '\n' between them)
 *   f_00265a80                   draws the line on screen and reads Cross, every frame while a
 *                                conversation box is up (story, town and battle conversations)
 *   f_00265f50                   the line's text and name plate (from f_00265a80): hidden while
 *                                the log is open (dlog_hide)
 * A new scene's script (a .rtb under /dmap/script) starts a divider before its first line.
 * Questions (f_00282e80, Yes / No) are left out (owner, 2026-12-21). */
#include <stdint.h>
#include <string.h>
#include "runtime.h"
#include "pad_script.h"
#include "dialogue_log.h"

#define DLOG_MAX 200

static DlogLine g_lines[DLOG_MAX];
static int g_first, g_count;            /* the oldest line's slot, how many */
static int g_divider_next;              /* a new scene: the next line gets a divider */
static volatile long g_wait_vblank = -1000;
static volatile long g_open_at;          /* Triangle pressed: the log opens at this vblank */
#define DLOG_HIDE_FRAMES 4

/* a guest C string into buf as UTF-8: '\n' kept, other control bytes dropped, bytes from
 * 0x80 taken as Latin-1 */
static void copy_text(uint32_t p, char *buf, size_t n) {
    size_t o = 0;
    if ((p & 0x1FFFFFFFu) >= 0x02000000u || p < 0x1000) { buf[0] = 0; return; }
    for (uint32_t k = 0; k < 1024 && o + 3 < n; k++) {
        uint8_t b = *(const uint8_t *)gptr(p + k);
        if (!b) break;
        if (b == '\n') buf[o++] = '\n';
        else if (b < 0x20 || b == 0x7f) continue;
        else if (b < 0x80) buf[o++] = (char)b;
        else { buf[o++] = (char)(0xC0 | (b >> 6)); buf[o++] = (char)(0x80 | (b & 0x3F)); }
    }
    buf[o] = 0;
}

void dlog_line(uint32_t name, uint32_t text) {
    DlogLine *l;
    if (g_count < DLOG_MAX) l = &g_lines[(g_first + g_count++) % DLOG_MAX];
    else { l = &g_lines[g_first]; g_first = (g_first + 1) % DLOG_MAX; }
    copy_text(name, l->name, sizeof l->name);
    copy_text(text, l->text, sizeof l->text);
    l->divider = g_divider_next && g_count > 1;
    g_divider_next = 0;
    static int said;
    if (!said++) ep_log("dlog", "dialogue log: first line kept (\"%s\")", l->name);
}

void dlog_waiting(void) {
    extern volatile long g_vblank_count;
    g_wait_vblank = g_vblank_count;
}

void dlog_file(const char *path) {
    if (!strncmp(path, "/dmap/script/", 13)) g_divider_next = 1;
}

int dlog_count(void) { return g_count; }
const DlogLine *dlog_get(int i) { return i >= 0 && i < g_count ? &g_lines[(g_first + i) % DLOG_MAX] : NULL; }

int dlog_conversation(void) {
    extern volatile long g_vblank_count;
    return g_count > 0 && g_vblank_count - g_wait_vblank <= 3;
}

/* the PS2 buttons of this frame (iop_pad.c): Triangle pressed while a conversation box is up
 * opens the log. Returns 1 while a box is up: Triangle is then the log's, not the game's. */
int dlog_pad(uint16_t buttons) {
    extern volatile long g_vblank_count;
    static int was;
    int tri = (buttons >> B_TRIANGLE) & 1, on = dlog_conversation();
    if (on && tri && !was && !g_open_at) g_open_at = g_vblank_count + DLOG_HIDE_FRAMES;
    if (g_open_at && g_vblank_count >= g_open_at) {
        int overlay_dlog_open(void);
        g_open_at = 0;
        overlay_dlog_open();
    }
    was = tri;
    return on || g_open_at;
}

/* The game's text hidden while the log is open (it showed through the see-through window): the
 * code patch at the entry of f_00265f50 (the line's text and its name plate, drawn every frame by
 * f_00265a80) returns at once while this says so. Triangle first hides it, the game draws
 * DLOG_HIDE_FRAMES more vblanks without it, then the log opens over that picture; closing the log
 * shows the text again from the next frame. (The box's dark band stays: its function, f_002655c8,
 * also moves the conversation on; skipped, the scene never started. Found 2026-12-21 by skipping
 * each candidate for a whole rec3 run.) */
int dlog_hide(void) {
    int overlay_dlog_shown(void);
    return g_open_at || overlay_dlog_shown();
}
