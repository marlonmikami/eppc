/* A PCSX2 texture replacement pack (pack_hi.h, docs/HIGH_RESOLUTION.md 4.12).
 *
 * The files are named <texture>-<palette>[-r<region>]-<format>.png: XXH3-64 of the texture's
 * palette indices, XXH3-64 of its colours, and TEX0's format and size. PCSX2 makes the first
 * from GS memory when a primitive uses the texture, so this does too: the same bytes in the same
 * order (a whole texture: its memory blocks, row by row; a part given by CLAMP, or one smaller
 * than a block: the indices, a byte each). GS memory is on the graphics card here, so what the
 * game uploads is kept in g_mem as well; what is drawn is not known and matches nothing.
 *
 * The hash is written from its specification (github.com/Cyan4973/xxHash, doc/xxhash_spec.md). */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gs.h"
#include "gs_internal.h"
#include "pack_hi.h"
#include "prompt_hi.h"

#define NBLK (GS_VRAM_WORDS / 64)
#define THREADS 4
#define MAX_SIDE 8192

int g_pack_hi_on;
volatile int g_pack_hi_show = 1;

/* ---- XXH3, 64 bits, no seed ------------------------------------------------------------- */
#define P32_1 0x9E3779B1u
#define P32_2 0x85EBCA77u
#define P32_3 0xC2B2AE3Du
#define P64_1 0x9E3779B185EBCA87ull
#define P64_2 0xC2B2AE3D27D4EB4Full
#define P64_3 0x165667B19E3779F9ull
#define P64_4 0x85EBCA77C2B2AE63ull
#define P64_5 0x27D4EB2F165667C5ull
static const uint8_t k_secret[192] = {
    0xb8, 0xfe, 0x6c, 0x39, 0x23, 0xa4, 0x4b, 0xbe, 0x7c, 0x01, 0x81, 0x2c, 0xf7, 0x21, 0xad, 0x1c,
    0xde, 0xd4, 0x6d, 0xe9, 0x83, 0x90, 0x97, 0xdb, 0x72, 0x40, 0xa4, 0xa4, 0xb7, 0xb3, 0x67, 0x1f,
    0xcb, 0x79, 0xe6, 0x4e, 0xcc, 0xc0, 0xe5, 0x78, 0x82, 0x5a, 0xd0, 0x7d, 0xcc, 0xff, 0x72, 0x21,
    0xb8, 0x08, 0x46, 0x74, 0xf7, 0x43, 0x24, 0x8e, 0xe0, 0x35, 0x90, 0xe6, 0x81, 0x3a, 0x26, 0x4c,
    0x3c, 0x28, 0x52, 0xbb, 0x91, 0xc3, 0x00, 0xcb, 0x88, 0xd0, 0x65, 0x8b, 0x1b, 0x53, 0x2e, 0xa3,
    0x71, 0x64, 0x48, 0x97, 0xa2, 0x0d, 0xf9, 0x4e, 0x38, 0x19, 0xef, 0x46, 0xa9, 0xde, 0xac, 0xd8,
    0xa8, 0xfa, 0x76, 0x3f, 0xe3, 0x9c, 0x34, 0x3f, 0xf9, 0xdc, 0xbb, 0xc7, 0xc7, 0x0b, 0x4f, 0x1d,
    0x8a, 0x51, 0xe0, 0x4b, 0xcd, 0xb4, 0x59, 0x31, 0xc8, 0x9f, 0x7e, 0xc9, 0xd9, 0x78, 0x73, 0x64,
    0xea, 0xc5, 0xac, 0x83, 0x34, 0xd3, 0xeb, 0xc3, 0xc5, 0x81, 0xa0, 0xff, 0xfa, 0x13, 0x63, 0xeb,
    0x17, 0x0d, 0xdd, 0x51, 0xb7, 0xf0, 0xda, 0x49, 0xd3, 0x16, 0x55, 0x26, 0x29, 0xd4, 0x68, 0x9e,
    0x2b, 0x16, 0xbe, 0x58, 0x7d, 0x47, 0xa1, 0xfc, 0x8f, 0xf8, 0xb8, 0xd1, 0x7a, 0xd0, 0x31, 0xce,
    0x45, 0xcb, 0x3a, 0x8f, 0x95, 0x16, 0x04, 0x28, 0xaf, 0xd7, 0xfb, 0xca, 0xbb, 0x4b, 0x40, 0x7e,
};

