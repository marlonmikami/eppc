/* VU1 semantics, shared by the interpreter (vu1.c) and the recompiled
 * microprograms (generated/vu1).
 *
 * Everything is always_inline: the interpreter calls vu1_step() with the
 * instruction words it fetched; a recompiled program calls it with the words
 * as constants, and the compiler folds the decoding away. Both run exactly
 * the same code, so they behave identically by construction.
 *
 * Each 64-bit instruction is an upper (FMAC) and a lower (integer, memory,
 * branch, divider, EFU) operation executed together: both read the old
 * registers; if both write the same VF register the upper result wins.
 * Timing that microcode depends on is modelled in cycles (one per pair plus
 * FMAC stalls): Q (DIV/SQRT/RSQRT) and P (EFU) results appear after their
 * latency; a branch reading a VI register the previous pair wrote sees the
 * old value (not for the flag instructions). MAC/clip flags update at once.
 */
#ifndef EP_VU1_CORE_H
#define EP_VU1_CORE_H

#include <math.h>
#include <stdint.h>
#include <string.h>
#include "runtime.h"
#include "vif.h"
#include "vu1.h"

#define V1INLINE static inline __attribute__((always_inline))
#if defined(V1_SIMD) && defined(__SSE4_1__)
#include <immintrin.h>     /* 4-lane FMAC code for the recompiled images (v1_arith) */
#endif

/* The timing model (FMAC stalls, Q/P latencies). A program run works on its
 * own copy (Vu1Run.t: vu1_run_begin / vu1_run_end), so the compiler can keep
 * it in registers instead of reloading the global after every pair. */
/* Flags (MAC, status, clip) set by an upper op reach the flag registers at
 * the end of the FMAC pipeline, 4 cycles later: a flag test (FMAND, FCAND,
 * FSAND, ...) sees the flags of ops issued 4 or more cycles before it, never
 * those of its own pair. The pipeline holds the pending updates. */
#ifndef V1_FLAG_LATENCY
#define V1_FLAG_LATENCY 4      /* tools can build with another value (vu1replay experiments) */
#endif
typedef struct Vu1Flags { uint64_t ready; uint32_t mac, status, clip; } Vu1Flags;

typedef struct Vu1Time {
    uint64_t cycle, steps;
    uint64_t vf_ready[32];
    float q_next, p, p_next;
    int fq_head;                /* in the alignment padding: the state layout (saved runs) is unchanged */
    uint64_t q_ready, p_ready;
    int q_pending, p_pending;
    Vu1Flags fq[8];             /* pending flag updates: a ring, oldest at fq_head */
    int fq_n;
    uint32_t mac_tail, status_tail, clip_tail;   /* the flags after all pending updates */
} Vu1Time;

typedef struct Vu1State {
    Cpu R;                      /* vf, vacc, vi[0..15] and the control registers */
    Vu1Time t;                  /* between runs; during a run the run's copy is current */
    uint32_t mac, status;
    int flags_used;             /* does the loaded code read MAC/status flags at all? */
    uint32_t tpc;               /* where the last program stopped (MSCNT) */
} Vu1State;
extern Vu1State g_v1;

/* per program run */
typedef struct Vu1Run {
    int end_after;              /* E bit seen: run the next pair, then stop */
    int branch_pending;
    uint32_t branch_target;
    int vi_hazard;              /* VI written by the previous pair (branch sees the old value) */
    uint16_t vi_hazard_old;
    Vu1Time t;                  /* the timing model during the run */
} Vu1Run;

/* Recompiled code jumped to a pair it has no label for (a computed JR/JALR
 * target or an unknown entry point): the interpreter runs the program on
 * from there with the same run state (exact), and the pair is recorded in
 * vu1_images/<hash>.targets so the next generation labels it. Ends the run
 * (vu1_run_end) and returns 1 if the program ended, 0 at the step limit. */
int vu1_continue(Vu1Run *st, uint32_t pc, uint32_t budget);

void vu1_xgkick(uint32_t addr);

#define V1R (g_v1.R)
#define VI(n) (V1R.vi[(n) & 15])
#define DMEM(addr) (g_vu1_data + ((addr) & 0x3FF0))

/* flag updates whose time has come become the visible flags */
/* Flag updates whose time has come become the visible flags. Committed
 * lazily: only where flags are read or written (the FCxx/FSxx/FMxx lower ops,
 * between programs, a full queue), since the visible value at any cycle is
 * the newest update due by then. Pairs without flag ops pay nothing. */
V1INLINE void v1_commit_flags(Vu1Time *T, int all) {
    while (T->fq_n && (all || T->fq[T->fq_head].ready <= T->cycle)) {
        const Vu1Flags *f = &T->fq[T->fq_head];
        g_v1.mac = f->mac;
        g_v1.status = f->status;
        V1R.vi[VI_CLIP] = f->clip;
        T->fq_head = (T->fq_head + 1) & 7;
        T->fq_n--;
    }
}

