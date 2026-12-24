/* Pad scripts and input recording (see pad_script.h, docs/INPUT_RECORDING.md).
 * Self-contained: needs ep_log / ep_log_hook, a clock (pad_script_clock) and a
 * renderer that takes a screenshot when g_shot_request is set. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "pad_script.h"
/* real seconds since the process started (log times are game time) */
static double real_since_start(void) {
    FILETIME c, e, k, u, now;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return 0;
    GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER a, b;
    a.LowPart = c.dwLowDateTime; a.HighPart = c.dwHighDateTime;
    b.LowPart = now.dwLowDateTime; b.HighPart = now.dwHighDateTime;
    return (double)(b.QuadPart - a.QuadPart) / 1e7;
}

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
 *   "+0:toggle"           the port's test switch (pad_script_on_toggle; Eternal Poison:
 *                         widescreen on/off, for 4:3 / 16:9 shots of the same moment)
 *   "+0:ff"               fast forward on/off (pad_script_on_ff; e.g. run a replay at 8x
 *                         with EP_FAST_FORWARD=8 and drop to normal speed where it matters)
 *   "+0:poke=4dfde8;1f"   write one byte of game RAM: address and value in hex (pad_script_on_poke;
 *                         for tests that need a flag or unlock the saves do not have)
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
typedef struct ScriptStep { int kind; double t, hold; int ps2; char pat[64]; uint8_t sx, sy; uint32_t addr; uint8_t val; } ScriptStep;  /* kind: 0 at, 1 after, 2 event */
static ScriptStep *g_script;
static int g_nscript;
static volatile int g_script_cur;
static volatile double g_script_match = -1;
static volatile double g_cur_since = -1;    /* game time the current step became current */
volatile int g_shot_request;      /* gfx.c takes a screenshot */
volatile int g_ram_request;       /* gfx.c saves EE RAM (ram_step_N.bin) */
volatile int g_gsdump_request;    /* gfx.c writes a GS dump (gsdump_N.gs) */
volatile int g_menu_request;     /* gfx.c: the settings menu tour (overlay_tour_start) */
volatile int g_playershot_request;   /* gfx.c: what F12 does (player_screenshot) */
volatile int g_away_request;     /* gfx.c: act as if another window had the focus for this many 1/10 s */
volatile int g_crash_request;    /* gfx.c: crash on purpose (tests the crash dump and message) */
volatile int g_record_shot;       /* gfx.c: F12 was pressed (a "shot" step when recording) */

static SRWLOCK g_anchor_lock = SRWLOCK_INIT;
static char g_anchor[64];         /* newest anchor event (recording) */
static double g_anchor_t = -1;
#define RECENT 1024               /* recent log lines: a replay may see an event a little early;
                                   * the recorder finds an anchor's first line among them */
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

/* the recorder: the time of the log line a replay will anchor a step on, by the
 * replay's own rule (look_back, pad_log_hook): the earliest line containing the
 * anchor from 1 s before the previous step, after the line the previous anchored
 * step used. The same file can be named by several lines between two presses (a
 * voice file: its load, then two clips); timing a step from the newest one sent
 * the replay's press a second early (2026-12-10). -1: none. */
static double anchor_first(const char *pat, double prev_press, double used) {
    double best = -1;
    AcquireSRWLockShared(&g_anchor_lock);
    int n = g_recent_n < RECENT ? g_recent_n : RECENT;
    for (int i = g_recent_n - n; i < g_recent_n; i++) {
        double t = g_recent[i % RECENT].t;
        if (t >= prev_press - 1.0 && t > used && strstr(g_recent[i % RECENT].text, pat)) { best = t; break; }
    }
    ReleaseSRWLockShared(&g_anchor_lock);
    return best;
}

