/* Watchdog and flight recorder (see watchdog.h, docs/WATCHDOG.md). */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "watchdog.h"
#include "thread_check.h"

double host_seconds(void);
void ep_log(const char *chan, const char *fmt, ...);
extern FILE *g_log_also;                      /* log.c: ep_log copies lines here too */
void kernel_dump_threads(const char *why);
extern volatile long g_game_flips, g_vblank_count;
extern volatile int g_vu1_runaways;
double pad_script_waiting(char *anchor, size_t n);   /* game s an anchored step has waited, or -1 */

volatile int g_wd_on;
volatile uint64_t g_wd_heartbeat;

/* ---- flight recorder ----------------------------------------------------------- */
#define WD_N 65536          /* ~45 game s of events in a 3D scene; ~9 MB */
typedef struct {
    volatile uint64_t seq;          /* written last: 0 = slot being written */
    double t;
    uint32_t kind, a, b, c, thread;
    char text[100];
} WdEntry;
static WdEntry g_ring[WD_N];
static volatile LONG64 g_next;
static DWORD g_ee_thread;
/* EP_WATCHDOG_DUMP="text+s": armed by a log line containing text */
static char g_dump_pat[96];
static double g_dump_delay = -1, g_dump_due = -1;
static volatile uint64_t g_dump_from;

static WdEntry *slot(uint64_t *seq) {
    *seq = (uint64_t)InterlockedIncrement64(&g_next);
    WdEntry *e = &g_ring[*seq % WD_N];
    e->seq = 0;
    return e;
}

void wd_event(int kind, uint32_t a, uint32_t b, uint32_t c) {
    uint64_t seq;
    WdEntry *e = slot(&seq);
    e->t = host_seconds();
    e->kind = (uint32_t)kind; e->a = a; e->b = b; e->c = c;
    e->thread = GetCurrentThreadId();
    e->text[0] = 0;
    __atomic_store_n(&e->seq, seq, __ATOMIC_RELEASE);
}

void wd_text(const char *chan, const char *line) {
    if (!g_wd_on) return;
    uint64_t seq;
    WdEntry *e = slot(&seq);
    e->t = host_seconds();
    e->kind = WD_TEXT; e->a = e->b = e->c = 0;
    e->thread = GetCurrentThreadId();
    snprintf(e->text, sizeof e->text, "[%s] %s", chan, line);
    __atomic_store_n(&e->seq, seq, __ATOMIC_RELEASE);
    if (g_dump_delay >= 0 && g_dump_due < 0 && strstr(line, g_dump_pat)) {
        g_dump_from = seq;
        g_dump_due = e->t + g_dump_delay;
    }
}

static uint32_t g_rd_addr, g_rd_value, g_rd_count;

static void flush_reads(void) {
    if (g_rd_count) wd_event(WD_HW_READ, g_rd_addr, g_rd_value, g_rd_count);
    g_rd_count = 0;
}

void wd_hw_read(uint32_t addr, uint32_t value) {
    if (addr == g_rd_addr && g_rd_count) { g_rd_value = value; g_rd_count++; return; }
    flush_reads();
    g_rd_addr = addr; g_rd_value = value; g_rd_count = 1;
}

