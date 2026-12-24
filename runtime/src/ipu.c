/* IPU: the PS2's MPEG decoder, used for movies. See docs/IPU.md.
 *
 * Registers (64 bit): IPU_CMD 0x10002000, IPU_CTRL 0x10002010,
 * IPU_BP 0x10002020, IPU_TOP 0x10002030; FIFOs: out 0x10007000 (read),
 * in 0x10007010 (write); DMA channel 3 (fromIPU, normal mode) and 4 (toIPU,
 * source chain or normal mode).
 *
 * Input is a bit stream: a byte queue filled by FIFO writes and pulled
 * from the toIPU DMA as commands need it. Output (decoded pixels) goes to a
 * queue drained into the fromIPU DMA's destination. Commands run on their
 * own fiber: one that runs out of input pauses (busy) and continues when the
 * game supplies more, as the hardware stalls on an empty FIFO.
 *
 * Commands: BCLR, IDEC (intra pictures -> RGB32/RGB16), FDEC, SETIQ, SETVQ,
 * SETTH. BDEC/VDEC/CSC/PACK are logged when first used (not needed by
 * Eternal Poison yet). EP_TRACE_IPU=1 logs register accesses and commands.
 */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "hw.h"
#include "ipu_tables.h"

static int g_trace = -1;
static void trace(const char *fmt, ...) {
    if (g_trace < 0) g_trace = getenv("EP_TRACE_IPU") != NULL;
    if (!g_trace) return;
    static int n;
    if (n++ > 20000) return;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ep_log("ipu", "%s", buf);
}

/* ---- state ------------------------------------------------------------------ */
static uint32_t g_ctrl;                 /* IPU_CTRL (busy and FIFO counts computed on read) */
static uint32_t g_result;               /* IPU_CMD data (FDEC/VDEC) */
static int g_busy;                      /* a command is running (or waiting for input) */
static uint32_t g_cmd;                  /* the command being run */
static uint8_t g_iq_intra[64], g_iq_nonintra[64];   /* SETIQ, in zigzag order */
static uint16_t g_vq[16];
static uint32_t g_th0, g_th1;

/* input: bytes [g_in_r, g_in_w) of g_in, plus the bit offset into g_in[g_in_r] */
static uint8_t *g_in;
static size_t g_in_cap, g_in_r, g_in_w;
static int g_bit;

/* output qwords not yet taken by the fromIPU DMA or the FIFO */
static uint8_t *g_out;
static size_t g_out_cap, g_out_r, g_out_w;

/* ---- DMA ---------------------------------------------------------------------- */
/* toIPU, read lazily: the next quadword of the transfer, 0 when it ended */
static struct { int active, chain, end; uint32_t madr, qwc, tadr, asr[2]; int sp; } T;

static void to_start(void) {
    uint32_t chcr = *dma_reg(DMA_TOIPU, D_CHCR);
    T.active = 1;
    T.chain = ((chcr >> 2) & 3) == 1;
    T.end = !T.chain;
    T.madr = *dma_reg(DMA_TOIPU, D_MADR);
    T.qwc = *dma_reg(DMA_TOIPU, D_QWC) & 0xFFFF;
    T.tadr = *dma_reg(DMA_TOIPU, D_TADR);
    T.sp = 0;
}

static const uint8_t *mem_q(uint32_t addr) { return addr & 0x80000000u ? g_spr + (addr & 0x3FF0) : g_ram + (addr & 0x01FFFFF0u); }

