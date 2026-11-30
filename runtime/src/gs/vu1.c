/* VU1: an interpreter for its microprograms.
 *
 * Each 64-bit instruction is an upper (FMAC) and a lower (integer, memory,
 * branch, divider, EFU) operation executed together: both read the old
 * registers; if both write the same VF register the upper result wins.
 * Timing that microcode depends on is modelled in cycles (one per pair plus
 * FMAC stalls): Q (DIV/SQRT/RSQRT) and P (EFU) results appear after their
 * latency; a branch reading a VI register the previous pair wrote sees the
 * old value. MAC/clip flags update at once (a simplification).
 * The upper operations reuse the VU0 macro-mode helpers of ps2cpu.h on a
 * Cpu-shaped register file. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "hw.h"
#include "gif.h"
#include "gs.h"
#include "vif.h"
#include "vu1.h"

static Cpu R;                   /* vf, vacc, vi[0..15] and the control registers */
static uint32_t g_tpc;
static uint64_t g_cycle;
static uint64_t g_vf_ready[32];
static float g_q_next, g_p, g_p_next;
static uint64_t g_q_ready, g_p_ready;
static int g_q_pending, g_p_pending;
static uint32_t g_mac, g_status;
static uint64_t g_vu1_steps;

#define VI(n) (R.vi[(n) & 15])
#define DMEM(addr) (g_vu1_data + ((addr) & 0x3FF0))

uint32_t vu1_tpc(void) { return g_tpc * 8; }

static inline float as_f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t as_u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

static void commit_pending(void) {
    if (g_q_pending && g_cycle >= g_q_ready) { vu_setq(&R, g_q_next); g_q_pending = 0; }
    if (g_p_pending && g_cycle >= g_p_ready) { g_p = g_p_next; g_p_pending = 0; }
}
static void q_wait(void) { if (g_q_pending) { if (g_cycle < g_q_ready) g_cycle = g_q_ready; commit_pending(); } }
static void p_wait(void) { if (g_p_pending) { if (g_cycle < g_p_ready) g_cycle = g_p_ready; commit_pending(); } }

static void q_start(float v, int latency) {
    q_wait();       /* a new divide waits for the previous one */
    g_q_next = vu_fix(v);
    g_q_ready = g_cycle + (uint64_t)latency;
    g_q_pending = 1;
}
static void p_start(float v, int latency) {
    p_wait();
    g_p_next = v;
    g_p_ready = g_cycle + (uint64_t)latency;
    g_p_pending = 1;
}

/* MAC flags from the components of a result: bit 3-k zero, 7-k sign */
static int g_flags_used;
static void set_mac(const U128 *v, int dest) {
    if (!g_flags_used) return;
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++) {
        if (!(dest & (8 >> k))) continue;
        if (v->f[k] == 0.0f) mac |= 1u << (3 - k);
        if (v->uw[k] & 0x80000000u) mac |= 1u << (7 - k);
    }
    g_mac = mac;
    g_status = (g_status & ~3u) | ((mac & 0xF) ? 1 : 0) | ((mac & 0xF0) ? 2 : 0);
    g_status |= (g_status & 3) << 6;    /* sticky */
}

/* ---- decode cache: each instruction pair decoded once, until MPG rewrites it ---- */
typedef struct Dec {
    uint32_t lo, hi;
    uint8_t a, b, c2, d;        /* VF registers the pair reads (for stalls) */
    int8_t uw;                  /* VF the upper op writes when the lower op needs the old value, else -1 */
    uint8_t lower_vf, valid;
} Dec;
static Dec g_dec[2048];
static int g_flags_scan = 1;     /* code changed: rescan for flag readers (g_flags_used) */

