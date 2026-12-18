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

/* the game's fades (GS dumps of the OPTIONS screen opening and closing, 2026-12-18): to black
 * over 30 frames after the press, black until frame 33, the screen in from frame 34; back:
 * the screen to black in 16 frames, then the title rebuilds itself from black (here: a fade
 * from black over 64 frames). [General] fast_menu_transitions: none of them */
#define JB_OPEN_BLACK   30
#define JB_OPEN_START   33
#define JB_CLOSE_BLACK  16
#define JB_CLOSE_REVEAL 64

int jukebox_page_is_open(void);
/* the buttons held now are not the screen's until released (the settings menu just closed) */
void jukebox_page_hold(void);
unsigned jukebox_page_opened(void);         /* counts openings (the overlay prepares once each) */
long jukebox_page_frames(void);             /* 60 Hz frames since it opened */
void jukebox_page_close(int sound);         /* sound: the game's cancel sound (and its fades) */
long jukebox_page_closing(void);            /* 60 Hz frames since it began to close, -1: not closing */
int jukebox_page_fast(void);                /* [General] fast_menu_transitions (no fades) */
/* the PS2 buttons read for the game (iop_pad.c): 1 = the page has them (the game gets none) */
int jukebox_page_pad(uint16_t buttons);
/* the header word in the style of the player's OPTIONS sprite (frame: sys010), JBH_WORD_W x
 * JBH_H R G B A (straight alpha); 0 when the sprite is not there */
int jukebox_header_word_rgba(const MenuTex *frame, MenuTex *out);
/* the song list (jukebox.c): count, rows shown, the chosen row, the first row shown, a row's
 * album track ("1-02", "" for files not matched yet) and title */
int jukebox_list_count(void);
int jukebox_list_rows(void);
int jukebox_list_cursor(void);
int jukebox_list_top(void);
const char *jukebox_list_track(int i);
const char *jukebox_list_title(int i);
int jukebox_list_playing(void);             /* the row playing, -1: none */
int jukebox_list_paused(void);              /* the song playing is paused (Square) */
float jukebox_header_word_x(void);          /* where the word goes (640 x 448 screen) */
float jukebox_header_word_y(void);          /* below the banner's top */

#ifdef __cplusplus
}
#endif
#endif
