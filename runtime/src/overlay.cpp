/* The settings menu: an in-game overlay (Dear ImGui) over the paused game.
 *
 * F1 or Esc, or Back + Start on the controller, open and close it. While it is
 * open the game is paused (gfx.c gfx_overlay_loop: the game clock stops, the
 * audio is silent) and the last picture stays on screen under the menu.
 * Pages: Controls (remap the controller and the keyboard: controls.c),
 * General, Video, Audio (the game.ini options: config.c), Shader (the running
 * preset's parameters: shaders.c, shader_params.ini). Changes are written
 * to game.ini at once; the ones marked "after restart" take effect at the next
 * start. Controller navigation: d-pad / stick, A to choose, B back, LB/RB pages.
 *
 * The only C++ file of the runtime (ImGui is C++); everything here is reached
 * through the C functions in overlay.h. Game-neutral apart from the option hints
 * below (which settings are lists, sliders, live or after restart).
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <xinput.h>
#include "host_pad.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>
#include "imgui.h"
#include "imgui_internal.h"      /* SetKeyOwner: a highlighted slider keeps Left / Right */
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include <shellapi.h>

extern "C" {
#include "runtime.h"
#include "controls.h"
#include "overlay.h"
#include "shaders.h"
#include "game_info.h"
#include "perf_hud.h"
int gs_gpu_hw_on(void);                     /* gs/gs_gpu.h */
void audio_set_volume(int level);
void audio_menu_sound(int prog);            /* audio.c: the game's own menu sounds */
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static int g_ready;
static volatile int g_open;
static int g_tab, g_tab_request = -1;
/* the menu drawn inside the picture (overlay_draw_in_picture): next frame's request, and
 * the last frame's mapping for the mouse: the picture's place in the window, its layout size */
static bool g_pic_next, g_in_pic;
static int g_pic_lw, g_pic_lh;
static float g_pic_wx, g_pic_wy, g_pic_ww = 1, g_pic_wh = 1;
/* the game's menu sounds (audio_menu_sound): 2 cursor, 1 confirm, 3 cancel; the one to
 * play this frame (the strongest wins: cancel, confirm, cursor), see menu_sounds */
enum { SND_NONE, SND_CONFIRM, SND_CURSOR, SND_CANCEL };
static int g_sound;
static double g_sound_quiet;           /* no cursor sound before this time (ImGui::GetTime) */
static void sound_request(int s) {
    static const int rank[4] = {0, 2, 1, 3};
    if (rank[s] > rank[g_sound]) g_sound = s;
}
static bool g_restart_note;
static bool g_focus_once;           /* focus the menu on its first frame only: focusing it every frame closes popups (dropdowns, the quit question) */
static std::string g_help;          /* help text of the focused setting */

/* remapping: waiting for a button / key */
static int g_cap_row = -1, g_cap_pad;   /* row; 1 = controller, 0 = keyboard */
static ULONGLONG g_cap_t0;
static int g_cap_armed;                 /* the controller was seen with no button down */
static volatile int g_cap_vk;           /* key from the window procedure */

/* ---- option hints ---------------------------------------------------------- */
enum { K_TEXT, K_BOOL, K_LIST, K_INT, K_FLOAT, K_SHADER, K_BACKGROUND, K_HIDDEN };
struct Hint { const char *section, *key; int kind; const char *list; double lo, hi; bool live; const char *label;
              const char *tag = nullptr;   /* a short grey note after the label */
              int step = 0; };             /* K_INT: values in steps of this (0: 1, or 1% of a range over 100) */
static const Hint k_hints[] = {
    {"General", "iso", K_TEXT, NULL, 0, 0, false, "Disc image"},
    {"General", "data", K_TEXT, NULL, 0, 0, false, "Extracted game files"},
    {"General", "saves", K_HIDDEN, NULL, 0, 0, false, NULL},
    {"General", "skip_logos", K_BOOL, NULL, 0, 0, false, "Skip the logos at start"},
    {"General", "fast_memory_card", K_BOOL, NULL, 0, 0, true, "Short memory card screens"},
    {"General", "fast_dialog", K_BOOL, NULL, 0, 0, true, "Faster conversations"},
    {"General", "fast_forward_speed", K_FLOAT, NULL, 1.5, 8, true, "Fast forward speed"},
    {"General", "in_background", K_LIST, "pause\0mute\0run\0", 0, 0, true, "When another window is in front"},
    {"General", "save_backups", K_INT, NULL, 0, 30, false, "Save backups to keep"},
    {"Audio", "volume", K_INT, NULL, 0, 10, true, "Volume"},
    {"Video", "renderer", K_LIST, "gpu=GPU (exact)\0hardware=GPU (fast)\0software=Software (CPU)\0", 0, 0, false, "Renderer"},
    {"Video", "fullscreen", K_BOOL, NULL, 0, 0, false, "Start in fullscreen"},
    {"Video", "scale", K_LIST, "stretch=Stretch (4:3)\0" "stretch_aspect=Stretch (keep aspect ratio)\0" "integer=Integer Scaling\0", 0, 0, true, "Picture size"},
    {"Video", "widescreen", K_BOOL, NULL, 0, 0, false, "Widescreen (16:9)"},
    {"Video", "button_prompts", K_LIST,
     "auto=Auto (from the controller)\0original=Original (PS2)\0nintendo=Nintendo\0playstation=PlayStation\0xbox=Xbox\0",
     0, 0, true, "Button prompts"},
    {"Video", "resolution_scale", K_LIST,
     "1=Native (640x448)\0" "2=2x (1280x896, ~720p)\0" "3=3x (1920x1344, ~1080p)\0" "4=4x (2560x1792, ~1440p)\0"
     "5=5x (3200x2240)\0" "6=6x (3840x2688, ~4K)\0", 0, 0, true, "Internal resolution"},
    {"Video", "flicker_filter", K_BOOL, NULL, 0, 0, true, "Original anti-flicker filter (softer)"},
    {"Video", "show_fps", K_LIST, "false=Off\0" "true=FPS\0" "detailed=Detailed (frame times, for odd moments)\0", 0, 0, true,
     "Performance overlay"},
    {"Video", "vsync", K_BOOL, NULL, 0, 0, false, "Vsync"},
    {"Video", "smooth", K_BOOL, NULL, 0, 0, true, "Smooth scaling"},
    {"Video", "background", K_BACKGROUND, NULL, 0, 0, true, "Background"},
    {"Video", "background_brightness", K_INT, NULL, 0, 100, true, "Background brightness (%)"},
    {"Video", "background_blur", K_INT, NULL, 0, 100, true, "Background blur"},
    {"Video", "shader", K_SHADER, NULL, 0, 0, true, "Shader"},
    {"Video", "shader_cache", K_BOOL, NULL, 0, 0, true, "Shader cache", "(Recommended ON)"},
    {"Video", "hdr", K_LIST, "auto\0off\0on\0", 0, 0, true, "HDR"},
    {"Video", "hdr_brightness", K_INT, NULL, 80, 480, true, "HDR brightness (nits)", nullptr, 5},
    {"Video", "hdr_peak", K_INT, NULL, 80, 10000, true, "HDR peak highlights (nits)", nullptr, 5},
    {"Video", "hdr_saturation", K_FLOAT, NULL, 0.5, 2, true, "HDR saturation"},
    {"Video", "graphics_thread", K_BOOL, NULL, 0, 0, false, "Graphics on its own core"},
    {"Video", "frame_skip", K_BOOL, NULL, 0, 0, false, "Frame skip"},
};
static const Hint *hint_of(const char *sec, const char *key) {
    for (const Hint &h : k_hints) if (!_stricmp(h.section, sec) && !_stricmp(h.key, key)) return &h;
    return NULL;
}

/* presets for the shader list: shaders/list.txt, "path=name" */
static std::vector<std::string> g_presets;
/* [Video] background choices: the pictures in shaders/eternal-poison/backgrounds
 * (tools/bezel_bg.py), "path=name" */
static std::vector<std::string> g_backgrounds;
static void scan_dir(const std::string &base, const std::string &rel) {
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA((base + rel + "*.slangp").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do g_presets.push_back(rel + fd.cFileName); while (FindNextFileA(h, &fd));
    FindClose(h);
}
static void scan_presets(void) {
    char dir[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, dir, sizeof dir);
    char *slash = n ? strrchr(dir, '\\') : NULL;
    if (slash) *slash = 0;
    std::string base = std::string(dir) + "\\shaders\\";
    g_presets.clear();
    g_presets.push_back("");
    /* shaders/list.txt (config/shader_list.txt, put there by tools/shader_pack.py):
     * "name | preset" lines, the menu's names and order; without it, the presets in
     * shaders/eternal-poison by file name */
    if (FILE *f = fopen((base + "list.txt").c_str(), "r")) {
        char line[512];
        auto trim = [](std::string t) {
            while (!t.empty() && isspace((unsigned char)t.back())) t.pop_back();
            while (!t.empty() && isspace((unsigned char)t[0])) t.erase(0, 1);
            return t;
        };
        while (fgets(line, sizeof line, f)) {
            std::string l = line;
            size_t bar = l.find('|');
            if (l.empty() || l[0] == '#' || bar == std::string::npos) continue;
            std::string name = trim(l.substr(0, bar)), preset = trim(l.substr(bar + 1));
            if (!preset.empty()) g_presets.push_back(preset + "=" + name);
        }
        fclose(f);
    }
    if (g_presets.size() == 1) scan_dir(base, "eternal-poison\\");
    for (std::string &p : g_presets)
        for (char &c : p) if (c == '\\') c = '/';
    g_backgrounds.clear();
    g_backgrounds.push_back("");
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA((base + "eternal-poison\\backgrounds\\*.png").c_str(), &fd);
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            std::string name = fd.cFileName;
            std::string label = name.substr(0, name.size() - 4);      /* "town-gate" -> "Town gate" */
            for (char &c : label) if (c == '-' || c == '_') c = ' ';
            if (!label.empty()) label[0] = (char)toupper((unsigned char)label[0]);
            g_backgrounds.push_back("shaders/eternal-poison/backgrounds/" + name + "=" + label);
        } while (FindNextFileA(fh, &fd));
        FindClose(fh);
    }
}