static inline uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint64_t fold(uint64_t a, uint64_t b) {
    unsigned __int128 m = (unsigned __int128)a * b;
    return (uint64_t)m ^ (uint64_t)(m >> 64);
}
static inline uint64_t mix16(const uint8_t *p, const uint8_t *s) {
    return fold(rd64(p) ^ rd64(s), rd64(p + 8) ^ rd64(s + 8));
}
static inline uint64_t avalanche(uint64_t h) {
    h ^= h >> 37;
    h *= 0x165667919E3779F9ull;
    return h ^ (h >> 32);
}
/* plain C: the compiler makes SIMD of it at the level the build is for (EP_CPU_LEVEL) */
static inline void stripe(uint64_t acc[8], const uint8_t *p, const uint8_t *s) {
    uint64_t d[8], x[8];
    memcpy(d, p, 64);
    memcpy(x, s, 64);
    for (int k = 0; k < 8; k++) x[k] ^= d[k];
    for (int k = 0; k < 8; k++) acc[k] += (x[k] & 0xFFFFFFFFu) * (x[k] >> 32) + d[k ^ 1];
}

/* 17-128 bytes and over 240 (what textures and palettes have); 0 for other lengths */
static uint64_t xxh3(const uint8_t *p, size_t n) {
    const uint8_t *s = k_secret;
    if (n >= 17 && n <= 128) {
        uint64_t h = n * P64_1;
        if (n > 32) {
            if (n > 64) {
                if (n > 96) h += mix16(p + 48, s + 96) + mix16(p + n - 64, s + 112);
                h += mix16(p + 32, s + 64) + mix16(p + n - 48, s + 80);
            }
            h += mix16(p + 16, s + 32) + mix16(p + n - 32, s + 48);
        }
        return avalanche(h + mix16(p, s) + mix16(p + n - 16, s + 16));
    }
    if (n <= 240) return 0;
    uint64_t acc[8] = {P32_3, P64_1, P64_2, P64_3, P64_4, P32_2, P64_5, P32_1};
    size_t blocks = (n - 1) / 1024;
    for (size_t b = 0; b < blocks; b++, p += 1024) {
        for (int i = 0; i < 16; i++) stripe(acc, p + 64 * i, s + 8 * i);
        for (int k = 0; k < 8; k++) acc[k] = (acc[k] ^ acc[k] >> 47 ^ rd64(s + 128 + 8 * k)) * P32_1;
    }
    size_t left = n - 1024 * blocks;
    for (size_t i = 0; i < (left - 1) / 64; i++) stripe(acc, p + 64 * i, s + 8 * i);
    stripe(acc, p + left - 64, s + 121);
    uint64_t h = n * P64_1;
    for (int i = 0; i < 4; i++) h += fold(acc[2 * i] ^ rd64(s + 11 + 16 * i), acc[2 * i + 1] ^ rd64(s + 19 + 16 * i));
    return avalanche(h);
}

/* ---- the pack --------------------------------------------------------------------------- */
enum { P_IDLE, P_ASKED, P_READY, P_BAD };
typedef struct {
    uint64_t tex, pal;
    uint32_t form, rw, rh;                   /* TEX0's PSM | TW << 6 | TH << 10; the region's size (0: none) */
    char *file;
    volatile LONG state;
    ID3D11ShaderResourceView *srv;
    uint32_t pw, bytes, seen;                /* seen: the vblank it was last drawn in */
} Pic;

static Pic *g_pic;
static uint32_t g_npic, g_cpic;
static uint32_t *g_slot, g_mask;             /* by tex: g_pic index + 1, open addressing */
static uint64_t *g_texset;                   /* the textures alone: most that miss are found here */

static SRWLOCK g_qlock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_qcv = CONDITION_VARIABLE_INIT;
static uint32_t *g_queue, g_qn;
static int g_started;
static ID3D11Device *g_dev;
static volatile LONG64 g_bytes;
static uint32_t g_vblank;
static uint64_t g_budget = 1536ull << 20;
static struct { uint32_t read, bad, dropped; } g_n;

static void add_name(const char *dir, const char *name) {
    unsigned long long tex, pal, reg = 0;
    unsigned form, rw = 0, rh = 0;
    char end[8];
    if (sscanf(name, "%llx-%llx-r%ux%u-%8x%7s", &tex, &pal, &rw, &rh, &form, end) == 6 && !_stricmp(end, ".png")) {
    } else if (sscanf(name, "%llx-%llx-r%llx-%8x%7s", &tex, &pal, &reg, &form, end) == 5 && !_stricmp(end, ".png")) {
        rw = (uint32_t)((reg >> 16) & 0xFFFF) - (uint32_t)(reg & 0xFFFF);    /* an older name: where it is */
        rh = (uint32_t)((reg >> 48) & 0xFFFF) - (uint32_t)((reg >> 32) & 0xFFFF);
    } else if (sscanf(name, "%llx-%llx-%8x%7s", &tex, &pal, &form, end) == 4 && !_stricmp(end, ".png")) {
        rw = rh = 0;
    } else return;
    uint32_t psm = form & 63;
    if ((psm != PSMT8 && psm != PSMT4) || rw > 2048 || rh > 2048) return;
    if (g_npic == g_cpic) {
        uint32_t c = g_cpic ? g_cpic * 2 : 4096;
        Pic *q = (Pic *)realloc(g_pic, c * sizeof *q);
        if (!q) return;
        g_pic = q; g_cpic = c;
    }
    size_t n = strlen(dir) + strlen(name) + 2;
    Pic *p = &g_pic[g_npic];
    memset(p, 0, sizeof *p);
    if (!(p->file = (char *)malloc(n))) return;
    snprintf(p->file, n, "%s\\%s", dir, name);
    p->tex = tex; p->pal = pal; p->form = form & 0x3FFF; p->rw = rw; p->rh = rh;
    g_npic++;
}

