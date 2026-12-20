/* Improved menuing: the menu screens' fades to and from black, quick.
 *
 * Part of the targeted decomp (docs/STATUS.md): the game's screen fade, by name
 * (docs/GAME_NAMES.md "Screen fade"). The menu screens (the title and the status/ screens:
 * the title's Load Game / Options / Gallery, the camp menus) start a fade with
 * ScreenFade_ToBlack(kind, frames) before they change screens and with
 * ScreenFade_FromBlack(kind, frames) once the next one is loaded; one global fade object
 * steps the level by 1/frames each frame and draws a black sprite over the picture. With
 * [General] improved_menus, a fade started from a menu screen takes one frame instead of
 * 10-30 (half a second to black, a quarter back). The copyright screen at boot keeps its
 * fades. Hooked in config/code_patches.txt, set "improved_menus".
 *
 * Coming back to the title from one of its pages, the title builds itself up again with its
 * own script's fades (/dmap/title/title.ups, docs/SOUNDTRACK.md "The layout files"): the
 * background from black over 100 frames, the logo over 50, the ribbons over 33. The script
 * is loaded once and stays in memory; with improved menuing its copy there is made instant
 * at the first menu fade after the title's first showing (opening a page), so the title's
 * first showing (the game's intro) keeps its fades. The same goes for the wipe that uncovers
 * the background (a texture scroll over 90 frames) and the return's waits before the logo
 * and ribbons (frame counter 2 at 40, 50, 80). Turned off, the game's values are put back.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "runtime.h"

/* The game's names (docs/GAME_NAMES.md) */
#define ScreenFade_FromBlack 0x001b2f40u    /* (a0 kind, a1 frames): level 1 -> 0 */
#define ScreenFade_ToBlack   0x001b2fc8u    /* (a0 kind, a1 frames): level 0 -> 1 */
/* the copyright screen (status/yocopyright.c): its two calls, left alone */
#define COPYRIGHT_FIRST 0x00311738u
#define COPYRIGHT_END   0x00311a00u
#define TITLE_FROM_BLACK 0x00264d14u          /* the title's own ScreenFade_FromBlack call */
extern uint8_t *g_ram;

/* The title script's fade command (title.ups): '9', the part's name, a 0, then the colour
 * and alpha to reach (4 bytes), the colour and alpha to start from (4), a mode byte (2: a
 * fade in or out), and the speed (float, the share of the way per frame: 0.01 = 100 frames).
 * In memory the script is not the file as loaded: its header is gone and its sections are
 * moved apart, so it is found by its first fade (the background's) and patched up to the
 * end of its last section (7f, then filler ff ff ff ff), the commands found by their form. */
static int title_fade_at(const uint8_t *b, uint32_t i, uint32_t *speed) {
    if (b[i] != '9' || b[i + 1] != 't' || (b[i + 2] != 'e' && b[i + 2] != 'i')) return 0;
    const uint8_t *z = memchr(b + i + 1, 0, 12);
    if (!z) return 0;
    uint32_t e = (uint32_t)(z - b) + 1;            /* after the name's 0 */
    if (b[e + 8] != 2) return 0;                   /* mode 2: a fade (1: a blink, kept) */
    *speed = e + 9;
    return 1;
}

/* what was changed, to put back when the setting is turned off (the F1 menu) */
static struct { uint32_t at, n; uint8_t orig[4]; } g_undo[48];
static int g_nundo;
static uint32_t g_script_at;                       /* the copy patched; 0: none */

static void undo_note(uint32_t at, uint32_t n) {
    if (g_nundo >= (int)(sizeof g_undo / sizeof g_undo[0])) return;
    g_undo[g_nundo].at = at; g_undo[g_nundo].n = n;
    memcpy(g_undo[g_nundo].orig, g_ram + at, n);
    g_nundo++;
}

