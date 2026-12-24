/* User settings: game.ini next to the program.
 *
 * Every option has a built-in default (the table below). If the file is
 * missing it is written with all defaults and a comment per option, so
 * deleting it resets everything; options a newer version adds are appended
 * to an existing file without touching the user's values. A missing key or
 * an unreadable value falls back to the default (with a line in game.log).
 *
 * Format: [Section] headers, "key = value" lines, comments start with ; or #.
 * Environment variables named in the table override the file (for testing).
 * Debug switches stay environment-only (see docs/STATUS.md).
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "game_info.h"

typedef struct Option {
    const char *section, *key, *def, *env, *help;
} Option;

static const Option k_options[] = {
    {"General", "iso", "", "EP_ISO",
     "Disc image (.iso) to play, when there is no data folder (a .chd: the setup extracts the data folder from it). Empty: the first .iso found in place_game_iso_here."},
    {"General", "data", "", "EP_DATA",
     "Folder with the game files extracted from the disc (tools/extract_iso.py). Empty: the data folder next to the "
     "program. When it is there, the disc image is not needed."},
    {"General", "saves", "", "EP_SAVES",
     "Folder for the memory cards (mc0, mc1). Empty: the saves folder next to the program."},
    {"General", "skip_logos", "true", NULL,
     "Skip the company logos at startup: the title comes right after the start-up loading (true/false)."},
    {"General", "battle_fade_black", "true", "EP_BATTLE_FADE_BLACK",
     "In battle, the picture fades to black before a 3D attack scene (true), or to white as in the original game (false)."},
    {"General", "movie_subtitles", "true", "EP_MOVIE_SUBTITLES",
     "Subtitles in the movies (true/false). Not with the undub's movies, which have their own."},
    {"General", "fast_dialog", "true", "EP_FAST_DIALOG",
     "Faster conversations (true/false): a conversation line takes X after 5 frames instead of the "
     "game's 20, so mashing X moves through the lines faster. The pauses the scene "
     "itself makes (a character walking, a portrait moving) stay."},
    {"General", "jukebox", "true", "EP_JUKEBOX",
     "A Jukebox entry on the title menu, after the prologue (true/false). false: the title menu is the game's "
     "own. Takes effect the next time the title screen shows."},
    {"General", "improved_menus", "true", "EP_IMPROVED_MENUS",
     "Improved menuing (true/false): menu screens open and close at once, without the game's fade to "
     "black, and the title comes back from a page at once, without rebuilding itself; no memory card "
     "boxes while the card is checked, read or written (its questions and errors still show); the "
     "Options, Load / save, Gallery and Jukebox screens share one header and prompt look; Cross "
     "starts the game at the title, as Start does, and Start chooses on the title's menu. false: the "
     "game's own menus and transitions."},
    {"General", "fast_forward_speed", "1.5", NULL,
     "Game speed while fast forward is on (Tab toggles it), 1.5-8. Music and voices keep their normal speed."},
    {"General", "in_background", "pause", "EP_IN_BACKGROUND",
     "What the game does while another window is in front (alt-tab, minimised): pause (stands still, as with the "
     "settings menu open), mute (goes on without sound) or run."},
    {"General", "save_backups", "10", "EP_SAVE_BACKUPS",
     "At each start the memory cards (saves\\mc0, mc1) are copied to saves\\backups\\<date time> when they changed "
     "since the last copy; this many copies are kept (0: no copies)."},
    {"General", "first_start_asked", "true", NULL,
     "The question of the first start (the recommended graphical settings) was answered; false: it is asked at the "
     "next title screen (true/false)."},
    {"Audio", "volume", "8", "EP_VOLUME",
     "Master volume, 0-10: 0 is silent, each step is the same change in loudness (3 dB). "
     "Older values 11-100 (percent) are converted at the start."},
    {"Video", "renderer", "hardware", "EP_RENDERER",
     "hardware: the GS on the graphics card's own drawing hardware (the default; fast, also on laptops; "
     "within a few shades of the exact picture); gpu: on the graphics card, exactly as the PS2 draws "
     "(slower on weak graphics); software: on the processor (the reference)."},
    {"Video", "fullscreen", "true", "EP_FULLSCREEN",
     "Start in borderless fullscreen (true/false). F11 or Alt+Enter switch between window and fullscreen."},
    {"Video", "scale", "stretch", NULL,
     "Picture size in the window: stretch = as large as fits in the TV's 4:3 shape (16:9 with widescreen); "
     "stretch_aspect = as large as fits with square game pixels (640:448, a little wider than 4:3); integer = "
     "the largest whole multiple of the game's picture that fits, in width and height (CRT shaders: even "
     "scanlines and mask, no bands). Older values (1x-8x, integer_height) count as integer."},
    {"Video", "resolution_scale", "1", "EP_RESOLUTION_SCALE",
     "Internal resolution, 1-6: the game drawn at this many times the PS2's 640x448 (2: 1280x896, "
     "3: 1920x1344, 4: 2560x1792, 5: 3200x2240, 6: 3840x2688), then fitted to the window. Sharper 3D, "
     "edges and effects; the dialog text is redrawn sharp (BIZ UDPGothic Bold); other 2D art and text "
     "keep their own resolution. Work in progress. Only with renderer = hardware (GPU "
     "(fast)). Shader presets get the native picture (they are made for it). Changes apply at once."},
    {"Video", "hd_pack", "true", "EP_HD_PACK",
     "Draw the pictures of an installed HD texture pack (one made for PCSX2) in place of the game's (true/false). "
     "The pack's SLUS-21779 folder goes in the mods folder, or next to the program; it is found at the next start. "
     "Only with an internal resolution of 2x or more, and without a shader preset. Changes apply at once."},
    {"Video", "flicker_filter", "false", "EP_FLICKER_FILTER",
     "The original game's anti-flicker filter (true/false), part of its look on a PS2: it blends every line "
     "with the one below, made for interlaced TVs. Off (the default): a sharper picture, and shaders get it "
     "unsoftened; Smooth scaling softens without shaders."},
    {"Video", "show_fps", "false", "EP_SHOW_FPS",
     "Performance overlay, also in fullscreen: false (off), true (frames per second in the top-left "
     "corner: white at full speed, yellow below 58, red below 45; \">>\" in fast forward) or detailed "
     "(top right: frame rates, the renderer, frame times and a graph of the last 4 seconds, where the "
     "time goes, skipped and dropped frames, disc reads; uneven and skipped frames are also written to game.log). The hotkey "
     "cycles through the three."},
    {"Video", "button_prompts", "auto", "EP_PROMPTS",
     "Which buttons the game's prompts show: auto (from the controller: Nintendo, PlayStation or Xbox "
     "buttons for those controllers, the game's own with none or another kind), original (the game's "
     "own PS2 prompts), nintendo, playstation or xbox (pictures in mods' prompts_nintendo, "
     "prompts_playstation and prompts folders, made by the setup with tools/prompt_paste.py). Pictures "
     "already loaded keep their buttons until the game loads them again (a restart changes them all)."},
    {"Video", "widescreen", "false", "EP_WIDESCREEN",
     "16:9 widescreen: the 3D view shows more at the sides and the picture is shown at 16:9 (true/false). "
     "Movies stay 4:3. From the PCSX2 widescreen patch by Arapapa; screens it does not cover look stretched. "
     "Takes effect at the next start."},
    {"Video", "vsync", "true", "EP_VSYNC",
     "Change the picture only between screen refreshes: no tearing (a line through the picture during movement). "
     "false: slightly less delay, with tearing (true/false)."},
    {"Video", "smooth", "true", NULL,
     "Smooth (bilinear) scaling of the picture to the window size; false keeps sharp pixels (true/false)."},
    {"Video", "background", "", "EP_BACKGROUND",
     "A picture around the game's picture instead of black bars: a PNG, relative to the program's folder (e.g. "
     "shaders/eternal-poison/backgrounds/ornament-wall.png, made by tools/bezel_bg.py) or a full path. It fills "
     "the window. Empty: black. With a Mega Bezel preset it becomes the preset's own background (the preset "
     "reloads when this or the two settings below change)."},
    {"Video", "background_brightness", "100", "EP_BACKGROUND_BRIGHTNESS",
     "Brightness of the background picture, 0-100 percent (lower: darker, so the game's picture stands out). "
     "The same with Mega Bezel presets."},
    {"Video", "background_blur", "10", "EP_BACKGROUND_BLUR",
     "Blur of the background picture, 0 (sharp) to 100 (very soft). The same with Mega Bezel presets."},
    {"Video", "shader", "", "EP_SHADER",
     "Post-processing shader (CRT effects and others): a RetroArch slang preset (.slangp) inside the shaders folder "
     "next to the program, e.g. eternal-poison/crt-consumer.slangp (the menu lists shaders/list.txt). Needs "
     "librashader.dll next to the program. Empty: none. F8 switches it off and on. Mega Bezel presets draw the "
     "whole window (the TV around the picture), the others the game's 4:3 picture."},
    {"Video", "shader_cache", "false", "EP_SHADER_CACHE",
     "Keep compiled shaders so a preset loads faster from its second use. The presets that come with the game take "
     "1-2 s without it on a fast PC; other large ones can take 10-20 s. Note: this creates a folder outside the game's folder, %LOCALAPPDATA%\\librashader (librashader's "
     "own place, shared with other programs that use it; about 15 MB per heavy preset). It stays there if the game "
     "is removed: delete that folder to clear it. Applies from the next shader load (true/false)."},
    {"Video", "hdr", "auto", "EP_HDR",
     "HDR output: auto = when the window's display is in HDR mode (Windows HDR on); off = never; on = always "
     "(testing). The game's picture is expanded to HDR: whites at the brightness below, highlights up to the peak."},
    {"Video", "hdr_brightness", "200", NULL,
     "HDR: brightness of the game's white in nits (paper white), 80-480. Raise it if the picture looks dim."},
    {"Video", "hdr_peak", "600", NULL,
     "HDR: brightness of the brightest highlights in nits, 80-10000 (about your TV's peak). The same as "
     "hdr_brightness: no highlight expansion."},
    {"Video", "hdr_saturation", "1", NULL,
     "HDR: colour saturation, 0.5-2 (1 = the game's own colours)."},
    {"Video", "graphics_thread", "true", "EP_ASYNC_GS",
     "Do the graphics work (the PS2's VIF1, VU1 and GS) on its own processor core, beside the game, as the PS2's "
     "own units ran beside its main processor: steadier frame rates in heavy 3D scenes. Each frame is still "
     "finished by the next screen refresh, so input delay is unchanged. false: all on one core (true/false)."},
    {"Video", "gs_thread", "true", "EP_GS_SPLIT",
     "Split the graphics work over two processor cores: one runs the PS2's VIF1 and VU1, the other its GS "
     "and the drawing, side by side as on the PS2. About half the time per frame on the busiest core in heavy "
     "3D scenes, for slower processors. Needs graphics_thread. false: all graphics work on one core (true/false)."},
    {"Video", "frame_skip", "true", NULL,
     "Skip drawing a frame when the renderer falls behind, so the game keeps full speed (true/false)."},
    {"Controls", "cross", "A", NULL,
     "Controller button for the PS2's Cross: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_cross", "Z", NULL,
     "Keyboard key for the PS2's Cross (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "circle", "B", NULL,
     "Controller button for the PS2's Circle: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_circle", "X", NULL,
     "Keyboard key for the PS2's Circle (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "square", "X", NULL,
     "Controller button for the PS2's Square: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_square", "A", NULL,
     "Keyboard key for the PS2's Square (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "triangle", "Y", NULL,
     "Controller button for the PS2's Triangle: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_triangle", "S", NULL,
     "Keyboard key for the PS2's Triangle (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "l1", "LB", NULL,
     "Controller button for the PS2's L1: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_l1", "Q", NULL,
     "Keyboard key for the PS2's L1 (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "r1", "RB", NULL,
     "Controller button for the PS2's R1: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_r1", "W", NULL,
     "Keyboard key for the PS2's R1 (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "l2", "LT", NULL,
     "Controller button for the PS2's L2: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_l2", "1", NULL,
     "Keyboard key for the PS2's L2 (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "r2", "RT", NULL,
     "Controller button for the PS2's R2: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_r2", "2", NULL,
     "Keyboard key for the PS2's R2 (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "start", "Start", NULL,
     "Controller button for the PS2's Start: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_start", "Enter", NULL,
     "Keyboard key for the PS2's Start (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "select", "Back", NULL,
     "Controller button for the PS2's Select: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_select", "Backspace", NULL,
     "Keyboard key for the PS2's Select (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "up", "Up", NULL,
     "Controller button for the PS2's D-pad up: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_up", "Up", NULL,
     "Keyboard key for the PS2's D-pad up (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "down", "Down", NULL,
     "Controller button for the PS2's D-pad down: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_down", "Down", NULL,
     "Keyboard key for the PS2's D-pad down (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "left", "Left", NULL,
     "Controller button for the PS2's D-pad left: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_left", "Left", NULL,
     "Keyboard key for the PS2's D-pad left (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "right", "Right", NULL,
     "Controller button for the PS2's D-pad right: A B X Y LB RB LT RT Back Start Up Down Left Right LS RS, or empty for none. The settings menu (F1) sets these."},
    {"Controls", "key_right", "Right", NULL,
     "Keyboard key for the PS2's D-pad right (a letter, digit, F1-F12 or a name such as Enter, Space, Up, Backspace, Shift; empty: none)."},
    {"Controls", "fast_forward", "LS", NULL,
     "Controller button that turns fast forward on/off (LS = clicking the left stick; any name above, or empty for none)."},
    {"Controls", "key_fast_forward", "Tab", NULL,
     "Keyboard key that turns fast forward on/off (empty: none)."},
    {"Controls", "fast_forward_mode", "toggle", NULL,
     "How the fast forward button works: toggle (a press turns it on, the next turns it off) or "
     "hold (on only while the button or key is held)."},
    {"Controls", "vibration", "true", NULL,
     "Controller vibration where the game vibrates the DualShock 2 (true/false)."},
    {"Controls", "fps_counter", "", NULL,
     "Controller button that cycles the performance overlay: off, FPS, detailed ([Video] show_fps; any name above, or empty for none)."},
    {"Controls", "key_fps_counter", "F3", NULL,
     "Keyboard key that cycles the performance overlay: off, FPS, detailed ([Video] show_fps; empty: none)."},
};
#define NOPT (int)(sizeof k_options / sizeof k_options[0])

static char *g_value[NOPT];          /* from the file, or NULL */
static char g_path[MAX_PATH];

