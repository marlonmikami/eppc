/* EZMIDI.IRX, the game's own IOP driver (high level).
 *
 * The game built its sound and its disc streaming on Sony's ezmidi sample:
 * RPC server 0x12346 takes 308-byte commands; the command number's high
 * byte is the group (1 = file loads, 2 = transfers, 3/4/5/6 = sound), the low
 * byte the operation. When a load finishes, the real driver calls back into
 * the EE's RPC server 0x12349 (thread 3), whose handler copies data and wakes
 * the requesting thread; here the data goes straight into EE memory and the
 * thread is woken directly.
 *
 * File request layout (as the EE fills it, see EE 0x0018be60):
 *   +0x04 u16 kind (< 0x100: into EE memory; 0x2xx: sound data for the IOP)
 *   +0x08 EE destination  +0x0c byte position in the file (big files come in chunks)
 *   +0x10 offset of the file in the archive, in 2048-byte sectors
 *   +0x14 size in bytes
 *   +0x18 thread to wake  +0x1c path ("/sound/ETC/mainse.bd")
 */
#include <ctype.h>
#include <stdlib.h>
#include "runtime.h"
#include "sif.h"
#include "iso.h"

static uint32_t rd32(const uint8_t *p, uint32_t off) { uint32_t v; memcpy(&v, p + off, 4); return v; }

/* the archive a path lives in: /<dir>/... -> \DATA\<DIR>.DAT */
static int archive_for(const char *path, IsoFile *out) {
    static struct { char name[32]; IsoFile f; int ok; } cache[32];
    static int ncache;
    while (*path == '/' || *path == '\\') path++;
    char dir[32];
    int n = 0;
    while (path[n] && path[n] != '/' && path[n] != '\\' && n < 31) { dir[n] = (char)toupper((unsigned char)path[n]); n++; }
    dir[n] = 0;
    for (int k = 0; k < ncache; k++)
        if (!strcmp(cache[k].name, dir)) { *out = cache[k].f; return cache[k].ok; }
    char iso_path[64];
    snprintf(iso_path, sizeof iso_path, "cdrom0:/DATA/%s.DAT;1", dir);
    IsoFile f;
    int ok = iso_find(iso_path, &f);
    if (ncache < 32) { snprintf(cache[ncache].name, 32, "%s", dir); cache[ncache].f = f; cache[ncache].ok = ok; ncache++; }
    *out = f;
    return ok;
}

static int g_bgm_slot = 3;     /* stream slot the next BGM load goes to */

static void file_request(SifRpcCall *c) {
    const uint8_t *r = c->in;
    uint16_t kind; memcpy(&kind, r + 4, 2);
    uint32_t offset = rd32(r, 0x10), size = rd32(r, 0x14), thread = rd32(r, 0x18);
    uint32_t dest = kind < 0x100 ? rd32(r, 0x08) : 0, dest_size = 0;
    char path[257];
    memcpy(path, r + 0x1c, 256);
    path[256] = 0;
    IsoFile dat;
    if (!archive_for(path, &dat)) {
        ep_log("ezmidi", "load \"%s\": no archive for it", path);
    } else if (dest) {
        /* into EE memory */
        uint32_t n = dest_size && dest_size < size ? dest_size : size;
        uint8_t *buf = (uint8_t *)malloc(n ? n : 1);
        if (n && iso_read(dat.lsn + offset, rd32(r, 0x0c), n, buf))   /* +0x0c: byte position (chunked loads) */
            for (uint32_t k = 0; k < n; k++) st8(dest + k, buf[k]);
        else if (n)
            ep_log("ezmidi", "load \"%s\": read failed", path);
        free(buf);
        ep_log("ezmidi", "load \"%s\" (%u bytes at %x) -> EE %08x", path, n, offset, dest);
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   request %08x %08x %08x %08x %08x %08x %08x", rd32(r, 0), rd32(r, 4), rd32(r, 8), rd32(r, 12),
                   rd32(r, 16), rd32(r, 20), rd32(r, 24));
    } else if ((c->fno >> 8) == 2 && kind < 8 && strlen(path) > 4 && !strcmp(path + strlen(path) - 4, ".ags")) {
        /* a voice clip on stream slot <kind>: +0x0c byte position in the .ags
         * archive, +0x14 size (mono PS2 ADPCM). 44.1 kHz by ear (22.05 and 32
         * sounded too deep; EP_VOICE_RATE to override). */
        void audio_voice_play(int slot, uint32_t lsn, uint32_t pos, uint32_t size, uint32_t rate, int vol);
        static int rate = -1;
        if (rate < 0) rate = getenv("EP_VOICE_RATE") ? atoi(getenv("EP_VOICE_RATE")) : 44100;
        /* lines without a recording point at a 2 KB filler entry (not silence) */
        if (size > 0x800) audio_voice_play((int)kind, dat.lsn + offset, rd32(r, 0x0c), size, (uint32_t)rate, 127);
        ep_log("ezmidi", "voice \"%s\" clip at +%x (%u bytes) on slot %u", path, rd32(r, 0x0c), size, kind);
    } else if (c->fno == 0x201 && kind < 8) {
        /* BGM stream into slot <kind> (see audio.c) */
        void audio_stream_start(int slot, uint32_t lsn, uint32_t size);
        /* the slot: the one the game just stopped (command 2 with volume 1, no fade) */
        audio_stream_start(g_bgm_slot, dat.lsn + offset, size);
        ep_log("ezmidi", "BGM \"%s\" -> stream slot %d", path, g_bgm_slot);
    } else if ((kind == 0x205 || kind == 0x208) && rd32(r, 0) >= 1) {
        /* sound effect bank: .bd samples (0x205) / .th table + HD header (0x208), paired by request number */
        void audio_se_bank_file(int index, int is_header, uint32_t lsn, uint32_t size);
        audio_se_bank_file((int)(rd32(r, 0) - 1) / 2, kind == 0x208, dat.lsn + offset, size);
        ep_log("ezmidi", "SE bank %d %s \"%s\"", (int)(rd32(r, 0) - 1) / 2, kind == 0x208 ? "header" : "samples", path);
    } else {
        /* stays on the IOP: sound banks and sequences for the SPU2 */
        ep_log("ezmidi", "load \"%s\" (%u bytes at %x, kind %x) -> IOP (kept for sound)", path, size, offset, kind);
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   fno %x request %08x %08x %08x %08x %08x %08x %08x", c->fno, rd32(r, 0), rd32(r, 4), rd32(r, 8),
                   rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24));
    }
    if (thread) kernel_wakeup_thread((int)thread);
}

