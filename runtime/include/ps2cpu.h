/* The Emotion Engine's state and the primitives the recompiled code uses.
 *
 * Every recompiled function has the signature `void f_XXXXXXXX(Cpu *c)`.
 * The guest's GPRs, HI/LO, FPU, VU0 and COP0 live in Cpu; guest memory is
 * reached only through the ld/st helpers below, which take a guest address.
 */
#ifndef PS2CPU_H
#define PS2CPU_H

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <emmintrin.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

typedef unsigned __int128 u128_t;

typedef union U128 {
    u128_t q;
    uint64_t ud[2];
    int64_t sd[2];
    uint32_t uw[4];
    int32_t sw[4];
    uint16_t uh[8];
    int16_t sh[8];
    uint8_t ub[16];
    int8_t sb[16];
    float f[4];
} U128;

typedef union FReg {
    float f;
    uint32_t u;
    int32_t s;
} FReg;

/* VU0 integer/control register indices (cfc2/ctc2 numbering) */
enum {
    VI_STATUS = 16, VI_MAC = 17, VI_CLIP = 18, VI_R = 20, VI_I = 21, VI_Q = 22,
    VI_P = 23, VI_TPC = 26, VI_CMSAR0 = 27, VI_FBRST = 28, VI_VPUSTAT = 29, VI_CMSAR1 = 31
};

typedef struct Cpu {
    U128 r[32];
    U128 hi, lo;          /* ud[0]: HI/LO, ud[1]: HI1/LO1 (the MMI pipeline) */
    uint32_t sa;          /* shift amount register, in bytes */
    FReg f[32];
    FReg facc;
    uint32_t fcr31;
    U128 vf[32];
    uint32_t vi[32];
    U128 vacc;
    uint32_t cop0[32];
    int32_t budget;       /* instructions until the next preemption check */
    int32_t depth;        /* shadow call stack (EP_DEBUG_STACK builds) */
    uint32_t stack[512];
    uint32_t pc;          /* last known guest pc, for diagnostics */
    void *thread;         /* the runtime's thread record */
    void *eh_top;         /* innermost EhFrame: functions with C++ landing pads now running */
} Cpu;

/* ---- C++ exceptions (docs/CPP_EXCEPTIONS.md) -----------------------------
 * GCC's unwinder ends by "returning" into a landing pad of a function further up
 * the guest stack (__builtin_eh_return). Recompiled, that function is a C frame
 * further up the host stack: each function with landing pads records a resume
 * point on entry (EH_FRAME), and ee_eh_install jumps back to it (eh_ctx_restore,
 * same fiber), which then runs the landing pad as a secondary entry. */
typedef struct EhFrame {
    struct EhFrame *prev;
    Cpu *cpu;
    uint32_t start, end;  /* the guest function (the range of its exception table) */
    uint32_t sp;          /* guest sp on entry */
    uint32_t target;      /* the landing pad to resume at */
    int32_t depth;        /* shadow call stack depth (EP_DEBUG_STACK) */
    /* eh_ctx_save's buffer (eh.c): every register a Windows x64 function must keep
     * (rbx rbp rdi rsi r12-r15, rsp, the return address, xmm6-15). __builtin_setjmp
     * kept only sp and fp, and its fp was wrong where a function sets rbp to an offset
     * inside its frame: the Diag build died after the pub's game of skill (2026-12-12) */
    uint64_t jb[30] __attribute__((aligned(16)));
} EhFrame;
static inline void eh_pop(EhFrame *f) { f->cpu->eh_top = f->prev; }
#define EH_FRAME(c, s, e)                                                                 \
    EhFrame eh_frame __attribute__((cleanup(eh_pop))) = {                                 \
        (EhFrame *)(c)->eh_top, (c), (s), (e), (c)->r[29].uw[0], 0, (c)->depth, {0}};    \
    (c)->eh_top = &eh_frame
/* eh_ctx_save returns 0 when called and 1 when ee_eh_install comes back to it, with
 * the registers it had (like setjmp: locals changed after it are not to be trusted).
 * The resumed path takes the Cpu from eh_resume_cpu and the pad from it; the
 * function's own exit then restores the caller's registers as usual. */
int eh_ctx_save(uint64_t *jb) __attribute__((returns_twice));
__attribute__((noreturn)) void eh_ctx_restore(uint64_t *jb);
#define EH_RESUMED() eh_ctx_save(eh_frame.jb)
#define EH_TARGET(c) (((EhFrame *)(c)->eh_top)->target)
Cpu *eh_resume_cpu(void);
void ee_eh_install(Cpu *c);   /* the unwinder's exit with ra = a landing pad: never returns */

/* ---- memory ------------------------------------------------------------ */
extern uint8_t *g_ram;          /* 32 MB of EE main RAM */
extern uint8_t g_spr[0x4000];   /* 16 KB scratchpad */
#define CODE_PATCH_SETS 16
extern volatile uint8_t g_code_patch[CODE_PATCH_SETS];   /* code_patches.c: patched instructions' switches */
/* code patches that call the runtime (config/code_patches.txt) */
void target_info_buttons(Cpu *c);   /* target_info.c */
void target_info_combo_buttons(Cpu *c);
void target_info_input(Cpu *c);
void target_info_tree(Cpu *c);
void target_info_popped(Cpu *c);
uint32_t jukebox_title_count(uint32_t game_count);   /* jukebox.c */
uint32_t jukebox_title_lit(uint32_t cursor);
void jukebox_title_cursor(Cpu *c);
uint32_t jukebox_title_result(uint32_t cursor);
int jukebox_title_chosen(Cpu *c);

