/* VIF1 and the DMA chains that feed it and the GIF.
 *
 * DMA: source chain tags (refe, cnt, next, ref, refs, call, ret, end), with
 * the tag's upper 64 bits sent to the VIF when TTE is set. VIF1: commands,
 * UNPACK (all formats, masking, offset/difference modes, cycle skip/fill,
 * double buffering), MPG, MSCAL/MSCNT/MSCALF, DIRECT/DIRECTHL to PATH2.
 * VU1 programs run to their end at once (vu1_run). */
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gif.h"
#include "vif.h"
#include "vu1.h"
#include "runtime.h"
#include "thread_check.h"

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
/* for the graphics stream recorder (gfxrec.c): the VIF1 state as a hash */
uint64_t vif1_state_hash(void) {
    const uint32_t *w = (const uint32_t *)&V;
    uint64_t h = 14695981039346656037ull;
    for (size_t k = 0; k < sizeof V / 4; k++) { h = (h ^ w[k]) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    return h;
}
uint32_t vif1_itop(void) { return V.itop; }

static void start_program(uint32_t addr) {
    /* double buffer: the program sees TOP; the next unpacks go to the other half */
    V.top = V.tops;
    V.itop = V.itops;
    V.dbf ^= 1;
    V.tops = V.base + (V.dbf ? V.ofst : 0);
    vu1_run(addr);
}

int g_vif_trace;

/* ---- UNPACK ----------------------------------------------------------------- */
static uint32_t unpack_elem(const uint8_t *src, uint32_t idx, int vl, int usn) {
    switch (vl) {
    case 0: { uint32_t v; memcpy(&v, src + idx * 4, 4); return v; }
    case 1: { uint16_t v; memcpy(&v, src + idx * 2, 2); return usn ? v : (uint32_t)(int32_t)(int16_t)v; }
    case 2: { uint8_t v = src[idx]; return usn ? v : (uint32_t)(int32_t)(int8_t)v; }
    default: return 0;
    }
}

/* UNPACK, following PCSX2's loop (Vif_Unpack.cpp): every one of the NUM
 * writes unpacks the vector at the current data position; with skipping
 * (CL >= WL) the data always advances and the address skips CL-WL rows after
 * WL writes; with filling (CL < WL) the data advances only during the first
 * CL writes of each WL cycle, so the fill writes repeat the next vector
 * without consuming it. The mask row is min(cycle, 3). V3 reads its W from the
 * following data (V4 logic); V2 writes x,y,x,y; V4-5 ignores MODE. */
static void unpack(uint32_t code, const uint32_t *data, uint32_t words) {
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    if (num == 0) num = 256;
    int vn = (int)((cmd >> 2) & 3), vl = (int)(cmd & 3), masked = (cmd >> 4) & 1;
    int usn = (imm >> 14) & 1, flg = (imm >> 15) & 1;
    uint32_t addr = (imm & 0x3FF) + (flg ? V.tops : 0);
    int comps = vn + 1;
    uint32_t vsize = vl == 3 ? 2 : (uint32_t)comps * (32u >> vl) / 8;   /* bytes per input vector */
    uint32_t wl = V.wl ? V.wl : 256, cl = V.cl;
    int fill = cl < wl;
    uint32_t skip = fill ? 0 : cl - wl;
    const uint8_t *src = (const uint8_t *)data;
    uint32_t avail = words * 4 + 16;            /* reads of V3's W may peek past the end */
    uint32_t pos = 0, cyc = 0;
    if (g_vif_trace) {
        const uint32_t *d = data;
        uintptr_t ee = (uintptr_t)data - (uintptr_t)dma_ram_base();
        if (ee < 0x2000000) ep_log("vif", "UNPACK data at EE %08x", (uint32_t)ee);
        ep_log("vif", "UNPACK %02x to %03x (+tops %d) num %u cl %u wl %u mode %u mask %08x: %08x %08x %08x %08x %08x %08x %08x %08x",
               cmd, addr, flg, num, cl, wl, V.mode, masked ? V.mask : 0, d[0], words > 1 ? d[1] : 0,
               words > 2 ? d[2] : 0, words > 3 ? d[3] : 0, words > 4 ? d[4] : 0, words > 5 ? d[5] : 0,
               words > 6 ? d[6] : 0, words > 7 ? d[7] : 0);
    }
    for (uint32_t i = 0; i < num; i++) {
        uint32_t *q = (uint32_t *)(g_vu1_data + ((addr * 16) & 0x3FF0));
        uint32_t val[4] = {0, 0, 0, 0};
        if (pos + vsize <= avail) {
            const uint8_t *e = src + pos;
            if (vl == 3) {
                uint16_t c; memcpy(&c, e, 2);
                val[0] = (c & 31u) << 3; val[1] = (c & 0x3E0u) >> 2; val[2] = (c & 0x7C00u) >> 7;
                val[3] = (c & 0x8000u) >> 8;
            } else if (vn == 0) {
                val[0] = val[1] = val[2] = val[3] = unpack_elem(e, 0, vl, usn);
            } else if (vn == 1) {
                val[0] = val[2] = unpack_elem(e, 0, vl, usn);
                val[1] = val[3] = unpack_elem(e, 1, vl, usn);
            } else {
                for (int k = 0; k < 4; k++) val[k] = unpack_elem(e, (uint32_t)k, vl, usn);
            }
        }
        uint32_t row = cyc > 3 ? 3 : cyc;
        int mode = vl == 3 ? 0 : (int)V.mode;
        for (int k = 0; k < 4; k++) {
            uint32_t m = masked ? (V.mask >> (row * 8 + (uint32_t)k * 2)) & 3 : 0;
            switch (m) {
            case 0:
                if (mode == 1) q[k] = val[k] + V.row[k];
                else if (mode == 2) { V.row[k] += val[k]; q[k] = V.row[k]; }
                else q[k] = val[k];
                break;
            case 1: q[k] = V.row[k]; break;
            case 2: q[k] = V.col[row]; break;
            default: break;     /* write protected */
            }
        }
        addr++;
        cyc++;
        if (fill) {
            if (cyc <= cl) pos += vsize;
            else if (cyc == wl) cyc = 0;
        } else {
            pos += vsize;
            if (cyc >= wl) { addr += skip; cyc = 0; }
        }
    }
}

/* ---- the VIF1 command stream ------------------------------------------------ */
/* feeds 'words' 32-bit words; returns the number consumed (all, unless a
 * command's data is incomplete, which a well-formed packet never has) */
static uint32_t *g_vif_carry;      /* grows to fit (one DMA block can be ~1 MB) */
static uint32_t g_vif_ncarry, g_vif_cap;


/* diagnosis: a command no well-formed stream has (the stream is out of step:
 * data read as commands); logged with what follows it, the first few times */
void (*vif_context_hook)(char *out, size_t n);   /* the port: where the data came from */
static void vif_bad(const char *what, const uint32_t *w, uint32_t n) {
    static int told;
    if (told++ >= 6) return;
    char ctx[96] = "";
    if (vif_context_hook) vif_context_hook(ctx, sizeof ctx);
    ep_log("vif", "BAD STREAM: %s %08x; next words %08x %08x %08x %08x %08x %08x %08x (%u words in this block; %u carried) %s",
           what, w[0], n > 1 ? w[1] : 0, n > 2 ? w[2] : 0, n > 3 ? w[3] : 0, n > 4 ? w[4] : 0,
           n > 5 ? w[5] : 0, n > 6 ? w[6] : 0, n > 7 ? w[7] : 0, n, g_vif_ncarry, ctx);
}

static uint32_t vif_cmd(const uint32_t *w, uint32_t n) {
    uint32_t code = w[0];
    uint32_t cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF;
    if (g_vif_trace) ep_log("vif", "cmd %02x num %u imm %04x (%u words available)", cmd, num, imm, n);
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
    case 0x14: case 0x15:                                     /* MSCAL/MSCALF */
        if (imm >= 0x800) vif_bad("MSCAL beyond VU1 micro memory", w, n);
        start_program((uint32_t)imm * 8);
        return 1;
    case 0x17: start_program(vu1_tpc()); return 1;            /* MSCNT */
    case 0x20: if (n < 2) return 0; V.mask = w[1]; return 2;  /* STMASK */
    case 0x30: if (n < 5) return 0; memcpy(V.row, w + 1, 16); return 5;    /* STROW */
    case 0x31: if (n < 5) return 0; memcpy(V.col, w + 1, 16); return 5;    /* STCOL */
    case 0x4A: {                                              /* MPG */
        uint32_t cnt = num ? num : 256, words = cnt * 2;
        if (n < 1 + words) return 0;
        uint32_t addr = (uint32_t)imm * 8, diff = 0;
        for (uint32_t k = 0; k < words; k++) {
            uint8_t *d = g_vu1_code + ((addr + k * 4) & 0x3FFF);
            uint32_t old; memcpy(&old, d, 4);
            diff |= old ^ w[1 + k];
            memcpy(d, &w[1 + k], 4);
        }
        /* the same code again (games resend their microcode): nothing changed, so the next
         * program run need not look up its recompiled code again (a 16 KB hash) */
        { extern uint64_t g_vu1_mpg_n, g_vu1_mpg_new; g_vu1_mpg_n++; if (diff) g_vu1_mpg_new++; }
        if (diff) { void vu1_code_changed(uint32_t byte_addr, uint32_t bytes); vu1_code_changed(addr, words * 4); }
        { int vu1_trace_mpg(void); if (vu1_trace_mpg()) ep_log("mpg", "MPG pairs %03x-%03x", addr / 8, addr / 8 + cnt - 1); }
        return 1 + words;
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
        vif_bad("unknown VIF command", w, n);
        return 1;   /* unknown: skip */
    }
}

/* the VIF1 FIFO: whole quadwords; commands can span transfers. The carry
 * buffer always starts on a stream quadword boundary (g_vif_skip words into
 * it is where parsing resumes), so DIRECT's quadword alignment is exact. */
static uint32_t g_vif_skip;

uint32_t vif1_carried(void) { return g_vif_ncarry; }

/* diagnosis: what the parser holds (a command waiting for the rest of its data) */
void vif1_log_state(void) {
    void ep_log(const char *chan, const char *fmt, ...);
    ep_log("vif", "VIF1 parser: %u words carried (resume at word %u)%s%08x", g_vif_ncarry, g_vif_skip,
           g_vif_ncarry ? ", waiting command " : "", g_vif_ncarry ? g_vif_carry[g_vif_skip] : 0);
}

void vif1_write(const uint32_t *q, uint32_t qwc) {
    TC_ON(TC_GFX);
    uint32_t total = g_vif_ncarry + qwc * 4;
    const uint32_t *buf;
    if (!g_vif_ncarry) {
        buf = q;            /* nothing carried over: parse the transfer where it is */
    } else {
        if (total > g_vif_cap) {
            g_vif_cap = total * 2;
            g_vif_carry = (uint32_t *)realloc(g_vif_carry, (size_t)g_vif_cap * 4);
        }
        memcpy(g_vif_carry + g_vif_ncarry, q, qwc * 16);
        buf = g_vif_carry;
    }
    uint32_t pos = g_vif_skip;
    while (pos < total) {
        uint32_t code = buf[pos];
        uint32_t cmd = (code >> 24) & 0x7F;
        if (cmd == 0x50 || cmd == 0x51) {
            /* DIRECT/DIRECTHL: the data starts at the next quadword boundary */
            uint32_t qwc_d = (code & 0xFFFF) ? (code & 0xFFFF) : 65536;
            uint32_t start = (pos + 1 + 3) & ~3u;
            if (start + qwc_d * 4 > total) break;
            if (g_vif_trace) ep_log("vif", "DIRECT %u qwords", qwc_d);
            uint32_t done = 0;
            while (done < qwc_d) done += gif_transfer(2, buf + start + done * 4, qwc_d - done);
            pos = start + qwc_d * 4;
            continue;
        }
        uint32_t used = vif_cmd(buf + pos, total - pos);
        if (!used) break;
        pos += used;
    }
    /* keep what is left, from its quadword boundary */
    uint32_t base = pos & ~3u;
    if (base > total) base = total & ~3u;
    g_vif_skip = pos - base;
    g_vif_ncarry = total - base;
    if (g_vif_ncarry == g_vif_skip) { g_vif_ncarry = 0; g_vif_skip = 0; return; }
    if (g_vif_ncarry > g_vif_cap) {
        g_vif_cap = g_vif_ncarry * 2;
        g_vif_carry = (uint32_t *)realloc(g_vif_carry, (size_t)g_vif_cap * 4);
    }
    memmove(g_vif_carry, buf + base, g_vif_ncarry * 4);
}

/* ---- DMA chains ---------------------------------------------------------------- */
static const uint8_t *dma_ptr(uint32_t addr, int spr) {
    if (spr || (addr & 0x80000000u)) return dma_spr_base() + (addr & 0x3FF0);
    return dma_ram_base() + (addr & 0x01FFFFF0u);
}

static uint32_t g_chain_start;   /* diagnosis: where the current chain began */

/* runs a whole source-chain (or normal) transfer; sink gets quadwords */
void dma_run_chain(uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr, int vif,
                   void (*sink)(const uint32_t *q, uint32_t qwc), uint32_t *end_tadr, uint32_t *end_madr) {
    int mode = (chcr >> 2) & 3, tte = (chcr >> 6) & 1;
    if (end_tadr) *end_tadr = tadr;
    if (end_madr) *end_madr = madr + qwc * 16;
    if (mode == 0) {
        if (qwc) sink((const uint32_t *)dma_ptr(madr, 0), qwc);
        return;
    }
    if (qwc) sink((const uint32_t *)dma_ptr(madr, 0), qwc);   /* leftover from a previous tag */
    uint32_t stack[2];
    int sp = 0;
    g_chain_start = tadr;
    for (int guard = 0; guard < 100000; guard++) {
        const uint32_t *tag = (const uint32_t *)dma_ptr(tadr, 0);
        uint32_t t0 = tag[0], t1 = tag[1];
        uint32_t tq = t0 & 0xFFFF, id = (t0 >> 28) & 7, addr = t1 & 0x7FFFFFF0u;
        int spr = (t1 >> 31) & 1;
        if (g_vif_trace && vif)
            ep_log("vif", "tag at %08x: id %u qwc %u addr %08x | %08x %08x", tadr, id, tq, t1, tag[2], tag[3]);
        {   /* EP_TRACE_TAG=addr (hex): log when a chain passes that tag (races
             * between the EE filling a chain and the DMA reading it) */
            static uint32_t trace_tag = 1;
            if (trace_tag == 1) trace_tag = getenv("EP_TRACE_TAG") ? (uint32_t)strtoul(getenv("EP_TRACE_TAG"), NULL, 16) : 0;
            if (trace_tag && (tadr & 0x1FFFFFFFu) == trace_tag) {
                ep_log("dma", "chain (%s) passes %08x: id %u qwc %u addr %08x", vif ? "VIF1" : "GIF", tadr, id, tq, t1);
                /* EP_TRACE_TAG_NEXT=addr: the first time the tag links somewhere
                 * else, log everything (VIF, VU1, primitives) for two frames */
                static uint32_t usual = 1;
                static int fired;
                if (usual == 1) usual = getenv("EP_TRACE_TAG_NEXT") ? (uint32_t)strtoul(getenv("EP_TRACE_TAG_NEXT"), NULL, 16) : 0;
                extern int g_force_gs_debug, g_gs_debug;
                if (usual && !fired && (t1 & 0x1FFFFFFFu) != usual) { fired = 1; g_force_gs_debug = 2; g_gs_debug = 2; }
            }
        }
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
        /* EP_TRACE_BIG_DMA=<game s> (diagnosis): from then on, log VIF1 blocks of
         * 1024+ quadwords (textures, models) with their source address */
        static double big_from = -2;
        if (big_from == -2) big_from = getenv("EP_TRACE_BIG_DMA") ? atof(getenv("EP_TRACE_BIG_DMA")) : -1;
        double host_seconds(void);
        if (big_from >= 0 && tq >= 1024 && vif && host_seconds() >= big_from) {
            static int told;
            if (told++ < 3000) {
                void ep_log(const char *chan, const char *fmt, ...);
                ep_log("dma", "big VIF1 block: tag at %08x id %u qwc %u from %08x: %08x %08x %08x %08x", tadr, id, tq,
                       id == 1 || id == 2 || id == 5 || id == 6 ? tadr + 16 : addr, data[0], data[1], data[2], data[3]);
            }
        }
        {   /* EP_TRACE_DMA_SRC=lo,hi (hex, diagnosis): log blocks whose data comes from
             * that EE range, with the chain they belong to */
            static int on = -1;
            static uint32_t lo, hi;
            if (on < 0) on = getenv("EP_TRACE_DMA_SRC") && sscanf(getenv("EP_TRACE_DMA_SRC"), "%x,%x", &lo, &hi) == 2;
            uint32_t src = (id == 0 || id == 3 || id == 4) ? addr : tadr + 16;
            if (on && tq && !((id == 0 || id == 3 || id == 4) && spr) && src >= lo && src < hi) {
                static int told;
                void ep_log(const char *chan, const char *fmt, ...);
                if (told++ < 50)
                    ep_log("dma", "%s chain (start madr %08x tadr %08x): tag at %08x id %u qwc %u reads %08x",
                           vif ? "VIF1" : "GIF", madr, g_chain_start, tadr, id, tq, src);
            }
        }
        if (tq) sink(data, tq);
        uint32_t src_end = ((id == 0 || id == 3 || id == 4) ? addr : tadr + 16) + tq * 16;
        if (end) {
            /* end / empty ret: TADR stays on the tag; refe: TADR moves past it */
            if (end_tadr) *end_tadr = id == 0 ? tadr + 16 : tadr;
            if (end_madr) *end_madr = src_end;
            return;
        }
        if ((t0 >> 31) & 1 && (chcr >> 7) & 1) {           /* IRQ with TIE: stop */
            if (end_tadr) *end_tadr = next;
            if (end_madr) *end_madr = src_end;
            return;
        }
        tadr = next;
    }
    if (end_tadr) *end_tadr = tadr;
    if (end_madr) *end_madr = madr;
}