static void title_script_set(int instant) {
    static const char bg[] = "9tit_bg00";
    uint8_t *ram = g_ram;
    const uint32_t span = 0x600;                   /* the sections' extent past it (~0x440) */
    int same = g_script_at && !memcmp(ram + g_script_at, bg, sizeof bg);
    if (!instant) {                                /* back to the game's values */
        if (same && g_nundo) {
            for (int u = 0; u < g_nundo; u++) memcpy(ram + g_undo[u].at, g_undo[u].orig, g_undo[u].n);
            ep_log("menu", "title script at %08x: its fades and waits put back", g_script_at);
        }
        g_nundo = 0; g_script_at = 0;
        return;
    }
    if (same) return;                              /* done already */
    g_nundo = 0; g_script_at = 0;                  /* a new copy (the title loaded again) */
    for (uint32_t a = 0x100000; a + span < 0x2000000; a++)
        if (ram[a] == '9' && !memcmp(ram + a, bg, sizeof bg)) { g_script_at = a; break; }
    if (!g_script_at) { ep_log("menu", "title script not found in memory: its fades stay"); return; }
    uint32_t at = g_script_at;
    int k = 0, ends = 0, w = 0, c = 0;
    for (uint32_t i = at - 0x40; i < at + span && ends < 2; i++) {
        uint32_t sp_at;
        if (ram[i] == 0x7f && !memcmp(ram + i + 1, "\xff\xff\xff\xff", 4)) { ends++; continue; }
        /* 'i' + name: a texture scroll (u, v floats ...; mode u32 at +16, frames u32 at +20);
         * tit_tx01's over 90 frames is the wipe that uncovers the background */
        if (ram[i] == 'i' && !memcmp(ram + i + 1, "tit_tx01", 9) && ram[i + 26] == 2 &&
            ram[i + 30] > 1 && !ram[i + 31]) { undo_note(i + 30, 1); ram[i + 30] = 1; w++; continue; }
        /* "if frame counter 2 == n" (71 8b 02 00 98 80 n 00): the return's waits (40, 50, 80) */
        if (ram[i] == 0x71 && ram[i + 1] == 0x8b && ram[i + 2] == 2 && ram[i + 3] == 0 &&
            ram[i + 4] == 0x98 && ram[i + 5] == 0x80 && !ram[i + 7]) {
            uint8_t v = ram[i + 6];
            if (v == 40 || v == 50 || v == 80) { undo_note(i + 6, 1); ram[i + 6] = v == 40 ? 1 : v == 50 ? 2 : 3; c++; }
            continue;
        }
        if (!title_fade_at(ram, i, &sp_at)) continue;
        float sp;
        memcpy(&sp, ram + sp_at, 4);
        if (!(sp > 0.001f && sp < 1.0f)) continue;
        undo_note(sp_at, 4);
        sp = 1.0f;
        memcpy(ram + sp_at, &sp, 4);
        k++;
    }
    ep_log("menu", "title script at %08x: %d fades, %d wipe, %d waits made instant (improved menuing)", at, k, w, c);
}

static int title_shows;                            /* the title has been shown (its intro) */
static int title_back;                             /* the title starts again after a page */

/* a page the port draws (the Jukebox) opens: the title script as for the game's pages */
void menu_fade_title_prepare(void) {
    if (title_shows) title_script_set(config_bool("General", "improved_menus"));
}

/* The title's menu (state 200, also 300 for the Prologue menu) holds the cursor 40 frames
 * after it is shown (+148, counted down; f_00264b38 at 0x00264f30, 0x002650fc), the time its
 * ribbons take to fade in. After a page with improved menuing: none. */
uint32_t menu_title_lock(uint32_t frames) {
    int back = title_back;
    title_back = 0;
    return back && config_bool("General", "improved_menus") ? 0 : frames;
}

/* Options' exit (f_0028a998, state 9000) waits for its parts' close slides (f_00313508, the
 * layout still moving) after the fade to black: 20 frames. With improved menuing the screen
 * is black at once, so the slides are not seen: no wait. */
uint32_t menu_page_slides_busy(uint32_t busy) {
    return busy && config_bool("General", "improved_menus") ? 0 : busy;
}

/* The card menu (f_00209fa0, the Load / save screens) shows its messages through
 * f_0020b0f8(ctx, message), which hands the text to the screen's box and returns 1 once the
 * box has shown it (at least 60 frames; 10 with improved menuing). The messages that stand
 * while the card is used: 2 "Checking the memory card" (the saves listed), 36 "Loading from the
 * memory card" (a save read), 30 "Creating save data" (a save written); the port does each at
 * once. With improved menuing they are reported shown without the box (owner, 2026-12-19: hide
 * every reading-the-card message). Still shown: the prompts (33 choose where to load, 28 where
 * to save), the result (32 "Save successful."), questions and errors. */
/* the message box's minimum time (f_002f0cd0): 60 frames, 10 with improved menuing (the
 * message still shows) */
uint32_t menu_card_box_frames(uint32_t frames) {
    return config_bool("General", "improved_menus") ? 10 : frames;
}