static void upper_reads(uint32_t w, int *a, int *b);
static void lower_reads(uint32_t w, int *a, int *b);
static int upper_writes(uint32_t w);
static void decode_pair(uint32_t pc) {
    Dec *d = &g_dec[pc];
    memcpy(&d->lo, g_vu1_code + pc * 8, 4);
    memcpy(&d->hi, g_vu1_code + pc * 8 + 4, 4);
    int a, b, c2, dd;
    upper_reads(d->hi, &a, &b);
    lower_reads(d->lo, &c2, &dd);
    d->a = (uint8_t)a; d->b = (uint8_t)b; d->c2 = (uint8_t)c2; d->d = (uint8_t)dd;
    uint32_t lo = d->lo, lop = lo >> 25;
    /* the lower op sees VF registers as they were before the upper op (and
     * the upper result wins when both write one): only matters when the
     * lower op touches VF registers */
    d->lower_vf = !(d->hi & 0x80000000u) &&
        !(lop == 0x04 || lop == 0x05 || lop == 0x08 || lop == 0x09 || (lop >= 0x10 && lop <= 0x2F) ||
          lo == 0x8000033Cu /* move vf0, vf0: the usual lower nop */ || (lop == 0x40 && (lo & 0x3F) < 0x3C));
    d->uw = (int8_t)(d->lower_vf ? upper_writes(d->hi) : -1);
    d->valid = 1;
}

/* MPG wrote micro memory: forget those pairs */
void vu1_code_changed(uint32_t byte_addr, uint32_t bytes) {
    for (uint32_t a = byte_addr & ~7u; a < byte_addr + bytes; a += 8) g_dec[(a / 8) & 0x7FF].valid = 0;
    g_flags_scan = 1;
}

/* flags are only computed when some code can read them (FSxx / FMxx) */
static void scan_flag_use(void) {
    g_flags_scan = 0;
    g_flags_used = 0;
    for (uint32_t pc = 0; pc < 2048; pc++) {
        uint32_t lo, hi;
        memcpy(&lo, g_vu1_code + pc * 8, 4);
        memcpy(&hi, g_vu1_code + pc * 8 + 4, 4);
        if (hi & 0x80000000u) continue;
        uint32_t op = lo >> 25;
        if ((op >= 0x14 && op <= 0x18) || op == 0x1A || op == 0x1B) { g_flags_used = 1; return; }
    }
}

/* ---- upper ------------------------------------------------------------------- */
/* executes the upper op; returns the VF register it writes (or -1) and
 * whether that write must be held back until the lower op has read */
/* VU1's FMAC arithmetic: the operation picked once, PS2 float rules, no EE
 * (macro mode) flag bookkeeping (VU1 keeps its own MAC/status) */
static inline void v1_arith(int op, int kind, int toacc, int dest, int fd, int fs, int ft, int bc) {
    float b[4], s[4], r[4];
    const float *vs = R.vf[fs].f, *vt = R.vf[ft].f;
    float bq = 0;
    if (kind == 2) memcpy(&bq, &R.vi[VI_Q], 4);
    else if (kind == 3) memcpy(&bq, &R.vi[VI_I], 4);
    for (int k = 0; k < 4; k++) {
        s[k] = fpu_in(vs[k]);
        b[k] = fpu_in(kind == 0 ? vt[k] : kind == 1 ? vt[bc] : bq);
    }
    const float *acc = R.vacc.f;
    switch (op) {
    case VOP_ADD: for (int k = 0; k < 4; k++) r[k] = s[k] + b[k]; break;
    case VOP_SUB: for (int k = 0; k < 4; k++) r[k] = s[k] - b[k]; break;
    case VOP_MUL: for (int k = 0; k < 4; k++) r[k] = s[k] * b[k]; break;
    case VOP_MADD: for (int k = 0; k < 4; k++) r[k] = acc[k] + s[k] * b[k]; break;
    case VOP_MSUB: for (int k = 0; k < 4; k++) r[k] = acc[k] - s[k] * b[k]; break;
    case VOP_MAX: for (int k = 0; k < 4; k++) r[k] = s[k] > b[k] ? s[k] : b[k]; break;
    default: for (int k = 0; k < 4; k++) r[k] = s[k] < b[k] ? s[k] : b[k]; break;
    }
    float *out = toacc ? R.vacc.f : (fd ? R.vf[fd].f : NULL);
    if (!out) return;
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) out[k] = vu_fix(r[k]);
}