/* ---- C interface ----------------------------------------------------------- */
extern "C" int overlay_init(void *hwnd, void *dev, void *ctx) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;                       /* no imgui.ini: nothing to keep */
    io.LogFilename = NULL;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    char font[MAX_PATH];
    GetWindowsDirectoryA(font, MAX_PATH);
    strcat(font, "\\Fonts\\segoeui.ttf");
    if (GetFileAttributesA(font) != INVALID_FILE_ATTRIBUTES) io.Fonts->AddFontFromFileTTF(font);
    ImGuiStyle &st = ImGui::GetStyle();
    ImGui::StyleColorsDark();
    st.WindowRounding = 6; st.FrameRounding = 4; st.TabRounding = 4; st.GrabRounding = 4;
    st.WindowPadding = ImVec2(18, 14); st.ItemSpacing = ImVec2(12, 8); st.FramePadding = ImVec2(10, 5);
    ImVec4 *c = st.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.05f, 0.05f, 0.94f);
    c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBg] = ImVec4(0.25f, 0.08f, 0.08f, 1);
    c[ImGuiCol_Tab] = ImVec4(0.22f, 0.10f, 0.10f, 1);
    c[ImGuiCol_TabSelected] = ImVec4(0.50f, 0.16f, 0.14f, 1);
    c[ImGuiCol_TabHovered] = ImVec4(0.62f, 0.22f, 0.18f, 1);
    c[ImGuiCol_Button] = ImVec4(0.30f, 0.12f, 0.11f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.55f, 0.20f, 0.17f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(0.70f, 0.26f, 0.20f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.18f, 0.10f, 0.10f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.32f, 0.14f, 0.13f, 1);
    c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = ImVec4(0.95f, 0.65f, 0.35f, 1);
    c[ImGuiCol_Header] = ImVec4(0.30f, 0.12f, 0.11f, 1);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.55f, 0.20f, 0.17f, 1);
    c[ImGuiCol_NavCursor] = ImVec4(1.0f, 0.75f, 0.40f, 1);
    if (!ImGui_ImplWin32_Init(hwnd) || !ImGui_ImplDX11_Init((ID3D11Device *)dev, (ID3D11DeviceContext *)ctx)) {
        ep_log("overlay", "ImGui set-up failed: no settings menu");
        return 0;
    }
    g_ready = 1;
    ep_log("overlay", "settings menu ready (F1, Esc or Back + Start)");
    return 1;
}

extern "C" int overlay_active(void) { return g_open; }

/* the FPS counter ([Video] show_fps, live: read again when a setting changes, e.g.
 * by its hotkey [Controls] key_fps_counter, and twice a second) */
static int fps_wanted(void) { return perf_level(); }     /* 1 the counter, 2 detailed (perf_hud.c) */

/* a short note in the top-right corner ("Screenshot saved", "Paused") */
static char g_toast[64];
static ULONGLONG g_toast_until;
extern "C" void overlay_toast(const char *text, double seconds) {
    if (!text) { g_toast_until = 0; return; }
    snprintf(g_toast, sizeof g_toast, "%s", text);
    g_toast_until = GetTickCount64() + (ULONGLONG)(seconds * 1000);
}
static bool toast_on(void) { return g_toast_until && GetTickCount64() < g_toast_until; }

extern "C" int overlay_visible(void) { return g_ready && (g_open || fps_wanted() || toast_on()); }

/* the frames shown per second (gfx.c fps_counter, the last full second), in the
 * top-left corner: white with a dark outline, readable on any picture; yellow
 * below 58, red below 45; ">>" in fast forward (per real second there) */
extern "C" volatile float g_fps_shown;      /* gfx.c */
extern "C" int fast_forward_active(void);
static void draw_fps(int width, int height) {
    float fps = g_fps_shown;
    char text[32];
    snprintf(text, sizeof text, fast_forward_active() ? "%.0f FPS >>" : "%.0f FPS", fps);
    float fs = height / 30.0f;
    if (fs < 14) fs = 14;
    if (fs > 40) fs = 40;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 p(fs * 0.6f, fs * 0.4f);
    ImU32 col = fps >= 58 || fast_forward_active() ? IM_COL32(255, 255, 255, 255)
              : fps >= 45 ? IM_COL32(255, 220, 90, 255) : IM_COL32(255, 90, 80, 255);
    float o = fs / 14;
    if (o < 1) o = 1;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            if (dx || dy) dl->AddText(NULL, fs, ImVec2(p.x + dx * o, p.y + dy * o), IM_COL32(0, 0, 0, 220), text);
    dl->AddText(NULL, fs, p, col, text);
    (void)width;
}

/* the detailed overlay ([Video] show_fps = detailed, perf_hud.h): numbers and a frame-time
 * graph in the top-right corner, on a dark panel */
