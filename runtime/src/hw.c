/* The EE's hardware registers: timers, INTC, DMAC, the GS privileged
 * registers, SIF and the FIFOs.
 *
 * Unknown registers behave as plain storage and are logged once each, so the
 * log shows what the game touches that is not modelled yet.
 */
#include <stdlib.h>
#include "runtime.h"
#include "hw.h"
#include "sif.h"
void pad_vsync(void);

static uint32_t g_ee_regs[0x10000 / 4];    /* 0x10000000 .. 0x1000FFFF */
static uint32_t g_gs_priv[0x2000 / 4];     /* 0x12000000 .. 0x12001FFF, 64-bit regs */
static uint8_t g_logged[0x10000 / 4];

#define EE(a) g_ee_regs[((a) & 0xFFFF) >> 2]

/* ---- timers: counts derived from host time ---------------------------- */
#define BUSCLK 147456000.0
#define HBLANK_HZ 15734.0
static double t_base[4];
static uint32_t t_start[4];

static double timer_rate(uint32_t mode) {
    switch (mode & 3) {
    case 0: return BUSCLK;
    case 1: return BUSCLK / 16;
    case 2: return BUSCLK / 256;
    default: return HBLANK_HZ;
    }
}
static uint32_t timer_base(int n) { return 0x10000000u + (uint32_t)n * 0x800; }
static uint32_t timer_count(int n) {
    uint32_t mode = EE(timer_base(n) + 0x10);
    if (!(mode & 0x80)) return t_start[n];            /* CUE: counting disabled */
    double ticks = (host_seconds() - t_base[n]) * timer_rate(mode);
    return (t_start[n] + (uint32_t)(uint64_t)ticks) & 0xFFFF;
}

/* ---- INTC ---------------------------------------------------------------- */
uint32_t g_intc_stat, g_intc_mask;

void hw_set_intc(int cause) {
    g_intc_stat |= 1u << cause;
}

/* ---- DMAC ---------------------------------------------------------------- */
static const uint32_t dma_base[10] = {
    0x10008000, 0x10009000, 0x1000A000, 0x1000B000, 0x1000B400,
    0x1000C000, 0x1000C400, 0x1000C800, 0x1000D000, 0x1000D400,
};
static const char *dma_name[10] = {"VIF0", "VIF1", "GIF", "fromIPU", "toIPU",
                                   "SIF0", "SIF1", "SIF2", "fromSPR", "toSPR"};

static int dma_channel(uint32_t a) {
    for (int k = 0; k < 10; k++)
        if ((a & 0xFFFFFF00u) == dma_base[k]) return k;
    return -1;
}

uint32_t *dma_reg(int ch, int off) { return &EE(dma_base[ch] + off); }

static uint8_t *dma_mem(uint32_t addr) {
    /* bit 31 of MADR/TADR selects the scratchpad */
    if (addr & 0x80000000u) return g_spr + (addr & 0x3FF0);
    return g_ram + (addr & 0x01FFFFF0u);
}

void dma_complete(int ch) {
    *dma_reg(ch, D_CHCR) &= ~0x100u;
    EE(D_STAT) |= 1u << ch;
    if ((EE(D_STAT) >> 16) & (1u << ch)) kernel_raise_dmac(ch);
}

/* the scratchpad channels move data at once (normal mode; the game's use of
 * chain mode, if any, shows up as a fatal error to model it then) */
static void dma_spr(int ch) {
    uint32_t chcr = *dma_reg(ch, D_CHCR);
    uint32_t madr = *dma_reg(ch, D_MADR), qwc = *dma_reg(ch, D_QWC) & 0xFFFF;
    uint32_t sadr = *dma_reg(ch, D_SADR) & 0x3FF0;
    if (((chcr >> 2) & 3) != 0)
        ep_fatal("%s DMA in mode %u (chcr=%08x) not modelled", dma_name[ch], (chcr >> 2) & 3, chcr);
    for (uint32_t q = 0; q < qwc; q++) {
        uint8_t *ram = dma_mem(madr);
        if (ch == 9) memcpy(g_spr + sadr, ram, 16);
        else memcpy(ram, g_spr + sadr, 16);
        madr += 16;
        sadr = (sadr + 16) & 0x3FF0;
    }
    *dma_reg(ch, D_MADR) = madr;
    *dma_reg(ch, D_SADR) = sadr;
    *dma_reg(ch, D_QWC) = 0;
    dma_complete(ch);
}