int menu_card_message_skip(uint32_t message) {
    static uint64_t logged;
    /* 2 checking the card, 36 reading a save (loading), 30 writing one (saving) */
    if ((message != 2 && message != 36 && message != 30) || !config_bool("General", "improved_menus")) return 0;
    if (!(logged >> message & 1)) {
        logged |= 1ull << message;
        ep_log("menu", "\"%s the memory card\" not shown (improved menuing)",
               message == 2 ? "Checking" : message == 36 ? "Reading" : "Writing to");
    }
    return 1;
}

/* The start-up card check (f_0020a788, before the title) shows its own messages: each frame the
 * number at its object's +36 (-1 none), its text handed to a box callback (read at 0x0020a828,
 * and on the first frame at 0x0020aa68: both patched; found with EP_WATCH_READS). 4 is
 * "Checking the memory card (PS2) in MEMORY CARD slot 1", up a few frames while the port reads
 * the card at once. The box itself is made and shown by another callback (0x002f0648, called
 * each frame from state 3 on, and at state 2; it always answers 1), so it opened empty when only
 * the text was held back. With improved menuing (owner, 2026-12-19) neither is shown until an
 * error is to be. Errors come two ways: a question ("No memory card ... continue without
 * saving?", the callback at 0x4cabd8, 0x002f07e8, which needs the box: it is made just before,
 * patch at 0x0020acf8), or another message number at +36 (its text waits a frame, so that the
 * box is made first). The box's close and destroy callbacks (0x002f0738, 0x002f0610) and the
 * text callback do nothing without a box. */
static int g_boot_card_error;      /* the start-up check has an error to show */
int menu_boot_box_skip(void) {
    return !g_boot_card_error && config_bool("General", "improved_menus");
}
/* before the check's question: 1 when the box was held back (the caller makes it now) */
int menu_boot_box_need(void) {
    if (!menu_boot_box_skip()) return 0;
    g_boot_card_error = 1;
    return 1;
}
int32_t menu_boot_card_message(int32_t m) {
    static int logged;
    if (!config_bool("General", "improved_menus")) return m;
    if (m == 4) {
        if (!logged) { logged = 1; ep_log("menu", "start-up \"Checking the memory card\" not shown (improved menuing)"); }
        return -1;
    }
    if (m >= 0 && !g_boot_card_error) {       /* an error: the box from the next frame, its text then */
        g_boot_card_error = 1;
        return -1;
    }
    return m;
}

/* ---- when a page takes buttons -------------------------------------------------------
 * The game's pages start reading buttons at their own moments (measured 2026-12-19, frames
 * after the Cross that chose them, improved menuing): Options 34 (after its opening), Load
 * Game 47 (its cursor's pop-in done: f_002f4118, asked only in its list state, after the
 * card reading), the Gallery 19, the Jukebox (runtime/src/jukebox.c) 10. Owner: all at
 * Options' moment. A press before it is lost, as on Options: the pad reports the buttons
 * released, and one held over the moment stays released until let go. */
#define TITLE_TO_PAGE 0x00264fc0u     /* the title's ScreenFade_ToBlack(30): a page chosen */
#define PAGE_INPUT_FRAMES 34
static volatile long g_page_opened = -1000000;
static volatile int g_page_direct;   /* the page reads the pad block itself (Load Game) */

/* frames: 1 when the page was chosen a frame before (the title's fade comes the frame after
 * the press; the Jukebox is chosen on the press's frame). direct: the page reads the pad
 * block itself, a frame sooner than pages that read through their input objects */
void menu_page_opened(int frames_ago, int direct) {
    extern volatile long g_vblank_count;
    g_page_opened = g_vblank_count - frames_ago;
    g_page_direct = direct;
}

int menu_page_input_ready(void) {
    extern volatile long g_vblank_count;
    return !config_bool("General", "improved_menus") || g_vblank_count - g_page_opened >= PAGE_INPUT_FRAMES;
}

/* the pad driver's buttons (runtime/src/iop_pad.c): none before the page listens */
uint16_t menu_page_buttons(uint16_t buttons) {
    static uint16_t held;     /* down while the page did not listen: released until let go */
    extern volatile long g_vblank_count;
    int ready = !config_bool("General", "improved_menus")
             || g_vblank_count - g_page_opened >= PAGE_INPUT_FRAMES + g_page_direct;
    if (!ready) { held |= buttons; return 0; }
    held &= buttons;
    return buttons & (uint16_t)~held;
}