static void perf_text(ImDrawList *dl, float fs, ImVec2 &p, ImU32 col, const char *fmt, ...) {
    char t[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    dl->AddText(NULL, fs, p, col, t);
    p.y += fs * 1.15f;
}
static float g_perf_panel_bottom;      /* a note goes below the panel */
static void draw_perf(int width, int height) {
    static PerfView v;
    perf_view(&v);
    float fs = height / 50.0f;
    if (fs < 12) fs = 12;
    if (fs > 26) fs = 26;
    float pw = fs * 25.0f, gh = fs * 5.0f, pad = fs * 0.5f;
    int lines = 7;
    float ph = pad * 2 + lines * fs * 1.15f + gh + fs * 1.4f;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 o(width - pw - fs * 0.6f, fs * 0.4f);
    dl->AddRectFilled(o, ImVec2(o.x + pw, o.y + ph), IM_COL32(0, 0, 0, 170), fs * 0.3f);
    g_perf_panel_bottom = o.y + ph;
    ImVec2 p(o.x + pad, o.y + pad);
    const ImU32 white = IM_COL32(235, 235, 235, 255), grey = IM_COL32(160, 160, 160, 255);
    const ImU32 c_frame = IM_COL32(80, 180, 255, 255), c_game = IM_COL32(90, 220, 90, 255);
    ImU32 fcol = v.fps_shown >= 58 || fast_forward_active() ? white : v.fps_shown >= 45 ? IM_COL32(255, 220, 90, 255)
                                                                                          : IM_COL32(255, 90, 80, 255);
    perf_text(dl, fs, p, fcol, "%.0f FPS   game %.0f   VPS %.0f   speed %.0f%%", v.fps_shown, v.fps_game, v.vps, v.speed);
    perf_text(dl, fs, p, grey, "%s", v.renderer);
    perf_text(dl, fs, p, c_frame, "frame %.1f ms  (min %.1f, max %.1f)", v.frame_avg, v.frame_min, v.frame_max);
    {
        char g[96] = "", *q = g;
        static const char *const nm[6] = {"1", "2", "3", "4", "5", "6+"};
        for (int k = 0; k < 6; k++)
            if (v.gaps[k]) q += snprintf(q, sizeof g - (q - g), "%s%sv x%d", q == g ? "" : ", ", nm[k], v.gaps[k]);
        perf_text(dl, fs, p, c_game, "game frames: %s", g[0] ? g : "none");
    }
    perf_text(dl, fs, p, white, "game thread: game %.1f  graphics %.1f  present %.1f  idle %.1f ms", v.game_ms_avg,
              v.gfx_ms + v.wait_ms, v.present_ms, v.idle_ms);
    {
        char gpu[32];
        if (v.gpu) snprintf(gpu, sizeof gpu, "%.1f ms", v.gpu_ms); else snprintf(gpu, sizeof gpu, "-");
        if (v.async) perf_text(dl, fs, p, white, "graphics thread %.1f ms   GPU %s", v.feed_ms, gpu);
        else perf_text(dl, fs, p, white, "graphics on the game thread   GPU %s", gpu);
    }
    perf_text(dl, fs, p, v.drops || v.uneven || v.skipped || v.sound_gaps ? IM_COL32(255, 160, 80, 255) : grey,
              "last 4 s: uneven %d  skipped %d  dropped %d  disc %d  shaders %d  sound gaps %d", v.uneven, v.skipped,
              v.drops, v.disc_reads, v.shaders, v.sound_gaps);
    /* the graph: ms against time, newest on the right; guides at 1, 2 and 3 vblanks */
    ImVec2 g0(o.x + pad, p.y + fs * 0.2f), g1(o.x + pw - pad, p.y + fs * 0.2f + gh);
    float top = 50.0f;
    for (int k = 0; k < v.n; k++) {
        float m = v.frame_ms[k] > v.game_ms[k] ? v.frame_ms[k] : v.game_ms[k];
        if (m * 1.1f > top) top = m * 1.1f;
    }
    if (top > 200) top = 200;
    dl->AddRectFilled(g0, g1, IM_COL32(20, 20, 20, 200));
    for (int k = 1; k <= 3; k++) {
        float ms = k * 1000.0f / 59.94f;
        if (ms > top) break;
        float y = g1.y - (g1.y - g0.y) * ms / top;
        dl->AddLine(ImVec2(g0.x, y), ImVec2(g1.x, y), IM_COL32(90, 90, 90, 255));
        char t[16];
        snprintf(t, sizeof t, "%.1f", ms);
        dl->AddText(NULL, fs * 0.7f, ImVec2(g0.x + 2, y - fs * 0.75f), IM_COL32(130, 130, 130, 255), t);
    }
    float dx = (g1.x - g0.x) / (PERF_HIST - 1);
    float x0 = g1.x - dx * (v.n - 1);
    for (int pass = 0; pass < 2; pass++) {      /* game frames first, wider: visible under an equal frame line */
        const float *a = pass ? v.frame_ms : v.game_ms;
        ImU32 c = pass ? c_frame : c_game;
        for (int k = 1; k < v.n; k++) {
            float ya = g1.y - (g1.y - g0.y) * (a[k - 1] < top ? a[k - 1] : top) / top;
            float yb = g1.y - (g1.y - g0.y) * (a[k] < top ? a[k] : top) / top;
            dl->AddLine(ImVec2(x0 + dx * (k - 1), ya), ImVec2(x0 + dx * k, yb), c, pass ? fs * 0.1f : fs * 0.3f);
        }
    }
    /* events under the graph: dropped present red, uneven game frame orange, disc yellow, shader violet,
     * skipped picture cyan, sound gap white */
    for (int k = 0; k < v.n; k++) {
        static const ImU32 mc[6] = {IM_COL32(255, 70, 70, 255), IM_COL32(240, 220, 60, 255), IM_COL32(200, 120, 255, 255),
                                    IM_COL32(255, 150, 50, 255), IM_COL32(60, 220, 240, 255), IM_COL32(255, 255, 255, 255)};
        int row = 0;
        for (int b = 0; b < 6; b++) {
            if (!(v.mark[k] & (1 << b))) continue;
            float y = g1.y + fs * 0.15f + row * fs * 0.3f;
            dl->AddRectFilled(ImVec2(x0 + dx * k - 1, y), ImVec2(x0 + dx * k + 1, y + fs * 0.25f), mc[b]);
            row++;
        }
    }
    (void)lines;
}

static void draw_toast(int width, int height) {
    float fs = height / 30.0f;
    if (fs < 14) fs = 14;
    if (fs > 40) fs = 40;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 sz = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, g_toast);
    ImVec2 p(width - sz.x - fs * 0.6f, fs * 0.4f + (fps_wanted() == 2 ? g_perf_panel_bottom : 0));
    float o = fs / 14;
    if (o < 1) o = 1;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
            if (dx || dy) dl->AddText(NULL, fs, ImVec2(p.x + dx * o, p.y + dy * o), IM_COL32(0, 0, 0, 220), g_toast);
    dl->AddText(NULL, fs, p, IM_COL32(255, 255, 255, 255), g_toast);
}

extern "C" void overlay_set_open(int on) {
    if (!g_ready || on == g_open) return;
    if (on) { scan_presets(); g_cap_row = -1; g_restart_note = false; g_tab_request = g_tab; g_focus_once = true; }
    g_open = on;
    if (!on) g_in_pic = false;
    audio_menu_sound(on ? SND_CONFIRM : SND_CANCEL);
    g_sound = SND_NONE;
    g_sound_quiet = ImGui::GetTime() + 0.15;
    ep_log("overlay", "settings menu %s", on ? "opened" : "closed");
}

/* tests: the pages in turn (a few frames each, one captured), then the cross
 * button remapped to RB (controls_set_pad writes game.ini: the test checks it),
 * captured; then keyboard navigation: a dropdown opened in the Video page
 * (shot 5), the quit question (shot 6); the About page (shot 7); the menu closed and
 * cross's button put back. */
static int g_tour = -1, g_tour_frames, g_tour_key;
static char g_tour_cross[16];       /* cross's button before the tour: put back at the end (test runs share game.ini) */
static int g_tour_fullscreen;       /* [Video] fullscreen before the tour: the keyboard stage can tick it (2026-12-10) */
/* keyboard navigation for the later stages (as a player would: the menu's
 * focus must reach the page and popups must stay open) */