uint8_t mem_read8_slow(uint32_t a);
uint16_t mem_read16_slow(uint32_t a);
uint32_t mem_read32_slow(uint32_t a);
uint64_t mem_read64_slow(uint32_t a);
U128 mem_read128_slow(uint32_t a);
void mem_write8_slow(uint32_t a, uint8_t v);
void mem_write16_slow(uint32_t a, uint16_t v);
void mem_write32_slow(uint32_t a, uint32_t v);
void mem_write64_slow(uint32_t a, uint64_t v);
void mem_write128_slow(uint32_t a, U128 v);

/* main RAM and its kseg/uncached mirrors fold to the 32 MB array */
#define RAMOFF(a) ((a) & 0x1FFFFFFFu)
#define IS_RAM(p) ((p) < 0x02000000u)

/* EP_WATCH_READS="addr,len" (diagnostic builds): log every guest read of that
 * RAM range with the guest call stack (dispatch_rt.c ep_rwatch_hit): who uses a
 * table entry, e.g. which code asks for a sprite (docs/TEXTURE_MAP.md) */
/* diagnostic builds: the loads and stores always inlined, so a watch hit's return address
 * is inside the recompiled function (tools/host_pc.py maps it to the guest instruction) */
#ifdef EP_DEBUG_STACK
#define LDST_INLINE static inline __attribute__((always_inline))
#else
#define LDST_INLINE static inline
#endif
#ifdef EP_DEBUG_STACK
extern uint32_t g_rwatch_lo, g_rwatch_len;
void ep_rwatch_hit(uint32_t a, int bytes);
#define WATCH_LD(p, a, bytes) do { if (UNLIKELY((p) - g_rwatch_lo < g_rwatch_len)) ep_rwatch_hit(a, bytes); } while (0)
#else
#define WATCH_LD(p, a, bytes) do { } while (0)
#endif
#define DEF_LD(bits, T, slow)                                         \
    LDST_INLINE T ld##bits(uint32_t a) {                              \
        uint32_t p = RAMOFF(a);                                       \
        WATCH_LD(p, a, (bits) / 8);                                   \
        if (LIKELY(IS_RAM(p))) { T v; memcpy(&v, g_ram + p, sizeof v); return v; } \
        return slow(a);                                               \
    }
DEF_LD(8, uint8_t, mem_read8_slow)
DEF_LD(16, uint16_t, mem_read16_slow)
DEF_LD(32, uint32_t, mem_read32_slow)
DEF_LD(64, uint64_t, mem_read64_slow)
/* EP_WATCH_WRITES="addr,len" (diagnostic builds, EP_DEBUG_STACK): log every
 * guest write into that RAM range with the value and the recompiled function
 * that made it (runtime/src/dispatch_rt.c ep_watch_hit) */
#ifdef EP_DEBUG_STACK
extern uint32_t g_watch_lo, g_watch_len;
void ep_watch_hit(uint32_t a, int bytes, uint64_t v);
#define WATCH_ST(p, a, bytes, v) do { if (UNLIKELY((p) - g_watch_lo < g_watch_len)) ep_watch_hit(a, bytes, v); } while (0)
#else
#define WATCH_ST(p, a, bytes, v) do { } while (0)
#endif
#define DEF_ST(bits, T, slow)                                         \
    LDST_INLINE void st##bits(uint32_t a, T v) {                      \
        uint32_t p = RAMOFF(a);                                       \
        WATCH_ST(p, a, (bits) / 8, (uint64_t)v);                      \
        if (LIKELY(IS_RAM(p))) { memcpy(g_ram + p, &v, sizeof v); return; } \
        slow(a, v);                                                   \
    }
DEF_ST(8, uint8_t, mem_write8_slow)
DEF_ST(16, uint16_t, mem_write16_slow)
DEF_ST(32, uint32_t, mem_write32_slow)
DEF_ST(64, uint64_t, mem_write64_slow)

LDST_INLINE U128 ld128(uint32_t a) {
    a &= ~15u;
    uint32_t p = RAMOFF(a);
    WATCH_LD(p, a, 16);
    if (LIKELY(IS_RAM(p))) { U128 v; memcpy(&v, g_ram + p, 16); return v; }
    return mem_read128_slow(a);
}
LDST_INLINE void st128(uint32_t a, U128 v) {
    a &= ~15u;
    uint32_t p = RAMOFF(a);
    WATCH_ST(p, a, 16, v.ud[0]);
    if (LIKELY(IS_RAM(p))) { memcpy(g_ram + p, &v, 16); return; }
    mem_write128_slow(a, v);
}