static int upper(uint32_t w) {
    int fn = (int)(w & 63), dest = (int)((w >> 21) & 15);
    int ft = (int)((w >> 16) & 31), fs = (int)((w >> 11) & 31), fd = (int)((w >> 6) & 31), bc = (int)(w & 3);
    static const int ops[7] = {VOP_ADD, VOP_SUB, VOP_MADD, VOP_MSUB, VOP_MAX, VOP_MIN, VOP_MUL};
    if (fn < 0x3C) {
        int op = -1, kind = 0;
        if (fn < 0x1C) { op = ops[fn >> 2]; kind = 1; }
        else switch (fn) {
        case 0x1C: op = VOP_MUL; kind = 2; break;
        case 0x1D: op = VOP_MAX; kind = 3; break;
        case 0x1E: op = VOP_MUL; kind = 3; break;
        case 0x1F: op = VOP_MIN; kind = 3; break;
        case 0x20: op = VOP_ADD; kind = 2; break;
        case 0x21: op = VOP_MADD; kind = 2; break;
        case 0x22: op = VOP_ADD; kind = 3; break;
        case 0x23: op = VOP_MADD; kind = 3; break;
        case 0x24: op = VOP_SUB; kind = 2; break;
        case 0x25: op = VOP_MSUB; kind = 2; break;
        case 0x26: op = VOP_SUB; kind = 3; break;
        case 0x27: op = VOP_MSUB; kind = 3; break;
        case 0x28: op = VOP_ADD; break;
        case 0x29: op = VOP_MADD; break;
        case 0x2A: op = VOP_MUL; break;
        case 0x2B: op = VOP_MAX; break;
        case 0x2C: op = VOP_SUB; break;
        case 0x2D: op = VOP_MSUB; break;
        case 0x2E: vu_opmsub(&R, fd, fs, ft); set_mac(&R.vf[fd], 0xE); return fd;
        case 0x2F: op = VOP_MIN; break;
        default: return -1;
        }
        v1_arith(op, kind, 0, dest, fd, fs, ft, bc);
        if (op != VOP_MAX && op != VOP_MIN) set_mac(&R.vf[fd], dest);
        return fd;
    }
    int idx = (int)(((w >> 6) & 31) << 2) | (int)(w & 3);
    int op = -1, kind = 0;
    if (idx < 0x10) { static const int aops[4] = {VOP_ADD, VOP_SUB, VOP_MADD, VOP_MSUB}; op = aops[idx >> 2]; kind = 1; }
    else switch (idx) {
    case 0x10: vu_itof(&R, dest, ft, fs, 1.0f); return ft;
    case 0x11: vu_itof(&R, dest, ft, fs, 1.0f / 16); return ft;
    case 0x12: vu_itof(&R, dest, ft, fs, 1.0f / 4096); return ft;
    case 0x13: vu_itof(&R, dest, ft, fs, 1.0f / 32768); return ft;
    case 0x14: vu_ftoi(&R, dest, ft, fs, 1.0f); return ft;
    case 0x15: vu_ftoi(&R, dest, ft, fs, 16.0f); return ft;
    case 0x16: vu_ftoi(&R, dest, ft, fs, 4096.0f); return ft;
    case 0x17: vu_ftoi(&R, dest, ft, fs, 32768.0f); return ft;
    case 0x18: case 0x19: case 0x1A: case 0x1B: op = VOP_MUL; kind = 1; break;
    case 0x1C: op = VOP_MUL; kind = 2; break;
    case 0x1D: vu_abs(&R, dest, ft, fs); return ft;
    case 0x1E: op = VOP_MUL; kind = 3; break;
    case 0x1F: vu_clipw(&R, fs, ft); return -1;
    case 0x20: op = VOP_ADD; kind = 2; break;
    case 0x21: op = VOP_MADD; kind = 2; break;
    case 0x22: op = VOP_ADD; kind = 3; break;
    case 0x23: op = VOP_MADD; kind = 3; break;
    case 0x24: op = VOP_SUB; kind = 2; break;
    case 0x25: op = VOP_MSUB; kind = 2; break;
    case 0x26: op = VOP_SUB; kind = 3; break;
    case 0x27: op = VOP_MSUB; kind = 3; break;
    case 0x28: op = VOP_ADD; break;
    case 0x29: op = VOP_MADD; break;
    case 0x2A: op = VOP_MUL; break;
    case 0x2C: op = VOP_SUB; break;
    case 0x2D: op = VOP_MSUB; break;
    case 0x2E: vu_opmula(&R, fs, ft); set_mac(&R.vacc, 0xE); return -1;
    case 0x2F: return -1;   /* NOP */
    default: return -1;
    }
    v1_arith(op, kind, 1, dest, fd, fs, ft, bc);
    set_mac(&R.vacc, dest);
    return -1;
}

