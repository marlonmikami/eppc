/* VIF1 and the DMA chains that feed it and the GIF.
 *
 * DMA: source chain tags (refe, cnt, next, ref, refs, call, ret, end), with
 * the tag's upper 64 bits sent to the VIF when TTE is set. VIF1: commands,
 * UNPACK (all formats, masking, offset/difference modes, cycle skip/fill,
 * double buffering), MPG, MSCAL/MSCNT/MSCALF, DIRECT/DIRECTHL to PATH2.
 * VU1 programs run to their end at once (vu1_run). */
#include <string.h>
#include "gs.h"
#include "gif.h"
#include "vif.h"
#include "vu1.h"

static struct {
    uint32_t cl, wl, mode, mask;
    uint32_t row[4], col[4];
    uint32_t base, ofst, tops, top, itops, itop, dbf;
    uint32_t mark;
} V;

void vif1_reset(void) {
    memset(&V, 0, sizeof V);
    V.cl = V.wl = 1;
}

uint32_t vif1_top(void) { return V.top; }
uint32_t vif1_itop(void) { return V.itop; }

static void start_program(uint32_t addr) {
    /* double buffer: the program sees TOP; the next unpacks go to the other half */
    V.top = V.tops;
    V.itop = V.itops;
    V.dbf ^= 1;
    V.tops = V.base + (V.dbf ? V.ofst : 0);
    vu1_run(addr);
}

/* ---- UNPACK ----------------------------------------------------------------- */
static uint32_t unpack_elem(const uint8_t *src, uint32_t idx, int vl, int usn) {
    switch (vl) {
    case 0: { uint32_t v; memcpy(&v, src + idx * 4, 4); return v; }
    case 1: { uint16_t v; memcpy(&v, src + idx * 2, 2); return usn ? v : (uint32_t)(int32_t)(int16_t)v; }
    case 2: { uint8_t v = src[idx]; return usn ? v : (uint32_t)(int32_t)(int8_t)v; }
    default: return 0;
    }
}

/* returns the number of data words the command consumed */
static uint32_t unpack(uint32_t code, const uint32_t *data, uint32_t avail_words) {
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    if (num == 0) num = 256;
    int vn = (int)((cmd >> 2) & 3), vl = (int)(cmd & 3), masked = (cmd >> 4) & 1;
    int usn = (imm >> 14) & 1, flg = (imm >> 15) & 1;
    uint32_t addr = (imm & 0x3FF) + (flg ? V.tops : 0);
    int comps = vn + 1;
    int bits = vl == 3 ? 16 : 32 >> vl;           /* V4-5 packs 16 bits per vector */
    uint32_t in_vectors;
    if (V.wl <= V.cl) in_vectors = num;
    else in_vectors = (num / V.wl) * V.cl + ((num % V.wl) < V.cl ? num % V.wl : V.cl);
    uint32_t bytes = vl == 3 ? in_vectors * 2 : in_vectors * (uint32_t)comps * (uint32_t)bits / 8;
    uint32_t words = (bytes + 3) / 4;
    if (words > avail_words) words = avail_words;     /* truncated packet: use what is there */
    const uint8_t *src = (const uint8_t *)data;
    uint32_t in = 0;
    for (uint32_t i = 0; i < num; i++) {
        uint32_t cycle = V.wl <= V.cl ? i % V.wl : i % V.wl;
        uint32_t dest;
        int fill;
        if (V.wl <= V.cl) { dest = addr + (i / V.wl) * V.cl + (i % V.wl); fill = 0; }
        else { dest = addr + i; fill = (i % V.wl) >= V.cl; }
        uint32_t *q = (uint32_t *)(g_vu1_mem + ((dest * 16) & 0x3FFF));
        uint32_t val[4] = {0, 0, 0, 0};
        int have = 0;
        if (!fill && in < in_vectors && (in + 1) * (vl == 3 ? 2 : (uint32_t)comps * bits / 8) <= bytes + 3) {
            if (vl == 3) {
                uint16_t c; memcpy(&c, src + in * 2, 2);
                val[0] = (c & 31) << 3; val[1] = ((c >> 5) & 31) << 3; val[2] = ((c >> 10) & 31) << 3;
                val[3] = (c >> 15) << 7;
            } else if (vn == 0) {
                uint32_t s = unpack_elem(src, in, vl, usn);
                val[0] = val[1] = val[2] = val[3] = s;
            } else {
                for (int k = 0; k < comps; k++) val[k] = unpack_elem(src, in * (uint32_t)comps + (uint32_t)k, vl, usn);
                if (vn == 1) { val[2] = val[0]; val[3] = val[1]; }
                if (vn == 2) val[3] = 0;
            }
            in++;
            have = 1;
        }
        uint32_t row_sel = cycle > 3 ? 3 : cycle;
        for (int k = 0; k < 4; k++) {
            uint32_t m = masked ? (V.mask >> (row_sel * 8 + k * 2)) & 3 : 0;
            if (!masked && fill) m = 1;     /* filling writes ROW without a mask? (hardware: mask decides) */
            if (fill && masked && m == 0) m = 1;
            switch (m) {
            case 0:
                if (!have) break;
                if (V.mode == 1) q[k] = val[k] + V.row[k];
                else if (V.mode == 2) { V.row[k] += val[k]; q[k] = V.row[k]; }
                else q[k] = val[k];
                break;
            case 1: q[k] = V.row[k]; break;
            case 2: q[k] = V.col[row_sel]; break;
            default: break;     /* write protected */
            }
        }
    }
    return words;
}