/* unaligned left/right loads and stores (little-endian R5900) */
static inline uint32_t op_lwl(uint32_t a, uint32_t rt) {
    uint32_t sh = (a & 3) * 8, w = ld32(a & ~3u);
    return (rt & (0x00FFFFFFu >> sh)) | (w << (24 - sh));
}
static inline uint32_t op_lwr(uint32_t a, uint32_t rt) {
    uint32_t sh = (a & 3) * 8, w = ld32(a & ~3u);
    return (rt & ~(0xFFFFFFFFu >> sh)) | (w >> sh);
}
static inline uint64_t op_ldl(uint32_t a, uint64_t rt) {
    uint32_t sh = (a & 7) * 8; uint64_t w = ld64(a & ~7u);
    return (rt & (0x00FFFFFFFFFFFFFFull >> sh)) | (w << (56 - sh));
}
static inline uint64_t op_ldr(uint32_t a, uint64_t rt) {
    uint32_t sh = (a & 7) * 8; uint64_t w = ld64(a & ~7u);
    return (rt & ~(0xFFFFFFFFFFFFFFFFull >> sh)) | (w >> sh);
}
static inline void op_swl(uint32_t a, uint32_t rt) {
    uint32_t sh = (a & 3) * 8, w = ld32(a & ~3u);
    st32(a & ~3u, (w & ~(0xFFFFFFFFu >> (24 - sh))) | (rt >> (24 - sh)));
}
static inline void op_swr(uint32_t a, uint32_t rt) {
    uint32_t sh = (a & 3) * 8, w = ld32(a & ~3u);
    st32(a & ~3u, (w & ~(0xFFFFFFFFu << sh)) | (rt << sh));
}
static inline void op_sdl(uint32_t a, uint64_t rt) {
    uint32_t sh = (a & 7) * 8; uint64_t w = ld64(a & ~7u);
    st64(a & ~7u, (w & ~(0xFFFFFFFFFFFFFFFFull >> (56 - sh))) | (rt >> (56 - sh)));
}
static inline void op_sdr(uint32_t a, uint64_t rt) {
    uint32_t sh = (a & 7) * 8; uint64_t w = ld64(a & ~7u);
    st64(a & ~7u, (w & ~(0xFFFFFFFFFFFFFFFFull << sh)) | (rt << sh));
}

/* ---- control flow into the runtime ----------------------------------- */
typedef void (*GuestFn)(Cpu *c);
void call_addr(Cpu *c, uint32_t target);       /* jalr / unknown jal target */
void ee_syscall(Cpu *c, uint32_t pc);
void ee_break(Cpu *c, uint32_t pc);
void ee_preempt(Cpu *c, uint32_t pc);           /* time slice ran out */
void ee_unhandled(Cpu *c, uint32_t pc, const char *what);
uint32_t ee_mfc0(Cpu *c, int reg);
void ee_mtc0(Cpu *c, int reg, uint32_t v);
void ee_eret(Cpu *c, uint32_t pc);
void ee_ei(Cpu *c);
void ee_di(Cpu *c);
void vu0_ctc2(Cpu *c, int reg, uint32_t v);
void vu0_callms(Cpu *c, uint32_t addr);
extern uint8_t g_vu0_data[0x1000];

/* the shadow call stack: each recompiled function records its address on
 * entry and drops it on every return path (clang's cleanup attribute) */
#ifdef EP_DEBUG_STACK
static inline void shadow_pop(Cpu **cp) { if ((*cp)->depth > 0) (*cp)->depth--; }
extern uint32_t g_ep_break;
extern uint32_t *g_break_map;   /* EP_BREAK="a,b,...": one bit per function address */
void ep_break_hit(Cpu *c, uint32_t addr);
#define FN_ENTER(c, a)                                                    \
    if (UNLIKELY(g_break_map != NULL) &&                                  \
        (g_break_map[((a) >> 7) & 0x3FFFF] >> (((a) >> 2) & 31) & 1)) ep_break_hit((c), (a)); \
    Cpu *shadow_guard __attribute__((cleanup(shadow_pop))) = (c);         \
    if ((c)->depth < 512) (c)->stack[(c)->depth] = (a);                   \
    (c)->depth++
#else
#define FN_ENTER(c, a) ((void)0)
#endif

/* the preemption check on backward branches: cheap counter, slow path rare */
#define BUDGET_TICK(c, pc_) do { if (UNLIKELY(--(c)->budget < 0)) ee_preempt((c), (pc_)); } while (0)

/* ---- integer helpers ---------------------------------------------------- */
#define SE32(x) ((uint64_t)(int64_t)(int32_t)(uint32_t)(x))

