/* Button mapping (controls.c): game.ini [Controls] -> PS2 buttons. */
#ifndef EP_CONTROLS_H
#define EP_CONTROLS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* cross circle square triangle L1 R1 L2 R2 start select up down left right, then the
 * port's own actions (not PS2 buttons): fast forward, the FPS counter */
enum { CTL_FF = 14, CTL_FPS = 15, CTL_COUNT = 16 };

void controls_load(void);
uint16_t controls_from_pad(unsigned xinput_buttons, unsigned lt, unsigned rt);   /* PS2 bits, 1 = pressed */
uint16_t controls_from_keys(int (*down)(int vk));
int controls_pad_uses(const char *name);         /* a PS2 button is mapped to this controller button */
int controls_pad_down(int c, unsigned xinput_buttons, unsigned lt, unsigned rt);   /* c's controller button is down */
int controls_key_down(int c, int (*down)(int vk));                                /* c's key is down */

/* for the settings menu */
const char *controls_label(int c);               /* "Cross", ... */
const char *controls_pad_name(int c);            /* "A", "" = none */
int controls_key(int c);                         /* virtual key, 0 = none */
const char *controls_key_name(int vk);
int controls_key_from_name(const char *name);
const char *controls_pad_pressed(unsigned xinput_buttons, unsigned lt, unsigned rt);
void controls_set_pad(int c, const char *name);  /* also writes game.ini */
void controls_set_key(int c, int vk);
void controls_reset(void);

#ifdef __cplusplus
}
#endif
#endif
