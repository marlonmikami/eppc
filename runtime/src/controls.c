/* Button mapping: which controller button and which key press each PS2
 * button, from game.ini [Controls] (cross = A, key_cross = Z, ...). The
 * settings menu (overlay.cpp) changes them through controls_set_*.
 *
 * Controller names (XInput): A B X Y LB RB LT RT Back Start Up Down Left Right
 * LS RS (stick clicks). Key names: letters, digits, F1-F12 and the names in
 * k_keys. Game-neutral apart from the defaults in config.c.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <xinput.h>
#include "runtime.h"
#include "controls.h"

static const char *const k_cfg[CTL_COUNT] = {"cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2",
                                            "start", "select", "up", "down", "left", "right", "fast_forward",
                                            "fps_counter"};
static const char *const k_label[CTL_COUNT] = {"Cross", "Circle", "Square", "Triangle", "L1", "R1", "L2", "R2",
                                              "Start", "Select", "D-pad up", "D-pad down", "D-pad left",
                                              "D-pad right", "Fast forward", "FPS counter"};
/* PS2 button bits (as iop_pad.c's B_*): select 0, L3 1, R3 2, start 3, up 4,
 * right 5, down 6, left 7, L2 8, R2 9, L1 10, R1 11, triangle 12, circle 13,
 * cross 14, square 15 */
static const int k_bit[CTL_COUNT] = {14, 13, 15, 12, 10, 11, 8, 9, 3, 0, 4, 6, 7, 5, -1, -1};   /* -1: not a PS2 button */

static const struct { const char *name; WORD bit; } k_pad[] = {
    {"A", XINPUT_GAMEPAD_A}, {"B", XINPUT_GAMEPAD_B}, {"X", XINPUT_GAMEPAD_X}, {"Y", XINPUT_GAMEPAD_Y},
    {"LB", XINPUT_GAMEPAD_LEFT_SHOULDER}, {"RB", XINPUT_GAMEPAD_RIGHT_SHOULDER},
    {"LT", 0}, {"RT", 0},                                  /* triggers: analog, past a threshold */
    {"Back", XINPUT_GAMEPAD_BACK}, {"Start", XINPUT_GAMEPAD_START},
    {"Up", XINPUT_GAMEPAD_DPAD_UP}, {"Down", XINPUT_GAMEPAD_DPAD_DOWN},
    {"Left", XINPUT_GAMEPAD_DPAD_LEFT}, {"Right", XINPUT_GAMEPAD_DPAD_RIGHT},
    {"LS", XINPUT_GAMEPAD_LEFT_THUMB}, {"RS", XINPUT_GAMEPAD_RIGHT_THUMB},
};
#define NPAD (int)(sizeof k_pad / sizeof k_pad[0])

static const struct { const char *name; int vk; } k_keys[] = {
    {"Enter", VK_RETURN}, {"Tab", VK_TAB}, {"Backspace", VK_BACK}, {"Space", VK_SPACE}, {"Escape", VK_ESCAPE},
    {"Up", VK_UP}, {"Down", VK_DOWN}, {"Left", VK_LEFT}, {"Right", VK_RIGHT},
    {"Shift", VK_SHIFT}, {"Ctrl", VK_CONTROL}, {"Alt", VK_MENU}, {"Insert", VK_INSERT}, {"Delete", VK_DELETE},
    {"Home", VK_HOME}, {"End", VK_END}, {"PageUp", VK_PRIOR}, {"PageDown", VK_NEXT},
    {"Num0", VK_NUMPAD0}, {"Num1", VK_NUMPAD1}, {"Num2", VK_NUMPAD2}, {"Num3", VK_NUMPAD3}, {"Num4", VK_NUMPAD4},
    {"Num5", VK_NUMPAD5}, {"Num6", VK_NUMPAD6}, {"Num7", VK_NUMPAD7}, {"Num8", VK_NUMPAD8}, {"Num9", VK_NUMPAD9},
    {"Comma", VK_OEM_COMMA}, {"Period", VK_OEM_PERIOD}, {"Minus", VK_OEM_MINUS}, {"Plus", VK_OEM_PLUS},
    {"Semicolon", VK_OEM_1}, {"Slash", VK_OEM_2}, {"Quote", VK_OEM_7}, {"LBracket", VK_OEM_4},
    {"RBracket", VK_OEM_6}, {"Backslash", VK_OEM_5},
};
#define NKEYS (int)(sizeof k_keys / sizeof k_keys[0])

static int g_pad_of[CTL_COUNT];     /* index into k_pad, -1 none */
static int g_vk_of[CTL_COUNT];      /* virtual key, 0 none */
static int g_loaded;

static int pad_index(const char *name) {
    for (int i = 0; i < NPAD; i++) if (!_stricmp(name, k_pad[i].name)) return i;
    return -1;
}

