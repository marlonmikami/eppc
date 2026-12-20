/* SIF: the EE's link to the IOP, and the IOP side of it (high level).
 *
 * The game's own SIF libraries run unchanged on the EE. They send command
 * packets with the SifSetDma syscall; here those packets are decoded and
 * answered as the IOP's sifcmd/sifrpc would: replies are written into the
 * EE's receive buffer and the SIF0 DMA interrupt (DMAC channel 5) is raised,
 * so the game's handler processes them. One reply is in flight at a time,
 * like the real SIF0 channel.
 *
 * RPC servers (cdvdfsv, fileio, padman, mcserv, sdrdrv, ezmidi, ...) plug in
 * through sif_register_server.
 */
#include <stdlib.h>
#include "runtime.h"
#include "hw.h"
#include "sif.h"

uint8_t g_iop_ram[IOP_RAM_SIZE];

/* hardware registers 0x1000F200.. and the software registers */
static uint32_t g_mscom, g_smcom, g_msflg, g_smflg;
static uint32_t g_sysreg[8];            /* SifSetReg(0x80000000 + n) */
static uint32_t g_ee_pktbuf;            /* where replies go in EE memory */
static int g_dma_id;
static int g_iop_resets;

#define IOP_CMDBUF 0x0001F000u          /* the IOP's command receive buffer */
#define SIF_STAT_SIFINIT 0x10000u
#define SIF_STAT_CMDINIT 0x20000u
#define SIF_STAT_BOOTEND 0x40000u

enum {
    SIF_CMD_CHANGE_SADDR = 0x80000000, SIF_CMD_SET_SREG = 0x80000001,
    SIF_CMD_INIT_CMD = 0x80000002, SIF_CMD_RESET_CMD = 0x80000003,
    SIF_CMD_RPC_END = 0x80000008, SIF_CMD_RPC_BIND = 0x80000009,
    SIF_CMD_RPC_CALL = 0x8000000A, SIF_CMD_RPC_RDATA = 0x8000000C,
};

/* ---- the reply queue (IOP -> EE) ---------------------------------------- */
typedef struct Reply {
    uint8_t pkt[128];
    uint32_t size;
    double ready;           /* host time the IOP has the reply ready */
} Reply;

/* how long the IOP takes to answer a command: long enough that the thread
 * that sent it blocks and lower-priority threads run, as on the PS2 */
#define IOP_LATENCY 0.0002
static Reply g_replies[64];
static int g_rq_head, g_rq_tail, g_reply_in_flight;

static void deliver_next(void) {
    if (g_reply_in_flight || g_rq_head == g_rq_tail) return;
    if (!g_ee_pktbuf) return;
    Reply *r = &g_replies[g_rq_head];
    if (host_seconds() < r->ready) return;
    g_rq_head = (g_rq_head + 1) % 64;
    memcpy(gptr(g_ee_pktbuf), r->pkt, r->size);
    g_reply_in_flight = 1;
    *dma_reg(DMA_SIF0, 0x00) |= 0x100;
    dma_complete(DMA_SIF0);                /* raises the game's SIF0 handler */
}

/* the kernel calls this after the SIF0 handlers ran */
void sif_interrupt_done(void) {
    g_reply_in_flight = 0;
    deliver_next();
}

static void queue_reply_opt(uint32_t cid, uint32_t opt, const uint32_t *words, int nwords);
static void queue_reply(uint32_t cid, const uint32_t *words, int nwords) {
    queue_reply_opt(cid, 0, words, nwords);
}

/* a command from the IOP to the EE (handled by the game's sceSifAddCmdHandler) */
void sif_send_cmd(uint32_t cid, uint32_t opt, const uint32_t *words, int nwords) {
    queue_reply_opt(cid, opt, words, nwords);
}

static void queue_reply_opt(uint32_t cid, uint32_t opt, const uint32_t *words, int nwords) {
    int next = (g_rq_tail + 1) % 64;
    if (next == g_rq_head) ep_fatal("SIF reply queue overflow");
    Reply *r = &g_replies[g_rq_tail];
    uint32_t size = 16 + (uint32_t)nwords * 4;
    uint32_t hdr[4] = {size & 0xFF, 0, cid, opt};
    memcpy(r->pkt, hdr, 16);
    memcpy(r->pkt + 16, words, (size_t)nwords * 4);
    r->size = size;
    r->ready = host_seconds() + IOP_LATENCY;
    g_rq_tail = next;
}

/* called with the other timed hardware events */
void sif_update(void) { deliver_next(); }