static int to_next(uint8_t *q) {
    while (T.active) {
        if (T.qwc) {
            memcpy(q, mem_q(T.madr), 16);
            T.madr += 16;
            T.qwc--;
            return 1;
        }
        if (T.end) {
            T.active = 0;
            *dma_reg(DMA_TOIPU, D_MADR) = T.madr;
            *dma_reg(DMA_TOIPU, D_QWC) = 0;
            *dma_reg(DMA_TOIPU, D_TADR) = T.tadr;
            dma_complete(DMA_TOIPU);
            trace("toIPU DMA done");
            return 0;
        }
        /* source chain: the next tag */
        const uint8_t *tp = mem_q(T.tadr);
        uint64_t tag;
        memcpy(&tag, tp, 8);
        uint32_t id = (uint32_t)(tag >> 28) & 7, addr = (uint32_t)(tag >> 32) & 0xFFFFFFF0u;
        T.qwc = (uint32_t)tag & 0xFFFF;
        uint32_t chcr = *dma_reg(DMA_TOIPU, D_CHCR);
        *dma_reg(DMA_TOIPU, D_CHCR) = (chcr & 0xFFFF) | (uint32_t)(tag & 0xFFFF0000u);
        switch (id) {
        case 0: T.madr = addr; T.end = 1; break;                                       /* refe */
        case 1: T.madr = T.tadr + 16; T.tadr = T.madr + T.qwc * 16; break;            /* cnt */
        case 2: T.madr = T.tadr + 16; T.tadr = addr; break;                            /* next */
        case 3: case 4: T.madr = addr; T.tadr += 16; break;                           /* ref, refs */
        case 5:                                                                        /* call */
            T.madr = T.tadr + 16;
            if (T.sp < 2) T.asr[T.sp++] = T.madr + T.qwc * 16;
            T.tadr = addr;
            break;
        case 6:                                                                        /* ret */
            T.madr = T.tadr + 16;
            if (T.sp > 0) T.tadr = T.asr[--T.sp]; else T.end = 1;
            break;
        default: T.madr = T.tadr + 16; T.end = 1; break;                               /* end */
        }
        if ((tag & 0x80000000u) && (chcr & 0x80)) T.end = 1;       /* IRQ with TIE */
    }
    return 0;
}

/* fromIPU: hands queued output to the transfer; completes it when full */
static struct { int active; uint32_t madr, qwc; } F;

static void from_flush(void) {
    while (F.active && F.qwc && g_out_w - g_out_r >= 16) {
        memcpy((uint8_t *)mem_q(F.madr), g_out + g_out_r, 16);
        g_out_r += 16;
        F.madr += 16;
        F.qwc--;
    }
    if (F.active && !F.qwc) {
        F.active = 0;
        *dma_reg(DMA_FROMIPU, D_MADR) = F.madr;
        *dma_reg(DMA_FROMIPU, D_QWC) = 0;
        dma_complete(DMA_FROMIPU);
        trace("fromIPU DMA done");
    }
    if (g_out_r == g_out_w) g_out_r = g_out_w = 0;
}

static void out_bytes(const void *p, size_t n) {
    if (g_out_w + n > g_out_cap) {
        if (g_out_r) { memmove(g_out, g_out + g_out_r, g_out_w - g_out_r); g_out_w -= g_out_r; g_out_r = 0; }
        if (g_out_w + n > g_out_cap) {
            g_out_cap = (g_out_w + n) * 2;
            g_out = (uint8_t *)realloc(g_out, g_out_cap);
        }
    }
    memcpy(g_out + g_out_w, p, n);
    g_out_w += n;
}

/* ---- the command fiber and the bit reader ----------------------------------------- */
static void *g_fiber, *g_caller;
static int g_waiting;                   /* the command waits for input */

static void in_push(const uint8_t *q, size_t n) {
    if (g_in_w + n > g_in_cap) {
        if (g_in_r) { memmove(g_in, g_in + g_in_r, g_in_w - g_in_r); g_in_w -= g_in_r; g_in_r = 0; }
        if (g_in_w + n > g_in_cap) {
            g_in_cap = (g_in_w + n) * 2 + 4096;
            g_in = (uint8_t *)realloc(g_in, g_in_cap);
        }
    }
    memcpy(g_in + g_in_w, q, n);
    g_in_w += n;
}

/* at least 'bits' bits available (pulling from the DMA, else pausing) */
static void need(int bits) {
    for (;;) {
        size_t have = (g_in_w - g_in_r) * 8 - (size_t)g_bit;
        if (have >= (size_t)bits) return;
        uint8_t q[16];
        if (to_next(q)) { in_push(q, 16); continue; }
        g_waiting = 1;
        SwitchToFiber(g_caller);            /* resumed when data arrives */
        g_waiting = 0;
    }
}