static inline void op_mult(Cpu *c, int p, int32_t a, int32_t b, int rd) {
    int64_t r = (int64_t)a * b;
    c->lo.ud[p] = SE32(r); c->hi.ud[p] = SE32(r >> 32);
    if (rd) c->r[rd].ud[0] = c->lo.ud[p];
}
static inline void op_multu(Cpu *c, int p, uint32_t a, uint32_t b, int rd) {
    uint64_t r = (uint64_t)a * b;
    c->lo.ud[p] = SE32(r); c->hi.ud[p] = SE32(r >> 32);
    if (rd) c->r[rd].ud[0] = c->lo.ud[p];
}
static inline void op_madd(Cpu *c, int p, int32_t a, int32_t b, int rd) {
    int64_t acc = (int64_t)(((uint64_t)c->hi.uw[p * 2] << 32) | c->lo.uw[p * 2]);
    int64_t r = acc + (int64_t)a * b;
    c->lo.ud[p] = SE32(r); c->hi.ud[p] = SE32(r >> 32);
    if (rd) c->r[rd].ud[0] = c->lo.ud[p];
}
static inline void op_maddu(Cpu *c, int p, uint32_t a, uint32_t b, int rd) {
    uint64_t acc = ((uint64_t)c->hi.uw[p * 2] << 32) | c->lo.uw[p * 2];
    uint64_t r = acc + (uint64_t)a * b;
    c->lo.ud[p] = SE32(r); c->hi.ud[p] = SE32(r >> 32);
    if (rd) c->r[rd].ud[0] = c->lo.ud[p];
}
static inline void op_div(Cpu *c, int p, int32_t a, int32_t b) {
    if (b == 0) { c->lo.ud[p] = SE32(a < 0 ? 1 : -1); c->hi.ud[p] = SE32(a); }
    else if (a == INT32_MIN && b == -1) { c->lo.ud[p] = SE32(INT32_MIN); c->hi.ud[p] = 0; }
    else { c->lo.ud[p] = SE32(a / b); c->hi.ud[p] = SE32(a % b); }
}
static inline void op_divu(Cpu *c, int p, uint32_t a, uint32_t b) {
    if (b == 0) { c->lo.ud[p] = SE32(0xFFFFFFFFu); c->hi.ud[p] = SE32(a); }
    else { c->lo.ud[p] = SE32(a / b); c->hi.ud[p] = SE32(a % b); }
}

/* ---- FPU: the R5900's single precision has no infinities or NaNs ------- */
#define FLT_MAXBITS 0x7F7FFFFFu
static inline float fpu_fix(float v) {
    uint32_t u; memcpy(&u, &v, 4);
    if (UNLIKELY((u & 0x7F800000u) == 0x7F800000u)) u = (u & 0x80000000u) | FLT_MAXBITS;
    else if (UNLIKELY((u & 0x7F800000u) == 0)) u &= 0x80000000u;   /* denormal -> 0 */
    memcpy(&v, &u, 4); return v;
}
/* operands: denormals read as 0; exponent 255 is an ordinary number on the
 * R5900/VU (no Inf/NaN), read as +-FLT_MAX. Games use 0xFFFFFFFF as "lowest
 * value" (Eternal Poison's highest-cell search): as an x86 NaN every compare
 * with it is false. */
static inline float fpu_in(float v) {
    uint32_t u; memcpy(&u, &v, 4);
    uint32_t e = u & 0x7F800000u;
    if (UNLIKELY(e == 0)) { u &= 0x80000000u; memcpy(&v, &u, 4); }
    else if (UNLIKELY(e == 0x7F800000u)) { u = (u & 0x80000000u) | FLT_MAXBITS; memcpy(&v, &u, 4); }
    return v;
}
#define FA(n) fpu_in(c->f[n].f)
static inline float fpu_div(Cpu *c, float a, float b) {
    if (UNLIKELY(b == 0.0f)) {
        uint32_t ua, ub, r; memcpy(&ua, &a, 4); memcpy(&ub, &b, 4);
        r = ((ua ^ ub) & 0x80000000u) | FLT_MAXBITS;
        c->fcr31 |= (a == 0.0f) ? 0x20040u : 0x10020u;   /* I / D sticky + cause */
        float f; memcpy(&f, &r, 4); return f;
    }
    return fpu_fix(a / b);
}
static inline float fpu_sqrt(float a) { return sqrtf(fabsf(a)); }
static inline float fpu_rsqrt(Cpu *c, float a, float b) {
    if (UNLIKELY(b == 0.0f)) return fpu_div(c, a, 0.0f);
    return fpu_fix(a / sqrtf(fabsf(b)));
}
static inline int32_t fpu_cvtw(float a) {
    uint32_t u; memcpy(&u, &a, 4);
    if ((u & 0x7F800000u) <= 0x4E800000u) return (int32_t)a;
    return (u & 0x80000000u) ? INT32_MIN : INT32_MAX;
}
#define FCOND 0x00800000u