static const ImGuiKey k_tour_keys[][12] = {
    {ImGuiKey_DownArrow, ImGuiKey_DownArrow, ImGuiKey_Enter},                    /* 5: a dropdown in the Video page */
    {ImGuiKey_Escape, ImGuiKey_UpArrow, ImGuiKey_UpArrow, ImGuiKey_UpArrow, ImGuiKey_UpArrow,
     ImGuiKey_UpArrow, ImGuiKey_UpArrow, ImGuiKey_RightArrow, ImGuiKey_Enter},             /* 6: the quit question */
    {ImGuiKey_RightArrow, ImGuiKey_Enter},                                       /* 7: Cancel, then the About page */
};
extern "C" void overlay_tour_start(void) {
    if (!g_ready) return;
    overlay_set_open(1);
    g_tour = 0; g_tour_frames = 0; g_tour_key = 0; g_tab_request = 0;
    g_tour_fullscreen = config_bool("Video", "fullscreen");
}
extern "C" int overlay_tour_frame(void) {
    if (g_tour < 0) return -1;
    if (g_tour == 8) {
        g_tour = -1;
        controls_set_pad(0, g_tour_cross);
        if (config_bool("Video", "fullscreen") != g_tour_fullscreen)
            config_set("Video", "fullscreen", g_tour_fullscreen ? "true" : "false");
        overlay_set_open(0);
        return -1;
    }
    if (g_tour >= 5) {                             /* one key every 3 frames, then the capture */
        const ImGuiKey *keys = k_tour_keys[g_tour - 5];
        if (g_tour_key < 12 && keys[g_tour_key] != ImGuiKey_None) {
            if (++g_tour_frames % 3 == 0) {
                ImGui::GetIO().AddKeyEvent(keys[g_tour_key], true);
                ImGui::GetIO().AddKeyEvent(keys[g_tour_key], false);
                g_tour_key++;
            }
            return -1;
        }
        if (g_tour == 7 && g_tour_frames >= 0) {   /* the popup closed: to the About page, 3 frames */
            g_tab_request = 5;
            g_tour_frames = -3;
            return -1;
        }
        if (g_tour_frames < 0 && ++g_tour_frames < 0) return -1;
        g_tour_frames = 0; g_tour_key = 0;
        return g_tour++;                           /* captured; next stage */
    }
    if (++g_tour_frames < 4) return -1;
    if (g_tour_frames == 4) return g_tour;        /* this frame is captured */
    g_tour_frames = 0;
    if (++g_tour < 4) g_tab_request = g_tour;
    else if (g_tour == 4) {
        g_tab_request = 0;
        snprintf(g_tour_cross, sizeof g_tour_cross, "%s", controls_pad_name(0));
        controls_set_pad(0, "RB");
    }
    else g_tab_request = 1;                        /* 5: Video page, keys from here */
    return -1;
}

/* a new copy of the program with the same command line, folder and environment;
 * this one then closes as with the window's close button */
static void restart_game(void) {
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    std::wstring cmd = GetCommandLineW();
    char pid[16];
    snprintf(pid, sizeof pid, "%lu", (unsigned long)GetCurrentProcessId());
    SetEnvironmentVariableA("EP_RESTART_WAIT", pid);     /* main.c: the new copy waits for this one to close */
    if (CreateProcessW(exe, &cmd[0], NULL, NULL, FALSE, CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
        /* we have the foreground: let the new copy take it (else Windows opens it behind
         * the console and the taskbar, owner 2026-12-07) */
        AllowSetForegroundWindow(pi.dwProcessId);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        ep_log("overlay", "restart: could not start the program again (%lu)", (unsigned long)GetLastError());
    }
}

/* window messages: keys that open/close it; while open, ImGui gets them */
extern "C" int overlay_wndproc(void *h, unsigned msg, uintptr_t w, intptr_t l) {
    if (!g_ready) return 0;
    if (msg == WM_KEYDOWN && !(l & (1 << 30))) {
        if (g_open && g_cap_row >= 0 && !g_cap_pad) { g_cap_vk = (int)w; return 1; }   /* remapping a key */
        if (w == VK_F1 || (w == VK_ESCAPE && !(g_open && g_cap_row >= 0))) {
            if (getenv("EP_PAD_SCRIPT") && !g_open) return 0;   /* tests: never open on their own */
            overlay_set_open(!g_open);
            return 1;
        }
    }
    if (!g_open) return 0;
    if (g_in_pic && ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL) ||
                     msg == WM_MOUSEHOVER)) {
        /* the menu is laid out in the picture's own size: window position -> that (the
         * shader's curvature is not undone: near the edges of a curved screen the mouse
         * is a little off) */
        float x = (float)(short)LOWORD(l), y = (float)(short)HIWORD(l);
        x = (x - g_pic_wx) * (float)g_pic_lw / g_pic_ww;
        y = (y - g_pic_wy) * (float)g_pic_lh / g_pic_wh;
        l = (intptr_t)MAKELPARAM((WORD)(short)(x < -30000 ? -30000 : x > 30000 ? 30000 : x),
                                 (WORD)(short)(y < -30000 ? -30000 : y > 30000 ? 30000 : y));
    }
    if (ImGui_ImplWin32_WndProcHandler((HWND)h, msg, (WPARAM)w, (LPARAM)l)) return 1;
    /* keys and mouse go to the menu, not the game window's own handling */
    if (msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR) return 1;
    return 0;
}

/* Back + Start on the controller (pressed together): open / close */
extern "C" void overlay_poll_pad(void) {
    if (!g_ready || getenv("EP_PAD_SCRIPT")) return;
    static int was;
    XINPUT_GAMEPAD x;
    int now = 0;
    if (host_pad_read(&x))
        now = (x.wButtons & (XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START)) == (XINPUT_GAMEPAD_BACK | XINPUT_GAMEPAD_START);
    if (now && !was && !(g_open && g_cap_row >= 0)) overlay_set_open(!g_open);
    was = now;
}

/* ---- pages ----------------------------------------------------------------- */
static void note_help(const char *help) {
    if (ImGui::IsItemFocused() || ImGui::IsItemHovered()) g_help = help ? help : "";
}

/* a slider dragged with the mouse: the cursor sound on each step, at most every 60 ms (a
 * fast drag over a wide range would be a buzz) */
static void drag_sound(void) {
    static double last;
    double now = ImGui::GetTime();
    if (now - last < 0.06) return;
    last = now;
    sound_request(SND_CURSOR);
}

/* Left / Right (keyboard, d-pad, left stick) change the slider just drawn while it is
 * highlighted, without activating it first (ImGui only tweaks an active slider: Space,
 * then the arrows); held, they repeat. Returns true when *v changed. */
static bool nav_nudge(float *v, float step, float lo, float hi) {
    if (!ImGui::IsItemFocused() || ImGui::IsItemActive()) return false;
    /* the keys belong to this slider while it is highlighted: navigation (which reads
     * only unowned keys) does not also move the highlight left or right */
    for (ImGuiKey key : {ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_GamepadDpadLeft,
                         ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight})
        ImGui::SetKeyOwner(key, ImGui::GetItemID());
    int dir = 0;
    for (ImGuiKey key : {ImGuiKey_LeftArrow, ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft})
        if (ImGui::IsKeyPressed(key, true)) dir = -1;
    for (ImGuiKey key : {ImGuiKey_RightArrow, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight})
        if (ImGui::IsKeyPressed(key, true)) dir = 1;
    if (!dir) return false;
    float n = *v + dir * step;
    n = n < lo ? lo : n > hi ? hi : n;
    if (n == *v) return false;
    *v = n;
    sound_request(SND_CURSOR);
    return true;
}

