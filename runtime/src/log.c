#include <stdlib.h>
#include <windows.h>
#include "runtime.h"

static FILE *g_logfile;
int g_log_io = 1;

static void open_log(void) {
    if (!g_logfile) g_logfile = fopen("ep.log", "w");
}

void ep_log(const char *chan, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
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

double host_seconds(void) {
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER now;
    if (!freq.QuadPart) {
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
    }
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - start.QuadPart) / (double)freq.QuadPart;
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