V1INLINE void v1_commit_pending(Vu1Time *T) {
    if (T->q_pending && T->cycle >= T->q_ready) { vu_setq(&V1R, T->q_next); T->q_pending = 0; }
    if (T->p_pending && T->cycle >= T->p_ready) { T->p = T->p_next; T->p_pending = 0; }
}
V1INLINE void v1_q_wait(Vu1Time *T) {
    if (T->q_pending) { if (T->cycle < T->q_ready) T->cycle = T->q_ready; v1_commit_pending(T); }
}
V1INLINE void v1_p_wait(Vu1Time *T) {
    if (T->p_pending) { if (T->cycle < T->p_ready) T->cycle = T->p_ready; v1_commit_pending(T); }
}
V1INLINE void v1_q_start(Vu1Time *T, float v, int latency) {
    v1_q_wait(T);       /* a new divide waits for the previous one */
    T->q_next = vu_fix(v);
    T->q_ready = T->cycle + (uint64_t)latency;
    T->q_pending = 1;
}
V1INLINE void v1_p_start(Vu1Time *T, float v, int latency) {
    v1_p_wait(T);
    T->p_next = v;
    T->p_ready = T->cycle + (uint64_t)latency;
    T->p_pending = 1;
}

/* MAC flags from the components of a result: bit 3-k zero, 7-k sign */
#if defined(V1_SIMD) && defined(__SSE4_1__)
V1INLINE void v1_set_mac4(__m128 v, int dest);
#endif
V1INLINE void v1_set_mac(const U128 *v, int dest, int fu) {
    if (!fu) return;
#if defined(V1_SIMD) && defined(__SSE4_1__)
    v1_set_mac4(_mm_loadu_ps(v->f), dest);
    return;
#endif
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++) {
        if (!(dest & (8 >> k))) continue;
        if (v->f[k] == 0.0f) mac |= 1u << (3 - k);
        if (v->uw[k] & 0x80000000u) mac |= 1u << (7 - k);
    }
    g_v1.mac = mac;
    g_v1.status = (g_v1.status & ~3u) | ((mac & 0xF) ? 1 : 0) | ((mac & 0xF0) ? 2 : 0);
    g_v1.status |= (g_v1.status & 3) << 6;    /* sticky */
}

#if defined(V1_SIMD) && defined(__SSE4_1__)
/* SIMD versions (1c, 2026-12-07): the recompiled images only (tools/vu1gen.py
 * defines V1_SIMD); the interpreter keeps the scalar code below, the
 * reference EP_VU1_CHECK / vu1replay -c compare against. Bit-identical to
 * it: clamping is masking, maxps/minps are exactly `s > b ? s : b` /
 * `s < b ? s : b` (inputs are already clamped: no NaN), multiply and add stay
 * two rounded steps (no FMA). */
/* fpu_in on 4 lanes: exponent 0 -> signed 0, exponent 255 -> signed FLT_MAX */
V1INLINE __m128 v1_in4(__m128 v) {
    __m128i u = _mm_castps_si128(v);
    __m128i e = _mm_and_si128(u, _mm_set1_epi32(0x7F800000));
    __m128i sign = _mm_and_si128(u, _mm_set1_epi32((int)0x80000000u));
    __m128i z = _mm_cmpeq_epi32(e, _mm_setzero_si128());
    __m128i m = _mm_cmpeq_epi32(e, _mm_set1_epi32(0x7F800000));
    u = _mm_blendv_epi8(u, sign, z);
    u = _mm_blendv_epi8(u, _mm_or_si128(sign, _mm_set1_epi32(0x7F7FFFFF)), m);
    return _mm_castsi128_ps(u);
}
/* fpu_fix / vu_fix on 4 lanes: the same mapping for results */
V1INLINE __m128 v1_fix4(__m128 v) { return v1_in4(v); }
/* lanes (bit k = component k) <-> the VU's order (bit 3-k) */
static const uint8_t v1_rev4_[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
V1INLINE void v1_set_mac4(__m128 v, int dest) {
    int zl = _mm_movemask_ps(_mm_cmpeq_ps(v, _mm_setzero_ps()));
    int sl = _mm_movemask_ps(v);
    uint32_t mac = ((uint32_t)v1_rev4_[zl] & (uint32_t)dest) | (((uint32_t)v1_rev4_[sl] & (uint32_t)dest) << 4);
    g_v1.mac = mac;
    g_v1.status = (g_v1.status & ~3u) | ((mac & 0xF) ? 1 : 0) | ((mac & 0xF0) ? 2 : 0);
    g_v1.status |= (g_v1.status & 3) << 6;    /* sticky */
}
#endif

#if defined(V1_SIMD) && defined(__SSE4_1__)
/* ITOF on 4 lanes: int -> float (as the C cast), times a power of two (exact),
 * then vu_fix; vu_write's rules: nothing for vf0, only the dest components */
V1INLINE void v1_itof4(int dest, int ft, int fs, float scale) {
    if (ft == 0) return;
    __m128 r = _mm_mul_ps(_mm_cvtepi32_ps(_mm_loadu_si128((const __m128i *)V1R.vf[fs].sw)), _mm_set1_ps(scale));
    __m128 keep = _mm_castsi128_ps(_mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0,
                                                 dest & 8 ? -1 : 0));
    _mm_storeu_ps(V1R.vf[ft].f, _mm_blendv_ps(_mm_loadu_ps(V1R.vf[ft].f), v1_fix4(r), keep));
}
/* FTOI on 4 lanes, as fpu_cvtw(v * scale): truncation, saturated by sign when
 * the exponent is above 2^30's (|x| >= 2^31, overflow, x86 Inf/NaN) */
