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

/* eh_ctx_save(jb) / eh_ctx_restore(jb): setjmp and longjmp of our own (Windows x64,
 * same fiber). Buffer: rbx rbp rdi rsi r12 r13 r14 r15, rsp after the return, the
 * return address, then xmm6-15 at byte 80 (16-aligned). */
__asm__(
    ".text\n"
    ".globl eh_ctx_save\n"
    "eh_ctx_save:\n"
    "    movq %rbx, 0(%rcx)\n"
    "    movq %rbp, 8(%rcx)\n"
    "    movq %rdi, 16(%rcx)\n"
    "    movq %rsi, 24(%rcx)\n"
    "    movq %r12, 32(%rcx)\n"
    "    movq %r13, 40(%rcx)\n"
    "    movq %r14, 48(%rcx)\n"
    "    movq %r15, 56(%rcx)\n"
    "    leaq 8(%rsp), %rdx\n"
    "    movq %rdx, 64(%rcx)\n"
    "    movq (%rsp), %rdx\n"
    "    movq %rdx, 72(%rcx)\n"
    "    movdqa %xmm6, 80(%rcx)\n"
    "    movdqa %xmm7, 96(%rcx)\n"
    "    movdqa %xmm8, 112(%rcx)\n"
    "    movdqa %xmm9, 128(%rcx)\n"
    "    movdqa %xmm10, 144(%rcx)\n"
    "    movdqa %xmm11, 160(%rcx)\n"
    "    movdqa %xmm12, 176(%rcx)\n"
    "    movdqa %xmm13, 192(%rcx)\n"
    "    movdqa %xmm14, 208(%rcx)\n"
    "    movdqa %xmm15, 224(%rcx)\n"
    "    xorl %eax, %eax\n"
    "    ret\n"
    ".globl eh_ctx_restore\n"
    "eh_ctx_restore:\n"
    "    movq 0(%rcx), %rbx\n"
    "    movq 8(%rcx), %rbp\n"
    "    movq 16(%rcx), %rdi\n"
    "    movq 24(%rcx), %rsi\n"
    "    movq 32(%rcx), %r12\n"
    "    movq 40(%rcx), %r13\n"
    "    movq 48(%rcx), %r14\n"
    "    movq 56(%rcx), %r15\n"
    "    movdqa 80(%rcx), %xmm6\n"
    "    movdqa 96(%rcx), %xmm7\n"
    "    movdqa 112(%rcx), %xmm8\n"
    "    movdqa 128(%rcx), %xmm9\n"
    "    movdqa 144(%rcx), %xmm10\n"
    "    movdqa 160(%rcx), %xmm11\n"
    "    movdqa 176(%rcx), %xmm12\n"
    "    movdqa 192(%rcx), %xmm13\n"
    "    movdqa 208(%rcx), %xmm14\n"
    "    movdqa 224(%rcx), %xmm15\n"
    "    movq 64(%rcx), %rsp\n"
    "    movl $1, %eax\n"
    "    jmpq *72(%rcx)\n");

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
        eh_ctx_restore(f->jb);
    }
    ep_fatal("C++ exception: no running function owns landing pad %08x (sp %08x)", pad, sp);
}
