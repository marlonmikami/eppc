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
 * reason goes to game.log. Its shader cache is off unless [Video] shader_cache
 * is on: it lives in AppData (goals.md: nothing outside the game's folder);
 * presets compile in the background, at start and when the settings menu
 * switches them.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "shaders.h"

#define LIBRA_RUNTIME_D3D11
#include "../third_party/librashader/librashader_ld.h"
#include "thread_check.h"

static libra_instance_t g_lib;
static libra_d3d11_filter_chain_t g_chain;
/* 0 compiling the shader chosen at start, 1 a chain installed (g_chain), -1 none
 * (no shader or it failed); set by the presenting thread (install) */
static volatile LONG g_state;
static volatile int g_bypass;       /* F8 */
static size_t g_frames;
static int g_preset_hdr;            /* the preset's final pass can write HDR (libra_preset_color_space) */
static int g_preset_alpha;          /* the preset's alpha is coverage: blend it over the background */
/* Mega Bezel and [Video] background (owner, 2026-12-09): Mega Bezel gets the picture
 * as its BackgroundImage through a small wrapper preset (#reference + the texture, in
 * %TEMP%, deleted after the compile). The picture is the presenter's own, already
 * blurred and darkened (d3d.c background_feed writes it once the sliders rest), so it
 * looks the same as behind any other shader; each such change compiles the chain
 * again (the old one draws meanwhile). Until then the sliders are previewed with Mega
 * Bezel's own HSM_BG_BRIGHTNESS and mipmap bias, relative to what its picture has.
 * Tried and dropped: switching its background off and blending it over ours (its
 * layer pass sets alpha to 1, so its output has no coverage: black around the TV);
 * brightness and blur through its parameters alone (never quite ours: a mipmap blur).
 * POTATO draws its picture over the screen by default (a baked frame with a hole):
 * HSM_POTATO_SHOW_BG_OVER_SCREEN is set to 0 for ours. */
static int g_window;                /* the running preset draws the whole window (Mega Bezel; the owner's
                                     * choice, 2026-12-09, instead of the [Video] shader_area setting) */
static int g_mbz;                   /* the running chain is Mega Bezel (has HSM_BG_BRIGHTNESS) */
static int g_mbz_bg;                /* ... with [Video] background as its BackgroundImage */
static int g_mbz_b0, g_mbz_blur0;   /* the brightness and blur already in that picture */
static int g_mbz_applied[2] = {-1, -1};   /* preview brightness, blur last given to it */
/* what the next compile gives Mega Bezel (d3d.c background_feed); "" with g_feed_set:
 * nothing (its own picture) */
static SRWLOCK g_feed_lock = SRWLOCK_INIT;
static int g_feed_set, g_feed_b = 100, g_feed_blur;
static char g_feed[MAX_PATH * 2];
static char g_req_bg[MAX_PATH * 2] = "\x01";   /* what the last request asked for */
static int g_req_b = -1, g_req_blur = -1;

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
/* "eternal-poison: transparent-outside" in the preset file (a comment): its last
 * pass writes alpha as coverage (0 outside a curved screen, premultiplied colour),
 * so the picture is blended over [Video] background instead of copied. Only
 * presets that say so: others leave anything in alpha. (owner, 2026-12-09) */
static int preset_transparent(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "eternal-poison: transparent-outside") != NULL;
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

/* ---- tuning the parameters (the menu's Shader page, owner 2026-12-08) --------
 * A preset's #pragma parameters (with the preset's own values) are listed when it
 * compiles; the menu changes them on the running chain (set_param: no recompile)
 * and the values that differ from the preset's are kept in shader_params.ini
 * next to the program, one [section] per preset (the [Video] shader value),
 * applied to the preset before it compiles next time. */
typedef struct ShaderParam {
    char name[64], desc[160];
    float preset, value, min, max, step;
    int order;
} ShaderParam;

/* the #pragma parameter lines of a pass's source, includes in place */
typedef struct { char *s; size_t len, cap; } Text;
static void pragma_lines(Text *t, const char *path, int depth) {
    char *s = read_all(path);
    if (!s) return;
    char dir[MAX_PATH];
    dir_of(path, dir, sizeof dir);
    char *save = NULL;
    for (char *line = strtok_s(s, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
        while (*line == ' ' || *line == '\t') line++;
        if (!strncmp(line, "#include", 8) && depth > 0) {
            char inc[MAX_PATH], full[MAX_PATH * 2];
            value_of(line + 8, inc, sizeof inc);
            snprintf(full, sizeof full, "%s%s", dir, inc);
            pragma_lines(t, full, depth - 1);
            continue;
        }
        if (strncmp(line, "#pragma parameter", 17)) continue;
        size_t n = strlen(line);
        if (t->len + n + 2 > t->cap) {
            size_t cap = (t->cap + n + 2) * 2;
            char *ns = (char *)realloc(t->s, cap);
            if (!ns) break;
            t->s = ns; t->cap = cap;
        }
        memcpy(t->s + t->len, line, n);
        t->len += n;
        t->s[t->len++] = '\n';
        t->s[t->len] = 0;
    }
    free(s);
}
static int by_order(const void *a, const void *b) {
    return ((const ShaderParam *)a)->order - ((const ShaderParam *)b)->order;
}
/* librashader lists the parameters in hash order: sort them as the passes declare
 * them (the order RetroArch's menu shows) */
static void params_sort(ShaderParam *p, int n, const char *path) {
    char (*pass)[MAX_PATH * 2] = calloc(MAX_PASSES, sizeof *pass);
    if (!pass) return;
    preset_passes(path, pass, 8);
    Text t = {0};
    for (int k = 0; k < MAX_PASSES; k++)
        if (pass[k][0]) pragma_lines(&t, pass[k], 6);
    free(pass);
    for (int i = 0; i < n; i++) {
        p[i].order = 1 << 30;
        size_t nl = strlen(p[i].name);
        for (const char *q = t.s; q && (q = strstr(q, p[i].name)); q += nl) {
            const char *b = q;
            while (b > t.s && (b[-1] == ' ' || b[-1] == '\t')) b--;
            if (b - t.s >= 17 && !strncmp(b - 17, "#pragma parameter", 17) && (q[nl] == ' ' || q[nl] == '\t')) {
                p[i].order = (int)(q - t.s);
                break;
            }
        }
    }
    free(t.s);
    qsort(p, (size_t)n, sizeof *p, by_order);
}

static void params_path(char *path, size_t cap) {
    DWORD n = GetModuleFileNameA(NULL, path, (DWORD)cap);
    char *slash = n ? strrchr(path, '\\') : NULL;
    if (slash) snprintf(slash + 1, cap - (size_t)(slash + 1 - path), "shader_params.ini");
    else snprintf(path, cap, "shader_params.ini");
}

/* calls fn(name, value) for each line of [key] in shader_params.ini */
static void params_read(const char *key, void (*fn)(void *, const char *, float), void *ctx) {
    char path[MAX_PATH];
    params_path(path, sizeof path);
    char *s = read_all(path);
    if (!s) return;
    int in = 0;
    char *save = NULL;      /* strtok_s: the compile thread and the menu can both be here */
    for (char *line = strtok_s(s, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
        while (*line == ' ' || *line == '\t') line++;
        if (*line == '[') {
            char *end = strrchr(line, ']');
            if (end) *end = 0;
            in = !_stricmp(line + 1, key);
        } else if (in && *line && *line != ';') {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            char *e = eq;
            while (e > line && (e[-1] == ' ' || e[-1] == '\t')) e--;
            *e = 0;
            fn(ctx, line, (float)atof(eq + 1));
        }
    }
    free(s);
}

/* rewrites [key] in shader_params.ini with the parameters that differ from the preset */
static void params_write(const char *key, const ShaderParam *p, int n) {
    char path[MAX_PATH], tmp[MAX_PATH + 8];
    params_path(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    char *s = read_all(path);
    FILE *f = fopen(tmp, "w");
    if (!f) { free(s); ep_log("shader", "cannot write %s", tmp); return; }
    if (s) {                                    /* the other presets' sections, as they were */
        int in = 0;
        char *save = NULL;
        for (char *line = strtok_s(s, "\r\n", &save); line; line = strtok_s(NULL, "\r\n", &save)) {
            if (*line == '[') {
                char sec[MAX_PATH * 2];
                snprintf(sec, sizeof sec, "%s", line + 1);
                char *end = strrchr(sec, ']');
                if (end) *end = 0;
                in = !_stricmp(sec, key);
                if (!in) fprintf(f, "\n");
            }
            if (!in) fprintf(f, "%s\n", line);
        }
        free(s);
    } else {
        fprintf(f, "; Shader parameters changed in the settings menu (Shader page), per preset.\n"
                   "; Delete a section, or use Reset there, to go back to the preset's values.\n");
    }
    int any = 0;
    for (int i = 0; i < n; i++) {
        if (p[i].value == p[i].preset) continue;
        if (!any++) fprintf(f, "\n[%s]\n", key);
        fprintf(f, "%s = %g\n", p[i].name, p[i].value);
    }
    fclose(f);
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) ep_log("shader", "cannot write %s", path);
}

typedef struct { libra_shader_preset_t *preset; ShaderParam *p; int n; } Apply;
static void apply_saved(void *ctx, const char *name, float v) {
    Apply *a = (Apply *)ctx;
    for (int i = 0; i < a->n; i++)
        if (!strcmp(a->p[i].name, name)) {
            if (v < a->p[i].min) v = a->p[i].min;
            if (v > a->p[i].max) v = a->p[i].max;
            a->p[i].value = v;      /* set on the chain once it is built (compile_thread):
                                     * preset_set_param only changes values the preset file sets */
            return;
        }
}

/* the preset's parameters with its own values, then the saved changes applied to it */
static void params_collect(libra_shader_preset_t *preset, const char *key, const char *path, ShaderParam **out, int *count) {
    *out = NULL;
    *count = 0;
    libra_preset_param_list_t list = {0};
    if (!g_lib.preset_get_runtime_params || g_lib.preset_get_runtime_params(preset, &list)) return;
    ShaderParam *p = list.length ? (ShaderParam *)calloc((size_t)list.length, sizeof *p) : NULL;
    int n = 0;
    for (uint64_t i = 0; p && i < list.length; i++) {
        const libra_preset_param_t *q = &list.parameters[i];
        if (!q->name) continue;
        ShaderParam *d = &p[n++];
        snprintf(d->name, sizeof d->name, "%s", q->name);
        snprintf(d->desc, sizeof d->desc, "%s", q->description ? q->description : q->name);
        d->min = q->minimum; d->max = q->maximum; d->step = q->step;
        /* initial is the preset's value when it sets one, else the #pragma default
         * (preset_get_param reports success without writing for the ones it does
         * not set). A preset may go outside the pragma's range (glow_str 0, min
         * 0.0001): the range is widened to keep its value. */
        d->preset = q->initial;
        if (d->preset < d->min) d->min = d->preset;
        if (d->preset > d->max) d->max = d->preset;
        d->value = d->preset;
    }
    g_lib.preset_free_runtime_params(list);
    if (p) params_sort(p, n, path);
    Apply a = {preset, p, n};
    params_read(key, apply_saved, &a);
    *out = p;
    *count = n;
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
    int hdr, failed, alpha, mbz, mbz_bg, bg_b0, bg_blur0, window;
    LONG gen;
    ShaderParam *params;                /* the preset's parameters (the Shader page) */
    int nparams;
    char key[MAX_PATH * 2];             /* the [Video] shader value it was built from */
} Built;
static SRWLOCK g_next_lock = SRWLOCK_INIT;
static Built g_next;
static volatile LONG g_next_set;        /* g_next waits for the presenting thread */
static volatile LONG g_gen;             /* the newest request */
static volatile LONG g_compiling;       /* compile threads running */
static volatile LONG g_failed;          /* the current choice failed to load (the menu says so) */
static ID3D11Device *g_device;
static SRWLOCK g_lib_lock = SRWLOCK_INIT;
/* the installed chain's parameters: the presenting thread only (install, the menu) */
static ShaderParam *g_params;
static int g_nparams;
static char g_params_key[MAX_PATH * 2];
static int g_lib_tried;

static void built_free(Built *b) {
    if (b->setup) { ID3D11CommandList_Release(b->setup); b->setup = NULL; }
    if (b->chain) { g_lib.d3d11_filter_chain_free(&b->chain); b->chain = NULL; }
    free(b->params); b->params = NULL; b->nparams = 0;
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

typedef struct { LONG gen; char name[MAX_PATH * 2]; char bg[MAX_PATH * 2]; int bg_b0, bg_blur0; } Request;

/* a Mega Bezel preset: its path, or its text, names Mega_Bezel */
static int preset_is_mega_bezel(const char *path) {
    if (strstr(path, "Mega_Bezel")) return 1;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "Mega_Bezel") != NULL;
}

/* %TEMP%\eternal-poison-bg-<pid>-<gen>.slangp: path with bg as its BackgroundImage
 * (absolute paths, forward slashes). 1: written to out. */
static int write_bg_wrapper(const char *path, const char *bg, LONG gen, char *out, size_t outn) {
    char tmp[MAX_PATH];
    if (!GetTempPathA(sizeof tmp, tmp)) strcpy(tmp, ".\\");
    snprintf(out, outn, "%seternal-poison-bg-%lu-%ld.slangp", tmp, GetCurrentProcessId(), (long)gen);
    char ref[MAX_PATH * 2], pic[MAX_PATH * 2];
    snprintf(ref, sizeof ref, "%s", path);
    snprintf(pic, sizeof pic, "%s", bg);
    for (char *c = ref; *c; c++) if (*c == '\\') *c = '/';
    for (char *c = pic; *c; c++) if (*c == '\\') *c = '/';
    FILE *f = fopen(out, "wb");
    if (!f) { ep_log("shader", "cannot write %s: Mega Bezel keeps its own background", out); return 0; }
    fprintf(f, "# made by the program for one compile ([Video] background in a Mega Bezel preset)\n"
               "#reference \"%s\"\nBackgroundImage = \"%s\"\nBackgroundImage_mipmap = 1\n", ref, pic);
    fclose(f);
    return 1;
}

static DWORD WINAPI compile_thread(LPVOID arg) {
    tc_thread(TC_SHADER, "shader compile");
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
    b.alpha = preset_transparent(path);
    if (rq->bg[0] && !b.alpha && preset_is_mega_bezel(path)) {
        char wrapper[MAX_PATH * 2];
        if (write_bg_wrapper(path, rq->bg, rq->gen, wrapper, sizeof wrapper)) {
            err = g_lib.preset_create(wrapper, &preset);
            DeleteFileA(wrapper);
            if (err) { log_error("Mega Bezel with [Video] background", err); preset = NULL; }
            else {
                b.mbz_bg = 1; b.bg_b0 = rq->bg_b0; b.bg_blur0 = rq->bg_blur0;
                ep_log("shader", "Mega Bezel background: %s (brightness %d, blur %d in it)", rq->bg, rq->bg_b0,
                       rq->bg_blur0);
            }
        }
    }
    if (!preset) {
        err = g_lib.preset_create(path, &preset);
        if (err) { log_error(path, err); goto done; }
    }
    snprintf(b.key, sizeof b.key, "%s", name);
    params_collect(&preset, name, path, &b.params, &b.nparams);
    b.window = preset_is_mega_bezel(path);  /* draws the TV around the picture: the whole window */
    for (int i = 0; i < b.nparams; i++)
        if (!strcmp(b.params[i].name, "HSM_BG_BRIGHTNESS")) b.mbz = 1;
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
    /* [Video] shader_cache (owner 2026-12-08: optional, off by default): librashader's
     * cache lives in %LOCALAPPDATA%\librashader, a fixed place (no setting moves it).
     * Off under RecompLauncher (RECOMPLAUNCHER=1): a game it manages writes only in its
     * own folder (docs/RECOMPLAUNCHER.md) */
    const char *rl = getenv("RECOMPLAUNCHER");
    opt.disable_cache = !config_bool("Video", "shader_cache") || (rl && !strcmp(rl, "1"));
    err = g_lib.d3d11_filter_chain_create_deferred(&preset, g_device, dc, &opt, &b.chain);
    if (err) { log_error("compiling the shader", err); b.chain = NULL; free(b.params); b.params = NULL; b.nparams = 0; goto done; }
    ID3D11DeviceContext_FinishCommandList(dc, FALSE, &b.setup);
    for (int i = 0; i < b.nparams; i++)         /* the saved changes (shader_params.ini) */
        if (b.params[i].value != b.params[i].preset) {
            libra_error_t pe = g_lib.d3d11_filter_chain_set_param(&b.chain, b.params[i].name, b.params[i].value);
            if (pe) log_error(b.params[i].name, pe);
            else ep_log("shader", "%s = %g (shader_params.ini; the preset has %g)", b.params[i].name, b.params[i].value,
                        b.params[i].preset);
        }
    b.failed = 0;
    ep_log("shader", "%s ready (%.1f s to compile, in the background%s)", path, (GetTickCount64() - t0) / 1000.0,
           opt.disable_cache ? "" : ", shader cache on");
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
    AcquireSRWLockExclusive(&g_feed_lock);
    if (g_feed_set) {           /* the presenter's own picture (blurred, darkened) */
        snprintf(rq->bg, sizeof rq->bg, "%s", g_feed);
        rq->bg_b0 = g_feed_b; rq->bg_blur0 = g_feed_blur;
    } else {                    /* not drawn yet (start-up): the file as it is, previewed */
        const char *bg = config_str("Video", "background");
        if (bg && *bg) {
            if (bg[0] == '\\' || bg[0] == '/' || (bg[0] && bg[1] == ':')) {
                snprintf(rq->bg, sizeof rq->bg, "%s", bg);
            } else {
                char dir[MAX_PATH];
                DWORD len = GetModuleFileNameA(NULL, dir, sizeof dir);
                char *slash = len ? strrchr(dir, '\\') : NULL;
                if (slash) *slash = 0; else strcpy(dir, ".");
                snprintf(rq->bg, sizeof rq->bg, "%s\\%s", dir, bg);
            }
            if (GetFileAttributesA(rq->bg) == INVALID_FILE_ATTRIBUTES) rq->bg[0] = 0;
        }
        rq->bg_b0 = 100; rq->bg_blur0 = 0;
    }
    snprintf(g_req_bg, sizeof g_req_bg, "%s", rq->bg);
    g_req_b = rq->bg_b0; g_req_blur = rq->bg_blur0;
    ReleaseSRWLockExclusive(&g_feed_lock);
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
    g_preset_alpha = b.alpha;
    g_window = b.chain && b.window;
    g_mbz = b.chain && b.mbz;
    g_mbz_bg = g_mbz && b.mbz_bg;
    g_mbz_b0 = b.bg_b0; g_mbz_blur0 = b.bg_blur0;
    g_mbz_applied[0] = g_mbz_applied[1] = -1;
    free(g_params);
    g_params = b.chain ? b.params : NULL;
    g_nparams = b.chain ? b.nparams : 0;
    if (!b.chain) free(b.params);
    /* the frame count starts over only for another preset: a recompile of the same one (Mega
     * Bezel taking the blurred background a moment after start) goes on counting, or Mega
     * Bezel showed its start-up logo a second time (owner, 2026-12-12) */
    if (strcmp(g_params_key, b.key) != 0) g_frames = 0;
    snprintf(g_params_key, sizeof g_params_key, "%s", b.key);
    g_state = b.chain ? 1 : -1;
}

/* The chain draws into a texture of exactly the picture's size, copied into
 * place, whenever the picture is smaller than the target: librashader gives the
 * final pass the whole target's size as OutputSize, not the viewport's, so masks
 * and scanlines were laid out for the window (4:3 picture in a 16:9 window: the
 * mask stretched by 4/3, a 2-pixel mask drawn every 3, and at 4K a green band
 * where rounding flipped it; owner, 2026-12-08). RetroArch's OutputSize is the
 * picture's size. */
static ID3D11Texture2D *g_pic_tex;
static ID3D11RenderTargetView *g_pic_rtv;
static ID3D11ShaderResourceView *g_pic_srv;     /* for blending it in (preset_transparent) */
static UINT g_pic_tw, g_pic_th;
static DXGI_FORMAT g_pic_fmt;

static ID3D11RenderTargetView *picture_target(ID3D11Device *dev, ID3D11Texture2D *dst, UINT w, UINT h) {
    D3D11_TEXTURE2D_DESC d;
    ID3D11Texture2D_GetDesc(dst, &d);
    if (g_pic_rtv && g_pic_tw == w && g_pic_th == h && g_pic_fmt == d.Format) return g_pic_rtv;
    if (g_pic_rtv) { ID3D11RenderTargetView_Release(g_pic_rtv); g_pic_rtv = NULL; }
    if (g_pic_srv) { ID3D11ShaderResourceView_Release(g_pic_srv); g_pic_srv = NULL; }
    if (g_pic_tex) { ID3D11Texture2D_Release(g_pic_tex); g_pic_tex = NULL; }
    D3D11_TEXTURE2D_DESC t = {0};
    t.Width = w; t.Height = h; t.MipLevels = 1; t.ArraySize = 1;
    t.Format = d.Format;                    /* the same format: CopySubresourceRegion needs it */
    t.SampleDesc.Count = 1;
    t.Usage = D3D11_USAGE_DEFAULT;
    t.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &t, NULL, &g_pic_tex)) ||
        FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)g_pic_tex, NULL, &g_pic_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)g_pic_tex, NULL, &g_pic_srv))) {
        if (g_pic_rtv) { ID3D11RenderTargetView_Release(g_pic_rtv); g_pic_rtv = NULL; }
        if (g_pic_tex) { ID3D11Texture2D_Release(g_pic_tex); g_pic_tex = NULL; }
        g_pic_rtv = NULL;
        return NULL;
    }
    g_pic_tw = w; g_pic_th = h; g_pic_fmt = d.Format;
    return g_pic_rtv;
}