static void add_dir(const char *dir, int depth) {
    char path[MAX_PATH];
    if (depth > 8 || snprintf(path, sizeof path, "%s\\*", dir) >= MAX_PATH) return;
    WIN32_FIND_DATAA f;
    HANDLE h = FindFirstFileA(path, &f);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (f.cFileName[0] == '.') continue;
        if (!(f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) add_name(dir, f.cFileName);
        else if (snprintf(path, sizeof path, "%s\\%s", dir, f.cFileName) < MAX_PATH) add_dir(path, depth + 1);
    } while (FindNextFileA(h, &f));
    FindClose(h);
}

int pack_hi_load(const char *dir) {
    if (g_pack_hi_on) return (int)g_npic;
    add_dir(dir, 0);
    if (!g_npic) return 0;
    g_mask = 1;
    while (g_mask < g_npic * 2) g_mask *= 2;
    g_slot = (uint32_t *)calloc(g_mask, 4);
    g_texset = (uint64_t *)calloc(g_mask, 8);
    g_queue = (uint32_t *)malloc(g_npic * 4);
    if (!g_slot || !g_texset || !g_queue) return 0;
    g_mask--;
    for (uint32_t i = 0; i < g_npic; i++) {
        uint32_t k = (uint32_t)g_pic[i].tex & g_mask;
        while (g_slot[k]) k = (k + 1) & g_mask;
        g_slot[k] = i + 1;
        for (k = (uint32_t)g_pic[i].tex & g_mask; g_texset[k] && g_texset[k] != g_pic[i].tex;) k = (k + 1) & g_mask;
        g_texset[k] = g_pic[i].tex;
    }
    const char *mb = getenv("EP_PACK_MB");
    if (mb && atoi(mb) > 0) g_budget = (uint64_t)atoi(mb) << 20;
    g_pack_hi_on = 1;
    return (int)g_npic;
}

static int in_pack(uint64_t tex) {
    for (uint32_t k = (uint32_t)tex & g_mask; g_texset[k]; k = (k + 1) & g_mask)
        if (g_texset[k] == tex) return 1;
    return 0;
}

static Pic *lookup(uint64_t tex, uint64_t pal, uint32_t form, uint32_t rw, uint32_t rh) {
    for (uint32_t k = (uint32_t)tex & g_mask; g_slot[k]; k = (k + 1) & g_mask) {
        Pic *p = &g_pic[g_slot[k] - 1];
        if (p->tex == tex && p->pal == pal && p->form == form && p->rw == rw && p->rh == rh) return p;
    }
    return NULL;
}

/* A sheet with the Xbox, PlayStation or Nintendo prompts pasted in has a few other colours than
 * the disc's (tools/prompt_paste.py), so another name: the pack's picture all the same, when it
 * has the texture in one palette only. The prompts themselves come from prompt_hi.c */
static Pic *lookup_pasted(uint64_t tex, uint32_t form, uint32_t rw, uint32_t rh) {
    Pic *one = NULL;
    for (uint32_t k = (uint32_t)tex & g_mask; g_slot[k]; k = (k + 1) & g_mask) {
        Pic *p = &g_pic[g_slot[k] - 1];
        if (p->tex != tex || p->form != form || p->rw != rw || p->rh != rh) continue;
        if (one && one->pal != p->pal) return NULL;
        one = p;
    }
    return one;
}

/* ---- reading a picture (its own threads) ---------------------------------------------------- */
/* The colours are used as the GS's: alpha 128 is opaque, not premultiplied, as the pack has them.
 * The smaller levels weigh the colours by alpha, so what is transparent does not bleed in */
