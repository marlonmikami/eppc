/* Movies (movie.c): which one plays, its picture's pace, fast forward held, its subtitles */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

void movie_file(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n);   /* a game file loaded (iop_ezmidi.c) */
void movie_sound(const char *path, int slot);   /* a stream starts on a slot (iop_ezmidi.c) */
void movie_vblank(void);                    /* game thread, each vblank */
int movie_playing(void);                    /* the number in sNN, or 0 */
int movie_holds_speed(void);                /* fast forward waits until the movie is over */
int fast_forward_running(void);             /* fast forward on and not held (main.c) */
void fast_forward_apply(void);
const char *movie_subtitle(void);           /* the line on screen ('\n' between its rows), or NULL */
float movie_subtitle_alpha(void);           /* how far it has faded in, 0 to 1 */
/* code patch movie_pace (config/code_patches.txt) */
uint32_t movie_wait_lines(uint32_t lines);
uint32_t movie_next_mark(uint32_t last, uint32_t now, uint32_t lines);
#ifdef __cplusplus
}
#endif
