/* VIF1 and the DMA chains that feed it and the GIF. */
#ifndef EP_VIF_H
#define EP_VIF_H

#include <stdint.h>

void vif1_reset(void);
void vif1_write(const uint32_t *q, uint32_t qwc);     /* quadwords into the VIF1 FIFO */
uint32_t vif1_top(void);
uint32_t vif1_itop(void);

/* walk a DMA transfer (normal or source chain) and hand its data to sink;
 * vif: send the tags' upper 64 bits when CHCR.TTE is set. On return, *end_tadr
 * and *end_madr (if not NULL) hold the registers as the hardware leaves them:
 * a chain that stops on an end tag (or a ret with an empty stack) leaves TADR
 * on that tag, so a game that restarts the channel without setting TADR
 * ("continue the chain") moves nothing more; refe leaves TADR past the tag; an
 * IRQ stop leaves it on the next tag (as PCSX2's DMAC). Eternal Poison does
 * that restart every frame: with TADR left at the chain's start it drew every
 * battle-map frame twice (2026-12-07). */
void dma_run_chain(uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr, int vif,
                   void (*sink)(const uint32_t *q, uint32_t qwc), uint32_t *end_tadr, uint32_t *end_madr);

/* provided by the runtime: EE RAM and scratchpad */
const uint8_t *dma_ram_base(void);
const uint8_t *dma_spr_base(void);

#endif
