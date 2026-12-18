/* The Jukebox screen (jukebox.c; docs/SOUNDTRACK.md): opened from the title menu's Jukebox
 * entry, drawn by the port over the running title screen (overlay.cpp), the game's buttons
 * kept from the game while it is open. */
#ifndef EP_JUKEBOX_H
#define EP_JUKEBOX_H
#include <stdint.h>
#include "menu_art.h"
#ifdef __cplusplus
extern "C" {
#endif

int jukebox_page_is_open(void);
unsigned jukebox_page_opened(void);         /* counts openings (the overlay prepares once each) */
long jukebox_page_frames(void);             /* 60 Hz frames since it opened */
void jukebox_page_close(int sound);         /* sound: the game's cancel sound */
/* the PS2 buttons read for the game (iop_pad.c): 1 = the page has them (the game gets none) */
int jukebox_page_pad(uint16_t buttons);
/* the header word in the style of the player's OPTIONS sprite (frame: sys010), JBH_WORD_W x
 * JBH_H R G B A (straight alpha); 0 when the sprite is not there */
int jukebox_header_word_rgba(const MenuTex *frame, MenuTex *out);
float jukebox_header_word_x(void);          /* where the word goes (640 x 448 screen) */
float jukebox_header_word_y(void);          /* below the banner's top */

#ifdef __cplusplus
}
#endif
#endif
