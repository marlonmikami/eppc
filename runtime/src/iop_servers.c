/* The high-level IOP's RPC servers.
 *
 * First version: every server the game is known to bind logs its calls
 * (once per function number) and answers with zeros, except the module
 * loader and the IOP heap, which report success. Each grows into a real
 * implementation as the boot log shows what the game asks of it.
 */
#include "runtime.h"
#include "sif.h"

static void log_call(const char *name, SifRpcCall *c) {
    static struct { const char *name; uint32_t fno; } seen[256];
    static int nseen;
    for (int k = 0; k < nseen; k++)
        if (seen[k].name == name && seen[k].fno == c->fno) return;
    if (nseen < 256) { seen[nseen].name = name; seen[nseen].fno = c->fno; nseen++; }
    ep_log("iop", "%s: function %u (in %u bytes, out %u bytes at %08x)", name, c->fno, c->in_size,
           c->out_size, c->out_addr);
}

static void zero_out(SifRpcCall *c) {
    if (c->out && c->out_size) memset(c->out, 0, c->out_size);
}

#define STUB(fn, label)                                       \
    static void fn(SifRpcCall *c) { log_call(label, c); zero_out(c); }
STUB(srv_fileio, "fileio")
STUB(srv_cdvd_init, "cdvdfsv init")
STUB(srv_cdvd_scmd, "cdvdfsv S-command")
STUB(srv_cdvd_ncmd, "cdvdfsv N-command")
STUB(srv_cdvd_search, "cdvdfsv search")
STUB(srv_cdvd_ready, "cdvdfsv disk ready")
STUB(srv_padman, "padman")
STUB(srv_padman_ext, "padman ext")
STUB(srv_mcserv, "mcserv")
STUB(srv_sdrdrv, "sdrdrv")
STUB(srv_ezmidi, "ezmidi")

/* loadfile: module loads succeed */
static void srv_loadfile(SifRpcCall *c) {
    static int next_id = 1;
    log_call("loadfile", c);
    zero_out(c);
    if (c->fno == 255) {
        /* the SDK's loadfile client checks the module's version string */
        if (c->out && c->out_size >= 4) memcpy(c->out, "3000", 4);
        return;
    }
    const char *path = c->in_size > 8 ? (const char *)c->in + 8 : "";
    ep_log("iop", "loadfile: function %u \"%.200s\"", c->fno, path);
    if (c->out && c->out_size >= 8) {
        int32_t res[2] = {next_id++, 0};
        memcpy(c->out, res, 8);
    }
}

/* iopheap: allocations come from a simple bump allocator */
static void srv_iopheap(SifRpcCall *c) {
    static uint32_t next = 0x00180000u;
    log_call("iopheap", c);
    zero_out(c);
    uint32_t size = 0;
    if (c->in_size >= 4) memcpy(&size, c->in, 4);
    if (c->fno == 1 && c->out && c->out_size >= 4) {     /* alloc */
        uint32_t a = next;
        next = (next + size + 63) & ~63u;
        memcpy(c->out, &a, 4);
    }
}

void iop_servers_init(void) {
    sif_register_server(0x80000001, "fileio", srv_fileio);
    sif_register_server(0x80000003, "iopheap", srv_iopheap);
    sif_register_server(0x80000006, "loadfile", srv_loadfile);
    sif_register_server(0x80000592, "cdvdfsv init", srv_cdvd_init);
    sif_register_server(0x80000593, "cdvdfsv S-command", srv_cdvd_scmd);
    sif_register_server(0x80000595, "cdvdfsv N-command", srv_cdvd_ncmd);
    sif_register_server(0x80000596, "cdvdfsv search", srv_cdvd_search);
    sif_register_server(0x80000597, "cdvdfsv disk ready", srv_cdvd_ready);
    sif_register_server(0x80000100, "padman", srv_padman);
    sif_register_server(0x80000101, "padman ext", srv_padman_ext);
    sif_register_server(0x8000010F, "padman", srv_padman);
    sif_register_server(0x80000400, "mcserv", srv_mcserv);
    sif_register_server(0x80000701, "sdrdrv", srv_sdrdrv);
    /* the game's own sound driver, EZMIDI.IRX (built on Sony's ezmidi sample) */
    sif_register_server(0x00012346, "ezmidi", srv_ezmidi);
}
