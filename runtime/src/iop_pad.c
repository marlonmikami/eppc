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
 *  +114 ok (1: libpad's actuator calls, scePadSetActDirect and the Info ones, act)
 *
 * Vibration: scePadSetActDirect sends the 6 actuator bytes by SIF DMA (32 bytes:
 * a counter, 1, 6, the bytes) to an IOP buffer the open command's reply names
 * (word 5), two halves used in turn. Byte 0 is the small motor (on / off), byte 1
 * the big one (0-255); the game sends them every frame while it vibrates and zeros
 * to stop. sif.c hands such transfers to iop_pad_dma; host_pad_rumble drives the
 * player's controller ([Controls] vibration).
 *
 * The controller is reported as a DualShock 2 in analog mode (0x79) with
 * pressure-sensitive buttons. Input comes from the player's controller (host_pad.c:
 * SDL3 or XInput) and the keyboard (see pad_read_host).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <xinput.h>
#include "runtime.h"
#include "sif.h"
#include "pad_script.h"
#include "controls.h"
#include "host_pad.h"
#include "jukebox.h"

enum { CMD_OPEN = 1, CMD_INFO_ACT = 2, CMD_INFO_COMB = 3, CMD_INFO_MODE = 4, CMD_SET_MMODE = 5,
       CMD_SET_ACTDIR = 6, CMD_SET_ACTALIGN = 7, CMD_GET_BTNMASK = 8, CMD_SET_BTNINFO = 9,
       CMD_SET_VREF = 10, CMD_GET_PORTMAX = 11, CMD_GET_SLOTMAX = 12, CMD_CLOSE = 13,
       CMD_END = 14, CMD_INIT = 16, CMD_GET_MODVER = 18 };

static uint32_t g_pad_area[2][4];   /* [port][slot] EE address of the pad area */
/* the actuator buffers in IOP RAM (free below the RPC servers' 0x100000; sif.c) */
#define PAD_ACT_BUF(port, slot) (IOP_PAD_ACT_BASE + ((uint32_t)(port) * 4u + (uint32_t)(slot)) * 0x40u)
static uint32_t g_frame;
volatile int g_pad_hold_off;        /* gfx.c: the settings menu just closed */

static uint32_t rd32(const uint8_t *p, uint32_t off) { uint32_t v; memcpy(&v, p + off, 4); return v; }

/* ---- host input --------------------------------------------------------------- */
typedef struct PadState {
    uint16_t buttons;       /* PS2 bits, 1 = pressed (inverted when written) */
    uint8_t lx, ly, rx, ry;
} PadState;


