/* Larger pictures in place of the game's, from files (docs/HIGH_RESOLUTION.md 4.11):
 * mods/hd/<game path>.png for a texture of the game, e.g. mods/hd/dmap/ev/ev000.png for
 * /dmap/ev/ev000.tm2. Nothing here changes what the game has in memory: the renderer draws the
 * picture where the texture is used, at an internal resolution above 1 (gs/picture_hi.c). */
#define COBJMACROS
#include <windows.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "thread_check.h"
#include "gs.h"
#include "gs_internal.h"
#include "picture_hi.h"
#include "hd_pictures.h"
#include "pack_hi.h"
#include "game_info.h"

#define MAX_SIDE 8192

typedef struct { char file[MAX_PATH]; int slot; uint32_t serial; } Job;

/* any picture Windows can read, as premultiplied RGBA (malloc'd) */
static uint8_t *decode(const char *path, int *w, int *h) {
    wchar_t wpath[MAX_PATH];
    if (!MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH)) return NULL;
    uint8_t *out = NULL;
    HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IWICImagingFactory *f = NULL;
    IWICBitmapDecoder *dec = NULL;
    IWICBitmapFrameDecode *fr = NULL;
    IWICFormatConverter *cv = NULL;
    UINT pw = 0, ph = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory,
                                   (void **)&f)) &&
        SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(f, wpath, NULL, GENERIC_READ,
                                                               WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr)) &&
        SUCCEEDED(IWICBitmapFrameDecode_GetSize(fr, &pw, &ph)) && pw && ph && pw <= MAX_SIDE && ph <= MAX_SIDE &&
        SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &cv)) &&
        SUCCEEDED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)fr, &GUID_WICPixelFormat32bppPRGBA,
                                                 WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom)) &&
        (out = (uint8_t *)malloc((size_t)pw * ph * 4)) != NULL &&
        FAILED(IWICFormatConverter_CopyPixels(cv, NULL, pw * 4, pw * ph * 4, out))) {
        free(out);
        out = NULL;
    }
    if (cv) IWICFormatConverter_Release(cv);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (f) IWICImagingFactory_Release(f);
    if (SUCCEEDED(co)) CoUninitialize();
    *w = (int)pw; *h = (int)ph;
    return out;
}

static DWORD WINAPI read_thread(LPVOID arg) {
    tc_thread(TC_JOB, "hd picture");
    Job *j = (Job *)arg;
    ULONGLONG t0 = GetTickCount64();
    int w = 0, h = 0;
    uint8_t *px = decode(j->file, &w, &h);
    if (px) ep_log("hd", "%s: %dx%d in %llu ms", j->file, w, h, (unsigned long long)(GetTickCount64() - t0));
    else ep_log("hd", "%s: not a picture Windows can read, or larger than %d: the game's own is drawn", j->file, MAX_SIDE);
    picture_hi_pixels(j->slot, j->serial, px, w, h);
    free(j);
    return 0;
}

static void start_read(const char *file, int slot, uint32_t serial) {
    Job *j = (Job *)malloc(sizeof *j);
    if (!j) return;
    snprintf(j->file, sizeof j->file, "%s", file);
    j->slot = slot; j->serial = serial;
    HANDLE t = CreateThread(NULL, 0, read_thread, j, 0, NULL);
    if (t) CloseHandle(t); else free(j);
}

void hd_pack_load(void) {
    const char *e = getenv("EP_TEXTURE_PACK");
    if (e && *e) {
        if (strcmp(e, "0") && !pack_hi_load(e)) ep_log("hd", "EP_TEXTURE_PACK: no pictures named as PCSX2's in %s", e);
        return;
    }
    static const char *const k_at[] = {"mods\\" GAME_SERIAL "\\replacements", GAME_SERIAL "\\replacements"};
    for (int i = 0; i < 2; i++) {
        char dir[MAX_PATH];
        DWORD len = GetModuleFileNameA(NULL, dir, MAX_PATH - 40);
        char *slash = len ? strrchr(dir, '\\') : NULL;
        strcpy(slash ? slash + 1 : dir, k_at[i]);
        ULONGLONG t0 = GetTickCount64();
        int n = pack_hi_load(dir);
        if (n) { ep_log("hd", "texture pack: %d pictures in %s (%llu ms), drawn at 2x and up", n, dir, GetTickCount64() - t0); return; }
    }
}

