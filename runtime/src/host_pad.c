/* The player's game controller (host_pad.h).
 *
 * With SDL3.dll next to the program, controllers come from SDL3's gamepad support:
 * Xbox controllers (through XInput, as before), DualShock 4 and DualSense (HIDAPI),
 * Switch Pro, and DirectInput pads that SDL's controller list knows. Without the DLL,
 * XInput controller 0, as before 2026-12-15. The DLL is loaded at run time (no link
 * dependency, no SDL headers: the few functions used are declared below, SDL 3 ABI).
 *
 * SDL runs on its own thread: it is initialised there, and that thread polls it every
 * 2 ms and keeps a copy of the state; readers (the game thread, the menu's drawing)
 * only copy that state under a lock. SDL's Windows joystick code expects device
 * notifications to be handled on the thread that set it up, and no reader thread here
 * pumps SDL's events.
 *
 * Buttons are mapped by position: SDL's south / east / west / north face buttons are
 * XInput's A / B / X / Y (Cross / Circle / Square / Triangle on a DualShock). The
 * DualShock's touchpad click is Back (Select) too. The first connected controller is
 * used; when it goes, the next one. */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <xinput.h>
#include "runtime.h"
#include "host_pad.h"
#include "thread_check.h"

/* ---- SDL 3 (SDL3/SDL_init.h, SDL_hints.h, SDL_events.h, SDL_gamepad.h) ---------------- */
typedef uint32_t SdlJoystickId;
typedef struct SdlGamepad SdlGamepad;
typedef union { uint32_t type; uint8_t padding[128]; } SdlEvent;
#define SDL_INIT_GAMEPAD 0x00002000u
enum { GPB_SOUTH, GPB_EAST, GPB_WEST, GPB_NORTH, GPB_BACK, GPB_GUIDE, GPB_START, GPB_LSTICK, GPB_RSTICK,
       GPB_LSHOULDER, GPB_RSHOULDER, GPB_UP, GPB_DOWN, GPB_LEFT, GPB_RIGHT, GPB_MISC1,
       GPB_RPADDLE1, GPB_LPADDLE1, GPB_RPADDLE2, GPB_LPADDLE2, GPB_TOUCHPAD };
/* SDL_GamepadType (values up to PS5 are the same in every SDL 3) */
enum { GPT_UNKNOWN, GPT_STANDARD, GPT_XBOX360, GPT_XBOXONE, GPT_PS3, GPT_PS4, GPT_PS5,
       GPT_SWITCH_PRO, GPT_JOYCON_LEFT, GPT_JOYCON_RIGHT, GPT_JOYCON_PAIR };
enum { GPA_LEFTX, GPA_LEFTY, GPA_RIGHTX, GPA_RIGHTY, GPA_LTRIGGER, GPA_RTRIGGER };

static struct {
    bool (*Init)(uint32_t);
    bool (*SetHint)(const char *, const char *);
    bool (*PollEvent)(SdlEvent *);
    SdlJoystickId *(*GetGamepads)(int *);
    SdlGamepad *(*OpenGamepad)(SdlJoystickId);
    void (*CloseGamepad)(SdlGamepad *);
    bool (*GamepadConnected)(SdlGamepad *);
    bool (*GetGamepadButton)(SdlGamepad *, int);
    int16_t (*GetGamepadAxis)(SdlGamepad *, int);
    const char *(*GetGamepadName)(SdlGamepad *);
    int (*GetGamepadType)(SdlGamepad *);
    void (*free)(void *);
    const char *(*GetError)(void);
    int (*GetVersion)(void);
    bool (*RumbleGamepad)(SdlGamepad *, uint16_t, uint16_t, uint32_t);
} S;

/* ---- the shared state ----------------------------------------------------------------- */
static SRWLOCK g_lock = SRWLOCK_INIT;
static XINPUT_GAMEPAD g_state;
static int g_connected;
static int g_kind;                  /* HOST_PAD_* of the controller in use */
static volatile LONG g_mode;        /* 0 not started, 1 SDL, 2 XInput (no SDL3.dll) */
/* the motors the game asked for (host_pad_rumble), applied on the SDL thread */
static uint16_t g_rumble_lo, g_rumble_hi;
static LONG g_rumble_seq;
#define RUMBLE_MS 150
static volatile ULONGLONG g_xi_until;   /* XInput: when the last request runs out */

static int16_t neg(int16_t v) { return v == -32768 ? 32767 : (int16_t)-v; }   /* SDL: down = positive */

