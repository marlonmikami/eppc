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
void overlay_poll_pad(void);                                 /* Back + Start opens / closes */
void overlay_draw(void *rtv, int width, int height);         /* the menu (or the FPS counter) over the picture */
int overlay_visible(void);                                   /* overlay_draw has something to draw */
void overlay_toast(const char *text, double seconds);        /* a short note in the corner ("Screenshot saved") */
/* tests (pad script "menu" step): open the menu and show each page in turn */
void overlay_tour_start(void);
int overlay_tour_frame(void);   /* before each menu frame: >= 0 = capture this frame as shot N */

#ifdef __cplusplus
}
#endif
#endif