V1INLINE void v1_ftoi4(int dest, int ft, int fs, float scale) {
    if (ft == 0) return;
    __m128 x = _mm_mul_ps(_mm_loadu_ps(V1R.vf[fs].f), _mm_set1_ps(scale));
    __m128i u = _mm_castps_si128(x);
    __m128i t = _mm_cvttps_epi32(x);
    __m128i big = _mm_cmpgt_epi32(_mm_and_si128(u, _mm_set1_epi32(0x7F800000)), _mm_set1_epi32(0x4E800000));
    __m128i sat = _mm_xor_si128(_mm_set1_epi32(0x7FFFFFFF), _mm_srai_epi32(u, 31));
    __m128i r = _mm_blendv_epi8(t, sat, big);
    __m128i keep = _mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0, dest & 8 ? -1 : 0);
    __m128i *out = (__m128i *)V1R.vf[ft].sw;
    _mm_storeu_si128(out, _mm_blendv_epi8(_mm_loadu_si128(out), r, keep));
}
#endif

/* FMAC arithmetic: PS2 float rules, VU1's own flags (set by the caller) */
V1INLINE void v1_arith(int op, int kind, int toacc, int dest, int fd, int fs, int ft, int bc) {
#if defined(V1_SIMD) && defined(__SSE4_1__)
    {
        const float *vs = V1R.vf[fs].f, *vt = V1R.vf[ft].f;
        __m128 s = v1_in4(_mm_loadu_ps(vs)), b;
        if (kind == 0) b = v1_in4(_mm_loadu_ps(vt));
        else if (kind == 1) b = _mm_set1_ps(fpu_in(vt[bc]));
        else {
            float bq;
            memcpy(&bq, &V1R.vi[kind == 2 ? VI_Q : VI_I], 4);
            b = _mm_set1_ps(fpu_in(bq));
        }
        __m128 acc = _mm_loadu_ps(V1R.vacc.f), r;
        switch (op) {
        case VOP_ADD: r = _mm_add_ps(s, b); break;
        case VOP_SUB: r = _mm_sub_ps(s, b); break;
        case VOP_MUL: r = _mm_mul_ps(s, b); break;
        case VOP_MADD: r = _mm_add_ps(acc, _mm_mul_ps(s, b)); break;
        case VOP_MSUB: r = _mm_sub_ps(acc, _mm_mul_ps(s, b)); break;
        case VOP_MAX: r = _mm_max_ps(s, b); break;
        default: r = _mm_min_ps(s, b); break;
        }
        float *out = toacc ? V1R.vacc.f : (fd ? V1R.vf[fd].f : NULL);
        if (!out) return;
        __m128 keep = _mm_castsi128_ps(_mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0,
                                                     dest & 8 ? -1 : 0));   /* lanes w z y x */
        _mm_storeu_ps(out, _mm_blendv_ps(_mm_loadu_ps(out), v1_fix4(r), keep));
        return;
    }
#endif
    float b[4], s[4], r[4];
    const float *vs = V1R.vf[fs].f, *vt = V1R.vf[ft].f;
    float bq = 0;
    if (kind == 2) memcpy(&bq, &V1R.vi[VI_Q], 4);
    else if (kind == 3) memcpy(&bq, &V1R.vi[VI_I], 4);
    for (int k = 0; k < 4; k++) {
        s[k] = fpu_in(vs[k]);
        b[k] = fpu_in(kind == 0 ? vt[k] : kind == 1 ? vt[bc] : bq);
    }
    const float *acc = V1R.vacc.f;
    switch (op) {
    case VOP_ADD: for (int k = 0; k < 4; k++) r[k] = s[k] + b[k]; break;
    case VOP_SUB: for (int k = 0; k < 4; k++) r[k] = s[k] - b[k]; break;
    case VOP_MUL: for (int k = 0; k < 4; k++) r[k] = s[k] * b[k]; break;
    case VOP_MADD: for (int k = 0; k < 4; k++) r[k] = acc[k] + s[k] * b[k]; break;
    case VOP_MSUB: for (int k = 0; k < 4; k++) r[k] = acc[k] - s[k] * b[k]; break;
    case VOP_MAX: for (int k = 0; k < 4; k++) r[k] = s[k] > b[k] ? s[k] : b[k]; break;
    default: for (int k = 0; k < 4; k++) r[k] = s[k] < b[k] ? s[k] : b[k]; break;
    }
    float *out = toacc ? V1R.vacc.f : (fd ? V1R.vf[fd].f : NULL);
    if (!out) return;
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) out[k] = vu_fix(r[k]);
}

