#ifndef EP_GIF_H
#define EP_GIF_H

#include <stdint.h>

void gif_reset(void);
/* feed qwc quadwords to a path (1, 2 or 3); returns the quadwords consumed,
 * which is fewer than qwc only when a packet with EOP ended early */
uint32_t gif_transfer(int path, const void *data, uint32_t qwc);
/* set: called with what every gif_transfer consumed (the GS dump writer) */
extern void (*gif_record_hook)(int path, const void *data, uint32_t qwc);
int gif_path_idle(int path);

#endif