/* the VF registers an upper op reads (for stalls) */
static void upper_reads(uint32_t w, int *a, int *b) {
    *a = (int)((w >> 11) & 31);
    *b = (int)((w >> 16) & 31);
}

/* ---- lower ---------------------------------------------------------------------- */
static inline int32_t imm11(uint32_t w) { return (int32_t)(w << 21) >> 21; }

static void store_vf(uint32_t addr, int dest, int fs) {
    uint8_t *p = DMEM(addr * 16);
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &R.vf[fs].uw[k], 4);
}
static void load_vf(uint32_t addr, int dest, int ft) {
    if (!ft) return;
    const uint8_t *p = DMEM(addr * 16);
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(&R.vf[ft].uw[k], p + 4 * k, 4);
}

extern uint64_t g_vu1_kick_cycles;
static void xgkick(uint32_t addr) {
    /* PATH1 reads VU1 memory from addr until the end of the packet (EOP),
     * wrapping at the end of the 16 KB */
    static uint32_t buf[0x4000 / 4];
    uint32_t start = (addr * 16) & 0x3FF0;
    memcpy(buf, g_vu1_data + start, 0x4000 - start);
    memcpy((uint8_t *)buf + (0x4000 - start), g_vu1_data, start);
    if (g_gs_debug && getenv("EP_VU1_DUMP")) {
        static int dumped;
        if (!dumped++) {
            FILE *f = fopen("vu1_code.bin", "wb");
            if (f) { fwrite(g_vu1_code, 1, 0x4000, f); fclose(f); }
            f = fopen("vu1_data.bin", "wb");
            if (f) { fwrite(g_vu1_data, 1, 0x4000, f); fclose(f); }
        }
    }
    uint64_t kc0 = __builtin_ia32_rdtsc();
    uint32_t used = gif_transfer(1, buf, 0x400);
    g_vu1_kick_cycles += __builtin_ia32_rdtsc() - kc0;
    if (g_gs_debug)
        ep_log("vu1", "XGKICK %04x: tag %08x %08x %08x %08x, %u qwords", start, buf[0], buf[1], buf[2], buf[3], used);
    if (g_gs_debug > 1 && used <= 32)
        for (uint32_t k = 1; k < used; k++)
            ep_log("vu1", "   qw %2u: %08x %08x %08x %08x", k, buf[4 * k], buf[4 * k + 1], buf[4 * k + 2], buf[4 * k + 3]);
}

typedef struct LowerResult {
    int branch;         /* 1: take the branch after the delay slot */
    uint32_t target;    /* instruction index */
    int vi_written;     /* VI register written, or -1 */
    uint16_t vi_old;
} LowerResult;

