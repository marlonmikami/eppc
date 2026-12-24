/* EP_PROF=1: sample the EE thread's instruction pointer every ~0.2 ms and
 * write "address count" lines to eeprof.txt at exit (resolve with
 * tools/profres.py build/Release/eternal-poison.exe eeprof.txt). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "thread_check.h"

#define PROF_MAX 65536
static HANDLE g_thread;
static uint64_t g_pc[PROF_MAX];
static uint32_t g_n[PROF_MAX];
static volatile int g_stop;

static DWORD WINAPI sampler(LPVOID arg) {
    tc_thread(TC_WATCH, "profiler");
    (void)arg;
    /* EP_PROF=seconds: start sampling at that game time (1 = at once); game
     * time, like pad scripts and EP_EXIT_AFTER (fast forward runs it faster) */
    double start = atof(getenv("EP_PROF")), stop = 1e30;
    const char *comma = strchr(getenv("EP_PROF"), ',');     /* EP_PROF=from,to: only that window */
    if (comma) stop = atof(comma + 1);
    double host_seconds(void);
    while (start > 1 && host_seconds() < start) Sleep(5);
    while (!g_stop && host_seconds() < stop) {
        Sleep(1);
        if (SuspendThread(g_thread) == (DWORD)-1) break;
        CONTEXT ctx; ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(g_thread, &ctx)) {
            uint64_t pc = ctx.Rip;
            uint32_t h = (uint32_t)((pc * 0x9E3779B97F4A7C15ull) >> 48);
            while (g_pc[h] && g_pc[h] != pc) h = (h + 1) & (PROF_MAX - 1);
            g_pc[h] = pc; g_n[h]++;
        }
        ResumeThread(g_thread);
    }
    return 0;
}

static void dump(void) {
    g_stop = 1;
    Sleep(5);
    FILE *f = fopen("eeprof.txt", "w");
    if (!f) return;
    HMODULE exe = GetModuleHandle(NULL);
    uint64_t base = (uint64_t)exe;
    for (int i = 0; i < PROF_MAX; i++) {
        if (!g_pc[i]) continue;
        /* samples in a DLL (driver, Windows): "dll:<name> count", grouped by
         * profres.py (else they look like the exe's last function) */
        HMODULE m = NULL;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               (LPCSTR)(uintptr_t)g_pc[i], &m) && m != exe) {
            char path[MAX_PATH] = "?";
            GetModuleFileNameA(m, path, sizeof path);
            const char *name = strrchr(path, '\\');
            fprintf(f, "dll:%s %u\n", name ? name + 1 : path, g_n[i]);
            continue;
        }
        fprintf(f, "%llx %u\n", (unsigned long long)(g_pc[i] - base + 0x140000000ull), g_n[i]);
    }
    fclose(f);
}

/* EP_PROF_THREAD=feed or gs (EP_PROF_FEED=1: feed): sample that graphics thread instead of the
 * EE; each calls this with its name */
void prof_target_this_thread(const char *who) {
    if (!getenv("EP_PROF")) return;
    const char *want = getenv("EP_PROF_THREAD");
    if (!want) want = getenv("EP_PROF_FEED") ? "feed" : "";
    if (strcmp(want, who)) return;
    HANDLE h;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_thread = h;
}

void prof_start(void) {
    if (!getenv("EP_PROF")) return;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_thread, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);
    timeBeginPeriod(1);
    CreateThread(NULL, 0, sampler, NULL, 0, NULL);
    atexit(dump);
}
