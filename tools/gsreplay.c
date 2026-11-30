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

/* ---- a minimal PNG writer (stored deflate blocks) ---- */
static uint32_t crc_table[256];
static uint32_t crc32_update(uint32_t c, const uint8_t *p, size_t n) {
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            crc_table[i] = v;
        }
    c = ~c;
    while (n--) c = crc_table[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t n) {
    uint8_t h[8];
    be32(h, n); memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    uint32_t c = crc32_update(0, (const uint8_t *)type, 4);
    c = crc32_update(c, data, n);
    uint8_t t[4]; be32(t, c);
    fwrite(t, 1, 4, f);
}
static int write_png(const char *path, const uint32_t *rgba, int w, int h) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    uint8_t ihdr[13];
    be32(ihdr, (uint32_t)w); be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;   /* 8-bit RGB */
    chunk(f, "IHDR", ihdr, 13);
    size_t raw_n = (size_t)h * (1 + (size_t)w * 3);
    uint8_t *raw = (uint8_t *)malloc(raw_n);
    size_t o = 0;
    for (int y = 0; y < h; y++) {
        raw[o++] = 0;
        for (int x = 0; x < w; x++) {
            uint32_t c = rgba[y * w + x];
            raw[o++] = (uint8_t)c; raw[o++] = (uint8_t)(c >> 8); raw[o++] = (uint8_t)(c >> 16);
        }
    }
    size_t nblocks = (raw_n + 65534) / 65535;
    size_t z_n = 2 + raw_n + nblocks * 5 + 4;
    uint8_t *z = (uint8_t *)malloc(z_n);
    size_t zo = 0;
    z[zo++] = 0x78; z[zo++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < raw_n; i++) { a = (a + raw[i]) % 65521; b = (b + a) % 65521; }
    for (size_t off = 0; off < raw_n; off += 65535) {
        size_t n = raw_n - off < 65535 ? raw_n - off : 65535;
        z[zo++] = off + n == raw_n ? 1 : 0;
        z[zo++] = (uint8_t)n; z[zo++] = (uint8_t)(n >> 8);
        z[zo++] = (uint8_t)~n; z[zo++] = (uint8_t)(~n >> 8);
        memcpy(z + zo, raw + off, n); zo += n;
    }
    be32(z + zo, (b << 16) | a); zo += 4;
    chunk(f, "IDAT", z, (uint32_t)zo);
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw); free(z);
    return 1;
}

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