static void print_entry(FILE *f, const WdEntry *e) {
    const char *th = e->thread == g_ee_thread ? "EE" : "other";
    switch (e->kind) {
    case WD_TEXT: fprintf(f, "%10.4f %-5s %s\n", e->t, th, e->text); break;
    case WD_SYSCALL: fprintf(f, "%10.4f %-5s syscall %02x a0 %08x (guest thread %u)\n", e->t, th, e->a, e->b, e->c); break;
    case WD_INTC: fprintf(f, "%10.4f %-5s interrupt handler, cause %u\n", e->t, th, e->a); break;
    case WD_DMAC: fprintf(f, "%10.4f %-5s DMA handler, channel %u\n", e->t, th, e->a); break;
    case WD_DMA_KICK: fprintf(f, "%10.4f %-5s DMA kick ch %u madr %08x tadr %08x\n", e->t, th, e->a, e->b, e->c); break;
    case WD_GS_EVENT: fprintf(f, "%10.4f %-5s GS %s\n", e->t, th, e->a == 0 ? "SIGNAL" : e->a == 1 ? "FINISH" : "LABEL"); break;
    case WD_FLIP: fprintf(f, "%10.4f %-5s display flip %u\n", e->t, th, e->a); break;
    case WD_VBLANK: fprintf(f, "%10.4f %-5s vblank %u\n", e->t, th, e->a); break;
    case WD_HW_READ: fprintf(f, "%10.4f %-5s read %08x = %08x (%u in a row)\n", e->t, th, e->a, e->b, e->c); break;
    default: fprintf(f, "%10.4f %-5s event %u %08x %08x %08x\n", e->t, th, e->kind, e->a, e->b, e->c); break;
    }
}

/* the entry with sequence number s, or NULL (overwritten or half-written) */
static const WdEntry *entry(uint64_t s) {
    const WdEntry *e = &g_ring[s % WD_N];
    return __atomic_load_n(&e->seq, __ATOMIC_ACQUIRE) == s ? e : NULL;
}

static void print_range(FILE *f, uint64_t from, uint64_t to) {
    for (uint64_t s = from; s <= to; s++) {
        const WdEntry *e = entry(s);
        if (e) print_entry(f, e);
    }
}

/* what the game kept doing from event 'from' on: counts per kind of event
 * (kernel calls by number, a0 and guest thread), most frequent first */
static void summary_since(FILE *f, uint64_t from, uint64_t to) {
    enum { MAXK = 256 };
    typedef struct { uint32_t kind, a, b, c; uint64_t n; } Count;
    static Count k[MAXK];
    int nk = 0;
    uint64_t texts = 0, total = 0;
    for (uint64_t s = from; s <= to; s++) {
        const WdEntry *e = entry(s);
        if (!e) continue;
        total++;
        if (e->kind == WD_TEXT) { texts++; continue; }
        if (e->kind == WD_VBLANK) continue;
        uint32_t b = e->kind == WD_SYSCALL ? e->b : 0, c = e->kind == WD_SYSCALL ? e->c : 0;
        int j = 0;
        while (j < nk && !(k[j].kind == e->kind && k[j].a == e->a && k[j].b == b && k[j].c == c)) j++;
        if (j == nk) {
            if (nk == MAXK) continue;
            k[nk] = (Count){e->kind, e->a, b, c, 0};
            nk++;
        }
        k[j].n++;
    }
    for (int i = 0; i < nk; i++)
        for (int j = i + 1; j < nk; j++)
            if (k[j].n > k[i].n) { Count t = k[i]; k[i] = k[j]; k[j] = t; }
    fprintf(f, "%llu events (%llu log lines); by kind, most frequent first:\n", (unsigned long long)total,
            (unsigned long long)texts);
    for (int i = 0; i < nk && i < 40; i++) {
        unsigned long long n = (unsigned long long)k[i].n;
        switch (k[i].kind) {
        case WD_SYSCALL: fprintf(f, "  %8llu  syscall %02x a0 %08x (guest thread %u)\n", n, k[i].a, k[i].b, k[i].c); break;
        case WD_INTC: fprintf(f, "  %8llu  interrupt handler, cause %u\n", n, k[i].a); break;
        case WD_DMAC: fprintf(f, "  %8llu  DMA handler, channel %u\n", n, k[i].a); break;
        case WD_DMA_KICK: fprintf(f, "  %8llu  DMA kicks, channel %u\n", n, k[i].a); break;
        case WD_GS_EVENT: fprintf(f, "  %8llu  GS %s\n", n, k[i].a == 0 ? "SIGNAL" : k[i].a == 1 ? "FINISH" : "LABEL"); break;
        case WD_HW_READ: fprintf(f, "  %8llu  reads of %08x\n", n, k[i].a); break;
        default: fprintf(f, "  %8llu  event kind %u value %u\n", n, k[i].kind, k[i].a); break;
        }
    }
}