int controls_key_from_name(const char *name) {
    if (!name || !*name) return 0;
    if (!name[1]) {
        char c = name[0];
        if (c >= 'a' && c <= 'z') c = (char)(c - 32);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
    }
    if ((name[0] == 'F' || name[0] == 'f') && name[1] >= '1' && name[1] <= '9') {
        int n = atoi(name + 1);
        if (n >= 1 && n <= 12) return VK_F1 + n - 1;
    }
    for (int i = 0; i < NKEYS; i++) if (!_stricmp(name, k_keys[i].name)) return k_keys[i].vk;
    return 0;
}

const char *controls_key_name(int vk) {
    static char buf[8];
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { buf[0] = (char)vk; buf[1] = 0; return buf; }
    if (vk >= VK_F1 && vk <= VK_F12) { snprintf(buf, sizeof buf, "F%d", vk - VK_F1 + 1); return buf; }
    for (int i = 0; i < NKEYS; i++) if (k_keys[i].vk == vk) return k_keys[i].name;
    return "";
}

void controls_load(void) {
    char key[32];
    for (int c = 0; c < CTL_COUNT; c++) {
        const char *p = config_str("Controls", k_cfg[c]);
        g_pad_of[c] = pad_index(p);
        if (*p && g_pad_of[c] < 0) ep_log("controls", "[Controls] %s = %s: unknown controller button", k_cfg[c], p);
        snprintf(key, sizeof key, "key_%s", k_cfg[c]);
        const char *k = config_str("Controls", key);
        g_vk_of[c] = controls_key_from_name(k);
        if (*k && !g_vk_of[c]) ep_log("controls", "[Controls] %s = %s: unknown key", key, k);
    }
    g_loaded = 1;
}

uint16_t controls_from_pad(unsigned buttons, unsigned lt, unsigned rt) {
    if (!g_loaded) controls_load();
    uint16_t out = 0;
    for (int c = 0; c < CTL_COUNT; c++)
        if (k_bit[c] >= 0 && controls_pad_down(c, buttons, lt, rt)) out |= (uint16_t)(1u << k_bit[c]);
    return out;
}

int controls_pad_down(int c, unsigned buttons, unsigned lt, unsigned rt) {
    if (!g_loaded) controls_load();
    int i = g_pad_of[c];
    if (i < 0) return 0;
    return !strcmp(k_pad[i].name, "LT") ? lt > 64 : !strcmp(k_pad[i].name, "RT") ? rt > 64 : (buttons & k_pad[i].bit) != 0;
}

int controls_key_down(int c, int (*down)(int vk)) {
    if (!g_loaded) controls_load();
    return g_vk_of[c] && down(g_vk_of[c]);
}

uint16_t controls_from_keys(int (*down)(int vk)) {
    if (!g_loaded) controls_load();
    uint16_t out = 0;
    for (int c = 0; c < CTL_COUNT; c++)
        if (k_bit[c] >= 0 && g_vk_of[c] && down(g_vk_of[c])) out |= (uint16_t)(1u << k_bit[c]);
    return out;
}

int controls_pad_uses(const char *name) {
    if (!g_loaded) controls_load();
    int i = pad_index(name);
    for (int c = 0; c < CTL_COUNT; c++) if (i >= 0 && k_bit[c] >= 0 && g_pad_of[c] == i) return 1;
    return 0;
}

const char *controls_label(int c) { return k_label[c]; }
const char *controls_pad_name(int c) { if (!g_loaded) controls_load(); return g_pad_of[c] < 0 ? "" : k_pad[g_pad_of[c]].name; }
int controls_key(int c) { if (!g_loaded) controls_load(); return g_vk_of[c]; }

/* the first controller button down now (for "press a button"): its name, or NULL */
const char *controls_pad_pressed(unsigned buttons, unsigned lt, unsigned rt) {
    for (int i = 0; i < NPAD; i++) {
        int on = !strcmp(k_pad[i].name, "LT") ? lt > 64 : !strcmp(k_pad[i].name, "RT") ? rt > 64 : (buttons & k_pad[i].bit) != 0;
        if (on) return k_pad[i].name;
    }
    return NULL;
}

void controls_set_pad(int c, const char *name) {
    config_set("Controls", k_cfg[c], name ? name : "");
    controls_load();
}

void controls_set_key(int c, int vk) {
    char key[32];
    snprintf(key, sizeof key, "key_%s", k_cfg[c]);
    config_set("Controls", key, vk ? controls_key_name(vk) : "");
    controls_load();
}

void controls_reset(void) {
    char key[32];
    for (int c = 0; c < CTL_COUNT; c++) {
        for (int k = 0; k < config_count(); k++) {
            const char *sec, *nm, *def, *help;
            config_info(k, &sec, &nm, &def, &help);
            snprintf(key, sizeof key, "key_%s", k_cfg[c]);
            if (!_stricmp(sec, "Controls") && (!_stricmp(nm, k_cfg[c]) || !_stricmp(nm, key))) config_set(sec, nm, def);
        }
    }
    controls_load();
}
