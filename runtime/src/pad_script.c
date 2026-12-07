/* Pad scripts and input recording (see pad_script.h, docs/INPUT_RECORDING.md).
 * Self-contained: needs ep_log / ep_log_hook, a clock (pad_script_clock) and a
 * renderer that takes a screenshot when g_shot_request is set. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "pad_script.h"

/* ---- pad scripts (EP_PAD_SCRIPT) and recordings (F9) ---------------------------
 * A script is steps separated by commas; each presses a button:
 *   "34:start"            at 34 s of game time
 *   "+2.5:cross"          2.5 s after the previous step's press
 *   "@bgm038+2:cross"     2 s after the first log line containing "bgm038"
 *                         that appears once the previous step is done
 *   "+1:down/0.85"        held for 0.85 s (default 0.2); presses may overlap
 *   "+1:shot"             a screenshot (shot_N.png) instead of a button
 *   "+3:exit"             end the program (pad_script_on_exit runs first)
 *   "+1:ram"              save EE RAM (ram_step_N.bin; the port's gfx.c does it)
 *   "+0:gsdump"           a GS dump of the next frames (gsdump_N.gs, PCSX2 format; the port
 *                         writes it, EP_GS_DUMP_FRAMES vsyncs, default 4)
 *   "+1:menu"             the settings menu tour (the port's overlay: each page as
 *                         present_shot_10N.png, then a remap check, then closed)
 *   "+0:ff"               fast forward on/off (pad_script_on_ff; e.g. run a replay at 8x
 *                         with EP_FAST_FORWARD=8 and drop to normal speed where it matters)
 * EP_PAD_SCRIPT is the script itself or the name of a file holding it
 * (line breaks are ignored).
 *
 * F9 in the window starts / stops recording the player's input into
 * recording_N.txt in that format: each press relative to the previous one, or
 * to the newest anchor event since then (any log line naming a file in quotes:
 * music, file loads, memory card files; and "title reached"), so loading-time
 * differences do not break the replay. F12 during a
 * recording adds a "shot" step. Steps are written as soon as the buttons are
 * released, so closing the window keeps everything recorded so far. */
typedef struct ScriptStep { int kind; double t, hold; int ps2; char pat[64]; } ScriptStep;  /* kind: 0 at, 1 after, 2 event */
static ScriptStep *g_script;
static int g_nscript;
static volatile int g_script_cur;
static volatile double g_script_match = -1;
static volatile double g_cur_since = -1;    /* game time the current step became current */
volatile int g_shot_request;      /* gfx.c takes a screenshot */
volatile int g_ram_request;       /* gfx.c saves EE RAM (ram_step_N.bin) */
volatile int g_gsdump_request;    /* gfx.c writes a GS dump (gsdump_N.gs) */
volatile int g_menu_request;     /* gfx.c: the settings menu tour (overlay_tour_start) */
volatile int g_record_shot;       /* gfx.c: F12 was pressed (a "shot" step when recording) */

static SRWLOCK g_anchor_lock = SRWLOCK_INIT;
static char g_anchor[64];         /* newest anchor event (recording) */
static double g_anchor_t = -1;
#define RECENT 64                 /* recent log lines: a replay may see an event a little early */
static struct { double t; char text[192]; } g_recent[RECENT];
static int g_recent_n;
static double g_used_t = -1;      /* the event the previous step was anchored on */

/* Events (anchors) are log lines naming a file in quotes ('load "/status/sys030.tm2"',
 * 'BGM "/sound/BGM/bgm096.ag"', 'open "BASLUS-21779/BASLUS-21779-09"'): the
 * anchor is the file name plus the closing quote ('sys030.tm2"'), so that
 * "BASLUS-21779" does not also match "BASLUS-21779-09". Plus "title reached". */
