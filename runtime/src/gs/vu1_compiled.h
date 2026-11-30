/* Recompiled VU1 micro memory images (generated/vu1, tools/vu1gen.py). */
#ifndef EP_VU1_COMPILED_H
#define EP_VU1_COMPILED_H

#include <stdint.h>

/* runs the program starting at a byte address; returns 1 when it ended
 * (E bit), 0 when it hit the step limit */
typedef int (*Vu1CompiledFn)(uint32_t addr);

typedef struct Vu1Compiled {
    uint64_t hash;          /* FNV-1a 64 of the 16 KB micro memory */
    Vu1CompiledFn run;
} Vu1Compiled;

extern const Vu1Compiled g_vu1_compiled[];
extern const int g_vu1_ncompiled;

#endif