static void half(const uint8_t *s, int w, int h, uint8_t *d, int dw, int dh) {
    for (int y = 0; y < dh; y++) {
        const uint8_t *a = s + (size_t)(2 * y < h ? 2 * y : h - 1) * (size_t)w * 4;
        const uint8_t *b = s + (size_t)(2 * y + 1 < h ? 2 * y + 1 : h - 1) * (size_t)w * 4;
        for (int x = 0; x < dw; x++, d += 4) {
            int x0 = (2 * x < w ? 2 * x : w - 1) * 4, x1 = (2 * x + 1 < w ? 2 * x + 1 : w - 1) * 4;
            const uint8_t *q[4] = {a + x0, a + x1, b + x0, b + x1};
            uint32_t al = (uint32_t)q[0][3] + q[1][3] + q[2][3] + q[3][3];
            for (int c = 0; c < 3; c++) {
                if (al) d[c] = (uint8_t)(((uint32_t)q[0][c] * q[0][3] + (uint32_t)q[1][c] * q[1][3] +
                                          (uint32_t)q[2][c] * q[2][3] + (uint32_t)q[3][c] * q[3][3] + al / 2) / al);
                else d[c] = (uint8_t)(((uint32_t)q[0][c] + q[1][c] + q[2][c] + q[3][c] + 2) / 4);
            }
            d[3] = (uint8_t)((al + 2) / 4);
        }
    }
}

static int read_pic(Pic *p, IWICImagingFactory *f) {
    wchar_t wpath[MAX_PATH];
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICFormatConverter *cv = NULL;
    UINT w = 0, h = 0;
    uint8_t *px = NULL;
    int ok = 0;
    if (!f || !MultiByteToWideChar(CP_ACP, 0, p->file, -1, wpath, MAX_PATH)) return 0;
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, wpath, NULL, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr)) &&
        SUCCEEDED(IWICBitmapFrameDecode_GetSize(fr, &w, &h)) && w && h && w <= MAX_SIDE && h <= MAX_SIDE &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &cv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppRGBA,
                                                 WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
        (px = (uint8_t *)malloc((size_t)w * h * 4 * 3 / 2 + 1024)) != NULL &&
        SUCCEEDED(IWICFormatConverter_CopyPixels(cv, NULL, w * 4, w * h * 4, px))) {
        D3D11_SUBRESOURCE_DATA sd[16];
        UINT n = 0, lw = w, lh = h;
        size_t at = 0;
        for (;;) {
            sd[n].pSysMem = px + at; sd[n].SysMemPitch = lw * 4; sd[n].SysMemSlicePitch = 0;
            n++;
            if ((lw == 1 && lh == 1) || n == 16) break;
            UINT nw = lw > 1 ? lw / 2 : 1, nh = lh > 1 ? lh / 2 : 1;
            size_t next = at + (size_t)lw * lh * 4;
            if (next + (size_t)nw * nh * 4 > (size_t)w * h * 4 * 3 / 2 + 1024) break;   /* a very thin one */
            half(px + at, (int)lw, (int)lh, px + next, (int)nw, (int)nh);
            at = next; lw = nw; lh = nh;
        }
        D3D11_TEXTURE2D_DESC d = {0};
        d.Width = w; d.Height = h; d.MipLevels = n; d.ArraySize = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd = {0};
        vd.Format = d.Format; vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; vd.Texture2D.MipLevels = n;
        ID3D11Texture2D *t = NULL;
        /* the device may be used from any thread (the context is not touched) */
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(g_dev, &d, sd, &t))) {
            ok = SUCCEEDED(ID3D11Device_CreateShaderResourceView(g_dev, (ID3D11Resource *)t, &vd, &p->srv));
            ID3D11Texture2D_Release(t);             /* the view keeps it */
        }
        p->pw = w;
        p->bytes = (uint32_t)(at + (size_t)lw * lh * 4);
    }
    free(px);
    if (cv) IWICFormatConverter_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    return ok;
}

static DWORD WINAPI reader(LPVOID arg) {
    (void)arg;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *f = NULL;
    CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f);
    for (;;) {
        AcquireSRWLockExclusive(&g_qlock);
        while (!g_qn) SleepConditionVariableSRW(&g_qcv, &g_qlock, INFINITE, 0);
        uint32_t i = g_queue[--g_qn];               /* the newest first: what is on the screen now */
        ReleaseSRWLockExclusive(&g_qlock);
        Pic *p = &g_pic[i];
        int ok = read_pic(p, f);
        if (ok) InterlockedExchangeAdd64(&g_bytes, p->bytes);
        else gs_logf("pack] %s cannot be read: the game's own is drawn", p->file);
        InterlockedExchange(&p->state, ok ? P_READY : P_BAD);
    }
    (void)co;
    return 0;
}