static int event_name(const char *chan, const char *line, char *out, size_t cap) {
    if (!strcmp(chan, "boot") && strstr(line, "title reached")) {
        snprintf(out, cap, "title reached");
        return 1;
    }
    const char *a = strchr(line, '"');
    const char *b = a ? strchr(a + 1, '"') : NULL;
    if (!b) return 0;
    const char *n = b;
    while (n > a + 1 && n[-1] != '/') n--;
    size_t len = (size_t)(b - n);
    if (!len || len + 2 > cap) return 0;
    for (const char *p = n; p < b; p++)
        if (*p == '+' || *p == ':' || *p == ',' || *p == '@' || *p == ' ') return 0;   /* script syntax */
    memcpy(out, n, len);
    out[len] = '"';
    out[len + 1] = 0;
    return 1;
}

static void pad_log_hook(const char *chan, const char *line) {
    if (!strcmp(chan, "pad")) return;
    double now = pad_script_clock();
    char name[64];
    int ev = event_name(chan, line, name, sizeof name);
    AcquireSRWLockExclusive(&g_anchor_lock);
    snprintf(g_recent[g_recent_n % RECENT].text, sizeof g_recent[0].text, "%s", line);
    g_recent[g_recent_n % RECENT].t = now;
    g_recent_n++;
    int k = g_script_cur;
    if (k < g_nscript && g_script[k].kind == 2 && g_script_match < 0 && now > g_used_t && strstr(line, g_script[k].pat))
        g_script_match = now;
    if (ev) {                                   /* for recordings */
        snprintf(g_anchor, sizeof g_anchor, "%s", name);
        g_anchor_t = now;
    }
    ReleaseSRWLockExclusive(&g_anchor_lock);
}

/* a step anchored on an event became current: the event may already have
 * happened, up to 1 s before the previous step (a replay is never timed
 * exactly like the recording) */
static void look_back(int cur, double prev_press) {
    if (cur >= g_nscript || g_script[cur].kind != 2) return;
    AcquireSRWLockExclusive(&g_anchor_lock);
    int n = g_recent_n < RECENT ? g_recent_n : RECENT;
    for (int i = g_recent_n - n; i < g_recent_n && g_script_match < 0; i++) {
        double t = g_recent[i % RECENT].t;
        if (t >= prev_press - 1.0 && t > g_used_t && strstr(g_recent[i % RECENT].text, g_script[cur].pat))
            g_script_match = t;
    }
    ReleaseSRWLockExclusive(&g_anchor_lock);
}

static const struct { const char *n; int b; } k_names[] = {
    {"start", B_START}, {"select", B_SELECT}, {"cross", B_CROSS}, {"circle", B_CIRCLE},
    {"square", B_SQUARE}, {"triangle", B_TRIANGLE}, {"up", B_UP}, {"down", B_DOWN},
    {"left", B_LEFT}, {"right", B_RIGHT}, {"l1", B_L1}, {"r1", B_R1}, {"l2", B_L2}, {"r2", B_R2},
    {"l3", B_L3}, {"r3", B_R3},
    {"shot", 100}, {"exit", 101}, {"ram", 102}, {"ff", 103}, {"gsdump", 104}, {"menu", 105}};

static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static const char *button_name(int b) {
    for (size_t k = 0; k < sizeof k_names / sizeof k_names[0]; k++)
        if (k_names[k].b == b) return k_names[k].n;
    return "?";
}