static uint8_t axis(SHORT v) { return (uint8_t)((v + 32768) >> 8); }
static uint8_t axis_inv(SHORT v) { return (uint8_t)(255 - ((v + 32768) >> 8)); }
static int key(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
/* a key for the game: Enter with Alt held is fullscreen (Alt+Enter), not a button */
static int key_game(int vk) { return key(vk) && !(vk == VK_RETURN && key(VK_MENU)); }

/* script time = game frames / 60 (see frame_clock and pad_script.h) */
static double frame_clock(void) {
    /* game frames (display flips) / 60: menus, dialogue and animations advance
     * per game frame, so presses land at the same point at any emulation speed
     * (fast forward, stalls). EP_SCRIPT_CLOCK=vblank: the old clock (vblanks / 60),
     * for recordings made before 2026-12-02. */
    extern volatile long g_vblank_count, g_game_flips;
    static int vblank = -1;
    if (vblank < 0) vblank = getenv("EP_SCRIPT_CLOCK") && !strcmp(getenv("EP_SCRIPT_CLOCK"), "vblank");
    return (double)(vblank ? g_vblank_count : g_game_flips) / 60.0;
}

static void pad_exit_dump(void) {
    void kernel_dump_threads(const char *why);
    kernel_dump_threads("script exit");
}

/* a script's poke step: one byte of EE RAM (tests: force a flag or an unlock) */
static void script_poke(uint32_t addr, uint8_t value) {
    *(uint8_t *)gptr(addr) = value;
}

static void pad_read_host(PadState *s) {
    int ff = 0;           /* the fast forward button or key ([Controls] fast_forward: L3 / Tab) */
    int fps = 0;          /* the FPS counter button or key ([Controls] fps_counter: none / F3) */
    memset(s, 0, sizeof *s);
    s->lx = s->ly = s->rx = s->ry = 0x80;
    XINPUT_GAMEPAD x;
    /* a scripted run ignores the controller too (host_pad_read returns nothing): the
     * controller is read whatever window has the focus, so a player's game beside the
     * tests steered every test run (found 2026-12-11: lockstep runs "not repeatable
     * while the PC is busy") */
    if (host_pad_read(&x)) {
        WORD b = x.wButtons;
        ff = controls_pad_down(CTL_FF, b, x.bLeftTrigger, x.bRightTrigger);
        fps = controls_pad_down(CTL_FPS, b, x.bLeftTrigger, x.bRightTrigger);
        /* [Controls] in game.ini (controls.c; the settings menu changes it); Start pressed
         * while Back is held opens the settings menu (overlay.cpp) and is not the game's */
        WORD pad_menu_start_filter(WORD b);
        s->buttons |= controls_from_pad(pad_menu_start_filter(b), x.bLeftTrigger, x.bRightTrigger);
        s->lx = axis(x.sThumbLX);
        s->ly = axis_inv(x.sThumbLY);
        s->rx = axis(x.sThumbRX);
        s->ry = axis_inv(x.sThumbRY);
    }
    /* keyboard: [Controls] key_* (defaults: arrows, Z cross, X circle, A square,
     * S triangle, Enter start, Backspace select, Q/W L1/R1, 1/2 L2/R2), read only
     * while this program's console or window has the focus */
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    int focused = pid == GetCurrentProcessId() || fg == GetConsoleWindow();
    /* a scripted run ignores the keyboard: a test window takes the focus when
     * it opens, and keys typed meanwhile must not change the run */
    if (getenv("EP_PAD_SCRIPT")) focused = 0;
    if (focused) s->buttons |= controls_from_keys(key_game);
    if (focused && controls_key_down(CTL_FF, key)) ff = 1;
    if (focused && controls_key_down(CTL_FPS, key)) fps = 1;
    /* the performance overlay at a press: off -> FPS -> detailed -> off ([Video] show_fps,
     * saved like the menu's choice; perf_hud.h), not in scripted runs */
    static int fps_down;
    if (fps && !fps_down && !getenv("EP_PAD_SCRIPT")) {
        const char *perf_level_next(void);
        config_set("Video", "show_fps", perf_level_next());
    }
    fps_down = fps;
    /* fast forward ([Controls] fast_forward_mode): toggle, on / off at a press; hold, on
     * while the button or key is down (a lost focus lets it go). Not in scripted runs:
     * they have ff steps */
    static int ff_down;
    if (!getenv("EP_PAD_SCRIPT")) {
        void fast_forward_toggle(void);
        int fast_forward_active(void);
        if (!_stricmp(config_str("Controls", "fast_forward_mode"), "hold")) {
            if (ff != fast_forward_active()) fast_forward_toggle();
        } else if (ff && !ff_down) fast_forward_toggle();
    }
    ff_down = ff;
    /* after the settings menu: nothing until every button is released */
    if (g_pad_hold_off) { if (s->buttons) s->buttons = 0; else g_pad_hold_off = 0; }
    static int parsed;
    if (!parsed) {
        parsed = 1;
        pad_script_init();
        pad_script_on_exit = pad_exit_dump;
        { const char *record_header(void); pad_script_record_header = record_header; }
        { const char *record_settings(void); pad_script_record_settings = record_settings; }
        pad_script_on_ff = fast_forward_toggle;
        { void widescreen_toggle(void); pad_script_on_toggle = widescreen_toggle; }
        pad_script_on_poke = script_poke;
        pad_script_clock = frame_clock;
    }
    double now = pad_script_clock();
    uint32_t sb = pad_script_buttons(now);
    /* the player's buttons and the sticks' positions (EP_RECORD=2, recorder tests:
     * the script's buttons too, as if a player pressed them) */
    {
        static int rec_script = -1;
        if (rec_script < 0) rec_script = getenv("EP_RECORD") && !strcmp(getenv("EP_RECORD"), "2");
        uint8_t st[4] = {s->lx, s->ly, s->rx, s->ry};
        pad_record(rec_script ? (s->buttons | (sb & 0xFFFF)) : s->buttons, st, now, focused);
    }
    s->buttons |= (uint16_t)sb;
    {   /* the script's stick positions ("lstick=x;y" steps, recordings) */
        uint8_t st[4];
        if (pad_script_sticks(st)) { s->lx = st[0]; s->ly = st[1]; s->rx = st[2]; s->ry = st[3]; }
    }
    /* a scripted stick push: full deflection */
    if (sb & (1u << S_LUP)) s->ly = 0x00;
    if (sb & (1u << S_LDOWN)) s->ly = 0xFF;
    if (sb & (1u << S_LLEFT)) s->lx = 0x00;
    if (sb & (1u << S_LRIGHT)) s->lx = 0xFF;
    if (sb & (1u << S_RUP)) s->ry = 0x00;
    if (sb & (1u << S_RDOWN)) s->ry = 0xFF;
    if (sb & (1u << S_RLEFT)) s->rx = 0x00;
    if (sb & (1u << S_RRIGHT)) s->rx = 0xFF;
    {   /* each script press, when released: how long it was held in vblanks and
         * in game frames (flips). Menus that count vblanks (key repeat, input
         * locks) see a press of N frames as longer when the game drops frames */
        extern volatile long g_vblank_count, g_game_flips;
        static uint32_t prev;
        static long v0[PAD_INPUTS], f0[PAD_INPUTS];
        for (int k = 0; k < PAD_INPUTS; k++) {
            uint32_t m = 1u << k;
            if ((sb & m) && !(prev & m)) { v0[k] = g_vblank_count; f0[k] = g_game_flips; }
            if (!(sb & m) && (prev & m))
                ep_log("pad", "script release of button %d: held %ld vblanks, %ld game frames", k,
                       g_vblank_count - v0[k], g_game_flips - f0[k]);
        }
        prev = sb;
    }
    /* the Jukebox screen open (or just closed): its buttons, none for the game */
    if (jukebox_page_pad(s->buttons)) {
        s->buttons = 0;
        s->lx = s->ly = s->rx = s->ry = 0x80;
    }
    /* a conversation box up: Triangle opens the dialogue log (dialogue_log.c), not for the game */
    { int dlog_pad(uint16_t); if (dlog_pad(s->buttons)) s->buttons &= (uint16_t)~(1u << B_TRIANGLE); }
    /* a title page that does not listen yet (improved menuing): its buttons held back */
    { uint16_t menu_page_buttons(uint16_t); s->buttons = menu_page_buttons(s->buttons); }
}

/* the player's PS2 buttons now (controller and keyboard, as remapped; the sticks:
 * pad_host_sticks_y; nothing in scripted runs): the port's pages that take the game's buttons (the
 * dialogue log) */
uint16_t pad_host_buttons(void) {
    uint16_t b = 0;
    XINPUT_GAMEPAD x;
    if (host_pad_read(&x)) {
        b |= controls_from_pad(x.wButtons, x.bLeftTrigger, x.bRightTrigger);
    }
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    if (!getenv("EP_PAD_SCRIPT") && pid == GetCurrentProcessId()) b |= controls_from_keys(key_game);
    return b;
}

/* the sticks' up / down, -1..1 past a dead zone (up positive; the stick pushed further of the
 * two): the dialogue log scrolls with them, faster the further they are pushed */
static float stick_axis(short v) {
    const float dead = 8000.0f;
    if (v > dead) return (v - dead) / (32767.0f - dead);
    if (v < -dead) return (v + dead) / (32768.0f - dead);
    return 0;
}
float pad_host_sticks_y(void) {
    XINPUT_GAMEPAD x;
    if (!host_pad_read(&x)) return 0;
    float l = stick_axis(x.sThumbLY), r = stick_axis(x.sThumbRY);
    return fabsf(l) > fabsf(r) ? l : r;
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
    r[114] = 1;                     /* ok: libpad's actuator calls need it (vibration) */
    for (uint32_t k = 0; k < 128; k += 4) {
        uint32_t w; memcpy(&w, r + k, 4); st32(ee + k, w);
    }
}

/* A buzz when Press Start takes the title to its menu (owner, 2026-12-20; a port addition,
 * [Controls] vibration): the title object (*(gp + 6524), docs/GAME_NAMES.md "The title
 * screen's states") going from 101, Press Start, to 200 or 300, its menu, the frame after
 * the press. The buzz is the game's own for a battle skill's hit (rec0, one value a frame):
 * the big motor ramping 86 -> 110 over 5 frames, then 10 frames with the small one on too,
 * then the stop (about 0.25 s). */
static void title_start_pulse(void) {
    static const uint8_t big[] = {86, 92, 98, 104, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110, 110, 0};
    static const uint8_t small[] = {0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0};
    static uint32_t last;
    static int frame = -1;
    uint32_t t = ld32(0x55a3f0u + 6524u);
    uint32_t st = t ? ld32(t + 128) : 0;
    if (last == 101 && (st == 200 || st == 300)) {
        ep_log("pad", "vibration: Press Start (the game's skill-hit buzz)");
        frame = 0;
    }
    last = st;
    if (frame >= 0) {
        host_pad_rumble(small[frame], big[frame]);
        if (++frame == (int)sizeof big) frame = -1;
    }
}

/* called every vsync: padman refreshes the open ports */
void pad_vsync(void) {
    g_frame++;
    title_start_pulse();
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
            if (c->out && c->out_size >= 24) {   /* where scePadSetActDirect sends to */
                uint32_t buf = PAD_ACT_BUF(port, slot);
                memcpy(c->out + 20, &buf, 4);
            }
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

/* a SIF DMA into an actuator buffer (sif.c): the motors of port 0's controller */
void iop_pad_dma(uint32_t iop_addr, uint32_t size) {
    uint32_t off = iop_addr - IOP_PAD_ACT_BASE;
    if (off >= 8u * 0x40u || size < 18) return;
    if (off / 0x40u != 0) return;                       /* only port 0, slot 0 is the player's */
    const uint8_t *b = g_iop_ram + iop_addr;
    int small = b[12] != 0, big = b[13];
    static int last_small = -1, last_big = -1;
    static unsigned logged;
    if ((small != last_small || big != last_big) && logged < 400) {
        logged++;
        ep_log("pad", "vibration: small motor %s, big motor %d", small ? "on" : "off", big);
    }
    last_small = small; last_big = big;
    host_pad_rumble(small, big);
}

void iop_pad_register(void) {
    sif_register_server(0x80000100, "padman", srv_padman);
    sif_register_server(0x80000101, "padman ext", srv_padman);
}
