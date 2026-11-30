/* VU0 control registers and microprograms (vcallms). */
#include "runtime.h"
#include "hw.h"

void vu0_ctc2(Cpu *c, int reg, uint32_t v) {
    if (reg == 0) return;
    if (reg < 16) { c->vi[reg] = v & 0xFFFF; return; }
    switch (reg) {
    case VI_FBRST:          /* resets: nothing to reset in a synchronous VU0 */
        c->vi[reg] = v & 0x0C0C;
        return;
    case VI_STATUS:
        c->vi[reg] = (c->vi[reg] & 0x3F) | (v & 0xFC0);
        return;
    default:
        c->vi[reg] = v;
        return;
    }
}

void vu0_callms(Cpu *c, uint32_t addr) {
    static int warned;
    if (!warned++)
        ep_log("vu0", "VU0 microprogram at %04x called: the VU0 micro interpreter is not written yet", addr);
    (void)c;
}