/* ---- the VIF1 command stream ------------------------------------------------ */
/* feeds 'words' 32-bit words; returns the number consumed (all, unless a
 * command's data is incomplete, which a well-formed packet never has) */
static uint32_t g_vif_carry[0x10000 + 4];
static uint32_t g_vif_ncarry;

static uint32_t vif_cmd(const uint32_t *w, uint32_t n) {
    uint32_t code = w[0];
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    switch (cmd) {
    case 0x00: return 1;                                      /* NOP */
    case 0x01: V.cl = imm & 0xFF; V.wl = (imm >> 8) & 0xFF; if (!V.wl) V.wl = 256; return 1;  /* STCYCL */
    case 0x02: V.ofst = imm & 0x3FF; V.dbf = 0; V.tops = V.base; return 1;                      /* OFFSET */
    case 0x03: V.base = imm & 0x3FF; return 1;                /* BASE */
    case 0x04: V.itops = imm & 0x3FF; return 1;               /* ITOP */
    case 0x05: V.mode = imm & 3; return 1;                    /* STMOD */
    case 0x06: return 1;                                      /* MSKPATH3 */
    case 0x07: V.mark = imm; return 1;                        /* MARK */
    case 0x10: case 0x11: case 0x13: return 1;                /* FLUSHE/FLUSH/FLUSHA */
    case 0x14: case 0x15: start_program((uint32_t)imm * 8); return 1;   /* MSCAL/MSCALF */
    case 0x17: start_program(vu1_tpc()); return 1;            /* MSCNT */
    case 0x20: if (n < 2) return 0; V.mask = w[1]; return 2;  /* STMASK */
    case 0x30: if (n < 5) return 0; memcpy(V.row, w + 1, 16); return 5;    /* STROW */
    case 0x31: if (n < 5) return 0; memcpy(V.col, w + 1, 16); return 5;    /* STCOL */
    case 0x4A: {                                              /* MPG */
        uint32_t cnt = num ? num : 256, words = cnt * 2;
        if (n < 1 + words) return 0;
        uint32_t addr = (uint32_t)imm * 8;
        for (uint32_t k = 0; k < words; k++) memcpy(g_vu1_code + ((addr + k * 4) & 0x3FFF), &w[1 + k], 4);
        return 1 + words;
    }
    case 0x50: case 0x51: {                                   /* DIRECT/DIRECTHL */
        uint32_t qwc = imm ? imm : 65536;
        /* the data starts at the next quadword boundary: callers keep the
         * stream quadword-aligned, so it is 3 words after this code */
        uint32_t pad = 3, words = qwc * 4;
        if (n < 1 + pad + words) return 0;
        uint32_t done = 0;
        while (done < qwc) done += gif_transfer(2, w + 1 + pad + done * 4, qwc - done);
        return 1 + pad + words;
    }
    default:
        if (cmd >= 0x60) {
            uint32_t numv = num ? num : 256;
            int vn = (int)((cmd >> 2) & 3), vl = (int)(cmd & 3), comps = vn + 1;
            uint32_t in_vectors = V.wl <= V.cl ? numv
                : (numv / V.wl) * V.cl + ((numv % V.wl) < V.cl ? numv % V.wl : V.cl);
            uint32_t bytes = vl == 3 ? in_vectors * 2 : in_vectors * (uint32_t)comps * (32u >> vl) / 8;
            uint32_t words = (bytes + 3) / 4;
            if (n < 1 + words) return 0;
            unpack(code, w + 1, words);
            return 1 + words;
        }
        return 1;   /* unknown: skip */
    }
}

