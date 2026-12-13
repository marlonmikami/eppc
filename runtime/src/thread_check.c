/* Thread checker (thread_check.h, docs/THREADS.md). Diagnostic builds only. */
#include "thread_check.h"

TcLock g_tc_gpu;

#ifdef EP_THREAD_CHECK
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__thread unsigned t_tc_roles;
static __thread const char *t_tc_name;
int g_tc_on = 1;
void (*tc_log_hook)(const char *line);
void (*tc_guest_stack_hook)(void);
static TcSite *volatile g_sites;      /* sites with violations */

static void tc_log(const char *line) {
    if (tc_log_hook) tc_log_hook(line);
    else fprintf(stderr, "thread: %s\n", line);
}

unsigned long tc_thread_id(void) { return GetCurrentThreadId(); }

void tc_thread(unsigned roles, const char *name) {
    static int env = -1;
    if (env < 0) {
        const char *e = getenv("EP_THREAD_CHECK");
        env = !(e && e[0] == '0');
        g_tc_on = env;
    }
    t_tc_roles = roles;
    t_tc_name = name;
}

unsigned tc_borrow(unsigned roles) {
    unsigned before = t_tc_roles;
    t_tc_roles |= roles;
    return before;
}

void tc_return(unsigned saved) { t_tc_roles = saved; }

static void roles_text(unsigned r, char *out, size_t n) {
    static const char *names[] = {"EE", "GFX", "GSW", "AUDIO", "TEXMAP", "SHADER", "JOB", "WATCH"};
    size_t k = 0;
    out[0] = 0;
    for (int b = 0; b < 8; b++)
        if (r & (1u << b)) k += (size_t)snprintf(out + k, n - k, "%s%s", k ? "|" : "", names[b]);
    if (!k) snprintf(out, n, "none");
}

void tc_violation(TcSite *s, unsigned allowed, const char *why) {
    if (InterlockedIncrement(&s->count) != 1) return;
    /* the first time here: report, and remember the site for the summary */
    TcSite *head;
    do {
        head = g_sites;
        s->next = head;
    } while (InterlockedCompareExchangePointer((PVOID volatile *)&g_sites, s, head) != head);
    char have[64], want[64], line[1024];
    roles_text(t_tc_roles, have, sizeof have);
    roles_text(allowed, want, sizeof want);
    const char *file = strrchr(s->file, '/');
    const char *file2 = strrchr(s->file, '\\');
    if (file2 > file) file = file2;
    file = file ? file + 1 : s->file;
    int n = snprintf(line, sizeof line, "%s at %s:%d (%s): thread %lu \"%s\" (roles %s)",
                     why, file, s->line, s->what, GetCurrentThreadId(), t_tc_name ? t_tc_name : "unregistered", have);
    if (allowed) n += snprintf(line + n, sizeof line - (size_t)n, ", wanted %s", want);
    /* host call stack as exe addresses (as llvm-nm lists them) */
    void *pcs[16];
    USHORT depth = RtlCaptureStackBackTrace(1, 16, pcs, NULL);
    HMODULE exe = GetModuleHandle(NULL);
    uintptr_t base = (uintptr_t)exe;
    n += snprintf(line + n, sizeof line - (size_t)n, "; host stack:");
    for (USHORT k = 0; k < depth && n < (int)sizeof line - 20; k++) {
        HMODULE m = NULL;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)pcs[k], &m);
        if (m != exe) { n += snprintf(line + n, sizeof line - (size_t)n, " dll"); continue; }   /* Windows */
        n += snprintf(line + n, sizeof line - (size_t)n, " %llx",
                      (unsigned long long)((uintptr_t)pcs[k] - base + 0x140000000ull));
    }
    tc_log(line);
    if ((t_tc_roles & TC_EE) && tc_guest_stack_hook) tc_guest_stack_hook();
}

void tc_summary(void) {
    static LONG done;
    if (InterlockedExchange(&done, 1)) return;      /* exit handlers can run twice (exit from one) */
    char line[256];
    int sites = 0;
    for (TcSite *s = g_sites; s; s = s->next, sites++) {
        const char *file = strrchr(s->file, '/');
        file = file ? file + 1 : s->file;
        snprintf(line, sizeof line, "summary: %s:%d (%s): %ld times", file, s->line, s->what, s->count);
        tc_log(line);
    }
    snprintf(line, sizeof line, "summary: %d check%s failed", sites, sites == 1 ? "" : "s");
    tc_log(line);
}

#endif
