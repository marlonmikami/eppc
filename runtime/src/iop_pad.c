/* padman (high level) for Sony's libpad 4.0, and the host's controllers.
 *
 * libpad sends every command to RPC server 0x80000100, function 1, as a
 * 128-byte buffer: word 0 the command, word 3 the result. Once a port is
 * open, padman keeps writing the controller's state into the EE "pad area"
 * (256 bytes: two copies of a 128-byte record; libpad reads the copy with the
 * larger frame counter). Record layout, as libpad reads it:
 *    +0 data[32] (what scePadRead returns)   +80 u16 modeTable[4]
 *   +88 frame   +96 length   +101 modeCurId   +102 model   +104 nrOfModes
 *  +105 modeCurOffs   +106 nrOfActuators   +107 numActComb
 *  +112 state (6 = stable)   +113 reqState (0 = complete, 2 = busy)
 *
 * The controller is reported as a DualShock 2 in analog mode (0x79) with
 * pressure-sensitive buttons. Input comes from XInput controller 0 and the
 * keyboard (see pad_read_host).
 */
#include <stdlib.h>
#include <windows.h>
#include <xinput.h>
#include "runtime.h"
#include "sif.h"

enum { CMD_OPEN = 1, CMD_INFO_ACT = 2, CMD_INFO_COMB = 3, CMD_INFO_MODE = 4, CMD_SET_MMODE = 5,
       CMD_SET_ACTDIR = 6, CMD_SET_ACTALIGN = 7, CMD_GET_BTNMASK = 8, CMD_SET_BTNINFO = 9,
       CMD_SET_VREF = 10, CMD_GET_PORTMAX = 11, CMD_GET_SLOTMAX = 12, CMD_CLOSE = 13,
       CMD_END = 14, CMD_INIT = 16, CMD_GET_MODVER = 18 };

static uint32_t g_pad_area[2][4];   /* [port][slot] EE address of the pad area */
static uint32_t g_frame;

static uint32_t rd32(const uint8_t *p, uint32_t off) { uint32_t v; memcpy(&v, p + off, 4); return v; }

/* ---- host input --------------------------------------------------------------- */
typedef struct PadState {
    uint16_t buttons;       /* PS2 bits, 1 = pressed (inverted when written) */
    uint8_t lx, ly, rx, ry;
} PadState;

enum { B_SELECT = 0, B_L3, B_R3, B_START, B_UP, B_RIGHT, B_DOWN, B_LEFT,
       B_L2, B_R2, B_L1, B_R1, B_TRIANGLE, B_CIRCLE, B_CROSS, B_SQUARE };

/* pad script steps (see EP_PAD_SCRIPT below) */
typedef struct ScriptStep { int kind; double t; int ps2; char pat[64]; } ScriptStep;  /* kind: 0 at, 1 after, 2 event */
static ScriptStep g_script[128];
static volatile int g_script_cur;
static volatile double g_script_match = -1;
volatile int g_shot_request;      /* gfx.c takes a screenshot */
static void script_log_hook(const char *chan, const char *line) {
    int k = g_script_cur;
    if (k >= 128 || g_script[k].kind != 2 || g_script_match >= 0 || !strcmp(chan, "pad")) return;
    if (strstr(line, g_script[k].pat)) g_script_match = host_seconds();
}

static uint8_t axis(SHORT v) { return (uint8_t)((v + 32768) >> 8); }
static uint8_t axis_inv(SHORT v) { return (uint8_t)(255 - ((v + 32768) >> 8)); }