static void script_parse(void) {
    const char *env = getenv("EP_PAD_SCRIPT");
    if (!env || !*env) return;
    char *text = NULL;
    FILE *f = fopen(env, "rb");
    if (f) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        text = (char *)calloc(1, (size_t)size + 1);
        if (fread(text, 1, (size_t)size, f) != (size_t)size) text[0] = 0;
        fclose(f);
    } else {
        text = _strdup(env);
    }
    /* drop line breaks (recordings are one step per line); spaces only at a
     * step's start (anchors such as "title reached" contain one) */
    char *w = text;
    for (char *r = text; *r; r++)
        if (*r != '\t' && *r != '\r' && *r != '\n') *w++ = *r;
    *w = 0;
    int cap = 1;
    for (char *p = text; *p; p++) cap += *p == ',';
    g_script = (ScriptStep *)calloc((size_t)cap, sizeof *g_script);
    const char *sc = text;
    while (*sc && g_nscript < cap) {
        while (*sc == ' ') sc++;
        ScriptStep *st = &g_script[g_nscript];
        memset(st, 0, sizeof *st);
        if (*sc == '@') {
            sc++;
            int n = 0;
            while (*sc && *sc != '+' && *sc != ':' && n < 63) st->pat[n++] = *sc++;
            st->pat[n] = 0;
            st->kind = 2;
            if (*sc == '+') sc++;
        } else if (*sc == '+') {
            sc++;
            st->kind = 1;
        }
        st->t = strtod(sc, (char **)&sc);
        if (*sc != ':') break;
        sc++;
        st->ps2 = -1;
        for (size_t k = 0; k < sizeof k_names / sizeof k_names[0]; k++) {
            size_t n = strlen(k_names[k].n);
            if (!strncmp(sc, k_names[k].n, n)) { st->ps2 = k_names[k].b; sc += n; break; }
        }
        st->hold = 0.2;
        if (*sc == '/') { sc++; st->hold = strtod(sc, (char **)&sc); }
        if (st->ps2 >= 0) g_nscript++;
        while (*sc && *sc != ',') sc++;
        if (*sc == ',') sc++;
    }
    free(text);
    ep_log("pad", "script: %d steps", g_nscript);
}

/* the script's buttons for this frame */
/* watchdog: seconds (on the script's clock: game frames) the current step has
 * waited for its event (an anchored step whose event has not come), else -1 */
extern double (*pad_script_clock)(void);
double pad_script_waiting(char *anchor, size_t n) {
    int cur = g_script_cur;
    if (!g_script || cur >= g_nscript || g_cur_since < 0) return -1;
    if (g_script[cur].kind != 2 || g_script_match >= 0) return -1;
    snprintf(anchor, n, "%s", g_script[cur].pat);
    return pad_script_clock() - g_cur_since;
}

uint16_t pad_script_buttons(double now) {
    static double prev_press, until[16];
    static int cur;
    if (g_cur_since < 0) g_cur_since = now;
    while (cur < g_nscript) {
        ScriptStep *st = &g_script[cur];
        double due = -1;
        if (st->kind == 0) due = st->t;
        else if (st->kind == 1) due = prev_press + st->t;
        else if (g_script_match >= 0) due = g_script_match + st->t;
        if (due < 0 || now < due) break;
        if (st->ps2 == 100) {
            ep_log("pad", "script step %d: screenshot at %.1f s", cur + 1, now);
            g_shot_request = 1;
        } else if (st->ps2 == 105) {
            ep_log("pad", "script step %d: settings menu tour at %.1f s", cur + 1, now);
            g_menu_request = 1;
        } else if (st->ps2 == 104) {
            ep_log("pad", "script step %d: GS dump at %.1f s", cur + 1, now);
            g_gsdump_request = 1;
        } else if (st->ps2 == 103) {
            ep_log("pad", "script step %d: fast forward on/off at %.1f s", cur + 1, now);
            if (pad_script_on_ff) pad_script_on_ff();
        } else if (st->ps2 == 102) {
            ep_log("pad", "script step %d: RAM dump at %.1f s", cur + 1, now);
            g_ram_request = 1;
        } else if (st->ps2 == 101) {
            ep_log("pad", "script step %d: exit at %.1f s", cur + 1, now);
            if (pad_script_on_exit) pad_script_on_exit();
            exit(0);
        } else {
            ep_log("pad", "script step %d presses %s at %.1f s", cur + 1, button_name(st->ps2), now);
            until[st->ps2] = now + st->hold;
        }
        prev_press = now;
        AcquireSRWLockExclusive(&g_anchor_lock);
        if (st->kind == 2) g_used_t = g_script_match;
        g_script_match = -1;
        cur++;
        g_script_cur = cur;
        g_cur_since = now;
        ReleaseSRWLockExclusive(&g_anchor_lock);
        look_back(cur, now);
    }
    uint16_t b = 0;
    for (int k = 0; k < 16; k++)
        if (now < until[k]) b |= (uint16_t)(1u << k);
    return b;
}