static uint32_t peek(int n) {               /* n <= 32 */
    need(n);
    uint64_t v = 0;
    for (int k = 0; k < 8 && g_in_r + (size_t)k < g_in_w; k++) v |= (uint64_t)g_in[g_in_r + (size_t)k] << (56 - 8 * k);
    return n ? (uint32_t)((v << g_bit) >> (64 - n)) : 0;
}

static void skip(int n) {
    need(n);
    g_bit += n;
    g_in_r += (size_t)(g_bit >> 3);
    g_bit &= 7;
}

static uint32_t bits(int n) { uint32_t v = peek(n); skip(n); return v; }

static int vlc(const plm_vlc_t *t) {
    plm_vlc_t s = {0, 0};
    do { s = t[s.index + (int)bits(1)]; } while (s.index > 0);
    return s.value;
}

/* ---- IDEC ----------------------------------------------------------------------- */
static const int k_nonlinear_q[32] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22,
                                      24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 72, 80, 88, 96, 104, 112};
/* alternate scan (MPEG-2, AS = 1) */
static const uint8_t k_alt_scan[64] = {0,  8,  16, 24, 1,  9,  2,  10, 17, 25, 32, 40, 48, 56, 57, 49,
                                       41, 33, 26, 18, 3,  11, 4,  12, 19, 27, 34, 42, 50, 58, 35, 43,
                                       51, 59, 20, 28, 5,  13, 6,  14, 21, 29, 36, 44, 52, 60, 37, 45,
                                       53, 61, 22, 30, 7,  15, 23, 31, 38, 46, 54, 62, 39, 47, 55, 63};

/* SETIQ's matrix comes in zigzag order whatever the scan: the zigzag index of a position */
static uint8_t g_zigzag_of[64];

static float g_cos[8][8];       /* C(u)/2 * cos((2x + 1) u pi / 16) */

static void idct(const int *in, uint8_t *out, int stride) {
    float tmp[64];
    for (int y = 0; y < 8; y++)                 /* rows: over u */
        for (int x = 0; x < 8; x++) {
            float s = 0;
            for (int u = 0; u < 8; u++) s += g_cos[x][u] * (float)in[y * 8 + u];
            tmp[y * 8 + x] = s;
        }
    for (int x = 0; x < 8; x++)                 /* columns: over v */
        for (int y = 0; y < 8; y++) {
            float s = 0;
            for (int v = 0; v < 8; v++) s += g_cos[y][v] * tmp[v * 8 + x];
            int p = (int)floorf(s + 0.5f);
            out[y * stride + x] = (uint8_t)(p < 0 ? 0 : p > 255 ? 255 : p);
        }
}

static int g_dc[3];

/* 16-bit lookup tables (index: the next 16 bits): coefficients of table B.14
 * and B.15 as len | run << 8 | level << 16 | kind << 24 (kind 1 escape,
 * 2 end of block, 3 invalid); DC sizes (10-bit index) as len | size << 8 */
static uint32_t g_coef[2][65536];
static uint16_t g_dclum[1024], g_dcchroma[1024];