/* the recorder in the report. NO_FRAMES: what the game did after its last
 * display flip (the moment things went wrong), the events around that flip,
 * and the latest ones; other verdicts: the latest events */
static void dump_recorder(FILE *f, int verdict) {
    uint64_t last = (uint64_t)g_next;
    uint64_t first = last > WD_N ? last - WD_N + 1 : 1;
    const WdEntry *fe = entry(first), *le = entry(last);
    fprintf(f, "\n== flight recorder: %llu events kept, %.3f .. %.3f game s (thread: EE or other) ==\n",
            (unsigned long long)(last - first + 1), fe ? fe->t : 0.0, le ? le->t : 0.0);
    if (verdict == 2) {
        uint64_t flip = 0;
        for (uint64_t s = last; s >= first && s > 0; s--) {
            const WdEntry *e = entry(s);
            if (e && e->kind == WD_FLIP) { flip = s; break; }
        }
        if (!flip) {
            fprintf(f, "(the last display flip is older than the recorder keeps: raise WD_N)\n");
        } else {
            fprintf(f, "\n-- what the game did after its last display flip (%.3f s) --\n", entry(flip)->t);
            summary_since(f, flip + 1, last);
            uint64_t from = flip > first + 3000 ? flip - 3000 : first;
            uint64_t to = flip + 3000 < last ? flip + 3000 : last;
            fprintf(f, "\n-- events around the last display flip (3000 before, 3000 after) --\n");
            print_range(f, from, to);
            if (to < last) {
                fprintf(f, "\n-- the latest events --\n");
                print_range(f, last > to + 500 ? last - 500 : to + 1, last);
            }
            return;
        }
    }
    uint64_t from = last > first + 6000 ? last - 6000 : first;
    fprintf(f, "\n-- the latest %llu events --\n", (unsigned long long)(last - from + 1));
    print_range(f, from, last);
}

/* ---- host threads (stacks in a HOST_HUNG report) --------------------------------- */
#define WD_MAX_THREADS 8
static struct { HANDLE h; DWORD id; const char *name; } g_threads[WD_MAX_THREADS];
static volatile LONG g_nthreads;

void wd_register_thread(const char *name) {
    LONG k = InterlockedIncrement(&g_nthreads) - 1;
    if (k >= WD_MAX_THREADS) return;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_threads[k].h,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    g_threads[k].id = GetCurrentThreadId();
    g_threads[k].name = name;
}

/* addresses as in the exe's symbol table (llvm-nm / tools/profres.py) */
static unsigned long long exe_addr(DWORD64 pc) {
    return (unsigned long long)(pc - (DWORD64)GetModuleHandle(NULL) + 0x140000000ull);
}

static void dump_stack(FILE *f, int k) {
    HANDLE h = g_threads[k].h;
    if (!h || g_threads[k].id == GetCurrentThreadId()) return;
    if (SuspendThread(h) == (DWORD)-1) return;
    CONTEXT ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.ContextFlags = CONTEXT_FULL;
    if (GetThreadContext(h, &ctx)) {
        fprintf(f, "thread %s (%lu):", g_threads[k].name, g_threads[k].id);
        for (int depth = 0; depth < 24 && ctx.Rip; depth++) {
            DWORD64 base = 0;
            fprintf(f, " %llx", exe_addr(ctx.Rip));
            PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &base, NULL);
            if (!fn) {                         /* a leaf function: the return address is at RSP */
                ctx.Rip = *(DWORD64 *)ctx.Rsp;
                ctx.Rsp += 8;
                continue;
            }
            void *handler_data;
            DWORD64 frame;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, ctx.Rip, fn, &ctx, &handler_data, &frame, NULL);
        }
        fprintf(f, "\n");
    }
    ResumeThread(h);
}