/* the next reply now, without the IOP's latency: for a caller that knows the
 * EE side only polls for it (the memory card task, menu_fade.c); 1 if one went */
int sif_reply_now(void) {
    if (g_reply_in_flight || g_rq_head == g_rq_tail || !g_ee_pktbuf) return 0;
    g_replies[g_rq_head].ready = 0;
    deliver_next();
    return 1;
}

double sif_next_event(void) {
    if (g_reply_in_flight || g_rq_head == g_rq_tail) return 1e300;
    return g_replies[g_rq_head].ready;
}

/* ---- RPC servers ---------------------------------------------------------- */
typedef struct Server {
    uint32_t sid;
    const char *name;
    SifRpcHandler fn;
    uint32_t iop_addr;      /* the server's identity, as the EE sees it */
    uint32_t iop_buf;       /* its receive buffer in IOP memory */
} Server;
static Server g_servers[64];
static int g_nservers;
static uint32_t g_iop_alloc = 0x00100000u;   /* bump allocator in IOP RAM */

static uint32_t iop_alloc(uint32_t size) {
    uint32_t a = g_iop_alloc;
    g_iop_alloc = (g_iop_alloc + size + 63) & ~63u;
    if (g_iop_alloc > IOP_RAM_SIZE) ep_fatal("IOP RAM exhausted");
    return a;
}

void sif_register_server(uint32_t sid, const char *name, SifRpcHandler fn) {
    Server *s = &g_servers[g_nservers++];
    s->sid = sid;
    s->name = name;
    s->fn = fn;
    s->iop_addr = iop_alloc(64);
    s->iop_buf = iop_alloc(0x10000);
}

static Server *server_by_sid(uint32_t sid) {
    for (int k = 0; k < g_nservers; k++) if (g_servers[k].sid == sid) return &g_servers[k];
    return NULL;
}

static Server *server_by_addr(uint32_t a) {
    for (int k = 0; k < g_nservers; k++) if (g_servers[k].iop_addr == a) return &g_servers[k];
    return NULL;
}

static void rpc_bind(const uint32_t *p) {
    uint32_t rec_id = p[4], pkt_addr = p[5], rpc_id = p[6], client = p[7], sid = p[8];
    Server *s = server_by_sid(sid);
    static uint32_t logged[64]; static int nlogged;
    int seen = 0;
    for (int k = 0; k < nlogged; k++) if (logged[k] == sid) seen = 1;
    if (!seen && nlogged < 64) {
        logged[nlogged++] = sid;
        ep_log("sif", "bind to RPC server %08x (%s)", sid, s ? s->name : "unknown: the EE will retry");
    }
    /* an unknown server answers with server 0, so the EE keeps retrying, as
     * on a PS2 whose module has not registered it yet */
    uint32_t w[8] = {rec_id, pkt_addr, rpc_id, client, SIF_CMD_RPC_BIND,
                     s ? s->iop_addr : 0, s ? s->iop_buf : 0, 0};
    queue_reply(SIF_CMD_RPC_END, w, 8);
}

static void rpc_call(const uint32_t *p) {
    uint32_t rec_id = p[4], pkt_addr = p[5], rpc_id = p[6], client = p[7];
    uint32_t fno = p[8], send_size = p[9], receive = p[10], recv_size = p[11], server = p[13];
    Server *s = server_by_addr(server);
    if (!s) ep_fatal("RPC call to unknown server %08x", server);
    SifRpcCall call = {
        .fno = fno,
        .in = g_iop_ram + (s->iop_buf & IOP_RAM_MASK),
        .in_size = send_size,
        .out = receive ? (uint8_t *)gptr(receive) : NULL,
        .out_size = recv_size,
        .out_addr = receive,
    };
    static int trace = -1;
    if (trace < 0) trace = getenv("EP_TRACE_RPC") != NULL;
    if (trace) ep_log("rpc", "%s fn %u in %u out %u", s->name, fno, send_size, recv_size);
    s->fn(&call);
    uint32_t w[8] = {rec_id, pkt_addr, rpc_id, client, SIF_CMD_RPC_CALL, server, s->iop_buf, 0};
    queue_reply(SIF_CMD_RPC_END, w, 8);
}