/* Load Game in its list state: f_002f4118 says its cursor is still popping in; meanwhile the
 * page only queues presses (acted on when the cursor is in). Improved menuing: not busy from
 * Options' moment (the list state comes only after the card reading) */
uint32_t menu_load_busy(uint32_t busy) {
    if (!config_bool("General", "improved_menus")) return busy;
    return busy && !menu_page_input_ready();
}

uint32_t menu_fade_frames(uint32_t ra, uint32_t frames) {
    uint32_t n = frames;
    /* the title starting again after a page: the title object's +144 is 0 (set for its
     * first showing, Press Start) */
    if (ra - 8 == TITLE_FROM_BLACK) {
        uint32_t t;
        memcpy(&t, g_ram + 0x55a3f0u + 6524u, 4);
        uint32_t first;
        memcpy(&first, g_ram + (t & 0x1ffffffu) + 144, 4);
        title_back = t && first == 0;
    }
    /* after the title's first showing (its intro, kept), before it comes back: the script's
     * copy is patched at the next menu fade (opening a page) */
    if (title_shows) title_script_set(config_bool("General", "improved_menus"));
    if (ra - 8 == TITLE_FROM_BLACK) title_shows = 1;
    if (ra - 8 == TITLE_TO_PAGE) {      /* Load Game, Options, Gallery (title cursor +132: 1-3) */
        uint32_t t, entry;
        memcpy(&t, g_ram + 0x55a3f0u + 6524u, 4);
        memcpy(&entry, g_ram + (t & 0x1ffffffu) + 132, 4);
        if (t && entry >= 1 && entry <= 3) menu_page_opened(1, entry == 1);  /* 1: Load Game */
    }
    /* the title's first showing keeps its fade from black too: its intro (the logo coming in)
     * plays during it and Press Start waits for it; at 1 frame a quick Start reached the menu
     * before the logo had come in, and it never did (owner, 2026-12-20). After a page: 1 */
    int title_intro = ra - 8 == TITLE_FROM_BLACK && !title_back;
    if (!(ra >= COPYRIGHT_FIRST && ra < COPYRIGHT_END) && !title_intro && config_bool("General", "improved_menus")) n = 1;
    ep_log("menu", "screen fade from %08x: %u frames%s", ra - 8, frames, n != frames ? " -> 1 (improved menuing)" : "");
    return n;
}

/* ---- the status screens' own timings (docs/GAME_NAMES.md "The title's pages") ----------
 * The screens slide their parts in and out with the layout library's f_003136d0(part, ...,
 * mode 2 in / 1 out, f12 delay, f13 frames), each slide paired with an end event
 * (f_00312eb0, f12 its frame, called 12 bytes after the slide); the Load / save screen also
 * fades itself in with a colour fade of its own, and holds its cursor back with a delay of
 * its own (f_002f3d78). Each call site that improved menuing
 * changes is listed here: one table for the menus' timings. */
/* KEEP: the game's timing; INSTANT: at once; QUICK: delay and length times QUICK_SCALE
 * (the animation kept, sooner and shorter) */
enum { KEEP, INSTANT, QUICK };
#define QUICK_SCALE (1.0f / 4.0f)
static const struct { uint32_t site; int what; const char *what_it_is; } k_sites[] = {
    {0x002f17f0, INSTANT, "Load: its fade in (30 frames)"},
    {0x002f1c60, INSTANT, "Load: its fade out (30 frames)"},
    {0x002f31b8, QUICK, "Load: the save slots slide in, one after another (each 15 after the last, 20 frames)"},
    {0x002f3154, INSTANT, "Load: the save slots slide out"},
    {0x002f2908, INSTANT, "Load: the corners slide out"},
    {0x002f2768, INSTANT, "Load: the prompt bar slides out"},
    {0x002f25c0, INSTANT, "Load: the banner slides out"},
    {0x002f1ab4, INSTANT, "Load: the card check waits for the opening slides (state 5)"},
    {0x002f1ad0, INSTANT, "Load: the same wait again (state 6)"},
    {0x002f135c, QUICK, "Load: the cursor held back 50 frames, the slots' slide in (quick with it)"},
};

static int site_kind(uint32_t site) {
    for (unsigned k = 0; k < sizeof k_sites / sizeof k_sites[0]; k++)
        if (k_sites[k].site == site) return config_bool("General", "improved_menus") ? k_sites[k].what : KEEP;
    return KEEP;
}