/* EP_SHADER_TIME=N: the GPU time of the whole chain, average and highest of every 120 frames
 * (after the first 60), in game.log. Read three frames later. The chain is drawn N times a
 * frame and the time divided: an idle card lowers its clock, and one drawing then measured
 * anything from 0.2 to 2.6 ms (2026-12-16). Enough N for several ms a frame. */
static struct { ID3D11Query *dis, *t0, *t1; int used; } g_time_q[4];
static int g_time_on = -1;

static void shader_time(ID3D11Device *dev, ID3D11DeviceContext *ctx, int end) {
    static int cur, n, skip = 60;
    static double sum, top;
    if (g_time_on < 0) {
        const char *e = getenv("EP_SHADER_TIME");
        g_time_on = e ? atoi(e) : 0;
        D3D11_QUERY_DESC d = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, t = {D3D11_QUERY_TIMESTAMP, 0};
        for (int i = 0; g_time_on && i < 4; i++)
            if (FAILED(ID3D11Device_CreateQuery(dev, &d, &g_time_q[i].dis)) ||
                FAILED(ID3D11Device_CreateQuery(dev, &t, &g_time_q[i].t0)) ||
                FAILED(ID3D11Device_CreateQuery(dev, &t, &g_time_q[i].t1)))
                g_time_on = 0;
    }
    if (!g_time_on) return;
    if (end) {
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)g_time_q[cur].t1);
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)g_time_q[cur].dis);
        g_time_q[cur].used = 1;
        cur = (cur + 1) % 4;
        return;
    }
    if (g_time_q[cur].used) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj = {0};
        UINT64 a = 0, b = 0;
        while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)g_time_q[cur].dis, &dj, sizeof dj, 0) == S_FALSE) {}
        while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)g_time_q[cur].t0, &a, sizeof a, 0) == S_FALSE) {}
        while (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)g_time_q[cur].t1, &b, sizeof b, 0) == S_FALSE) {}
        g_time_q[cur].used = 0;
        if (skip > 0) skip--;
        else if (!dj.Disjoint && dj.Frequency && b > a) {
            double ms = (double)(b - a) * 1000.0 / (double)dj.Frequency / g_time_on;
            sum += ms;
            if (ms > top) top = ms;
            if (++n == 120) {
                ep_log("shader", "GPU time %.3f ms a frame, highest %.3f", sum / n, top);
                n = 0; sum = top = 0;
            }
        }
    }
    ID3D11DeviceContext_Begin(ctx, (ID3D11Asynchronous *)g_time_q[cur].dis);
    ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)g_time_q[cur].t0);
}