static void lower(uint32_t w, uint32_t pc, LowerResult *L, int vi_hazard, uint16_t vi_hazard_old) {
    uint32_t op = w >> 25;
    int dest = (int)((w >> 21) & 15), it = (int)((w >> 16) & 31), is = (int)((w >> 11) & 31);
    int id = (int)((w >> 6) & 31);
    L->branch = 0;
    L->vi_written = -1;
    /* the value a branch sees: the old one if the previous pair just wrote it */
#define BVI(r) ((int)(r) == vi_hazard ? vi_hazard_old : VI(r))
#define SETVI(r, v) do { int r_ = (r) & 15; if (r_) { L->vi_written = r_; L->vi_old = VI(r_); VI(r_) = (uint16_t)(v); } } while (0)
    switch (op) {
    case 0x00: load_vf((uint32_t)((int)VI(is) + imm11(w)), dest, it); break;           /* LQ */
    case 0x01: store_vf((uint32_t)((int)VI(it) + imm11(w)), dest, is); break;          /* SQ */
    case 0x04: {                                                                        /* ILW */
        const uint8_t *p = DMEM((uint32_t)((int)VI(is) + imm11(w)) * 16);
        for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { uint16_t v; memcpy(&v, p + 4 * k, 2); SETVI(it, v); break; }
        break;
    }
    case 0x05: {                                                                        /* ISW */
        uint8_t *p = DMEM((uint32_t)((int)VI(is) + imm11(w)) * 16);
        uint32_t v = VI(it);
        for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &v, 4);
        break;
    }
    case 0x08: SETVI(it, VI(is) + (((w >> 10) & 0x7800) | (w & 0x7FF))); break;        /* IADDIU */
    case 0x09: SETVI(it, VI(is) - (((w >> 10) & 0x7800) | (w & 0x7FF))); break;        /* ISUBIU */
    case 0x10: SETVI(1, (R.vi[VI_CLIP] & 0xFFFFFF) == (w & 0xFFFFFF)); break;           /* FCEQ */
    case 0x11: R.vi[VI_CLIP] = w & 0xFFFFFF; break;                                    /* FCSET */
    case 0x12: SETVI(1, (R.vi[VI_CLIP] & w & 0xFFFFFF) != 0); break;                    /* FCAND */
    case 0x13: SETVI(1, ((R.vi[VI_CLIP] | w) & 0xFFFFFF) == 0xFFFFFF); break;           /* FCOR */
    case 0x14: SETVI(it, (g_status & 0xFFF) == ((((w >> 10) & 0x800) | (w & 0x7FF)))); break;  /* FSEQ */
    case 0x15: g_status = (g_status & 0x3F) | ((((w >> 10) & 0x800) | (w & 0x7FF)) & 0xFC0); break; /* FSSET */
    case 0x16: SETVI(it, g_status & (((w >> 10) & 0x800) | (w & 0x7FF))); break;        /* FSAND */
    case 0x17: SETVI(it, g_status | (((w >> 10) & 0x800) | (w & 0x7FF))); break;        /* FSOR */
    case 0x18: SETVI(it, VI(is) == (g_mac & 0xFFFF)); break;                            /* FMEQ */
    case 0x1A: SETVI(it, VI(is) & g_mac); break;                                        /* FMAND */
    case 0x1B: SETVI(it, VI(is) | g_mac); break;                                        /* FMOR */
    case 0x1C: SETVI(it, R.vi[VI_CLIP] & 0xFFF); break;                                 /* FCGET */
    case 0x20: L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); break;           /* B */
    case 0x21: SETVI(it, pc + 2); L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); break;  /* BAL */
    case 0x24: L->branch = 1; L->target = BVI(is); break;                               /* JR */
    case 0x25: { uint32_t t = BVI(is); SETVI(it, pc + 2); L->branch = 1; L->target = t; break; }  /* JALR */
    case 0x28: if (BVI(it) == BVI(is)) { L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); } break;
    case 0x29: if (BVI(it) != BVI(is)) { L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); } break;
    case 0x2C: if ((int16_t)BVI(is) < 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); } break;
    case 0x2D: if ((int16_t)BVI(is) > 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); } break;
    case 0x2E: if ((int16_t)BVI(is) <= 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); } break;
    case 0x2F: if ((int16_t)BVI(is) >= 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)imm11(w); } break;
    case 0x40: {
        int fn = (int)(w & 63);
        if (fn < 0x3C) {
            switch (fn) {
            case 0x30: SETVI(id, VI(is) + VI(it)); break;                                 /* IADD */
            case 0x31: SETVI(id, VI(is) - VI(it)); break;                                 /* ISUB */
            case 0x32: SETVI(it, VI(is) + (((int32_t)(w << 21) >> 27))); break;           /* IADDI */
            case 0x34: SETVI(id, VI(is) & VI(it)); break;                                 /* IAND */
            case 0x35: SETVI(id, VI(is) | VI(it)); break;                                 /* IOR */
            default: break;
            }
            break;
        }
        int idx = (int)(((w >> 6) & 31) << 2) | (int)(w & 3);
        int fsf = (int)((w >> 21) & 3), ftf = (int)((w >> 23) & 3);
        switch (idx) {
        case 0x30: vu_move(&R, dest, it, is); break;                                      /* MOVE */
        case 0x31: vu_mr32(&R, dest, it, is); break;                                      /* MR32 */
        case 0x34: load_vf(VI(is), dest, it); SETVI(is, VI(is) + 1); break;               /* LQI */
        case 0x35: store_vf(VI(it), dest, is); SETVI(it, VI(it) + 1); break;              /* SQI */
        case 0x36: SETVI(is, VI(is) - 1); load_vf(VI(is), dest, it); break;               /* LQD */
        case 0x37: SETVI(it, VI(it) - 1); store_vf(VI(it), dest, is); break;              /* SQD */
        case 0x38: {                                                                       /* DIV */
            float a = R.vf[is].f[fsf], b = R.vf[it].f[ftf];
            q_start(b == 0.0f ? fpu_div(&R, a, b) : a / b, 7);
            break;
        }
        case 0x39: q_start(sqrtf(fabsf(R.vf[it].f[ftf])), 7); break;                       /* SQRT */
        case 0x3A: {                                                                       /* RSQRT */
            float a = R.vf[is].f[fsf], b = sqrtf(fabsf(R.vf[it].f[ftf]));
            q_start(b == 0.0f ? fpu_div(&R, a, b) : a / b, 13);
            break;
        }
        case 0x3B: q_wait(); break;                                                        /* WAITQ */
        case 0x3C: SETVI(it, R.vf[is].uw[fsf] & 0xFFFF); break;                            /* MTIR */
        case 0x3D:                                                                         /* MFIR */
            if (it) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) R.vf[it].sw[k] = (int16_t)VI(is);
            break;
        case 0x3E: { uint16_t v; const uint8_t *p = DMEM(VI(is) * 16u);                    /* ILWR */
            for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { memcpy(&v, p + 4 * k, 2); SETVI(it, v); break; }
            break; }
        case 0x3F: { uint8_t *p = DMEM(VI(is) * 16u); uint32_t v = VI(it);                 /* ISWR */
            for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &v, 4);
            break; }
        case 0x40: vu_rnext(&R, dest, it); break;                                          /* RNEXT */
        case 0x41: if (it) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) R.vf[it].uw[k] = R.vi[VI_R]; break;  /* RGET */
        case 0x42: vu_rinit(&R, is, fsf); break;                                           /* RINIT */
        case 0x43: R.vi[VI_R] = 0x3F800000u | ((R.vi[VI_R] ^ R.vf[is].uw[fsf]) & 0x007FFFFFu); break;  /* RXOR */
        case 0x64: if (it) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) R.vf[it].f[k] = g_p; break; /* MFP */
        case 0x68: SETVI(it, vif1_top()); break;                                           /* XTOP */
        case 0x69: SETVI(it, vif1_itop()); break;                                          /* XITOP */
        case 0x6C: xgkick(VI(is)); break;                                                  /* XGKICK */
        case 0x70: case 0x71: case 0x72: case 0x73: {                                      /* ESADD ERSADD ELENG ERLENG */
            const U128 *v = &R.vf[is];
            float s = v->f[0] * v->f[0] + v->f[1] * v->f[1] + v->f[2] * v->f[2];
            static const int lat[4] = {11, 18, 18, 24};
            float r = idx == 0x70 ? s : idx == 0x71 ? 1.0f / s : idx == 0x72 ? sqrtf(s) : 1.0f / sqrtf(s);
            p_start(r, lat[idx - 0x70]);
            break;
        }
        case 0x74: p_start(atan2f(R.vf[is].f[1], R.vf[is].f[0]), 54); break;              /* EATANxy */
        case 0x75: p_start(atan2f(R.vf[is].f[2], R.vf[is].f[0]), 54); break;              /* EATANxz */
        case 0x76: p_start(R.vf[is].f[0] + R.vf[is].f[1] + R.vf[is].f[2] + R.vf[is].f[3], 12); break;  /* ESUM */
        case 0x78: p_start(sqrtf(fabsf(R.vf[is].f[fsf])), 12); break;                     /* ESQRT */
        case 0x79: p_start(1.0f / sqrtf(fabsf(R.vf[is].f[fsf])), 18); break;              /* ERSQRT */
        case 0x7A: p_start(1.0f / R.vf[is].f[fsf], 12); break;                             /* ERCPR */
        case 0x7B: p_wait(); break;                                                        /* WAITP */
        case 0x7C: p_start(sinf(R.vf[is].f[fsf]), 29); break;                              /* ESIN */
        case 0x7D: p_start(atanf(R.vf[is].f[fsf]), 54); break;                             /* EATAN */
        case 0x7E: p_start(expf(-R.vf[is].f[fsf]), 44); break;                             /* EEXP */
        default: break;
        }
        break;
    }
    default: break;
    }
    /* the flag instructions (FCxx/FSxx/FMxx) are not subject to the branch
     * delay on VI registers: a branch right after FCOR sees its result (the
     * game's VU1 clipping code depends on it) */
    if (op >= 0x10 && op <= 0x1C) L->vi_written = -1;