static void build_tables(void) {
    for (int k = 0; k < 64; k++) g_zigzag_of[PLM_VIDEO_ZIG_ZAG[k]] = (uint8_t)k;
    for (int t = 0; t < 2; t++) {
        const uint16_t *code = t ? K_B15_CODE : K_B14_CODE;
        const uint8_t *len = t ? K_B15_LEN : K_B14_LEN;
        for (int i = 0; i < 65536; i++) g_coef[t][i] = 3u << 24;
        for (int k = 0; k < K_RL_ENTRIES + 2; k++) {
            uint32_t v = len[k];
            if (k < K_RL_ENTRIES) v |= (uint32_t)K_RUN[k] << 8 | (uint32_t)K_LEVEL[k] << 16;
            else v |= (k == K_RL_ENTRIES ? 1u : 2u) << 24;
            uint32_t first = (uint32_t)code[k] << (16 - len[k]), n = 1u << (16 - len[k]);
            for (uint32_t i = 0; i < n; i++) g_coef[t][first + i] = v;
        }
    }
    for (int i = 0; i < 1024; i++) g_dclum[i] = g_dcchroma[i] = 0;
    for (int s = 0; s < 12; s++) {
        uint32_t f = (uint32_t)K_DC_LUM_CODE[s] << (10 - K_DC_LUM_LEN[s]), n = 1u << (10 - K_DC_LUM_LEN[s]);
        for (uint32_t i = 0; i < n; i++) g_dclum[f + i] = (uint16_t)(K_DC_LUM_LEN[s] | s << 8);
        f = (uint32_t)K_DC_CHROMA_CODE[s] << (10 - K_DC_CHROMA_LEN[s]); n = 1u << (10 - K_DC_CHROMA_LEN[s]);
        for (uint32_t i = 0; i < n; i++) g_dcchroma[f + i] = (uint16_t)(K_DC_CHROMA_LEN[s] | s << 8);
    }
}

/* one intra block: coefficients -> 8x8 pixels */
static void intra_block(int comp, int qscale, uint8_t *out, int stride) {
    int blk[64];
    memset(blk, 0, sizeof blk);
    int idp = (int)(g_ctrl >> 16) & 3, mp1 = (g_ctrl >> 23) & 1, as = (g_ctrl >> 20) & 1;
    const uint32_t *coef = g_coef[(g_ctrl >> 21) & 1];          /* IVF: table B.15 */
    /* DC: size, then the differential */
    uint16_t d = (comp ? g_dcchroma : g_dclum)[peek(10)];
    skip(d & 0xFF);
    int size = d >> 8, diff = 0;
    if (size > 0) {
        diff = (int)bits(size);
        if (!(diff & (1 << (size - 1)))) diff = diff - (1 << size) + 1;
    }
    g_dc[comp] += diff;
    blk[0] = g_dc[comp] * (8 >> idp);
    /* AC */
    int n = 1, sum = blk[0];
    for (;;) {
        uint32_t e = coef[peek(16)];
        uint32_t kind = e >> 24;
        if (kind == 3) { g_ctrl |= 1u << 14; trace("block error: bad coefficient code %04x", peek(16)); break; }
        skip((int)(e & 0xFF));
        if (kind == 2) break;                       /* end of block */
        int run, level;
        if (kind == 1) {                            /* escape */
            run = (int)bits(6);
            if (mp1) {
                level = (int)bits(8);
                if (level == 0) level = (int)bits(8);
                else if (level == 128) level = (int)bits(8) - 256;
                else if (level > 128) level -= 256;
            } else {
                level = (int)bits(12);
                if (level & 0x800) level -= 0x1000;
            }
        } else {
            run = (int)(e >> 8) & 0xFF;
            level = (int)(e >> 16) & 0xFF;
            if (bits(1)) level = -level;
        }
        n += run;
        if (n >= 64) { g_ctrl |= 1u << 14; trace("block error: run %d level %d past 64", run, level); break; }
        int pos = as ? k_alt_scan[n] : PLM_VIDEO_ZIG_ZAG[n];
        int v = level * qscale * (int)g_iq_intra[g_zigzag_of[pos]] / 16;
        if (mp1 && v && !(v & 1)) v += v > 0 ? -1 : 1;  /* MPEG-1 oddification */
        if (v > 2047) v = 2047;
        if (v < -2048) v = -2048;
        blk[pos] = v;
        sum += v;
        n++;
    }
    if (!mp1 && !(sum & 1)) blk[63] ^= 1;               /* MPEG-2 mismatch control */
    idct(blk, out, stride);
}

static const int k_dither[4][4] = {{-4, 0, -3, 1}, {2, -2, 3, -1}, {-3, 1, -4, 0}, {3, -1, 2, -2}};

