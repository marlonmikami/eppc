/* The settings menu (overlay.cpp, Dear ImGui): C interface. */
#ifndef EP_OVERLAY_H
#define EP_OVERLAY_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

int overlay_init(void *hwnd, void *device, void *context);   /* after the Direct3D 11 presenter */
int overlay_active(void);                                    /* the menu is open (the game is paused) */
void overlay_set_open(int on);
int overlay_wndproc(void *hwnd, unsigned msg, uintptr_t wparam, intptr_t lparam);   /* 1: handled */
void overlay_first_start(void);            /* the question of a new player's first title screen; once a vblank */
void overlay_poll_pad(void);                                 /* Back + Start opens / closes */
void overlay_draw(void *rtv, int width, int height);         /* the menu (or the FPS counter) over the picture */
int overlay_over_picture(void);                              /* a movie subtitle is in the picture: the FPS counter still over the window */
int overlay_visible(void);                                   /* overlay_draw has something to draw */
/* the menu inside the game's picture, before a shader preset (owner, 2026-12-15: the menu
 * through the CRT shader like the game): overlay_menu_in_picture says whether to this frame;
 * overlay_draw_in_picture draws it into a picture-sized target (w x h texels) laid out as a
 * lw x lh screen (the picture's shape), the picture shown at wx, wy, ww x wh in the window
 * (mouse positions are mapped from there) */
int overlay_menu_in_picture(void);
int overlay_menu_styled(void);      /* in the game's own look (menu_art.c): always inside the picture */
/* nw: the picture's native width (the game's look is laid out in the game's own pixels) */
void overlay_draw_in_picture(void *rtv, int w, int h, int lw, int lh, int nw, int wx, int wy, int ww, int wh);
void overlay_toast(const char *text, double seconds);        /* a short note in the corner ("Screenshot saved") */
/* tests (pad script "menu" step): open the menu and show each page in turn */
void overlay_tour_start(void);
int overlay_tour_frame(void);   /* before each menu frame: >= 0 = capture this frame as shot N */

#ifdef __cplusplus
}
#endif
#endif