static int site_instant(uint32_t site) { return site_kind(site) == INSTANT; }

/* a float frame count scaled for a QUICK site (at least 1 frame for a length) */
static void scale_frames(uint32_t *v, float min) {
    float f;
    memcpy(&f, v, 4);
    f = (float)(int)(f * QUICK_SCALE + 0.5f);
    if (f < min) f = min;
    memcpy(v, &f, 4);
}

/* a frame count set by the game's code at a listed site (an li of the count) */
uint32_t menu_site_frames(uint32_t site, uint32_t frames) {
    return site_instant(site) ? 1 : frames;
}

void menu_slide_time(uint32_t ra, uint32_t mode, uint32_t *delay, uint32_t *frames) {
    {   /* the Load / save screen's banner, the Options screen's prompt bar: the port's header
         * and bar follow them (gallery.c) */
        void card_header_slide(uint32_t site, float delay);
        void options_bar_slide(uint32_t site, uint32_t mode, float delay);
        float d;
        memcpy(&d, delay, 4);
        card_header_slide(ra - 8, d);
        options_bar_slide(ra - 8, mode, d);
    }
    int kind = site_kind(ra - 8);
    if (kind == QUICK) { scale_frames(delay, 0); scale_frames(frames, 1); return; }
    if (kind != INSTANT) return;
    float d = 0, f = 1;
    memcpy(delay, &d, 4); memcpy(frames, &f, 4);
}

/* "still sliding?" (f_00313508) asked at a listed site: no, so the screen goes on while
 * its parts finish sliding */
uint32_t menu_site_busy(uint32_t site, uint32_t busy) {
    return site_instant(site) ? 0 : busy;
}

/* ---- the memory card task, run to the end of a reading job (always) --------------------
 * The card task f_00207fb8 (state 0x004b5fd0: +4 a request pending, +8 the job word,
 * 0x1xx check the card, 0x3xx list the saves) takes one step per call: collect a request's
 * result, or send the next. Its three callers run it in a loop (code_patches.txt) while this
 * says so. The port answers a request 0.2 ms later (sif.c, so that a waiting thread lets
 * others run); a loop is faster than that, so every step waited for the next frame, about
 * 3 frames per save. In a reading job the reply is handed over at once: the whole list in
 * one frame. Any request that could change the card stops it (g_mc_changes): saving
 * keeps its pace. Other jobs: the loop as before (64 steps, replies when they come).
 * EP_CARD_PACE=1 (tests): one step per frame, as the game has it. */
int mc_task_again(int k) {
    extern unsigned long g_mc_requests, g_mc_changes;
    int sif_reply_now(void);
    void kernel_interrupts_now(void);
    static unsigned long changes0, requests0;
    static int idle;
    static int pace = -1;
    if (pace < 0) { const char *e = getenv("EP_CARD_PACE"); pace = e && e[0] == '1'; }
    if (pace) return 0;
    uint32_t job, pending;
    memcpy(&job, g_ram + 0x004b5fd8u, 4);
    memcpy(&pending, g_ram + 0x004b5fd4u, 4);
    if (job == 0) return 0;
    if (k == 1) { changes0 = g_mc_changes; requests0 = g_mc_requests; idle = 0; }
    if ((job >> 8) != 1 && (job >> 8) != 3) return k < 64;
    if (g_mc_changes != changes0) {
        static int logged;
        if (!logged) { logged = 1; ep_log("mc", "a change to the card during a reading job (%x): read at the game's pace", job); }
        return k < 64;
    }
    if (k >= 4000) return 0;
    if (pending) {
        if (g_mc_requests == requests0) { if (++idle > 3) return 0; } else { idle = 0; requests0 = g_mc_requests; }
        sif_reply_now();
        kernel_interrupts_now();
    }
    return 1;
}

/* a delay (float frames) passed by a listed call site */
void menu_site_delay(uint32_t ra, uint32_t *delay) {
    int kind = site_kind(ra - 8);
    if (kind == QUICK) { scale_frames(delay, 0); return; }
    if (kind != INSTANT) return;
    float d = 0;
    memcpy(delay, &d, 4);
}

void menu_slide_event(uint32_t ra, uint32_t *at) {
    if (!site_instant(ra - 8 - 12)) return;     /* its slide's call, 12 bytes before */
    float f = 1;
    memcpy(at, &f, 4);
}
