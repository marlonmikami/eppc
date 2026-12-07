/* Post-processing shaders (CRT and others): RetroArch "slang" presets run by
 * librashader on our Direct3D 11 device.
 *
 * [Video] shader = a preset (.slangp) inside the shaders folder next to the
 * program (e.g. crt/crt-royale.slangp, the folder layout of RetroArch's
 * slang-shaders collection), or an absolute path. Empty: none. F8 switches the
 * shader off and on (comparing).
 *
 * librashader.dll (MPL-2.0, https://github.com/SnowflakePowered/librashader)
 * sits next to the program and is loaded only when a shader is set; without it,
 * or when the preset fails to load, the picture is drawn as before and the
 * reason goes to game.log. Its shader cache is off: it would live in AppData
 * (goals.md: nothing outside the game's folder); presets compile at start.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <string.h>
#include "runtime.h"
#include "shaders.h"

#define LIBRA_RUNTIME_D3D11
#include "../third_party/librashader/librashader_ld.h"

static libra_instance_t g_lib;
static libra_d3d11_filter_chain_t g_chain;
/* 0 compiling (or not started), 2 compiled (its GPU set-up waits in g_setup),
 * 1 ready, -1 off (no shader or it failed) */
static volatile LONG g_state;
static ID3D11CommandList *g_setup;
static volatile int g_bypass;       /* F8 */
static size_t g_frames;
static int g_preset_hdr;            /* the preset's final pass can write HDR (libra_preset_color_space) */

static void log_error(const char *what, libra_error_t err) {
    char *msg = NULL;
    if (g_lib.error_write && g_lib.error_write(err, &msg) == 0 && msg) {
        ep_log("shader", "%s: %s", what, msg);
        g_lib.error_free_string(&msg);
    } else {
        ep_log("shader", "%s failed", what);
    }
    g_lib.error_free(&err);
}

/* Compiling a heavy preset (bezels: several seconds) on the presenting thread
 * showed nothing while the game ran on (menu music over a black screen, owner
 * 2026-12-07). It runs on its own thread from start-up instead, recording its
 * GPU set-up (lookup textures) on a deferred context; the picture is drawn
 * without the shader until it is ready, then the set-up is submitted once. */
static DWORD WINAPI compile_thread(LPVOID arg) {
    ID3D11Device *dev = (ID3D11Device *)arg;
    const char *name = config_str("Video", "shader");
    char path[MAX_PATH * 2];
    if (name[0] == '\\' || name[0] == '/' || (name[0] && name[1] == ':')) {
        snprintf(path, sizeof path, "%s", name);
    } else {
        char dir[MAX_PATH];
        DWORD len = GetModuleFileNameA(NULL, dir, sizeof dir);
        char *slash = len ? strrchr(dir, '\\') : NULL;
        if (slash) *slash = 0; else strcpy(dir, ".");
        snprintf(path, sizeof path, "%s\\shaders\\%s", dir, name);
    }
    g_lib = librashader_load_instance();
    if (!g_lib.instance_loaded) {
        ep_log("shader", "librashader.dll not found next to the program (or a different version): no shader");
        InterlockedExchange(&g_state, -1);
        return 0;
    }
    ULONGLONG t0 = GetTickCount64();
    libra_shader_preset_t preset = NULL;
    libra_error_t err = g_lib.preset_create(path, &preset);
    if (err) { log_error(path, err); InterlockedExchange(&g_state, -1); return 0; }
    LIBRA_COLOR_SPACE cs = LIBRA_COLOR_SPACE_SDR;
    if (g_lib.preset_color_space(&preset, &cs) == NULL && cs != LIBRA_COLOR_SPACE_SDR) {
        g_preset_hdr = 1;
        ep_log("shader", "the preset has its own HDR output (used on HDR displays)");
    }
    ID3D11DeviceContext *dc = NULL;
    if (FAILED(ID3D11Device_CreateDeferredContext(dev, 0, &dc))) {
        ep_log("shader", "no deferred context");
        g_lib.preset_free(&preset);
        InterlockedExchange(&g_state, -1);
        return 0;
    }
    filter_chain_d3d11_opt_t opt = {0};
    opt.version = LIBRASHADER_CURRENT_VERSION;
    opt.disable_cache = true;       /* the cache would go to AppData */
    err = g_lib.d3d11_filter_chain_create_deferred(&preset, dev, dc, &opt, &g_chain);
    if (preset) g_lib.preset_free(&preset);
    if (err) {
        log_error("compiling the shader", err);
        ID3D11DeviceContext_Release(dc);
        InterlockedExchange(&g_state, -1);
        return 0;
    }
    ID3D11DeviceContext_FinishCommandList(dc, FALSE, &g_setup);
    ID3D11DeviceContext_Release(dc);
    ep_log("shader", "%s ready (%.1f s to compile, in the background)", path, (GetTickCount64() - t0) / 1000.0);
    InterlockedExchange(&g_state, 2);
    return 0;
}

int shaders_pending(void) { return g_state == 0; }
int shaders_loaded(void) { return g_state > 0; }
int shaders_enabled(void) { return g_state > 0 && !g_bypass; }
int shaders_hdr(void) { return g_preset_hdr && g_state > 0 && !g_bypass; }

void shaders_start(void *dev) {
    const char *name = config_str("Video", "shader");
    if (!name || !*name || !dev) { g_state = -1; return; }
    HANDLE t = CreateThread(NULL, 0, compile_thread, dev, 0, NULL);
    if (t) CloseHandle(t); else g_state = -1;
}

void shaders_toggle(void) {
    g_bypass = !g_bypass;
    ep_log("shader", "%s", g_bypass ? "off (F8)" : "on (F8)");
}

int shaders_draw(void *dev, void *ctx, void *src_srv, int src_w, int src_h, void *dst_rtv, int x, int y, int w,
                 int h, int hdr10, float paper_white_nits) {
    if (g_state == 2) {             /* compiled: its GPU set-up first, once */
        if (g_setup) { ID3D11DeviceContext_ExecuteCommandList((ID3D11DeviceContext *)ctx, g_setup, FALSE);
                       ID3D11CommandList_Release(g_setup); g_setup = NULL; }
        g_state = 1;
    }
    if (g_state != 1 || g_bypass || !src_srv || w <= 0 || h <= 0) return 0;
    (void)src_w; (void)src_h;
    libra_viewport_t vp = {(float)x, (float)y, (uint32_t)w, (uint32_t)h};
    frame_d3d11_opt_t fo = {0};
    fo.version = LIBRASHADER_CURRENT_VERSION;
    fo.total_subframes = 1;
    fo.current_subframe = 1;
    fo.frames_per_second = 59.94f;
    if (hdr10 && g_preset_hdr) {    /* the preset's HDRMode uniform: it writes HDR10 itself */
        fo.color_space = LIBRA_COLOR_SPACE_HDR10;
        fo.brightness_nits = paper_white_nits;
    }
    libra_error_t err = g_lib.d3d11_filter_chain_frame(&g_chain, (ID3D11DeviceContext *)ctx, g_frames++,
                                                       (ID3D11ShaderResourceView *)src_srv,
                                                       (ID3D11RenderTargetView *)dst_rtv, &vp, NULL, &fo);
    if (err) {
        log_error("drawing with the shader (turned off)", err);
        g_state = -1;
        return 0;
    }
    return 1;
}
