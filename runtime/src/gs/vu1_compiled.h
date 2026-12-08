/* Recompiled VU1 programs (generated/vu1, tools/vu1gen.py).
 *
 * An entry is either a program found on the disc (the game executable's
 * .vutext: MPG uploads; recompiled over its own pairs, start..start+length)
 * or a whole 16 KB micro memory image the game saved at run time (start 0,
 * length 2048). The micro memory matches an entry when its pairs hold the
 * entry's code: whatever earlier uploads left beyond a program does not
 * matter. The recompiled code hands any pair outside the entry to the
 * interpreter (vu1_continue), which reads the real memory. */
#ifndef EP_VU1_COMPILED_H
#define EP_VU1_COMPILED_H

#include <stdint.h>

/* runs the program starting at a byte address; returns 1 when it ended
 * (E bit), 0 when it hit the step limit */
typedef int (*Vu1CompiledFn)(uint32_t addr);

typedef struct Vu1Compiled {
    uint64_t hash;          /* FNV-1a 64 of the entry's pairs (bytes start*8 .. (start+length)*8) */
    uint32_t start, length; /* in pairs; sorted by start, then length */
    int flags_used;         /* the entry's code reads MAC/status flags (FSxx / FMxx) */
    Vu1CompiledFn run;
} Vu1Compiled;

extern const Vu1Compiled g_vu1_compiled[];
extern const int g_vu1_ncompiled;

#define VU1_FNV_BASIS 1469598103934665603ull
#define VU1_FNV_PRIME 1099511628211ull

/* The entries whose code the 16 KB micro memory holds (at most max, in
 * registry order), and the hash of the whole memory (*full: names saved
 * images). One pass per start address: the hash of a longer entry continues
 * the shorter ones' (all disc programs start at pair 0). */
static inline int vu1_compiled_match(const uint8_t *code, const Vu1Compiled **out, int max, uint64_t *full) {
    int n = 0, full_done = 0;
    for (int k = 0; k < g_vu1_ncompiled;) {
        uint32_t s = g_vu1_compiled[k].start, pos = s * 8;
        uint64_t h = VU1_FNV_BASIS;
        for (; k < g_vu1_ncompiled && g_vu1_compiled[k].start == s; k++) {
            const Vu1Compiled *e = &g_vu1_compiled[k];
            uint32_t end = (e->start + e->length) * 8;
            for (; pos < end; pos++) { h ^= code[pos]; h *= VU1_FNV_PRIME; }
            if (h == e->hash && n < max) out[n++] = e;
        }
        if (s == 0) {
            for (; pos < 0x4000; pos++) { h ^= code[pos]; h *= VU1_FNV_PRIME; }
            *full = h;
            full_done = 1;
        }
    }
    if (!full_done) {
        uint64_t h = VU1_FNV_BASIS;
        for (uint32_t pos = 0; pos < 0x4000; pos++) { h ^= code[pos]; h *= VU1_FNV_PRIME; }
        *full = h;
    }
    return n;
}

/* of the matched entries, the one to run a program starting at pair pc: the
 * longest that holds pc, or NULL */
static inline const Vu1Compiled *vu1_compiled_pick(const Vu1Compiled *const *m, int n, uint32_t pc) {
    const Vu1Compiled *best = 0;
    for (int k = 0; k < n; k++)
        if (pc >= m[k]->start && pc < m[k]->start + m[k]->length && (!best || m[k]->length > best->length))
            best = m[k];
    return best;
}

#endif
