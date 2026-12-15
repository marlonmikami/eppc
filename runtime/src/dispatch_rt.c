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
    if (!fn) {
        /* remember it for the next code generation (recomp/program.py reads
         * config/extra_functions.txt as function starts) */
        FILE *f = fopen("config/extra_functions.txt", "a");
        if (f) { fprintf(f, "%08x  # called from ra=%08x\n", target, c->r[31].uw[0]); fclose(f); }
        ep_fatal("call to 0x%08x: no recompiled function there (ra=%08x); %s config/extra_functions.txt, "
                 "regenerate and rebuild", target, c->r[31].uw[0], f ? "added to" : "add it to the project's");
    }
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


#ifdef EP_DEBUG_STACK
/* EP_WATCH_WRITES="addr,len" (hex): see ps2cpu.h. The writer is reported as a
 * host address inside the recompiled code: resolve it with
 * llvm-addr2line -f -e eternal-poison.exe (f_<guest address> is the function). */
#include <windows.h>
uint32_t g_watch_lo = 0xFFFFFFFFu, g_watch_len;
__attribute__((constructor)) static void watch_init(void) {
    const char *e = getenv("EP_WATCH_WRITES");
    if (!e) return;
    char *end;
    g_watch_lo = (uint32_t)strtoul(e, &end, 16) & 0x1FFFFFFFu;
    g_watch_len = *end == ',' ? (uint32_t)strtoul(end + 1, NULL, 16) : 4;
}
/* EP_WATCH_READS="addr,len" (hex): each read with the guest call stack (the first
 * EP_WATCH_READS_MAX, default 200; from vblank EP_WATCH_READS_FROM on; EP_WATCH_READS_SKIP
 * leaves out reads under the given functions) */
uint32_t g_rwatch_lo = 0xFFFFFFFFu, g_rwatch_len;
__attribute__((constructor)) static void rwatch_init(void) {
    const char *e = getenv("EP_WATCH_READS");
    if (!e) return;
    char *end;
    g_rwatch_lo = (uint32_t)strtoul(e, &end, 16) & 0x1FFFFFFFu;
    g_rwatch_len = *end == ',' ? (uint32_t)strtoul(end + 1, NULL, 16) : 4;
}
__attribute__((noinline)) void ep_rwatch_hit(uint32_t a, int bytes) {
    static int n, max = -1;
    static long from = -1;
    extern volatile long g_vblank_count;
    /* EP_WATCH_READS_FROM=<vblank>: only reads from that vblank on (a moment in a replay) */
    if (from < 0) from = getenv("EP_WATCH_READS_FROM") ? atol(getenv("EP_WATCH_READS_FROM")) : 0;
    if (g_vblank_count < from) return;
    Cpu *kernel_current_cpu(void);
    Cpu *c = kernel_current_cpu();
#ifdef EP_DEBUG_STACK
    /* EP_WATCH_READS_SKIP="f1,f2" (hex): not reads made by these functions or the
     * functions they call (e.g. a copy loop that reads the range every frame) */
    {
        static uint32_t skip[8];
        static int nskip = -1;
        if (nskip < 0) {
            nskip = 0;
            const char *e = getenv("EP_WATCH_READS_SKIP");
            while (e && *e && nskip < 8) {
                char *end;
                skip[nskip++] = (uint32_t)strtoul(e, &end, 16);
                if (end == e) break;
                e = *end == ',' ? end + 1 : end;
            }
        }
        if (c && nskip) {
            int depth = c->depth < 512 ? c->depth : 512;
            for (int k = 0; k < depth; k++)
                for (int j = 0; j < nskip; j++)
                    if (c->stack[k] == skip[j]) return;
        }
    }
#endif
    if (max < 0) max = getenv("EP_WATCH_READS_MAX") ? atoi(getenv("EP_WATCH_READS_MAX")) : 200;
    if (n++ >= max) return;
    /* the reading instruction: a host address in the recompiled code (tools/host_pc.py
     * turns it into the guest instruction, from the Diag build's line tables) */
    uint64_t ret = (uint64_t)__builtin_return_address(0) - (uint64_t)GetModuleHandle(NULL) + 0x140000000ull;
    ep_log("watch", "read%d %08x at vblank %ld by host %llx", bytes * 8, a, g_vblank_count, (unsigned long long)ret);
    if (c) ep_log_stack(c);
    /* EP_WATCH_READS_DUMP=reg,bytes: the registers, and memory at that register
     * (e.g. 18,128: the object the reading function works on, in s2) */
    const char *d = getenv("EP_WATCH_READS_DUMP");
    if (c && d) {
        int reg = atoi(d), len = strchr(d, ',') ? atoi(strchr(d, ',') + 1) : 64;
        char line[1024];
        int o = 0;
        for (int r = 1; r < 32 && o < 900; r++) o += snprintf(line + o, sizeof line - (size_t)o, " r%d=%08x", r, c->r[r].uw[0]);
        ep_log("watch", "regs%s", line);
        uint32_t base = c->r[reg & 31].uw[0];
        for (int k = 0; k < len; k += 32) {
            o = 0;
            for (int j = 0; j < 32 && k + j < len; j += 4) o += snprintf(line + o, sizeof line - (size_t)o, " %08x", ld32(base + (uint32_t)(k + j)));
            ep_log("watch", "  %08x+%3d:%s", base, k, line);
        }
    }
}

__attribute__((noinline)) void ep_watch_hit(uint32_t a, int bytes, uint64_t v) {
    /* EP_WATCH_VALUE=hex: only writes of that value (low 32 bits), with the guest call stack */
    static int vset = -1;
    static uint32_t want;
    if (vset < 0) { const char *e = getenv("EP_WATCH_VALUE"); vset = e != NULL; if (e) want = (uint32_t)strtoul(e, NULL, 16); }
    if (vset && (uint32_t)v != want && (uint32_t)(v >> 32) != want) return;
    static int n;
    if (n++ > 2000) return;
    if (vset) { Cpu *kernel_current_cpu(void); Cpu *c = kernel_current_cpu(); if (c) ep_log_stack(c); }
    uint64_t base = (uint64_t)GetModuleHandle(NULL);
    uint64_t ret = (uint64_t)__builtin_return_address(0);
    ep_log("watch", "write%d %08x = %llx by host %llx", bytes * 8, a, (unsigned long long)v,
           (unsigned long long)(ret - base + 0x140000000ull));
}
#endif