static void ask(Pic *p, ID3D11Device *dev) {
    if (!g_started) {
        g_started = 1;
        g_dev = dev;
        for (int i = 0; i < THREADS; i++) {
            HANDLE t = CreateThread(NULL, 0, reader, NULL, 0, NULL);
            if (t) { SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t); }
        }
    }
    p->state = P_ASKED;
    g_n.read++;
    AcquireSRWLockExclusive(&g_qlock);
    g_queue[g_qn++] = (uint32_t)(p - g_pic);        /* each picture at most once */
    ReleaseSRWLockExclusive(&g_qlock);
    WakeConditionVariable(&g_qcv);
}

/* ---- GS memory ------------------------------------------------------------------------------ */
static uint32_t g_mem[GS_VRAM_WORDS];
static uint32_t g_gen = 1, g_bgen[NBLK];            /* when a block last changed */
static uint8_t g_gone[NBLK];                        /* drawn to since: what it holds is not in g_mem */
static uint64_t g_tpage[8];                         /* pages (32 blocks) a palette texture or CLUT was read from */
static uint16_t g_clut[512];
static uint8_t g_clut_bad[16];                      /* per 16 entries: from memory that was drawn to */
static uint32_t g_clut_gen = 1;

static void changed(uint32_t lo, uint32_t hi, uint8_t gone) {
    if (hi > NBLK) hi = NBLK;
    if (lo >= hi) return;
    g_gen++;
    for (uint32_t b = lo; b < hi; b++) { g_bgen[b] = g_gen; g_gone[b] = gone; }
}

/* GS memory is followed only while the pack can be drawn (scale 2 and up): at native it cost the
 * GS thread a third more in battle effects, 30 fps after an overkill (owner, 2026-12-23). When the
 * scale goes up, all of it counts as unknown until the game uploads it again (in battle: every
 * frame), so no picture is chosen from memory that was not followed */
int gs_hw_scale(void);
static int following(void) {
    static int was;
    int now = gs_hw_scale() > 1;
    if (now != was) {
        was = now;
        if (now) {
            changed(0, NBLK, 1);
            memset(g_clut_bad, 1, sizeof g_clut_bad);
            g_clut_gen++;
        }
    }
    return now;
}

static void put(const GsSurf *s, uint32_t x, uint32_t y, uint32_t v) {
    uint32_t a = gs_surf_addr(s, x, y), *m = g_mem;
    switch (s->psm) {
    case PSMCT32: case PSMZ32: m[a] = v; break;
    case PSMCT24: case PSMZ24: m[a] = (m[a] & 0xFF000000u) | (v & 0x00FFFFFFu); break;
    case PSMT8H: m[a] = (m[a] & 0x00FFFFFFu) | (v << 24); break;
    case PSMT4HL: m[a] = (m[a] & 0xF0FFFFFFu) | ((v & 15) << 24); break;
    case PSMT4HH: m[a] = (m[a] & 0x0FFFFFFFu) | ((v & 15) << 28); break;
    case PSMT8: ((uint8_t *)m)[a] = (uint8_t)v; break;
    case PSMT4: {
        uint8_t *p = &((uint8_t *)m)[a >> 1];
        *p = (a & 1) ? (uint8_t)((*p & 0x0F) | ((v & 15) << 4)) : (uint8_t)((*p & 0xF0) | (v & 15));
        break;
    }
    default: ((uint16_t *)m)[a] = (uint16_t)v; break;
    }
}

/* whole blocks of an 8-bit texture (nearly all the game uploads: 650,000 texels a frame in a
 * battle), 16 x 16 texels at a time */
static void put_blocks8(const GsSurf *s, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint32_t *px) {
    static uint8_t from[256];                       /* where in the block's texels each byte comes from */
    if (!from[255])                                 /* (the last byte is not texel 0) */
        for (int i = 0; i < 256; i++) from[g_gs_col8[i >> 4][i & 15]] = (uint8_t)i;
    for (uint32_t j = 0; j < h; j += 16)
        for (uint32_t i = 0; i < w; i += 16) {
            uint8_t t[256], *d = (uint8_t *)g_mem + (gs_surf_addr(s, x + i, y + j) & ~255u);
            for (uint32_t r = 0; r < 16; r++) {
                const uint32_t *q = px + (size_t)(j + r) * w + i;
                for (int c = 0; c < 16; c++) t[16 * r + c] = (uint8_t)q[c];
            }
            for (int k = 0; k < 256; k++) d[k] = t[from[k]];
        }
}

