/* The Graphics Synthesizer: registers, 4 MB of local memory, transfers and a
 * software rasterizer. Fed by gif.c (PATH1/2/3) and read by the presenter. */
#ifndef EP_GS_H
#define EP_GS_H

#include <stdint.h>

#define GS_VRAM_WORDS (1u << 20)        /* 4 MB */
extern uint32_t g_gs_vram[GS_VRAM_WORDS];

/* pixel storage modes */
enum {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

/* GS registers written through the GIF (A+D numbering) */
enum {
    GS_PRIM = 0x00, GS_RGBAQ = 0x01, GS_ST = 0x02, GS_UV = 0x03, GS_XYZF2 = 0x04, GS_XYZ2 = 0x05,
    GS_TEX0_1 = 0x06, GS_TEX0_2 = 0x07, GS_CLAMP_1 = 0x08, GS_CLAMP_2 = 0x09, GS_FOG = 0x0A,
    GS_XYZF3 = 0x0C, GS_XYZ3 = 0x0D, GS_TEX1_1 = 0x14, GS_TEX1_2 = 0x15, GS_TEX2_1 = 0x16,
    GS_TEX2_2 = 0x17, GS_XYOFFSET_1 = 0x18, GS_XYOFFSET_2 = 0x19, GS_PRMODECONT = 0x1A,
    GS_PRMODE = 0x1B, GS_TEXCLUT = 0x1C, GS_SCANMSK = 0x22, GS_MIPTBP1_1 = 0x34,
    GS_MIPTBP1_2 = 0x35, GS_MIPTBP2_1 = 0x36, GS_MIPTBP2_2 = 0x37, GS_TEXA = 0x3B,
    GS_FOGCOL = 0x3D, GS_TEXFLUSH = 0x3F, GS_SCISSOR_1 = 0x40, GS_SCISSOR_2 = 0x41,
    GS_ALPHA_1 = 0x42, GS_ALPHA_2 = 0x43, GS_DIMX = 0x44, GS_DTHE = 0x45, GS_COLCLAMP = 0x46,
    GS_TEST_1 = 0x47, GS_TEST_2 = 0x48, GS_PABE = 0x49, GS_FBA_1 = 0x4A, GS_FBA_2 = 0x4B,
    GS_FRAME_1 = 0x4C, GS_FRAME_2 = 0x4D, GS_ZBUF_1 = 0x4E, GS_ZBUF_2 = 0x4F,
    GS_BITBLTBUF = 0x50, GS_TRXPOS = 0x51, GS_TRXREG = 0x52, GS_TRXDIR = 0x53, GS_HWREG = 0x54,
    GS_SIGNAL = 0x60, GS_FINISH = 0x61, GS_LABEL = 0x62,
};

/* privileged registers (0x12000000 + offset) */
typedef struct GsPriv {
    uint64_t pmode, smode1, smode2, srfsh, synch1, synch2, syncv;
    uint64_t dispfb1, display1, dispfb2, display2, extbuf, extdata, extwrite, bgcolor;
    uint64_t csr, imr, busdir, siglblid;
} GsPriv;
extern GsPriv g_gs_priv_regs;

void gs_reset(void);
/* waits until every queued primitive is drawn (VRAM is then current) */
void gs_flush(void);
/* GIF IMAGE data for the transfer in progress (whole quadwords) */
uint32_t gs_image(const uint32_t *q, uint32_t qwc);
void gs_write(int reg, uint64_t value);          /* a GS register write */
void gs_write_packed_rgbaq(uint32_t r, uint32_t g, uint32_t b, uint32_t a);
void gs_set_q(float q);
void gs_hwreg(uint64_t data);                    /* IMAGE / HWREG transfer data */
uint64_t gs_reg(int reg);                        /* current register value (debug) */

/* the displayed picture, in RGBA8 (0xAABBGGRR), at its own resolution;
 * returns 0 when no circuit is enabled */
int gs_display(uint32_t **pixels, int *width, int *height);
/* asynchronous display: queue a capture of the displayed buffer at this
 * point of the stream; lock/unlock give the newest captured picture */
void gs_display_request(void);
/* the game switched its display buffer (a frame is complete) */
void gs_frame_flip(void);
void gs_set_frame_skip(int on);   /* [Video] frame_skip */
/* renderer: 0 software, 1 GPU (gs_gpu_init first), 2 both, comparing frames */
extern int g_gs_backend;
void gs_set_backend(int backend);
int gs_display_lock(uint32_t **pixels, int *width, int *height);
void gs_display_unlock(void);

/* restore a PCSX2 GS dump's state block (version 9) */
int gs_load_pcsx2_state(const uint8_t *data, uint32_t size);
#include <stdio.h>
uint32_t gs_save_pcsx2_state(FILE *f);   /* the mirror image (GS dump writer); gs_flush first */

/* events the GS raises (SIGNAL/FINISH/LABEL), for the CSR and interrupts */
extern void (*gs_event_hook)(int event);        /* 0 SIGNAL, 1 FINISH, 2 LABEL */

/* statistics for the current frame */
extern uint32_t g_gs_prims, g_gs_pixels;
extern int g_gs_debug;
/* 1: skip the game's anti-flicker pass ([Video] flicker_filter = false; gs.c
 * is_deflicker_pass): a sharper picture */
extern volatile int g_gs_no_deflicker;
extern int g_gs_probe_x, g_gs_probe_y;   /* trace one pixel through the pipeline */
uint32_t gs_debug_read(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y);     /* print every primitive to stderr */

#endif
