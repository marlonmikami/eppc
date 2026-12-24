/* vu0_arith_test: the vector vu_arith (ps2cpu.h) against the per-lane reference vu_arith_ref,
 * bit for bit: every operation, operand kind, to-ACC or not, dest mask and broadcast lane, on
 * random registers mixed with special values (signed zeros, denormals, infinities, NaN bit
 * patterns, FLT_MAX, huge and tiny exponents), with the EE thread's FTZ/DAZ mode.
 *
 *   vu0_arith_test [rounds]      exit code 0: identical; 1: the first difference is printed */
#include <stdio.h>
#include <stdlib.h>
#include <xmmintrin.h>
#include "ps2cpu.h"

static uint64_t g_rng = 0x9E3779B97F4A7C15ull;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}
static uint32_t special(void) {
    static const uint32_t sp[] = {
        0x00000000u, 0x80000000u, 0x00000001u, 0x807FFFFFu, 0x00400000u, 0x7F800000u, 0xFF800000u,
        0x7FC00000u, 0xFFFFFFFFu, 0x7F800001u, 0x7F7FFFFFu, 0xFF7FFFFFu, 0x3F800000u, 0xBF800000u,
        0x00800000u, 0x80800000u, 0x7F000000u, 0x01000000u, 0x5F000000u, 0x20000000u,
    };
    return sp[rnd() % (sizeof sp / sizeof sp[0])];
}
static uint32_t value(void) {
    switch (rnd() % 4) {
    case 0: return special();
    case 1: return rnd();                                          /* any bits */
    case 2: return (rnd() & 0x807FFFFFu) | ((120u + rnd() % 16) << 23);   /* near 1: real math */
    default: return (rnd() & 0x80000000u) | (rnd() % 2 ? 0x7F000000u + (rnd() & 0x7FFFFF) : (rnd() & 0x00FFFFFF));
    }
}
static void fill(Cpu *c) {
    memset(c, 0, sizeof *c);
    for (int r = 1; r < 32; r++)
        for (int k = 0; k < 4; k++) c->vf[r].uw[k] = value();
    cpu_vu_init(c);
    for (int k = 0; k < 4; k++) {
        float f = 0;
        uint32_t u = value(); memcpy(&f, &u, 4);
        c->vacc.f[k] = fpu_fix(f);                  /* ACC always holds stored results */
    }
    c->vi[VI_Q] = value(); c->vi[VI_I] = value();
    c->vi[VI_STATUS] = rnd() & 0xFFF; c->vi[VI_MAC] = rnd() & 0xFFFF;
}

int main(int argc, char **argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 20000;
    _mm_setcsr(_mm_getcsr() | 0x8040);              /* flush-to-zero + denormals-are-zero, as the EE */
    long n = 0;
    for (long it = 0; it < rounds; it++) {
        Cpu base; fill(&base);
        for (int op = VOP_ADD; op <= VOP_MIN; op++)
        for (int kind = 0; kind < 4; kind++)
        for (int toacc = 0; toacc < 2; toacc++)
        for (int dest = 0; dest < 16; dest++) {
            int fd = rnd() % 4 == 0 ? 0 : (int)(rnd() % 32), fs = (int)(rnd() % 32), ft = (int)(rnd() % 32);
            if (rnd() % 4 == 0) fs = fd;            /* aliasing */
            if (rnd() % 4 == 0) ft = fd;
            int bc = (int)(rnd() % 4);
            static Cpu a, b;
            a = base; b = base;
            vu_arith_ref(&a, op, kind, toacc, dest, fd, fs, ft, bc);
            vu_arith(&b, op, kind, toacc, dest, fd, fs, ft, bc);
            n++;
            if (memcmp(a.vf, b.vf, sizeof a.vf) || memcmp(&a.vacc, &b.vacc, sizeof a.vacc) ||
                memcmp(a.vi, b.vi, sizeof a.vi)) {
                printf("DIFFERENT at case %ld: op %d kind %d toacc %d dest %x fd %d fs %d ft %d bc %d\n",
                       n, op, kind, toacc, dest, fd, fs, ft, bc);
                printf("  fs %08x %08x %08x %08x  ft %08x %08x %08x %08x  acc %08x %08x %08x %08x\n",
                       base.vf[fs].uw[0], base.vf[fs].uw[1], base.vf[fs].uw[2], base.vf[fs].uw[3],
                       base.vf[ft].uw[0], base.vf[ft].uw[1], base.vf[ft].uw[2], base.vf[ft].uw[3],
                       base.vacc.uw[0], base.vacc.uw[1], base.vacc.uw[2], base.vacc.uw[3]);
                for (int r = 0; r < 32; r++)
                    if (memcmp(&a.vf[r], &b.vf[r], 16))
                        printf("  vf%d ref %08x %08x %08x %08x  new %08x %08x %08x %08x\n", r,
                               a.vf[r].uw[0], a.vf[r].uw[1], a.vf[r].uw[2], a.vf[r].uw[3],
                               b.vf[r].uw[0], b.vf[r].uw[1], b.vf[r].uw[2], b.vf[r].uw[3]);
                if (memcmp(&a.vacc, &b.vacc, 16))
                    printf("  acc ref %08x %08x %08x %08x  new %08x %08x %08x %08x\n",
                           a.vacc.uw[0], a.vacc.uw[1], a.vacc.uw[2], a.vacc.uw[3],
                           b.vacc.uw[0], b.vacc.uw[1], b.vacc.uw[2], b.vacc.uw[3]);
                printf("  MAC ref %04x new %04x, STATUS ref %03x new %03x\n",
                       a.vi[VI_MAC], b.vi[VI_MAC], a.vi[VI_STATUS], b.vi[VI_STATUS]);
                return 1;
            }
        }
    }
    printf("vu0_arith_test: %ld cases, all identical\n", n);
    return 0;
}
