/* The EE's hardware registers: timers, INTC, DMAC, the GS privileged
 * registers, SIF and the FIFOs.
 *
 * Unknown registers behave as plain storage and are logged once each, so the
 * log shows what the game touches that is not modelled yet.
 */
#include <stdlib.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "runtime.h"
#include "hw.h"
#include "watchdog.h"
#include "frame_prof.h"
#include "sif.h"
#include "thread_check.h"
void pad_vsync(void);

static uint32_t g_ee_regs[0x10000 / 4];    /* 0x10000000 .. 0x1000FFFF */
static uint32_t g_gs_priv[0x2000 / 4];     /* 0x12000000 .. 0x12001FFF, 64-bit regs */
const uint32_t *hw_gs_priv_block(void) { return g_gs_priv; }   /* 8 KB, PCSX2's layout (GS dumps) */
static uint8_t g_logged[0x10000 / 4];

#define EE(a) g_ee_regs[((a) & 0xFFFF) >> 2]

/* ---- timers: counts derived from host time ----------------------------
 * Each timer keeps an unwrapped tick count anchored at its last COUNT/MODE
 * write. Compare (CMPE) and overflow (OVFE) events found between updates set
 * EQUF/OVFF in MODE and raise INTC cause 9+n; ZRET wraps the count at COMP.
 * The SDK's alarms and DelayThread run on these interrupts. */
#define BUSCLK 147456000.0
#define HBLANK_HZ 15734.0
static double t_base[4];
static uint64_t t_start[4], t_last[4];

static double timer_rate(uint32_t mode) {
    switch (mode & 3) {
    case 0: return BUSCLK;
    case 1: return BUSCLK / 16;
    case 2: return BUSCLK / 256;
    default: return HBLANK_HZ;
    }
}
static uint32_t timer_base(int n) { return 0x10000000u + (uint32_t)n * 0x800; }
static uint32_t timer_mode(int n) { return EE(timer_base(n) + 0x10); }
static uint32_t timer_comp(int n) { return EE(timer_base(n) + 0x20) & 0xFFFF; }

static uint64_t timer_total(int n, double now) {
    uint32_t mode = timer_mode(n);
    if (!(mode & 0x80)) return t_start[n];            /* CUE: counting disabled */
    double t = (now - t_base[n]) * timer_rate(mode);
    return t_start[n] + (t > 0 ? (uint64_t)t : 0);
}
static uint64_t timer_period(int n) {
    uint32_t mode = timer_mode(n), comp = timer_comp(n);
    return (mode & 0x40) && comp ? (uint64_t)comp + 1 : 0x10000;   /* ZRET */
}
static uint32_t timer_count(int n) {
    return (uint32_t)(timer_total(n, host_seconds()) % timer_period(n));
}
static void timer_anchor(int n, uint32_t count) {
    t_start[n] = count;
    t_last[n] = count;
    t_base[n] = host_seconds();
}

static void timers_update(double now) {
    static int off = -1;
    if (off < 0) off = getenv("EP_NO_TIMER_IRQ") != NULL;
    if (off) return;
    for (int n = 0; n < 4; n++) {
        uint32_t mode = timer_mode(n);
        if (!(mode & 0x80) || !(mode & 0x300)) continue;
        uint64_t total = timer_total(n, now), last = t_last[n];
        if (total <= last) continue;
        uint64_t period = timer_period(n), comp = timer_comp(n);
        int fire = 0;
        if ((mode & 0x100) && (total + period - comp) / period != (last + period - comp) / period) {
            EE(timer_base(n) + 0x10) |= 0x400;          /* EQUF */
            fire = 1;
        }
        if ((mode & 0x200) && !(mode & 0x40) && total / 0x10000 != last / 0x10000) {
            EE(timer_base(n) + 0x10) |= 0x800;          /* OVFF */
            fire = 1;
        }
        t_last[n] = total;
        if (fire) kernel_raise_intc(INTC_TIM0 + n);
    }
}