/* the VIF1 FIFO: whole quadwords; commands can span transfers */
void vif1_write(const uint32_t *q, uint32_t qwc) {
    uint32_t total = g_vif_ncarry + qwc * 4;
    if (total > sizeof g_vif_carry / 4) { g_vif_ncarry = 0; total = qwc * 4; }
    memcpy(g_vif_carry + g_vif_ncarry, q, qwc * 16);
    uint32_t pos = 0;
    /* DIRECT data must start quadword-aligned relative to the stream: the
     * code before it sits at word 3 of a quadword (after padding NOPs) */
    while (pos < total) {
        uint32_t cmd = (g_vif_carry[pos] >> 24) & 0x7F;
        if ((cmd == 0x50 || cmd == 0x51) && ((pos + 1) & 3) != 0) {
            /* hardware aligns DIRECT data to the next qword */
            uint32_t qwc_d = g_vif_carry[pos] & 0xFFFF ? g_vif_carry[pos] & 0xFFFF : 65536;
            uint32_t start = (pos + 1 + 3) & ~3u;
            if (start + qwc_d * 4 > total) break;
            uint32_t done = 0;
            while (done < qwc_d) done += gif_transfer(2, g_vif_carry + start + done * 4, qwc_d - done);
            pos = start + qwc_d * 4;
            continue;
        }
        if (cmd == 0x50 || cmd == 0x51) {
            uint32_t qwc_d = g_vif_carry[pos] & 0xFFFF ? g_vif_carry[pos] & 0xFFFF : 65536;
            if (pos + 1 + qwc_d * 4 > total) break;
            uint32_t done = 0;
            while (done < qwc_d) done += gif_transfer(2, g_vif_carry + pos + 1 + done * 4, qwc_d - done);
            pos += 1 + qwc_d * 4;
            continue;
        }
        uint32_t used = vif_cmd(g_vif_carry + pos, total - pos);
        if (!used) break;
        pos += used;
    }
    g_vif_ncarry = total - pos;
    memmove(g_vif_carry, g_vif_carry + pos, g_vif_ncarry * 4);
}

/* ---- DMA chains ---------------------------------------------------------------- */
static const uint8_t *dma_ptr(uint32_t addr, int spr) {
    if (spr || (addr & 0x80000000u)) return dma_spr_base() + (addr & 0x3FF0);
    return dma_ram_base() + (addr & 0x01FFFFF0u);
}

/* runs a whole source-chain (or normal) transfer; sink gets quadwords */
void dma_run_chain(uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr, int vif,
                   void (*sink)(const uint32_t *q, uint32_t qwc)) {
    int mode = (chcr >> 2) & 3, tte = (chcr >> 6) & 1;
    if (mode == 0) {
        if (qwc) sink((const uint32_t *)dma_ptr(madr, 0), qwc);
        return;
    }
    if (qwc) sink((const uint32_t *)dma_ptr(madr, 0), qwc);   /* leftover from a previous tag */
    uint32_t stack[2];
    int sp = 0;
    for (int guard = 0; guard < 100000; guard++) {
        const uint32_t *tag = (const uint32_t *)dma_ptr(tadr, 0);
        uint32_t t0 = tag[0], t1 = tag[1];
        uint32_t tq = t0 & 0xFFFF, id = (t0 >> 28) & 7, addr = t1 & 0x7FFFFFF0u;
        int spr = (t1 >> 31) & 1;
        if (vif && tte) {
            uint32_t q[4] = {0, 0, tag[2], tag[3]};
            /* the tag's upper half carries two VIF codes; send them as
             * a quadword whose first two words are NOPs */
            sink(q, 1);
        }
        const uint32_t *data = NULL;
        uint32_t next = tadr + 16;
        int end = 0;
        switch (id) {
        case 0: data = (const uint32_t *)dma_ptr(addr, spr); end = 1; break;                       /* refe */
        case 1: data = (const uint32_t *)dma_ptr(tadr + 16, 0); next = tadr + 16 + tq * 16; break;  /* cnt */
        case 2: data = (const uint32_t *)dma_ptr(tadr + 16, 0); next = addr; break;                 /* next */
        case 3: case 4: data = (const uint32_t *)dma_ptr(addr, spr); next = tadr + 16; break;       /* ref/refs */
        case 5:                                                                                     /* call */
            data = (const uint32_t *)dma_ptr(tadr + 16, 0);
            if (sp < 2) stack[sp++] = tadr + 16 + tq * 16;
            next = addr;
            break;
        case 6:                                                                                     /* ret */
            data = (const uint32_t *)dma_ptr(tadr + 16, 0);
            if (sp > 0) next = stack[--sp]; else end = 1;
            break;
        default: data = (const uint32_t *)dma_ptr(tadr + 16, 0); end = 1; break;                   /* end */
        }
        if (tq) sink(data, tq);
        if (end) return;
        if ((t0 >> 31) & 1 && (chcr >> 7) & 1) return;     /* IRQ with TIE: stop */
        tadr = next;
    }
}
