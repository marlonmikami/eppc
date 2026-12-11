/* The EE kernel, high level: threads, semaphores, interrupt handlers,
 * alarms and the syscalls the game makes.
 *
 * Each guest thread runs on its own Windows fiber with its own Cpu, so a
 * thread that blocks in a syscall simply switches fibers and resumes later
 * exactly where it was in the recompiled code. Scheduling follows the PS2
 * kernel: the highest-priority ready thread runs (lower number = higher);
 * equal priorities are not time-sliced; a thread made ready with a higher
 * priority than the running one takes over at once.
 *
 * Interrupts are delivered at preemption points: syscalls and the budget
 * check on backward branches. Handlers run on the interrupted fiber with
 * their own Cpu and a stack in the memory the PS2 kernel itself occupies.
 */
#include <stdlib.h>
#include <windows.h>
#include <mmsystem.h>
#include "runtime.h"
#include "game_info.h"
#include "watchdog.h"
#include "frame_prof.h"
#include "hw.h"
#include "sif.h"

#define MAX_THREADS 256
#define MAX_SEMAS 512
#define MAX_HANDLERS 64
#define MAX_ALARMS 64
#define SLICE 20000
#define INTR_STACK_TOP 0x000FF000u
#define FIBER_STACK (1u << 20)

enum { THS_RUN = 1, THS_READY = 2, THS_WAIT = 4, THS_SUSPEND = 8, THS_DORMANT = 0x10 };
enum { WAIT_NONE = 0, WAIT_SLEEP = 1, WAIT_SEMA = 2 };
#define KE_SEMA_ZERO (-1)     /* the EE kernel returns -1 (the game compares with -1) */
#define KE_ILLEGAL_THID (-1)

typedef struct Thread {
    int used, status, prio, init_prio;
    uint32_t entry, stack, stack_size, gp, attr, option, arg;
    int wakeups, wait_type, wait_id;
    uint64_t ready_seq;
    Cpu cpu;
    void *fiber;
    int fiber_done;
    int delete_on_exit;     /* ExitDeleteThread: free the slot once off its fiber */
} Thread;

typedef struct Sema {
    int used, count, max, attr, waiters;
    uint32_t option;
} Sema;

typedef struct Handler {
    int used, cause;
    uint32_t fn, gp, arg;
} Handler;

typedef struct Alarm {
    int used;
    double when;
    uint32_t fn, gp, arg, ticks;
} Alarm;

static Thread g_threads[MAX_THREADS];
static Sema g_semas[MAX_SEMAS];
static Handler g_intc_handlers[MAX_HANDLERS], g_dmac_handlers[MAX_HANDLERS];
static Alarm g_alarms[MAX_ALARMS];
static int g_current = 1;
static uint64_t g_seq;
static int g_in_interrupt;
static int g_resched;
static int g_int_enabled = 1;
static uint32_t g_status;          /* COP0 Status (defined below) */
static uint32_t g_pending_intc, g_pending_dmac;
static void *g_main_fiber;
static Cpu g_intr_cpu;
static uint32_t g_heap_end;
static int g_trace_syscalls;
/* the kernel's syscall table, in kernel memory where the SDK's patch code
 * searches for it; entries are 0 for the syscalls this file implements */
#define SYSCALL_TABLE 0x80020000u

/* the running guest thread (0: an interrupt handler) */
int kernel_current_thread(void) { return g_in_interrupt ? 0 : g_current; }

Cpu *kernel_current_cpu(void) {
    if (g_in_interrupt) return &g_intr_cpu;
    return g_threads[g_current].used ? &g_threads[g_current].cpu : NULL;
}

static Thread *thread(int id) {
    if (id <= 0 || id >= MAX_THREADS || !g_threads[id].used) return NULL;
    return &g_threads[id];
}

static void make_ready(Thread *t) {
    t->status = THS_READY;
    t->wait_type = WAIT_NONE;
    t->ready_seq = ++g_seq;
    Thread *cur = &g_threads[g_current];
    if (t->prio < cur->prio || cur->status != THS_RUN) g_resched = 1;
}

/* ---- the scheduler -------------------------------------------------------- */
static void wait_for_event(void);
static void deliver_interrupts(void);

static int pick_next(void) {
    int best = 0;
    for (int k = 1; k < MAX_THREADS; k++) {
        Thread *t = &g_threads[k];
        if (!t->used) continue;
        int runnable = t->status == THS_READY || (k == g_current && t->status == THS_RUN);
        if (!runnable) continue;
        if (!best) { best = k; continue; }
        Thread *b = &g_threads[best];
        /* the running thread keeps the cpu against equal priority */
        uint64_t ts = k == g_current && t->status == THS_RUN ? 0 : t->ready_seq;
        uint64_t bs = best == g_current && b->status == THS_RUN ? 0 : b->ready_seq;
        if (t->prio < b->prio || (t->prio == b->prio && ts < bs)) best = k;
    }
    return best;
}

static VOID CALLBACK fiber_main(LPVOID param);

static void reap_deleted(void) {
    for (int k = 2; k < MAX_THREADS; k++) {
        Thread *t = &g_threads[k];
        if (t->used && t->delete_on_exit && t->status == THS_DORMANT && k != g_current) {
            if (t->fiber) DeleteFiber(t->fiber);
            memset(t, 0, sizeof *t);
        }
    }
}