/* ---- MMI ---------------------------------------------------------------- */
static inline U128 U(uint64_t lo, uint64_t hi) { U128 r; r.ud[0] = lo; r.ud[1] = hi; return r; }
#define LANES(T, N, field, expr) { U128 r; for (int k = 0; k < (N); k++) { T x = a.field[k], y = b.field[k]; (void)x; (void)y; r.field[k] = (expr); } return r; }
static inline U128 mmi_paddh(U128 a, U128 b) LANES(int16_t, 8, uh, (uint16_t)(x + y))
static inline U128 mmi_paddw(U128 a, U128 b) LANES(uint32_t, 4, uw, x + y)
static inline U128 mmi_psubw(U128 a, U128 b) LANES(uint32_t, 4, uw, x - y)
static inline U128 mmi_psubb(U128 a, U128 b) LANES(uint8_t, 16, ub, (uint8_t)(x - y))
static inline U128 mmi_padduw(U128 a, U128 b) LANES(uint32_t, 4, uw, (uint64_t)x + y > 0xFFFFFFFFu ? 0xFFFFFFFFu : x + y)
static inline U128 mmi_psubuw(U128 a, U128 b) LANES(uint32_t, 4, uw, x > y ? x - y : 0)
static inline U128 mmi_padduh(U128 a, U128 b) LANES(uint16_t, 8, uh, (uint32_t)x + y > 0xFFFF ? 0xFFFF : x + y)
static inline U128 mmi_paddub(U128 a, U128 b) LANES(uint8_t, 16, ub, (uint32_t)x + y > 0xFF ? 0xFF : x + y)
static inline U128 mmi_psubub(U128 a, U128 b) LANES(uint8_t, 16, ub, x > y ? x - y : 0)
static inline U128 mmi_pminh(U128 a, U128 b) LANES(int16_t, 8, sh, x < y ? x : y)
static inline U128 mmi_pmaxh(U128 a, U128 b) LANES(int16_t, 8, sh, x > y ? x : y)
static inline U128 mmi_pcgth(U128 a, U128 b) LANES(int16_t, 8, uh, x > y ? 0xFFFF : 0)
static inline U128 mmi_pand(U128 a, U128 b) { a.q &= b.q; return a; }
static inline U128 mmi_por(U128 a, U128 b) { a.q |= b.q; return a; }
static inline U128 mmi_pxor(U128 a, U128 b) { a.q ^= b.q; return a; }
static inline U128 mmi_pnor(U128 a, U128 b) { a.q = ~(a.q | b.q); return a; }
static inline U128 mmi_pcpyld(U128 s, U128 t) { return U(t.ud[0], s.ud[0]); }
static inline U128 mmi_pcpyud(U128 s, U128 t) { return U(s.ud[1], t.ud[1]); }
static inline U128 mmi_pcpyh(U128 t) {
    U128 r; for (int k = 0; k < 4; k++) { r.uh[k] = t.uh[0]; r.uh[k + 4] = t.uh[4]; } return r;
}
static inline U128 mmi_pextlw(U128 s, U128 t) { U128 r; r.uw[0] = t.uw[0]; r.uw[1] = s.uw[0]; r.uw[2] = t.uw[1]; r.uw[3] = s.uw[1]; return r; }
static inline U128 mmi_pextuw(U128 s, U128 t) { U128 r; r.uw[0] = t.uw[2]; r.uw[1] = s.uw[2]; r.uw[2] = t.uw[3]; r.uw[3] = s.uw[3]; return r; }
static inline U128 mmi_pextlh(U128 s, U128 t) { U128 r; for (int k = 0; k < 4; k++) { r.uh[2 * k] = t.uh[k]; r.uh[2 * k + 1] = s.uh[k]; } return r; }
static inline U128 mmi_pextlb(U128 s, U128 t) { U128 r; for (int k = 0; k < 8; k++) { r.ub[2 * k] = t.ub[k]; r.ub[2 * k + 1] = s.ub[k]; } return r; }
static inline U128 mmi_pextub(U128 s, U128 t) { U128 r; for (int k = 0; k < 8; k++) { r.ub[2 * k] = t.ub[k + 8]; r.ub[2 * k + 1] = s.ub[k + 8]; } return r; }
static inline U128 mmi_ppacw(U128 s, U128 t) { U128 r; r.uw[0] = t.uw[0]; r.uw[1] = t.uw[2]; r.uw[2] = s.uw[0]; r.uw[3] = s.uw[2]; return r; }
static inline U128 mmi_ppach(U128 s, U128 t) { U128 r; for (int k = 0; k < 4; k++) { r.uh[k] = t.uh[2 * k]; r.uh[k + 4] = s.uh[2 * k]; } return r; }
static inline U128 mmi_ppacb(U128 s, U128 t) { U128 r; for (int k = 0; k < 8; k++) { r.ub[k] = t.ub[2 * k]; r.ub[k + 8] = s.ub[2 * k]; } return r; }
static inline U128 mmi_ppac5(U128 t) {
    U128 r; for (int k = 0; k < 4; k++) { uint32_t w = t.uw[k];
        r.uw[k] = ((w >> 3) & 0x1F) | ((w >> 6) & 0x3E0) | ((w >> 9) & 0x7C00) | ((w >> 16) & 0x8000); }
    return r;
}
static inline U128 mmi_psllh(U128 t, int s) { U128 r; for (int k = 0; k < 8; k++) r.uh[k] = (uint16_t)(t.uh[k] << (s & 15)); return r; }
static inline U128 mmi_psrlh(U128 t, int s) { U128 r; for (int k = 0; k < 8; k++) r.uh[k] = t.uh[k] >> (s & 15); return r; }
static inline U128 mmi_psrah(U128 t, int s) { U128 r; for (int k = 0; k < 8; k++) r.sh[k] = t.sh[k] >> (s & 15); return r; }
static inline U128 mmi_psraw(U128 t, int s) { U128 r; for (int k = 0; k < 4; k++) r.sw[k] = t.sw[k] >> (s & 31); return r; }
static inline U128 mmi_qfsrv(Cpu *c, U128 s, U128 t) {
    unsigned sh = (c->sa & 15) * 8; U128 r;
    if (sh == 0) return t;
    r.q = (t.q >> sh) | (s.q << (128 - sh));
    return r;
}
static inline U128 mmi_pmulth(Cpu *c, U128 s, U128 t) {
    int32_t p[8]; U128 r;
    for (int k = 0; k < 8; k++) p[k] = (int32_t)s.sh[k] * t.sh[k];
    c->lo.sw[0] = p[0]; c->lo.sw[1] = p[1]; c->hi.sw[0] = p[2]; c->hi.sw[1] = p[3];
    c->lo.sw[2] = p[4]; c->lo.sw[3] = p[5]; c->hi.sw[2] = p[6]; c->hi.sw[3] = p[7];
    r.sw[0] = p[0]; r.sw[1] = p[2]; r.sw[2] = p[4]; r.sw[3] = p[6];
    return r;
}
static inline int16_t sat16(int32_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }
static inline U128 mmi_pmfhl(Cpu *c, int fmt) {
    U128 r = {0}, h = c->hi, l = c->lo;
    switch (fmt) {
    case 0: r.uw[0] = l.uw[0]; r.uw[1] = h.uw[0]; r.uw[2] = l.uw[2]; r.uw[3] = h.uw[2]; break;
    case 1: r.uw[0] = l.uw[1]; r.uw[1] = h.uw[1]; r.uw[2] = l.uw[3]; r.uw[3] = h.uw[3]; break;
    case 2: for (int k = 0; k < 2; k++) {
                int64_t v = (int64_t)(((uint64_t)h.uw[2 * k] << 32) | l.uw[2 * k]);
                int32_t s = v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
                r.sd[k] = s; } break;
    case 3: r.uh[0] = l.uh[0]; r.uh[1] = l.uh[2]; r.uh[2] = h.uh[0]; r.uh[3] = h.uh[2];
            r.uh[4] = l.uh[4]; r.uh[5] = l.uh[6]; r.uh[6] = h.uh[4]; r.uh[7] = h.uh[6]; break;
    case 4: r.sh[0] = sat16(l.sw[0]); r.sh[1] = sat16(l.sw[1]); r.sh[2] = sat16(h.sw[0]); r.sh[3] = sat16(h.sw[1]);
            r.sh[4] = sat16(l.sw[2]); r.sh[5] = sat16(l.sw[3]); r.sh[6] = sat16(h.sw[2]); r.sh[7] = sat16(h.sw[3]); break;
    }
    return r;
}

