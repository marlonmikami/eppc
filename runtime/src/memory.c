/* Guest memory outside main RAM: the scratchpad, VU memory and the
 * hardware registers. Main RAM itself is reached inline (ps2cpu.h). */
#include <stdlib.h>
#include "runtime.h"

uint8_t *g_ram;
uint8_t g_spr[0x4000];
uint8_t g_vu0_data[0x1000];
uint8_t g_vu0_code[0x1000];
uint8_t g_vu1_data[0x4000];
uint8_t g_vu1_code[0x4000];

void mem_init(void) {
    g_ram = (uint8_t *)calloc(1, 0x02000000);
    if (!g_ram) ep_fatal("cannot allocate 32 MB of EE RAM");
}

/* called before the EE touches VU1 memory: with the graphics feed thread
 * (EP_ASYNC_GS) VU1 work queued earlier must be done first, as on the console
 * where the EE's access comes after it (gfx.c) */
void (*mem_vu1_access_hook)(void);

/* where a non-RAM address lives: a host pointer for plain memory, or NULL
 * for a register the hardware module handles */
static uint8_t *plain(uint32_t a, unsigned size) {
    (void)size;
    if ((a >> 28) == 7) return g_spr + (a & 0x3FFF);
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x11000000 && p < 0x11001000) return g_vu0_code + (p & 0xFFF);
    if (p >= 0x11004000 && p < 0x11005000) return g_vu0_data + (p & 0xFFF);
    if (p >= 0x11008000 && p < 0x11010000) {
        if (mem_vu1_access_hook) mem_vu1_access_hook();
        return p < 0x1100C000 ? g_vu1_code + (p & 0x3FFF) : g_vu1_data + (p & 0x3FFF);
    }
    if (p >= 0x1FC00000 && p < 0x20000000) {
        static uint8_t bios_stub[16];
        memset(bios_stub, 0, sizeof bios_stub);
        return bios_stub;   /* the BIOS ROM: reads as zero */
    }
    return NULL;
}

static int is_hw(uint32_t a) {
    uint32_t p = a & 0x1FFFFFFFu;
    return (p >= 0x10000000 && p < 0x11000000) || (p >= 0x12000000 && p < 0x13000000);
}

_Noreturn static void bad(const char *what, uint32_t a) {
    Cpu *c = kernel_current_cpu();
    ep_fatal("%s at unmapped address %08x (ra=%08x)", what, a, c ? c->r[31].uw[0] : 0);
}

#define SLOW_RD(bits, T)                                                       \
    T mem_read##bits##_slow(uint32_t a) {                                      \
        uint8_t *p = plain(a, bits / 8);                                       \
        if (p) { T v; memcpy(&v, p, sizeof v); return v; }                     \
        if (is_hw(a)) {                                                        \
            if (bits == 64) return (T)hw_read64(a & ~7u);                      \
            uint32_t w = hw_read32(a & ~3u);                                   \
            return (T)(w >> ((a & 3) * 8));                                    \
        }                                                                      \
        bad("read" #bits, a);                                                  \
    }
SLOW_RD(8, uint8_t)
SLOW_RD(16, uint16_t)
SLOW_RD(32, uint32_t)
SLOW_RD(64, uint64_t)

U128 mem_read128_slow(uint32_t a) {
    uint8_t *p = plain(a, 16);
    if (p) { U128 v; memcpy(&v, p, 16); return v; }
    if (is_hw(a)) return hw_read128(a);
    bad("read128", a);
}

#define SLOW_WR(bits, T)                                                       \
    void mem_write##bits##_slow(uint32_t a, T v) {                             \
        uint8_t *p = plain(a, bits / 8);                                       \
        if (p) { memcpy(p, &v, sizeof v); return; }                            \
        if (is_hw(a)) {                                                        \
            if (bits == 64) { hw_write64(a & ~7u, (uint64_t)v); return; }      \
            if (bits == 32) { hw_write32(a, (uint32_t)v); return; }            \
            uint32_t sh = (a & 3) * 8, m = (bits == 8 ? 0xFFu : 0xFFFFu) << sh; \
            uint32_t w = hw_read32(a & ~3u);                                   \
            hw_write32(a & ~3u, (w & ~m) | (((uint32_t)v << sh) & m));         \
            return;                                                            \
        }                                                                      \
        bad("write" #bits, a);                                                 \
    }
SLOW_WR(8, uint8_t)
SLOW_WR(16, uint16_t)
SLOW_WR(32, uint32_t)
SLOW_WR(64, uint64_t)

void mem_write128_slow(uint32_t a, U128 v) {
    uint8_t *p = plain(a, 16);
    if (p) { memcpy(p, &v, 16); return; }
    if (is_hw(a)) { hw_write128(a, v); return; }
    bad("write128", a);
}