static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static void pad_read_host(PadState *s) {
    memset(s, 0, sizeof *s);
    s->lx = s->ly = s->rx = s->ry = 0x80;
    XINPUT_STATE x;
    if (XInputGetState(0, &x) == ERROR_SUCCESS) {
        WORD b = x.Gamepad.wButtons;
        static const struct { WORD x; int ps2; } map[] = {
            {XINPUT_GAMEPAD_BACK, B_SELECT}, {XINPUT_GAMEPAD_LEFT_THUMB, B_L3},
            {XINPUT_GAMEPAD_RIGHT_THUMB, B_R3}, {XINPUT_GAMEPAD_START, B_START},
            {XINPUT_GAMEPAD_DPAD_UP, B_UP}, {XINPUT_GAMEPAD_DPAD_RIGHT, B_RIGHT},
            {XINPUT_GAMEPAD_DPAD_DOWN, B_DOWN}, {XINPUT_GAMEPAD_DPAD_LEFT, B_LEFT},
            {XINPUT_GAMEPAD_LEFT_SHOULDER, B_L1}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, B_R1},
            {XINPUT_GAMEPAD_Y, B_TRIANGLE}, {XINPUT_GAMEPAD_B, B_CIRCLE},
            {XINPUT_GAMEPAD_A, B_CROSS}, {XINPUT_GAMEPAD_X, B_SQUARE},
        };
        for (size_t k = 0; k < sizeof map / sizeof map[0]; k++)
            if (b & map[k].x) s->buttons |= (uint16_t)(1u << map[k].ps2);
        if (x.Gamepad.bLeftTrigger > 64) s->buttons |= 1u << B_L2;
        if (x.Gamepad.bRightTrigger > 64) s->buttons |= 1u << B_R2;
        s->lx = axis(x.Gamepad.sThumbLX);
        s->ly = axis_inv(x.Gamepad.sThumbLY);
        s->rx = axis(x.Gamepad.sThumbRX);
        s->ry = axis_inv(x.Gamepad.sThumbRY);
    }
    /* EP_PAD_SCRIPT: buttons pressed for 0.2 s, one step after the other:
     *   "34:start"           at 34 s of game time
     *   "+2.5:cross"         2.5 s after the previous step
     *   "@bgm038+2:cross"    2 s after the first log line containing "bgm038"
     *                        that appears once the previous step is done
     * e.g. "@title_1+1:start,+4:up,+1:cross" (scenes are recognised by the file
     * loads, music and voices the log reports) */
    static int script_parsed, nscript, cur;
    static double prev_press, press_until, matched_at = -1;
    static int pressing = -1;
    if (!script_parsed) {
        script_parsed = 1;
        const char *sc = getenv("EP_PAD_SCRIPT");
        static const struct { const char *n; int b; } names[] = {
            {"start", B_START}, {"select", B_SELECT}, {"cross", B_CROSS}, {"circle", B_CIRCLE},
            {"square", B_SQUARE}, {"triangle", B_TRIANGLE}, {"up", B_UP}, {"down", B_DOWN},
            {"left", B_LEFT}, {"right", B_RIGHT}, {"l1", B_L1}, {"r1", B_R1}, {"l2", B_L2}, {"r2", B_R2},
            {"shot", 100}};       /* "shot": save a screenshot (shot_N.png) instead of pressing */
        while (sc && *sc && nscript < 128) {
            ScriptStep *st = &g_script[nscript];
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
            for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) {
                size_t n = strlen(names[k].n);
                if (!strncmp(sc, names[k].n, n)) { st->ps2 = names[k].b; sc += n; break; }
            }
            if (st->ps2 >= 0) nscript++;
            while (*sc && *sc != ',') sc++;
            if (*sc == ',') sc++;
        }
        if (nscript) ep_log_hook = script_log_hook;
    }
    double now = host_seconds();
    if (cur < nscript) {
        ScriptStep *st = &g_script[cur];
        double due = -1;
        if (st->kind == 0) due = st->t;
        else if (st->kind == 1) due = prev_press + st->t;
        else if (g_script_match >= 0) due = g_script_match + st->t;
        if (due >= 0 && now >= due) {
            if (st->ps2 == 100) {
                ep_log("pad", "script step %d: screenshot at %.1f s", cur + 1, now);
                g_shot_request = 1;
            } else {
                ep_log("pad", "script step %d presses button %d at %.1f s", cur + 1, st->ps2, now);
                pressing = st->ps2;
            }
            press_until = now + 0.2;
            prev_press = now;
            g_script_match = -1;
            cur++;
            g_script_cur = cur;
        }
    }
    (void)matched_at;
    if (pressing >= 0 && now < press_until) s->buttons |= (uint16_t)(1u << pressing);
    /* keyboard: arrows, Z cross, X circle, A square, S triangle, Enter start,
     * Backspace select, Q/W L1/R1, 1/2 L2/R2 (read only while this program's
     * console or window has the focus) */
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId() || fg == GetConsoleWindow()) {
        static const struct { int vk; int ps2; } kmap[] = {
            {VK_UP, B_UP}, {VK_DOWN, B_DOWN}, {VK_LEFT, B_LEFT}, {VK_RIGHT, B_RIGHT},
            {'Z', B_CROSS}, {'X', B_CIRCLE}, {'A', B_SQUARE}, {'S', B_TRIANGLE},
            {VK_RETURN, B_START}, {VK_BACK, B_SELECT}, {'Q', B_L1}, {'W', B_R1},
            {'1', B_L2}, {'2', B_R2},
        };
        for (size_t k = 0; k < sizeof kmap / sizeof kmap[0]; k++)
            if (key(kmap[k].vk)) s->buttons |= (uint16_t)(1u << kmap[k].ps2);
    }
}

