/* mcserv (high level) for Sony's libmc.
 *
 * First version: the version handshake (function 254) and a log of every
 * other call, so the memory card protocol can be modelled from what the game
 * actually sends.
 */
#include "runtime.h"
#include "sif.h"

static void srv_mcserv(SifRpcCall *c) {
    if (c->out && c->out_size) memset(c->out, 0, c->out_size);
    if (c->fno == 254) {
        /* {result, mcserv version, mcman version}: libmc needs >= 0x20A / 0x20E */
        int32_t v[3] = {0, 0x20B, 0x20E};
        if (c->out && c->out_size >= 12) memcpy(c->out, v, 12);
        return;
    }
    if (c->fno == 1) {
        /* GetInfo {+4 port, +8 slot, +12/+16/+20 want format/free/type,
         * +28 EE info buffer}: info words 0 type, 1 free clusters, 36 formatted */
        uint32_t port, buf;
        memcpy(&port, c->in + 4, 4);
        memcpy(&buf, c->in + 28, 4);
        static int seen_port[2];
        int32_t result;
        if (port == 0) {
            st32(buf + 0, 2);           /* PS2 memory card */
            st32(buf + 4, 8000);        /* free 1 KB clusters */
            st32(buf + 144, 1);         /* formatted */
            result = seen_port[0]++ ? 0 : -1;   /* -1: a (new) formatted card */
        } else {
            st32(buf + 0, 0);
            st32(buf + 4, 0);
            st32(buf + 144, 0);
            result = -10;               /* no card */
        }
        if (c->out && c->out_size >= 4) memcpy(c->out, &result, 4);
        return;
    }
    static uint32_t seen[64]; static int nseen;
    for (int k = 0; k < nseen; k++) if (seen[k] == c->fno) return;
    if (nseen < 64) seen[nseen++] = c->fno;
    uint32_t w[8] = {0};
    memcpy(w, c->in, c->in_size < 32 ? c->in_size : 32);
    ep_log("mc", "function %u (in %u, out %u): %08x %08x %08x %08x %08x %08x %08x %08x", c->fno, c->in_size,
           c->out_size, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
}

void iop_mc_register(void) {
    sif_register_server(0x80000400, "mcserv", srv_mcserv);
}
