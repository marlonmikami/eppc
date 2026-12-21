#include <stdlib.h>
#include <windows.h>
#include "runtime.h"
#include "game_info.h"

static FILE *g_logfile;
int g_log_io = 1;

static void open_log(void) {
    if (!g_logfile) g_logfile = fopen("game.log", "w");
}

void (*ep_log_hook)(const char *chan, const char *line);
FILE *g_log_also;                 /* the watchdog's report while it writes the thread dump */
void wd_text(const char *chan, const char *line);

void ep_log(const char *chan, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (ep_log_hook) ep_log_hook(chan, buf);
    wd_text(chan, buf);
    if (g_log_also) fprintf(g_log_also, "[%s] %s\n", chan, buf);
    open_log();
    fprintf(stderr, "[%s] %s\n", chan, buf);
    if (g_logfile) {
        fprintf(g_logfile, "[%9.3f %s] %s\n", host_seconds(), chan, buf);
        fflush(g_logfile);
    }
}

/* The program has no console (a Windows program, not a console one): errors that end
 * it are shown in a message box, except in scripted test runs (nobody to click). */
void ep_error_box(const char *text) {
    if (getenv("EP_PAD_SCRIPT") || getenv("EP_NO_DIALOGS")) return;
    MessageBoxA(NULL, text, GAME_PORT_NAME, MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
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
    {
        char box[1200];
        snprintf(box, sizeof box, "The game stopped:\n\n%s\n\nDetails are in game.log.", buf);
        ep_error_box(box);
    }
    exit(1);
}

/* The game clock: host time, optionally running faster (clock_set_speed),
 * e.g. to fast-forward the boot logos. Everything that times the emulated
 * machine (vsync, timers, IOP latency, pad scripts) reads this, so the game
 * sees an ordinary PS2 that simply runs faster. */
static SRWLOCK g_clock_lock = SRWLOCK_INIT;
static double g_clock_real0, g_clock_game0, g_clock_speed = 1.0;
static int g_clock_paused;          /* the settings menu is open: game time stands still */

/* Lockstep (EP_LOCKSTEP=1; recordings from the start and their replays): a
 * virtual clock that moves only with the emulated machine, so a run is the same
 * every time and a replay sees what the recording saw (docs/DETERMINISTIC_RUNS.md).
 * It moves by LOCKSTEP_SLICE_SECONDS per slice of work (kernel.c ee_preempt) and
 * jumps to the next event when every game thread waits (wait_for_event). It is
 * paced to real time x the clock speed (sleeping when ahead), so a player can
 * record at normal speed and a replay runs at its fast-forward speed or as fast
 * as the PC allows. Written by the EE thread only; other threads read it. */
static int g_lockstep;
static volatile double g_vt;
static double g_pace_real, g_pace_vt;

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
    if (g_lockstep) return g_vt;
    double r = real_seconds();
    AcquireSRWLockShared(&g_clock_lock);
    double t = g_clock_paused ? g_clock_game0 : g_clock_game0 + (r - g_clock_real0) * g_clock_speed;
    ReleaseSRWLockShared(&g_clock_lock);
    return t;
}

double clock_speed(void) { return g_clock_speed; }

static void pace_rebase(void) { g_pace_real = real_seconds(); g_pace_vt = g_vt; }

int clock_lockstep(void) { return g_lockstep; }

void clock_lockstep_start(void) {
    if (g_lockstep) return;
    g_vt = 0.1;                             /* the same start in every run (set before the machine starts) */
    g_lockstep = 1;
    pace_rebase();
    ep_log("boot", "lockstep clock: %.1f ms of game time per slice of work", LOCKSTEP_SLICE_SECONDS * 1000);
}

/* sleep while the virtual clock is ahead of real time x speed; when behind, do not
 * catch up in a burst (the PC was slower for a while: go on from here) */
static void clock_pace(void) {
    double target = g_pace_real + (g_vt - g_pace_vt) / g_clock_speed;
    double r = real_seconds();
    if (r > target + 0.1) { pace_rebase(); return; }
    while ((r = real_seconds()) < target) {
        double d = target - r;
        if (d > 0.002) Sleep((DWORD)((d - 0.001) * 1000.0));
        else YieldProcessor();
    }
}

void clock_work(double dt) {
    if (!g_lockstep || g_clock_paused) return;
    g_vt += dt;
    clock_pace();
}

void clock_wait(double next) {
    if (g_clock_paused) { Sleep(1); return; }   /* the settings menu: time stands still */
    if (next > g_vt) g_vt = next;
    clock_pace();
}

/* stop / restart the game clock (the settings menu); the speed is kept */
void clock_pause(int on) {
    if (g_lockstep) {
        g_clock_paused = on;
        if (!on) pace_rebase();
        return;
    }
    double r = real_seconds();
    AcquireSRWLockExclusive(&g_clock_lock);
    if (on && !g_clock_paused) g_clock_game0 += (r - g_clock_real0) * g_clock_speed;
    g_clock_real0 = r;
    g_clock_paused = on;
    ReleaseSRWLockExclusive(&g_clock_lock);
}

