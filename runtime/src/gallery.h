/* The Gallery screen's frame (gallery.c, drawn by overlay.cpp draw_gallery). */
#ifndef EP_GALLERY_H
#define EP_GALLERY_H
#ifdef __cplusplus
extern "C" {
#endif

/* the frame to draw now: 0 none; else *frames since its page first showed and *dark, how
 * far the game's black fade covers the screen (0..1) */
int gallery_frame(long *frames, float *dark);

#ifdef __cplusplus
}
#endif
#endif
