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
       B_L2, B_R2, B_L1, B_R1, B_TRIANGLE, B_CIRCLE, B_CROSS, B_SQUARE };

void pad_script_init(void);                         /* reads EP_PAD_SCRIPT, hooks the log */
uint16_t pad_script_buttons(double now);            /* the script's buttons at game time `now` */
void pad_record(uint16_t human, double now, int focused);   /* F9 recording */
extern void (*pad_script_on_exit)(void);            /* runs before an "exit" step ends the program */
extern void (*pad_script_on_ff)(void);              /* an "ff" step: toggle fast forward */
/* the script clock in seconds (default: host_seconds, the game clock). Best:
 * emulated frames / 60, so stalls, fast forward and loading speed do not shift
 * presses against the game's own frame-counted menus and animations. Pass the
 * same clock as `now` to pad_record / pad_script_buttons. */
extern double (*pad_script_clock)(void);
extern volatile int g_shot_request;                 /* set: the renderer saves a screenshot */
extern volatile int g_gsdump_request;               /* set by a "gsdump" step: the port writes a GS dump */
extern volatile int g_ram_request;                  /* set by a "ram" step: the port saves EE RAM */
extern volatile int g_record_shot;                  /* set by F12: a "shot" step in a recording */
