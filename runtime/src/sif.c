/* SIF: the EE's link to the IOP.
 *
 * First version: the registers and the DMA syscalls are modelled as storage
 * and every transfer is logged, so the boot log shows the protocol the game
 * speaks. The IOP side (command and RPC servers) is built on top of this.
 */
#include "runtime.h"
#include "hw.h"

static uint32_t g_sif_regs[0x70 / 4];      /* 0x1000F200 .. 0x1000F26F */
static uint32_t g_sif_sreg[32];             /* the software registers (SifSetReg) */
static uint32_t g_sif_ctrl_regs[8];         /* 0x80000000+n: SIF_REG_* */
static int g_dma_id;

uint32_t sif_read(uint32_t a) {
    return g_sif_regs[(a - 0x1000F200) >> 2];
}

void sif_write(uint32_t a, uint32_t v) {
    uint32_t k = (a - 0x1000F200) >> 2;
    switch (a) {
    case 0x1000F230:            /* SMFLG: EE writes 1s to clear */
        g_sif_regs[k] &= ~v;
        break;
    case 0x1000F220:            /* MSFLG: EE writes 1s to set */
        g_sif_regs[k] |= v;
        break;
    default:
        g_sif_regs[k] = v;
        break;
    }
    ep_log("sif", "write %08x = %08x", a, v);
}

int sif_set_dma(uint32_t list, int count) {
    for (int n = 0; n < count; n++) {
        uint32_t t = list + (uint32_t)n * 16;
        ep_log("sif", "SifSetDma[%d]: src %08x -> iop %08x, %u bytes, attr %x", n, ld32(t), ld32(t + 4),
               ld32(t + 8), ld32(t + 12));
    }
    return ++g_dma_id;
}

int sif_dma_stat(int id) {
    (void)id;
    return -1;      /* finished */
}

int sif_set_reg(uint32_t reg, uint32_t value) {
    ep_log("sif", "SifSetReg(%08x, %08x)", reg, value);
    if (reg & 0x80000000u) g_sif_ctrl_regs[reg & 7] = value;
    else if (reg < 32) g_sif_sreg[reg] = value;
    return 0;
}

uint32_t sif_get_reg(uint32_t reg) {
    uint32_t v = 0;
    if (reg & 0x80000000u) v = g_sif_ctrl_regs[reg & 7];
    else if (reg < 32) v = g_sif_sreg[reg];
    else if (reg == 4) v = g_sif_regs[(0x1000F230 - 0x1000F200) >> 2];
    ep_log("sif", "SifGetReg(%08x) = %08x", reg, v);
    return v;
}

void sif_init(void) {}
