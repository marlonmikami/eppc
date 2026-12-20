/* The player's game controller (host_pad.c): one XInput-shaped state for the game
 * (iop_pad.c) and the settings menu (overlay.cpp), whatever the controller is. */
#ifndef EP_HOST_PAD_H
#define EP_HOST_PAD_H
#include <windows.h>
#include <xinput.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The controller's state as XInput reports it (buttons, 0..255 triggers, sticks with
 * up = positive). Returns 1 when a controller is connected, else 0 with *g zeroed.
 * Always 0 in scripted runs (EP_PAD_SCRIPT): tests ignore live input. */
int host_pad_read(XINPUT_GAMEPAD *g);

/* What the controller in use is (for the button prompts' Auto): HOST_PAD_NONE when none
 * is connected (or in a scripted run); without SDL3.dll an XInput controller is XBOX. */
enum { HOST_PAD_NONE, HOST_PAD_XBOX, HOST_PAD_PLAYSTATION, HOST_PAD_NINTENDO, HOST_PAD_OTHER };
int host_pad_kind(void);

/* The controller's motors, as a DualShock 2's: the small one on / off, the big one
 * 0-255 (0, 0: stop). Each call lasts 150 ms, so the game repeats it while it
 * vibrates. Nothing in scripted runs or with [Controls] vibration off. */
void host_pad_rumble(int small_on, int big);

#ifdef __cplusplus
}
#endif
#endif