void pack_hi_upload(uint32_t psm, uint32_t bp, uint32_t bw, uint32_t x, uint32_t y, uint32_t w, uint32_t n,
                    const uint32_t *px) {
    if (!g_pack_hi_on || !w || !n || !following()) return;
    GsSurf s;
    gs_surf_init(&s, psm, bp, bw);
    if (psm == PSMT8 && !((x | y | w) & 15) && n % (w * 16) == 0) put_blocks8(&s, x, y, w, n / w, px);
    else for (uint32_t i = 0, r = 0; i < n; r++)
        for (uint32_t c = 0; c < w && i < n; c++, i++) put(&s, x + c, y + r, px[i]);
    uint32_t lo, hi;
    gs_buf_range(bp, bw, psm, x + w, y + (n + w - 1) / w, &lo, &hi);
    changed(lo, hi, 0);
}

void pack_hi_copy(uint32_t spsm, uint32_t sbp, uint32_t sbw, uint32_t sx, uint32_t sy, uint32_t dpsm, uint32_t dbp,
                  uint32_t dbw, uint32_t dx, uint32_t dy, uint32_t w, uint32_t h) {
    if (!g_pack_hi_on || !w || !h || !following()) return;
    uint32_t lo, hi, a, b;
    gs_buf_range(sbp, sbw, spsm, sx + w, sy + h, &a, &b);
    gs_buf_range(dbp, dbw, dpsm, dx + w, dy + h, &lo, &hi);
    uint8_t gone = 0;
    for (uint32_t i = a; i < b && i < NBLK; i++) gone |= g_gone[i];
    if (!gone) {
        GsSurf src, dst;
        gs_surf_init(&src, spsm, sbp, sbw);
        src.mem = g_mem;
        gs_surf_init(&dst, dpsm, dbp, dbw);
        for (uint32_t j = 0; j < h; j++)
            for (uint32_t i = 0; i < w; i++) put(&dst, dx + i, dy + j, gs_surf_read(&src, sx + i, sy + j));
    }
    changed(lo, hi, gone);
}

void pack_hi_drawn(uint32_t lo, uint32_t hi) {
    if (!g_pack_hi_on || !following()) return;
    if (hi > NBLK) hi = NBLK;
    if (lo >= hi) return;
    for (uint32_t p = lo >> 5; p <= (hi - 1) >> 5; p++)
        if (g_tpage[p >> 6] >> (p & 63) & 1) {
            uint32_t a = p * 32 > lo ? p * 32 : lo, b = p * 32 + 32 < hi ? p * 32 + 32 : hi, i = a;
            while (i < b && g_gone[i]) i++;
            if (i < b) changed(a, b, 1);
        }
}

/* memory about to be read: a later draw over it must mark it. The frame and depth buffers are
 * never marked by draws before that, so what was drawn there looks like the last upload: no
 * texture of the pack is in there */
static int use_range(uint32_t lo, uint32_t hi) {
    if (hi > NBLK) return 0;
    for (uint32_t p = lo >> 5; lo < hi && p <= (hi - 1) >> 5; p++) g_tpage[p >> 6] |= 1ull << (p & 63);
    for (uint32_t b = lo; b < hi; b++) if (g_gone[b]) return 0;
    return 1;
}

/* gs.c clut_do, from g_mem */
void pack_hi_clut(int t8, uint32_t cbp, uint32_t cpsm_full, uint32_t csm, uint32_t csa, uint32_t n, uint32_t cbw,
                  uint32_t cou, uint32_t cov) {
    if (!g_pack_hi_on || !following()) return;
    uint32_t lo, hi;
    GsSurf s;
    gs_surf_init(&s, cpsm_full, cbp, csm == 0 ? 1 : cbw);
    s.mem = g_mem;
    if (csm == 0) gs_buf_range(cbp, 1, cpsm_full, t8 ? 16 : 8, t8 ? 16 : 2, &lo, &hi);
    else gs_buf_range(cbp, cbw, cpsm_full, cou + n, cov + 1, &lo, &hi);
    uint8_t bad = !use_range(lo, hi);
    for (uint32_t i = 0; i < n; i++) {
        if (csm) { g_clut[i & 511] = (uint16_t)gs_surf_read(&s, cou + i, cov); continue; }
        uint32_t p = t8 ? (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1) : 0;
        uint32_t c = t8 ? gs_surf_read(&s, p & 15, p >> 4) : gs_surf_read(&s, i & 7, i >> 3);
        if (cpsm_full == PSMCT32) {
            uint32_t k = (t8 ? i : (csa & 15) * 16 + i) & 255;
            g_clut[k] = (uint16_t)c;
            g_clut[256 + k] = (uint16_t)(c >> 16);
        } else g_clut[(t8 ? i : csa * 16 + i) & 511] = (uint16_t)c;
    }
    if (t8 || csm) memset(g_clut_bad, bad, sizeof g_clut_bad);
    else g_clut_bad[csa & 15] = bad;
    g_clut_gen++;
}