/* ---- the watchdog ------------------------------------------------------------------ */
static const char *k_verdicts[] = {"", "HOST_HUNG", "NO_FRAMES", "SCRIPT_STALLED", "GFX_ERRORS", "DUMP"};
enum { WD_REQ_DUMP = 5 };
static volatile int g_request;                /* a verdict for the EE thread to report */
static char g_reason[512];
static double g_noframes_s = 10, g_host_s = 10, g_script_s = 60;
static int g_gfx_stop = 1;

static FILE *open_report(int verdict) {
    FILE *f = fopen("watchdog_report.txt", "w");
    if (!f) return NULL;
    fprintf(f, "WATCHDOG: %s (exit code %d)\n%s\n", k_verdicts[verdict], 19 + verdict, g_reason);
    fprintf(f, "game time %.3f s, vblanks %ld, display flips %ld, runaway VU1 programs %d\n",
            host_seconds(), g_vblank_count, g_game_flips, g_vu1_runaways);
    return f;
}

/* EE thread (hw_update): the game is alive; write the report with the guest
 * thread states, then exit */
void wd_poll(void) {
    int v = g_request;
    if (!v) return;
    g_request = 0;
    flush_reads();
    if (v == WD_REQ_DUMP) {      /* EP_WATCHDOG_DUMP: the events since the log line; the run goes on */
        FILE *f = fopen("watchdog_dump.txt", "w");
        uint64_t last = (uint64_t)g_next;
        if (f) {
            fprintf(f, "DUMP: events since the log line containing \"%s\"\n\n", g_dump_pat);
            summary_since(f, g_dump_from, last);
            fprintf(f, "\n");
            print_range(f, g_dump_from, last);
            fclose(f);
        }
        ep_log("watchdog", "dump of %llu events -> watchdog_dump.txt", (unsigned long long)(last - g_dump_from + 1));
        return;
    }
    FILE *f = open_report(v);
    ep_log("watchdog", "%s: %s -> watchdog_report.txt", k_verdicts[v], g_reason);
    {   /* which screen the game is on (a menu the script did not expect...) */
        void gfx_save_display(const char *name);
        gfx_save_display("watchdog_shot.png");
    }
    if (f) {
        fprintf(f, "\n== game threads ==\n");
        g_log_also = f;
        kernel_dump_threads("watchdog");
        g_log_also = NULL;
        dump_recorder(f, v);
        fclose(f);
    }
    exit(19 + v);       /* atexit handlers run: recordings and profiles are closed */
}

static void trip(int verdict, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_reason, sizeof g_reason, fmt, ap);
    va_end(ap);
    if (verdict == 1) {          /* the EE thread is stuck: report from here, then stop */
        FILE *f = open_report(verdict);
        ep_log("watchdog", "%s: %s -> watchdog_report.txt", k_verdicts[verdict], g_reason);
        if (f) {
            fprintf(f, "\n== host thread stacks (exe addresses, innermost first) ==\n");
            int n = g_nthreads < WD_MAX_THREADS ? (int)g_nthreads : WD_MAX_THREADS;
            for (int k = 0; k < n; k++) dump_stack(f, k);
            dump_recorder(f, verdict);
            fclose(f);
        }
        TerminateProcess(GetCurrentProcess(), 19 + verdict);
    }
    g_request = verdict;         /* the EE thread reports at its next hw_update */
}