static void dma_start(int ch) {
    if (ch == 8 || ch == 9) { dma_spr(ch); return; }
    if (dma_handlers[ch]) { dma_handlers[ch](ch); return; }
    static int warned[10];
    if (!warned[ch]++)
        ep_log("dma", "%s DMA started (chcr=%08x madr=%08x qwc=%x tadr=%08x): not modelled, completing at once",
               dma_name[ch], *dma_reg(ch, D_CHCR), *dma_reg(ch, D_MADR), *dma_reg(ch, D_QWC), *dma_reg(ch, D_TADR));
    dma_complete(ch);
}

DmaHandler dma_handlers[10];

/* ---- GS privileged registers -------------------------------------------- */
static uint32_t gs_csr_read(void) {
    uint32_t csr = g_gs_priv[(0x1000 >> 2)];
    /* FIELD (bit 13) alternates every vsync; the vsync bit (3) is sticky */
    if (g_vsync_count & 1) csr |= 0x2000; else csr &= ~0x2000u;
    return csr | 0x00000000;
}

/* ---- reads and writes ------------------------------------------------------ */
static void log_once(const char *what, uint32_t a, uint32_t v) {
    uint32_t k = (a & 0xFFFF) >> 2;
    if (!g_log_io || g_logged[k]) return;
    g_logged[k] = 1;
    ep_log("hw", "%s %08x = %08x (not modelled)", what, a, v);
}

uint32_t hw_read32(uint32_t a) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FFF;
        if (off == 0x1000) return gs_csr_read();
        return g_gs_priv[off >> 2];
    }
    switch (p) {
    case 0x10000000: case 0x10000800: case 0x10001000: case 0x10001800:
        return timer_count((int)((p - 0x10000000) >> 11));
    case INTC_STAT: return g_intc_stat;
    case INTC_MASK: return g_intc_mask;
    case 0x1000F520: return EE(0x1000F520);       /* D_ENABLER */
    default: break;
    }
    if (p >= 0x1000F200 && p < 0x1000F270) return sif_read(p);
    if (hw_read_hook) { uint32_t v; if (hw_read_hook(p, &v)) return v; }
    int ch = dma_channel(p);
    if (ch >= 0 || (p >= D_CTRL && p <= 0x1000E060)) return EE(p);
    log_once("read", p, EE(p));
    return EE(p);
}

void hw_write32(uint32_t a, uint32_t v) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FFF;
        if (off == 0x1000) {
            /* CSR: writing 1 to the event bits clears them; bit 9 resets */
            g_gs_priv[off >> 2] &= ~(v & 0x1F);
            return;
        }
        g_gs_priv[off >> 2] = v;
        if (gs_priv_hook) gs_priv_hook(off, v);
        return;
    }
    if ((p & 0xFFFFE7CF) == 0x10000000 && p < 0x10002000) {
        int n = (int)((p - 0x10000000) >> 11);
        uint32_t reg = p & 0x7F0;
        if (reg == 0x00) { t_start[n] = v & 0xFFFF; t_base[n] = host_seconds(); }
        if (reg == 0x10) {
            t_start[n] = timer_count(n); t_base[n] = host_seconds();
            EE(p) = v & ~0xC00u;      /* the equal/overflow flags clear on write 1 */
            return;
        }
        EE(p) = v;
        return;
    }
    switch (p) {
    case INTC_STAT: g_intc_stat &= ~v; return;
    case INTC_MASK: g_intc_mask ^= v; return;
    case D_STAT: {
        uint32_t s = EE(D_STAT);
        s &= ~(v & 0xFFFF);               /* clear status bits */
        s ^= v & 0xFFFF0000u;             /* toggle mask bits */
        EE(D_STAT) = s;
        return;
    }
    case 0x1000F590: EE(0x1000F520) = v; EE(p) = v; return;   /* D_ENABLEW mirrors to R */
    case 0x1000F180:                                          /* KPUTCHAR */
        if (v) { static char line[256]; static int n;
            if (v == '\n' || n == 255) { line[n] = 0; ep_log("ee", "%s", line); n = 0; }
            else line[n++] = (char)v; }
        return;
    default: break;
    }
    if (p >= 0x1000F200 && p < 0x1000F270) { sif_write(p, v); return; }
    if (hw_write_hook && hw_write_hook(p, v)) return;
    int ch = dma_channel(p);
    if (ch >= 0) {
        EE(p) = v;
        if ((p & 0xFF) == D_CHCR && (v & 0x100)) dma_start(ch);
        return;
    }
    if (p >= D_CTRL && p <= 0x1000E060) { EE(p) = v; return; }
    log_once("write", p, v);
    EE(p) = v;
}