static void option_row(int k) {
    const char *sec, *key, *def, *help;
    config_info(k, &sec, &key, &def, &help);
    const Hint *h = hint_of(sec, key);
    if (h && h->kind == K_HIDDEN) return;
    const char *label = h && h->label ? h->label : key;
    std::string cur = config_str(sec, key);
    ImGui::PushID(k);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (h && h->tag) { ImGui::SameLine(); ImGui::TextDisabled("%s", h->tag); }
    if (h && !h->live) { ImGui::SameLine(); ImGui::TextDisabled("(after restart)"); }
    /* the internal resolution needs the hardware renderer running (GPU (fast)) */
    bool off = !_stricmp(key, "resolution_scale") && !gs_gpu_hw_on();
    ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.0f + ImGui::GetFontSize() * 14);
    ImGui::SetNextItemWidth(-1);
    if (off) ImGui::BeginDisabled();
    bool changed = false;
    std::string val = cur;
    int kind = h ? h->kind : K_TEXT;
    if (kind == K_BOOL) {
        bool b = !_stricmp(cur.c_str(), "true") || cur == "1" || !_stricmp(cur.c_str(), "on") || !_stricmp(cur.c_str(), "yes");
        if (ImGui::Checkbox("##v", &b)) { val = b ? "true" : "false"; changed = true; }
    } else if (kind == K_LIST || kind == K_SHADER || kind == K_BACKGROUND) {
        /* list entries "value" or "value=Label" (the label is what the menu shows) */
        std::vector<std::string> items, labels;
        if (kind == K_SHADER) items = g_presets;
        else if (kind == K_BACKGROUND) items = g_backgrounds;
        else for (const char *p = h->list; *p; p += strlen(p) + 1) items.push_back(p);
        for (std::string &it : items) {
            size_t eq = it.find('=');
            labels.push_back(eq == std::string::npos ? it : it.substr(eq + 1));
            if (eq != std::string::npos) it.resize(eq);
        }
        if (std::find(items.begin(), items.end(), cur) == items.end()) {
            /* a path set by hand: show its file name without the extension */
            size_t s = cur.find_last_of("/\\"), d = cur.find_last_of('.');
            std::string name = cur.substr(s == std::string::npos ? 0 : s + 1);
            if (d != std::string::npos && (s == std::string::npos || d > s)) name.resize(name.size() - (cur.size() - d));
            items.push_back(cur); labels.push_back(kind == K_LIST ? cur : name);
        }
        size_t ci = std::find(items.begin(), items.end(), cur) - items.begin();
        if (ImGui::BeginCombo("##v", cur.empty() ? "(none)" : labels[ci].c_str())) {
            for (size_t i = 0; i < items.size(); i++) {
                bool sel = items[i] == cur;
                if (ImGui::Selectable(items[i].empty() ? "(none)" : labels[i].c_str(), sel)) { val = items[i]; changed = true; }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    } else if (kind == K_INT) {
        int v = atoi(cur.c_str());
        /* NoInput: Enter does not open a text box (owner, 2026-12-09); Left / Right change it */
        if (ImGui::SliderInt("##v", &v, (int)h->lo, (int)h->hi, "%d", ImGuiSliderFlags_NoInput)) {
            if (h->step > 1) v = (int)h->lo + (v - (int)h->lo + h->step / 2) / h->step * h->step;   /* dragging snaps */
            if (v > (int)h->hi) v = (int)h->hi;
            val = std::to_string(v); changed = true;
            if (val != cur) drag_sound();
        }
        float fv = (float)v, range = (float)(h->hi - h->lo);
        float step = h->step > 0 ? (float)h->step : range > 100 ? (float)(int)(range / 100) : 1.0f;
        if (nav_nudge(&fv, step, (float)h->lo, (float)h->hi)) {
            int n = (int)fv;
            if (h->step > 1) {          /* onto the grid (a hand-set 203 goes to 200 / 205) */
                int lo = (int)h->lo, below = lo + (v - lo) / h->step * h->step;   /* grid point at or under v */
                if (fv > (float)v) n = below == v ? v + h->step : below + h->step;
                else n = below == v ? v - h->step : below;
                n = n < lo ? lo : n > (int)h->hi ? (int)h->hi : n;
            }
            val = std::to_string(n); changed = true;
        }
    } else if (kind == K_FLOAT) {
        float v = (float)atof(cur.c_str());
        bool moved = ImGui::SliderFloat("##v", &v, (float)h->lo, (float)h->hi, "%.1f", ImGuiSliderFlags_NoInput);
        if (moved) drag_sound();
        moved |= nav_nudge(&v, 0.1f, (float)h->lo, (float)h->hi);
        if (moved) { char b[32]; snprintf(b, sizeof b, "%.1f", v); val = b; changed = true; }
    } else {
        char buf[512];
        snprintf(buf, sizeof buf, "%s", cur.c_str());
        if (ImGui::InputText("##v", buf, sizeof buf, ImGuiInputTextFlags_EnterReturnsTrue)) { val = buf; changed = true; }
    }
    if (off) {
        ImGui::EndDisabled();
        ImGui::TextDisabled("Needs the GPU (fast) renderer (Performance, below; after restart).");
    }
    note_help(help);
    if (!_stricmp(key, "resolution_scale") && !off && atoi(cur.c_str()) > 1 && shaders_enabled())
        ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "A shader preset is on: it gets the native picture (Shader page).");
    if (kind == K_SHADER) {     /* a switch compiles in the background; the old shader draws meanwhile */
        if (shaders_compiling()) ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "Compiling shader...");
        else if (shaders_failed() && !cur.empty())
            ImGui::TextColored(ImVec4(1, 0.45f, 0.4f, 1), "This shader did not load (game.log says why).");
    }
    if (changed && val != cur) {
        config_set(sec, key, val.c_str());
        if (!_stricmp(sec, "Audio") && !_stricmp(key, "volume")) audio_set_volume(atoi(val.c_str()));
        if (!_stricmp(sec, "Video") && !_stricmp(key, "shader")) shaders_reload();
        if (!h || !h->live) g_restart_note = true;
    }
    ImGui::PopID();
}

static void page_options(const char *section) {
    for (int k = 0; k < config_count(); k++) {
        const char *sec, *key, *def, *help;
        config_info(k, &sec, &key, &def, &help);
        if (!_stricmp(sec, section)) option_row(k);
    }
}

/* Grouped pages (owner, 2026-12-09: the Video page had grown cluttered): headings,
 * each with its options in this order. An option of the section in no group comes
 * at the end under "Other", so a new one is never lost. */
struct Group { const char *title; const char *keys[8]; const char *note; };   /* note: a line under the title */
static int option_index(const char *section, const char *key) {
    for (int k = 0; k < config_count(); k++) {
        const char *sec, *ky, *def, *help;
        config_info(k, &sec, &ky, &def, &help);
        if (!_stricmp(sec, section) && !_stricmp(ky, key)) return k;
    }
    return -1;
}
static void page_groups(const char *section, const Group *groups, int ngroups, bool others) {
    for (int g = 0; g < ngroups; g++) {
        ImGui::SeparatorText(groups[g].title);
        if (groups[g].note) {
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextDisabled("%s", groups[g].note);
            ImGui::PopTextWrapPos();
        }
        for (int i = 0; i < 8 && groups[g].keys[i]; i++) {
            int k = option_index(section, groups[g].keys[i]);
            if (k >= 0) option_row(k);
        }
    }
    if (!others) return;
    bool head = false;
    for (int k = 0; k < config_count(); k++) {
        const char *sec, *key, *def, *help;
        config_info(k, &sec, &key, &def, &help);
        if (_stricmp(sec, section)) continue;
        bool listed = false;
        for (int g = 0; g < ngroups && !listed; g++)
            for (int i = 0; i < 8 && groups[g].keys[i] && !listed; i++) listed = !_stricmp(groups[g].keys[i], key);
        for (const char *sh : {"shader", "shader_cache", "background", "background_brightness",
                               "background_blur"})
            if (!_stricmp(sh, key)) listed = true;            /* on the Shader page */
        const Hint *h = hint_of(sec, key);
        if (listed || (h && h->kind == K_HIDDEN)) continue;
        if (!head) { ImGui::SeparatorText("Other"); head = true; }
        option_row(k);
    }
}
static const Group k_video_groups[] = {
    {"Display", {"fullscreen", "scale", "widescreen", "smooth", "vsync", "show_fps"}, NULL},
    {"Game picture", {"flicker_filter", "button_prompts"}, NULL},
    {"HDR", {"hdr", "hdr_brightness", "hdr_peak", "hdr_saturation"}, NULL},
    {"Performance", {"renderer", "graphics_thread", "frame_skip"}, NULL},
    {"Upscaling (Work in progress)", {"resolution_scale"}, NULL},   /* owner, 2026-12-12 */
};
static const Group k_shader_groups[] = {
    {"Shader", {"shader", "shader_cache"},
     "Some shaders look best at certain resolutions: CRT Consumer at 1080p, the Mega Bezel presets at 4K."},
    {"Background", {"background", "background_brightness", "background_blur"}, NULL},
};