/* executes the upper op; returns the VF register it writes with FMAC latency (or -1) */
V1INLINE int v1_upper(uint32_t w, int fu) {
    int fn = (int)(w & 63), dest = (int)((w >> 21) & 15);
    int ft = (int)((w >> 16) & 31), fs = (int)((w >> 11) & 31), fd = (int)((w >> 6) & 31), bc = (int)(w & 3);
    if (fn < 0x3C) {
        int op = -1, kind = 0;
        if (fn < 0x1C) {
            static const int ops[7] = {VOP_ADD, VOP_SUB, VOP_MADD, VOP_MSUB, VOP_MAX, VOP_MIN, VOP_MUL};
            op = ops[fn >> 2]; kind = 1;
        } else switch (fn) {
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
        case 0x2E: vu_opmsub(&V1R, fd, fs, ft); v1_set_mac(&V1R.vf[fd], 0xE, fu); return fd;
        case 0x2F: op = VOP_MIN; break;
        default: return -1;
        }
        v1_arith(op, kind, 0, dest, fd, fs, ft, bc);
        if (op != VOP_MAX && op != VOP_MIN) v1_set_mac(&V1R.vf[fd], dest, fu);
        return fd;
    }
    int idx = (int)(((w >> 6) & 31) << 2) | (int)(w & 3);
    int op = -1, kind = 0;
    if (idx < 0x10) {
        static const int aops[4] = {VOP_ADD, VOP_SUB, VOP_MADD, VOP_MSUB};
        op = aops[idx >> 2]; kind = 1;
    } else switch (idx) {
#if defined(V1_SIMD) && defined(__SSE4_1__)
    case 0x10: v1_itof4(dest, ft, fs, 1.0f); return ft;
    case 0x11: v1_itof4(dest, ft, fs, 1.0f / 16); return ft;
    case 0x12: v1_itof4(dest, ft, fs, 1.0f / 4096); return ft;
    case 0x13: v1_itof4(dest, ft, fs, 1.0f / 32768); return ft;
    case 0x14: v1_ftoi4(dest, ft, fs, 1.0f); return ft;
    case 0x15: v1_ftoi4(dest, ft, fs, 16.0f); return ft;
    case 0x16: v1_ftoi4(dest, ft, fs, 4096.0f); return ft;
    case 0x17: v1_ftoi4(dest, ft, fs, 32768.0f); return ft;
#else
    case 0x10: vu_itof(&V1R, dest, ft, fs, 1.0f); return ft;
    case 0x11: vu_itof(&V1R, dest, ft, fs, 1.0f / 16); return ft;
    case 0x12: vu_itof(&V1R, dest, ft, fs, 1.0f / 4096); return ft;
    case 0x13: vu_itof(&V1R, dest, ft, fs, 1.0f / 32768); return ft;
    case 0x14: vu_ftoi(&V1R, dest, ft, fs, 1.0f); return ft;
    case 0x15: vu_ftoi(&V1R, dest, ft, fs, 16.0f); return ft;
    case 0x16: vu_ftoi(&V1R, dest, ft, fs, 4096.0f); return ft;
    case 0x17: vu_ftoi(&V1R, dest, ft, fs, 32768.0f); return ft;
#endif
    case 0x18: case 0x19: case 0x1A: case 0x1B: op = VOP_MUL; kind = 1; break;
    case 0x1C: op = VOP_MUL; kind = 2; break;
    case 0x1D: vu_abs(&V1R, dest, ft, fs); return ft;
    case 0x1E: op = VOP_MUL; kind = 3; break;
    case 0x1F: vu_clipw(&V1R, fs, ft); return -1;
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
    case 0x2E: vu_opmula(&V1R, fs, ft); v1_set_mac(&V1R.vacc, 0xE, fu); return -1;
    case 0x2F: return -1;   /* NOP */
    default: return -1;
    }
    v1_arith(op, kind, 1, dest, fd, fs, ft, bc);
    v1_set_mac(&V1R.vacc, dest, fu);
    return -1;
}

V1INLINE int32_t v1_imm11(uint32_t w) { return (int32_t)(w << 21) >> 21; }

#if defined(V1_SIMD) && defined(__SSE4_1__)
/* 16-byte register traffic everywhere in SIMD code: a 16-byte load right after
 * 4-byte stores of the same register cannot be forwarded and stalls the CPU */
V1INLINE __m128i v1_dest_mask(int dest) {
    return _mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0, dest & 8 ? -1 : 0);
}
V1INLINE void v1_store_vf(uint32_t addr, int dest, int fs) {
    __m128i *p = (__m128i *)DMEM(addr * 16);
    __m128i v = _mm_loadu_si128((const __m128i *)V1R.vf[fs].uw);
    if (dest == 15) _mm_storeu_si128(p, v);
    else _mm_storeu_si128(p, _mm_blendv_epi8(_mm_loadu_si128(p), v, v1_dest_mask(dest)));
}
V1INLINE void v1_load_vf(uint32_t addr, int dest, int ft) {
    if (!ft) return;
    __m128i v = _mm_loadu_si128((const __m128i *)DMEM(addr * 16));
    __m128i *r = (__m128i *)V1R.vf[ft].uw;
    if (dest == 15) _mm_storeu_si128(r, v);
    else _mm_storeu_si128(r, _mm_blendv_epi8(_mm_loadu_si128(r), v, v1_dest_mask(dest)));
}
#else
V1INLINE void v1_store_vf(uint32_t addr, int dest, int fs) {
    uint8_t *p = DMEM(addr * 16);
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &V1R.vf[fs].uw[k], 4);
}
V1INLINE void v1_load_vf(uint32_t addr, int dest, int ft) {
    if (!ft) return;
    const uint8_t *p = DMEM(addr * 16);
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(&V1R.vf[ft].uw[k], p + 4 * k, 4);
}
#endif

typedef struct Vu1Lower {
    int branch;         /* 1: take the branch after the delay slot */
    uint32_t target;    /* instruction index */
    int vi_written;     /* VI register written, or -1 */
    uint16_t vi_old;
} Vu1Lower;

