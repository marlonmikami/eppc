/* gfxreplay: replay a graphics stream recording (EP_GFX_RECORD) offline.
 *
 *   gfxreplay [options] gfxrec.bin
 *     -a        keep going after the first digest difference (default: stop there)
 *     -v        one line per item
 *     -n N      stop after N items
 *     -f        one line per frame (display flip): items, FINISH count, primitives
 *
 * Runs the recorded items, in order and on one thread, through the game's own
 * VIF1 / VU1 (recompiled images and interpreter) / GIF / GS code, and compares
 * the state digest after each item with the one recorded in the game:
 *   - the replay shows the same problem (e.g. the VIF1 parser stuck, no FINISH):
 *     the input (what the EE produced) is wrong;
 *   - the replay is fine but a digest differs: the processing in the game was
 *     disturbed at that item (e.g. a race with another thread).
 * A recording is valid only for the build that made it (layouts, VU1 images).
 * Details: docs/GFX_RECORD.md. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gif.h"
#include "vif.h"
#include "vu1.h"
#include "gfxrec.h"
#include "vu1_core.h"

/* ---- what the runtime normally provides ----------------------------------- */
uint8_t g_vu1_data[0x4000];
uint8_t g_vu1_code[0x4000];
static uint8_t s_dummy_ram[16];
const uint8_t *dma_ram_base(void) { return s_dummy_ram; }   /* chains are not replayed, their data is */
const uint8_t *dma_spr_base(void) { return s_dummy_ram; }
int g_force_gs_debug;
static unsigned long long s_item;
void ep_log(const char *chan, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("[item %llu %s] ", s_item, chan);
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
double host_seconds(void) { return 0.0; }
void vif1_log_state(void);

static const char *kind_name(uint32_t k, uint32_t extra) {
    if (k == GFXREC_VIF1) return "VIF1";
    if (k == GFXREC_PATH3) return "PATH3";
    if (k == GFXREC_CALL) return extra == GFXREC_CALL_FLIP ? "flip" : extra == GFXREC_CALL_DISPLAY ? "display" : "call";
    return "?";
}


static void show(const char *who, const GfxRecDigest *d) {
    printf("  %-8s VU1 steps %llu, VU1 regs %016llx, VU1 mem %016llx, VIF %016llx, carried %u, FINISH %u, SIGNAL %u, prims %u\n",
           who, (unsigned long long)d->vu1_steps, (unsigned long long)d->vu1_state, (unsigned long long)d->vu1_mem,
           (unsigned long long)d->vif_state, d->vif_carried, d->finishes, d->signals, d->prims);
}

int main(int argc, char **argv) {
    int all = 0, verbose = 0, frames = 0;
    unsigned long long limit = ~0ull;
    const char *path = NULL;
    for (int k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "-a")) all = 1;
        else if (!strcmp(argv[k], "-v")) verbose = 1;
        else if (!strcmp(argv[k], "-f")) frames = 1;
        else if (!strcmp(argv[k], "-n") && k + 1 < argc) limit = strtoull(argv[++k], NULL, 10);
        else path = argv[k];
    }
    if (!path) { fprintf(stderr, "usage: gfxreplay [-a] [-v] [-f] [-n items] gfxrec.bin\n"); return 2; }
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return 1; }
    setvbuf(f, NULL, _IOFBF, 8 << 20);
    GfxRecHeader h;
    if (fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, GFXREC_MAGIC, 8) || h.version != 2) {
        fprintf(stderr, "%s: not a graphics stream recording (version 2)\n", path);
        return 1;
    }
    if (h.vu1_state_size != sizeof(Vu1State)) {
        fprintf(stderr, "%s: made by another build (VU1 state %u bytes, here %u)\n", path, h.vu1_state_size,
                (unsigned)sizeof(Vu1State));
        return 1;
    }
    int mem = h.flags & 1;
    GfxRecDigest prev;
    memset(&prev, 0, sizeof prev);
    /* as gfx_init does, with the software GS */
    gs_reset();
    gif_reset();
    vif1_reset();
    vu1_reset();
    uint8_t *buf = NULL;
    size_t cap = 0;
    unsigned long long diffs = 0, nflips = 0, items_in_frame = 0;
    GfxRecItem it;
    while (s_item < limit && fread(&it, sizeof it, 1, f) == 1) {
        uint32_t kind = it.kind_extra & 0xFF, extra = it.kind_extra >> 8, stored = gfxrec_stored(&it);
        if (stored > cap) { cap = stored * 2; buf = (uint8_t *)realloc(buf, cap); }
        if (stored && fread(buf, 1, stored, f) != stored) { printf("truncated item %llu\n", s_item); break; }
        GfxRecMark rec, nowm;
        GfxRecDigest now;
        int have = fread(&rec, sizeof rec, 1, f) == 1;
        switch (kind) {
        case GFXREC_VIF1: vif1_write((const uint32_t *)buf, it.bytes / 16); break;
        case GFXREC_PATH3: {
            uint32_t done = 0, qwc = it.bytes / 16;
            while (done < qwc) done += gif_transfer(3, (const uint32_t *)buf + done * 4, qwc - done);
            break;
        }
        case GFXREC_CALL:
            if (extra == GFXREC_CALL_FLIP) gs_frame_flip();
            else if (extra == GFXREC_CALL_DISPLAY) gs_display_request();
            break;
        default: printf("unknown item kind %u at %llu\n", kind, s_item); return 1;
        }
        gfxrec_state(&now, mem);
        gfxrec_mark(&now, &nowm);
        if (verbose)
            printf("item %llu: %s %u bytes -> FINISH %u carried %u prims %u\n", s_item,
                   kind_name(kind, extra), it.bytes, now.finishes, now.vif_carried, now.prims);
        items_in_frame++;
        if (kind == GFXREC_CALL && extra == GFXREC_CALL_FLIP) {
            nflips++;
            if (frames) printf("frame %llu (item %llu): %llu items, FINISH %u, prims %u\n", nflips, s_item,
                               items_in_frame, now.finishes, now.prims);
            items_in_frame = 0;
        }
        if (!have) { printf("recording ends inside item %llu (no digest)\n", s_item); s_item++; break; }
        if (rec.state != nowm.state || rec.finishes != nowm.finishes || rec.carried != nowm.carried) {
            diffs++;
            if (diffs <= 10) {
                printf("DIGEST DIFFERS after item %llu (%s, %u bytes), frame %llu:\n", s_item,
                       kind_name(kind, extra), it.bytes, nflips);
                printf("  game     state %016llx FINISH %u carried %u\n", (unsigned long long)rec.state, rec.finishes, rec.carried);
                printf("  replay   state %016llx FINISH %u carried %u\n", (unsigned long long)nowm.state, nowm.finishes, nowm.carried);
                show("replay", &now);
                show("previous", &prev);
            }
            if (!all) { s_item++; break; }
        }
        prev = now;
        s_item++;
    }
    printf("%llu items, %llu frames (flips), %llu digest differences\n", s_item, nflips, diffs);
    vif1_log_state();
    GfxRecDigest end;
    gfxrec_state(&end, mem);
    show("end", &end);
    return diffs ? 3 : 0;
}