static const struct { const char *n; int b; } k_names[] = {
    {"start", B_START}, {"select", B_SELECT}, {"cross", B_CROSS}, {"circle", B_CIRCLE},
    {"square", B_SQUARE}, {"triangle", B_TRIANGLE}, {"up", B_UP}, {"down", B_DOWN},
    {"left", B_LEFT}, {"right", B_RIGHT}, {"l1", B_L1}, {"r1", B_R1}, {"l2", B_L2}, {"r2", B_R2},
    {"l3", B_L3}, {"r3", B_R3},
    {"lup", S_LUP}, {"ldown", S_LDOWN}, {"lleft", S_LLEFT}, {"lright", S_LRIGHT},
    {"rup", S_RUP}, {"rdown", S_RDOWN}, {"rleft", S_RLEFT}, {"rright", S_RRIGHT},
    {"shot", 100}, {"exit", 101}, {"ram", 102}, {"ff", 103}, {"gsdump", 104}, {"menu", 105}, {"toggle", 106},
    {"lstick=", 107}, {"rstick=", 108}, {"playershot", 109}, {"away", 110}, {"crash", 111}, {"poke=", 112}};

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
    /* drop header lines (# to the end of the line: settings, notes) */
    {
        char *w2 = text;
        for (char *r = text; *r;) {
            if (*r == '#') { while (*r && *r != '\n') r++; continue; }
            *w2++ = *r++;
        }
        *w2 = 0;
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
        if (st->ps2 == 107 || st->ps2 == 108) {   /* lstick=x,y: the stick's position from now on */
            st->sx = (uint8_t)strtol(sc, (char **)&sc, 10);
            if (*sc == ';') sc++;
            st->sy = (uint8_t)strtol(sc, (char **)&sc, 10);
        }
        if (st->ps2 == 112) {                     /* poke=addr;value (hex): one byte of game RAM */
            st->addr = (uint32_t)strtoul(sc, (char **)&sc, 16);
            if (*sc == ';') sc++;
            st->val = (uint8_t)strtoul(sc, (char **)&sc, 16);
        }
        if (*sc == '/') { sc++; st->hold = strtod(sc, (char **)&sc); }
        if (st->ps2 >= 0) g_nscript++;
        while (*sc && *sc != ',') sc++;
        if (*sc == ',') sc++;
    }
    /* a step that cannot be read stopped the parse: say so, or the run would wait forever
     * with fewer steps (the watchdog only times steps; a broken script with 0 steps
     * played the title movie in a loop, 2026-12-11) */
    while (*sc == ' ') sc++;
    if (*sc) { ep_log("FATAL", "pad script: cannot read step %d: \"%.60s\"", g_nscript + 1, sc); exit(1); }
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

static uint8_t g_sticks[4] = {128, 128, 128, 128};
static int g_sticks_set;
int pad_script_sticks(uint8_t sticks[4]) {
    if (!g_sticks_set) return 0;
    memcpy(sticks, g_sticks, 4);
    return 1;
}

