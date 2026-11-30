/* EP_PROF=1: sample the EE thread's instruction pointer every ~0.2 ms and
 * write "address count" lines to eeprof.txt at exit (resolve with
 * tools/profres.py build/Release/eternal-poison.exe eeprof.txt). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#define PROF_MAX 65536
static HANDLE g_thread;
static uint64_t g_pc[PROF_MAX];
static uint32_t g_n[PROF_MAX];
static volatile int g_stop;

static DWORD WINAPI sampler(LPVOID arg) {
    (void)arg;
    double start = atof(getenv("EP_PROF"));     /* EP_PROF=seconds: start sampling then (1 = at once) */
    if (start > 1) Sleep((DWORD)(start * 1000));
    while (!g_stop) {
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
    uint64_t base = (uint64_t)GetModuleHandle(NULL);
    for (int i = 0; i < PROF_MAX; i++)
        if (g_pc[i]) fprintf(f, "%llx %u\n", (unsigned long long)(g_pc[i] - base + 0x140000000ull), g_n[i]);
    fclose(f);
}

/* EP_PROF_FEED=1: sample the graphics feed thread instead (it calls this) */
void prof_target_this_thread(void) {
    if (!getenv("EP_PROF") || !getenv("EP_PROF_FEED")) return;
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
