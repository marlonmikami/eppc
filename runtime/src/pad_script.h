/* Pad scripts and input recording, for automated testing of a game port.
 *
 *   EP_PAD_SCRIPT = "@title+3:start,+1:down/0.5,+2:cross,+1:shot,+3:exit"
 *                   (or the name of a file with the script)
 *   F9 in the window records the player into recording_N.txt in that format.
 *
 * Steps are anchored on log lines (music starts, "title reached"), so replays
 * survive loading-time differences. Full description: docs/INPUT_RECORDING.md.
 *
 * Use: call pad_script_init() once, then every frame
 *     human = buttons from keyboard / controller (PS2 bit order below)
 *     pad_record(human, game_time, window_has_focus);
 *     pressed = human | pad_script_buttons(game_time);
 * The renderer takes a screenshot when g_shot_request is set (and clears it);
 * F12 sets g_record_shot to add a "shot" step to a recording. */
#pragma once
#include <stdint.h>

/* PS2 pad button bits (libpad order; 1 = pressed) */
enum { B_SELECT = 0, B_L3, B_R3, B_START, B_UP, B_RIGHT, B_DOWN, B_LEFT,
       B_L2, B_R2, B_L1, B_R1, B_TRIANGLE, B_CIRCLE, B_CROSS, B_SQUARE,
       /* the analog sticks pushed fully in one direction (bits 16-23), for scripts
        * written by hand; recordings store the sticks' positions instead
        * ("lstick=x,y" steps, pad_script_sticks) */
       S_LUP, S_LDOWN, S_LLEFT, S_LRIGHT, S_RUP, S_RDOWN, S_RLEFT, S_RRIGHT, PAD_INPUTS };

void pad_script_init(void);                         /* reads EP_PAD_SCRIPT, hooks the log */
uint32_t pad_script_buttons(double now);            /* the script's buttons and stick pushes at game time `now` */
/* F9 recording: the player's buttons and the sticks' positions (lx, ly, rx, ry;
 * 0-255, centre 128): a stick step is written when a position moves by more
 * than a little (menus read the sticks, and walking around depends on how far
 * the stick is pushed: town routes went elsewhere with buttons only, 2026-12-07) */
void pad_record(uint32_t human, const uint8_t sticks[4], double now, int focused);
/* the sticks' positions the script has set so far; 0 until a stick step ran */
int pad_script_sticks(uint8_t sticks[4]);
/* recording from the start (EP_RECORD=1, the port's --record switch): the first
 * pad_record call opens recording_N.txt as F9 would, with a header line
 * "# from start: <pad_script_record_header()>" naming the settings the start
 * depends on ("skip_logos=1"); a replay reads them with pad_script_header_int */
extern const char *(*pad_script_record_header)(void);
/* a "key=N" from the EP_PAD_SCRIPT file's header lines (# ...), or def; callable
 * before pad_script_init (the port applies them while starting up) */
int pad_script_header_int(const char *key, int def);
/* the settings line a recording starts with ("improved_menus=1"): set by the game (main.c) */
extern const char *(*pad_script_record_settings)(void);
extern void (*pad_script_on_exit)(void);            /* runs before an "exit" step ends the program */
extern void (*pad_script_on_ff)(void);              /* an "ff" step: toggle fast forward */
extern void (*pad_script_on_toggle)(void);          /* a "toggle" step: the port's test switch */
extern void (*pad_script_on_poke)(uint32_t addr, uint8_t value);   /* a "poke=addr;value" step: write game RAM */
/* the script clock in seconds (default: host_seconds, the game clock). Best:
 * emulated frames / 60, so stalls, fast forward and loading speed do not shift
 * presses against the game's own frame-counted menus and animations. Pass the
 * same clock as `now` to pad_record / pad_script_buttons. */
extern double (*pad_script_clock)(void);
extern volatile int g_shot_request;                 /* set: the renderer saves a screenshot */
extern volatile int g_gsdump_request;               /* set by a "gsdump" step: the port writes a GS dump */
extern volatile int g_ram_request;                  /* set by a "ram" step: the port saves EE RAM */
extern volatile int g_record_shot;                  /* set by F12: a "shot" step in a recording */
