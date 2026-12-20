/* SIF and the high-level IOP: RPC servers plug in here. */
#ifndef EP_SIF_H
#define EP_SIF_H

#include "runtime.h"

#define IOP_RAM_SIZE 0x00200000u
#define IOP_RAM_MASK 0x001FFFFFu
#define IOP_PAD_ACT_BASE 0x00008000u   /* padman's actuator buffers (iop_pad.c), 8 x 0x40 */
extern uint8_t g_iop_ram[IOP_RAM_SIZE];

typedef struct SifRpcCall {
    uint32_t fno;           /* the function number the EE asked for */
    uint8_t *in;            /* what the EE sent (in the server's IOP buffer) */
    uint32_t in_size;
    uint8_t *out;           /* the EE's receive buffer (host pointer), or NULL */
    uint32_t out_size;
    uint32_t out_addr;      /* the same, as an EE address */
} SifRpcCall;

typedef void (*SifRpcHandler)(SifRpcCall *call);

void sif_register_server(uint32_t sid, const char *name, SifRpcHandler fn);
void sif_interrupt_done(void);
void sif_send_cmd(uint32_t cid, uint32_t opt, const uint32_t *words, int nwords);
void sif_update(void);
double sif_next_event(void);

/* iop_servers.c: registers every HLE server */
void iop_servers_init(void);

#endif