static void switch_to(int id) {
    Thread *t = &g_threads[id];
    Thread *cur = &g_threads[g_current];
    if (cur->status == THS_RUN) { cur->status = THS_READY; cur->ready_seq = ++g_seq; }
    t->status = THS_RUN;
    if (id == g_current) return;
    if (!t->fiber) {
        t->fiber = CreateFiber(FIBER_STACK, fiber_main, (LPVOID)(intptr_t)id);
        if (!t->fiber) ep_fatal("CreateFiber failed");
    }
    g_current = id;
    SwitchToFiber(t->fiber);
    /* back on this thread's fiber: free threads that exited with
     * ExitDeleteThread (a fiber cannot delete itself) */
    reap_deleted();
}

/* run another thread if one should run instead of the current one; returns
 * when the current thread is the one to run again */
static void schedule(void) {
    if (g_in_interrupt) return;
    for (;;) {
        g_resched = 0;
        int next = pick_next();
        if (next) {
            if (next != g_current) switch_to(next);
            else g_threads[g_current].status = THS_RUN;
            if (g_threads[g_current].status == THS_RUN) return;
            continue;
        }
        /* every thread waits: idle until the next interrupt */
        wait_for_event();
        deliver_interrupts();
    }
}

/* LoadExecPS2 of the game's own program: its SoftReset (L1 + R1 + Select + Start,
 * found 2026-12-11), which restarts the game with two arguments ("40", "R"). The port
 * restarts the same way: a new copy of itself, same command line and window state, the
 * arguments in EP_BOOT_ARGS (SetupThread gives them to the game), its log appended to
 * game.log (EP_RESTARTED); then this copy exits. A scripted run ends here instead (the
 * new copy would replay the script from the start), unless EP_RESET_SCRIPT names the
 * script for the new copy (tests of the restart). */