/* host time of the next timer event, for the idle loop */
static double timers_next(double now) {
    double best = 1e300;
    for (int n = 0; n < 4; n++) {
        uint32_t mode = timer_mode(n);
        if (!(mode & 0x80) || !(mode & 0x300)) continue;
        uint64_t total = timer_total(n, now), period = timer_period(n);
        uint64_t to_comp = (timer_comp(n) + period - total % period) % period;
        if (to_comp == 0) to_comp = period;
        uint64_t d = to_comp;
        if ((mode & 0x200) && !(mode & 0x100)) d = 0x10000 - total % 0x10000;
        double t = now + (double)d / timer_rate(mode);
        if (t < best) best = t;
    }
    return best;
}

/* ---- INTC ---------------------------------------------------------------- */
uint32_t g_intc_stat, g_intc_mask;

void hw_set_intc(int cause) {
    TC_ON(TC_EE);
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
    TC_ON(TC_EE);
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
    static int inv = -1;
    if (inv < 0) inv = getenv("EP_FIELD_INVERT") != NULL;
    if ((g_vsync_count ^ (uint64_t)inv) & 1) csr |= 0x2000; else csr &= ~0x2000u;
    return csr | 0x00000000;
}

/* ---- reads and writes ------------------------------------------------------ */
static void log_once(const char *what, uint32_t a, uint32_t v) {
    uint32_t k = (a & 0xFFFF) >> 2;
    if (!g_log_io || g_logged[k]) return;
    g_logged[k] = 1;
    ep_log("hw", "%s %08x = %08x (not modelled)", what, a, v);
}

static uint32_t hw_read32_body(uint32_t a);
uint32_t hw_read32(uint32_t a) {
    TC_ON(TC_EE);
    uint32_t v = hw_read32_body(a);
    if (g_wd_on) wd_hw_read(a & 0x1FFFFFFFu, v);
    return v;
}

static uint32_t hw_read32_body(uint32_t a) {
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FFF;
        if (off == 0x1000) return gs_csr_read();
        return g_gs_priv[off >> 2];
    }
    if (p >= 0x10002000 && p < 0x10002040) return (uint32_t)(ipu_read64(p & 0x38) >> ((p & 4) * 8));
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

/* EP_TRACE_IO=lo,hi (hex, physical): log every register write in the range
 * with its time (what the game does to a device around a problem) */
static void trace_io(uint32_t p, uint32_t v) {
    static int on = -1;
    static uint32_t lo, hi;
    if (on < 0) { on = getenv("EP_TRACE_IO") && sscanf(getenv("EP_TRACE_IO"), "%x,%x", &lo, &hi) == 2; }
    if (on && p >= lo && p <= hi) {
        Cpu *c = kernel_current_cpu();
        ep_log("io", "%.6f write %08x = %08x (ra %08x)", host_seconds(), p, v, c ? c->r[31].uw[0] : 0);
    }
}

void hw_write32(uint32_t a, uint32_t v) {
    TC_ON(TC_EE);
    uint32_t p = a & 0x1FFFFFFFu;
    trace_io(p, v);
    if (p >= 0x10002000 && p < 0x10002040) {       /* IPU: the low word is the register */
        if (!(p & 4)) ipu_write64(p & 0x38, v);
        return;
    }
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FFF;
        if (off == 0x1000) {
            /* CSR: writing 1 to the event bits clears them; bit 9 resets.
             * Atomic: the graphics feed thread (EP_ASYNC_GS) sets SIGNAL/FINISH
             * in the same word; a plain read-modify-write here could undo a
             * FINISH set in between, and the game would wait for it forever. */
            __atomic_and_fetch(&g_gs_priv[off >> 2], ~(v & 0x1F), __ATOMIC_SEQ_CST);
            return;
        }
        g_gs_priv[off >> 2] = v;
        if (gs_priv_hook) gs_priv_hook(off & ~7u, hw_gs_priv64(off & ~7u));
        return;
    }
    if ((p & 0xFFFFE7CF) == 0x10000000 && p < 0x10002000) {
        int n = (int)((p - 0x10000000) >> 11);
        uint32_t reg = p & 0x7F0;
        if (reg == 0x00) { EE(p) = v & 0xFFFF; timer_anchor(n, v & 0xFFFF); return; }
        if (reg == 0x10) {
            uint32_t count = timer_count(n), old = EE(p);
            if ((old & 0x3FF) != (v & 0x3FF)) ep_log("timer", "T%d MODE %03x", n, v & 0x3FF);
            /* EQUF/OVFF clear when written with 1 */
            EE(p) = (v & ~0xC00u) | (old & 0xC00u & ~v);
            timer_anchor(n, count);
            return;
        }
        /* COMP and HOLD are 16-bit registers: the SDK's alarm library writes
         * far targets as larger values and relies on the upper bits being
         * dropped (it counts the wrap-arounds itself) */
        EE(p) = v & 0xFFFF;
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
    TC_ON(TC_EE);
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x10002000 && p < 0x10002040) return ipu_read64(p & 0x38);
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FF8;
        uint64_t lo = off == 0x1000 ? gs_csr_read() : g_gs_priv[off >> 2];
        return lo | ((uint64_t)g_gs_priv[(off >> 2) + 1] << 32);
    }
    return hw_read32(p) | ((uint64_t)hw_read32(p + 4) << 32);
}