/* the program's folder + a subfolder, opened in Explorer */
static void open_folder(const char *sub) {
    char dir[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, dir, sizeof dir);
    char *slash = n && n < sizeof dir ? strrchr(dir, '\\') : NULL;
    if (!slash) return;
    snprintf(slash + 1, sizeof dir - (size_t)(slash + 1 - dir), "%s", sub);
    CreateDirectoryA(dir, NULL);
    ShellExecuteA(NULL, "open", dir, NULL, NULL, SW_SHOWNORMAL);
}

/* About: the version and the credits (the licences are in the release's licenses folder) */
static void page_about(void) {
    ImGui::Text("%s", GAME_PORT_NAME);
    ImGui::TextDisabled("Version %s", GAME_PORT_VERSION);
    ImGui::TextWrapped("Eternal Poison for Windows: the PS2 game's own code, recompiled to run natively, "
                       "with the PS2 hardware it needs rebuilt around it. Not an emulator.");
    if (strstr(GAME_PORT_VERSION, "beta"))
        ImGui::TextWrapped("This is a beta. If something goes wrong, please report it with the game.log file "
                           "from the program's folder (it says what happened).");
    ImGui::Spacing();
    if (ImGui::Button("Open the program folder")) open_folder("");
    note_help("game.log (for problem reports) and game.ini (the settings) are here.");
    ImGui::SameLine();
    if (ImGui::Button("Open the screenshots folder")) open_folder("screenshots");
    note_help("Screenshots taken with F12.");
    ImGui::SameLine();
    if (ImGui::Button("Open the saves folder")) open_folder("saves");
    note_help("The memory cards (mc0, mc1) and, in backups, copies made at each start.");
    ImGui::Spacing();
    ImGui::SeparatorText("Credits");
    static const char *const credits[] = {
        ("Eternal Poison (c) 2008 Flight-Plan / Namco Bandai Games, published in North America by Atlus USA. "
         "This project is not affiliated with them or with Sony Interactive Entertainment; it needs your own "
         "copy of the game."),
        "16:9 widescreen: based on the PCSX2 widescreen patch by Arapapa.",
        "Settings menu: Dear ImGui by Omar Cornut and contributors (MIT licence).",
        ("Shaders: librashader (MPL 2.0) running RetroArch slang shaders by their authors: Mega Bezel by "
         "HyperspaceMadness, CRT Lottes by Timothy Lottes, FSR by AMD, CRT Consumer and the shaders they build on "
         "(licences in the shaders folder)."),
        ("Xbox and PlayStation button prompts: \"UI Elements\" (Xbox Buttons, PS4 Buttons) by Mikkel 'Arks' "
         "Petersen (CC BY 4.0)."),
        "Movies: MPEG tables partly from pl_mpeg by Dominic Szablewski (MIT licence).",
        "Icon lettering: Pirata One by Rodrigo Fuenzalida and Nicole Fally (SIL Open Font Licence).",
        "Built with LLVM / llvm-mingw (Apache 2.0 with LLVM exception) and the mingw-w64 runtime.",
        "PCSX2 was the reference for the PS2 hardware during development.",
    };
    for (const char *c : credits) {
        ImGui::Bullet();
        ImGui::TextWrapped("%s", c);
    }
}

/* Shader: the running preset's parameters as sliders, applied at once (owner
 * 2026-12-08: tune them in the menu). The page shows as a side panel without the
 * dark backdrop, so the picture can be seen while tuning. */