static void sdl_read(SdlGamepad *p, XINPUT_GAMEPAD *g) {
    static const struct { int sdl; WORD xi; } map[] = {
        {GPB_SOUTH, XINPUT_GAMEPAD_A}, {GPB_EAST, XINPUT_GAMEPAD_B},
        {GPB_WEST, XINPUT_GAMEPAD_X}, {GPB_NORTH, XINPUT_GAMEPAD_Y},
        {GPB_BACK, XINPUT_GAMEPAD_BACK}, {GPB_TOUCHPAD, XINPUT_GAMEPAD_BACK}, {GPB_START, XINPUT_GAMEPAD_START},
        {GPB_LSTICK, XINPUT_GAMEPAD_LEFT_THUMB}, {GPB_RSTICK, XINPUT_GAMEPAD_RIGHT_THUMB},
        {GPB_LSHOULDER, XINPUT_GAMEPAD_LEFT_SHOULDER}, {GPB_RSHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER},
        {GPB_UP, XINPUT_GAMEPAD_DPAD_UP}, {GPB_DOWN, XINPUT_GAMEPAD_DPAD_DOWN},
        {GPB_LEFT, XINPUT_GAMEPAD_DPAD_LEFT}, {GPB_RIGHT, XINPUT_GAMEPAD_DPAD_RIGHT},
    };
    memset(g, 0, sizeof *g);
    for (unsigned k = 0; k < sizeof map / sizeof *map; k++)
        if (S.GetGamepadButton(p, map[k].sdl)) g->wButtons |= map[k].xi;
    /* triggers: SDL 0..32767, XInput 0..255 */
    int lt = S.GetGamepadAxis(p, GPA_LTRIGGER), rt = S.GetGamepadAxis(p, GPA_RTRIGGER);
    g->bLeftTrigger = (BYTE)(lt <= 0 ? 0 : lt >> 7);
    g->bRightTrigger = (BYTE)(rt <= 0 ? 0 : rt >> 7);
    g->sThumbLX = S.GetGamepadAxis(p, GPA_LEFTX);
    g->sThumbLY = neg(S.GetGamepadAxis(p, GPA_LEFTY));
    g->sThumbRX = S.GetGamepadAxis(p, GPA_RIGHTX);
    g->sThumbRY = neg(S.GetGamepadAxis(p, GPA_RIGHTY));
}

static int sdl_kind(SdlGamepad *p) {
    switch (S.GetGamepadType(p)) {
    case GPT_XBOX360: case GPT_XBOXONE: return HOST_PAD_XBOX;
    case GPT_PS3: case GPT_PS4: case GPT_PS5: return HOST_PAD_PLAYSTATION;
    case GPT_SWITCH_PRO: case GPT_JOYCON_LEFT: case GPT_JOYCON_RIGHT: case GPT_JOYCON_PAIR:
        return HOST_PAD_NINTENDO;
    default: return HOST_PAD_OTHER;
    }
}

static SdlGamepad *sdl_open_first(void) {
    int n = 0;
    SdlJoystickId *ids = S.GetGamepads(&n);
    SdlGamepad *p = NULL;
    for (int k = 0; ids && k < n && !p; k++) p = S.OpenGamepad(ids[k]);
    if (ids) S.free(ids);
    if (p) ep_log("pad", "controller: %s (SDL type %d)", S.GetGamepadName(p) ? S.GetGamepadName(p) : "?",
                  S.GetGamepadType(p));
    return p;
}

/* done: set to 1 once the first look for a controller is published (host_pad_kind
 * right after the start sees a controller that was already plugged in) */
static void sdl_thread(volatile LONG *done) {
    SdlGamepad *pad = NULL;
    ULONGLONG next_scan = 0;
    for (;;) {
        SdlEvent ev;
        while (S.PollEvent(&ev)) {}               /* updates the controllers' state too */
        if (pad && !S.GamepadConnected(pad)) {
            ep_log("pad", "controller disconnected");
            S.CloseGamepad(pad);
            pad = NULL;
        }
        if (!pad && GetTickCount64() >= next_scan) {
            pad = sdl_open_first();
            next_scan = GetTickCount64() + 500;
        }
        XINPUT_GAMEPAD g;
        if (pad) sdl_read(pad, &g); else memset(&g, 0, sizeof g);
        /* the motors: a new request since the last pass (each lasts RUMBLE_MS) */
        static LONG seq_done;
        AcquireSRWLockShared(&g_lock);
        LONG seq = g_rumble_seq;
        uint16_t lo = g_rumble_lo, hi = g_rumble_hi;
        ReleaseSRWLockShared(&g_lock);
        if (seq != seq_done) {
            seq_done = seq;
            if (pad && S.RumbleGamepad) S.RumbleGamepad(pad, lo, hi, lo || hi ? RUMBLE_MS : 0);
        }
        AcquireSRWLockExclusive(&g_lock);
        g_state = g;
        g_connected = pad != NULL;
        g_kind = pad ? sdl_kind(pad) : HOST_PAD_NONE;
        ReleaseSRWLockExclusive(&g_lock);
        if (done) { InterlockedExchange(done, 1); done = NULL; }
        Sleep(2);
    }
}

/* SDL3.dll from the program's own folder only */
static int sdl_load(void) {
    wchar_t path[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return 0;
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || (size_t)(slash + 1 - path) + 9 >= MAX_PATH) return 0;
    wcscpy(slash + 1, L"SDL3.dll");
    HMODULE m = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) { ep_log("pad", "no SDL3.dll: XInput controllers only"); return 0; }