void hw_write64(uint32_t a, uint64_t v) {
    TC_ON(TC_EE);
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x10002000 && p < 0x10002040) { ipu_write64(p & 0x38, v); return; }
    if (p >= 0x12000000) {
        uint32_t off = p & 0x1FF8;
        if (off == 0x1000) { hw_write32(p, (uint32_t)v); return; }
        g_gs_priv[off >> 2] = (uint32_t)v;
        g_gs_priv[(off >> 2) + 1] = (uint32_t)(v >> 32);
        if (gs_priv_hook) gs_priv_hook(off, v);
        return;
    }
    hw_write32(p, (uint32_t)v);
    hw_write32(p + 4, (uint32_t)(v >> 32));
}

void hw_write128(uint32_t a, U128 v) {
    TC_ON(TC_EE);
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x10004000 && p < 0x10008000) {     /* VIF0/VIF1/GIF/IPU FIFOs */
        if (p >= 0x10007010 && p < 0x10007020) { ipu_fifo_write(v.uw); return; }
        if (fifo_hook) { fifo_hook(p, v); return; }
        log_once("fifo write", p, v.uw[0]);
        return;
    }
    hw_write64(p, v.ud[0]);
    hw_write64(p + 8, v.ud[1]);
}

U128 hw_read128(uint32_t a) {
    TC_ON(TC_EE);
    U128 r;
    uint32_t p = a & 0x1FFFFFFFu;
    if (p >= 0x10007000 && p < 0x10007010) { ipu_fifo_read(r.uw); return r; }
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
/* interrupts that fire after a delay (the GS finishing a frame, ...) */
static struct { int cause; double when; } g_delayed[16];
static int g_ndelayed;

/* the graphics feed thread raises GS interrupts too: the list is locked */
static SRWLOCK g_delayed_lock = SRWLOCK_INIT;

void hw_raise_intc_later(int cause, double delay) {
    AcquireSRWLockExclusive(&g_delayed_lock);
    if (g_ndelayed < 16) { g_delayed[g_ndelayed].cause = cause; g_delayed[g_ndelayed].when = host_seconds() + delay; g_ndelayed++; }
    ReleaseSRWLockExclusive(&g_delayed_lock);
}

static void delayed_update(double now) {
    AcquireSRWLockExclusive(&g_delayed_lock);
    for (int k = 0; k < g_ndelayed;) {
        if (now >= g_delayed[k].when) {
            kernel_raise_intc(g_delayed[k].cause);
            g_delayed[k] = g_delayed[--g_ndelayed];
        } else {
            k++;
        }
    }
    ReleaseSRWLockExclusive(&g_delayed_lock);
}

static double g_present_at;

/* EP_TIMELINE="from,to": log vblanks, GS FINISH writes and GS interrupt
 * handlers with microsecond times (frame pacing problems) */
int hw_timeline(void) {
    static double from = -2, to;
    if (from == -2) { from = -1; if (getenv("EP_TIMELINE")) sscanf(getenv("EP_TIMELINE"), "%lf,%lf", &from, &to); }
    double now = host_seconds();
    return from >= 0 && now >= from && now <= to;
}

/* device work that runs later than it was started (a deferred DMA) */
void (*hw_poll_hook)(double now);
double (*hw_next_hook)(void);

static void hw_update_body(void);
void hw_update(void) {
    TC_ON(TC_EE);
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("hw");
    FP_PUSH(fp_cat);
    hw_update_body();
    FP_POP();
}

static void hw_update_body(void) {
    g_wd_heartbeat++;
    if (g_wd_on) wd_poll();
    sif_update();
    double now = host_seconds();
    timers_update(now);
    delayed_update(now);
    if (hw_poll_hook) hw_poll_hook(now);
    if (now >= g_next_vsync) {
        /* the graphics work queued so far is done by the vblank, as on the
         * console (EP_ASYNC_GS: the feed thread finishes it first); games
         * check FINISH right after the vblank */
        if (vblank_sync_hook) { vblank_sync_hook(); now = host_seconds(); }
        g_vsync_count++;
        g_next_vsync += 1.0 / 59.94;
        if (now > g_next_vsync + 0.1) g_next_vsync = now + 1.0 / 59.94;   /* fell behind */
        hw_gs_csr_set(0x8);                     /* CSR.VSINT (atomic: see the CSR write) */
        WD_EVENT(WD_VBLANK, (uint32_t)g_vsync_count, 0, 0);
        pad_vsync();
        { void logo_skip_vblank(void); logo_skip_vblank(); }   /* [General] skip_logos (logo_skip.c) */
        { void prompt_sheets_follow(void); prompt_sheets_follow(); } /* [Video] button_prompts (iop_ezmidi.c) */
        { void widescreen_vblank(void); widescreen_vblank(); } /* [Video] widescreen (widescreen.c) */
        /* a GS FINISH still on its way lands before the vblank: on hardware
         * the GS is long done by then, and games check the FINISH flag
         * right after waiting for the vblank */
        AcquireSRWLockExclusive(&g_delayed_lock);
        for (int k = 0; k < g_ndelayed;) {
            if (g_delayed[k].cause == INTC_GS) {
                kernel_raise_intc(INTC_GS);
                g_delayed[k] = g_delayed[--g_ndelayed];
            } else {
                k++;
            }
        }
        ReleaseSRWLockExclusive(&g_delayed_lock);
        if (hw_timeline()) ep_log("tl", "%.6f VBLANK flag %u", now, ld32(0x0055a3f0u - 21756u));
        kernel_raise_intc(INTC_VBLANK_S);
        kernel_raise_intc(INTC_VBLANK_E);
        /* show the picture once the game's vblank handlers have run (they
         * swap the display buffer); presenting now could show the back
         * buffer the next frame has just cleared */
        g_present_at = now + 0.002;
    }
    if (g_present_at && now >= g_present_at) {
        g_present_at = 0;
        if (vsync_hook) vsync_hook();
    }
}

double hw_next_event(void) {
    double s = sif_next_event(), t = timers_next(host_seconds());
    if (t < s) s = t;
    AcquireSRWLockShared(&g_delayed_lock);
    for (int k = 0; k < g_ndelayed; k++) if (g_delayed[k].when < s) s = g_delayed[k].when;
    ReleaseSRWLockShared(&g_delayed_lock);
    if (g_present_at && g_present_at < s) s = g_present_at;
    if (hw_next_hook) { double h = hw_next_hook(); if (h < s) s = h; }
    return s < g_next_vsync ? s : g_next_vsync;
}

/* hooks the device modules install */
int (*hw_read_hook)(uint32_t a, uint32_t *v);
int (*hw_write_hook)(uint32_t a, uint32_t v);
void (*fifo_hook)(uint32_t a, U128 v);
void (*gs_priv_hook)(uint32_t off, uint64_t v);

uint64_t hw_gs_priv64(uint32_t off) {
    off &= 0x1FF8;
    return g_gs_priv[off >> 2] | ((uint64_t)g_gs_priv[(off >> 2) + 1] << 32);
}

/* GS events (SIGNAL 1, FINISH 2, HSINT 4, VSINT 8, EDWINT 16) latch in CSR */
void hw_gs_csr_set(uint32_t bits) { __atomic_or_fetch(&g_gs_priv[0x1000 >> 2], bits, __ATOMIC_SEQ_CST); }
void (*vsync_hook)(void);
void (*vblank_sync_hook)(void);