static DWORD WINAPI wd_thread(LPVOID arg) {
    tc_thread(TC_WATCH, "watchdog");
    (void)arg;
    uint64_t hb_seen = g_wd_heartbeat;
    double hb_since = 0, now_real = 0;
    long flips_seen = g_game_flips, vbl_at_flip = g_vblank_count;
    int runaways_seen = g_vu1_runaways;
    double requested_at = -1;
    for (;; Sleep(1000)) {
        now_real += 1.0;
        /* the EE thread alive? */
        if (g_wd_heartbeat != hb_seen) { hb_seen = g_wd_heartbeat; hb_since = now_real; }
        else if (now_real - hb_since >= g_host_s) {
            trip(1, "the EE thread has not run hw_update for %.0f real seconds (host deadlock or endless loop)", now_real - hb_since);
        }
        if (g_dump_due >= 0 && host_seconds() >= g_dump_due && !g_request) {
            g_dump_due = 1e300;      /* once */
            g_request = WD_REQ_DUMP;
        }
        if (g_request == WD_REQ_DUMP) continue;
        if (g_request) {             /* asked the EE thread; it must answer within a few seconds */
            if (requested_at < 0) requested_at = now_real;
            else if (now_real - requested_at > 5) trip(1, "%s, and the EE thread did not write the report", g_reason);
            continue;
        }
        /* frames: vblanks go on, the game does not switch its display buffer */
        long flips = g_game_flips, vbl = g_vblank_count;
        if (flips != flips_seen) { flips_seen = flips; vbl_at_flip = vbl; }
        else if (vbl - vbl_at_flip >= (long)(g_noframes_s * 60)) {
            trip(2, "no display flip for %ld vblanks (%.0f game s) while vblanks go on: the game stopped producing frames",
                 vbl - vbl_at_flip, (vbl - vbl_at_flip) / 60.0);
            continue;
        }
        /* script: an anchored step whose event never comes */
        char anchor[64] = "";
        double waited = pad_script_waiting(anchor, sizeof anchor);
        if (waited >= g_script_s) {
            trip(3, "script step waiting %.0f game s for its event \"%s\"", waited, anchor);
            continue;
        }
        /* graphics: VU1 programs that never end (bad microcode input) */
        if (g_gfx_stop && g_vu1_runaways != runaways_seen) {
            trip(4, "%d runaway VU1 program(s) (STEP LIMIT): corrupt VU1 input or state", g_vu1_runaways - runaways_seen);
            continue;
        }
    }
    return 0;
}

static double env_num(const char *name, double def) {
    const char *e = getenv(name);
    return e && *e ? atof(e) : def;
}

void wd_init(void) {
    const char *e = getenv("EP_WATCHDOG");
    int on = e ? atoi(e) != 0 : getenv("EP_PAD_SCRIPT") != NULL;
    g_ee_thread = GetCurrentThreadId();
    wd_register_thread("EE");
    if (!on) return;
    g_noframes_s = env_num("EP_WATCHDOG_NOFRAMES", g_noframes_s);
    g_host_s = env_num("EP_WATCHDOG_HOST", g_host_s);
    g_script_s = env_num("EP_WATCHDOG_SCRIPT", g_script_s);
    g_gfx_stop = (int)env_num("EP_WATCHDOG_GFX", 1);
    const char *dump = getenv("EP_WATCHDOG_DUMP");
    if (dump && *dump) {
        snprintf(g_dump_pat, sizeof g_dump_pat, "%s", dump);
        char *plus = strrchr(g_dump_pat, '+');
        g_dump_delay = 2.0;
        if (plus) { g_dump_delay = atof(plus + 1); *plus = 0; }
    }
    /* no Windows error dialogs: a crash must end the run, not wait on screen */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    g_wd_on = 1;
    CreateThread(NULL, 0, wd_thread, NULL, 0, NULL);
    ep_log("watchdog", "on: no frames %.0f game s, host silent %.0f s, script step %.0f game s, VU1 runaways %s",
           g_noframes_s, g_host_s, g_script_s, g_gfx_stop ? "stop" : "ignored");
}

void wd_crash_report(void) {
    if (!g_wd_on) return;
    FILE *f = fopen("watchdog_report.txt", "w");
    if (!f) return;
    fprintf(f, "CRASH (see game.log for the exception)\n");
    dump_recorder(f, 0);
    fclose(f);
}