void srv_ezmidi(SifRpcCall *c) {
    if (c->out && c->out_size) memset(c->out, 0, c->out_size);
    if (c->fno == 0x205) {
        /* stream finished? (EZMIDI polls an event flag bit per slot; the slot is at +284) */
        int audio_stream_done(int slot);
        int32_t done = audio_stream_done((int)rd32(c->in, 284));
        if (c->out && c->out_size >= 4) memcpy(c->out, &done, 4);
        return;
    }
    if (c->fno == 2) {
        /* stream volume: {0, slot, volume 0..255, fade frames} */
        void audio_stream_volume(int slot, int volume, int frames);
        int slot = (int)rd32(c->in, 4), vol = (int)rd32(c->in, 8), frames = (int)rd32(c->in, 12);
        if (vol <= 1 && frames == 0) g_bgm_slot = slot;
        audio_stream_volume(slot, vol, frames);
        return;
    }
    switch (c->fno >> 8) {
    case 1:     /* file loads */
    case 2:
        if ((c->fno & 0xFF) == 1 || (c->fno & 0xFF) == 2) { file_request(c); return; }
        break;
    default:
        break;
    }
    if (c->fno == 0x401) {
        /* sound effect requests in the per-frame block (half w0): 10-word entries
         * {serial, 0 = play, SE number, volume, pan, volume, ...}; entry 0 for now */
        void audio_se_play(int bank, int prog, int vol, int pan);
        const uint32_t *blk = (const uint32_t *)(g_iop_ram + (rd32(c->in, 0) & 1) * 0x1400);
        /* only newer requests: the game rewrites old ones into the block later */
        static uint32_t last_serial;
        const uint32_t *en = blk + 1;
        if ((int32_t)(en[0] - last_serial) > 0) {
            last_serial = en[0];
            if (en[1] == 0) audio_se_play(0, (int)en[2], (int)(en[3] & 0x7F), (int)(en[4] & 0x7F));
        }
    }
    if (c->fno == 0x401 && getenv("EP_DUMP_SEBLK")) {
        /* the per-frame sound block the EE copied to IOP RAM (half w0) */
        static uint32_t prev[0x1400 / 4];
        const uint32_t *blk = (const uint32_t *)(g_iop_ram + rd32(c->in, 0) * 0x1400);
        char line[2048]; int n = 0;
        for (int k = 0; k < 0x1400 / 4 && n < 1900; k++)
            if (blk[k] != prev[k]) n += snprintf(line + n, sizeof line - (size_t)n, "[%x]=%08x ", k * 4, blk[k]);
        memcpy(prev, blk, sizeof prev);
        if (n) {
            /* the 10-word entries that changed, in full */
            for (int e = 0; e < (0x1400 / 4 - 1) / 10; e++) {
                const uint32_t *en = blk + 1 + e * 10;
                static uint32_t prev_e[512][10];
                if (memcmp(prev_e[e], en, 40)) {
                    ep_log("ezmidi", "seblk entry %d: %x %x %x %x %x %x %x %x %x %x", e, en[0], en[1], en[2], en[3], en[4],
                           en[5], en[6], en[7], en[8], en[9]);
                    memcpy(prev_e[e], en, 40);
                }
            }
        }
    }
    if (c->fno == 0x401 && getenv("EP_DUMP_401")) {
        static uint8_t last[308];
        if (c->in_size <= 308 && memcmp(last, c->in, c->in_size)) {
            memcpy(last, c->in, c->in_size);
            char line[1400]; int n = 0;
            for (uint32_t k = 0; k < c->in_size && n < 1300; k += 4) n += snprintf(line + n, sizeof line - (size_t)n, "%08x ", rd32(c->in, k));
            ep_log("ezmidi", "401: %s", line);
        }
    }
    if (getenv("EP_DUMP_EZMIDI")) {
        const uint8_t *r = c->in;
        ep_log("ezmidi", "cmd %x in %u: %08x %08x %08x %08x %08x %08x %08x %08x", c->fno, c->in_size, rd32(r, 0), rd32(r, 4),
               rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24), rd32(r, 28));
    }
    static uint32_t seen[64]; static int nseen;
    for (int k = 0; k < nseen; k++) if (seen[k] == c->fno) return;
    if (nseen < 64) seen[nseen++] = c->fno;
    ep_log("ezmidi", "command %x not modelled (answering zeros)", c->fno);
}
