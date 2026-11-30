/* The IOP's disc services, read from the user's disc image:
 *   fileio  (0x80000001) open/read/lseek/close/getstat on cdrom0: files
 *   cdvdfsv (0x80000592 init, 0x80000593 S-commands, 0x80000595 N-commands,
 *            0x80000596 file search, 0x80000597 disk ready)
 *
 * Packet layouts follow Sony's SDK as reimplemented by ps2sdk; every call
 * whose layout is not confirmed by the game yet is logged once.
 */
#include <stdlib.h>
#include "runtime.h"
#include "sif.h"
#include "iso.h"

static uint32_t rd32(const uint8_t *p, uint32_t off) { uint32_t v; memcpy(&v, p + off, 4); return v; }
static void ret32(SifRpcCall *c, int32_t v) {
    if (c->out && c->out_size) memset(c->out, 0, c->out_size);
    if (c->out && c->out_size >= 4) memcpy(c->out, &v, 4);
}

static void once(const char *what, uint32_t fno) {
    static uint32_t seen[128]; static const char *seen_what[128]; static int n;
    for (int k = 0; k < n; k++) if (seen[k] == fno && seen_what[k] == what) return;
    if (n < 128) { seen[n] = fno; seen_what[n] = what; n++; }
    ep_log("iop", "%s: function %u not modelled, answering 0", what, fno);
}

/* copy host bytes into EE memory */
static void to_ee(uint32_t ee, const void *src, uint32_t n) {
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t k = 0; k < n; k++) st8(ee + k, s[k]);
}

/* ---- fileio ------------------------------------------------------------- */
typedef struct Fd {
    int used;
    IsoFile f;
    uint32_t pos;
} Fd;
static Fd g_fds[64];

static int fio_open(const char *name, uint32_t mode) {
    IsoFile f;
    if (strncmp(name, "cdrom", 5) != 0 || !iso_find(name, &f) || f.is_dir) {
        ep_log("fileio", "open \"%s\" (mode %x): not found", name, mode);
        return -2;          /* ENOENT */
    }
    for (int k = 3; k < 64; k++) {
        if (g_fds[k].used) continue;
        g_fds[k] = (Fd){1, f, 0};
        ep_log("fileio", "open \"%s\" = %d (%u bytes)", name, k, f.size);
        return k;
    }
    return -24;             /* EMFILE */
}

static Fd *fd_get(uint32_t fd) { return fd < 64 && g_fds[fd].used ? &g_fds[fd] : NULL; }

/* Sony's SDK 3.0 fileio answers asynchronously: the RPC reply only says
 * "accepted" (nonzero); the result goes into a slot block in EE memory
 * whose address the EE gave at init (function 255), and the IOP then sends
 * SIF command 0x80000011, whose handler copies the result to the caller and
 * signals the caller's semaphore. Block layout:
 *   +0 semaphore to signal   +4 function   +8 result destination
 *   +12 result size          +16 result data
 *   (read: +20/+24 head/tail fix-up sizes, which stay 0 here) */
static uint32_t g_fio_slot;

static void fio_reply(const uint8_t *req, uint32_t fno, const void *data, uint32_t n) {
    uint32_t sema = rd32(req, 0), dest = rd32(req, 4), size = rd32(req, 8);
    uint8_t block[64] = {0};
    memcpy(block, &sema, 4);
    memcpy(block + 4, &fno, 4);
    memcpy(block + 8, &dest, 4);
    memcpy(block + 12, &size, 4);
    memcpy(block + 16, data, n < 48 ? n : 48);
    to_ee(g_fio_slot, block, sizeof block);
    sif_send_cmd(0x80000011, 0, NULL, 0);
}

static void fio_result(SifRpcCall *c, int32_t result) {
    fio_reply(c->in, c->fno, &result, 4);
}

