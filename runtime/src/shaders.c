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
 * (goals.md: nothing outside the game's folder); presets compile in the
 * background, at start and when the settings menu switches them.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "shaders.h"

#define LIBRA_RUNTIME_D3D11
#include "../third_party/librashader/librashader_ld.h"

static libra_instance_t g_lib;
static libra_d3d11_filter_chain_t g_chain;
/* 0 compiling the shader chosen at start, 1 a chain installed (g_chain), -1 none
 * (no shader or it failed); set by the presenting thread (install) */
static volatile LONG g_state;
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

/* ---- does the preset really write HDR? -------------------------------------
 * librashader's libra_preset_color_space goes by the final pass's output format:
 * Mega Bezel's float framebuffers count as scRGB, although its output is plain
 * SDR (owner 2026-12-07: oversaturated, our HDR settings ignored). Presets made
 * for HDR read the HDRMode uniform (Sony Megatron, crt-adamant): look for it in
 * the passes' sources and their includes. */
static char *read_all(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *s = (char *)malloc((size_t)n + 1);
    if (s) { s[fread(s, 1, (size_t)n, f)] = 0; }
    fclose(f);
    return s;
}
static void dir_of(const char *path, char *dir, size_t cap) {
    snprintf(dir, cap, "%s", path);
    char *a = strrchr(dir, '/'), *b = strrchr(dir, '\\');
    char *cut = a > b ? a : b;
    if (cut) cut[1] = 0; else dir[0] = 0;
}
/* the text between the first pair of quotes after p (or the rest of the line) */
static void value_of(const char *p, char *out, size_t cap) {
    while (*p == ' ' || *p == '\t' || *p == '=') p++;
    size_t n = 0;
    if (*p == '"') { p++; while (*p && *p != '"' && *p != '\n' && n + 1 < cap) out[n++] = *p++; }
    else while (*p && *p != '\r' && *p != '\n' && *p != ' ' && n + 1 < cap) out[n++] = *p++;
    out[n] = 0;
}
static int source_uses(const char *path, const char *word, int depth) {
    char *s = read_all(path);
    if (!s) return 0;
    int found = strstr(s, word) != NULL;
    char dir[MAX_PATH];
    dir_of(path, dir, sizeof dir);
    for (char *p = s; !found && depth > 0 && (p = strstr(p, "#include")); p += 8) {
        char inc[MAX_PATH], full[MAX_PATH * 2];
        value_of(p + 8, inc, sizeof inc);
        snprintf(full, sizeof full, "%s%s", dir, inc);
        found = source_uses(full, word, depth - 1);
    }
    free(s);
    return found;
}
#define MAX_PASSES 64
/* the passes' shader files: #reference presets first, then this file's shaderN lines */
static void preset_passes(const char *path, char (*pass)[MAX_PATH * 2], int depth) {
    char *s = read_all(path);
    if (!s) return;
    char dir[MAX_PATH];
    dir_of(path, dir, sizeof dir);
    for (char *line = s; line && *line; ) {
        char *next = strchr(line, '\n');
        while (*line == ' ' || *line == '\t') line++;
        char v[MAX_PATH], full[MAX_PATH * 2];
        int k;
        if (!strncmp(line, "#reference", 10) && depth > 0) {
            value_of(line + 10, v, sizeof v);
            snprintf(full, sizeof full, "%s%s", dir, v);
            preset_passes(full, pass, depth - 1);
        } else if (!strncmp(line, "shader", 6) && line[6] >= '0' && line[6] <= '9' &&
                   sscanf(line + 6, "%d", &k) == 1 && k >= 0 && k < MAX_PASSES) {
            const char *eq = strchr(line, '=');
            if (eq && (!next || eq < next)) {
                value_of(eq + 1, v, sizeof v);
                snprintf(pass[k], sizeof pass[k], "%s%s", dir, v);
            }
        }
        line = next ? next + 1 : NULL;
    }
    free(s);
}
static int preset_reads_hdrmode(const char *path) {
    char (*pass)[MAX_PATH * 2] = calloc(MAX_PASSES, sizeof *pass);
    if (!pass) return 0;
    preset_passes(path, pass, 8);
    int found = 0;
    for (int k = 0; k < MAX_PASSES && !found; k++)
        if (pass[k][0]) found = source_uses(pass[k], "HDRMode", 6);
    free(pass);
    return found;
}

/* Compiling a heavy preset (bezels: several seconds) on the presenting thread
 * showed nothing while the game ran on (menu music over a black screen, owner
 * 2026-12-07). It runs on its own thread instead, recording its GPU set-up
 * (lookup textures) on a deferred context. The finished chain waits in g_next;
 * the presenting thread swaps it in (shaders_draw), frees the old one and
 * submits the set-up once.
 *
 * Switching in the settings menu (owner, 2026-12-08: not "after restart"):
 * shaders_reload compiles the new preset the same way while the old one keeps
 * drawing; requests are numbered, a compile finished after a newer request is
 * thrown away. Only the shader chosen at start shows "Compiling shader..." on
 * a black screen (gfx_wait_shader); later ones swap in when ready. */
typedef struct {
    libra_d3d11_filter_chain_t chain;   /* NULL: no shader (none chosen, or it failed) */
    ID3D11CommandList *setup;
    int hdr, failed;
    LONG gen;
} Built;
static SRWLOCK g_next_lock = SRWLOCK_INIT;
static Built g_next;
static volatile LONG g_next_set;        /* g_next waits for the presenting thread */
static volatile LONG g_gen;             /* the newest request */
static volatile LONG g_compiling;       /* compile threads running */
static volatile LONG g_failed;          /* the current choice failed to load (the menu says so) */
static ID3D11Device *g_device;
static SRWLOCK g_lib_lock = SRWLOCK_INIT;
static int g_lib_tried;

static void built_free(Built *b) {
    if (b->setup) { ID3D11CommandList_Release(b->setup); b->setup = NULL; }
    if (b->chain) { g_lib.d3d11_filter_chain_free(&b->chain); b->chain = NULL; }
}

/* hand a result to the presenting thread, unless a newer request was made */
static void publish(Built *b) {
    AcquireSRWLockExclusive(&g_next_lock);
    if (b->gen == g_gen) {
        if (g_next_set) built_free(&g_next);
        g_next = *b;
        InterlockedExchange(&g_next_set, 1);
    } else {
        built_free(b);
    }
    ReleaseSRWLockExclusive(&g_next_lock);
}

static int lib_loaded(void) {
    AcquireSRWLockExclusive(&g_lib_lock);
    if (!g_lib_tried) {
        g_lib_tried = 1;
        g_lib = librashader_load_instance();
        if (!g_lib.instance_loaded)
            ep_log("shader", "librashader.dll not found next to the program (or a different version): no shader");
    }
    ReleaseSRWLockExclusive(&g_lib_lock);
    return g_lib.instance_loaded;
}

typedef struct { LONG gen; char name[MAX_PATH * 2]; } Request;

static DWORD WINAPI compile_thread(LPVOID arg) {
    Request *rq = (Request *)arg;
    Built b = {0};
    b.gen = rq->gen;
    b.failed = 1;
    const char *name = rq->name;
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
    ULONGLONG t0 = GetTickCount64();
    libra_shader_preset_t preset = NULL;
    ID3D11DeviceContext *dc = NULL;
    libra_error_t err;
    if (!lib_loaded()) goto done;
    err = g_lib.preset_create(path, &preset);
    if (err) { log_error(path, err); goto done; }
    LIBRA_COLOR_SPACE cs = LIBRA_COLOR_SPACE_SDR;
    if (g_lib.preset_color_space(&preset, &cs) == NULL && cs != LIBRA_COLOR_SPACE_SDR) {
        /* HDR10 output (10-bit final pass: Megatron v1 HDR presets) is meant as HDR;
         * float output only when a pass reads HDRMode (Megatron v2; not Mega Bezel) */
        if (cs == LIBRA_COLOR_SPACE_HDR10 || preset_reads_hdrmode(path)) {
            b.hdr = 1;
            ep_log("shader", "the preset has its own HDR output (used on HDR displays)");
        } else {
            ep_log("shader", "the preset has float output but no HDR mode: treated as SDR (our HDR pass)");
        }
    }
    if (FAILED(ID3D11Device_CreateDeferredContext(g_device, 0, &dc))) {
        ep_log("shader", "no deferred context");
        goto done;
    }
    filter_chain_d3d11_opt_t opt = {0};
    opt.version = LIBRASHADER_CURRENT_VERSION;
    opt.disable_cache = true;       /* the cache would go to AppData */
    err = g_lib.d3d11_filter_chain_create_deferred(&preset, g_device, dc, &opt, &b.chain);
    if (err) { log_error("compiling the shader", err); b.chain = NULL; goto done; }
    ID3D11DeviceContext_FinishCommandList(dc, FALSE, &b.setup);
    b.failed = 0;
    ep_log("shader", "%s ready (%.1f s to compile, in the background)", path, (GetTickCount64() - t0) / 1000.0);
done:
    if (preset) g_lib.preset_free(&preset);
    if (dc) ID3D11DeviceContext_Release(dc);
    publish(&b);
    free(rq);
    InterlockedDecrement(&g_compiling);
    return 0;
}

/* 0 compiling the shader chosen at start, 1 a chain installed, -1 none */

int shaders_pending(void) { return g_state == 0 && !g_next_set; }
int shaders_loaded(void) { return g_state > 0; }
int shaders_enabled(void) { return g_state > 0 && !g_bypass; }
int shaders_hdr(void) { return g_preset_hdr && g_state > 0 && !g_bypass; }
int shaders_compiling(void) { return g_compiling > 0; }
int shaders_failed(void) { return g_failed; }

static void request(const char *name) {
    LONG gen = InterlockedIncrement(&g_gen);
    if (!name || !*name || !g_device) {         /* none: off at the next frame */
        Built b = {0};
        b.gen = gen;
        publish(&b);
        return;
    }
    Request *rq = (Request *)calloc(1, sizeof *rq);
    if (!rq) return;
    rq->gen = gen;
    snprintf(rq->name, sizeof rq->name, "%s", name);
    InterlockedIncrement(&g_compiling);
    HANDLE t = CreateThread(NULL, 0, compile_thread, rq, 0, NULL);
    if (t) { CloseHandle(t); return; }
    InterlockedDecrement(&g_compiling);
    free(rq);
    Built b = {0};
    b.gen = gen;
    b.failed = 1;
    publish(&b);
}

void shaders_start(void *dev) {
    g_device = (ID3D11Device *)dev;
    const char *name = config_str("Video", "shader");
    if (!name || !*name || !dev) { g_state = -1; return; }
    request(name);
}

void shaders_reload(void) {
    if (!g_device) return;
    ep_log("shader", "switching to \"%s\"", config_str("Video", "shader"));
    request(config_str("Video", "shader"));
}

void shaders_toggle(void) {
    g_bypass = !g_bypass;
    ep_log("shader", "%s", g_bypass ? "off (F8)" : "on (F8)");
}

/* on the presenting thread: swap in a finished compile */
static void install(ID3D11DeviceContext *ctx) {
    AcquireSRWLockExclusive(&g_next_lock);
    Built b = g_next;
    memset(&g_next, 0, sizeof g_next);
    InterlockedExchange(&g_next_set, 0);
    ReleaseSRWLockExclusive(&g_next_lock);
    if (g_state > 0 && g_chain) g_lib.d3d11_filter_chain_free(&g_chain);
    g_chain = b.chain;
    g_failed = b.failed;
    if (b.setup) { ID3D11DeviceContext_ExecuteCommandList(ctx, b.setup, FALSE); ID3D11CommandList_Release(b.setup); }
    g_preset_hdr = b.hdr;
    g_preset_hdr = b.hdr;
    g_frames = 0;
    g_state = b.chain ? 1 : -1;
}

int shaders_draw(void *dev, void *ctx, void *src_srv, int src_w, int src_h, void *dst_rtv, int x, int y, int w,
                 int h, int hdr10, float paper_white_nits) {
    (void)dev;
    if (g_next_set) install((ID3D11DeviceContext *)ctx);
    if (g_state != 1 || g_bypass || !src_srv || w <= 0 || h <= 0) return 0;
    (void)src_w; (void)src_h;
    libra_viewport_t vp = {(float)x, (float)y, (uint32_t)w, (uint32_t)h};
    frame_d3d11_opt_t fo = {0};
    fo.version = LIBRASHADER_CURRENT_VERSION;
    fo.total_subframes = 1;
    fo.current_subframe = 1;
    fo.frames_per_second = 59.94f;
    if (hdr10 && g_preset_hdr) { /* the preset's HDRMode uniform: it writes HDR10 itself */
        fo.color_space = LIBRA_COLOR_SPACE_HDR10;
        fo.brightness_nits = paper_white_nits;
    }
    libra_error_t err = g_lib.d3d11_filter_chain_frame(&g_chain, (ID3D11DeviceContext *)ctx, g_frames++,
                                                       (ID3D11ShaderResourceView *)src_srv,
                                                       (ID3D11RenderTargetView *)dst_rtv, &vp, NULL, &fo);
    if (err) {
        log_error("drawing with the shader (turned off)", err);
        g_lib.d3d11_filter_chain_free(&g_chain);
        g_chain = NULL;
        g_failed = 1;
        g_state = -1;
        return 0;
    }
    return 1;
}