static void page_shader(void) {
    page_groups("Video", k_shader_groups, (int)(sizeof k_shader_groups / sizeof k_shader_groups[0]), false);
    ImGui::SeparatorText("Shader parameters");
    static bool advanced;               /* owner, 2026-12-09: the parameters behind a switch */
    ImGui::Checkbox("Show advanced", &advanced);
    note_help("The running shader's own parameters (curvature, mask, glow...). The presets come with good values.");
    if (!advanced) return;
    int n = shaders_param_count();
    if (!n) {
        ImGui::TextWrapped("%s", shaders_compiling() ? "Compiling shader..."
                                                     : "No shader is running. Choose one above.");
        return;
    }
    ImGui::TextWrapped("%s", shaders_param_preset());
    if (!shaders_enabled())
        ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "The shader is switched off: changes show when it is on.");
    if (ImGui::Button("Reset all to the preset")) shaders_param_reset_all();
    note_help("Every parameter back to the value in the preset file.");
    ImGui::SameLine();
    ImGui::TextDisabled("Saved per preset (shader_params.ini)");
    ImGui::Spacing();
    float fs = ImGui::GetFontSize();
    if (!ImGui::BeginTable("params", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("reset", ImGuiTableColumnFlags_WidthFixed, fs * 3.2f);
    for (int i = 0; i < n; i++) {
        const char *name, *desc;
        float v, pv, lo, hi, st;
        if (!shaders_param_info(i, &name, &desc, &v, &pv, &lo, &hi, &st)) continue;
        std::string d = desc;
        while (!d.empty() && (d.back() == ' ' || d.back() == '\t')) d.pop_back();
        while (!d.empty() && (d[0] == ' ' || d[0] == '\t')) d.erase(0, 1);
        ImGui::PushID(i);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        if (hi <= lo) {                     /* min == max: a heading or a spacer in the shader's list */
            if (!d.empty()) ImGui::TextDisabled("%s", d.c_str());
            ImGui::PopID();
            continue;
        }
        bool changed = v != pv;
        ImGui::AlignTextToFramePadding();
        if (changed) ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "%s", d.c_str());
        else ImGui::TextUnformatted(d.c_str());
        ImGui::TableNextColumn();
        int dec = 3;                        /* decimals from the step: 1 -> 0, 0.05 -> 2 */
        if (st > 0) {
            dec = 0;
            for (float s = st; dec < 4 && s - (float)(int)(s + 1e-4f) > 1e-4f; s *= 10) dec++;
        }
        char fmt[8];
        snprintf(fmt, sizeof fmt, "%%.%df", dec);
        float nv = v;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::SliderFloat("##v", &nv, lo, hi, fmt)) {
            if (st > 0) nv = lo + (float)(int)((nv - lo) / st + 0.5f) * st;
            if (nv != v) drag_sound();
            shaders_param_set(i, nv, 0);
        }
        if (nav_nudge(&nv, st > 0 ? st : (hi - lo) / 100, lo, hi))
            shaders_param_set(i, nv, 1);                    /* one step: saved at once */
        if (ImGui::IsItemDeactivatedAfterEdit()) {          /* saved when let go, not on every step */
            float cur;
            shaders_param_info(i, NULL, NULL, &cur, NULL, NULL, NULL, NULL);
            shaders_param_set(i, cur, 1);
        }
        char help[256];
        snprintf(help, sizeof help, "%s (%s). Preset value: %g. Ctrl+click to type a value.", d.c_str(), name, pv);
        note_help(help);
        ImGui::TableNextColumn();
        if (changed) {
            if (ImGui::Button("Reset", ImVec2(-1, 0))) shaders_param_set(i, pv, 1);
            note_help("Back to the preset's value.");
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

static void page_controls(void) {
    ImGui::TextWrapped("Choose a button, then press the controller button or key to use for it. "
                       "Esc cancels (or wait 5 seconds).");
    ImGui::Spacing();
    if (ImGui::BeginTable("controls", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
        ImGui::TableSetupColumn("Button");
        ImGui::TableSetupColumn("Controller");
        ImGui::TableSetupColumn("Keyboard");
        ImGui::TableHeadersRow();
        for (int c = 0; c < CTL_COUNT; c++) {
            ImGui::PushID(c);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(controls_label(c));
            ImGui::TableNextColumn();
            const char *pn = controls_pad_name(c);
            std::string pl = g_cap_row == c && g_cap_pad ? "press a button..." : (*pn ? pn : "-");
            if (ImGui::Button((pl + "##pad").c_str(), ImVec2(-1, 0))) {
                g_cap_row = c; g_cap_pad = 1; g_cap_t0 = GetTickCount64(); g_cap_armed = 0;
            }
            note_help(c == CTL_FF    ? "The controller button that turns fast forward on and off."
                      : c == CTL_FPS ? "The controller button that shows or hides the FPS counter."
                                     : "The controller button for this PS2 button.");
            ImGui::TableNextColumn();
            const char *kn = controls_key(c) ? controls_key_name(controls_key(c)) : "-";
            std::string kl = g_cap_row == c && !g_cap_pad ? "press a key..." : kn;
            if (ImGui::Button((kl + "##key").c_str(), ImVec2(-1, 0))) {
                g_cap_row = c; g_cap_pad = 0; g_cap_t0 = GetTickCount64(); g_cap_vk = 0;
            }
            note_help(c == CTL_FF    ? "The keyboard key that turns fast forward on and off."
                      : c == CTL_FPS ? "The keyboard key that shows or hides the FPS counter."
                                     : "The keyboard key for this PS2 button.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    if (ImGui::Button("Reset to defaults")) controls_reset();
    note_help("Back to the original layout (controller: A Cross, B Circle, X Square, Y Triangle; keyboard: Z X A S, "
              "arrows, Enter, Backspace, Q W 1 2; fast forward: left stick click, Tab; FPS counter: F3).");
}

/* The controller for the menu's navigation (host_pad.c; ImGui's own XInput reading is
 * off: IMGUI_IMPL_WIN32_DISABLE_GAMEPAD in CMakeLists.txt). The mapping of
 * imgui_impl_win32.cpp's ImGui_ImplWin32_UpdateGamepads. */
static void pad_to_imgui(ImGuiIO &io) {
    XINPUT_GAMEPAD g;
    io.BackendFlags &= ~ImGuiBackendFlags_HasGamepad;
    if (!host_pad_read(&g)) return;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    auto button = [&](ImGuiKey k, WORD b) { io.AddKeyEvent(k, (g.wButtons & b) != 0); };
    auto analog = [&](ImGuiKey k, int v, int v0, int v1) {
        float vn = (float)(v - v0) / (float)(v1 - v0);
        io.AddKeyAnalogEvent(k, vn > 0.10f, vn < 0.0f ? 0.0f : vn > 1.0f ? 1.0f : vn);
    };
    button(ImGuiKey_GamepadStart, XINPUT_GAMEPAD_START);
    button(ImGuiKey_GamepadBack, XINPUT_GAMEPAD_BACK);
    button(ImGuiKey_GamepadFaceLeft, XINPUT_GAMEPAD_X);
    button(ImGuiKey_GamepadFaceRight, XINPUT_GAMEPAD_B);
    button(ImGuiKey_GamepadFaceUp, XINPUT_GAMEPAD_Y);
    button(ImGuiKey_GamepadFaceDown, XINPUT_GAMEPAD_A);
    button(ImGuiKey_GamepadDpadLeft, XINPUT_GAMEPAD_DPAD_LEFT);
    button(ImGuiKey_GamepadDpadRight, XINPUT_GAMEPAD_DPAD_RIGHT);
    button(ImGuiKey_GamepadDpadUp, XINPUT_GAMEPAD_DPAD_UP);
    button(ImGuiKey_GamepadDpadDown, XINPUT_GAMEPAD_DPAD_DOWN);
    button(ImGuiKey_GamepadL1, XINPUT_GAMEPAD_LEFT_SHOULDER);
    button(ImGuiKey_GamepadR1, XINPUT_GAMEPAD_RIGHT_SHOULDER);
    analog(ImGuiKey_GamepadL2, g.bLeftTrigger, XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 255);
    analog(ImGuiKey_GamepadR2, g.bRightTrigger, XINPUT_GAMEPAD_TRIGGER_THRESHOLD, 255);
    button(ImGuiKey_GamepadL3, XINPUT_GAMEPAD_LEFT_THUMB);
    button(ImGuiKey_GamepadR3, XINPUT_GAMEPAD_RIGHT_THUMB);
    const int dz = XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE;
    analog(ImGuiKey_GamepadLStickLeft, g.sThumbLX, -dz, -32768);
    analog(ImGuiKey_GamepadLStickRight, g.sThumbLX, +dz, +32767);
    analog(ImGuiKey_GamepadLStickUp, g.sThumbLY, +dz, +32767);
    analog(ImGuiKey_GamepadLStickDown, g.sThumbLY, -dz, -32768);
    analog(ImGuiKey_GamepadRStickLeft, g.sThumbRX, -dz, -32768);
    analog(ImGuiKey_GamepadRStickRight, g.sThumbRX, +dz, +32767);
    analog(ImGuiKey_GamepadRStickUp, g.sThumbRY, +dz, +32767);
    analog(ImGuiKey_GamepadRStickDown, g.sThumbRY, -dz, -32768);
}

/* the remap capture: a new controller button or key */
static void capture_update(void) {
    if (g_cap_row < 0) return;
    if (GetTickCount64() - g_cap_t0 > 5000) { g_cap_row = -1; return; }
    if (g_cap_pad) {
        XINPUT_GAMEPAD x;
        if (!host_pad_read(&x)) return;
        const char *p = controls_pad_pressed(x.wButtons, x.bLeftTrigger, x.bRightTrigger);
        if (!p) { g_cap_armed = 1; return; }    /* first all buttons up (the A that chose the row) */
        if (!g_cap_armed) return;
        controls_set_pad(g_cap_row, p);
        g_cap_row = -1;
    } else if (g_cap_vk) {
        if (g_cap_vk != VK_ESCAPE) {
            int vk = g_cap_vk;
            if (vk == VK_LSHIFT || vk == VK_RSHIFT) vk = VK_SHIFT;
            if (*controls_key_name(vk)) controls_set_key(g_cap_row, vk);
        }
        g_cap_vk = 0;
        g_cap_row = -1;
    }
}

/* draws the menu over the current render target (the presenter calls it
 * before presenting) */
static void render_to(void *rtv, int width, int height);
/* The game's menu sounds (owner, 2026-12-15), once per frame after the menu is built:
 * - cursor: the highlight moved (keyboard or controller; a mouse click is a confirm),
 *   a page turned (LB / RB), a value stepped with Left / Right (nav_nudge);
 * - confirm: ImGui's activate (A, Enter, Space) on a highlighted item, or a click on one;
 * - cancel: B with something to back out of (a popup, a dropdown, an edit). Opening
 *   and closing the menu: confirm / cancel (overlay_set_open).
 * The highlight also moves by itself just after a confirm or cancel (into a popup that
 * opened, back when it closed): no cursor sound for a moment then. */
static void menu_sounds(bool capturing) {
    ImGuiContext &g = *GImGui;
    static ImGuiID last_nav;
    static bool had_open;              /* last frame: a popup open or an item in use */
    double now = ImGui::GetTime();
    if (!g_open) {                     /* closed during this frame (Resume): its sound played */
        g_sound = SND_NONE;
        last_nav = 0;
        return;
    }
    if (!capturing && g_cap_row < 0) {
        bool keys = false;
        for (ImGuiKey k : {ImGuiKey_GamepadFaceDown, ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Space})
            keys |= ImGui::IsKeyPressed(k, false);
        if ((keys && g.NavId && g.NavCursorVisible) || (ImGui::IsMouseClicked(0) && ImGui::IsAnyItemHovered()))
            sound_request(SND_CONFIRM);
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && had_open) sound_request(SND_CANCEL);
        if (g.NavId != last_nav && last_nav && g.NavId && g.NavCursorVisible && now >= g_sound_quiet)
            sound_request(SND_CURSOR);
    } else if (!capturing) {
        sound_request(SND_CONFIRM);    /* the remap row just started waiting */
    }
    if (capturing) g_sound = SND_NONE;
    if (g_sound == SND_CONFIRM || g_sound == SND_CANCEL) g_sound_quiet = now + 0.15;
    if (g_sound) audio_menu_sound(g_sound);
    g_sound = SND_NONE;
    last_nav = g.NavId;
    had_open = g.OpenPopupStack.Size > 0 || g.ActiveId != 0;
}

extern "C" void overlay_draw(void *rtv, int width, int height) {
    if (!g_ready) return;
    if (!g_open) {                    /* only the FPS counter and a note */
        int fps = fps_wanted();
        bool toast = toast_on();
        if (!fps && !toast) return;
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        pad_to_imgui(ImGui::GetIO());
        ImGui::GetIO().DisplaySize = ImVec2((float)width, (float)height);
        ImGui::GetIO().DisplayFramebufferScale = ImVec2(1, 1);
        ImGui::NewFrame();
        if (fps == 2) draw_perf(width, height);
        else if (fps) draw_fps(width, height);
        if (toast) draw_toast(width, height);
        ImGui::Render();
        render_to(rtv, width, height);
        return;
    }
    bool capturing = g_cap_row >= 0;      /* a remap waiting for its key: that press makes no menu sound */
    /* inside the picture: laid out in the picture's shape (lw x lh), drawn into its texels */
    int rw = width, rh = height;
    g_in_pic = g_pic_next;
    g_pic_next = false;
    if (g_in_pic) { width = g_pic_lw; height = g_pic_lh; }
    capture_update();
    ImGuiIO &io = ImGui::GetIO();
    /* while waiting for a controller button the pad must not move the menu */
    if (g_cap_row >= 0 && g_cap_pad) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    pad_to_imgui(io);
    ImGui::GetIO().DisplaySize = ImVec2((float)width, (float)height);   /* the back buffer (a minimized window reports 0) */
    ImGui::GetIO().DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    /* letters are rasterised at the vertical density (the texel rows per layout unit): the
     * picture's width may be squeezed, its rows are what the shader shows as lines */
    if (g_in_pic) ImGui::GetMainViewport()->FramebufferScale = ImVec2((float)rh / (float)height, (float)rh / (float)height);
    /* the Shader page: a side panel, smaller text, no dark backdrop (the picture is what is being tuned) */
    bool side = g_tab == 2 && g_tab_request < 0;
    float fs = height / (side ? 36.0f : 26.0f);
    if (fs < 16) fs = 16;
    if (fs > 44) fs = 44;
    ImGui::PushFont(NULL, fs);
    if (!side)
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)width, (float)height),
                                                      IM_COL32(0, 0, 0, 120));
    ImVec2 size = side ? ImVec2(width * 0.40f, height * 0.96f) : ImVec2(width * 0.72f, height * 0.82f);
    if (size.x < fs * 30) size.x = fs * 30 < width ? fs * 30 : (float)width;
    ImVec2 pos = side ? ImVec2(width - size.x - height * 0.02f, (height - size.y) / 2)
                      : ImVec2((width - size.x) / 2, (height - size.y) / 2);
    if (pos.x < 0) pos.x = 0;
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    if (g_focus_once) { ImGui::SetNextWindowFocus(); g_focus_once = false; }
    ImGui::Begin("Settings", NULL, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoSavedSettings);
    /* LB / RB: previous / next page */
    static const char *const tabs[] = {"Controls", "Video", "Shader", "Audio", "General", "About"};
    const int ntabs = 6;
    if (g_cap_row < 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1)) { g_tab_request = (g_tab + ntabs - 1) % ntabs; sound_request(SND_CURSOR); }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1)) { g_tab_request = (g_tab + 1) % ntabs; sound_request(SND_CURSOR); }
    }
    g_help.clear();
    if (ImGui::Button("Resume")) overlay_set_open(0);
    note_help("Back to the game (also F1, Esc, or Back + Start).");
    if (shaders_loaded()) {           /* F8 without a keyboard */
        ImGui::SameLine();
        if (ImGui::Button(shaders_enabled() ? "Shader: on" : "Shader: off")) shaders_toggle();
        note_help("Switch the shader off and on to compare (F8 on the keyboard).");
    }
    ImGui::SameLine();
    if (ImGui::Button("Restart game")) ImGui::OpenPopup("restart");
    note_help("Close the game and start it again (settings marked \"after restart\" take effect). "
              "Save first: the game's own save points are the only saves.");
    ImGui::SameLine();
    if (ImGui::Button("Quit game")) ImGui::OpenPopup("quit");
    note_help("Close the game. Save first: the game's own save points are the only saves.");
    for (int restart = 1; restart >= 0; restart--) {
        if (!ImGui::BeginPopupModal(restart ? "restart" : "quit", NULL, ImGuiWindowFlags_AlwaysAutoResize)) continue;
        ImGui::TextUnformatted(restart ? "Restart the game? Unsaved progress is lost." : "Quit the game? Unsaved progress is lost.");
        if (ImGui::Button(restart ? "Restart" : "Quit")) {
            if (restart) restart_game();
            ep_log("overlay", "%s from the settings menu", restart ? "restart" : "quit");
            /* as the window's close button: gfx.c's loop exits outside its locks */
            PostMessageA((HWND)ImGui::GetMainViewport()->PlatformHandleRaw, WM_CLOSE, 0, 0);
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::Separator();
    if (ImGui::BeginTabBar("pages")) {
        for (int t = 0; t < ntabs; t++) {
            ImGuiTabItemFlags f = g_tab_request == t ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(tabs[t], NULL, f)) {
                g_tab = t;
                ImGui::BeginChild("page", ImVec2(0, -fs * 4.2f), ImGuiChildFlags_NavFlattened);   /* the controller can move into the page */
                if (t == 0) page_controls();
                else if (t == 1) page_groups("Video", k_video_groups, (int)(sizeof k_video_groups / sizeof k_video_groups[0]), true);
                else if (t == 2) page_shader();
                else if (t == 5) page_about();
                else page_options(tabs[t]);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        g_tab_request = -1;
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    if (g_restart_note) ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "Some changes take effect at the next start.");
    ImGui::PushTextWrapPos(0);
    ImGui::TextDisabled("%s", g_help.c_str());
    ImGui::PopTextWrapPos();
    ImGui::End();
    ImGui::PopFont();
    menu_sounds(capturing);
    ImGui::Render();
    render_to(rtv, rw, rh);
}

extern "C" int overlay_menu_in_picture(void) {
    /* not the Shader page: a side panel over the picture being tuned, as before */
    return g_ready && g_open && !(g_tab == 2 && g_tab_request < 0);
}

extern "C" void overlay_draw_in_picture(void *rtv, int w, int h, int lw, int lh, int wx, int wy, int ww, int wh) {
    if (lw <= 0 || lh <= 0 || ww <= 0 || wh <= 0) return;
    g_pic_next = true;
    g_pic_lw = lw; g_pic_lh = lh;
    g_pic_wx = (float)wx; g_pic_wy = (float)wy; g_pic_ww = (float)ww; g_pic_wh = (float)wh;
    overlay_draw(rtv, w, h);
}

static void render_to(void *rtv, int width, int height) {
    ID3D11DeviceContext *ctx;
    ID3D11Device *dev;
    ID3D11RenderTargetView *r = (ID3D11RenderTargetView *)rtv;
    r->GetDevice(&dev);
    dev->GetImmediateContext(&ctx);
    D3D11_VIEWPORT vp = {0, 0, (float)width, (float)height, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &r, NULL);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    ctx->Release();
    dev->Release();
}
