/* Code patches: named sets of instruction replacements and data words compiled
 * into the recompiled game (recomp/codegen.py --patches config/code_patches.txt),
 * switched on and off while the game runs. Game-neutral.
 *
 * A patched instruction was generated as
 *     if (g_code_patch[set]) { replacement } else { original }
 * so switching a set is one byte; its data words (generated code_patches.c,
 * g_code_patch_data) are written into EE RAM when it is switched on and put
 * back when it is switched off, each only if the word still holds the value
 * expected (the game may have changed it: then it is left and logged). Switch
 * between frames (the vblank, on the game thread). */
#include <string.h>
#include "runtime.h"
#include "ps2cpu.h"

volatile uint8_t g_code_patch[CODE_PATCH_SETS];

static int set_index(const char *name) {
    for (int k = 0; g_code_patch_names[k] && k < CODE_PATCH_SETS; k++)
        if (!strcmp(g_code_patch_names[k], name)) return k;
    return -1;
}

int code_patch_set(const char *name, int on) {
    int k = set_index(name);
    if (k < 0) return 0;                        /* not in this build's patch file */
    on = !!on;
    if (g_code_patch[k] == on) return 1;
    int moved = 0, odd = 0;
    for (const CodePatchData *d = g_code_patch_data; d->set >= 0; d++) {
        if (d->set != k) continue;
        uint32_t have, from = on ? d->orig : d->patched, to = on ? d->patched : d->orig;
        memcpy(&have, g_ram + d->addr, 4);
        if (have == from) { memcpy(g_ram + d->addr, &to, 4); moved++; }
        else if (have != to) { odd++; ep_log("patch", "%s: %08x holds %08x, expected %08x: left as it is", name, d->addr, have, from); }
    }
    g_code_patch[k] = (uint8_t)on;
    ep_log("patch", "%s %s (%d data words%s)", name, on ? "on" : "off", moved, odd ? ", some left" : "");
    return 1;
}

int code_patch_on(const char *name) {
    int k = set_index(name);
    return k >= 0 && g_code_patch[k];
}
