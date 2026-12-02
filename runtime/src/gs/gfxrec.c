/* Graphics stream recorder (see gfxrec.h, docs/GFX_RECORD.md). Written by the
 * thread that processes the stream (the EE thread, or the graphics feed thread
 * with EP_ASYNC_GS), so there is one writer and items are in processing order. */
#include <stdlib.h>
#include <string.h>
#include "gfxrec.h"
#include "gs.h"
#include "vu1_core.h"

void ep_log(const char *chan, const char *fmt, ...);
uint64_t vif1_state_hash(void);
uint32_t vif1_carried(void);
extern uint8_t g_vu1_data[0x4000];
extern uint32_t g_gs_event_count[3];

int g_gfxrec_on;
static FILE *g_f;
static int g_with_mem;
static uint64_t g_items;

static uint64_t hash64(const void *p, size_t n, uint64_t h) {
    const uint8_t *b = (const uint8_t *)p;
    size_t k = 0;
    for (; k + 8 <= n; k += 8) {
        uint64_t w;
        memcpy(&w, b + k, 8);
        h = (h ^ w) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 29;
    }
    for (; k < n; k++) h = (h ^ b[k]) * 0x100000001B3ull;
    return h;
}

void gfxrec_state(GfxRecDigest *d, int with_mem) {
    /* the VU1 registers change only when VU1 runs: rehash only then */
    static uint64_t steps_seen = ~0ull, regs_hash;
    memset(d, 0, sizeof *d);
    d->vu1_steps = g_v1.t.steps;
    if (d->vu1_steps != steps_seen) {
        uint64_t h = hash64(g_v1.R.vf, sizeof g_v1.R.vf, 1);
        h = hash64(g_v1.R.vi, sizeof g_v1.R.vi, h);
        h = hash64(&g_v1.R.vacc, sizeof g_v1.R.vacc, h);
        uint32_t misc[3] = {g_v1.mac, g_v1.status, g_v1.tpc};
        regs_hash = hash64(misc, sizeof misc, h);
        steps_seen = d->vu1_steps;
    }
    d->vu1_state = regs_hash;
    d->vu1_mem = with_mem ? hash64(g_vu1_data, sizeof g_vu1_data, 2) : 0;
    d->vif_state = vif1_state_hash();
    d->vif_carried = vif1_carried();
    d->finishes = g_gs_event_count[1];
    d->signals = g_gs_event_count[0];
    d->prims = g_gs_prims;
}

void gfxrec_mark(const GfxRecDigest *d, GfxRecMark *m) {
    uint64_t parts[5] = {d->vu1_steps, d->vu1_state, d->vu1_mem, d->vif_state,
                         (uint64_t)d->signals};   /* not prims: gfx.c resets that count at vblank, outside the stream */
    m->state = hash64(parts, sizeof parts, 3);
    m->finishes = d->finishes;
    m->carried = d->vif_carried;
}

void gfxrec_close(void) {
    if (!g_f) return;
    fclose(g_f);
    g_f = NULL;
    g_gfxrec_on = 0;
    ep_log("gfxrec", "recording closed: %llu items", (unsigned long long)g_items);
}

void gfxrec_init(void) {
    const char *path = getenv("EP_GFX_RECORD");
    if (!path || !*path) return;
    g_f = fopen(path, "wb");
    if (!g_f) { ep_log("gfxrec", "cannot write %s", path); return; }
    setvbuf(g_f, NULL, _IOFBF, 8 << 20);
    g_with_mem = getenv("EP_GFX_RECORD_MEM") != NULL;
    GfxRecHeader h;
    memset(&h, 0, sizeof h);
    memcpy(h.magic, GFXREC_MAGIC, 8);
    h.version = 2;
    h.vu1_state_size = (uint32_t)sizeof(Vu1State);
    h.flags = g_with_mem ? 1 : 0;
    fwrite(&h, sizeof h, 1, g_f);
    g_gfxrec_on = 1;
    atexit(gfxrec_close);
    ep_log("gfxrec", "recording the graphics stream to %s%s", path, g_with_mem ? " (with VU1 memory hashes)" : "");
}

void gfxrec_item(uint32_t kind, const void *data, uint32_t bytes, uint32_t extra) {
    if (!g_f) return;
    GfxRecItem it = {kind | extra << 8, bytes};
    uint32_t stored = gfxrec_stored(&it);
    fwrite(&it, sizeof it, 1, g_f);
    if (stored) fwrite(data, 1, stored, g_f);
    g_items++;
}

void gfxrec_digest(void) {
    if (!g_f) return;
    GfxRecDigest d;
    GfxRecMark m;
    gfxrec_state(&d, g_with_mem);
    gfxrec_mark(&d, &m);
    fwrite(&m, sizeof m, 1, g_f);
}