V1INLINE void v1_lower(Vu1Time *T, uint32_t w, uint32_t pc, Vu1Lower *L, int vi_hazard, uint16_t vi_hazard_old) {
    /* FCEQ..FCGET (0x10-0x1C) read or write flags: bring them up to this cycle */
    if ((w >> 25) >= 0x10 && (w >> 25) <= 0x1C && T->fq_n) v1_commit_flags(T, 0);
    uint32_t op = w >> 25;
    int dest = (int)((w >> 21) & 15), it = (int)((w >> 16) & 31), is = (int)((w >> 11) & 31);
    int id = (int)((w >> 6) & 31);
    L->branch = 0;
    L->vi_written = -1;
    /* the value a branch sees: the old one if the previous pair just wrote it */
#define BVI(r) ((int)(r) == vi_hazard ? vi_hazard_old : VI(r))
#define SETVI(r, v) do { int r_ = (r) & 15; if (r_) { L->vi_written = r_; L->vi_old = VI(r_); VI(r_) = (uint16_t)(v); } } while (0)
    switch (op) {
    case 0x00: v1_load_vf((uint32_t)((int)VI(is) + v1_imm11(w)), dest, it); break;        /* LQ */
    case 0x01: v1_store_vf((uint32_t)((int)VI(it) + v1_imm11(w)), dest, is); break;       /* SQ */
    case 0x04: {                                                                        /* ILW */
        const uint8_t *p = DMEM((uint32_t)((int)VI(is) + v1_imm11(w)) * 16);
        for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { uint16_t v; memcpy(&v, p + 4 * k, 2); SETVI(it, v); break; }
        break;
    }
    case 0x05: {                                                                        /* ISW */
        uint8_t *p = DMEM((uint32_t)((int)VI(is) + v1_imm11(w)) * 16);
        uint32_t v = VI(it);
        for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &v, 4);
        break;
    }
    case 0x08: SETVI(it, VI(is) + (((w >> 10) & 0x7800) | (w & 0x7FF))); break;        /* IADDIU */
    case 0x09: SETVI(it, VI(is) - (((w >> 10) & 0x7800) | (w & 0x7FF))); break;        /* ISUBIU */
    case 0x10: SETVI(1, (V1R.vi[VI_CLIP] & 0xFFFFFF) == (w & 0xFFFFFF)); break;         /* FCEQ */
    case 0x11: V1R.vi[VI_CLIP] = w & 0xFFFFFF; break;                                  /* FCSET */
    case 0x12: SETVI(1, (V1R.vi[VI_CLIP] & w & 0xFFFFFF) != 0); break;                  /* FCAND */
    case 0x13: SETVI(1, ((V1R.vi[VI_CLIP] | w) & 0xFFFFFF) == 0xFFFFFF); break;         /* FCOR */
    case 0x14: SETVI(it, (g_v1.status & 0xFFF) == ((((w >> 10) & 0x800) | (w & 0x7FF)))); break;  /* FSEQ */
    case 0x15: g_v1.status = (g_v1.status & 0x3F) | ((((w >> 10) & 0x800) | (w & 0x7FF)) & 0xFC0); break; /* FSSET */
    case 0x16: SETVI(it, g_v1.status & (((w >> 10) & 0x800) | (w & 0x7FF))); break;     /* FSAND */
    case 0x17: SETVI(it, g_v1.status | (((w >> 10) & 0x800) | (w & 0x7FF))); break;     /* FSOR */
    case 0x18: SETVI(it, VI(is) == (g_v1.mac & 0xFFFF)); break;                         /* FMEQ */
    case 0x1A: SETVI(it, VI(is) & g_v1.mac); break;                                     /* FMAND */
    case 0x1B: SETVI(it, VI(is) | g_v1.mac); break;                                     /* FMOR */
    case 0x1C: SETVI(it, V1R.vi[VI_CLIP] & 0xFFF); break;                               /* FCGET */
    case 0x20: L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); break;        /* B */
    case 0x21: SETVI(it, pc + 2); L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); break;  /* BAL */
    case 0x24: L->branch = 1; L->target = BVI(is); break;                               /* JR */
    case 0x25: { uint32_t t = BVI(is); SETVI(it, pc + 2); L->branch = 1; L->target = t; break; }  /* JALR */
    case 0x28: if (BVI(it) == BVI(is)) { L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); } break;
    case 0x29: if (BVI(it) != BVI(is)) { L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); } break;
    case 0x2C: if ((int16_t)BVI(is) < 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); } break;
    case 0x2D: if ((int16_t)BVI(is) > 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); } break;
    case 0x2E: if ((int16_t)BVI(is) <= 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); } break;
    case 0x2F: if ((int16_t)BVI(is) >= 0) { L->branch = 1; L->target = pc + 1 + (uint32_t)v1_imm11(w); } break;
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
#if defined(V1_SIMD) && defined(__SSE4_1__)
        case 0x30: case 0x31: {                                                            /* MOVE, MR32 */
            if (it == 0 || dest == 0) break;                                               /* as vu_move/vu_mr32 */
            __m128i v = _mm_loadu_si128((const __m128i *)V1R.vf[is].uw);
            if (idx == 0x31) v = _mm_shuffle_epi32(v, _MM_SHUFFLE(0, 3, 2, 1));             /* x <- y, ..., w <- x */
            __m128i *r = (__m128i *)V1R.vf[it].uw;
            _mm_storeu_si128(r, _mm_blendv_epi8(_mm_loadu_si128(r), v, v1_dest_mask(dest)));
            break;
        }
#else
        case 0x30: vu_move(&V1R, dest, it, is); break;                                    /* MOVE */
        case 0x31: vu_mr32(&V1R, dest, it, is); break;                                    /* MR32 */