/* YCbCr 4:2:0 macroblock -> RGB32 or RGB16 (dithered) into the output */
static void csc_out(const uint8_t *Y, const uint8_t *Cb, const uint8_t *Cr, int ofm, int dte) {
    uint32_t rgb32[256];
    uint16_t rgb16[256];
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int lum = (0x95 * ((int)Y[y * 16 + x] - 16 < 0 ? 0 : (int)Y[y * 16 + x] - 16)) >> 6;
            int cb = (int)Cb[(y >> 1) * 8 + (x >> 1)] - 128, cr = (int)Cr[(y >> 1) * 8 + (x >> 1)] - 128;
            int r = (lum + ((0xCC * cr) >> 6) + 1) >> 1;
            int g = (lum + ((-0x68 * cr) >> 6) + ((-0x32 * cb) >> 6) + 1) >> 1;
            int b = (lum + ((0x102 * cb) >> 6) + 1) >> 1;
            r = r < 0 ? 0 : r > 255 ? 255 : r;
            g = g < 0 ? 0 : g > 255 ? 255 : g;
            b = b < 0 ? 0 : b > 255 ? 255 : b;
            /* alpha from the thresholds (SETTH): below th0 transparent black */
            int transparent = r < (int)g_th0 && g < (int)g_th0 && b < (int)g_th0;
            int k = y * 16 + x;
            if (!ofm) {
                uint32_t a = transparent ? 0 : (r < (int)g_th1 && g < (int)g_th1 && b < (int)g_th1) ? 0x40 : 0x80;
                rgb32[k] = transparent ? 0 : (uint32_t)r | ((uint32_t)g << 8) | ((uint32_t)b << 16) | (a << 24);
            } else {
                if (dte) {
                    int d = k_dither[y & 3][x & 3];
                    r += d; g += d; b += d;
                    r = r < 0 ? 0 : r > 255 ? 255 : r;
                    g = g < 0 ? 0 : g > 255 ? 255 : g;
                    b = b < 0 ? 0 : b > 255 ? 255 : b;
                }
                rgb16[k] = transparent ? 0 : (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10) | 0x8000);
            }
        }
    if (ofm) out_bytes(rgb16, sizeof rgb16); else out_bytes(rgb32, sizeof rgb32);
}

static void cmd_idec(uint32_t d) {
    int qsc = (int)(d >> 16) & 31, dtd = (d >> 24) & 1, dte = (d >> 26) & 1, ofm = (d >> 27) & 1;
    int idp = (int)(g_ctrl >> 16) & 3, qst = (g_ctrl >> 22) & 1;
    skip((int)(d & 63));
    g_dc[0] = g_dc[1] = g_dc[2] = 128 << idp;
    g_ctrl &= ~((1u << 14) | (1u << 15));
    uint8_t Y[256], Cb[64], Cr[64];
    int mbs = 0;
    for (int first = 1;; first = 0) {
        if (!first) {
            /* macroblock_address_increment (1 in intra pictures) */
            int inc = 0;
            for (;;) {
                int v = vlc(PLM_VIDEO_MACROBLOCK_ADDRESS_INCREMENT);
                if (v == 34) continue;                  /* stuffing */
                if (v == 35) { inc += 33; continue; }   /* escape */
                if (v <= 0) { g_ctrl |= 1u << 14; trace("bad address increment, next bits %08x", peek(32)); goto done; }
                inc += v;
                break;
            }
            if (inc != 1) { g_dc[0] = g_dc[1] = g_dc[2] = 128 << idp; }
        }
        int type = vlc(PLM_VIDEO_MACROBLOCK_TYPE_INTRA);
        if (type <= 0) { g_ctrl |= 1u << 14; trace("bad macroblock type, next bits %08x", peek(32)); break; }
        int field = dtd ? (int)bits(1) : 0;             /* dct_type comes before the quantiser */
        if (type & 0x10) qsc = (int)bits(5);
        int q = qst ? k_nonlinear_q[qsc] : qsc * 2;
        for (int b = 0; b < 4; b++) {
            /* luma blocks: frame DCT 8x8 quadrants; field DCT interleaves lines */
            uint8_t *dst = field ? Y + (b & 1) * 8 + (b >> 1) * 16 : Y + (b & 1) * 8 + (b >> 1) * 128;
            intra_block(0, q, dst, field ? 32 : 16);
        }
        intra_block(1, q, Cb, 8);
        intra_block(2, q, Cr, 8);
        csc_out(Y, Cb, Cr, ofm, dte);
        mbs++;
        from_flush();
        if (peek(23) == 0) {
            /* a start code: the picture ends; stop at its 00 00 01 prefix
             * (the padding before it is byte-aligned zeros) */
            g_ctrl |= 1u << 15;
            if (g_bit) skip(8 - g_bit);
            while (peek(24) != 1) skip(8);
            break;
        }
    }
done:
    trace("IDEC: %d macroblocks (%s)", mbs, g_ctrl & (1u << 14) ? "error" : "ok");
}

