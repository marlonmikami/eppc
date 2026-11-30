/* VU1: microprogram interpreter. Its memories live in memory.c. */
#ifndef EP_VU1_H
#define EP_VU1_H

#include <stdint.h>

extern uint8_t g_vu1_data[0x4000];
extern uint8_t g_vu1_code[0x4000];

void vu1_reset(void);
void vu1_run(uint32_t addr);      /* byte address in micro memory; runs to the E bit */
uint32_t vu1_tpc(void);           /* where the last program stopped (for MSCNT) */
uint64_t vu1_steps(void);

#endif
