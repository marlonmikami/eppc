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
static int g_state;                 /* 0 not tried, 1 ready, -1 off (no shader or failed) */
static volatile int g_bypass;       /* F8 */
static size_t g_frames;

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

static int load(ID3D11Device *dev) {
    const char *name = config_str("Video", "shader");
    if (!name || !*name) return 0;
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
        return 0;
    }
    ULONGLONG t0 = GetTickCount64();
    libra_shader_preset_t preset = NULL;
    libra_error_t err = g_lib.preset_create(path, &preset);
    if (err) { log_error(path, err); return 0; }
    filter_chain_d3d11_opt_t opt = {0};
    opt.version = LIBRASHADER_CURRENT_VERSION;
    opt.disable_cache = true;       /* the cache would go to AppData */
    err = g_lib.d3d11_filter_chain_create(&preset, dev, &opt, &g_chain);
    if (preset) g_lib.preset_free(&preset);
    if (err) { log_error("compiling the shader", err); return 0; }
    ep_log("shader", "%s ready (%.1f s to compile)", path, (GetTickCount64() - t0) / 1000.0);
    return 1;
}

void shaders_toggle(void) {
    g_bypass = !g_bypass;
    ep_log("shader", "%s", g_bypass ? "off (F8)" : "on (F8)");
}

int shaders_draw(void *dev, void *ctx, void *src_srv, int src_w, int src_h, void *dst_rtv, int x, int y, int w,
                 int h) {
    if (!g_state) g_state = load((ID3D11Device *)dev) ? 1 : -1;
    if (g_state < 0 || g_bypass || !src_srv || w <= 0 || h <= 0) return 0;
    (void)src_w; (void)src_h;
    libra_viewport_t vp = {(float)x, (float)y, (uint32_t)w, (uint32_t)h};
    frame_d3d11_opt_t fo = {0};
    fo.version = LIBRASHADER_CURRENT_VERSION;
    fo.total_subframes = 1;
    fo.current_subframe = 1;
    fo.frames_per_second = 59.94f;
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