static void trim(char *s) {
    char *b = s;
    while (*b && isspace((unsigned char)*b)) b++;
    memmove(s, b, strlen(b) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') { s[n - 1] = 0; memmove(s, s + 1, n - 1); }
}

static int find(const char *section, const char *key) {
    for (int k = 0; k < NOPT; k++)
        if (!_stricmp(k_options[k].section, section) && !_stricmp(k_options[k].key, key)) return k;
    return -1;
}

static void write_option(FILE *f, const Option *o) {
    fprintf(f, "; %s\n; default: %s\n%s = %s\n\n", o->help, o->def[0] ? o->def : "(empty)", o->key, o->def);
}

void config_set(const char *section, const char *key, const char *value);
static void write_defaults(void) {
    FILE *f = fopen(g_path, "w");
    if (!f) { ep_log("config", "cannot write %s", g_path); return; }
    fprintf(f, "; " GAME_PORT_NAME " settings: the settings menu (F1) changes them, or edit this file with the game closed.\n"
               "; Delete this file to get the defaults back (it is recreated at the next start).\n\n");
    const char *section = "";
    for (int k = 0; k < NOPT; k++) {
        if (strcmp(section, k_options[k].section)) {
            section = k_options[k].section;
            fprintf(f, "[%s]\n", section);
        }
        write_option(f, &k_options[k]);
    }
    fclose(f);
    ep_log("config", "wrote %s with the default settings", g_path);
    /* a new player: ask once (overlay_first_start). Files of older versions get the default, true */
    config_set("General", "first_start_asked", "false");
}

/* Write `text` (one or more lines) for [section] key into game.ini: lines setting
 * the key are replaced in every [section] of that name (an older version could
 * leave the same section twice: a later "key = false" undid the settings menu's
 * "key = true", owner 2026-12-07); a missing key goes in at the end of the
 * section's first occurrence, before its blank lines; a missing section is added
 * at the end. Comments and other lines stay as they are. */
static void file_put(const char *section, const char *key, const char *text, int replace) {
    FILE *f = fopen(g_path, "r");
    char **lines = NULL;
    int nl = 0, capl = 0;
    char line[1200];
    while (f && fgets(line, sizeof line, f)) {
        if (nl == capl) { capl = capl ? capl * 2 : 256; lines = (char **)realloc(lines, capl * sizeof *lines); }
        size_t l = strlen(line);
        if (l == 0 || line[l - 1] != '\n') { line[l] = '\n'; line[l + 1] = 0; }
        lines[nl++] = _strdup(line);
    }
    if (f) fclose(f);
    /* where the section is, and where the key is */
    int in_sec = 0, found = 0, sec_first = -1, insert_at = -1;
    char *keep = (char *)calloc(nl + 1, 1);       /* 0: drop (replaced) */
    for (int i = 0; i < nl; i++) {
        char t[1200];
        snprintf(t, sizeof t, "%s", lines[i]);
        trim(t);
        keep[i] = 1;
        if (t[0] == '[') {
            if (in_sec && insert_at < 0) insert_at = i;
            char *end = strchr(t, ']');
            if (end) *end = 0;
            char *nm = t + 1;
            trim(nm);
            in_sec = !_stricmp(nm, section);
            if (in_sec && sec_first < 0) sec_first = i;
        } else if (in_sec && t[0] && t[0] != ';' && t[0] != '#') {
            char *eq = strchr(t, '=');
            if (eq) {
                *eq = 0;
                trim(t);
                if (!_stricmp(t, key)) {
                    if (replace && !found) lines[i][0] = 0, keep[i] = 2;     /* the new text goes here */
                    else if (replace) keep[i] = 0;                            /* a duplicate: dropped */
                    found = 1;
                }
            }
        }
    }
    if (in_sec && insert_at < 0) insert_at = nl;
    if (found && !replace) goto out;                  /* already there */
    if (!found && insert_at >= 0)                     /* before the section's trailing blank lines */
        while (insert_at - 1 > sec_first) {
            char t[1200];
            snprintf(t, sizeof t, "%s", lines[insert_at - 1]);
            trim(t);
            if (t[0]) break;
            insert_at--;
        }
    FILE *w = fopen(g_path, "w");
    if (!w) { ep_log("config", "cannot write %s", g_path); goto out; }
    for (int i = 0; i <= nl; i++) {
        if (!found && i == insert_at) fputs(text, w);
        if (i == nl) break;
        if (keep[i] == 2) fputs(text, w);
        else if (keep[i]) fputs(lines[i], w);
    }
    if (!found && insert_at < 0) fprintf(w, "\n[%s]\n%s", section, text);
    fclose(w);
out:
    for (int i = 0; i < nl; i++) free(lines[i]);
    free(lines);
    free(keep);
}

/* options the file does not have yet (added by a newer version): into their section */
static void append_missing(void) {
    for (int k = 0; k < NOPT; k++) {
        if (g_value[k]) continue;
        const Option *o = &k_options[k];
        char text[1600];
        snprintf(text, sizeof text, "\n; %s\n; default: %s\n%s = %s\n", o->help, o->def[0] ? o->def : "(empty)",
                 o->key, o->def);
        file_put(o->section, o->key, text, 0);
        ep_log("config", "added %s.%s = %s to %s", o->section, o->key, o->def, g_path);
    }
}

void config_init(void) {
    DWORD n = GetModuleFileNameA(NULL, g_path, sizeof g_path);
    char *slash = n ? strrchr(g_path, '\\') : NULL;
    if (slash) strcpy(slash + 1, "game.ini"); else strcpy(g_path, "game.ini");
    /* the file was called eternal-poison.ini before 2026-12-01: take it over */
    if (GetFileAttributesA(g_path) == INVALID_FILE_ATTRIBUTES) {
        char old[MAX_PATH];
        snprintf(old, sizeof old, "%s", g_path);
        char *s2 = strrchr(old, '\\');
        if (s2) strcpy(s2 + 1, "eternal-poison.ini"); else strcpy(old, "eternal-poison.ini");
        if (MoveFileA(old, g_path)) ep_log("config", "renamed eternal-poison.ini to game.ini");
    }
    FILE *f = fopen(g_path, "r");
    if (!f) { write_defaults(); return; }
    char line[1200], section[64] = "";
    int lineno = 0;
    while (fgets(line, sizeof line, f)) {
        lineno++;
        trim(line);
        if (!line[0] || line[0] == ';' || line[0] == '#') continue;
        if (line[0] == '[') {
            char *end = strchr(line, ']');
            if (end) { *end = 0; snprintf(section, sizeof section, "%s", line + 1); trim(section); }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) { ep_log("config", "%s line %d ignored: %s", g_path, lineno, line); continue; }
        *eq = 0;
        char *key = line, *val = eq + 1;
        trim(key); trim(val);
        int k = find(section, key);
        /* settings that were removed: ignored without a log line */
        static const char *const removed[] = {"Video", "dialog_text_fix", "Video", "aspect", "Video", "shader_area",
                                              "Video", "text_font", "General", "fast_menu_transitions",
                                              "General", "fast_memory_card"};
        int gone = 0;
        for (size_t r = 0; r < sizeof removed / sizeof removed[0]; r += 2)
            if (!_stricmp(section, removed[r]) && !_stricmp(key, removed[r + 1])) gone = 1;
        if (k < 0 && gone) continue;
        if (k < 0) { ep_log("config", "%s line %d: unknown setting [%s] %s", g_path, lineno, section, key); continue; }
        free(g_value[k]);
        g_value[k] = _strdup(val);
    }
    fclose(f);
    /* [Audio] volume was a percentage of the gain until 2026-12-09, now 0-10 in 3 dB
     * steps (audio.c audio_level_gain): convert to the step of about the same loudness */
    int kv = find("Audio", "volume");
    if (kv >= 0 && g_value[kv]) {
        double p = atof(g_value[kv]);
        if (p > 10 && p <= 100) {
            int level = (int)floor(10 + 20 * log10(p / 100) / 3 + 0.5);
            if (level < 1) level = 1;
            char v[8];
            snprintf(v, sizeof v, "%d", level);
            ep_log("config", "[Audio] volume %s (percent) -> %s (0-10 scale)", g_value[kv], v);
            config_set("Audio", "volume", v);
        }
    }
    /* [Video] button_prompts was true / false until 2026-12-15, now auto / original /
     * nintendo / playstation / xbox: true (the Xbox pictures) -> xbox; false was the
     * default -> auto (the new one) */
    int kp = find("Video", "button_prompts");
    if (kp >= 0 && g_value[kp] && (!_stricmp(g_value[kp], "true") || !_stricmp(g_value[kp], "false"))) {
        const char *v = !_stricmp(g_value[kp], "true") ? "xbox" : "auto";
        ep_log("config", "[Video] button_prompts %s -> %s", g_value[kp], v);
        config_set("Video", "button_prompts", v);
    }
    append_missing();
}

/* the value: environment override, else the file, else the default */
const char *config_str(const char *section, const char *key) {
    int k = find(section, key);
    if (k < 0) { ep_log("config", "no setting [%s] %s", section, key); return ""; }
    if (k_options[k].env && getenv(k_options[k].env)) return getenv(k_options[k].env);
    return g_value[k] ? g_value[k] : k_options[k].def;
}

static const char *def_of(const char *section, const char *key) {
    int k = find(section, key);
    return k < 0 ? "" : k_options[k].def;
}

static int parse_bool(const char *s, int *out) {
    static const char *yes[] = {"true", "1", "yes", "on"}, *no[] = {"false", "0", "no", "off"};
    for (int k = 0; k < 4; k++) {
        if (!_stricmp(s, yes[k])) { *out = 1; return 1; }
        if (!_stricmp(s, no[k])) { *out = 0; return 1; }
    }
    return 0;
}

int config_bool(const char *section, const char *key) {
    int v = 0;
    const char *s = config_str(section, key);
    if (parse_bool(s, &v)) return v;
    ep_log("config", "[%s] %s = \"%s\" is not true/false, using %s", section, key, s, def_of(section, key));
    parse_bool(def_of(section, key), &v);
    return v;
}

double config_num(const char *section, const char *key, double lo, double hi) {
    const char *s = config_str(section, key);
    char *end;
    double v = strtod(s, &end);
    if (end == s || *end || v < lo || v > hi) {
        ep_log("config", "[%s] %s = \"%s\" is not a number from %g to %g, using %s", section, key, s, lo, hi,
               def_of(section, key));
        v = atof(def_of(section, key));
    }
    return v;
}

/* ---- for the settings menu (overlay.cpp) ---------------------------------- */
int config_count(void) { return NOPT; }

void config_info(int k, const char **section, const char **key, const char **def, const char **help) {
    *section = k_options[k].section; *key = k_options[k].key; *def = k_options[k].def; *help = k_options[k].help;
}

/* change a setting and write it into game.ini in place (comments and the
 * other lines stay as they are; a missing key is added under its section) */
static volatile int g_generation;
int config_generation(void) { return g_generation; }

void config_set(const char *section, const char *key, const char *value) {
    int k = find(section, key);
    if (k < 0) return;
    g_generation++;
    free(g_value[k]);
    g_value[k] = _strdup(value);
    char newline[1300];
    snprintf(newline, sizeof newline, "%s = %s\n", k_options[k].key, value);
    file_put(k_options[k].section, k_options[k].key, newline, 1);
    ep_log("config", "[%s] %s = %s (settings menu)", section, key, value);
}
