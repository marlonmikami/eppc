/* gsreplay: render a PCSX2 GS dump (decompressed .gs) with the port's GS.
 *
 *   gsreplay dump.gs out_prefix
 *
 * Loads the dump's GS state and privileged registers, feeds every GIF
 * transfer, and writes the displayed picture at each vsync as
 * out_prefix_NN.png. Decompress .gs.zst first (tools/gsdump.py).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gif.h"

#include "png.h"

static void load_priv(const uint8_t *r) {
    GsPriv *p = &g_gs_priv_regs;
#define PR(field, off) memcpy(&p->field, r + (off), 8)
    PR(pmode, 0x00); PR(smode1, 0x10); PR(smode2, 0x20); PR(srfsh, 0x30); PR(synch1, 0x40);
    PR(synch2, 0x50); PR(syncv, 0x60); PR(dispfb1, 0x70); PR(display1, 0x80); PR(dispfb2, 0x90);
    PR(display2, 0xA0); PR(extbuf, 0xB0); PR(extdata, 0xC0); PR(extwrite, 0xD0); PR(bgcolor, 0xE0);
    PR(csr, 0x1000); PR(imr, 0x1010); PR(busdir, 0x1040); PR(siglblid, 0x1080);
#undef PR
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: gsreplay dump.gs out_prefix\n"); return 1; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = (uint8_t *)malloc((size_t)n);
    if (fread(d, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "short read\n"); return 1; }
    fclose(f);
    uint32_t magic, hlen, ssize;
    memcpy(&magic, d, 4); memcpy(&hlen, d + 4, 4); memcpy(&ssize, d + 12, 4);
    if (magic != 0xFFFFFFFFu) { fprintf(stderr, "not a new-format GS dump\n"); return 1; }
    const uint8_t *p = d + 8 + hlen;
    if (!gs_load_pcsx2_state(p, ssize)) { fprintf(stderr, "unsupported GS state version\n"); return 1; }
    p += ssize;
    load_priv(p);
    p += 8192;
    gif_reset();
    g_gs_debug = getenv("GS_DEBUG") ? atoi(getenv("GS_DEBUG")) : 0;
    if (getenv("GS_PROBE")) sscanf(getenv("GS_PROBE"), "%d,%d", &g_gs_probe_x, &g_gs_probe_y);
    int frame = 0;
    unsigned transfers = 0;
    while (p < d + n) {
        uint8_t type = *p++;
        if (type == 0) {
            uint8_t path = *p;
            uint32_t size; memcpy(&size, p + 1, 4);
            const uint8_t *data = p + 5;
            uint32_t qwc = size / 16, done = 0;
            while (done < qwc) done += gif_transfer(path, data + done * 16, qwc - done);
            p += 5 + size;
            transfers++;
        } else if (type == 1) {
            p++;
            uint32_t *px; int w, h;
            if (gs_display(&px, &w, &h)) {
                char name[512];
                snprintf(name, sizeof name, "%s_%02d.png", argv[2], frame);
                write_png(name, px, w, h);
                printf("frame %d: %dx%d, %u transfers, %u prims, %u pixels -> %s\n", frame, w, h, transfers,
                       g_gs_prims, g_gs_pixels, name);
            }
            frame++;
            g_gs_prims = g_gs_pixels = 0;
            transfers = 0;
        } else if (type == 2) {
            p += 4;
        } else if (type == 3) {
            load_priv(p);
            p += 8192;
        } else {
            fprintf(stderr, "unknown packet %u\n", type);
            break;
        }
    }
    /* GS_TEX="tbp,tbw,psm,w,h" (hex tbp and psm): write that texture's raw
     * values (indices as grey, colours as is) to out_prefix_tex.png */
    const char *tex = getenv("GS_TEX");
    if (tex) {
        unsigned tbp, tbw, psm, w, h;
        if (sscanf(tex, "%x,%u,%x,%u,%u", &tbp, &tbw, &psm, &w, &h) == 5) {
            uint32_t *img = (uint32_t *)malloc((size_t)w * h * 4);
            for (unsigned y = 0; y < h; y++)
                for (unsigned x = 0; x < w; x++) {
                    uint32_t v = gs_debug_read(psm, tbp, tbw, x, y);
                    if (psm == 0x13) v = v * 0x010101u;
                    else if (psm == 0x14) v = (v * 17) * 0x010101u;
                    img[y * w + x] = v;
                }
            char name[512];
            snprintf(name, sizeof name, "%s_tex.png", argv[2]);
            write_png(name, img, (int)w, (int)h);
            printf("texture -> %s\n", name);
        }
    }
    return 0;
}