#define GET(f, name) if (!(*(FARPROC *)&S.f = GetProcAddress(m, name))) { \
        ep_log("pad", "SDL3.dll lacks %s: XInput controllers only", name); return 0; }
    GET(Init, "SDL_Init") GET(SetHint, "SDL_SetHint") GET(PollEvent, "SDL_PollEvent")
    GET(GetGamepads, "SDL_GetGamepads") GET(OpenGamepad, "SDL_OpenGamepad")
    GET(CloseGamepad, "SDL_CloseGamepad") GET(GamepadConnected, "SDL_GamepadConnected")
    GET(GetGamepadButton, "SDL_GetGamepadButton") GET(GetGamepadAxis, "SDL_GetGamepadAxis")
    GET(GetGamepadName, "SDL_GetGamepadName") GET(GetGamepadType, "SDL_GetGamepadType") GET(free, "SDL_free") GET(GetError, "SDL_GetError")
    GET(GetVersion, "SDL_GetVersion")
#undef GET
    *(FARPROC *)&S.RumbleGamepad = GetProcAddress(m, "SDL_RumbleGamepad");   /* optional */
    int v = S.GetVersion();
    if (v / 1000000 != 3) { ep_log("pad", "SDL3.dll is version %d: XInput controllers only", v); return 0; }
    /* read the controller whatever window has the focus (as XInput does; the window
     * is ours, not SDL's), and keep Xbox controllers on XInput, as before */
    S.SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    S.SetHint("SDL_JOYSTICK_RAWINPUT", "0");
    S.SetHint("SDL_JOYSTICK_WGI", "0");
    return 1;
}

static DWORD WINAPI sdl_start(void *done) {
    tc_thread(TC_JOB, "controller");
    int ok = S.Init(SDL_INIT_GAMEPAD);
    if (!ok) ep_log("pad", "SDL_Init failed (%s): XInput controllers only", S.GetError());
    else ep_log("pad", "SDL %d.%d.%d: controllers through SDL", S.GetVersion() / 1000000,
                S.GetVersion() / 1000 % 1000, S.GetVersion() % 1000);
    if (ok) sdl_thread((volatile LONG *)done);
    else InterlockedExchange((volatile LONG *)done, 2);
    return 0;
}

static BOOL CALLBACK start_once(PINIT_ONCE once, void *param, void **ctx) {
    (void)once; (void)param; (void)ctx;
    LONG mode = 2;
    if (sdl_load()) {
        static volatile LONG done;
        HANDLE t = CreateThread(NULL, 0, sdl_start, (void *)&done, 0, NULL);
        if (t) {
            while (!done) Sleep(1);              /* SDL_Init and the first look: a few ms */
            CloseHandle(t);
            mode = done == 1 ? 1 : 2;
        }
    }
    InterlockedExchange(&g_mode, mode);
    return TRUE;
}

int host_pad_read(XINPUT_GAMEPAD *g) {
    static int scripted = -1;
    if (scripted < 0) scripted = getenv("EP_PAD_SCRIPT") != NULL;
    memset(g, 0, sizeof *g);
    if (scripted) return 0;
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, start_once, NULL, NULL);
    if (g_mode == 1) {
        AcquireSRWLockShared(&g_lock);
        *g = g_state;
        int c = g_connected;
        ReleaseSRWLockShared(&g_lock);
        return c;
    }
    if (g_xi_until && GetTickCount64() > g_xi_until) {   /* the game stopped asking */
        XINPUT_VIBRATION v = {0, 0};
        XInputSetState(0, &v);
        g_xi_until = 0;
    }
    XINPUT_STATE x;
    if (XInputGetState(0, &x) != ERROR_SUCCESS) return 0;
    *g = x.Gamepad;
    return 1;
}

void host_pad_rumble(int small_on, int big) {
    static int scripted = -1;
    if (scripted < 0) scripted = getenv("EP_PAD_SCRIPT") != NULL;
    if (scripted) return;
    if (!config_bool("Controls", "vibration")) small_on = 0, big = 0;
    /* the big motor is the low-frequency one, the small one the high-frequency one */
    uint16_t lo = (uint16_t)((big < 0 ? 0 : big > 255 ? 255 : big) * 257), hi = small_on ? 0xFFFF : 0;
    if (g_mode == 1) {
        AcquireSRWLockExclusive(&g_lock);
        g_rumble_lo = lo; g_rumble_hi = hi; g_rumble_seq++;
        ReleaseSRWLockExclusive(&g_lock);
    } else if (g_mode == 2) {
        /* XInput has no duration: host_pad_read stops it once the requests stop */
        XINPUT_VIBRATION v = {lo, hi};
        XInputSetState(0, &v);
        g_xi_until = lo || hi ? GetTickCount64() + RUMBLE_MS : 0;
    }
}

int host_pad_kind(void) {
    XINPUT_GAMEPAD g;
    if (!host_pad_read(&g)) return HOST_PAD_NONE;     /* also starts SDL */
    if (g_mode != 1) return HOST_PAD_XBOX;            /* XInput */
    AcquireSRWLockShared(&g_lock);
    int k = g_kind;
    ReleaseSRWLockShared(&g_lock);
    return k;
}
