/* The Gallery screen's frame and the Load / save screen's header (gallery.c, drawn by
 * overlay.cpp draw_gallery, draw_card_header). */
#ifndef EP_GALLERY_H
#define EP_GALLERY_H
#ifdef __cplusplus
extern "C" {
#endif

/* the frame to draw now: 0 none; else *frames since its page first showed and *dark, how
 * far the game's black fade covers the screen (0..1) */
int gallery_frame(long *frames, float *dark);
/* the Load / save header to draw now: 0 none; else *frames since its banner began sliding in,
 * *save 1 for SAVE, 0 for LOAD */
int card_header_frame(long *frames, int *save);
/* the Options screen's prompt bar to draw now: 0 none; else *frames since it began sliding in */
int options_bar_frame(long *frames);

#ifdef __cplusplus
}
#endif
#endif