void pack_hi_vram_loaded(void) {
    memcpy(g_mem, g_gs_vram, sizeof g_mem);
    changed(0, NBLK, 0);
    memset(g_clut_bad, 1, sizeof g_clut_bad);       /* the CLUT buffer is not known */
    g_clut_gen++;
}

/* ---- finding the picture ---------------------------------------------------------------------- */
static uint32_t g_pal[256];                          /* the colours pal_hash last saw */
static uint64_t pal_hash(const Setup *S, int t4) {
    static uint64_t h;
    static uint32_t c_gen, c_cpsm, c_csa;
    static int c_t4 = -1;
    static uint64_t c_texa;
    if (c_gen == g_clut_gen && c_cpsm == S->cpsm && c_csa == S->csa && c_t4 == t4 && c_texa == S->texa) return h;
    c_gen = g_clut_gen; c_cpsm = S->cpsm; c_csa = S->csa; c_t4 = t4; c_texa = S->texa;
    uint32_t *pal = g_pal, n = t4 ? 16 : 256;
    if (t4 ? g_clut_bad[S->csa & 15] : g_clut_bad[0]) return h = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (S->cpsm == 0) {
            uint32_t k = t4 ? ((S->csa & 15) * 16 + i) & 255 : i;
            pal[i] = g_clut[k] | (uint32_t)g_clut[256 + k] << 16;
        } else {
            uint32_t c = g_clut[t4 ? (S->csa * 16 + i) & 511 : i];
            uint32_t a = c & 0x8000 ? BITS(S->texa, 32, 8) : BITS(S->texa, 15, 1) && !(c & 0x7FFF) ? 0 : BITS(S->texa, 0, 8);
            pal[i] = (c & 31) << 3 | (c >> 5 & 31) << 11 | (c >> 10 & 31) << 19 | a << 24;
        }
    }
    return h = xxh3((const uint8_t *)pal, n * 4);
}

typedef struct { uint32_t tbp, tbw, psm, x0, y0, w, h, whole; } Key;
typedef struct { Key k; uint32_t lo, hi, gen, checked; uint64_t hash; int in; } Seen;
static Seen g_seen[2048];
static uint8_t g_buf[1024 * 1024];

static uint64_t tex_hash(const Key *k) {
    GsSurf s;
    gs_surf_init(&s, k->psm, k->tbp, k->tbw);
    s.mem = g_mem;
    uint32_t bw = k->psm == PSMT8 ? 16 : 32;
    size_t n = 0;
    if (k->whole && k->w >= bw && k->h >= 16) {
        for (uint32_t y = 0; y < k->h; y += 16)
            for (uint32_t x = 0; x < k->w; x += bw, n += 256) {
                uint32_t a = gs_surf_addr(&s, x, y);
                memcpy(g_buf + n, (const uint8_t *)g_mem + ((k->psm == PSMT8 ? a : a >> 1) & ~255u), 256);
            }
    } else {
        for (uint32_t y = 0; y < k->h; y++)
            for (uint32_t x = 0; x < k->w; x++) g_buf[n++] = (uint8_t)gs_surf_read(&s, k->x0 + x, k->y0 + y);
    }
    return xxh3(g_buf, n);
}

static const Seen *seen(const Key *k) {
    uint32_t h = k->tbp * 2654435761u ^ (k->x0 * 31 + k->y0 * 1009 + k->w * 7 + k->h * 131 + k->psm) * 40503u;
    Seen *e = &g_seen[(h >> 16 ^ h) & 2047];
    if (memcmp(&e->k, k, sizeof *k)) {
        e->k = *k;
        gs_buf_range(k->tbp, k->tbw, k->psm, k->x0 + k->w, k->y0 + k->h, &e->lo, &e->hi);
        e->gen = e->checked = 0;
    }
    if (e->checked == g_gen) return e;
    uint32_t newest = 0;
    for (uint32_t b = e->lo; b < e->hi && b < NBLK; b++) if (g_bgen[b] > newest) newest = g_bgen[b];
    e->checked = g_gen;
    if (e->gen && newest <= e->gen) return e;
    e->gen = g_gen;
    e->hash = use_range(e->lo, e->hi) ? tex_hash(k) : 0;
    e->in = e->hash && in_pack(e->hash);
    return e;
}

/* CLAMP gives a part of the texture (PCSX2's SourceRegion::Create): 1, its first texel and size */
static int part(int mode, int32_t mn, int32_t mx, uint32_t size, uint32_t *at, uint32_t *len) {
    *at = 0; *len = size;
    if (mode == 2 && mx >= mn) {
        uint32_t n = (uint32_t)(mx - mn + 1);
        if (n < size || (uint32_t)mx >= size) { *at = (uint32_t)mn; *len = n; return 1; }
    } else if (mode == 3 && mn) {
        uint32_t n = (uint32_t)((mn | mx) - mx) + 1;
        if (n < size || (mx && n <= size)) { *at = (uint32_t)mx; *len = n; return 1; }
    }
    return 0;
}