#endif
        case 0x34: v1_load_vf(VI(is), dest, it); SETVI(is, VI(is) + 1); break;            /* LQI */
        case 0x35: v1_store_vf(VI(it), dest, is); SETVI(it, VI(it) + 1); break;           /* SQI */
        case 0x36: SETVI(is, VI(is) - 1); v1_load_vf(VI(is), dest, it); break;            /* LQD */
        case 0x37: SETVI(it, VI(it) - 1); v1_store_vf(VI(it), dest, is); break;           /* SQD */
        case 0x38: {                                                                       /* DIV */
            float a = V1R.vf[is].f[fsf], b = V1R.vf[it].f[ftf];
            v1_q_start(T, b == 0.0f ? fpu_div(&V1R, a, b) : a / b, 7);
            break;
        }
        case 0x39: v1_q_start(T, sqrtf(fabsf(V1R.vf[it].f[ftf])), 7); break;                  /* SQRT */
        case 0x3A: {                                                                       /* RSQRT */
            float a = V1R.vf[is].f[fsf], b = sqrtf(fabsf(V1R.vf[it].f[ftf]));
            v1_q_start(T, b == 0.0f ? fpu_div(&V1R, a, b) : a / b, 13);
            break;
        }
        case 0x3B: v1_q_wait(T); break;                                                     /* WAITQ */
        case 0x3C: SETVI(it, V1R.vf[is].uw[fsf] & 0xFFFF); break;                          /* MTIR */
        case 0x3D:                                                                         /* MFIR */
            if (it) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) V1R.vf[it].sw[k] = (int16_t)VI(is);
            break;
        case 0x3E: { uint16_t v; const uint8_t *p = DMEM(VI(is) * 16u);                    /* ILWR */
            for (int k = 0; k < 4; k++) if (dest & (8 >> k)) { memcpy(&v, p + 4 * k, 2); SETVI(it, v); break; }
            break; }
        case 0x3F: { uint8_t *p = DMEM(VI(is) * 16u); uint32_t v = VI(it);                 /* ISWR */
            for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &v, 4);
            break; }
        case 0x40: vu_rnext(&V1R, dest, it); break;                                        /* RNEXT */
        case 0x41: if (it) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) V1R.vf[it].uw[k] = V1R.vi[VI_R]; break;  /* RGET */
        case 0x42: vu_rinit(&V1R, is, fsf); break;                                         /* RINIT */
        case 0x43: V1R.vi[VI_R] = 0x3F800000u | ((V1R.vi[VI_R] ^ V1R.vf[is].uw[fsf]) & 0x007FFFFFu); break;  /* RXOR */
        case 0x64: if (it) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) V1R.vf[it].f[k] = T->p; break; /* MFP */
        case 0x68: SETVI(it, vif1_top()); break;                                           /* XTOP */
        case 0x69: SETVI(it, vif1_itop()); break;                                          /* XITOP */
        case 0x6C: vu1_xgkick(VI(is)); break;                                              /* XGKICK */
        case 0x70: case 0x71: case 0x72: case 0x73: {                                      /* ESADD ERSADD ELENG ERLENG */
            const U128 *v = &V1R.vf[is];
            float s = v->f[0] * v->f[0] + v->f[1] * v->f[1] + v->f[2] * v->f[2];
            static const int lat[4] = {11, 18, 18, 24};
            float r = idx == 0x70 ? s : idx == 0x71 ? 1.0f / s : idx == 0x72 ? sqrtf(s) : 1.0f / sqrtf(s);
            v1_p_start(T, r, lat[idx - 0x70]);
            break;
        }
        case 0x74: v1_p_start(T, atan2f(V1R.vf[is].f[1], V1R.vf[is].f[0]), 54); break;       /* EATANxy */
        case 0x75: v1_p_start(T, atan2f(V1R.vf[is].f[2], V1R.vf[is].f[0]), 54); break;       /* EATANxz */
        case 0x76: v1_p_start(T, V1R.vf[is].f[0] + V1R.vf[is].f[1] + V1R.vf[is].f[2] + V1R.vf[is].f[3], 12); break; /* ESUM */
        case 0x78: v1_p_start(T, sqrtf(fabsf(V1R.vf[is].f[fsf])), 12); break;                /* ESQRT */
        case 0x79: v1_p_start(T, 1.0f / sqrtf(fabsf(V1R.vf[is].f[fsf])), 18); break;         /* ERSQRT */
        case 0x7A: v1_p_start(T, 1.0f / V1R.vf[is].f[fsf], 12); break;                        /* ERCPR */
        case 0x7B: v1_p_wait(T); break;                                                     /* WAITP */
        case 0x7C: v1_p_start(T, sinf(V1R.vf[is].f[fsf]), 29); break;                         /* ESIN */
        case 0x7D: v1_p_start(T, atanf(V1R.vf[is].f[fsf]), 54); break;                        /* EATAN */
        case 0x7E: v1_p_start(T, expf(-V1R.vf[is].f[fsf]), 44); break;                        /* EEXP */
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

/* the VF registers an op reads (for stalls), roughly: fs and ft */
V1INLINE void v1_upper_reads(uint32_t w, int *a, int *b) { *a = (int)((w >> 11) & 31); *b = (int)((w >> 16) & 31); }
V1INLINE void v1_lower_reads(uint32_t w, int *a, int *b) {
    uint32_t op = w >> 25;
    if (op == 0x01 || op == 0x40) { *a = (int)((w >> 11) & 31); *b = (int)((w >> 16) & 31); }
    else { *a = 0; *b = 0; }
}
/* the VF register an upper op writes with FMAC latency */
/* which flags the upper op sets: 0 none, 1 MAC/status, 2 clip (follows
 * v1_upper's decode). With the pair's words as constants (recompiled code)
 * this folds at build time, so pairs that set no flags skip the flag
 * pipeline entirely. */