static void soft_reset(uint32_t argc, uint32_t argv) {
    char args[512] = "";
    size_t n = 0;
    for (uint32_t k = 0; k < argc && k < 15; k++) {
        const char *s = (const char *)(g_ram + (ld32(argv + 4 * k) & 0x1FFFFFF));
        n += (size_t)snprintf(args + n, sizeof args - n, "%s%.64s", k ? "\n" : "", s);
        if (n >= sizeof args) { n = sizeof args - 1; break; }
    }
    const char *next = getenv("EP_RESET_SCRIPT");
    if (getenv("EP_PAD_SCRIPT") && !(next && *next)) {
        ep_log("kernel", "SoftReset: the game restarts itself; a scripted run ends here");
        exit(0);
    }
    SetEnvironmentVariableA("EP_BOOT_ARGS", args);
    SetEnvironmentVariableA("EP_RESTARTED", "1");
    if (next && *next) {
        SetEnvironmentVariableA("EP_PAD_SCRIPT", next);
        SetEnvironmentVariableA("EP_RESET_SCRIPT", NULL);
    }
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    GetStartupInfoW(&si);
    si.lpReserved = NULL; si.cbReserved2 = 0; si.lpReserved2 = NULL;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (!CreateProcessW(exe, GetCommandLineW(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        ep_fatal("SoftReset: could not start the game again (error %lu)", GetLastError());
    ep_log("kernel", "SoftReset: the game restarts itself (new process %lu)", pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    exit(0);
}

static void thread_exit(void) {
    Thread *t = &g_threads[g_current];
    t->status = THS_DORMANT;
    t->fiber_done = 1;
    schedule();
    ep_fatal("a dormant thread was resumed");
}

static VOID CALLBACK fiber_main(LPVOID param) {
    int id = (int)(intptr_t)param;
    Thread *t = &g_threads[id];
    call_addr(&t->cpu, t->entry);
    thread_exit();
}

/* ---- interrupts ------------------------------------------------------------ */
int hw_timeline(void);
static void run_handler(const Handler *h, uint32_t a0) {
    if (hw_timeline()) {
        if (a0 == 0) ep_log("tl", "%.6f GS handler", host_seconds());
        else ep_log("tl", "%.6f handler %08x (a0 %u)", host_seconds(), h->fn, a0);
    }
    Cpu *ic = &g_intr_cpu;
    memset(ic, 0, sizeof *ic);
    cpu_vu_init(ic);
    ic->r[4].ud[0] = a0;
    ic->r[5].ud[0] = h->arg;
    ic->r[28].ud[0] = h->gp;
    ic->r[29].ud[0] = INTR_STACK_TOP;
    ic->budget = SLICE;
    g_in_interrupt++;
    call_addr(ic, h->fn);
    g_in_interrupt--;
}

void kernel_raise_intc(int cause) {
    hw_set_intc(cause);
    if (g_intc_mask & (1u << cause)) g_pending_intc |= 1u << cause;
}

void kernel_raise_dmac(int ch) { g_pending_dmac |= 1u << ch; }

static void deliver_interrupts(void) {
    if (g_in_interrupt || !g_int_enabled) return;
    while (g_pending_intc || g_pending_dmac) {
        uint32_t intc = g_pending_intc, dmac = g_pending_dmac;
        g_pending_intc = g_pending_dmac = 0;
        for (int cause = 0; cause < 15; cause++) {
            if (!(intc & (1u << cause))) continue;
            static int trace_tim = -1;
            if (trace_tim < 0) trace_tim = getenv("EP_TRACE_TIMER") != NULL;
            uint32_t m0 = 0, c0 = 0, k0 = 0;
            if (trace_tim && cause == 11) { m0 = hw_read32(0x10001010); c0 = hw_read32(0x10001000); k0 = hw_read32(0x10001020); }
            for (int k = 0; k < MAX_HANDLERS; k++)
                if (g_intc_handlers[k].used && g_intc_handlers[k].cause == cause) {
                    WD_EVENT(WD_INTC, (uint32_t)cause, 0, 0);
                    run_handler(&g_intc_handlers[k], (uint32_t)cause);
                }
            if (trace_tim && cause == 11)
                ep_log("timer", "T2 irq: count %04x comp %04x mode %03x -> count %04x comp %04x mode %03x", c0, k0, m0,
                       hw_read32(0x10001000), hw_read32(0x10001020), hw_read32(0x10001010));
            /* INTC_STAT keeps the bit until the game clears it: code such as
             * the SDK's vsync wait polls it (delivery here is edge-based) */
        }
        for (int ch = 0; ch < 10; ch++) {
            if (!(dmac & (1u << ch))) continue;
            for (int k = 0; k < MAX_HANDLERS; k++)
                if (g_dmac_handlers[k].used && g_dmac_handlers[k].cause == ch) {
                    WD_EVENT(WD_DMAC, (uint32_t)ch, 0, 0);
                    run_handler(&g_dmac_handlers[k], (uint32_t)ch);
                }
            if (ch == DMA_SIF0) sif_interrupt_done();
        }
    }
    /* alarms */
    double now = host_seconds();
    for (int k = 0; k < MAX_ALARMS; k++) {
        Alarm *a = &g_alarms[k];
        if (!a->used || now < a->when) continue;
        a->used = 0;
        Cpu *ic = &g_intr_cpu;
        memset(ic, 0, sizeof *ic);
        cpu_vu_init(ic);
    cpu_vu_init(ic);
        ic->r[4].ud[0] = (uint32_t)k + 1;
        ic->r[5].ud[0] = a->ticks & 0xFFFF;
        ic->r[6].ud[0] = a->arg;
        ic->r[28].ud[0] = a->gp;
        ic->r[29].ud[0] = INTR_STACK_TOP;
        ic->budget = SLICE;
        g_in_interrupt++;
        call_addr(ic, a->fn);
        g_in_interrupt--;
    }
}

static void wait_for_event_body(void);
static void wait_for_event(void) {
    static int fp_cat = -1;   /* frame profiler zone (frame_prof.h) */
    if (fp_cat < 0) fp_cat = frame_prof_category("wait");
    FP_PUSH(fp_cat);
    wait_for_event_body();
    FP_POP();
}

static void wait_for_event_body(void) {
    double next = hw_next_event();
    for (int k = 0; k < MAX_ALARMS; k++)
        if (g_alarms[k].used && g_alarms[k].when < next) next = g_alarms[k].when;
    if (clock_lockstep()) {                    /* the virtual clock jumps to the event */
        clock_wait(next);
        hw_update();
        return;
    }
    double wait = next - host_seconds();
    /* sleep to about 1 ms before the event (1 ms timer resolution, set in
     * kernel_init), then spin: vblanks must land on time */
    wait /= clock_speed();                     /* in host time */
    if (wait > 0.002) Sleep((DWORD)((wait - 0.001) * 1000.0));
    while (host_seconds() < next) YieldProcessor();
    hw_update();
}

void kernel_poll(Cpu *c) {
    (void)c;
    hw_update();
    if (g_in_interrupt) return;
    deliver_interrupts();
    if (g_resched) schedule();
}

static double g_last_syscall;

/* every thread: what it waits on and where it called the kernel last
 * (Shift+F12, EP_SAMPLE); for finding what a frozen game is waiting for */
void kernel_dump_threads(const char *why) {
    static const char *st[] = {"?", "run", "ready", "?", "wait", "?", "?", "?", "suspended", "?", "?", "?",
                               "wait+suspended", "?", "?", "?", "dormant"};
    static const char *wait[] = {"", "sleep", "sema", "evflag", "?"};
    ep_log("threads", "%s: current thread %d; interrupts %s (Status %08x), in handler %d, pending intc %x dmac %x; INTC mask %x stat %x; T2 count %x mode %x comp %x",
           why, g_current, g_int_enabled ? "on" : "OFF", g_status, g_in_interrupt, g_pending_intc, g_pending_dmac,
           hw_read32(INTC_MASK), hw_read32(INTC_STAT),
           hw_read32(0x10001000), hw_read32(0x10001010), hw_read32(0x10001020));
    for (int k = 0; k < MAX_HANDLERS; k++) {
        const Handler *h = &g_intc_handlers[k];
        if (h->used) ep_log("threads", "  INTC handler: cause %d fn %08x gp %08x arg %08x", h->cause, h->fn, h->gp, h->arg);
        h = &g_dmac_handlers[k];
        if (h->used) ep_log("threads", "  DMAC handler: channel %d fn %08x gp %08x arg %08x", h->cause, h->fn, h->gp, h->arg);
    }
    /* EP_DUMP_WORDS=addr,addr,... (hex): game variables to show with the threads */
    if (getenv("EP_DUMP_WORDS")) {
        const char *e = getenv("EP_DUMP_WORDS");
        while (*e) {
            char *end;
            uint32_t a = (uint32_t)strtoul(e, &end, 16);
            if (end == e) break;
            ep_log("threads", "  word %08x = %08x", a, ld32(a));
            e = *end == ',' ? end + 1 : end;
        }
    }
    for (int k = 1; k < MAX_THREADS; k++) {
        Thread *t = &g_threads[k];
        if (!t->used) continue;
        ep_log("threads", "  %d: %s prio %d %s %d entry %08x, last kernel call at %08x ra %08x a0 %08x", k,
               t->status >= 0 && t->status <= 16 ? st[t->status] : "?", t->prio,
               t->wait_type >= 0 && t->wait_type <= 3 ? wait[t->wait_type] : "?", t->wait_id, t->entry, t->cpu.pc,
               t->cpu.r[31].uw[0], t->cpu.r[4].uw[0]);
        ep_log_stack(&t->cpu);      /* Diag builds: the guest call stack */
    }
    for (int k = 1; k < MAX_SEMAS; k++)
        if (g_semas[k].used && g_semas[k].waiters)
            ep_log("threads", "  sema %d: count %d, %d waiting", k, g_semas[k].count, g_semas[k].waiters);
}

void ee_preempt(Cpu *c, uint32_t pc) {
    c->budget = SLICE;
    clock_work(LOCKSTEP_SLICE_SECONDS);     /* lockstep: a slice of work moves the virtual clock (log.c) */
    c->pc = pc;
    /* stall detector: a thread that makes no syscall for seconds is likely
     * waiting on something the runtime does not provide yet */
    double now = host_seconds();
    static double next_sample, sample_every;
    static int sample = -1;
    if (sample < 0) {
        sample = getenv("EP_SAMPLE") != NULL;
        sample_every = sample ? atof(getenv("EP_SAMPLE")) : 0;
        if (sample_every < 0.01 || sample_every == 1.0) sample_every = 2.0;
    }
    if (sample && now >= next_sample) {     /* EP_SAMPLE=1 (every 2 s) or EP_SAMPLE=seconds */
        next_sample = now + sample_every;
        ep_log("sample", "thread %d at %08x", g_current, pc);
        ep_log_stack(c);
        for (int k = 1; k < MAX_THREADS; k++) {
            Thread *t = &g_threads[k];
            if (!t->used || k == g_current) continue;
            static const char *wait[] = {"", "sleep", "sema"};
            ep_log("sample", "  thread %d: status %d prio %d %s %d, entry %08x", k, t->status, t->prio,
                   wait[t->wait_type], t->wait_id, t->entry);
            ep_log_stack(&t->cpu);
        }
        for (int k = 1; k < MAX_SEMAS; k++)
            if (g_semas[k].used && g_semas[k].waiters)
                ep_log("sample", "  sema %d: count %d, %d waiting", k, g_semas[k].count, g_semas[k].waiters);
    }
    if (now - g_last_syscall > 3.0) {
        g_last_syscall = now;
        ep_log("stall", "thread %d spinning at %08x (ra=%08x v0=%08x a0=%08x)", g_current, pc,
               c->r[31].uw[0], c->r[2].uw[0], c->r[4].uw[0]);
        ep_log_stack(c);
    }
    kernel_poll(c);
}

/* COP0 Status, global: user mode, IE, EIE, INT0/INT1 unmasked, COP0/1/2 usable */
static uint32_t g_status = 0x70030C11u;   /* (declared above) */

static void status_changed(void) {
    /* IE and EIE, and not inside an exception (EXL) or error (ERL) level */
    g_int_enabled = (g_status & 0x10001u) == 0x10001u && !(g_status & 6u);
}

void ee_ei(Cpu *c) { g_status |= 0x10000u; status_changed(); kernel_poll(c); }
void ee_di(Cpu *c) { (void)c; g_status &= ~0x10000u; status_changed(); }

uint32_t ee_mfc0(Cpu *c, int reg) {
    switch (reg) {
    case 9: return (uint32_t)(uint64_t)(host_seconds() * 294912000.0);   /* Count */
    case 12: return g_status;
    case 15: return 0x2E20;                                               /* PRId */
    default: return c->cop0[reg];
    }
}

void ee_mtc0(Cpu *c, int reg, uint32_t v) {
    if (reg == 12) { g_status = v; status_changed(); return; }
    c->cop0[reg] = v;
}

/* eret: the SDK's kernel-mode trampolines set EPC/ErrorEPC to their own ra
 * and eret back to it, which is a plain return of the recompiled function */
void ee_eret(Cpu *c, uint32_t pc) {
    uint32_t target;
    if (g_status & 4u) { target = c->cop0[30]; g_status &= ~4u; }
    else { target = c->cop0[14]; g_status &= ~2u; }
    if (target != c->r[31].uw[0])
        ep_fatal("eret at %08x to %08x, not to the caller (ra=%08x)", pc, target, c->r[31].uw[0]);
    status_changed();
}

/* ---- syscalls ---------------------------------------------------------------- */
#define A(n) (c->r[4 + (n)].uw[0])
#define RET(v) (c->r[2].sd[0] = (int64_t)(int32_t)(v))

static int add_handler(Handler *table, int cause, uint32_t fn, uint32_t arg, uint32_t gp) {
    for (int k = 0; k < MAX_HANDLERS; k++) {
        if (table[k].used) continue;
        table[k] = (Handler){1, cause, fn, gp, arg};
        return k + 1;
    }
    ep_fatal("out of interrupt handler slots");
}

static void sys_create_thread(Cpu *c) {
    uint32_t p = A(0);
    for (int k = 1; k < MAX_THREADS; k++) {
        Thread *t = &g_threads[k];
        if (t->used) continue;
        memset(t, 0, sizeof *t);
        t->used = 1;
        t->status = THS_DORMANT;
        t->entry = ld32(p + 4);
        t->stack = ld32(p + 8);
        t->stack_size = ld32(p + 12);
        t->gp = ld32(p + 16);
        t->prio = t->init_prio = (int)ld32(p + 20);
        t->attr = ld32(p + 28);
        t->option = ld32(p + 32);
        ep_log("kernel", "CreateThread %d: entry %08x stack %08x+%x prio %d", k, t->entry, t->stack,
               t->stack_size, t->prio);
        RET(k);
        return;
    }
    RET(-1);
}

static void sys_start_thread(Cpu *c) {
    Thread *t = thread((int)A(0));
    if (!t) { RET(KE_ILLEGAL_THID); return; }
    if (t->fiber && t->fiber_done) { DeleteFiber(t->fiber); t->fiber = NULL; t->fiber_done = 0; }
    memset(&t->cpu, 0, sizeof t->cpu);
    cpu_vu_init(&t->cpu);
    t->cpu.r[4].ud[0] = A(1);
    t->cpu.r[28].ud[0] = t->gp;
    t->cpu.r[29].ud[0] = (t->stack + t->stack_size - 16) & ~15u;
    t->cpu.budget = SLICE;
    t->cpu.thread = t;
    t->wakeups = 0;
    t->prio = t->init_prio;
    ep_log("kernel", "StartThread %d at %08x (arg %08x)", (int)(t - g_threads), t->entry, A(1));
    RET(0);
    make_ready(t);
}

static void sleep_current(int type, int id) {
    Thread *t = &g_threads[g_current];
    t->status = THS_WAIT;
    t->wait_type = type;
    t->wait_id = id;
    schedule();
}

static Sema *sema(int id) {
    if (id <= 0 || id >= MAX_SEMAS || !g_semas[id].used) return NULL;
    return &g_semas[id];
}

static void sema_signal(Cpu *c, int id) {
    Sema *s = sema(id);
    if (!s) { RET(-1); return; }
    RET(id);
    if (s->waiters) {
        /* wake the waiter that waited first */
        Thread *first = NULL;
        for (int k = 1; k < MAX_THREADS; k++) {
            Thread *t = &g_threads[k];
            if (t->used && t->status == THS_WAIT && t->wait_type == WAIT_SEMA && t->wait_id == id &&
                (!first || t->ready_seq < first->ready_seq))
                first = t;
        }
        if (first) { s->waiters--; make_ready(first); return; }
        s->waiters = 0;
    }
    s->count++;
}

/* the OSD configuration word: English (language 1 at bit 16), 4:3, RGB,
 * no timezone offset. It is stored as set, which also tells the SDK's
 * OSD-config patch that this kernel needs no patching. */
static uint32_t g_osd_config = 1u << 16;

void ee_syscall(Cpu *c, uint32_t pc) {
    int n = (int)c->r[3].sw[0];
    WD_EVENT(WD_SYSCALL, (uint32_t)n & 0xFF, c->r[4].uw[0], (uint32_t)g_current);
    if (n < 0) n = -n;
    c->pc = pc;
    g_last_syscall = host_seconds();
    if (g_trace_syscalls)
        ep_log("sys", "thread %d: syscall 0x%x at %08x (a0=%08x a1=%08x a2=%08x) ra=%08x", g_current, n, pc,
               A(0), A(1), A(2), c->r[31].uw[0]);
    if (n < 256) {
        /* a syscall the game installed (SetSyscall, or a patch of the table
         * in kernel memory): run its handler */
        uint32_t h = ld32(SYSCALL_TABLE + (uint32_t)n * 4);
        if (h >= 0x80000000u && h < 0x80080000u) {
            /* code the SDK copied into kernel memory to patch the PS2
             * kernel (alarms, threads, exceptions): the HLE kernel already
             * behaves as patched, so the patch is not run */
            ep_log("kernel", "syscall 0x%x runs kernel patch code at %08x: skipped", n, h);
            RET(0);
            return;
        }
        if (h) { call_addr(c, h); return; }
    }
    switch (n) {
    case 0x02:  /* SetGsCrt(interlace, mode, ffmd) */
        ep_log("kernel", "SetGsCrt(interlace=%u, mode=%u, ffmd=%u)", A(0), A(1), A(2));
        if (gs_crt_hook) gs_crt_hook(A(0), A(1), A(2));
        break;
    case 0x04:  /* Exit(status); 6 comes from abort() (SIGABRT): e.g. a C++ exception nobody caught */
        if ((int)A(0) != 0) ep_log("FATAL", "the game ended itself: Exit(%d) at %08x, ra %08x%s", (int)A(0), pc, c->r[31].uw[0],
                                   (int)A(0) == 6 ? " (abort)" : "");
        else ep_log("kernel", "Exit(0)");
        exit((int)A(0));
    case 0x10: case 0x10 + 0x100:  /* AddIntcHandler(cause, handler, next, arg) */
        RET(add_handler(g_intc_handlers, (int)A(0), A(1), A(3), c->r[28].uw[0]));
        ep_log("kernel", "AddIntcHandler(cause %u, %08x, arg %08x) = %d", A(0), A(1), A(3), c->r[2].sw[0]);
        break;
    case 0x11: { int id = (int)A(1); if (id > 0 && id <= MAX_HANDLERS) g_intc_handlers[id - 1].used = 0; RET(0); break; }
    case 0x12:  /* AddDmacHandler(channel, handler, next, arg) */
        RET(add_handler(g_dmac_handlers, (int)A(0), A(1), A(3), c->r[28].uw[0]));
        ep_log("kernel", "AddDmacHandler(ch %u, %08x, arg %08x) = %d", A(0), A(1), A(3), c->r[2].sw[0]);
        break;
    case 0x13: { int id = (int)A(1); if (id > 0 && id <= MAX_HANDLERS) g_dmac_handlers[id - 1].used = 0; RET(0); break; }
    case 0x14: case 0x1A: {  /* EnableIntc */
        uint32_t bit = 1u << A(0); RET(!(g_intc_mask & bit)); g_intc_mask |= bit; break; }
    case 0x15: case 0x1B: {  /* DisableIntc */
        uint32_t bit = 1u << A(0); RET(!!(g_intc_mask & bit)); g_intc_mask &= ~bit; break; }
    case 0x16: case 0x1C: {  /* EnableDmac */
        uint32_t bit = 1u << (16 + A(0)), s = hw_read32(D_STAT);
        RET(!(s & bit)); if (!(s & bit)) hw_write32(D_STAT, bit); break; }
    case 0x17: case 0x1D: {  /* DisableDmac */
        uint32_t bit = 1u << (16 + A(0)), s = hw_read32(D_STAT);
        RET(!!(s & bit)); if (s & bit) hw_write32(D_STAT, bit); break; }
    case 0x18: case 0x1E: {  /* SetAlarm(hsync ticks, handler, arg) */
        int id = -1;
        for (int k = 0; k < MAX_ALARMS; k++) if (!g_alarms[k].used) { id = k; break; }
        if (id < 0) { RET(-1); break; }
        g_alarms[id] = (Alarm){1, host_seconds() + A(0) / 15734.0, A(1), c->r[28].uw[0], A(2), A(0)};
        RET(id + 1);
        break;
    }
    case 0x19: case 0x1F: {  /* ReleaseAlarm */
        int id = (int)A(0) - 1;
        if (id >= 0 && id < MAX_ALARMS && g_alarms[id].used) { g_alarms[id].used = 0; RET(A(0)); }
        else RET(-1);
        break;
    }
    case 0x20: sys_create_thread(c); break;
    case 0x21: { Thread *t = thread((int)A(0)); if (t && t->status == THS_DORMANT) {
            if (t->fiber) DeleteFiber(t->fiber); memset(t, 0, sizeof *t); RET(0);} else RET(-1); break; }
    case 0x22: sys_start_thread(c); break;
    case 0x23: RET(0); thread_exit();
    case 0x24: RET(0); g_threads[g_current].delete_on_exit = 1; thread_exit();
    case 0x25: case 0x26: {  /* TerminateThread */
        Thread *t = thread((int)A(0));
        if (!t || t == &g_threads[g_current]) { RET(-1); break; }
        if (t->status == THS_WAIT && t->wait_type == WAIT_SEMA && sema(t->wait_id)) sema(t->wait_id)->waiters--;
        t->status = THS_DORMANT;
        if (t->fiber) { DeleteFiber(t->fiber); t->fiber = NULL; }
        RET(0);
        break;
    }
    case 0x29: case 0x2A: {  /* ChangeThreadPriority(id, prio) */
        int id = (int)A(0) ? (int)A(0) : g_current;
        Thread *t = thread(id);
        if (!t) { RET(KE_ILLEGAL_THID); break; }
        RET(t->prio);
        t->prio = (int)A(1);
        if (t->status == THS_READY) t->ready_seq = ++g_seq;
        g_resched = 1;
        break;
    }
    case 0x2B: case 0x2C: {  /* RotateThreadReadyQueue(prio) */
        Thread *cur = &g_threads[g_current];
        if (!g_in_interrupt && cur->prio == (int)A(0)) {
            cur->status = THS_READY; cur->ready_seq = ++g_seq; g_resched = 1;
        } else {
            for (int k = 1; k < MAX_THREADS; k++)
                if (g_threads[k].used && g_threads[k].status == THS_READY && g_threads[k].prio == (int)A(0)) {
                    g_threads[k].ready_seq = ++g_seq; break;
                }
        }
        RET(0);
        break;
    }
    case 0x2D: case 0x2E: {  /* ReleaseWaitThread */
        Thread *t = thread((int)A(0));
        if (t && t->status == THS_WAIT) {
            if (t->wait_type == WAIT_SEMA && sema(t->wait_id)) sema(t->wait_id)->waiters--;
            make_ready(t);
        }
        RET(0);
        break;
    }
    case 0x2F: RET(g_current); break;   /* GetThreadId */
    case 0x30: case 0x31: {  /* ReferThreadStatus(id, ThreadParam *) */
        int id = (int)A(0) ? (int)A(0) : g_current;
        Thread *t = thread(id);
        if (!t) { RET(KE_ILLEGAL_THID); break; }
        uint32_t p = A(1);
        if (p) {
            st32(p + 0, (uint32_t)t->status); st32(p + 4, t->entry); st32(p + 8, t->stack);
            st32(p + 12, t->stack_size); st32(p + 16, t->gp); st32(p + 20, (uint32_t)t->init_prio);
            st32(p + 24, (uint32_t)t->prio); st32(p + 28, t->attr); st32(p + 32, t->option);
            st32(p + 36, (uint32_t)t->wait_type); st32(p + 40, (uint32_t)t->wait_id);
            st32(p + 44, (uint32_t)t->wakeups);
        }
        RET(t->status);
        break;
    }
    case 0x32: {  /* SleepThread */
        Thread *t = &g_threads[g_current];
        RET(g_current);
        if (t->wakeups > 0) { t->wakeups--; break; }
        sleep_current(WAIT_SLEEP, 0);
        break;
    }
    case 0x33: case 0x34: {  /* WakeupThread */
        Thread *t = thread((int)A(0));
        if (!t) { RET(KE_ILLEGAL_THID); break; }
        RET(A(0));
        if (t->status == THS_WAIT && t->wait_type == WAIT_SLEEP) make_ready(t);
        else t->wakeups++;
        break;
    }
    case 0x35: case 0x36: {  /* CancelWakeupThread */
        int id = (int)A(0) ? (int)A(0) : g_current;
        Thread *t = thread(id);
        if (!t) { RET(KE_ILLEGAL_THID); break; }
        RET(t->wakeups); t->wakeups = 0;
        break;
    }
    case 0x37: case 0x38: case 0x39: case 0x3A:
        ep_log("kernel", "Suspend/ResumeThread(%d): ignored", (int)A(0));
        RET(0);
        break;
    case 0x3C: {  /* SetupThread(gp, stack, stack_size, args, root) */
        uint32_t stack = A(1), size = A(2);
        if (stack == 0xFFFFFFFFu) stack = 0x02000000u - size;
        Thread *t = &g_threads[1];
        t->stack = stack; t->stack_size = size; t->gp = A(0);
        uint32_t args = A(3);
        if (args) {   /* argc/argv as the BIOS passes them: the path, then LoadExecPS2's args (soft_reset) */
            static const char path[] = "cdrom0:\\" GAME_ELF ";1";
            uint32_t n = 1, at = args + 0x48;
            st32(args + 4, at);
            memcpy(gptr(at), path, sizeof path);
            at += sizeof path;
            const char *b = getenv("EP_BOOT_ARGS");
            while (b && *b && n < 16) {
                size_t len = strcspn(b, "\n");
                if (len > 64) len = 64;
                st32(args + 4 + 4 * n++, at);
                memcpy(gptr(at), b, len);
                *(char *)gptr(at + (uint32_t)len) = 0;
                ep_log("kernel", "boot argument %u: \"%s\"", n - 1, (const char *)gptr(at));
                at += (uint32_t)len + 1;
                b += len + (b[len] == '\n');
            }
            st32(args, n);
        }
        RET(stack + size - 0x2A0);
        break;
    }
    case 0x3D:  /* SetupHeap(start, size) */
        g_heap_end = A(1) == 0xFFFFFFFFu ? g_threads[1].stack : A(0) + A(1);
        RET(g_heap_end);
        break;
    case 0x3E: RET(g_heap_end); break;   /* EndOfHeap */
    case 0x40: {  /* CreateSema(SemaParam *) */
        uint32_t p = A(0);
        for (int k = 1; k < MAX_SEMAS; k++) {
            if (g_semas[k].used) continue;
            g_semas[k] = (Sema){1, (int)ld32(p + 8), (int)ld32(p + 4), (int)ld32(p + 16), 0, ld32(p + 20)};
            RET(k);
            goto done;
        }
        RET(-1);
        break;
    }
    case 0x41: { Sema *s = sema((int)A(0)); if (s) { s->used = 0; RET(A(0)); } else RET(-1); break; }
    case 0x42: case 0x43: sema_signal(c, (int)A(0)); break;
    case 0x44: {  /* WaitSema */
        Sema *s = sema((int)A(0));
        if (!s) { RET(-1); break; }
        RET(A(0));
        if (s->count > 0) { s->count--; break; }
        if (g_in_interrupt) ep_fatal("WaitSema in an interrupt handler");
        s->waiters++;
        g_threads[g_current].ready_seq = ++g_seq;   /* FIFO order among waiters */
        sleep_current(WAIT_SEMA, (int)A(0));
        break;
    }
    case 0x45: case 0x46: {  /* PollSema */
        Sema *s = sema((int)A(0));
        if (!s) { RET(-1); break; }
        if (s->count > 0) { s->count--; RET(A(0)); } else RET(KE_SEMA_ZERO);
        break;
    }
    case 0x47: case 0x48: {  /* ReferSemaStatus */
        Sema *s = sema((int)A(0));
        if (!s) { RET(-1); break; }
        uint32_t p = A(1);
        st32(p + 0, (uint32_t)s->count); st32(p + 4, (uint32_t)s->max); st32(p + 8, (uint32_t)s->count);
        st32(p + 12, (uint32_t)s->waiters); st32(p + 16, (uint32_t)s->attr); st32(p + 20, s->option);
        RET(A(0));
        break;
    }
    case 0x4A: g_osd_config = ld32(A(0)); RET(0); break;   /* SetOsdConfigParam */
    case 0x4B: st32(A(0), g_osd_config); RET(0); break;    /* GetOsdConfigParam */
    /* TLB entries: Put / Set / Get / Probe / ExpandScratchPad (0x55-0x59; the interrupt
     * forms are the negative numbers). The port's memory map is fixed (scratchpad at
     * 0x70000000, RAM and its mirrors), so the SDK's InitTLB, run again by its Exit and
     * LoadExecPS2 wrappers, changes nothing */
    case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: RET(0); break;
    case 0x06: {  /* LoadExecPS2(file, argc, argv) */
        uint32_t argc = A(1), argv = A(2);
        ep_log("kernel", "LoadExecPS2(\"%s\", %u args)", (const char *)(g_ram + (A(0) & 0x1FFFFFF)), argc);
        for (uint32_t k = 0; k < argc && k < 8; k++) {
            uint32_t p = ld32(argv + 4 * k);
            ep_log("kernel", "  arg %u at %08x: \"%s\"", k, p, (const char *)(g_ram + (p & 0x1FFFFFF)));
        }
        if (strstr((const char *)(g_ram + (A(0) & 0x1FFFFFF)), GAME_ELF)) soft_reset(argc, argv);
        ep_fatal("LoadExecPS2: starting another program is not supported");
        break;
    }
    case 0x64: case 0x68: RET(0); break;           /* FlushCache */
    case 0x70: RET(gs_imr); break;                 /* GsGetIMR */
    case 0x71: {  /* GsPutIMR */
        /* The GS interrupt is level-like: an event latched in CSR while its
         * IMR bit masked it raises the interrupt once unmasked. Matters with
         * the graphics feed thread (EP_ASYNC_GS), where a FINISH can land
         * while the game has GS interrupts masked; dropping it leaves the
         * game waiting for that FINISH forever. */
        uint32_t old = gs_imr, now = A(0);
        RET(old);
        gs_imr = now;
        uint32_t csr = (uint32_t)hw_gs_priv64(0x1000);
        uint32_t unmasked = (old & ~now) >> 8;               /* SIGNAL 1, FINISH 2 */
        if (csr & unmasked & 3u) kernel_raise_intc(INTC_GS);
        break;
    }
    case 0x73: RET(0); break;                      /* SetVSyncFlag */
    case 0x74:  /* SetSyscall(number, handler) */
        ep_log("kernel", "SetSyscall(0x%x, %08x)", A(0), A(1));
        if (A(0) < 256) st32(SYSCALL_TABLE + A(0) * 4, A(1));
        RET(0);
        break;
    case 0x76: RET(sif_dma_stat((int)A(0))); break;
    case 0x77: RET(sif_set_dma(A(0), (int)A(1))); break;
    case 0x78: RET(0); break;                      /* SifSetDChain */
    case 0x79: RET(sif_set_reg(A(0), A(1))); break;
    case 0x7A: RET(sif_get_reg(A(0))); break;
    case 0x6B: RET(0); break;                      /* SifStopDma */
    case 0x7C:  /* Deci2Call(function, param block): the debugger link */
        if (A(0) == 0x10) {        /* kputs: the game's debug output */
            uint32_t str = ld32(A(1));
            char line[512];
            int k = 0;
            for (; k < 511; k++) { char ch = (char)ld8(str + (uint32_t)k); if (!ch) break; line[k] = ch; }
            while (k > 0 && (line[k - 1] == '\n' || line[k - 1] == '\r')) k--;
            line[k] = 0;
            ep_log("tty", "%s", line);
            RET(0);
        } else {
            RET(-1);               /* no DECI2 host on a retail console */
        }
        break;
    case 0x7E: RET(0); break;                      /* MachineType */
    case 0x7F: RET(0x02000000); break;             /* GetMemorySize */
    default:
        ep_fatal("syscall 0x%x at %08x not implemented (a0=%08x a1=%08x)", n, pc, A(0), A(1));
    }
done:
    kernel_poll(c);
}

/* wake a guest thread from host code (what an IOP-side completion would do
 * through the game's own RPC server); an early wakeup is counted */
void kernel_wakeup_thread(int id) {
    Thread *t = thread(id);
    if (!t) { ep_log("kernel", "wakeup of unknown thread %d", id); return; }
    if (t->status == THS_WAIT && t->wait_type == WAIT_SLEEP) make_ready(t);
    else t->wakeups++;
}

/* ---- boot --------------------------------------------------------------------- */
uint32_t gs_imr = 0x7F00;
void (*gs_crt_hook)(uint32_t interlace, uint32_t mode, uint32_t ffmd);

void kernel_init(void) {
    timeBeginPeriod(1);
    g_trace_syscalls = getenv("EP_TRACE") != NULL;
    g_main_fiber = ConvertThreadToFiber(NULL);
    if (!g_main_fiber) ep_fatal("ConvertThreadToFiber failed");
    Thread *t = &g_threads[1];
    t->used = 1;
    t->status = THS_RUN;
    t->prio = t->init_prio = 1;
    t->fiber = g_main_fiber;
    cpu_vu_init(&t->cpu);
    t->cpu.budget = SLICE;
    t->cpu.thread = t;
    g_current = 1;
}

_Noreturn void kernel_run_main(uint32_t entry) {
    Thread *t = &g_threads[1];
    t->entry = entry;
    call_addr(&t->cpu, entry);
    ep_log("kernel", "the main thread returned from the entry point");
    exit(0);
}