static void run_command(uint32_t c) {
    uint32_t op = c >> 28, d = c & 0x0FFFFFFF;
    switch (op) {
    case 0:     /* BCLR: empty the input, start at bit BP of the next data */
        g_in_r = g_in_w = 0;
        g_bit = 0;
        skip((int)(d & 0x7F));
        break;
    case 1: cmd_idec(d); break;
    case 4:     /* FDEC: skip FB bits, the next 32 bits */
        skip((int)(d & 63));
        g_result = peek(32);
        break;
    case 5: {   /* SETIQ */
        skip((int)(d & 63));
        uint8_t *m = (d >> 27) & 1 ? g_iq_nonintra : g_iq_intra;
        for (int k = 0; k < 64; k++) m[k] = (uint8_t)bits(8);
        break;
    }
    case 6:     /* SETVQ: 16 RGB16 entries, little-endian halfwords */
        for (int k = 0; k < 16; k++) { uint32_t lo = bits(8), hi = bits(8); g_vq[k] = (uint16_t)(lo | (hi << 8)); }
        break;
    case 9:     /* SETTH */
        g_th0 = d & 0x1FF;
        g_th1 = (d >> 16) & 0x1FF;
        break;
    default: {
        static int warned[16];
        if (!warned[op]++) ep_log("ipu", "command %x (%08x) not implemented", op, c);
        break;
    }
    }
}

static void WINAPI fiber_main(void *arg) {
    (void)arg;
    for (;;) {
        run_command(g_cmd);
        g_busy = 0;
        kernel_raise_intc(INTC_IPU);
        SwitchToFiber(g_caller);
    }
}

/* runs (or continues) the command on its fiber until it ends or waits for input */
static void step(void) {
    if (!g_busy) return;
    g_caller = GetCurrentFiber();
    SwitchToFiber(g_fiber);
}

/* ---- registers ---------------------------------------------------------------------- */
static uint32_t ifc(void) {
    size_t q = (g_in_w - g_in_r + 15) / 16;
    return q > 8 ? 8 : (uint32_t)q;
}

uint64_t ipu_read64(uint32_t off) {
    uint64_t v = 0;
    switch (off & 0x30) {
    case 0x00: v = g_result | ((uint64_t)(g_busy != 0) << 63); break;
    case 0x10: {
        size_t oq = (g_out_w - g_out_r) / 16;
        v = (g_ctrl & ~0x800000FFu) | ifc() | ((oq > 8 ? 8u : (uint32_t)oq) << 4) | ((uint32_t)(g_busy != 0) << 31);
        break;
    }
    case 0x20: v = (uint32_t)(((g_in_r & 15) * 8 + (size_t)g_bit) & 0x7F) | (ifc() << 8); break;
    case 0x30: {
        uint64_t top = 0;
        if ((g_in_w - g_in_r) * 8 >= (size_t)g_bit + 32) {
            uint64_t x = 0;
            for (int k = 0; k < 8 && g_in_r + (size_t)k < g_in_w; k++) x |= (uint64_t)g_in[g_in_r + (size_t)k] << (56 - 8 * k);
            top = (x << g_bit) >> 32;
        }
        v = top | ((uint64_t)(g_busy != 0) << 63);
        break;
    }
    }
    trace("read %s = %016llx", (const char *[]){"CMD", "CTRL", "BP", "TOP"}[(off >> 4) & 3], (unsigned long long)v);
    return v;
}

