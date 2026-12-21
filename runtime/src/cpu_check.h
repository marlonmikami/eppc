/* Which processor level this PC has: 3 = x86-64-v3 (AVX2: Intel since 2013, AMD since 2015),
 * 2 = x86-64-v2 (SSE4.2: Intel since about 2009, AMD since 2011), 1 = older, too old for the
 * port. The graphics code and the VU1 code are built for level 3 or 2; the setup picks
 * (docs/CPU_LEVELS.md). Asked by the launcher and by the game before that code runs.
 * EP_TEST_CPU_LEVEL=1 or 2: at most that level (tests; tools/setup.py reads it too). */
#pragma once
#include <stdlib.h>

#define CPU_TOO_OLD "This PC's processor is too old for the game: it does not have SSE4.2 " \
                    "(Intel processors since about 2009 and AMD since 2011 have it)."

static inline int cpu_level(void) {
    __builtin_cpu_init();
    int n = __builtin_cpu_supports("x86-64-v3") ? 3 : __builtin_cpu_supports("x86-64-v2") ? 2 : 1;
    const char *t = getenv("EP_TEST_CPU_LEVEL");
    return t && atoi(t) > 0 && atoi(t) < n ? atoi(t) : n;
}