/* ---- the pad area -------------------------------------------------------------- */
static void write_record(uint32_t ee, const PadState *s) {
    uint8_t r[128];
    memset(r, 0, sizeof r);
    uint16_t raw = (uint16_t)~s->buttons;
    r[0] = 0x00;                    /* ok */
    r[1] = 0x79;                    /* DualShock 2, analog with pressure */
    r[2] = (uint8_t)raw;
    r[3] = (uint8_t)(raw >> 8);
    r[4] = s->rx; r[5] = s->ry; r[6] = s->lx; r[7] = s->ly;
    /* pressures: right left up down triangle circle cross square L1 R1 L2 R2 */
    static const int order[12] = {B_RIGHT, B_LEFT, B_UP, B_DOWN, B_TRIANGLE, B_CIRCLE,
                                  B_CROSS, B_SQUARE, B_L1, B_R1, B_L2, B_R2};
    for (int k = 0; k < 12; k++) r[8 + k] = (s->buttons >> order[k]) & 1 ? 0xFF : 0x00;
    uint16_t modes[4] = {0x4, 0x7, 0, 0};
    memcpy(r + 80, modes, 8);
    memcpy(r + 88, &g_frame, 4);
    uint32_t len = 20;
    memcpy(r + 96, &len, 4);
    r[100] = 1;                     /* modeConfig */
    r[101] = 0x79;                  /* modeCurId: 7 = DualShock */
    r[102] = 3;                     /* model: DualShock 2 */
    r[103] = 1;                     /* button data ready */
    r[104] = 2;                     /* nrOfModes */
    r[105] = 1;                     /* modeCurOffs: analog */
    r[106] = 2;                     /* nrOfActuators */
    r[107] = 1;                     /* numActComb */
    r[109] = 1;                     /* mode */
    r[112] = 6;                     /* state: stable */
    r[113] = 0;                     /* reqState: complete */
    for (uint32_t k = 0; k < 128; k += 4) {
        uint32_t w; memcpy(&w, r + k, 4); st32(ee + k, w);
    }
}

/* called every vsync: padman refreshes the open ports */
void pad_vsync(void) {
    g_frame++;
    PadState s;
    int have = 0;
    for (int port = 0; port < 2; port++)
        for (int slot = 0; slot < 4; slot++) {
            uint32_t a = g_pad_area[port][slot];
            if (!a) continue;
            if (!have) { pad_read_host(&s); have = 1; }
            PadState none = {0, 0x80, 0x80, 0x80, 0x80};
            const PadState *src = port == 0 ? &s : &none;
            write_record(a, src);
            write_record(a + 128, src);
        }
}

/* ---- the RPC server -------------------------------------------------------------- */
static void srv_padman(SifRpcCall *c) {
    uint32_t cmd = rd32(c->in, 0);
    static uint32_t logged[64]; static int nlogged;
    int seen = 0;
    for (int k = 0; k < nlogged; k++) if (logged[k] == cmd) seen = 1;
    if (!seen && nlogged < 64) {
        logged[nlogged++] = cmd;
        ep_log("pad", "command %u: %08x %08x %08x %08x %08x %08x", cmd, rd32(c->in, 4), rd32(c->in, 8),
               rd32(c->in, 12), rd32(c->in, 16), rd32(c->in, 20), rd32(c->in, 24));
    }
    if (c->out && c->out_size >= 128) memcpy(c->out, c->in, 128);
    int32_t result = 1;
    switch (cmd) {
    case CMD_GET_MODVER: result = 0x0400; break;       /* padman 4.0 */
    case CMD_INIT: result = 1; break;
    case CMD_OPEN: {
        uint32_t port = rd32(c->in, 4), slot = rd32(c->in, 8), area = rd32(c->in, 16);
        if (port < 2 && slot < 4) {
            g_pad_area[port][slot] = area & 0x01FFFFFFu;
            ep_log("pad", "port %u slot %u open, pad area %08x", port, slot, area);
            pad_vsync();
        }
        result = 1;
        break;
    }
    case CMD_CLOSE: {
        uint32_t port = rd32(c->in, 4), slot = rd32(c->in, 8);
        if (port < 2 && slot < 4) g_pad_area[port][slot] = 0;
        break;
    }
    case CMD_GET_PORTMAX: result = 2; break;
    case CMD_GET_SLOTMAX: result = 1; break;
    case CMD_INFO_ACT: result = 0; break;
    case CMD_INFO_COMB: result = 0; break;
    case CMD_INFO_MODE: result = 0; break;
    case CMD_GET_BTNMASK: result = 0x3FFFF; break;
    default: result = 1; break;
    }
    /* libpad reads the result from word 3 for most commands but from word 5
     * for the mode/actuator ones (SetMainMode, SetActDirect/Align, Info*) */
    if (c->out && c->out_size >= 16) memcpy(c->out + 12, &result, 4);
    if (c->out && c->out_size >= 24 && cmd != CMD_OPEN) memcpy(c->out + 20, &result, 4);
}

void iop_pad_register(void) {
    sif_register_server(0x80000100, "padman", srv_padman);
    sif_register_server(0x80000101, "padman ext", srv_padman);
}
