/* Indirect calls: find the recompiled function for a guest address. */
#include "runtime.h"

GuestFn lookup_function(uint32_t addr) {
    unsigned lo = 0, hi = g_function_count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (g_functions[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < g_function_count && g_functions[lo].addr == addr) return g_functions[lo].fn;
    return 0;
}

void call_addr(Cpu *c, uint32_t target) {
    GuestFn fn = lookup_function(target);
    if (!fn) ep_fatal("call to 0x%08x: no recompiled function there (ra=%08x)", target, c->r[31].uw[0]);
    fn(c);
}

void ee_unhandled(Cpu *c, uint32_t pc, const char *what) {
    (void)c;
    ep_fatal("unhandled at %08x: %s", pc, what);
}

void ee_break(Cpu *c, uint32_t pc) {
    (void)c;
    ep_fatal("break instruction at %08x (a failed assert or abort)", pc);
}