int shaders_draw(void *dev, void *ctx, void *src_srv, int src_w, int src_h, void *dst_rtv, int x, int y, int w,
                 int h, int hdr10, float paper_white_nits) {
    if (g_next_set) install((ID3D11DeviceContext *)ctx);
    if (g_state != 1 || g_bypass || !src_srv || w <= 0 || h <= 0) return 0;
    (void)src_w; (void)src_h;
    ID3D11Resource *dst_res = NULL;
    ID3D11View_GetResource((ID3D11View *)dst_rtv, &dst_res);
    ID3D11Texture2D *dst = (ID3D11Texture2D *)dst_res;
    D3D11_TEXTURE2D_DESC dd = {0};
    if (dst) ID3D11Texture2D_GetDesc(dst, &dd);
    ID3D11RenderTargetView *target = (ID3D11RenderTargetView *)dst_rtv;
    if (g_mbz_bg) {     /* the sliders, previewed until its picture has them (see g_mbz) */
        int v[2] = {(int)config_num("Video", "background_brightness", 0, 100),
                    (int)config_num("Video", "background_blur", 0, 100)};
        if (v[0] != g_mbz_applied[0] || v[1] != g_mbz_applied[1]) {
            /* its brightness works on linear light (before its gamma): a share of the
             * shown value is that share ^2.2 there (measured: 50 -> 28.4 against our 28.5) */
            float rel = g_mbz_b0 > 0 ? v[0] / (float)g_mbz_b0 : (v[0] > 0 ? 4.0f : 1.0f);
            float bright = 100.0f * powf(rel, 2.2f);
            if (bright > 200.0f) bright = 200.0f;
            /* its mipmap bias: 0 sharp .. 5 (a level 32 times coarser), about our range */
            float bias = v[1] > g_mbz_blur0 ? (v[1] - g_mbz_blur0) / 100.0f * 5.0f : 0.0f;
            g_lib.d3d11_filter_chain_set_param(&g_chain, "HSM_BG_BRIGHTNESS", bright);
            g_lib.d3d11_filter_chain_set_param(&g_chain, "HSM_BG_MIPMAPPING_BLEND_BIAS", bias);
            /* POTATO: ours is a whole picture, under the screen (no effect on others) */
            g_lib.d3d11_filter_chain_set_param(&g_chain, "HSM_POTATO_SHOW_BG_OVER_SCREEN", 0.0f);
            g_mbz_applied[0] = v[0]; g_mbz_applied[1] = v[1];
        }
    }
    int alpha = g_preset_alpha && !hdr10;
    int copy = 0;
    /* a transparent-outside preset always draws into its own texture, to be blended over the
     * background (also when the picture fills the window: the corners outside its curve) */
    if (dst && (alpha || x != 0 || y != 0 || (UINT)w != dd.Width || (UINT)h != dd.Height) && x >= 0 && y >= 0 &&
        (UINT)(x + w) <= dd.Width && (UINT)(y + h) <= dd.Height) {
        ID3D11RenderTargetView *pic = picture_target((ID3D11Device *)dev, dst, (UINT)w, (UINT)h);
        if (pic) { target = pic; copy = 1; }
    }
    libra_viewport_t vp = {copy ? 0.0f : (float)x, copy ? 0.0f : (float)y, (uint32_t)w, (uint32_t)h};
    frame_d3d11_opt_t fo = {0};
    fo.version = LIBRASHADER_CURRENT_VERSION;
    fo.total_subframes = 1;
    fo.current_subframe = 1;
    fo.frames_per_second = 59.94f;
    if (hdr10 && g_preset_hdr) { /* the preset's HDRMode uniform: it writes HDR10 itself */
        fo.color_space = LIBRA_COLOR_SPACE_HDR10;
        fo.brightness_nits = paper_white_nits;
    }
    shader_time((ID3D11Device *)dev, (ID3D11DeviceContext *)ctx, 0);
    libra_error_t err = g_lib.d3d11_filter_chain_frame(&g_chain, (ID3D11DeviceContext *)ctx, g_frames++,
                                                       (ID3D11ShaderResourceView *)src_srv,
                                                       target, &vp, NULL, &fo);
    for (int i = 1; i < g_time_on && !err; i++)
        err = g_lib.d3d11_filter_chain_frame(&g_chain, (ID3D11DeviceContext *)ctx, g_frames++,
                                             (ID3D11ShaderResourceView *)src_srv, target, &vp, NULL, &fo);
    shader_time((ID3D11Device *)dev, (ID3D11DeviceContext *)ctx, 1);
    int blend = 0;                      /* 2: the caller blends shaders_picture_srv() in */
    if (!err && copy && alpha && g_pic_srv) blend = 1;
    else if (!err && copy)
        ID3D11DeviceContext_CopySubresourceRegion((ID3D11DeviceContext *)ctx, dst_res, 0, (UINT)x, (UINT)y, 0,
                                                  (ID3D11Resource *)g_pic_tex, 0, NULL);
    if (dst_res) ID3D11Resource_Release(dst_res);
    if (err) {
        log_error("drawing with the shader (turned off)", err);
        g_lib.d3d11_filter_chain_free(&g_chain);
        g_chain = NULL;
        free(g_params); g_params = NULL; g_nparams = 0;
        g_failed = 1;
        g_state = -1;
        return 0;
    }
    return blend ? 2 : 1;
}