static void handle_command(uint32_t iop_addr) {
    const uint32_t *p = (const uint32_t *)(g_iop_ram + (iop_addr & IOP_RAM_MASK));
    uint32_t cid = p[2];
    switch (cid) {
    case SIF_CMD_CHANGE_SADDR:
        g_ee_pktbuf = p[4];
        ep_log("sif", "EE receive buffer at %08x", g_ee_pktbuf);
        deliver_next();
        break;
    case SIF_CMD_SET_SREG:
        if (p[4] < 8) g_sysreg[p[4]] = p[5];
        break;
    case SIF_CMD_INIT_CMD:
        ep_log("sif", "init command (opt %08x)", p[3]);
        if (p[3] == 1) {
            /* RPC init: the IOP reports its RPC layer ready through
             * software register 0 (Sony's SIF_SREG_RPCINIT) */
            uint32_t w[2] = {0, 1};
            queue_reply(SIF_CMD_SET_SREG, w, 2);
        }
        break;
    case SIF_CMD_RESET_CMD: {
        /* reboot the IOP with a module image: the HLE IOP is ready at once */
        /* layout: header, arg length, mode, then the argument string */
        const char *arg = (const char *)(p + 6);
        ep_log("sif", "IOP reset (mode %u): \"%.*s\"", p[5], (int)(p[4] < 80 ? p[4] : 80), arg);
        g_iop_resets++;
        g_rq_head = g_rq_tail = 0;
        g_reply_in_flight = 0;
        break;
    }
    case SIF_CMD_RPC_BIND: rpc_bind(p); break;
    case SIF_CMD_RPC_CALL: rpc_call(p); break;
    default:
        ep_log("sif", "command %08x not modelled", cid);
        break;
    }
}

/* ---- the syscalls and registers -------------------------------------------- */
int sif_set_dma(uint32_t list, int count) {
    for (int n = 0; n < count; n++) {
        uint32_t t = list + (uint32_t)n * 16;
        uint32_t src = ld32(t), dest = ld32(t + 4), size = ld32(t + 8);
        uint32_t d = dest & IOP_RAM_MASK;
        if (d + size > IOP_RAM_SIZE) ep_fatal("SIF DMA past the end of IOP RAM (%08x+%x)", dest, size);
        for (uint32_t k = 0; k < size; k += 4) {
            uint32_t w = ld32(src + k);
            memcpy(g_iop_ram + d + k, &w, size - k < 4 ? size - k : 4);
        }
        if (d == IOP_CMDBUF) handle_command(dest);
        else if (d - IOP_PAD_ACT_BASE < 8u * 0x40u) {
            void iop_pad_dma(uint32_t iop_addr, uint32_t size);
            iop_pad_dma(d, size);
        }
        else if (getenv("EP_TRACE_SIFDMA")) {
            uint32_t w0 = ld32(src), w1 = ld32(src + 4), w2 = ld32(src + 8), w3 = ld32(src + 12);
            ep_log("sif", "DMA %08x -> IOP %08x size %x: %08x %08x %08x %08x", src, dest, size, w0, w1, w2, w3);
        }
    }
    return ++g_dma_id;
}

int sif_dma_stat(int id) {
    (void)id;
    return -1;      /* transfers finish at once */
}

static uint32_t smflg_read(void) {
    /* the HLE IOP is booted and its command layer up from the start */
    return g_smflg | SIF_STAT_SIFINIT | SIF_STAT_CMDINIT | SIF_STAT_BOOTEND;
}

int sif_set_reg(uint32_t reg, uint32_t value) {
    if (reg & 0x80000000u) {
        g_sysreg[reg & 7] = value;
        if (reg == 0x80000001u) { g_ee_pktbuf = value; deliver_next(); }   /* MAINADDR */
        return 0;
    }
    switch (reg) {
    case 1: g_mscom = value; break;
    case 2: g_smcom = value; break;
    case 3: g_msflg |= value; break;
    case 4: g_smflg &= ~value; break;
    default: break;
    }
    return 0;
}

uint32_t sif_get_reg(uint32_t reg) {
    if (reg & 0x80000000u) {
        if (reg == 0x80000000u) return IOP_CMDBUF;      /* SUBADDR: the IOP's buffer */
        return g_sysreg[reg & 7];
    }
    switch (reg) {
    case 1: return g_mscom;
    case 2: return g_smcom;
    case 3: return g_msflg;
    case 4: return smflg_read();
    default: return 0;
    }
}

uint32_t sif_read(uint32_t a) {
    switch (a) {
    case 0x1000F200: return g_mscom;
    case 0x1000F210: return g_smcom;
    case 0x1000F220: return g_msflg;
    case 0x1000F230: return smflg_read();
    default: return 0;
    }
}

void sif_write(uint32_t a, uint32_t v) {
    switch (a) {
    case 0x1000F200: g_mscom = v; break;
    case 0x1000F220: g_msflg |= v; break;
    case 0x1000F230: g_smflg &= ~v; break;
    default: break;
    }
}

void sif_init(void) {
    iop_servers_init();
}