/* F9: record the player's buttons (see above) */
void pad_record(uint16_t human, double now, int focused) {
    static FILE *f;
    static int down, n_file;
    static uint16_t last;
    static double prev_press = -1, anchor_used = -1;
    static double press_t[16];
    static char prefix[16][80];       /* how each pending press is anchored */
    static int order[64], norder;     /* pending presses in press order */
    int f9 = focused && key(VK_F9);
    if (f9 && !down) {
        if (!f) {
            char name[64];
            for (;; n_file++) {
                snprintf(name, sizeof name, "recording_%d.txt", n_file);
                FILE *t = fopen(name, "rb");
                if (!t) break;
                fclose(t);
            }
            f = fopen(name, "w");
            if (f) {
                ep_log("pad", "recording input into %s (F9 stops)", name);
                last = human;          /* buttons already down are not recorded */
                prev_press = -1;
                anchor_used = -1;
                norder = 0;
            }
        } else {
            fclose(f);
            f = NULL;
            ep_log("pad", "recording stopped");
        }
    }
    down = f9;
    if (!f) { g_record_shot = 0; return; }
    /* where a press now would be anchored */
    char anchor[64];
    AcquireSRWLockShared(&g_anchor_lock);
    snprintf(anchor, sizeof anchor, "%s", g_anchor);
    double at = g_anchor_t;
    ReleaseSRWLockShared(&g_anchor_lock);
    char pre[80];
    int fresh = at >= 0 && at > prev_press && at != anchor_used;
    /* the first step: anchor on the newest event, else game time */
    if (fresh) snprintf(pre, sizeof pre, "@%s+%.2f", anchor, now - at);
    else if (prev_press >= 0) snprintf(pre, sizeof pre, "+%.2f", now - prev_press);
    else snprintf(pre, sizeof pre, "%.2f", now);
    int pressed_any = 0;
    for (int k = 0; k < 16; k++) {
        uint16_t m = (uint16_t)(1u << k);
        if ((human & m) && !(last & m) && norder < 64) {
            press_t[k] = now;
            if (!pressed_any) snprintf(prefix[k], sizeof prefix[k], "%s", pre);
            else snprintf(prefix[k], sizeof prefix[k], "+0");      /* same frame as the previous one */
            order[norder++] = k;
            pressed_any = 1;
        }
    }
    if (pressed_any) {
        if (fresh) anchor_used = at;
        prev_press = now;
    }
    if (g_record_shot) {               /* F12 (gfx.c) during a recording: a screenshot step */
        g_record_shot = 0;
        fprintf(f, "%s:shot,\n", pre);
        if (fresh) anchor_used = at;
        prev_press = now;
        fflush(f);
    }
    /* write the presses whose button is up again, in press order */
    while (norder > 0 && !(human & (1u << order[0]))) {
        int k = order[0];
        fprintf(f, "%s:%s/%.2f,\n", prefix[k], button_name(k), now - press_t[k]);
        fflush(f);
        memmove(order, order + 1, (size_t)--norder * sizeof order[0]);
    }
    last = human;
}

void (*pad_script_on_exit)(void);
void (*pad_script_on_ff)(void);
double (*pad_script_clock)(void) = host_seconds;

void pad_script_init(void) {
    script_parse();
    ep_log_hook = pad_log_hook;
}