/* ---- VU0 macro mode ----------------------------------------------------- */
/* forced inline: every call passes constants (operation, operand kind, dest mask), which fold
 * away only when inlined; left to the compiler, each file got one generic out-of-line copy that
 * decided them per call (a third of the EE's own work in a 3D attack, 2026-12-24) */
#define VU_INLINE static inline __attribute__((always_inline))
#define VF(n) (c->vf[n])
static inline float vu_fix(float v) { return fpu_fix(v); }
VU_INLINE void vu_write(Cpu *c, int ft, int dest, const float v[4]) {
    if (ft == 0) return;
    for (int k = 0; k < 4; k++)
        if (dest & (8 >> k)) c->vf[ft].f[k] = vu_fix(v[k]);
}
VU_INLINE void vu_acc(Cpu *c, int dest, const float v[4]) {
    for (int k = 0; k < 4; k++)
        if (dest & (8 >> k)) c->vacc.f[k] = vu_fix(v[k]);
}
/* operand t: per component, or one broadcast component, or Q/I */
VU_INLINE float vu_t(Cpu *c, int kind, int ft, int bc, int k) {
    switch (kind) {
    case 0: return c->vf[ft].f[k];
    case 1: return c->vf[ft].f[bc];
    case 2: { float q; memcpy(&q, &c->vi[VI_Q], 4); return q; }
    default: { float i; memcpy(&i, &c->vi[VI_I], 4); return i; }
    }
}
enum { VOP_ADD, VOP_SUB, VOP_MUL, VOP_MADD, VOP_MSUB, VOP_MAX, VOP_MIN };
/* MAC flags of a result (bit 3-k zero, 7-k sign, for the dest fields) and the
 * STATUS Z/S bits with their sticky copies; EE code tests them with cfc2 */
VU_INLINE void vu_flags(Cpu *c, int dest, const float r[4]) {
    uint32_t mac = 0;
    for (int k = 0; k < 4; k++) {
        if (!(dest & (8 >> k))) continue;
        uint32_t u; float v = vu_fix(r[k]); memcpy(&u, &v, 4);
        if (!(u & 0x7F800000u)) mac |= 1u << (3 - k);
        if (u & 0x80000000u) mac |= 1u << (7 - k);
    }
    c->vi[VI_MAC] = mac;
    uint32_t st = (c->vi[VI_STATUS] & ~3u) | ((mac & 0xF) ? 1u : 0u) | ((mac & 0xF0) ? 2u : 0u);
    c->vi[VI_STATUS] = st | ((st & 3u) << 6);
}
/* the per-lane rules (the reference for the vector version below) */
static inline void vu_arith_ref(Cpu *c, int op, int kind, int toacc, int dest, int fd, int fs, int ft, int bc) {
    float r[4];
    for (int k = 0; k < 4; k++) {
        float a = fpu_in(c->vf[fs].f[k]), b = fpu_in(vu_t(c, kind, ft, bc, k)), acc = c->vacc.f[k];
        switch (op) {
        case VOP_ADD: r[k] = a + b; break;
        case VOP_SUB: r[k] = a - b; break;
        case VOP_MUL: r[k] = a * b; break;
        case VOP_MADD: r[k] = acc + a * b; break;
        case VOP_MSUB: r[k] = acc - a * b; break;
        case VOP_MAX: r[k] = a > b ? a : b; break;
        default: r[k] = a < b ? a : b; break;
        }
    }
    if (op != VOP_MAX && op != VOP_MIN) vu_flags(c, dest, r);
    if (toacc) vu_acc(c, dest, r); else vu_write(c, fd, dest, r);
}
/* vu_arith on all four lanes at once (SSE2), with the same results as the per-lane rules above
 * (operands: exponent 0 reads as a signed 0, exponent 255 as +-FLT_MAX; results the same; MAC
 * and STATUS from the stored results). The per-lane version is kept as vu_arith_ref, and
 * tests/vu0_arith_test.c compares both bit for bit on random and special values. */
