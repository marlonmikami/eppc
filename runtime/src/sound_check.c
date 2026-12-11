/* The sound health check: see sound_check.h and docs/EZMIDI.md. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "sound_check.h"

#define KINDS 64
static struct { char msg[160]; unsigned n; } g_kind[KINDS];
static int g_nkinds;
static unsigned g_total, g_gap[SND_GAP_COUNT];
static CRITICAL_SECTION g_lock;
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

static void summary(void) {
    ep_log("sound", "check: %u problems of %d kinds; known gaps: SE stops %u, SE volume/pan changes %u, "
           "SE stop-all %u, mixer settings %u, reverb settings %u (docs/EZMIDI.md)", g_total, g_nkinds,
           g_gap[SND_GAP_SE_STOP], g_gap[SND_GAP_SE_LEVEL], g_gap[SND_GAP_SE_STOP_ALL], g_gap[SND_GAP_MIX],
           g_gap[SND_GAP_REVERB]);
    for (int k = 0; k < g_nkinds; k++) ep_log("sound", "  %6u x %s", g_kind[k].n, g_kind[k].msg);
}

static BOOL CALLBACK init(PINIT_ONCE o, PVOID p, PVOID *c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_lock);
    atexit(summary);
    return TRUE;
}

void snd_problem(const char *fmt, ...) {
    InitOnceExecuteOnce(&g_once, init, NULL, NULL);
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    EnterCriticalSection(&g_lock);
    g_total++;
    int k = 0;
    while (k < g_nkinds && strcmp(g_kind[k].msg, msg)) k++;
    int first = k == g_nkinds;
    if (first && g_nkinds < KINDS) { strcpy(g_kind[k].msg, msg); g_nkinds++; }
    if (k < KINDS) g_kind[k].n++;
    LeaveCriticalSection(&g_lock);
    if (first) ep_log("sound", "PROBLEM: %s", msg);
}

void snd_check_start(void) { InitOnceExecuteOnce(&g_once, init, NULL, NULL); }

void snd_gap(int gap) {
    InitOnceExecuteOnce(&g_once, init, NULL, NULL);
    if (gap >= 0 && gap < SND_GAP_COUNT) InterlockedIncrement((volatile LONG *)&g_gap[gap]);
}