uint64_t hw_read64(uint32_t a) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FF8;
        uint64_t lo = off == 0x1000 ? gs_csr_read() : g_gs_priv[off >> 2];
        return lo | ((uint64_t)g_gs_priv[(off >> 2) + 1] << 32);
    }
    return hw_read32(p) | ((uint64_t)hw_read32(p + 4) << 32);
}

void hw_write64(uint32_t a, uint64_t v) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FF8;
        if (off == 0x1000) { hw_write32(p, (uint32_t)v); return; }
        g_gs_priv[off >> 2] = (uint32_t)v;
        g_gs_priv[(off >> 2) + 1] = (uint32_t)(v >> 32);
        if (gs_priv_hook) gs_priv_hook(off, (uint32_t)v);
        return;
    }
    hw_write32(p, (uint32_t)v);
    hw_write32(p + 4, (uint32_t)(v >> 32));
}

void hw_write128(uint32_t a, U128 v) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x10004000 && p < 0x10008000) {     /* VIF0/VIF1/GIF/IPU FIFOs */
        if (fifo_hook) { fifo_hook(p, v); return; }
        log_once("fifo write", p, v.uw[0]);
        return;
    }
    hw_write64(p, v.ud[0]);
    hw_write64(p + 8, v.ud[1]);
}

U128 hw_read128(uint32_t a) {
    U128 r;
    r.ud[0] = hw_read64(a);
    r.ud[1] = hw_read64(a + 8);
    return r;
}

uint64_t g_vsync_count;
static double g_next_vsync;

void hw_init(void) {
    g_next_vsync = host_seconds() + 1.0 / 59.94;
    EE(0x1000F520) = 0x1201;
    /* timer 3 belongs to the kernel's alarms; its compare interrupt already on
     * tells the SDK's InitAlarm that the alarm patch is installed, so it does
     * not copy its kernel-mode alarm code (the HLE kernel has SetAlarm) */
    EE(0x10001810) = 0x0180;
    g_gs_priv[0x1000 >> 2] = 0x551B0000 & 0xFFFF0000u;   /* CSR revision/id fields */
}

/* called often: raises VBLANK_START/END from host time */
void hw_update(void) {
    sif_update();
    double now = host_seconds();
    if (now >= g_next_vsync) {
        g_vsync_count++;
        g_next_vsync += 1.0 / 59.94;
        if (now > g_next_vsync + 0.1) g_next_vsync = now + 1.0 / 59.94;   /* fell behind */
        g_gs_priv[0x1000 >> 2] |= 0x8;          /* CSR.VSINT */
        pad_vsync();
        if (vsync_hook) vsync_hook();
        kernel_raise_intc(INTC_VBLANK_S);
        kernel_raise_intc(INTC_VBLANK_E);
    }
}

double hw_next_event(void) {
    double s = sif_next_event();
    return s < g_next_vsync ? s : g_next_vsync;
}

/* hooks the device modules install */
int (*hw_read_hook)(uint32_t a, uint32_t *v);
int (*hw_write_hook)(uint32_t a, uint32_t v);
void (*fifo_hook)(uint32_t a, U128 v);
void (*gs_priv_hook)(uint32_t off, uint32_t v);
void (*vsync_hook)(void);
