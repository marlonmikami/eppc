#include <stdlib.h>
#include <windows.h>
#include "runtime.h"

static FILE *g_logfile;
int g_log_io = 1;

static void open_log(void) {
    if (!g_logfile) g_logfile = fopen("ep.log", "w");
}

void (*ep_log_hook)(const char *chan, const char *line);

void ep_log(const char *chan, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (ep_log_hook) ep_log_hook(chan, buf);
    open_log();
    fprintf(stderr, "[%s] %s\n", chan, buf);
    if (g_logfile) {
        fprintf(g_logfile, "[%9.3f %s] %s\n", host_seconds(), chan, buf);
        fflush(g_logfile);
    }
}

_Noreturn void ep_fatal(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    ep_log("FATAL", "%s", buf);
    Cpu *c = kernel_current_cpu();
    if (c) {
        static const char *names[32] = {"zr","at","v0","v1","a0","a1","a2","a3","t0","t1","t2","t3",
            "t4","t5","t6","t7","s0","s1","s2","s3","s4","s5","s6","s7","t8","t9","k0","k1","gp","sp","fp","ra"};
        for (int k = 0; k < 32; k += 4)
            ep_log("FATAL", "%s=%08x %s=%08x %s=%08x %s=%08x", names[k], c->r[k].uw[0], names[k + 1],
                   c->r[k + 1].uw[0], names[k + 2], c->r[k + 2].uw[0], names[k + 3], c->r[k + 3].uw[0]);
    }
    if (c) ep_log_stack(c);
    if (g_logfile) fclose(g_logfile);
    exit(1);
}

/* The game clock: host time, optionally running faster (clock_set_speed),
 * e.g. to fast-forward the boot logos. Everything that times the emulated
 * machine (vsync, timers, IOP latency, pad scripts) reads this, so the game
 * sees an ordinary PS2 that simply runs faster. */
static SRWLOCK g_clock_lock = SRWLOCK_INIT;
static double g_clock_real0, g_clock_game0, g_clock_speed = 1.0;

static double real_seconds(void) {
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER now;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - start.QuadPart) / (double)freq.QuadPart;
}

/* EP_CLOCK_CALLERS=1: count host_seconds calls by caller (return address) and
 * write "address count" lines to clockcallers.txt at exit (resolve with
 * tools/profres.py <exe> clockcallers.txt): who reads the clock so often */
#define CC_MAX 4096
static uint64_t g_cc_pc[CC_MAX];
static volatile LONG g_cc_n[CC_MAX];
static int g_cc_on = -1;
static void cc_dump(void) {
    FILE *f = fopen("clockcallers.txt", "w");
    if (!f) return;
    uint64_t base = (uint64_t)GetModuleHandle(NULL);
    for (int i = 0; i < CC_MAX; i++)
        if (g_cc_pc[i]) fprintf(f, "%llx %ld\n", (unsigned long long)(g_cc_pc[i] - base + 0x140000000ull), g_cc_n[i]);
    fclose(f);
}
static void cc_count(uint64_t pc) {
    uint32_t h = (uint32_t)((pc * 0x9E3779B97F4A7C15ull) >> 52);
    for (int k = 0; k < CC_MAX; k++, h = (h + 1) & (CC_MAX - 1)) {
        uint64_t cur = __atomic_load_n(&g_cc_pc[h], __ATOMIC_RELAXED);
        if (!cur) {
            uint64_t zero = 0;
            if (!__atomic_compare_exchange_n(&g_cc_pc[h], &zero, pc, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) cur = zero;
            else cur = pc;
        }
        if (cur == pc) { InterlockedIncrement(&g_cc_n[h]); return; }
    }
}

double host_seconds(void) {
    if (g_cc_on) {
        if (g_cc_on < 0) { g_cc_on = getenv("EP_CLOCK_CALLERS") != NULL; if (g_cc_on) atexit(cc_dump); }
        if (g_cc_on) cc_count((uint64_t)__builtin_return_address(0));
    }
    double r = real_seconds();
    AcquireSRWLockShared(&g_clock_lock);
    double t = g_clock_game0 + (r - g_clock_real0) * g_clock_speed;
    ReleaseSRWLockShared(&g_clock_lock);
    return t;
}

double clock_speed(void) { return g_clock_speed; }

void clock_set_speed(double speed) {
    double r = real_seconds();
    AcquireSRWLockExclusive(&g_clock_lock);
    g_clock_game0 += (r - g_clock_real0) * g_clock_speed;
    g_clock_real0 = r;
    g_clock_speed = speed;
    ReleaseSRWLockExclusive(&g_clock_lock);
}

void ep_log_stack(Cpu *c) {
#ifdef EP_DEBUG_STACK
    char buf[1024];
    int n = 0;
    int depth = c->depth < 512 ? c->depth : 512;
    for (int k = depth - 1; k >= 0 && n < (int)sizeof buf - 12; k--)
        n += snprintf(buf + n, sizeof buf - (size_t)n, " %08x", c->stack[k]);
    ep_log("stack", "innermost first:%s", depth ? buf : " (empty)");
#else
    (void)c;
#endif
}

uint32_t g_ep_break = 0xFFFFFFFFu;

/* EP_BREAK=addr (Diag builds): log registers and the stack when that
 * function is entered, the first 5 times */
void ep_break_hit(Cpu *c, uint32_t addr) {
    static int hits;
    if (hits++ >= 5) return;
    static const char *n[32] = {"zr","at","v0","v1","a0","a1","a2","a3","t0","t1","t2","t3","t4","t5","t6","t7",
                                "s0","s1","s2","s3","s4","s5","s6","s7","t8","t9","k0","k1","gp","sp","fp","ra"};
    ep_log("break", "entered %08x", addr);
    for (int k = 0; k < 32; k += 8)
        ep_log("break", "%s=%08x %s=%08x %s=%08x %s=%08x %s=%08x %s=%08x %s=%08x %s=%08x", n[k], c->r[k].uw[0],
               n[k + 1], c->r[k + 1].uw[0], n[k + 2], c->r[k + 2].uw[0], n[k + 3], c->r[k + 3].uw[0], n[k + 4],
               c->r[k + 4].uw[0], n[k + 5], c->r[k + 5].uw[0], n[k + 6], c->r[k + 6].uw[0], n[k + 7], c->r[k + 7].uw[0]);
    ep_log_stack(c);
}