void *shaders_picture_srv(void) { return g_pic_srv; }

int shaders_transparent(void) { return g_state == 1 && g_preset_alpha; }
int shaders_whole_window(void) { return g_state == 1 && g_window; }
int shaders_takes_background(void) { return g_state == 1 && g_mbz; }

/* the presenter's [Video] background as Mega Bezel should have it (a file, and the
 * brightness and blur already in it; "" for none): compiled in when it differs from
 * what the last compile was asked for */
void shaders_feed_background(const char *path, int bright, int blur) {
    AcquireSRWLockExclusive(&g_feed_lock);
    g_feed_set = 1;
    snprintf(g_feed, sizeof g_feed, "%s", path);
    g_feed_b = bright; g_feed_blur = blur;
    int same = !strcmp(g_req_bg, g_feed) && (!g_feed[0] || (g_req_b == bright && g_req_blur == blur));
    ReleaseSRWLockExclusive(&g_feed_lock);
    if (!same && g_device && g_state > 0 && g_mbz) shaders_reload();
}

/* ---- the menu's Shader page (on the presenting thread, as shaders_draw) ---- */
int shaders_param_count(void) { return g_state == 1 ? g_nparams : 0; }
const char *shaders_param_preset(void) { return g_state == 1 ? g_params_key : ""; }