void clock_set_speed(double speed) {
    if (g_lockstep) {
        g_clock_speed = speed;
        pace_rebase();
        return;
    }
    double r = real_seconds();
    AcquireSRWLockExclusive(&g_clock_lock);
    if (!g_clock_paused) g_clock_game0 += (r - g_clock_real0) * g_clock_speed;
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
uint32_t *g_break_map;

/* EP_BREAK="addr,addr,..." (Diag builds): log registers and the stack the
 * first 3 times each function is entered; the call counts at exit */
static struct { uint32_t addr; uint64_t n; } g_break_n[64];
static void break_counts(void) {
    for (int k = 0; k < 64 && g_break_n[k].addr; k++)
        ep_log("break", "%08x entered %llu times", g_break_n[k].addr, (unsigned long long)g_break_n[k].n);
}
void ep_break_hit(Cpu *c, uint32_t addr) {
    int k = 0;
    while (k < 64 && g_break_n[k].addr && g_break_n[k].addr != addr) k++;
    if (k == 64) return;
    if (!g_break_n[0].addr) atexit(break_counts);
    g_break_n[k].addr = addr;
    static int64_t skip = -1;           /* EP_BREAK_SKIP=N: log entries N+1..N+3 (later ones) */
    if (skip < 0) skip = getenv("EP_BREAK_SKIP") ? atoll(getenv("EP_BREAK_SKIP")) : 0;
    uint64_t cnt = g_break_n[k].n++;
    /* EP_BREAK_TRACE=1: one line per entry (caller, guest thread, vblank and
     * game-frame counts): who calls a function, from which thread, how often
     * per frame */
    static int trace = -1;
    if (trace < 0) trace = getenv("EP_BREAK_TRACE") != NULL;
    if (trace) {
        extern volatile long g_vblank_count, g_game_flips;
        int kernel_current_thread(void);
        if (cnt < 200000)
            ep_log("break", "%08x from %08x thread %d vblank %ld frame %ld", addr, c->r[31].uw[0],
                   kernel_current_thread(), g_vblank_count, g_game_flips);
        /* EP_BREAK_STRINGS=1: also the argument registers that point at text, as text (a
         * function handed strings: who says which dialogue line, which file is asked for) */
        static int strs = -1;
        if (strs < 0) strs = getenv("EP_BREAK_STRINGS") != NULL;
        for (int r = 4; strs && cnt < 200000 && r <= 7; r++) {
            uint32_t p = c->r[r].uw[0];
            if ((p & 0x1FFFFFFFu) >= 0x02000000u || p < 0x1000) continue;
            char s[400];
            int len = 0, ok = 1;
            for (; len < (int)sizeof s - 1; len++) {
                uint8_t b = (uint8_t)ld8(p + (uint32_t)len);
                if (!b) break;
                if (b == '\n') { s[len] = '|'; continue; }
                if (b < 0x20 || b > 0x7e) { ok = 0; break; }
                s[len] = (char)b;
            }
            s[len] = 0;
            if (ok && len >= 2) ep_log("break", "  a%d \"%s\"", r - 4, s);
        }
        return;
    }
    if (cnt < (uint64_t)skip || cnt >= (uint64_t)skip + 3) return;
    static const char *n[32] = {"zr","at","v0","v1","a0","a1","a2","a3","t0","t1","t2","t3","t4","t5","t6","t7",
                                "s0","s1","s2","s3","s4","s5","s6","s7","t8","t9","k0","k1","gp","sp","fp","ra"};
    ep_log("break", "entered %08x", addr);
    for (int k = 0; k < 32; k += 8)
        ep_log("break", "%s=%08x %s=%08x %s=%08x %s=%08x %s=%08x %s=%08x %s=%08x %s=%08x", n[k], c->r[k].uw[0],
               n[k + 1], c->r[k + 1].uw[0], n[k + 2], c->r[k + 2].uw[0], n[k + 3], c->r[k + 3].uw[0], n[k + 4],
               c->r[k + 4].uw[0], n[k + 5], c->r[k + 5].uw[0], n[k + 6], c->r[k + 6].uw[0], n[k + 7], c->r[k + 7].uw[0]);
    /* the memory the argument registers point to (structures passed by pointer) */
    for (int r = 4; r <= 7; r++) {
        uint32_t p = c->r[r].uw[0];
        if ((p & 0x1FFFFFFFu) >= 0x02000000u || p < 0x1000) continue;
        char line[200];
        int len = 0;
        for (int k = 0; k < 12; k++) len += snprintf(line + len, sizeof line - (size_t)len, " %08x", ld32(p + 4u * (uint32_t)k));
        ep_log("break", "  *%s (%08x):%s", n[r], p, line);
    }
    ep_log_stack(c);
}