VU_INLINE __m128 vu_fix4(__m128 v) {        /* fpu_in and fpu_fix, which agree, on 4 lanes */
    __m128i u = _mm_castps_si128(v);
    __m128i e = _mm_and_si128(u, _mm_set1_epi32(0x7F800000));
    __m128i sgn = _mm_and_si128(u, _mm_set1_epi32((int)0x80000000u));
    __m128i z = _mm_cmpeq_epi32(e, _mm_setzero_si128());
    __m128i inf = _mm_cmpeq_epi32(e, _mm_set1_epi32(0x7F800000));
    __m128i big = _mm_or_si128(sgn, _mm_set1_epi32((int)FLT_MAXBITS));
    u = _mm_or_si128(_mm_andnot_si128(_mm_or_si128(z, inf), u),
                     _mm_or_si128(_mm_and_si128(z, sgn), _mm_and_si128(inf, big)));
    return _mm_castsi128_ps(u);
}
VU_INLINE __m128i vu_lanes(int dest) {      /* dest bit 8 >> k selects lane k (x = lane 0) */
    return _mm_set_epi32(dest & 1 ? -1 : 0, dest & 2 ? -1 : 0, dest & 4 ? -1 : 0, dest & 8 ? -1 : 0);
}
VU_INLINE void vu_arith(Cpu *c, int op, int kind, int toacc, int dest, int fd, int fs, int ft, int bc) {
    __m128 a = vu_fix4(_mm_loadu_ps(c->vf[fs].f)), b;
    switch (kind) {
    case 0: b = _mm_loadu_ps(c->vf[ft].f); break;
    case 1: b = _mm_set1_ps(c->vf[ft].f[bc]); break;
    case 2: { float q; memcpy(&q, &c->vi[VI_Q], 4); b = _mm_set1_ps(q); break; }
    default: { float i; memcpy(&i, &c->vi[VI_I], 4); b = _mm_set1_ps(i); break; }
    }
    b = vu_fix4(b);
    __m128 acc = _mm_loadu_ps(c->vacc.f), r;
    switch (op) {
    case VOP_ADD: r = _mm_add_ps(a, b); break;
    case VOP_SUB: r = _mm_sub_ps(a, b); break;
    case VOP_MUL: r = _mm_mul_ps(a, b); break;
    case VOP_MADD: r = _mm_add_ps(acc, _mm_mul_ps(a, b)); break;
    case VOP_MSUB: r = _mm_sub_ps(acc, _mm_mul_ps(a, b)); break;
    case VOP_MAX: r = _mm_max_ps(a, b); break;          /* a > b ? a : b, as the rule */
    default: r = _mm_min_ps(a, b); break;               /* a < b ? a : b */
    }
    r = vu_fix4(r);
    __m128i m = vu_lanes(dest), ru = _mm_castps_si128(r);
    if (op != VOP_MAX && op != VOP_MIN) {
        /* movemask: bit k for lane k; MAC wants bit 3-k (zero) and 7-k (sign) */
        static const uint8_t rev4[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        __m128i zero = _mm_cmpeq_epi32(_mm_and_si128(ru, _mm_set1_epi32(0x7F800000)), _mm_setzero_si128());
        int zm = _mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(zero, m)));
        int sm = _mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(ru, m)));
        uint32_t mac = rev4[zm] | ((uint32_t)rev4[sm] << 4);
        c->vi[VI_MAC] = mac;
        uint32_t st = (c->vi[VI_STATUS] & ~3u) | (zm ? 1u : 0u) | (sm ? 2u : 0u);
        c->vi[VI_STATUS] = st | ((st & 3u) << 6);
    }
    if (toacc) {
        __m128i o = _mm_castps_si128(acc);
        _mm_storeu_ps(c->vacc.f, _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(m, ru), _mm_andnot_si128(m, o))));
    } else if (fd != 0) {
        __m128i o = _mm_castps_si128(_mm_loadu_ps(c->vf[fd].f));
        _mm_storeu_ps(c->vf[fd].f, _mm_castsi128_ps(_mm_or_si128(_mm_and_si128(m, ru), _mm_andnot_si128(m, o))));
    }
}
static inline void vu_opmula(Cpu *c, int fs, int ft) {
    U128 s = c->vf[fs], t = c->vf[ft];
    float r[4] = { s.f[1] * t.f[2], s.f[2] * t.f[0], s.f[0] * t.f[1], 0 };
    vu_flags(c, 0xE, r);
    vu_acc(c, 0xE, r);
}
static inline void vu_opmsub(Cpu *c, int fd, int fs, int ft) {
    U128 s = c->vf[fs], t = c->vf[ft];
    /* same products as OPMULA: the pair gives fs x ft when called (a, b) then (b, a) */
    float r[4] = { c->vacc.f[0] - s.f[1] * t.f[2], c->vacc.f[1] - s.f[2] * t.f[0],
                   c->vacc.f[2] - s.f[0] * t.f[1], 0 };
    vu_flags(c, 0xE, r);
    vu_write(c, fd, 0xE, r);
}
static inline void vu_abs(Cpu *c, int dest, int ft, int fs) {
    float r[4]; for (int k = 0; k < 4; k++) r[k] = fabsf(c->vf[fs].f[k]); vu_write(c, ft, dest, r);
}
static inline void vu_move(Cpu *c, int dest, int ft, int fs) {
    if (ft == 0) return;
    U128 s = c->vf[fs];
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) c->vf[ft].uw[k] = s.uw[k];
}
static inline void vu_mr32(Cpu *c, int dest, int ft, int fs) {
    if (ft == 0) return;
    U128 s = c->vf[fs];
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) c->vf[ft].uw[k] = s.uw[(k + 1) & 3];
}
static inline void vu_itof(Cpu *c, int dest, int ft, int fs, float scale) {
    float r[4]; for (int k = 0; k < 4; k++) r[k] = (float)c->vf[fs].sw[k] * scale; vu_write(c, ft, dest, r);
}
static inline void vu_ftoi(Cpu *c, int dest, int ft, int fs, float scale) {
    if (ft == 0) return;
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) c->vf[ft].sw[k] = fpu_cvtw(c->vf[fs].f[k] * scale);
}
static inline void vu_clipw(Cpu *c, int fs, int ft) {
    float w = fabsf(c->vf[ft].f[3]);
    uint32_t f = 0;
    for (int k = 0; k < 3; k++) {
        float v = c->vf[fs].f[k];
        if (v > w) f |= 1u << (2 * k);
        if (v < -w) f |= 2u << (2 * k);
    }
    c->vi[VI_CLIP] = ((c->vi[VI_CLIP] << 6) | f) & 0xFFFFFF;
}
/* VU0's vf0 is hard-wired to (0, 0, 0, 1); writes to it are dropped */
static inline void cpu_vu_init(Cpu *c) { c->vf[0].f[0] = c->vf[0].f[1] = c->vf[0].f[2] = 0.0f; c->vf[0].f[3] = 1.0f; }
static inline void vu_setq(Cpu *c, float q) { q = vu_fix(q); memcpy(&c->vi[VI_Q], &q, 4); }
static inline void vu_div(Cpu *c, int fs, int fsf, int ft, int ftf) {
    float a = c->vf[fs].f[fsf], b = c->vf[ft].f[ftf];
    vu_setq(c, b == 0.0f ? fpu_div(c, a, b) : a / b);
}
static inline void vu_sqrt(Cpu *c, int ft, int ftf) { vu_setq(c, sqrtf(fabsf(c->vf[ft].f[ftf]))); }
static inline void vu_rsqrt(Cpu *c, int fs, int fsf, int ft, int ftf) {
    float a = c->vf[fs].f[fsf], b = sqrtf(fabsf(c->vf[ft].f[ftf]));
    vu_setq(c, b == 0.0f ? fpu_div(c, a, b) : a / b);
}
static inline void vu_lqi(Cpu *c, int dest, int ft, int is) {
    U128 v; memcpy(&v, g_vu0_data + ((c->vi[is] * 16) & 0xFF0), 16);
    if (ft) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) c->vf[ft].uw[k] = v.uw[k];
    if (is) c->vi[is] = (c->vi[is] + 1) & 0xFFFF;
}
static inline void vu_sqi(Cpu *c, int dest, int fs, int it) {
    uint8_t *p = g_vu0_data + ((c->vi[it] * 16) & 0xFF0);
    for (int k = 0; k < 4; k++) if (dest & (8 >> k)) memcpy(p + 4 * k, &c->vf[fs].uw[k], 4);
    if (it) c->vi[it] = (c->vi[it] + 1) & 0xFFFF;
}
static inline void vu_rinit(Cpu *c, int fs, int fsf) { c->vi[VI_R] = 0x3F800000u | (c->vf[fs].uw[fsf] & 0x007FFFFFu); }
static inline void vu_rnext(Cpu *c, int dest, int ft) {
    uint32_t r = c->vi[VI_R];
    int x = (r >> 4) & 1, y = (r >> 22) & 1;
    r = (r << 1) ^ (uint32_t)(x ^ y);
    r = (r & 0x007FFFFFu) | 0x3F800000u;
    c->vi[VI_R] = r;
    if (ft) for (int k = 0; k < 4; k++) if (dest & (8 >> k)) c->vf[ft].uw[k] = r;
}

#ifdef __cplusplus
}
#endif
#endif
