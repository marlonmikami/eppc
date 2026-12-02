/* Graphics stream recorder: everything the VIF1/GIF/GS side receives, item by
 * item, with a digest of its state after each one. tools/gfxreplay.c replays a
 * recording offline (single-threaded, deterministic) through the same code and
 * compares the digests: a bug that reproduces there comes from the input (what
 * the EE produced); one that does not, from how it was processed (e.g. a race
 * with another thread), and the first differing digest says where.
 * Details: docs/GFX_RECORD.md.
 *
 *   EP_GFX_RECORD=<file>         record from boot to exit
 *   EP_GFX_RECORD_MEM=1          also hash VU1 data memory in each digest (slower)
 */
#ifndef GFXREC_H
#define GFXREC_H

#include <stdint.h>
#include <stdio.h>

enum { GFXREC_VIF1 = 1, GFXREC_PATH3 = 3, GFXREC_CALL = 9 };
enum { GFXREC_CALL_OTHER = 0, GFXREC_CALL_FLIP = 1, GFXREC_CALL_DISPLAY = 2 };

#define GFXREC_MAGIC "EPGFXRC1"
#define GFXREC_PEEK 16      /* bytes past an item's end that the VIF unpacker may read */

typedef struct {
    char magic[8];
    uint32_t version, vu1_state_size, flags, reserved;  /* version 2; flags: 1 = VU1 memory hashed */
} GfxRecHeader;

/* on disk, per item: GfxRecItem, its bytes (VIF1: + GFXREC_PEEK), a GfxRecMark */
typedef struct {
    uint32_t kind_extra;                    /* kind | extra << 8 (extra: the call id) */
    uint32_t bytes;
} GfxRecItem;

typedef struct {                            /* the digest as stored (compact) */
    uint64_t state;                         /* hash of the full digest except the counts below */
    uint32_t finishes, carried;
} GfxRecMark;

typedef struct {                            /* the digest in full (computed, shown) */
    uint64_t vu1_steps, vu1_state, vu1_mem, vif_state;
    uint32_t vif_carried, finishes, signals, prims;
} GfxRecDigest;
void gfxrec_mark(const GfxRecDigest *d, GfxRecMark *m);
static inline uint32_t gfxrec_stored(const GfxRecItem *it) {
    uint32_t kind = it->kind_extra & 0xFF;
    return kind == GFXREC_VIF1 ? it->bytes + GFXREC_PEEK : kind == GFXREC_CALL ? 0 : it->bytes;
}

extern int g_gfxrec_on;
void gfxrec_init(void);                     /* reads EP_GFX_RECORD */
void gfxrec_item(uint32_t kind, const void *data, uint32_t bytes, uint32_t extra);
void gfxrec_digest(void);                   /* after the item is processed */
void gfxrec_state(GfxRecDigest *d, int with_mem);   /* the digest of the current state */
void gfxrec_close(void);

#endif