/* a movie is playing: IPU commands in every one of the last 10 vblanks; over
 * after 30 vblanks without any (a single picture decoded at a load is no movie).
 * Called each vblank (widescreen.c: movies stay 4:3) */
static unsigned g_cmd_count;
static int g_pictures;
int ipu_pictures(void) { return g_pictures; }          /* pictures decoded so far (movie.c, EP_MOVIE_LOG) */
int ipu_movie_playing(void) {
    static unsigned seen, busy, idle;
    static int movie;
    if (g_cmd_count != seen) { seen = g_cmd_count; busy++; idle = 0; }
    else { idle++; busy = 0; }
    if (busy >= 10) movie = 1;
    if (idle >= 30) movie = 0;
    return movie;
}

void ipu_write64(uint32_t off, uint64_t v) {
    trace("write %s = %016llx", (const char *[]){"CMD", "CTRL", "BP", "TOP"}[(off >> 4) & 3], (unsigned long long)v);
    switch (off & 0x30) {
    case 0x00:
        if (g_busy) { ep_log("ipu", "command %08x while busy: ignored", (uint32_t)v); return; }
        g_cmd = (uint32_t)v;
        g_busy = 1;
        g_cmd_count++;
        if ((uint32_t)v >> 28 == 1) g_pictures++;       /* IDEC */
        step();
        break;
    case 0x10:
        if (v & (1u << 30)) {           /* RST */
            g_busy = 0;
            g_in_r = g_in_w = 0; g_bit = 0;
            g_out_r = g_out_w = 0;
            g_ctrl = 0;
            if (g_waiting) {
                /* the waiting command is abandoned: start a fresh fiber */
                DeleteFiber(g_fiber);
                g_fiber = CreateFiber(256 * 1024, fiber_main, NULL);
                g_waiting = 0;
            }
            return;
        }
        g_ctrl = (g_ctrl & 0xC000u) | ((uint32_t)v & ~0xC000u & ~0x800000FFu);
        break;
    default:
        break;
    }
}

void ipu_fifo_write(const uint32_t *q) {
    in_push((const uint8_t *)q, 16);
    if (g_waiting) step();
}

void ipu_fifo_read(uint32_t *q) {
    if (g_out_w - g_out_r >= 16) { memcpy(q, g_out + g_out_r, 16); g_out_r += 16; }
    else memset(q, 0, 16);
}

static void dma_to(int ch) {
    (void)ch;
    to_start();
    trace("toIPU DMA chcr %08x madr %08x qwc %x tadr %08x", *dma_reg(DMA_TOIPU, D_CHCR), T.madr, T.qwc, T.tadr);
    if (g_waiting) step();
}

static void dma_from(int ch) {
    (void)ch;
    F.active = 1;
    F.madr = *dma_reg(DMA_FROMIPU, D_MADR);
    F.qwc = *dma_reg(DMA_FROMIPU, D_QWC) & 0xFFFF;
    trace("fromIPU DMA madr %08x qwc %x (%zu bytes waiting)", F.madr, F.qwc, g_out_w - g_out_r);
    from_flush();
}

void ipu_init(void) {
    for (int x = 0; x < 8; x++)
        for (int u = 0; u < 8; u++)
            g_cos[x][u] = (u ? 0.5f : 0.5f / sqrtf(2.0f)) * cosf((2 * x + 1) * u * 3.14159265358979f / 16.0f);
    build_tables();
    g_fiber = CreateFiber(256 * 1024, fiber_main, NULL);
    dma_handlers[DMA_TOIPU] = dma_to;
    dma_handlers[DMA_FROMIPU] = dma_from;
}