V1INLINE int v1_upper_flag_kind(uint32_t w) {
    int fn = (int)(w & 63);
    if (fn < 0x3C) {
        if (fn < 0x1C) return (fn >> 2) == 4 || (fn >> 2) == 5 ? 0 : 1;      /* MAXbc / MINIbc: none */
        if (fn == 0x1D || fn == 0x1F || fn == 0x2B || fn == 0x2F) return 0;  /* MAXi MINIi MAX MINI */
        return fn <= 0x2E ? 1 : 0;
    }
    int idx = (int)(((w >> 6) & 31) << 2) | (int)(w & 3);
    if (idx < 0x10) return 1;                                             /* ADDA..MSUBA bc */
    if (idx <= 0x17 || idx == 0x1D || idx == 0x2F) return 0;              /* ITOF FTOI ABS NOP */
    if (idx == 0x1F) return 2;                                            /* CLIP */
    if (idx <= 0x2E && idx != 0x2B) return 1;
    return 0;
}

V1INLINE int v1_upper_writes(uint32_t w) {
    int fn = (int)(w & 63);
    if (fn < 0x3C) return (int)((w >> 6) & 31);
    int idx = (int)(((w >> 6) & 31) << 2) | (int)(w & 3);
    if ((idx >= 0x10 && idx <= 0x17) || idx == 0x1D) return (int)((w >> 16) & 31);
    return -1;
}
/* does the lower op touch VF registers (then it must see them as before the upper op)? */
V1INLINE int v1_lower_vf(uint32_t hi, uint32_t lo) {
    uint32_t lop = lo >> 25;
    return !(hi & 0x80000000u) &&
        !(lop == 0x04 || lop == 0x05 || lop == 0x08 || lop == 0x09 || (lop >= 0x10 && lop <= 0x2F) ||
          lo == 0x8000033Cu /* move vf0, vf0: the usual lower nop */ || (lop == 0x40 && (lo & 0x3F) < 0x3C));
}

/* one instruction pair; returns the next pair's index, or -1 when the
 * program has ended (E bit, after its delay slot) */
/* a program run: the timing model is copied in and written back */
V1INLINE void vu1_run_begin(Vu1Run *st) {
    st->end_after = 0;
    st->branch_pending = 0;
    st->branch_target = 0;
    st->vi_hazard = -1;
    st->vi_hazard_old = 0;
    st->t = g_v1.t;
    /* between programs the pipeline has long drained on hardware */
    v1_commit_flags(&st->t, 1);
    st->t.mac_tail = g_v1.mac;
    st->t.status_tail = g_v1.status;
    st->t.clip_tail = V1R.vi[VI_CLIP];
}
V1INLINE void vu1_run_end(const Vu1Run *st) { g_v1.t = st->t; }

/* fskip (recompiled code only, from tools/vu1gen.py): this pair's flag update
 * is superseded before any flag test can see it (a later flag-setting pair
 * follows in straight-line code, with no flag test, branch or end within the
 * latency window): keep it only in the newest-value tracking, do not queue it.
 * The interpreter always passes 0. */
/* tm (timing mask, recompiled code only, from tools/vu1gen.py): which stall
 * checks this pair needs (bits 0-3: the upper op's two reads, the lower op's
 * two) and whether its write's ready time must be stored (bit 4). A register
 * can only still be pending if one of the previous 3 pairs wrote it (each
 * pair takes at least a cycle; results are ready 4 cycles after the write), so
 * in straight-line code most checks and stores are provably no-ops. The
 * interpreter passes V1_TM_ALL. */
#define V1_TM_ALL 0x1F
/* sm (static mask, recompiled code only, from tools/vu1gen.py): what this
 * pair can need, known when the code is generated; the interpreter passes
 * V1_SM_ALL (everything checked, "flags used" read at run time).
 *   1  the Q/P commit (the pair reads Q or P)
 *   2  the pending-branch check (the previous pair branches)
 *   4  the end check (the previous pair has the E bit)
 *   8  the vf0 reset (the pair can write vf0)
 *   32 "flags used" is given by bit 16 (the image's FSxx/FMxx use) */
