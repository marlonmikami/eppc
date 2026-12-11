/* C++ exceptions: resuming a landing pad (docs/CPP_EXCEPTIONS.md).
 *
 * The game's own unwinder (GCC's, recompiled like the rest) finds the handler by
 * reading the guest stack and the exception tables, restores the callee-saved
 * registers, puts the exception in a0 / a1, sets sp to the frame of the function
 * that handles it and "returns" to the landing pad. Recompiled, that return lands
 * in __cxa_throw instead, so the unwinder's exits call ee_eh_install when ra is not
 * the address they were called from. The function that owns the landing pad is a C
 * frame further up this fiber's stack: it recorded a resume point when it was entered
 * (EH_FRAME in the generated code); jump back to it, and it runs the landing pad. */
#include <stdint.h>
#include "runtime.h"

static Cpu *volatile g_eh_cpu;      /* the Cpu being resumed (guest code runs on one host thread) */

Cpu *eh_resume_cpu(void) {
    Cpu *c = g_eh_cpu;
    c->depth = ((EhFrame *)c->eh_top)->depth;
    return c;
}

void ee_eh_install(Cpu *c) {
    uint32_t pad = c->r[31].uw[0], sp = c->r[29].uw[0];
    /* the innermost running instance of the function the pad belongs to, of those whose
     * frame holds the target sp (a deeper call of the same function has a lower entry sp) */
    for (EhFrame *f = (EhFrame *)c->eh_top; f; f = f->prev) {
        if (pad < f->start || pad >= f->end || sp >= f->sp) continue;
        static uint32_t seen[64];
        static int nseen;
        int k = 0;
        while (k < nseen && seen[k] != pad) k++;
        if (k == nseen && nseen < 64) {
            seen[nseen++] = pad;
            ep_log("eh", "C++ exception: resuming function %08x at landing pad %08x (sp %08x)", f->start, pad, sp);
        }
        c->eh_top = f;          /* the frames skipped no longer run */
        f->target = pad;
        g_eh_cpu = c;
        __builtin_longjmp(f->jb, 1);
    }
    ep_fatal("C++ exception: no running function owns landing pad %08x (sp %08x)", pad, sp);
}