#undef BVI
#undef SETVI
}

/* the VF registers a lower op reads (for stalls), roughly: fs and ft */
static void lower_reads(uint32_t w, int *a, int *b) {
    uint32_t op = w >> 25;
    if (op == 0x01 || op == 0x40) { *a = (int)((w >> 11) & 31); *b = (int)((w >> 16) & 31); }
    else { *a = 0; *b = 0; }
}

/* the VF register an op writes with FMAC latency */
static int upper_writes(uint32_t w) {
    int fn = (int)(w & 63);
    if (fn < 0x3C) return (int)((w >> 6) & 31);
    int idx = (int)(((w >> 6) & 31) << 2) | (int)(w & 3);
    if ((idx >= 0x10 && idx <= 0x17) || idx == 0x1D) return (int)((w >> 16) & 31);
    return -1;
}

uint64_t g_vu1_cycles;     /* host cycles spent interpreting (statistics) */
uint64_t g_vu1_kick_cycles; /* of which in XGKICK (GIF + GS front end) */
void vu1_run(uint32_t addr) {
    uint64_t host_c0 = __builtin_ia32_rdtsc();
    uint32_t pc = (addr / 8) & 0x7FF;
    int end_after = 0;          /* E bit seen: run the next pair, then stop */
    int branch_pending = 0;
    uint32_t branch_target = 0;
    int vi_hazard = -1;
    uint16_t vi_hazard_old = 0;
    R.vf[0].f[0] = R.vf[0].f[1] = R.vf[0].f[2] = 0.0f;
    R.vf[0].f[3] = 1.0f;
    uint32_t steps;
    int ended = 0;
    if (g_flags_scan) scan_flag_use();
    /* EP_VU1_TRACE=1 with EP_GS_DEBUG_FRAME: every register change of the
     * frame's first program, one line per pair */
    static int trace_done;
    const char *tr = getenv("EP_VU1_TRACE");   /* "1": first program; or a hex address */
    int trace = g_gs_debug && !trace_done && tr && (!strcmp(tr, "1") || strtoul(tr, NULL, 16) == addr);
    if (trace) { trace_done = 1; ep_log("vu1", "trace of program %04x", addr); }
    U128 tvf[32], tacc;
    uint32_t tvi[32];
    for (steps = 0; steps < 4000000; steps++) {
        uint32_t lo, hi;
        if (trace) { memcpy(tvf, R.vf, sizeof tvf); memcpy(tvi, R.vi, sizeof tvi); tacc = R.vacc; }
        Dec *dc = &g_dec[pc];
        if (!dc->valid) decode_pair(pc);
        lo = dc->lo; hi = dc->hi;
        /* stalls: wait until the registers this pair reads are ready */
        uint64_t need = g_vf_ready[dc->a];
        if (g_vf_ready[dc->b] > need) need = g_vf_ready[dc->b];
        if (g_vf_ready[dc->c2] > need) need = g_vf_ready[dc->c2];
        if (g_vf_ready[dc->d] > need) need = g_vf_ready[dc->d];
        if (need > g_cycle) g_cycle = need;
        commit_pending();
        if (hi & 0x80000000u) {                     /* I bit: the lower word is I */
            R.vi[VI_I] = lo;
        }
        /* the lower op sees VF registers as they were before the upper op
         * (and the upper result wins when both write one): needed only when
         * the lower op touches VF registers at all */
        int lower_vf = dc->lower_vf;
        int uw = dc->uw;
        U128 old = {0};
        if (uw > 0) old = R.vf[uw];
        int written = upper(hi);
        U128 neu = {0};
        if (written > 0 && lower_vf) { neu = R.vf[written]; R.vf[written] = old; }
        LowerResult L = {0, 0, -1, 0};
        if (!(hi & 0x80000000u)) lower(lo, pc, &L, vi_hazard, vi_hazard_old);
        if (written > 0) { if (lower_vf) R.vf[written] = neu; g_vf_ready[written] = g_cycle + 4; }
        R.vf[0].f[0] = R.vf[0].f[1] = R.vf[0].f[2] = 0.0f;
        R.vf[0].f[3] = 1.0f;
        vi_hazard = L.vi_written;
        vi_hazard_old = L.vi_old;
        if (trace) {
            char line[1024];
            int n = snprintf(line, sizeof line, "%04x:", pc * 8);
            for (int r = 1; r < 32; r++)
                if (memcmp(&tvf[r], &R.vf[r], 16) && n < 900)
                    n += snprintf(line + n, sizeof line - (size_t)n, " vf%d=(%g %g %g %g)", r, R.vf[r].f[0], R.vf[r].f[1],
                                  R.vf[r].f[2], R.vf[r].f[3]);
            if (memcmp(&tacc, &R.vacc, 16) && n < 900)
                n += snprintf(line + n, sizeof line - (size_t)n, " acc=(%g %g %g %g)", R.vacc.f[0], R.vacc.f[1],
                              R.vacc.f[2], R.vacc.f[3]);
            for (int r = 1; r < 32; r++)
                if (tvi[r] != R.vi[r] && n < 980) n += snprintf(line + n, sizeof line - (size_t)n, " vi%d=%x", r, R.vi[r]);
            ep_log("vu1", "%s", line);
        }
        g_cycle++;
        g_vu1_steps++;
        uint32_t next = (pc + 1) & 0x7FF;
        if (branch_pending) { next = branch_target & 0x7FF; branch_pending = 0; }
        if (L.branch) { branch_pending = 1; branch_target = L.target; }
        if (end_after) { g_tpc = next; ended = 1; break; }
        if (hi & 0x40000000u) end_after = 1;        /* E bit */
        pc = next;
    }
    commit_pending();
    g_vu1_cycles += __builtin_ia32_rdtsc() - host_c0;
    static int warned;
    if (g_gs_debug || (!ended && warned++ < 5))
        ep_log("vu1", "program %04x: %u steps, %s at %04x", addr, steps, ended ? "ended" : "STEP LIMIT", pc * 8);
}

void vu1_reset(void) {
    memset(&R, 0, sizeof R);
    R.vf[0].f[3] = 1.0f;
    g_cycle = 0;
    memset(g_vf_ready, 0, sizeof g_vf_ready);
    g_q_pending = g_p_pending = 0;
}

uint64_t vu1_steps(void) { return g_vu1_steps; }