uint32_t pad_script_buttons(double now) {
    static double prev_press, until[PAD_INPUTS];
    static int cur;
    if (g_cur_since < 0) g_cur_since = now;
    while (cur < g_nscript) {
        ScriptStep *st = &g_script[cur];
        double due = -1;
        if (st->kind == 0) due = st->t;
        else if (st->kind == 1) due = prev_press + st->t;
        else if (g_script_match >= 0) due = g_script_match + st->t;
        /* half a frame early is on time: recorded times are rounded (1 ms), frames are 16.7 ms */
        if (due < 0 || now < due - 0.008) break;
        if (st->ps2 == 100) {
            ep_log("pad", "script step %d: screenshot at %.1f s", cur + 1, now);
            g_shot_request = 1;
        } else if (st->ps2 == 105) {
            ep_log("pad", "script step %d: settings menu tour at %.1f s", cur + 1, now);
            g_menu_request = 1;
        } else if (st->ps2 == 109) {
            ep_log("pad", "script step %d: player screenshot (F12) at %.1f s", cur + 1, now);
            g_playershot_request = 1;
        } else if (st->ps2 == 110) {
            /* "away/3": as if another window were in front for 3 s (the hold time) */
            ep_log("pad", "script step %d: away for %.1f s at %.1f s", cur + 1, st->hold, now);
            g_away_request = (int)(st->hold * 10 + 0.5);
        } else if (st->ps2 == 111) {
            ep_log("pad", "script step %d: crash on purpose at %.1f s", cur + 1, now);
            g_crash_request = 1;
        } else if (st->ps2 == 112) {
            ep_log("pad", "script step %d: poke %08x = %02x at %.1f s", cur + 1, st->addr, st->val, now);
            if (pad_script_on_poke) pad_script_on_poke(st->addr, st->val);
        } else if (st->ps2 == 104) {
            ep_log("pad", "script step %d: GS dump at %.1f s", cur + 1, now);
            g_gsdump_request = 1;
        } else if (st->ps2 == 107 || st->ps2 == 108) {
            int r = st->ps2 == 108;
            g_sticks[r * 2] = st->sx; g_sticks[r * 2 + 1] = st->sy;
            g_sticks_set = 1;
        } else if (st->ps2 == 106) {
            ep_log("pad", "script step %d: toggle at %.1f s", cur + 1, now);
            if (pad_script_on_toggle) pad_script_on_toggle();
        } else if (st->ps2 == 103) {
            ep_log("pad", "script step %d: fast forward on/off at %.1f s (real time %.1f s since start)", cur + 1, now, real_since_start());
            if (pad_script_on_ff) pad_script_on_ff();
        } else if (st->ps2 == 102) {
            ep_log("pad", "script step %d: RAM dump at %.1f s", cur + 1, now);
            g_ram_request = 1;
        } else if (st->ps2 == 101) {
            ep_log("pad", "script step %d: exit at %.1f s (real time %.1f s since start)", cur + 1, now, real_since_start());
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
    /* no steps left and no exit step (a recording made before the recorder wrote one): the
     * game quits 10 s after the last step (its hold) instead of idling until the runner's cap */
    double held = prev_press;
    for (int k = 0; k < PAD_INPUTS; k++) if (until[k] > held) held = until[k];   /* a long last hold plays out */
    if (g_nscript && cur >= g_nscript && now > held + 10) {
        ep_log("pad", "script ended without an exit step: exit 10 s after its last step, at %.1f s", now);
        if (pad_script_on_exit) pad_script_on_exit();
        exit(0);
    }
    uint32_t b = 0;
    for (int k = 0; k < PAD_INPUTS; k++)
        if (now < until[k] - 0.008) b |= 1u << k;
    return b;
}

/* F9: record the player's buttons, stick positions and F12 shots (see above).
 * Every step is an entry in one queue, in the order it happened, and is written
 * when it is complete and first in line: a press when its button is up again
 * (its length measured at that release), a stick position or a shot at once.
 * Each entry keeps its own data: the same button pressed again while its
 * earlier press still waits behind a longer hold is a second entry (it used to
 * overwrite the first: two identical lines, owner's keyboard recording,
 * 2026-12-07), and a shot no longer jumps ahead of presses still held. */
#define REC_QUEUE 1024
typedef struct RecEntry {
    int k;                  /* button (0..PAD_INPUTS-1), or -1: text only (stick, shot) */
    double t0, t1;          /* press and release (t1 < 0: still held) */
    char text[96];          /* the step's time prefix; for text-only entries the whole step */
} RecEntry;

/* the recording in progress (pad_record), file-scope so that its end can be written when the
 * game quits (rec_at_exit) as well as on F9 */
static RecEntry rec_q[REC_QUEUE];
static int rec_nq;
static FILE *rec_f;
static double rec_prev = -1;      /* game time of the last step written */
static double rec_last_now = -1;  /* game time of the last pad_record call */

/* The recording ends (F9, or the game quits): presses still held are released now, then an
 * exit step as long after the last step as the player stayed, so a replay ends where the
 * recording did (tools/parallel_runs.py: no idling until the time cap). */
static void rec_finish(double now) {
    if (!rec_f) return;
    for (int j = 0; j < rec_nq; j++) {
        RecEntry *e = &rec_q[j];
        if (e->k < 0) fprintf(rec_f, "%s,\n", e->text);
        else fprintf(rec_f, "%s:%s/%.3f,\n", e->text, button_name(e->k), (e->t1 >= 0 ? e->t1 : now) - e->t0);
    }
    rec_nq = 0;
    if (rec_prev >= 0) fprintf(rec_f, "+%.3f:exit,\n", now - rec_prev);
    else fprintf(rec_f, "%.3f:exit,\n", now);
    fclose(rec_f);
    rec_f = NULL;
}
static void rec_at_exit(void) {
    if (rec_f) { rec_finish(rec_last_now >= 0 ? rec_last_now : 0); ep_log("pad", "recording ended with the game"); }
}

void pad_record(uint32_t human, const uint8_t sticks[4], double now, int focused) {
    static uint8_t stick_w[4];        /* the stick positions last written */
    static int down, n_file;
    static uint32_t last;
    static double anchor_used = -1;
    static int from_start = -1;       /* EP_RECORD: record from the first call (the game opening its pad) */
    rec_last_now = now;
    int f9 = focused && key(VK_F9);
    int start_now = 0;
    if (from_start < 0) {
        const char *e = getenv("EP_RECORD");
        /* not while a script replays (2: also then, to test the recorder in scripted runs) */
        from_start = e && *e && strcmp(e, "0") && (!getenv("EP_PAD_SCRIPT") || !strcmp(e, "2"));
        start_now = from_start;
    }
    if ((f9 && !down) || start_now) {
        if (!rec_f) {
            /* in recordings\ (next to the exe, or EP_OUTPUT_DIR's folder: the working directory) */
            CreateDirectoryA("recordings", NULL);
            char name[64];
            for (;; n_file++) {
                snprintf(name, sizeof name, "recordings\\recording_%d.txt", n_file);
                FILE *t = fopen(name, "rb");
                if (!t) break;
                fclose(t);
            }
            rec_f = fopen(name, "w");
            if (rec_f) {
                static int at_exit;
                if (!at_exit) { at_exit = 1; atexit(rec_at_exit); }
                ep_log("pad", "recording input into %s%s (F9 stops)", name, start_now ? " from the start" : "");
                if (start_now) {
                    /* replays read these and start the same way (pad_script_header_int) */
                    const char *h = pad_script_record_header ? pad_script_record_header() : "";
                    fprintf(rec_f, "# from start: %s\n", h ? h : "");
                }
                /* settings that change the game's timing: a replay sets them the same way */
                if (pad_script_record_settings) fprintf(rec_f, "# settings: %s\n", pad_script_record_settings());
                fflush(rec_f);
                /* the saves it starts from, next to it: replays use them (tools/parallel_runs.py) */
                int mc_copy_saves(const char *dir);
                char sv[80];
                snprintf(sv, sizeof sv, "recordings\\recording_%d_saves", n_file);
                mc_copy_saves(sv);
                last = human;          /* buttons already down are not recorded */
                stick_w[0] = stick_w[1] = stick_w[2] = stick_w[3] = 128;
                rec_prev = -1;
                anchor_used = -1;
                rec_nq = 0;
            }
        } else {
            rec_finish(now);
            ep_log("pad", "recording stopped");
        }
    }
    down = f9;
    if (!rec_f) { g_record_shot = 0; return; }
    /* where a step now would be anchored */
    char anchor[64];
    AcquireSRWLockShared(&g_anchor_lock);
    snprintf(anchor, sizeof anchor, "%s", g_anchor);
    double at = g_anchor_t;
    ReleaseSRWLockShared(&g_anchor_lock);
    char pre[80];
    int fresh = at >= 0 && at > rec_prev && at != anchor_used;
    if (fresh) {                      /* the line the replay will match (see anchor_first) */
        double first = anchor_first(anchor, rec_prev, anchor_used);
        if (first >= 0) at = first;
    }
    /* the first step: anchor on the newest event, else game time */
    if (fresh) snprintf(pre, sizeof pre, "@%s+%.3f", anchor, now - at);
    else if (rec_prev >= 0) snprintf(pre, sizeof pre, "+%.3f", now - rec_prev);
    else snprintf(pre, sizeof pre, "%.3f", now);
    int stepped = 0;                  /* a step this frame: later ones in the frame are "+0" */
#define REC_PREFIX (stepped ? "+0" : pre)
    /* releases first: the presses still held whose button is up now */
    for (int j = 0; j < rec_nq; j++)
        if (rec_q[j].k >= 0 && rec_q[j].t1 < 0 && !(human & (1u << rec_q[j].k))) rec_q[j].t1 = now;
    /* new presses */
    for (int k = 0; k < PAD_INPUTS; k++) {
        uint32_t m = 1u << k;
        if ((human & m) && !(last & m) && rec_nq < REC_QUEUE) {
            RecEntry *e = &rec_q[rec_nq++];
            e->k = k; e->t0 = now; e->t1 = -1;
            snprintf(e->text, sizeof e->text, "%s", REC_PREFIX);
            stepped = 1;
        }
    }
    /* a stick moved: its position as a step (one per stick and frame at most; small
     * moves are skipped, except back to the centre) */
    for (int st = 0; st < 2; st++) {
        int x = sticks[st * 2], y = sticks[st * 2 + 1];
        int dx = x - stick_w[st * 2], dy = y - stick_w[st * 2 + 1];
        int centre = x == 128 && y == 128;
        if ((dx * dx + dy * dy > 64 || (centre && (dx || dy))) && rec_nq < REC_QUEUE) {
            stick_w[st * 2] = (uint8_t)x; stick_w[st * 2 + 1] = (uint8_t)y;
            RecEntry *e = &rec_q[rec_nq++];
            e->k = -1;
            snprintf(e->text, sizeof e->text, "%s:%cstick=%d;%d", REC_PREFIX, st ? 'r' : 'l', x, y);
            stepped = 1;
        }
    }
    if (g_record_shot && rec_nq < REC_QUEUE) {     /* F12 (gfx.c) during a recording: a screenshot step */
        g_record_shot = 0;
        RecEntry *e = &rec_q[rec_nq++];
        e->k = -1;
        snprintf(e->text, sizeof e->text, "%s:shot", REC_PREFIX);
        stepped = 1;
    }
#undef REC_PREFIX
    if (stepped) {
        if (fresh) anchor_used = at;
        rec_prev = now;
    }
    /* write the complete entries at the head of the queue, in order */
    int done = 0;
    while (done < rec_nq && (rec_q[done].k < 0 || rec_q[done].t1 >= 0)) {
        RecEntry *e = &rec_q[done++];
        if (e->k < 0) fprintf(rec_f, "%s,\n", e->text);
        else fprintf(rec_f, "%s:%s/%.3f,\n", e->text, button_name(e->k), e->t1 - e->t0);
    }
    if (done) {
        fflush(rec_f);
        memmove(rec_q, rec_q + done, (size_t)(rec_nq - done) * sizeof rec_q[0]);
        rec_nq -= done;
    }
    last = human;
}

const char *(*pad_script_record_header)(void);
const char *(*pad_script_record_settings)(void);
void (*pad_script_on_exit)(void);

int pad_script_header_int(const char *key, int def) {
    const char *env = getenv("EP_PAD_SCRIPT");
    FILE *f = env && *env ? fopen(env, "rb") : NULL;
    if (!f) return def;
    char line[512];
    size_t kl = strlen(key);
    while (fgets(line, sizeof line, f)) {
        if (line[0] != '#') continue;
        for (char *p = strstr(line, key); p; p = strstr(p + 1, key))
            if ((p == line || p[-1] == ' ' || p[-1] == ':' || p[-1] == ';') && p[kl] == '=') {
                fclose(f);
                return atoi(p + kl + 1);
            }
    }
    fclose(f);
    return def;
}
void (*pad_script_on_ff)(void);
void (*pad_script_on_toggle)(void);
void (*pad_script_on_poke)(uint32_t addr, uint8_t value);
double (*pad_script_clock)(void) = host_seconds;

void pad_script_init(void) {
    script_parse();
    ep_log_hook = pad_log_hook;
}