static void study(const Seen *e, uint64_t pal, const Pic *p);

void *pack_hi_find(const Setup *S, void *device, uint32_t r[4], uint32_t *pw) {
    if (!g_pack_hi_on || (S->tpsm != PSMT8 && S->tpsm != PSMT4) || !S->tbw) return NULL;
    Key k = {S->tbp, S->tbw, S->tpsm, 0, 0, 0, 0, 0};
    int px = part(S->wms, S->minu, S->maxu, S->tw, &k.x0, &k.w), py = part(S->wmt, S->minv, S->maxv, S->th, &k.y0, &k.h);
    k.whole = !px && k.y0 == 0;
    if (!k.w || !k.h || k.w > 1024 || k.h > 1024) return NULL;
    const Seen *e = seen(&k);
    if (!e->hash) return NULL;
    static int log = -1;
    if (log < 0) log = getenv("EP_PACK_STUDY") != NULL;
    if (!e->in && !log) return NULL;
    uint64_t pal = pal_hash(S, S->tpsm == PSMT4);
    uint32_t form = S->tpsm | (uint32_t)__builtin_ctz(S->tw) << 6 | (uint32_t)__builtin_ctz(S->th) << 10;
    Pic *p = e->in && pal ? lookup(e->hash, pal, form, px ? k.w : 0, py ? k.h : 0) : NULL;
    if (!p && e->in && pal) {
        int sheet = prompt_hi_sheet(S->tbp, S->tbw, S->tpsm);
        if (sheet && prompt_hi_own_colours(sheet, g_pal, S->tpsm == PSMT4 ? 16 : 256))
            p = lookup_pasted(e->hash, form, px ? k.w : 0, py ? k.h : 0);
    }
    if (log) study(e, pal, p);
    if (!p) return NULL;
    p->seen = g_vblank;
    if (p->state == P_IDLE) ask(p, (ID3D11Device *)device);
    if (p->state != P_READY) return NULL;
    r[0] = k.x0; r[1] = k.y0; r[2] = k.w; r[3] = k.h;
    *pw = p->pw;
    return p->srv;
}

/* EP_PACK_STUDY=1: each texture drawn, once, and whether the pack has it (game.log) */
static uint32_t g_st_n, g_st_hit, g_st_pal;
static void study(const Seen *e, uint64_t pal, const Pic *p) {
    static uint64_t done[16384];
    uint64_t v = (e->hash ^ pal * 3) | 1;
    uint32_t k = (uint32_t)(v >> 7) & 16383;
    for (int i = 0; i < 64 && done[k]; i++, k = (k + 1) & 16383) if (done[k] == v) return;
    done[k] = v;
    g_st_n++;
    g_st_hit += p != NULL;
    g_st_pal += !p && e->in;
    if (!p) gs_logf("pack] none for %llx-%llx tex %05x/%u psm %02x at %u,%u %ux%u%s", (unsigned long long)e->hash,
                    (unsigned long long)pal, e->k.tbp, e->k.tbw, e->k.psm, e->k.x0, e->k.y0, e->k.w, e->k.h,
                    e->in ? " (other colours or size)" : "");
}

/* ---- memory ------------------------------------------------------------------------------------ */
int pack_hi_over(void) {
    g_vblank++;
    return g_pack_hi_on && (uint64_t)g_bytes > g_budget && g_vblank % 60 == 0;
}

void pack_hi_trim(void) {
    while ((uint64_t)g_bytes > g_budget * 3 / 4) {
        Pic *old = NULL;
        for (uint32_t i = 0; i < g_npic; i++) {
            Pic *p = &g_pic[i];
            if (p->state == P_READY && g_vblank - p->seen > 300 && (!old || p->seen < old->seen)) old = p;
        }
        if (!old) return;                           /* all in use: more memory is needed */
        ID3D11ShaderResourceView_Release(old->srv);
        old->srv = NULL;
        InterlockedExchangeAdd64(&g_bytes, -(LONG64)old->bytes);
        old->state = P_IDLE;
        g_n.dropped++;
    }
}

void pack_hi_log(void) {
    if (!g_pack_hi_on || !g_n.read) return;
    gs_logf("pack] %u pictures asked for, %lld MB in graphics memory, %u let go", g_n.read, (long long)(g_bytes >> 20),
            g_n.dropped);
    if (g_st_n) gs_logf("pack] study: %u textures drawn, %u in the pack, %u with other colours or size", g_st_n, g_st_hit,
                        g_st_pal);
}
