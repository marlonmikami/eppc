/* VIF1 and the DMA chains that feed it and the GIF. */
#ifndef EP_VIF_H
#define EP_VIF_H

#include <stdint.h>

void vif1_reset(void);
void vif1_write(const uint32_t *q, uint32_t qwc);     /* quadwords into the VIF1 FIFO */
uint32_t vif1_top(void);
uint32_t vif1_itop(void);

/* walk a DMA transfer (normal or source chain) and hand its data to sink;
 * vif: send the tags' upper 64 bits when CHCR.TTE is set */
void dma_run_chain(uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr, int vif,
                   void (*sink)(const uint32_t *q, uint32_t qwc));

/* provided by the runtime: EE RAM and scratchpad */
const uint8_t *dma_ram_base(void);
const uint8_t *dma_spr_base(void);

#endif
