/* Hardware register addresses and the hooks between hw.c and the device
 * modules (GS, VIF, SIF/IOP). */
#ifndef EP_HW_H
#define EP_HW_H

#include "runtime.h"

#define INTC_STAT 0x1000F000u
#define INTC_MASK 0x1000F010u
#define D_CTRL 0x1000E000u
#define D_STAT 0x1000E010u
#define D_PCR 0x1000E020u

/* DMAC channel register offsets */
#define D_CHCR 0x00
#define D_MADR 0x10
#define D_QWC 0x20
#define D_TADR 0x30
#define D_ASR0 0x40
#define D_ASR1 0x50
#define D_SADR 0x80

enum { DMA_VIF0, DMA_VIF1, DMA_GIF, DMA_FROMIPU, DMA_TOIPU, DMA_SIF0, DMA_SIF1, DMA_SIF2,
       DMA_FROMSPR, DMA_TOSPR };

/* INTC causes */
enum { INTC_GS = 0, INTC_SBUS = 1, INTC_VBLANK_S = 2, INTC_VBLANK_E = 3, INTC_VIF0 = 4,
       INTC_VIF1 = 5, INTC_VU0 = 6, INTC_VU1 = 7, INTC_IPU = 8, INTC_TIM0 = 9, INTC_TIM1 = 10,
       INTC_TIM2 = 11, INTC_TIM3 = 12, INTC_SFIFO = 13, INTC_VU0WD = 14 };

typedef void (*DmaHandler)(int ch);
extern DmaHandler dma_handlers[10];
uint32_t *dma_reg(int ch, int off);
void dma_complete(int ch);

extern uint32_t g_intc_stat, g_intc_mask;
extern uint64_t g_vsync_count;
double hw_next_event(void);

uint32_t sif_read(uint32_t a);
void sif_write(uint32_t a, uint32_t v);
int sif_dma_stat(int id);
int sif_set_dma(uint32_t list, int count);
int sif_set_reg(uint32_t reg, uint32_t value);
uint32_t sif_get_reg(uint32_t reg);
void sif_init(void);

void hw_set_intc(int cause);

/* the IPU (ipu.c) */
void ipu_init(void);
uint64_t ipu_read64(uint32_t off);
void ipu_write64(uint32_t off, uint64_t v);
void ipu_fifo_write(const uint32_t *q);
void ipu_fifo_read(uint32_t *q);
extern uint32_t gs_imr;
extern void (*gs_crt_hook)(uint32_t interlace, uint32_t mode, uint32_t ffmd);

extern int (*hw_read_hook)(uint32_t a, uint32_t *v);
extern int (*hw_write_hook)(uint32_t a, uint32_t v);
extern void (*fifo_hook)(uint32_t a, U128 v);
extern void (*gs_priv_hook)(uint32_t off, uint64_t v);
uint64_t hw_gs_priv64(uint32_t off);
void hw_gs_csr_set(uint32_t bits);
void hw_raise_intc_later(int cause, double delay);
extern void (*vsync_hook)(void);
extern void (*vblank_sync_hook)(void);    /* at each vblank, before its interrupts (gfx.c) */
extern void (*hw_poll_hook)(double now);   /* called by hw_update */
extern double (*hw_next_hook)(void);       /* the device's next event time (or a large value) */

extern uint8_t g_vu0_code[0x1000];
extern uint8_t g_vu1_data[0x4000];
extern uint8_t g_vu1_code[0x4000];

#endif