int shaders_param_info(int i, const char **name, const char **desc, float *value, float *preset, float *min,
                       float *max, float *step) {
    if (g_state != 1 || i < 0 || i >= g_nparams) return 0;
    const ShaderParam *p = &g_params[i];
    if (name) *name = p->name;
    if (desc) *desc = p->desc;
    if (value) *value = p->value;
    if (preset) *preset = p->preset;
    if (min) *min = p->min;
    if (max) *max = p->max;
    if (step) *step = p->step;
    return 1;
}

void shaders_param_set(int i, float v, int save) {
    if (g_state != 1 || !g_chain || i < 0 || i >= g_nparams) return;
    ShaderParam *p = &g_params[i];
    if (v < p->min) v = p->min;
    if (v > p->max) v = p->max;
    if (v != p->value) {
        p->value = v;
        libra_error_t err = g_lib.d3d11_filter_chain_set_param(&g_chain, p->name, v);
        if (err) log_error(p->name, err);
    }
    if (save) params_write(g_params_key, g_params, g_nparams);
}

void shaders_param_reset_all(void) {
    if (g_state != 1 || !g_chain) return;
    for (int i = 0; i < g_nparams; i++) shaders_param_set(i, g_params[i].preset, 0);
    params_write(g_params_key, g_params, g_nparams);
    ep_log("shader", "parameters of %s back to the preset's", g_params_key);
}