static void srv_fileio(SifRpcCall *c) {
    ret32(c, 1);        /* accepted */
    switch (c->fno) {
    case 255: {         /* init {slot 0, slot 1}: version, single-slot mode */
        g_fio_slot = rd32(c->in, 0);
        if (c->out && c->out_size >= 8) { memcpy(c->out, "3000", 4); memset(c->out + 4, 0, 4); }
        return;
    }
    case 0: {           /* open: +12 mode, +20 name[1024] */
        char name[1025];
        memcpy(name, c->in + 20, 1024);
        name[1024] = 0;
        fio_result(c, fio_open(name, rd32(c->in, 12)));
        return;
    }
    case 1: {           /* close: +12 fd */
        Fd *f = fd_get(rd32(c->in, 12));
        if (f) f->used = 0;
        fio_result(c, f ? 0 : -9);
        return;
    }
    case 2: {           /* read: +12 fd, +16 buffer, +20 size */
        Fd *f = fd_get(rd32(c->in, 12));
        uint32_t ptr = rd32(c->in, 16), size = rd32(c->in, 20);
        if (!f) { fio_result(c, -9); return; }
        if (f->pos > f->f.size) f->pos = f->f.size;
        if (size > f->f.size - f->pos) size = f->f.size - f->pos;
        uint8_t *buf = (uint8_t *)malloc(size ? size : 1);
        if (size && !iso_read(f->f.lsn, f->pos, size, buf)) { free(buf); fio_result(c, -5); return; }
        to_ee(ptr, buf, size);
        free(buf);
        f->pos += size;
        fio_result(c, (int32_t)size);
        return;
    }
    case 4: {           /* lseek: +12 fd, +16 offset, +20 whence */
        Fd *f = fd_get(rd32(c->in, 12));
        int32_t off = (int32_t)rd32(c->in, 16);
        uint32_t whence = rd32(c->in, 20);
        if (!f) { fio_result(c, -9); return; }
        int64_t base = whence == 0 ? 0 : whence == 1 ? f->pos : f->f.size;
        int64_t p = base + off;
        if (p < 0) { fio_result(c, -22); return; }
        f->pos = (uint32_t)p;
        fio_result(c, (int32_t)f->pos);
        return;
    }
    default:
        once("fileio", c->fno);
        fio_result(c, -1);
        return;
    }
}

/* ---- cdvdfsv --------------------------------------------------------------- */
static void srv_cd_init(SifRpcCall *c) {
    ret32(c, 1);
}

static void srv_cd_scmd(SifRpcCall *c) {
    switch (c->fno) {
    case 0x03: ret32(c, 0x14); break;        /* GetDiskType: PS2 DVD */
    case 0x0C: ret32(c, 0x0A); break;        /* Status: paused, spinning */
    case 0x22: ret32(c, 1); break;           /* Mmode */
    case 0x06: ret32(c, 0); break;           /* GetError: none */
    default:
        once("cdvdfsv S-command", c->fno);
        ret32(c, 1);
        break;
    }
}

static void srv_cd_ncmd(SifRpcCall *c) {
    switch (c->fno) {
    case 1: {   /* Read {u32 lsn; u32 sectors; void *buf; mode; ...} */
        uint32_t lsn = rd32(c->in, 0), count = rd32(c->in, 4), buf = rd32(c->in, 8);
        uint8_t *tmp = (uint8_t *)malloc((size_t)count * ISO_SECTOR + 1);
        int ok = iso_read_sectors(lsn, count, tmp);
        if (ok) to_ee(buf, tmp, count * ISO_SECTOR);
        free(tmp);
        ret32(c, ok ? 1 : 0);
        break;
    }
    default:
        once("cdvdfsv N-command", c->fno);
        ret32(c, 1);
        break;
    }
}

static void srv_cd_search(SifRpcCall *c) {
    /* {sceCdlFILE file (32 bytes); char name[256]; void *ee_file} */
    char name[257];
    memcpy(name, c->in + 32, 256);
    name[256] = 0;
    uint32_t dest = c->in_size >= 292 ? rd32(c->in, 288) : 0;
    IsoFile f;
    int ok = iso_find(name, &f);
    ep_log("cdvd", "SearchFile \"%s\": %s", name, ok ? "found" : "not found");
    if (ok && dest) {
        uint8_t entry[32] = {0};
        memcpy(entry, &f.lsn, 4);
        memcpy(entry + 4, &f.size, 4);
        to_ee(dest, entry, 32);
    }
    ret32(c, ok);
}

static void srv_cd_ready(SifRpcCall *c) {
    ret32(c, 2);    /* SCECdComplete: the drive is ready */
}

void iop_cdvd_register(void) {
    sif_register_server(0x80000001, "fileio", srv_fileio);
    sif_register_server(0x80000592, "cdvdfsv init", srv_cd_init);
    sif_register_server(0x80000593, "cdvdfsv S-command", srv_cd_scmd);
    sif_register_server(0x80000595, "cdvdfsv N-command", srv_cd_ncmd);
    sif_register_server(0x80000596, "cdvdfsv search", srv_cd_search);
    sif_register_server(0x80000597, "cdvdfsv disk ready", srv_cd_ready);
}