#define V1_SM_ALL 0x0F
V1INLINE int vu1_step_ft(Vu1Run *st, uint32_t pc, uint32_t lo, uint32_t hi, int fskip, int tm, int sm) {
    const int fu = (sm & 32) ? ((sm & 16) != 0) : g_v1.flags_used;
    /* stalls: wait until the registers this pair reads are ready */
    int a, b, c2, d;
    v1_upper_reads(hi, &a, &b);
    v1_lower_reads(lo, &c2, &d);
    uint64_t need = 0;
    if (tm & 1) need = st->t.vf_ready[a];
    if ((tm & 2) && st->t.vf_ready[b] > need) need = st->t.vf_ready[b];
    /* (with the I bit the lower word is a constant, yet it is decoded for
     * stalls here as the interpreter always did; revisit separately) */
    if ((tm & 4) && st->t.vf_ready[c2] > need) need = st->t.vf_ready[c2];
    if ((tm & 8) && st->t.vf_ready[d] > need) need = st->t.vf_ready[d];
    if (need > st->t.cycle) st->t.cycle = need;
    if (sm & 1) v1_commit_pending(&st->t);
    if (hi & 0x80000000u) V1R.vi[VI_I] = lo;       /* I bit: the lower word is I */
    /* the lower op sees VF registers as they were before the upper op (and
     * the upper result wins when both write one) */
    int lower_vf = v1_lower_vf(hi, lo);
    int uw = lower_vf ? v1_upper_writes(hi) : -1;
    U128 old = {0};
    if (uw > 0) old = V1R.vf[uw];
    /* the upper op works on the newest flags (sticky status bits accumulate
     * through the pipeline); what it sets is queued, the lower op and the
     * next pairs see the committed flags until the update is due */
    int fk = v1_upper_flag_kind(hi);
    int track = fk == 2 || (fk == 1 && fu);
    uint32_t c_mac = 0, c_status = 0, c_clip = 0;
    if (track) {
        c_mac = g_v1.mac; c_status = g_v1.status; c_clip = V1R.vi[VI_CLIP];
        g_v1.mac = st->t.mac_tail; g_v1.status = st->t.status_tail; V1R.vi[VI_CLIP] = st->t.clip_tail;
    }
    int written = v1_upper(hi, fu);
    if (track && fskip) {
        st->t.mac_tail = g_v1.mac; st->t.status_tail = g_v1.status; st->t.clip_tail = V1R.vi[VI_CLIP];
    } else if (track) {             /* always queued (a skipped update before it relies on that) */
        /* the new flags this op produced (the registers hold them right now) */
        uint32_t n_mac = g_v1.mac, n_status = g_v1.status, n_clip = V1R.vi[VI_CLIP];
        if (st->t.fq_n == 8) {          /* full: commit what is due (at most 4 are not) */
            g_v1.mac = c_mac; g_v1.status = c_status; V1R.vi[VI_CLIP] = c_clip;
            v1_commit_flags(&st->t, 0);
            if (st->t.fq_n == 8) {      /* cannot happen with a 4-cycle latency */
                uint64_t cyc = st->t.cycle;
                st->t.cycle = st->t.fq[st->t.fq_head].ready;
                v1_commit_flags(&st->t, 0);
                st->t.cycle = cyc;
            }
            c_mac = g_v1.mac; c_status = g_v1.status; c_clip = V1R.vi[VI_CLIP];
        }
        Vu1Flags *f = &st->t.fq[(st->t.fq_head + st->t.fq_n++) & 7];
        f->ready = st->t.cycle + V1_FLAG_LATENCY;
        f->mac = n_mac; f->status = n_status; f->clip = n_clip;
        st->t.mac_tail = n_mac; st->t.status_tail = n_status; st->t.clip_tail = n_clip;
    }
    if (track) { g_v1.mac = c_mac; g_v1.status = c_status; V1R.vi[VI_CLIP] = c_clip; }
    U128 neu = {0};
    if (written > 0 && lower_vf) { neu = V1R.vf[written]; V1R.vf[written] = old; }
    Vu1Lower L = {0, 0, -1, 0};
    if (!(hi & 0x80000000u)) {
        v1_lower(&st->t, lo, pc, &L, st->vi_hazard, st->vi_hazard_old);
        /* FCSET / FSSET write the flags directly: the pipeline's newest
         * values follow when nothing is pending. Only after those two: any
         * other pair may follow a skipped update (fskip) whose values live
         * only in the newest-value tracking, and resetting it there drops
         * them (the clip history lost an entry: wrong clipping, stretched
         * triangles; found 2026-12-02 on the skipped pair itself, 2026-12-06
         * on the pairs after it). Without skips this is the same as resetting
         * on every pair: nothing else makes the two differ. The analysis
         * never puts FCSET/FSSET in a skip's window (tools/vu1gen.py). */
        uint32_t lop = lo >> 25;
        if (!st->t.fq_n && (lop == 0x11 || lop == 0x15)) {
            st->t.status_tail = g_v1.status; st->t.clip_tail = V1R.vi[VI_CLIP]; st->t.mac_tail = g_v1.mac;
        }
    }
    if (written > 0) {
        if (lower_vf) V1R.vf[written] = neu;
        if (tm & 16) st->t.vf_ready[written] = st->t.cycle + 4;
    }
    if (sm & 8) {
        V1R.vf[0].f[0] = V1R.vf[0].f[1] = V1R.vf[0].f[2] = 0.0f;
        V1R.vf[0].f[3] = 1.0f;
    }
    st->vi_hazard = L.vi_written;
    st->vi_hazard_old = L.vi_old;
    st->t.cycle++;
    st->t.steps++;
    uint32_t next = (pc + 1) & 0x7FF;
    if ((sm & 2) && st->branch_pending) { next = st->branch_target & 0x7FF; st->branch_pending = 0; }
    if (L.branch) { st->branch_pending = 1; st->branch_target = L.target; }
    if ((sm & 4) && st->end_after) { g_v1.tpc = next; return -1; }
    if (hi & 0x40000000u) st->end_after = 1;     /* E bit */
    return (int)next;
}

V1INLINE int vu1_step_f(Vu1Run *st, uint32_t pc, uint32_t lo, uint32_t hi, int fskip) {
    return vu1_step_ft(st, pc, lo, hi, fskip, V1_TM_ALL, V1_SM_ALL);
}
V1INLINE int vu1_step(Vu1Run *st, uint32_t pc, uint32_t lo, uint32_t hi) { return vu1_step_ft(st, pc, lo, hi, 0, V1_TM_ALL, V1_SM_ALL); }

#endif