static uint32_t le32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

void hd_picture_loaded(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n) {
    static char dir[MAX_PATH];
    static int have = -1;
    if (have < 0) {
        DWORD len = GetModuleFileNameA(NULL, dir, MAX_PATH - 16);
        char *slash = len ? strrchr(dir, '\\') : NULL;
        strcpy(slash ? slash + 1 : dir, "mods\\hd");
        DWORD a = GetFileAttributesA(dir);
        have = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
        if (have) ep_log("hd", "larger pictures from %s (drawn at 2x and up)", dir);
        g_picture_hi_read = start_read;
    }
    size_t l = strlen(path);
    if (!have || pos || l < 5 || _stricmp(path + l - 4, ".tm2") || n < 128 || memcmp(buf, "TIM2", 4)) return;
    char file[MAX_PATH];
    if (snprintf(file, sizeof file, "%s%s%.*s.png", dir, path[0] == '/' ? "" : "\\", (int)(l - 4), path) >= MAX_PATH)
        return;
    for (char *p = file; *p; p++) if (*p == '/') *p = '\\';
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExA(file, GetFileExInfoStandard, &fa)) return;
    /* the TIM2's first picture: header, pixels, palette (tools/tim2png.py) */
    uint32_t at = buf[5] == 1 ? 128 : 16;
    if (n < at + 48) return;
    uint32_t clut = le32(buf + at + 4), img = le32(buf + at + 8), hdr = buf[at + 12] | (uint32_t)buf[at + 13] << 8;
    uint32_t ctype = buf[at + 18], itype = buf[at + 19];
    uint32_t w = buf[at + 20] | (uint32_t)buf[at + 21] << 8, h = buf[at + 22] | (uint32_t)buf[at + 23] << 8;
    uint32_t colours = itype == 5 ? 256 : 16, count = w * h, bytes = itype == 5 ? count : (count + 1) / 2;
    if ((itype != 5 && itype != 4) || (ctype & 0x3F) != 3 || !count || w > 1024 || h > 1024 || img < bytes ||
        clut < colours * 4 || (uint64_t)at + hdr + img + clut > n) {
        ep_log("hd", "%s: the game's texture has a format this does not replace", file);
        return;
    }
    const uint8_t *p = buf + at + hdr, *pal = p + img;
    uint8_t *idx = (uint8_t *)malloc(count);
    if (!idx) return;
    uint32_t use[256] = {0};
    for (uint32_t i = 0; i < count; i++) {
        idx[i] = itype == 5 ? p[i] : i & 1 ? p[i >> 1] >> 4 : p[i >> 1] & 15;
        use[idx[i]]++;
    }
    /* the two entries used most: with other colours there the game's own picture is drawn */
    uint32_t a = 0, b = 0;
    for (uint32_t i = 1; i < colours; i++) if (use[i] > use[a]) a = i;
    b = a ? 0 : 1;
    for (uint32_t i = 0; i < colours; i++) if (i != a && use[i] > use[b]) b = i;
    uint32_t ref[5] = {a, 0, b, 0, 0};
    for (uint32_t i = 0; i < colours; i++) {
        uint32_t e = itype == 5 && !(ctype & 0x80) ? (i & ~0x18u) | ((i & 8) << 1) | ((i & 16) >> 1) : i;
        uint32_t al = le32(pal + 4 * e) >> 24;
        if (use[i] && al > ref[4]) ref[4] = al;
    }
    for (int k = 0; k < 4; k += 2) {
        uint32_t i = ref[k];                    /* an 8-bit palette's order in the file (CSM1) */
        if (itype == 5 && !(ctype & 0x80)) i = (i & ~0x18u) | ((i & 8) << 1) | ((i & 16) >> 1);
        ref[k + 1] = le32(pal + 4 * i);
    }
    picture_hi_add(file, (uint64_t)fa.ftLastWriteTime.dwHighDateTime << 32 | fa.ftLastWriteTime.dwLowDateTime, w, h,
                   itype == 5 ? PSMT8 : PSMT4, idx, ref);
}
