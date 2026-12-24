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
#include <math.h>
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
#include "jukebox.h"
#include "gallery.h"
#include "menu_art.h"
#include "dialogue_log.h"
#include "movie.h"
#include "pad_script.h"
extern "C" {
#include "font_hi.h"
#include "prompt_hi.h"
#include "pack_hi.h"
}
int gs_gpu_hw_on(void);                     /* gs/gs_gpu.h */
void audio_set_volume(int level);
void audio_menu_sound(int prog);            /* audio.c: the game's own menu sounds */
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

static int g_ready;
static volatile int g_open;
static volatile int g_dlog_open;          /* the dialogue log (draw_dlog): opened from the pad thread */
static void draw_dlog(void *rtv, int width, int height);
static void dlog_close(void);
static int dlog_test_frame(void);
static int g_tab, g_tab_request = -1;
/* the pages in tab order; the Shader page last (it turns the menu into a side panel) */
enum { TAB_CONTROLS, TAB_VIDEO, TAB_AUDIO, TAB_GENERAL, TAB_ABOUT, TAB_SHADER };
/* the menu drawn inside the picture (overlay_draw_in_picture): next frame's request, and
 * the last frame's mapping for the mouse: the picture's place in the window, its layout size */
/* the game's own look (below, "the game's own look") */
static ImGuiStyle g_style_plain, g_style_game;
static ID3D11Device *g_dev11;
static void look_prepare(void);
static bool gallery_frame_shown(void);
static bool card_header_shown(void);
static bool options_bar_shown(void);
extern "C" int prompt_style_installed(const char *value);   /* iop_ezmidi.c */
static void look_style(ImGuiStyle &st);
static bool g_pic_next, g_in_pic;
static bool g_look_frame;
/* B (Backspace) with nothing open (owner, 2026-12-15): from a setting to the page's tab,
 * from a tab to Resume. Asked at the end of a frame, done while the next one is built. */
enum { BACK_NONE, BACK_TO_TAB, BACK_TO_RESUME };
static int g_back_req;
static ImGuiID g_tab_item_id;
static float g_tabs_top;                         /* where the tab row starts (layout y) */
static float g_page_top;                         /* where the page's rows start (layout y) */
static float g_page_left;                        /* where the page's text starts (layout x) */
static void focus_here(void) {                   /* the item just drawn gets the highlight */
    ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
    ImGui::SetNavCursorVisibleAfterMove();
}                        /* this frame is drawn in the game's look */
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
              int step = 0;                /* K_INT: values in steps of this (0: 1, or 1% of a range over 100) */
              bool arrows = false; };      /* K_LIST in the game's look: "< value >" even when the words fit */
static const Hint k_hints[] = {
    {"General", "iso", K_HIDDEN, NULL, 0, 0, false, NULL},     /* iso, data: game.ini only (owner, 2026-12-15) */
    {"General", "data", K_HIDDEN, NULL, 0, 0, false, NULL},
    {"General", "saves", K_HIDDEN, NULL, 0, 0, false, NULL},
    {"General", "first_start_asked", K_HIDDEN, NULL, 0, 0, false, NULL},
    {"General", "skip_logos", K_BOOL, NULL, 0, 0, false, "Skip the logos at start"},
    {"General", "battle_fade_black", K_BOOL, NULL, 0, 0, true, "Fade to black in battle"},
    {"General", "movie_subtitles", K_BOOL, NULL, 0, 0, true, "Movie subtitles"},
    {"General", "fast_dialog", K_BOOL, NULL, 0, 0, true, "Faster conversations"},
    {"General", "jukebox", K_BOOL, NULL, 0, 0, true, "Jukebox on the title menu"},
    {"General", "improved_menus", K_BOOL, NULL, 0, 0, true, "Improved menuing"},
    {"General", "fast_forward_speed", K_FLOAT, NULL, 1.5, 8, true, "Fast forward speed"},
    {"Controls", "fast_forward_mode", K_LIST, "toggle=Toggle\0hold=Hold\0", 0, 0, true, "Fast forward"},
    {"Controls", "vibration", K_BOOL, NULL, 0, 0, true, "Vibration"},
    {"General", "in_background", K_LIST, "pause=Pause\0mute=Mute\0run=Run\0", 0, 0, true, "When not in focus",
     nullptr, 0, true},
    {"General", "save_backups", K_INT, NULL, 0, 30, false, "Save backups to keep"},
    {"Audio", "volume", K_INT, NULL, 0, 10, true, "Volume"},
    {"Video", "renderer", K_LIST, "gpu=GPU (exact)\0hardware=GPU (fast)\0software=Software (CPU)\0", 0, 0, false, "Renderer"},
    {"Video", "fullscreen", K_BOOL, NULL, 0, 0, false, "Start in fullscreen"},
    {"Video", "scale", K_LIST, "stretch=Stretch 4:3\0" "stretch_aspect=Aspect Ratio\0" "integer=Integer Scaling\0", 0, 0, true, "Picture size"},
    {"Video", "widescreen", K_BOOL, NULL, 0, 0, false, "Widescreen (16:9)"},
    {"Video", "button_prompts", K_LIST,
     "auto=Auto\0original=Original (PS2)\0nintendo=Nintendo\0playstation=PlayStation\0xbox=Xbox\0",
     0, 0, true, "Button prompts"},
    {"Video", "resolution_scale", K_LIST,
     "1=Native (640x448)\0" "2=2x (1280x896)\0" "3=3x (1920x1344)\0" "4=4x (2560x1792)\0"
     "5=5x (3200x2240)\0" "6=6x (3840x2688)\0", 0, 0, true, "Internal resolution"},
    {"Video", "hd_pack", K_BOOL, NULL, 0, 0, true, "HD texture pack"},
    {"Video", "flicker_filter", K_BOOL, NULL, 0, 0, true, "Original anti-flicker"},
    {"Video", "show_fps", K_LIST, "false=Off\0" "true=FPS\0" "detailed=Detailed\0", 0, 0, true,
     "Performance overlay"},
    {"Video", "vsync", K_BOOL, NULL, 0, 0, false, "Vsync"},
    {"Video", "smooth", K_BOOL, NULL, 0, 0, true, "Smooth scaling"},
    {"Video", "background", K_BACKGROUND, NULL, 0, 0, true, "Background"},
    {"Video", "background_brightness", K_INT, NULL, 0, 100, true, "Background brightness (%)"},
    {"Video", "background_blur", K_INT, NULL, 0, 100, true, "Background blur"},
    {"Video", "shader", K_SHADER, NULL, 0, 0, true, "Shader"},
    {"Video", "shader_cache", K_BOOL, NULL, 0, 0, true, "Shader cache", "(Recommended ON)"},
    {"Video", "hdr", K_LIST, "auto=AUTO\0off=OFF\0", 0, 0, true, "HDR"},
    {"Video", "hdr_brightness", K_INT, NULL, 80, 480, true, "HDR brightness (nits)", nullptr, 5},
    {"Video", "hdr_peak", K_INT, NULL, 80, 10000, true, "HDR peak highlights (nits)", nullptr, 5},
    {"Video", "hdr_saturation", K_FLOAT, NULL, 0.5, 2, true, "HDR saturation"},
    {"Video", "graphics_thread", K_BOOL, NULL, 0, 0, false, "Graphics on its own core"},
    {"Video", "gs_thread", K_BOOL, NULL, 0, 0, false, "Graphics on two cores"},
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
    g_style_plain = g_style_game = st;
    look_style(g_style_game);
    g_dev11 = (ID3D11Device *)dev;
    if (!ImGui_ImplWin32_Init(hwnd) || !ImGui_ImplDX11_Init((ID3D11Device *)dev, (ID3D11DeviceContext *)ctx)) {
        ep_log("overlay", "ImGui set-up failed: no settings menu");
        return 0;
    }
    g_ready = 1;
    ep_log("overlay", "settings menu ready (F1, Esc or Back + Start)");
    return 1;
}

extern "C" int overlay_active(void) { return g_open || g_dlog_open; }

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

extern "C" int overlay_visible(void) { return g_ready && (g_open || g_dlog_open || jukebox_page_is_open() || gallery_frame_shown() || card_header_shown() || options_bar_shown() || movie_subtitle() || fps_wanted() || toast_on()); }

/* the frames shown per second (gfx.c fps_counter, the last full second), in the
 * top-left corner: white with a dark outline, readable on any picture; yellow
 * below 58, red below 45; ">>" in fast forward (per real second there) */
extern "C" volatile float g_fps_shown;      /* gfx.c */
extern "C" int fast_forward_running(void);
static void draw_fps(int width, int height) {
    float fps = g_fps_shown;
    char text[32];
    snprintf(text, sizeof text, fast_forward_running() ? "%.0f FPS >>" : "%.0f FPS", fps);
    float fs = height / 30.0f;
    if (fs < 14) fs = 14;
    if (fs > 40) fs = 40;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 p(fs * 0.6f, fs * 0.4f);
    ImU32 col = fps >= 58 || fast_forward_running() ? IM_COL32(255, 255, 255, 255)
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
    ImU32 fcol = v.fps_shown >= 58 || fast_forward_running() ? white : v.fps_shown >= 45 ? IM_COL32(255, 220, 90, 255)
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
        if (v.split) perf_text(dl, fs, p, white, "graphics threads %.1f + %.1f ms   GPU %s", v.feed_ms, v.gs_ms, gpu);
        else if (v.async) perf_text(dl, fs, p, white, "graphics thread %.1f ms   GPU %s", v.feed_ms, gpu);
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

/* the highlighted item when the menu closed: it opens again there (owner, 2026-12-15;
 * the page is kept by g_tab) */
static ImGuiID g_saved_nav;
static ImGuiWindow *g_saved_nav_win;

/* a new player's first title screen (owner, 2026-12-16): the game's message box asks whether to
 * apply the recommended graphical settings; the menu is "open" with only that question in it */
static bool g_first, g_first_yes;
static bool g_close_now;            /* overlay_set_open(0) from the end of the closing */
/* the menu's opening and closing in the game's look (owner, 2026-12-19: as the game's pages):
 * when each began (anim_seconds; -1: not running). While closing the menu stays open, takes no
 * input, and closes for real at the end (overlay_draw). */
static double g_anim_open = -1, g_anim_close = -1;
static bool g_f1_art;               /* the page headers and the prompt bar's buttons are there */
#define MENU_ANIM_FRAMES 15
/* real time (ImGui's clock stands while the menu is closed, the game's while it is open) */
static double anim_seconds(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

extern "C" void overlay_set_open(int on) {
    if (!g_ready || on == g_open) return;
    if (!on) jukebox_page_hold();        /* the press that closes the menu: not the Jukebox's */
    if (!on && g_first) {                /* answered (F1 and Back + Start: the same as No) */
        g_first = false;
        if (GImGui->OpenPopupStack.Size) ImGui::ClosePopupToLevel(0, false);
        config_set("General", "first_start_asked", "true");
        g_open = 0;
        g_in_pic = false;
        audio_menu_sound(g_first_yes ? SND_CONFIRM : SND_CANCEL);
        g_sound = SND_NONE;
        ep_log("overlay", "first start: recommended settings %s", g_first_yes ? "applied" : "not wanted");
        return;
    }
    if (!on) {
        if (g_anim_close >= 0 && !g_close_now) return;      /* already closing */
        ImGuiContext &g = *GImGui;
        bool ok = g.NavId && g.NavWindow && !(g.NavWindow->Flags & ImGuiWindowFlags_Popup);
        g_saved_nav = ok ? g.NavId : 0;
        g_saved_nav_win = ok ? g.NavWindow : NULL;
        if (!g_close_now && !g_first && g_look_frame && g_f1_art) {   /* the closing first (overlay_draw ends it) */
            g_anim_close = anim_seconds();
            audio_menu_sound(SND_CANCEL);
            g_sound = SND_NONE;
            g_sound_quiet = ImGui::GetTime() + 0.15;
            ep_log("overlay", "settings menu closing");
            return;
        }
        g_anim_close = -1;
    }
    if (on) { g_anim_open = anim_seconds(); g_anim_close = -1; }
    if (on) { look_prepare(); scan_presets(); g_cap_row = -1; g_restart_note = false; g_tab_request = g_tab; g_focus_once = true; }
    g_open = on;
    if (!on) g_in_pic = false;
    if (!g_close_now) audio_menu_sound(on ? SND_CONFIRM : SND_CANCEL);   /* (a closing: its sound at its start) */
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
static int g_tour_anim = -1;
extern "C" void overlay_tour_start(void) {
    if (!g_ready) return;
    overlay_set_open(1);
    if (getenv("EP_TOUR_ANIM")) { g_tour_anim = 0; return; }   /* tests: shots of the opening and closing */
    g_anim_open = -1;                     /* (the pages' shots: no opening) */
    g_tour = 0; g_tour_frames = 0; g_tour_key = 0; g_tab_request = 0;
    g_tour_fullscreen = config_bool("Video", "fullscreen");
}
extern "C" int overlay_tour_frame(void) {
    if (g_dlog_open) return dlog_test_frame();
    if (g_first) {                       /* the first start's question: present_shot_108 */
        static int n;
        return getenv("EP_FIRST_START") && ++n == 60 ? 8 : -1;
    }
    if (g_tour_anim >= 0) {
        int f = g_tour_anim++;
        if (f == 40) overlay_set_open(0);
        if (f >= 75) { g_tour_anim = -1; return -1; }
        return f;
    }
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
            g_tab_request = TAB_ABOUT;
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
        if (!g_open && g_dlog_open && w != VK_F1) { /* the dialogue log: Esc closes it, F1 opens the menu over it, other keys are its own */
            if (w == VK_ESCAPE) dlog_close();
            return 1;
        }
        if (!g_open && jukebox_page_is_open() && w == VK_ESCAPE) {   /* the Jukebox screen: Esc closes it */
            jukebox_page_close(1);
            return 1;
        }
        if (w == VK_F1 || (w == VK_ESCAPE && !(g_open && g_cap_row >= 0))) {
            if (getenv("EP_PAD_SCRIPT") && !g_open) return 0;   /* tests: never open on their own */
            overlay_set_open(!g_open);
            return 1;
        }
    }
    if (!g_open && g_dlog_open && (msg == WM_KEYUP || msg == WM_CHAR)) return 1;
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

/* The game's look puts its rows one ornament of the left band apart (42 game pixels,
 * owner 2026-12-15), so the cursor's ring sits on one of the band's circles, as on the
 * game's OPTIONS screen: the page starts at a row line, each row is 24 high with 18
 * below it, and anything taller (a wrapped note) is followed by a snap to the next line. */
static const float k_row = 42;
static void row_snap(void) {
    if (!g_look_frame) return;
    float y = ImGui::GetCursorPosY(), s = ceilf(y / k_row - 0.01f) * k_row;
    if (s > y) ImGui::SetCursorPosY(s);
}

/* the values in the game's look (defined with the look, below): words with the chosen
 * one yellow; "< value >" with a list behind A; the game's slider */
static bool look_choice_fits(const std::vector<std::string> &labels);
static bool look_choice(const std::vector<std::string> &labels, int *idx);
static bool look_arrows(const std::vector<std::string> &labels, int *idx);
static bool look_slider(float *v, float lo, float hi, float step, const char *text);

static void option_row(int k) {
    const char *sec, *key, *def, *help;
    config_info(k, &sec, &key, &def, &help);
    const Hint *h = hint_of(sec, key);
    if (h && h->kind == K_HIDDEN) return;
    const char *label = h && h->label ? h->label : key;
    std::string cur = config_str(sec, key);
    row_snap();
    ImGui::PushID(k);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (h && h->tag) { ImGui::SameLine(); ImGui::TextDisabled("%s", h->tag); }
    /* the game's look: its letters are wide; a star, the help line says why */
    if (h && !h->live) { ImGui::SameLine(); ImGui::TextDisabled(g_look_frame ? "*" : "(after restart)"); }
    /* the internal resolution needs the hardware renderer running (GPU (fast)) */
    bool off = !_stricmp(key, "resolution_scale") && !gs_gpu_hw_on();
    bool is_pack = !_stricmp(key, "hd_pack"), no_pack = is_pack && !g_pack_hi_on;   /* none installed */
    off |= no_pack;
    ImGui::SameLine(g_look_frame ? ImGui::GetContentRegionAvail().x * 0.56f : ImGui::GetFontSize() * 14);
    ImGui::SetNextItemWidth(-1);
    if (off) ImGui::BeginDisabled();
    bool changed = false;
    std::string val = cur;
    int kind = h ? h->kind : K_TEXT;
    if (kind == K_BOOL) {
        bool b = !_stricmp(cur.c_str(), "true") || cur == "1" || !_stricmp(cur.c_str(), "on") || !_stricmp(cur.c_str(), "yes");
        if (g_look_frame) {         /* ON  OFF, as the game's OPTIONS screen */
            int i = b ? 0 : 1;
            if (look_choice({"ON", "OFF"}, &i)) { val = i == 0 ? "true" : "false"; changed = true; }
        } else if (ImGui::Checkbox("##v", &b)) { val = b ? "true" : "false"; changed = true; }
    } else if (kind == K_LIST || kind == K_SHADER || kind == K_BACKGROUND) {
        /* list entries "value" or "value=Label" (the label is what the menu shows) */
        std::vector<std::string> items, labels;
        if (kind == K_SHADER) items = g_presets;
        else if (kind == K_BACKGROUND) items = g_backgrounds;
        else for (const char *p = h->list; *p; p += strlen(p) + 1) {
            /* a prompt style without its pictures would show the PS2 ones: not offered */
            if (!_stricmp(key, "button_prompts") && !prompt_style_installed(std::string(p, strcspn(p, "=")).c_str())) continue;
            items.push_back(p);
        }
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
        if (g_look_frame) {         /* a few short words side by side; else "< value >" */
            std::vector<std::string> shown;
            for (size_t i = 0; i < items.size(); i++) shown.push_back(items[i].empty() ? "(none)" : labels[i]);
            int i = (int)ci;
            bool words = kind == K_LIST && !h->arrows && look_choice_fits(shown);
            if (words ? look_choice(shown, &i) : look_arrows(shown, &i)) { val = items[i]; changed = true; }
        } else if (ImGui::BeginCombo("##v", cur.empty() ? "(none)" : labels[ci].c_str())) {
            for (size_t i = 0; i < items.size(); i++) {
                bool sel = items[i] == cur;
                if (ImGui::Selectable(items[i].empty() ? "(none)" : labels[i].c_str(), sel)) { val = items[i]; changed = true; }
                if (sel) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    } else if (kind == K_INT) {
        int v = atoi(cur.c_str());
        float range = (float)(h->hi - h->lo);
        float step = h->step > 0 ? (float)h->step : range > 100 ? (float)(int)(range / 100) : 1.0f;
        float lv = (float)v;
        char num[32];
        snprintf(num, sizeof num, "%d", v);
        /* NoInput: Enter does not open a text box (owner, 2026-12-09); Left / Right change it */
        if (g_look_frame ? look_slider(&lv, (float)h->lo, (float)h->hi, step, num) && (v = (int)lroundf(lv), true)
                         : ImGui::SliderInt("##v", &v, (int)h->lo, (int)h->hi, "%d", ImGuiSliderFlags_NoInput)) {
            if (h->step > 1) v = (int)h->lo + (v - (int)h->lo + h->step / 2) / h->step * h->step;   /* dragging snaps */
            if (v > (int)h->hi) v = (int)h->hi;
            val = std::to_string(v); changed = true;
            if (val != cur) drag_sound();
        }
        float fv = (float)v;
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
        char num[32];
        snprintf(num, sizeof num, "%.1f", v);
        bool moved = g_look_frame ? look_slider(&v, (float)h->lo, (float)h->hi, 0.1f, num)
                                  : ImGui::SliderFloat("##v", &v, (float)h->lo, (float)h->hi, "%.1f", ImGuiSliderFlags_NoInput);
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
        ImGui::TextDisabled(no_pack ? "No pack found (its folder goes in mods)."
                                    : "Needs the GPU (fast) renderer (see above).");
    }
    if (g_look_frame && h && !h->live && (ImGui::IsItemFocused() || ImGui::IsItemHovered()))
        g_help = std::string(help ? help : "") + " (*: after a restart)";
    else
        note_help(help);
    if (!_stricmp(key, "resolution_scale") && !off && atoi(cur.c_str()) > 1 && shaders_enabled())
        ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "A shader preset is on: it gets the native picture (Shader page).");
    if (is_pack && !off && !_stricmp(cur.c_str(), "true") &&
        (!gs_gpu_hw_on() || atoi(config_str("Video", "resolution_scale")) < 2))
        ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "Shows at an internal resolution of 2x or more.");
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
        row_snap();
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
        if (!head) { row_snap(); ImGui::SeparatorText("Other"); head = true; }
        option_row(k);
    }
}
static const Group k_video_groups[] = {
    {"Display", {"fullscreen", "scale", "smooth", "vsync", "show_fps"}, NULL},
    {"Game picture", {"flicker_filter", "button_prompts"}, NULL},
    {"HDR", {"hdr", "hdr_brightness", "hdr_peak", "hdr_saturation"}, NULL},
    {"Performance", {"renderer", "graphics_thread", "gs_thread", "frame_skip"}, NULL},
    {"Upscaling (Work in progress)", {"resolution_scale", "hd_pack", "widescreen"}, NULL},   /* owner, 2026-12-12, 12-15 */
};
static const Group k_shader_groups[] = {
    {"Shader", {"shader", "shader_cache"},
     "The Mega Bezel presets look best at 4K."},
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
/* A page with long text around its buttons (About). Navigation only reaches items, and from
 * the tabs only visible ones, so the text is scrolled here: Down on the tabs until the first
 * button shows, Down on the last button to the end of the text; Up on the last button until it
 * shows again, Up on the first back to the top (then navigation moves to the tab).
 * btn: the IDs; top: their places in the page. A row of buttons counts as first and last. */
static void text_scrolls(const ImGuiID *btn, const float *top, int n, bool one_row) {
    ImGuiContext &g = *GImGui;
    ImGuiWindow *w = ImGui::GetCurrentWindow();
    if (!g.NavId || !g.NavWindow || g.OpenPopupStack.Size) return;
    float y = w->Scroll.y, ymax = w->ScrollMax.y, fs = ImGui::GetFontSize(), step = g_look_frame ? k_row : fs * 2;
    bool first = false, last = false;
    for (int i = 0; i < n; i++)
        if (g.NavId == btn[i]) { first = one_row || i == 0; last = one_row || i == n - 1; }
    /* on any tab: coming down from Resume the highlight is on the first, not the open page's */
    float ny = ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[g.NavLayer]).Min.y;
    bool on_tab = !(g.NavWindow->Flags & ImGuiWindowFlags_ChildWindow) && ny >= g_tabs_top - 1 && ny < g_page_top - 1;
    bool down = (on_tab && top[0] + fs > y + w->Size.y + 1) || (last && y < ymax);
    bool up = (first && y > 0) || (last && top[n - 1] < y);
    auto keys = [&](std::initializer_list<ImGuiKey> ks, float d) {
        for (ImGuiKey k : ks) {
            ImGui::SetKeyOwner(k, g.NavId);
            if (ImGui::IsKeyPressed(k, ImGuiInputFlags_Repeat, g.NavId)) ImGui::SetScrollY(ImClamp(y + d, 0.0f, ymax));
        }
    };
    if (down) keys({ImGuiKey_DownArrow, ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown}, step);
    if (up) keys({ImGuiKey_UpArrow, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp}, -step);
}

static void page_about(void) {
    ImGui::Text("%s", GAME_PORT_NAME);
    ImGui::TextDisabled("Version %s", GAME_PORT_VERSION);
    ImGui::TextWrapped("Eternal Poison for Windows: the PS2 game's own code, recompiled to run natively, "
                       "with the PS2 hardware it needs rebuilt around it. Not an emulator.");
    if (strstr(GAME_PORT_VERSION, "beta"))
        ImGui::TextWrapped("This is a beta. If something goes wrong, please report it with the game.log file "
                           "from the program's folder (it says what happened).");
    if (!g_look_frame) ImGui::Spacing();
    static const struct { const char *label, *dir, *help; } folders[3] = {
        {"Open the program folder", "", "game.log (for problem reports) and game.ini (the settings) are here."},
        {"Open the screenshots folder", "screenshots", "Screenshots taken with F12."},
        {"Open the saves folder", "saves", "The memory cards (mc0, mc1) and, in backups, copies made at each start."},
    };
    ImGuiID btn[3];
    float top[3];
    for (int i = 0; i < 3; i++) {       /* the game's look: one under the other (its letters are wide) */
        if (g_look_frame) row_snap(); else if (i) ImGui::SameLine();
        top[i] = ImGui::GetCursorPosY();
        if (ImGui::Button(folders[i].label)) open_folder(folders[i].dir);
        btn[i] = ImGui::GetItemID();
        note_help(folders[i].help);
    }
    text_scrolls(btn, top, 3, !g_look_frame);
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
        "Nintendo button prompts: \"UI Elements\" (Switch Buttons) by Mikkel 'Arks' Petersen, with permission.",
        "Movies: MPEG tables partly from pl_mpeg by Dominic Szablewski (MIT licence).",
        "Icon lettering: Pirata One by Rodrigo Fuenzalida and Nicole Fally (SIL Open Font Licence).",
        "Built with LLVM / llvm-mingw (Apache 2.0 with LLVM exception) and the mingw-w64 runtime.",
        "PCSX2 was the reference for the PS2 hardware during development.",
    };
    for (const char *c : credits) {
        ImGui::Bullet();
        ImGui::TextWrapped("%s", c);
    }
    /* the game's look scrolls by whole rows and rounds to the nearest one, which can stop up to
     * half a row short of the end: an empty row keeps the last line in view (owner, 2026-12-20) */
    if (g_look_frame) ImGui::Dummy(ImVec2(1, ImGui::GetFontSize()));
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

/* Select (the controller's Back) or Delete on a remap button: no button / key for it
 * (owner, 2026-12-15). Back counts on its release, and not when Start came with it (Back +
 * Start closes the menu). Backspace stays BACK (menu_sounds), as everywhere in the menu. */
static bool g_cleared;                  /* this frame: a remap was cleared */
static bool clear_pressed(void) {
    static ImGuiID armed;               /* Back went down on this remap button */
    if (g_cap_row >= 0 || !ImGui::IsItemFocused()) return false;
    ImGuiID id = ImGui::GetItemID();
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) return true;
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadBack, false)) armed = id;
    if (armed == id && ImGui::IsKeyDown(ImGuiKey_GamepadStart)) armed = 0;
    if (armed == id && ImGui::IsKeyReleased(ImGuiKey_GamepadBack)) { armed = 0; return true; }
    return false;
}

static void page_controls(void) {
    /* the game's look: rows on the band's lines (row_snap), each one row line high */
    bool look = g_look_frame;
    if (look) row_snap(); else ImGui::Spacing();
    if (look) ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(ImGui::GetStyle().CellPadding.x, 0));
    /* (the cell padding stays pushed to the table's end: each row reads it as it starts) */
    bool table = ImGui::BeginTable("controls", 3, (look ? 0 : ImGuiTableFlags_RowBg) | ImGuiTableFlags_SizingStretchSame);
    if (table) {
        ImGui::TableSetupColumn("Button");
        ImGui::TableSetupColumn("Controller");
        ImGui::TableSetupColumn("Keyboard");
        /* the column names are labels, not something to highlight (owner, 2026-12-15) */
        if (look) {
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers, k_row);
            for (int i = 0; i < 3; i++) {
                ImGui::TableSetColumnIndex(i);
                ImGui::TextUnformatted(ImGui::TableGetColumnName(i));
            }
        } else {
            ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
            ImGui::TableHeadersRow();
            ImGui::PopItemFlag();
        }
        for (int c = 0; c < CTL_COUNT; c++) {
            ImGui::PushID(c);
            ImGui::TableNextRow(0, look ? k_row : 0.0f);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(controls_label(c));
            ImGui::TableNextColumn();
            const char *pn = controls_pad_name(c);
            std::string pl = g_cap_row == c && g_cap_pad ? "press a button..." : (*pn ? pn : "-");
            if (ImGui::Button((pl + "##pad").c_str(), ImVec2(-1, 0))) {
                g_cap_row = c; g_cap_pad = 1; g_cap_t0 = GetTickCount64(); g_cap_armed = 0;
            }
            if (clear_pressed()) { controls_set_pad(c, ""); g_cleared = true; }
            note_help(c == CTL_FF    ? "The controller button for fast forward (toggle or hold: below)."
                      : c == CTL_FPS ? "The controller button that shows or hides the FPS counter."
                                     : "The controller button for this PS2 button.");
            ImGui::TableNextColumn();
            const char *kn = controls_key(c) ? controls_key_name(controls_key(c)) : "-";
            std::string kl = g_cap_row == c && !g_cap_pad ? "press a key..." : kn;
            if (ImGui::Button((kl + "##key").c_str(), ImVec2(-1, 0))) {
                g_cap_row = c; g_cap_pad = 0; g_cap_t0 = GetTickCount64(); g_cap_vk = 0;
            }
            if (clear_pressed()) { controls_set_key(c, 0); g_cleared = true; }
            note_help(c == CTL_FF    ? "The keyboard key for fast forward (toggle or hold: below)."
                      : c == CTL_FPS ? "The keyboard key that shows or hides the FPS counter."
                                     : "The keyboard key for this PS2 button.");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (look) ImGui::PopStyleVar();
    /* Reset to defaults on the row line right under the bindings (owner, 2026-12-20): the
     * table ends a few pixels past that line, where row_snap would skip a whole row */
    if (look) ImGui::SetCursorPosY(roundf(ImGui::GetCursorPosY() / k_row) * k_row); else ImGui::Spacing();
    if (ImGui::Button("Reset to defaults")) controls_reset();
    note_help("Back to the original layout (controller: A Cross, B Circle, X Square, Y Triangle; keyboard: Z X A S, "
              "arrows, Enter, Backspace, Q W 1 2; fast forward: left stick click, Tab; FPS counter: F3).");
    /* under a heading line without a word (owner, 2026-12-20): how the fast forward button
     * works, Toggle / Hold as the Video page's ON / OFF rows; Reset to defaults leaves it */
    row_snap();
    ImGui::SeparatorText("##ff_mode");
    for (const char *key : {"fast_forward_mode", "vibration"}) {
        int k = option_index("Controls", key);
        if (k >= 0) option_row(k);
    }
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
    static ImRect last_rect;           /* last frame: where the highlight was */
    static bool last_in_page;          /* ... in the page (also when scrolled out of sight) */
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
        bool back = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false);
        if (g_cleared) sound_request(SND_CANCEL);
        if (back && had_open) sound_request(SND_CANCEL);
        /* nothing open: back out a level (a setting -> its page's tab -> Resume; the top row -> Resume) */
        if (back && !had_open && last_nav) {
            if (last_in_page || last_rect.Min.y >= g_page_top - 1) g_back_req = BACK_TO_TAB;
            else g_back_req = BACK_TO_RESUME;   /* a tab or the top row; on Resume: stays, with the sound */
            if (g_back_req) sound_request(SND_CANCEL);
        }
        if (g.NavId != last_nav && last_nav && g.NavId && g.NavCursorVisible && now >= g_sound_quiet)
            sound_request(SND_CURSOR);
    } else if (!capturing) {
        sound_request(SND_CONFIRM);    /* the remap row just started waiting */
    }
    if (capturing) g_sound = SND_NONE;
    if (g_sound == SND_CONFIRM || g_sound == SND_CANCEL) g_sound_quiet = now + 0.15;
    /* a page turned: its sound has played (LB / RB, or the tab); the highlight then settles
     * on the new page by itself for a frame or two, no second cursor sound for that
     * (owner, 2026-12-15) */
    static int last_tab = -1;
    if (g_tab != last_tab && last_tab >= 0 && g_sound_quiet < now + 0.15) g_sound_quiet = now + 0.15;
    last_tab = g_tab;
    if (g_sound) audio_menu_sound(g_sound);
    g_sound = SND_NONE;
    last_nav = g.NavId;
    if (g.NavId && g.NavWindow) last_rect = ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[g.NavLayer]);
    last_in_page = g.NavWindow && (g.NavWindow->Flags & ImGuiWindowFlags_ChildWindow);
    had_open = g.OpenPopupStack.Size > 0 || g.ActiveId != 0;
    g_cleared = false;
}

/* ---- the game's own look (owner, 2026-12-15) ----------------------------------------
 * Inside the picture, the menu wears the art of the game's OPTIONS screen and its English
 * font (menu_art.c, read from the player's disc): laid out in the game's own pixels (the
 * picture's native size, e.g. 640 x 448), so the art is drawn texel for texel and the menu
 * is scaled with the picture like the game's own screens. ImGui still does the work (rows,
 * navigation, values); its boxes become transparent or dark, and the gold cursor of the
 * game marks the highlighted row. Without the art (or EP_MENU_LOOK=0) the plain look. */
struct GameFontColour { unsigned char r, g, b; bool bare; unsigned char er, eg, eb; float edge; };
static const GameFontColour k_font_cream = {228, 220, 198, false}, k_font_gold = {255, 214, 140, false},
                            k_font_yellow = {240, 230, 125, false}, k_font_bare = {255, 255, 255, true},
                            /* the prompt bar's words (OK, Back, Select in sys009): white, a red-brown
                             * edge all round (measured: 80, 16, 12) */
                            k_font_prompt = {255, 255, 255, false, 80, 16, 12, 2.2f},
                            /* ... or plain: white with the game's own dark edge (its texts) */
                            k_font_prompt_plain = {255, 255, 255, false, 0, 0, 0, 0};
static ImFont *g_gfont, *g_gtitle, *g_gyellow;  /* the game's letters: text, titles, a chosen value */
static ImFont *g_gprompt;                       /* ... as the prompt bar's words */
static ImFont *g_gprompt_plain;                 /* ... the same without the red-brown edge */
static ImFont *g_gbare;                         /* ... without an outline, tinted when drawn (look_letters) */
static ID3D11ShaderResourceView *g_art[MENU_ALL_COUNT];
static unsigned g_art_gen[MENU_ALL_COUNT];
static ID3D11ShaderResourceView *g_parts_hi;     /* MENU_PARTS, g_parts_hi_s times larger, its prompts sharp */
static unsigned g_parts_hi_gen;
static int g_parts_hi_s;
static float g_look_density = 1;                 /* picture texels per layout pixel (the internal resolution) */
static bool g_look_ok;
static int g_pic_nw;                             /* the picture's native width (game pixels) */

/* the font: one ImGui font source per colour, each letter the game's 24 x 24 cell with a
 * dark outline (the game draws a letter four times shifted by a texel on the diagonals,
 * then the letter: the GS dump of its OPTIONS screen), baked in colour (ImGui does not tint
 * coloured glyphs, so a colour is a font). Codes 0x20-0x7E and 0xA0-0xFF (the game's
 * table is Latin-1 there); other characters come from the plain font merged behind. */
static int gf_index(ImFontAtlas *, ImFontConfig *, ImWchar c) {
    return (c >= 0x20 && c <= 0x7E) || (c >= 0xA0 && c <= 0xFF) ? (int)c : 0;
}
static bool gf_contains(ImFontAtlas *, ImFontConfig *, int g) { return g != 0; }
static bool gf_src_init(ImFontAtlas *, ImFontConfig *) { return true; }
static bool gf_baked_init(ImFontAtlas *, ImFontConfig *src, ImFontBaked *b, void *) {
    if (!src->MergeMode) {                       /* the game's baseline: row 20 of 24 */
        b->Ascent = ImCeil(b->Size * 20.0f / 24.0f);
        b->Descent = -ImFloor(b->Size * 4.0f / 24.0f);
    }
    return true;
}
static float cell_at(const uint8_t c[24][24], float u, float v) {
    int x0 = (int)floorf(u), y0 = (int)floorf(v);
    float fx = u - (float)x0, fy = v - (float)y0, s = 0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            int x = x0 + i, y = y0 + j;
            if (x < 0 || y < 0 || x >= 24 || y >= 24) continue;
            s += c[y][x] * (i ? fx : 1 - fx) * (j ? fy : 1 - fy);
        }
    return s / 255.0f;
}
/* the same letter from the sharper font (gs/font_hi.c), as the game's own text has it at internal
 * resolution 2x and up: coverage at (u, v) in the cell, the average of a box `side` texels wide */
static float hi_at(const uint8_t *c, int n, int sc, float u, float v, float side) {
    float x0 = (u - side / 2) * sc, x1 = (u + side / 2) * sc, y0 = (v - side / 2) * sc, y1 = (v + side / 2) * sc, s = 0;
    for (int y = (int)floorf(y0); (float)y < y1; y++)
        for (int x = (int)floorf(x0); (float)x < x1; x++) {
            if (x < 0 || y < 0 || x >= n || y >= n) continue;
            float w = ((float)x + 1 < x1 ? (float)x + 1 : x1) - ((float)x > x0 ? (float)x : x0);
            float h = ((float)y + 1 < y1 ? (float)y + 1 : y1) - ((float)y > y0 ? (float)y : y0);
            s += c[y * n + x] * w * h;
        }
    return s / ((x1 - x0) * (y1 - y0)) / 255.0f;
}
static bool gf_load(ImFontAtlas *atlas, ImFontConfig *src, ImFontBaked *baked, void *, int gi, ImFontGlyph *out,
                    float *out_adv) {
    uint8_t cell[24][24];
    int adv;
    if (!menu_font_cell(gi, cell, &adv)) return false;
    float S = baked->Size, D = src->RasterizerDensity * baked->RasterizerDensity, k = S * D / 24.0f;
    float advance = (float)adv * S / 24.0f;
    if (out_adv) { *out_adv = advance; return true; }
    out->AdvanceX = advance;
    bool ink = false;
    for (int y = 0; y < 24 && !ink; y++)
        for (int x = 0; x < 24; x++) if (cell[y][x]) { ink = true; break; }
    if (!ink) return true;                       /* a space */
    const GameFontColour *col = (const GameFontColour *)src->FontData;
    float m = col->edge > 0 ? col->edge : 1;     /* the outline's reach in cell texels */
    int W = (int)ceilf((24 + 2 * m) * k), H = W; /* the cell and the outline on each side */
    ImFontAtlasRectId id = ImFontAtlasPackAddRect(atlas, W, H);
    if (id == ImFontAtlasRectId_Invalid) return false;
    ImTextureRect *r = ImFontAtlasPackGetRect(atlas, id);
    /* a sharper picture (not a title at native): the letters from the sharper font too */
    std::vector<uint8_t> hi;
    int hs = (int)ceilf(k - 0.01f);
    hs = hs < 2 ? 2 : hs > 12 ? 12 : hs;
    if (D > 1.5f) {
        hi.resize((size_t)(24 * hs) * (24 * hs));
        if (!font_hi_letter(gi, hs, hi.data())) hi.clear();
    }
    auto at = [&](float u, float v) {        /* cell_at: texel centres at whole numbers */
        return hi.empty() ? cell_at(cell, u, v) : hi_at(hi.data(), 24 * hs, hs, u + 0.5f, v + 0.5f, 1 / k);
    };
    std::vector<unsigned char> px((size_t)W * H * 4);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float u = ((float)x + 0.5f) / k - 0.5f - m, v = ((float)y + 0.5f) / k - 0.5f - m;
            float L = at(u, v), Sh = 0;
            if (col->edge > 0) {                 /* a thick edge all round: rings out to `edge` */
                for (int ring = 1; ring <= 3; ring++)
                    for (int d = 0; d < 16; d++) {
                        float rr = col->edge * (float)ring / 3, an = (float)d * 0.3926991f;
                        float o = at(u + rr * cosf(an), v + rr * sinf(an));
                        if (o > Sh) Sh = o;
                    }
                Sh = Sh * 3 > 1 ? 1 : Sh * 3;   /* solid, as the painted words' edge */
            } else
                for (int d = 0; d < 4; d++) {    /* the game's: the four diagonals */
                    float o = at(u + ((d & 1) ? 1.0f : -1.0f), v + ((d & 2) ? 1.0f : -1.0f));
                    if (o > Sh) Sh = o;
                }
            if (col->bare) Sh = 0;
            float a = L + Sh * (1 - L);
            unsigned char *p = &px[((size_t)y * W + x) * 4];
            float f = col->bare ? 1 : a > 0 ? L / a : 0;     /* the letter's share; the rest is edge */
            p[0] = (unsigned char)(col->r * f + col->er * (1 - f) + 0.5f);
            p[1] = (unsigned char)(col->g * f + col->eg * (1 - f) + 0.5f);
            p[2] = (unsigned char)(col->b * f + col->eb * (1 - f) + 0.5f);
            p[3] = (unsigned char)(a * 255 + 0.5f);
        }
    out->X0 = -m * S / 24.0f; out->Y0 = out->X0;   /* the outline's reach left of and above the cell */
    out->X1 = out->X0 + (float)W / D; out->Y1 = out->Y0 + (float)H / D;
    out->Visible = true;
    out->Colored = !col->bare;
    out->PackId = id;
    ImFontAtlasBakedSetFontGlyphBitmap(atlas, baked, src, out, r, px.data(), ImTextureFormat_RGBA32, W * 4);
    return true;
}
static const ImFontLoader *game_font_loader(void) {
    static ImFontLoader l;
    l.Name = "eternal poison";
    l.FontSrcInit = gf_src_init;
    l.FontSrcGetGlyphIndexFromCodepoint = gf_index;
    l.FontSrcContainsGlyph = gf_contains;
    l.FontBakedInit = gf_baked_init;
    l.FontBakedLoadGlyph = gf_load;
    return &l;
}
static ImFont *add_game_font(const GameFontColour *col, const char *fallback) {
    ImGuiIO &io = ImGui::GetIO();
    ImFontConfig c;
    c.FontLoader = game_font_loader();
    c.FontData = (void *)col;
    c.FontDataSize = (int)sizeof *col;
    c.FontDataOwnedByAtlas = false;
    c.SizePixels = 24;
    snprintf(c.Name, sizeof c.Name, "game font");
    ImFont *f = io.Fonts->AddFont(&c);
    if (f && fallback && GetFileAttributesA(fallback) != INVALID_FILE_ATTRIBUTES) {
        ImFontConfig m;
        m.MergeMode = true;
        m.DstFont = f;
        io.Fonts->AddFontFromFileTTF(fallback, 0, &m);
    }
    return f;
}

static ID3D11ShaderResourceView *art_srv_px(const void *rgba, int w, int h) {
    if (!rgba || !g_dev11) return NULL;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {rgba, (UINT)w * 4, 0};
    ID3D11Texture2D *tex = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    if (SUCCEEDED(g_dev11->CreateTexture2D(&td, &sd, &tex))) {
        g_dev11->CreateShaderResourceView(tex, NULL, &srv);
        tex->Release();
    }
    return srv;
}

static ID3D11ShaderResourceView *art_srv(const MenuTex *t) { return t ? art_srv_px(t->rgba, t->w, t->h) : NULL; }

/* MENU_PARTS for a picture S times the game's size: the texture enlarged as the sampler would,
 * with the prompt icons from their large pictures (gs/prompt_hi.c). Kept until either changes. */
static ID3D11ShaderResourceView *parts_hi(void) {
    const MenuTex *t = menu_art_tex(MENU_PARTS);
    int S = (int)(g_look_density + 0.5f);
    if (!t || !t->prompts || S < 2) return NULL;
    if (S > 6) S = 6;
    if (g_parts_hi && g_parts_hi_gen == t->gen && g_parts_hi_s == S) return g_parts_hi;
    if (g_parts_hi) { g_parts_hi->Release(); g_parts_hi = NULL; }
    int W = t->w * S, H = t->h * S;
    std::vector<uint8_t> px((size_t)W * H * 4);
    const uint8_t *src = (const uint8_t *)t->rgba;
    for (int y = 0; y < H; y++) {
        float v = ((float)y + 0.5f) / S - 0.5f;
        int y0 = (int)floorf(v), ya = y0 < 0 ? 0 : y0, yb = y0 + 1 < t->h ? y0 + 1 : t->h - 1;
        float fy = v - (float)y0;
        for (int x = 0; x < W; x++) {
            float u = ((float)x + 0.5f) / S - 0.5f;
            int x0 = (int)floorf(u), xa = x0 < 0 ? 0 : x0, xb = x0 + 1 < t->w ? x0 + 1 : t->w - 1;
            float fx = u - (float)x0;
            const uint8_t *a = src + (ya * t->w + xa) * 4, *b = src + (ya * t->w + xb) * 4;
            const uint8_t *c = src + (yb * t->w + xa) * 4, *d = src + (yb * t->w + xb) * 4;
            for (int k = 0; k < 4; k++)
                px[((size_t)y * W + x) * 4 + k] = (uint8_t)((a[k] * (1 - fx) + b[k] * fx) * (1 - fy) +
                                                            (c[k] * (1 - fx) + d[k] * fx) * fy + 0.5f);
        }
    }
    int x, y, w, h;
    for (int i = 0; prompt_hi_place(t->prompts, i, &x, &y, &w, &h); i++) {
        uint8_t *o = &px[((size_t)(y * S) * W + x * S) * 4];
        prompt_hi_picture(t->prompts, i, S, o, W);
        for (int j = 0; j < h * S; j++)              /* the menu blends straight alpha */
            for (int n = 0; n < w * S; n++) {
                uint8_t *q = o + ((size_t)j * W + n) * 4;
                for (int k = 0; k < 3 && q[3]; k++) {
                    int c = (q[k] * 255 + q[3] / 2) / q[3];
                    q[k] = (uint8_t)(c > 255 ? 255 : c);
                }
            }
    }
    g_parts_hi = art_srv_px(px.data(), W, H);
    g_parts_hi_gen = t->gen;
    g_parts_hi_s = S;
    return g_parts_hi;
}

/* when the menu opens: the art (the prompt bar again: the style may have changed), the fonts */
static void look_prepare(void) {
    const char *e = getenv("EP_MENU_LOOK");
    if (e && !strcmp(e, "0")) { g_look_ok = false; return; }
    bool ok = menu_art_load() != 0;
    for (int t = 0; t < MENU_TEX_COUNT && ok; t++) {
        const MenuTex *m = menu_art_tex(t);
        if (!m) { ok = false; break; }
        if (!g_art[t] || g_art_gen[t] != m->gen) {
            if (g_art[t]) g_art[t]->Release();
            g_art[t] = art_srv(m);
            g_art_gen[t] = m->gen;
        }
        if (!g_art[t]) ok = false;
    }
    if (ok && !g_gfont) {
        char fb[MAX_PATH];
        GetWindowsDirectoryA(fb, MAX_PATH);
        strcat(fb, "\\Fonts\\segoeui.ttf");
        g_gfont = add_game_font(&k_font_cream, fb);
        g_gtitle = add_game_font(&k_font_gold, fb);
        g_gyellow = add_game_font(&k_font_yellow, fb);
        g_gbare = add_game_font(&k_font_bare, NULL);
        g_gprompt = add_game_font(&k_font_prompt, NULL);
        g_gprompt_plain = add_game_font(&k_font_prompt_plain, NULL);
    }
    g_look_ok = ok && g_gfont && g_gtitle && g_gyellow && g_gbare && g_gprompt;
    /* the page headers in the OPTIONS lettering and the prompt bar's buttons (else the page's name
     * in the title font and the game's prompt bar) */
    g_f1_art = g_look_ok && menu_art_f1();
    for (int t = MENU_JB_ICONS; g_f1_art && t < MENU_F1_WORD_END; t++) {
        if (t > MENU_JB_ICONS && t < MENU_F1_WORD) continue;
        const MenuTex *m = menu_art_tex(t);
        if (!m) { g_f1_art = false; break; }
        if (!g_art[t] || g_art_gen[t] != m->gen) {
            if (g_art[t]) g_art[t]->Release();
            g_art[t] = art_srv(m);
            g_art_gen[t] = m->gen;
        }
        if (!g_art[t]) g_f1_art = false;
    }
}

/* a sprite of a texture (its .uad record), or a part of it (texels sx, sy, sw, sh of the
 * texture), drawn into the layout rectangle x0, y0 - x1, y1 (flip: mirrored) */
static void art_part(ImDrawList *dl, int t, float sx, float sy, float sw, float sh, float x0, float y0, float x1,
                     float y1, bool flip = false, bool flipv = false, ImU32 col = IM_COL32_WHITE) {
    const MenuTex *m = menu_art_tex(t);
    if (!m || !g_art[t]) return;
    /* The menu is drawn half a pixel off (overlay_draw): each pixel takes half of two
     * texels, the game's softness. An edge pixel would take half of what lies outside the
     * part in the texture (other art, or a see-through texel's leftover colour: a thin
     * line), so the outer half texel of each side repeats the part's own edge texel (a
     * clamp); the part keeps its size and joins stay closed (owner, 2026-12-15). */
    const float cut = 0.5f;
    /* three bands each way: the clamped edge, the part, the clamped edge */
    float kx = (x1 - x0) / sw, ky = (y1 - y0) / sh;
    float px[4] = {0, cut * kx, (sw - cut) * kx, sw * kx}, py[4] = {0, cut * ky, (sh - cut) * ky, sh * ky};
    ID3D11ShaderResourceView *hi = t == MENU_PARTS ? parts_hi() : NULL;
    /* (the enlarged texture: half of its smaller texels further in, or the sampler still takes
     * a little of what is outside) */
    const float in = hi ? cut + 0.5f / (float)g_parts_hi_s : cut;
    float ul = (sx + in) / m->w, ur = (sx + sw - in) / m->w;
    float vt = (sy + in) / m->h, vb = (sy + sh - in) / m->h;
    float u[4] = {ul, ul, ur, ur}, v[4] = {vt, vt, vb, vb};
    ImTextureRef tex((ImTextureID)(intptr_t)(hi ? hi : g_art[t]));
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++) {
            if (px[i + 1] <= px[i] || py[j + 1] <= py[j]) continue;
            float xa = flip ? x1 - px[i + 1] : x0 + px[i], xb = flip ? x1 - px[i] : x0 + px[i + 1];
            float ya = flipv ? y1 - py[j + 1] : y0 + py[j], yb = flipv ? y1 - py[j] : y0 + py[j + 1];
            dl->AddImage(tex, ImVec2(xa, ya), ImVec2(xb, yb), ImVec2(flip ? u[i + 1] : u[i], flipv ? v[j + 1] : v[j]),
                         ImVec2(flip ? u[i] : u[i + 1], flipv ? v[j] : v[j + 1]), col);
        }
}
static const MenuSprite *art_spr(int t, int i) {
    const MenuTex *m = menu_art_tex(t);
    return m && i < m->nspr ? &m->spr[i] : NULL;
}
static void art_sprite(ImDrawList *dl, int t, int i, float x, float y, bool flip = false) {
    const MenuSprite *s = art_spr(t, i);
    if (s) art_part(dl, t, (float)s->x, (float)s->y, (float)s->w, (float)s->h, x, y, x + s->w, y + s->h, flip);
}

/* a part of a texture (texels sx, sy, sw x sh) at x, y, its own size; and the same part
 * mirrored onto the other half of the screen (x -> W - x) */
static void art_at(ImDrawList *dl, int t, float sx, float sy, float sw, float sh, float x, float y, bool flip = false,
                   bool flipv = false) {
    art_part(dl, t, sx, sy, sw, sh, x, y, x + sw, y + sh, flip, flipv);
}
static void art_pair(ImDrawList *dl, int t, float sx, float sy, float sw, float sh, float x, float y, float W) {
    art_at(dl, t, sx, sy, sw, sh, x, y, true);                 /* the left one mirrored */
    art_at(dl, t, sx, sy, sw, sh, W - x - sw, y);
}

/* behind the menu: the game's OPTIONS screen, piece for piece as the game draws it (a GS
 * dump of that screen in rec12, 2026-12-15: tools/prims_at.py), for a screen W x H (the
 * game's 640 x 448; other sizes keep the pieces at the edges and the centre). sys009 =
 * MENU_PARTS, sys010 = MENU_FRAME; texel rectangles as the game reads them. */
static void look_backdrop(float W, float H, const char *title, bool frame = true) {
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    /* the half pixel the menu is moved by (overlay_draw) leaves a strip at the top and left: at a
     * higher internal resolution the game showed there */
    dl->PushClipRect(ImVec2(-1, -1), ImVec2(W, H));
    dl->AddRectFilled(ImVec2(-1, -1), ImVec2(W, H), IM_COL32(0, 0, 0, 255));
    dl->PopClipRect();
    const MenuSprite *bg = art_spr(MENU_BG, 0);
    if (bg) art_part(dl, MENU_BG, (float)bg->x, (float)bg->y, (float)bg->w, (float)bg->h, 0, 0, W, H);
    float c = floorf(W / 2), dy = H - 448;     /* bottom pieces follow the bottom edge */
    /* the ornament column down the left side */
    art_at(dl, MENU_PARTS, 0, 48, 56, 72, 24, 45, false, true);
    for (float y = 118; y < 328 + dy - 1; y += 42) art_at(dl, MENU_PARTS, 0, 0, 56, 48, 24, y);
    art_at(dl, MENU_PARTS, 0, 48, 56, 72, 24, 328 + dy);
    if (!frame) return;                        /* the banner, corners and bottom: look_menu_frame */
    /* the bottom ribbon: one piece mirrored left of the centre, one right; the corner
     * shades over its ends; the prompt bar (OK, Back, Select: the prompt style's) */
    art_at(dl, MENU_PARTS, 0, 208, 256, 48, c - 256, 400 + dy, true);
    art_at(dl, MENU_PARTS, 0, 208, 256, 48, c, 400 + dy);
    art_pair(dl, MENU_PARTS, 152, 0, 64, 120, 0, 328 + dy, W);
    art_at(dl, MENU_PARTS, 0, 120, 256, 40, c - 180, 404 + dy);
    art_at(dl, MENU_PARTS, 96, 160, 104, 40, c + 76, 404 + dy);
    /* the banner: mirrored left of the centre, its end pieces at the edges */
    art_at(dl, MENU_FRAME, 0, 0, 256, 96, c - 256, 0, true);
    art_at(dl, MENU_FRAME, 0, 0, 256, 96, c, 0);
    for (float x = c - 256; x > 64; x -= 256) art_at(dl, MENU_FRAME, 0, 0, 256, 96, x - 256, 0, false);   /* wider screens */
    for (float x = c + 256; x < W - 64; x += 256) art_at(dl, MENU_FRAME, 0, 0, 256, 96, x, 0, true);
    art_pair(dl, MENU_FRAME, 0, 96, 64, 96, 0, 0, W);
    /* the corner ornaments (three pieces each side) */
    art_pair(dl, MENU_PARTS, 32, 160, 64, 48, 96, 0, W);
    art_pair(dl, MENU_PARTS, 56, 0, 96, 88, 0, 0, W);
    art_pair(dl, MENU_PARTS, 104, 88, 48, 32, 0, 0, W);
    /* the page's name where the game writes OPTIONS (a picture there: here its letters) */
    if (title && g_gtitle) {
        std::string t(title);
        for (char &ch : t) ch = (char)toupper((unsigned char)ch);
        float fs = 36;
        ImVec2 sz = g_gtitle->CalcTextSizeA(fs, FLT_MAX, 0, t.c_str());
        dl->AddText(g_gtitle, fs, ImVec2(floorf(c - sz.x / 2), 28), IM_COL32_WHITE, t.c_str());
    }
}

/* over the menu: the game's gold cursor at the highlighted row (keyboard / controller),
 * as the game draws it (the GS dump): the swirl sprite at its own size 38 texels left of
 * and 11 above the row's text, then a 256-texel line piece, then the thin line to the
 * right edge. For the buttons and pages above the rows and in the questions, the thin
 * line alone under the item. */
/* the game's scrollbar (its OPTIONS screen, sys010) for the page being drawn (a child
 * window): the shaft with its ornamental tip (texels 68-215 x 152-176, lying down in the
 * texture: drawn upright, mirrored so both ends have the tip) and the bead knob (240, 152,
 * 16 x 32) at x 600 as the game's. A click or drag on it scrolls (whole rows). */
static void look_scrollbar(float W) {
    ImGuiWindow *w = ImGui::GetCurrentWindow();
    float smax = w->ScrollMax.y;
    const MenuTex *m = menu_art_tex(MENU_FRAME);
    if (smax <= 0 || !m || !g_art[MENU_FRAME]) return;
    float cx = W - 32, y0 = w->Pos.y, y1 = w->Pos.y + w->Size.y, mid = floorf((y0 + y1) / 2);
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    ImTextureRef tex((ImTextureID)(intptr_t)g_art[MENU_FRAME]);
    ImU32 col = ImGui::GetColorU32(ImVec4(1, 1, 1, 1));
    float tw = (float)m->w, th = (float)m->h;
    float v0 = 152.5f / th, v1 = 176.0f / th;            /* (row 151 is other art) */
    float len = mid - y0 < 147 ? mid - y0 : 147;
    float u0 = 68.0f / tw, u1 = (68.0f + len) / tw;
    ImVec2 a(cx - 12, y0), b(cx + 12, y0), c(cx + 12, mid), d(cx - 12, mid);
    dl->AddImageQuad(tex, a, b, c, d, ImVec2(u0, v0), ImVec2(u0, v1), ImVec2(u1, v1), ImVec2(u1, v0), col);
    a = ImVec2(cx - 12, mid); b = ImVec2(cx + 12, mid); c = ImVec2(cx + 12, y1); d = ImVec2(cx - 12, y1);
    dl->AddImageQuad(tex, a, b, c, d, ImVec2(u1, v0), ImVec2(u1, v1), ImVec2(u0, v1), ImVec2(u0, v0), col);
    float ky = floorf(y0 + w->Scroll.y / smax * (y1 - y0 - 32));
    art_part(dl, MENU_FRAME, 240, 152, 16, 32, cx - 8, ky, cx + 8, ky + 32, false, false, col);
    ImGuiIO &io = ImGui::GetIO();
    static bool drag;
    if (io.MouseClicked[0] && ImRect(cx - 12, y0, cx + 12, y1).Contains(io.MousePos)) drag = true;
    if (!io.MouseDown[0]) drag = false;
    if (drag) {
        float f = (io.MousePos.y - y0 - 16) / (y1 - y0 - 32);
        f = f < 0 ? 0 : f > 1 ? 1 : f;
        ImGui::SetScrollY(roundf(f * smax / k_row) * k_row);
    }
}

static void look_cursor(void) {
    ImGuiContext &g = *GImGui;
    if (!g.NavCursorVisible || !g.NavId || !g.NavWindow) return;
    if (g.NavWindow->Flags & ImGuiWindowFlags_Modal) return;    /* look_question marks its own choice */
    ImRect r = ImGui::WindowRectRelToAbs(g.NavWindow, g.NavWindow->NavRectRel[g.NavLayer]);
    /* a button scrolled out of the page with its text (text_scrolls): no cursor */
    if ((g.NavWindow->Flags & ImGuiWindowFlags_ChildWindow) && !(g.NavWindow->Flags & ImGuiWindowFlags_Popup) &&
        !g.NavWindow->InnerRect.Overlaps(r)) return;
    /* a tab: no line under it, its brighter colour marks it (owner, 2026-12-15) */
    if (!(g.NavWindow->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Popup)) && r.Min.y >= g_tabs_top - 1 &&
        r.Min.y < g_page_top - 1) return;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    if (r.Min.y < g_page_top - 1 || (g.NavWindow->Flags & ImGuiWindowFlags_Popup)) {
        art_part(dl, MENU_FRAME, 64, 144, 192, 8, r.Min.x - 4, r.Max.y - 3, r.Max.x + 4, r.Max.y + 5);
        return;
    }
    /* as the game: 38 left of the text (x 40), 11 above it; with the rows on the band's
     * lines the ring (50 in, 12 down) sits on one of its circles (x 52) */
    /* 2 left and 1 up of the game's offsets, matched by eye against the game (owner, 2026-12-15) */
    float x = g_page_left - 40, y = floorf((r.Min.y + r.Max.y) / 2 - 12) - 12;
    float right = g.NavWindow->InnerRect.Max.x + 12;
    /* the texel rectangles exactly as the game reads them: one texel more than drawn (193
     * into 192; the line piece 257 x 25 into 256 x 24), which sets where its line falls */
    art_part(dl, MENU_FRAME, 64, 96, 193, 48, x, y, x + 192, y + 48);
    float lx = x + 192;
    if (lx < right) {
        float w = right - lx < 256 ? right - lx : 256;
        art_part(dl, MENU_FRAME, 0, 232, w * 257.0f / 256.0f, 25, lx, y + 17, lx + w, y + 41);
        lx += w;
    }
    if (lx < right) art_part(dl, MENU_FRAME, 64, 144, 193, 8, lx, y + 32, right, y + 40);
}

/* ---- a question in the game's message box, piece for piece as the game draws "Exit without
 * saving changes?" on its OPTIONS screen (GS dumps of rec15, 2026-12-15; ev_win2 = MENU_BOX).
 * The picture behind is not darkened. */
/* letters as the game draws them: the 24 x 24 cells scaled to size, at fractions of a pixel */
static void look_letters(ImDrawList *dl, const char *text, float x, float y, float size, ImU32 col) {
    ImFontBaked *b = g_gbare->GetFontBaked(24, g_look_density);   /* (never pushed: it has no density of its own) */
    for (const char *p = text; *p; p++) b->FindGlyph((unsigned char)*p);   /* all in the atlas before drawing */
    dl->PushTexture(ImGui::GetIO().Fonts->TexRef);
    float k = size / 24;
    for (const char *p = text; *p; p++) {
        const ImFontGlyph *g = b->FindGlyph((unsigned char)*p);
        if (g->Visible) {
            dl->PrimReserve(6, 4);
            dl->PrimRectUV(ImVec2(x + g->X0 * k, y + g->Y0 * k), ImVec2(x + g->X1 * k, y + g->Y1 * k),
                           ImVec2(g->U0, g->V0), ImVec2(g->U1, g->V1), col);
        }
        x += g->AdvanceX * k;
    }
    dl->PopTexture();
}
static float look_letters_width(const char *text, float size) {
    float w = 0;
    for (const char *p = text; *p; p++) w += g_gbare->GetFontBaked(24, g_look_density)->GetCharAdvance((unsigned char)*p);
    return w * size / 24;
}
/* BACK (B, Backspace) in a question: the same as No. ImGui closes dropdowns by itself on it, but not modals */
static bool question_back(void) {
    return !ImGui::IsWindowAppearing() && (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
                                           ImGui::IsKeyPressed(ImGuiKey_Backspace, false));
}
/* the question `name` (opened with OpenPopup): 1 = Yes was chosen. No and BACK close it. */
static bool look_question(const char *name, const char *text, float W, float H) {
    /* more than one line: the box grows between its corners */
    int lines = 1;
    for (const char *p = text; *p; p++) lines += *p == '\n';
    float more = 24.0f * (float)(lines - 1);
    float x = floorf((W - 640) / 2) + 77, y = floorf((H - 448) / 2) + 168 - floorf(more / 2);
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(496, 112 + more), ImGuiCond_Always);
    if (!ImGui::BeginPopupModal(name, NULL, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                                ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                                                ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings))
        return false;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PushClipRectFullScreen();
    if (lines == 1) art_part(dl, MENU_BOX, 0, 0, 496, 112, x, y, x + 496, y + 112);
    else {
        art_part(dl, MENU_BOX, 0, 0, 496, 16, x, y, x + 496, y + 16);
        art_part(dl, MENU_BOX, 0, 16, 496, 80, x, y + 16, x + 496, y + 96 + more);
        art_part(dl, MENU_BOX, 0, 96, 496, 16, x, y + 96 + more, x + 496, y + 112 + more);
    }
    /* the question: 20-pixel letters, a soft shadow below right */
    for (const char *p = text; p; y += 24) {
        const char *e = strchr(p, '\n');
        std::string t(p, e ? (size_t)(e - p) : strlen(p));
        float tx = x + 245 - look_letters_width(t.c_str(), 20) / 2;
        look_letters(dl, t.c_str(), tx + 0.8125f, y + 18.8125f, 20, IM_COL32(0, 0, 0, 255));
        look_letters(dl, t.c_str(), tx, y + 18, 20, IM_COL32(223, 223, 223, 255));
        p = e ? e + 1 : NULL;
    }
    y -= 24;                                         /* the last line's place: the choices under it */
    static const char *const word[2] = {"Yes", "No"};
    int chosen = -1;
    for (int i = 0; i < 2; i++) {
        float sx = x + 196.0f * (float)i;            /* Yes; No 196 to the right */
        ImGui::SetCursorScreenPos(ImVec2(sx + 47, y + 62));
        ImGui::PushID(i);
        if (ImGui::InvisibleButton("##choice", ImVec2(196, 38), ImGuiButtonFlags_EnableNav)) chosen = i;
        ImGui::PopID();
        ImGuiIO &io = ImGui::GetIO();
        /* one choice is always lit, the one Enter / A takes: Yes at first; the mouse moves it */
        if ((i == 0 && ImGui::IsWindowAppearing()) ||
            (ImGui::IsItemHovered() && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0)))
            ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        bool lit = ImGui::IsItemFocused();
        if (lit) {
            /* the glow breathes once a second: 15 frames up, 45 down */
            float f = (float)fmod(ImGui::GetTime(), 1.0) * 60, a = f < 15 ? f / 15 : (60 - f) / 45;
            art_part(dl, MENU_BOX, 176, 112, 208, 16, sx + 41, y + 70, sx + 249, y + 86, false, false,
                     IM_COL32(255, 255, 255, (int)(a * 255)));
            art_part(dl, MENU_BOX, 48, 112, 128, 8, sx + 81, y + 90, sx + 209, y + 98);
        }
        float size = lit ? 25.0f : 20.0f, o = size / 24;
        ImU32 edge = lit ? IM_COL32(147, 0, 52, 255) : IM_COL32(4, 8, 6, 255);
        float wx = sx + 144.5f - look_letters_width(word[i], size) / 2, wy = y + (lit ? 64.0f : 69.0f);
        for (int d = 0; d < 4; d++)
            look_letters(dl, word[i], wx + (d & 1 ? o : -o), wy + (d & 2 ? o : -o), size, edge);
        look_letters(dl, word[i], wx, wy, size, lit ? IM_COL32(255, 243, 143, 255) : IM_COL32(149, 145, 127, 255));
    }
    dl->PopClipRect();
    if (chosen == 1 || (chosen < 0 && question_back())) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return chosen == 0;
}

/* ---- the values in the game's look. Each is one ImGui item across the value column
 * (an invisible button: the row's cursor, BACK and the sounds work as for any item);
 * Left / Right change it (nav_nudge), A acts, the mouse clicks the parts. */
static ImRect look_value_item(bool *pressed, bool *by_mouse) {
    float w = ImGui::GetContentRegionAvail().x;
    /* EnableNav: an invisible button is skipped by keyboard / pad navigation otherwise */
    *pressed = ImGui::InvisibleButton("##v", ImVec2(w > 1 ? w : 1, ImGui::GetFrameHeight()),
                                      ImGuiButtonFlags_EnableNav);
    *by_mouse = *pressed && GImGui->NavActivateId != ImGui::GetItemID();
    return ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
}
static ImU32 look_alpha(float a) {          /* white at a (and the disabled fade) */
    return ImGui::GetColorU32(ImVec4(1, 1, 1, a));
}

/* the words fit side by side (2 or 3 of them, each in its share of the column) */
static bool look_choice_fits(const std::vector<std::string> &labels) {
    size_t n = labels.size();
    if (n < 2 || n > 3) return false;
    float slot = ImGui::GetContentRegionAvail().x / n, fs = ImGui::GetFontSize();
    for (const std::string &l : labels)
        if (g_gfont->CalcTextSizeA(fs, FLT_MAX, 0, l.c_str()).x > slot - fs * 0.5f) return false;
    return true;
}

/* ON  OFF: the words side by side, the chosen one yellow (the game's OPTIONS screen); A
 * takes the next, a click the word clicked */
static bool look_choice(const std::vector<std::string> &labels, int *idx) {
    bool pressed, mouse;
    ImRect r = look_value_item(&pressed, &mouse);
    int n = (int)labels.size(), was = *idx;
    float slot = r.GetWidth() / n, fs = ImGui::GetFontSize();
    if (pressed) {
        int i = mouse ? (int)((ImGui::GetIO().MousePos.x - r.Min.x) / slot) : (*idx + 1) % n;
        *idx = i < 0 ? 0 : i >= n ? n - 1 : i;
    }
    float f = (float)*idx;
    if (nav_nudge(&f, 1, 0, (float)(n - 1))) *idx = (int)f;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    for (int i = 0; i < n; i++)
        dl->AddText(i == *idx ? g_gyellow : g_gfont, fs, ImVec2(floorf(r.Min.x + slot * i), r.Min.y),
                    look_alpha(i == *idx ? 1.0f : 0.5f), labels[i].c_str());
    return *idx != was;
}

/* < value >: Left / Right step through the list, A (or a click on the value) opens it
 * as a popup; the arrows are the game's slider chevrons, dark at the ends */
static bool look_arrows(const std::vector<std::string> &labels, int *idx) {
    bool pressed, mouse;
    ImRect r = look_value_item(&pressed, &mouse);
    int n = (int)labels.size(), was = *idx;
    float fs = ImGui::GetFontSize(), aw = 24, cy = floorf((r.Min.y + r.Max.y) / 2);
    bool hot = ImGui::IsItemFocused() || ImGui::IsItemHovered();
    if (pressed) {
        float mx = ImGui::GetIO().MousePos.x;
        if (mouse && mx < r.Min.x + aw) { if (*idx > 0) (*idx)--; }
        else if (mouse && mx > r.Max.x - aw) { if (*idx < n - 1) (*idx)++; }
        else ImGui::OpenPopup("##list");
    }
    float f = (float)*idx;
    if (nav_nudge(&f, 1, 0, (float)(n - 1))) *idx = (int)f;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImU32 col = look_alpha(1);
    art_part(dl, MENU_PARTS, 217, hot && *idx > 0 ? 0.0f : 24.0f, 23, 24, r.Min.x, cy - 12, r.Min.x + aw - 1, cy + 12,
             true, false, col);
    art_part(dl, MENU_PARTS, 217, hot && *idx < n - 1 ? 0.0f : 24.0f, 23, 24, r.Max.x - aw + 1, cy - 12, r.Max.x,
             cy + 12, false, false, col);
    const char *t = *idx >= 0 && *idx < n ? labels[*idx].c_str() : "";
    float x0 = r.Min.x + aw + 4, x1 = r.Max.x - aw - 4;
    float tw = g_gyellow->CalcTextSizeA(fs, FLT_MAX, 0, t).x;
    if (tw <= x1 - x0) dl->AddText(g_gyellow, fs, ImVec2(floorf((x0 + x1 - tw) / 2), r.Min.y), col, t);
    else {                                  /* too long: cut with "..." */
        ImGui::PushFont(g_gyellow, 0.0f);
        ImGui::RenderTextEllipsis(dl, ImVec2(x0, r.Min.y), ImVec2(x1, r.Max.y), x1, t, NULL, NULL);
        ImGui::PopFont();
    }
    ImGui::SetNextWindowPos(ImVec2(r.Min.x, r.Max.y));
    ImGui::SetNextWindowSizeConstraints(ImVec2(r.GetWidth(), 0), ImVec2(FLT_MAX, fs * 11));
    if (ImGui::BeginPopup("##list")) {
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, g_style_game.ItemSpacing);   /* not the page's row gap */
        for (int i = 0; i < n; i++) {
            if (ImGui::Selectable(labels[i].c_str(), i == *idx)) *idx = i;
            if (i == *idx) ImGui::SetItemDefaultFocus();
        }
        ImGui::PopStyleVar();
        ImGui::EndPopup();
    }
    return *idx != was;
}

/* the game's slider (its OPTIONS screen; sys009 texels): minus, a row of chevrons
 * (copper, pointing left, up to the knob; grey after it), the bead knob, plus; the
 * number after it. Mouse: drag on the row, click minus / plus. Left / Right: the
 * caller's nav_nudge. Returns true when the mouse changed *v. */
static bool look_slider(float *v, float lo, float hi, float step, const char *text) {
    bool pressed, mouse;
    ImRect r = look_value_item(&pressed, &mouse);
    ImGuiContext &g = *GImGui;
    float fs = ImGui::GetFontSize(), cy = floorf((r.Min.y + r.Max.y) / 2);
    float x0 = r.Min.x, x1 = r.Max.x - fs * 2.6f;       /* minus at x0, plus ending at x1 */
    float t0 = x0 + 24 + 12, t1 = x1 - 24 - 12;         /* the chevrons' centres */
    float was = *v;
    if (ImGui::IsItemActive() && g.ActiveIdSource == ImGuiInputSource_Mouse && t1 > t0) {
        float cx = g.IO.MouseClickedPos[0].x;
        if (cx >= t0 - 8 && cx <= t1 + 8) {
            float f = (g.IO.MousePos.x - t0) / (t1 - t0);
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            *v = lo + f * (hi - lo);
        } else if (ImGui::IsItemActivated()) {
            if (cx < t0) *v -= step;
            else if (cx < x1 + 4) *v += step;
            *v = *v < lo ? lo : *v > hi ? hi : *v;
        }
    }
    bool hot = ImGui::IsItemFocused() || ImGui::IsItemHovered() || ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImU32 col = look_alpha(1);
    float f = hi > lo ? (*v - lo) / (hi - lo) : 0, kx = floorf(t0 + f * (t1 - t0));
    /* sys009 parts start one texel in where other art touches them (texel column 215, row
     * 47): the filtering would pick it up, a thin line (owner, 2026-12-15); the minus
     * itself is texels 220-236 */
    art_part(dl, MENU_PARTS, 218, hot && *v > lo ? 80.0f : 96.0f, 22, 16, x0 + 2, cy - 8, x0 + 24, cy + 8, false,
             false, col);
    for (float c = t0; c <= t1 + 0.5f; c += 14) {
        if (fabsf(c - kx) < 9) continue;
        if (c < kx) art_part(dl, MENU_PARTS, 217, 49, 23, 31, c - 12, cy - 15, c + 11, cy + 16, true, false, col);
        else art_part(dl, MENU_PARTS, 217, hot ? 0.0f : 24.0f, 23, 24, c - 11, cy - 12, c + 12, cy + 12, false, false,
                      col);
    }
    art_part(dl, MENU_PARTS, 240, 49, 16, 39, kx - 8, cy - 19, kx + 8, cy + 20, false, false, col);
    art_part(dl, MENU_PARTS, 224, hot && *v < hi ? 160.0f : 184.0f, 24, 24, x1 - 24, cy - 12, x1, cy + 12, false,
             false, col);
    float tw = g_gfont->CalcTextSizeA(fs, FLT_MAX, 0, text).x;
    dl->AddText(g_gfont, fs, ImVec2(floorf(r.Max.x - tw), r.Min.y), col, text);
    return *v != was;
}

/* the game look's ImGui colours: no window, dark brown fields, gold marks, no ImGui
 * highlight frame (the cursor is the game's) */
static void look_style(ImGuiStyle &st) {
    st.WindowRounding = 0; st.FrameRounding = 2; st.TabRounding = 2; st.GrabRounding = 2; st.ChildRounding = 0;
    st.WindowBorderSize = 0; st.ChildBorderSize = 0; st.FrameBorderSize = 0; st.PopupBorderSize = 1;
    st.WindowPadding = ImVec2(10, 4); st.ItemSpacing = ImVec2(10, 4); st.FramePadding = ImVec2(6, 0);
    st.ScrollbarSize = 10;
    st.SeparatorTextPadding.y = 0;          /* a heading is one row high (row_snap) */
    ImVec4 *c = st.Colors;
    c[ImGuiCol_Text] = ImVec4(0.89f, 0.86f, 0.78f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.58f, 0.50f, 1);
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.12f, 0.09f, 0.06f, 0.96f);
    c[ImGuiCol_Border] = ImVec4(0.55f, 0.42f, 0.22f, 0.8f);
    c[ImGuiCol_FrameBg] = ImVec4(0.08f, 0.06f, 0.04f, 0.45f);
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_FrameBgActive] = ImVec4(0.30f, 0.22f, 0.10f, 0.55f);
    c[ImGuiCol_Button] = ImVec4(0.08f, 0.06f, 0.04f, 0.45f);
    c[ImGuiCol_ButtonHovered] = c[ImGuiCol_ButtonActive] = ImVec4(0.36f, 0.26f, 0.10f, 0.65f);
    c[ImGuiCol_Header] = ImVec4(0.30f, 0.22f, 0.10f, 0.45f);
    c[ImGuiCol_HeaderHovered] = c[ImGuiCol_HeaderActive] = ImVec4(0.40f, 0.30f, 0.12f, 0.6f);
    c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabHovered] = ImVec4(0.72f, 0.53f, 0.20f, 0.65f);    /* the highlight on it: clearly not just the open page */
    c[ImGuiCol_TabSelected] = ImVec4(0.40f, 0.30f, 0.12f, 0.6f);
    c[ImGuiCol_TabSelectedOverline] = ImVec4(0.95f, 0.75f, 0.40f, 1);
    c[ImGuiCol_Separator] = ImVec4(0.55f, 0.42f, 0.22f, 0.6f);
    c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = c[ImGuiCol_SliderGrabActive] = ImVec4(0.96f, 0.80f, 0.45f, 1);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0.2f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.55f, 0.45f, 0.30f, 0.8f);
    c[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0, 0, 0, 0);   /* the header is a row like the others */
    c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_TableBorderLight] = ImVec4(0.55f, 0.42f, 0.22f, 0.5f);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(0, 0, 0, 0.12f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = ImVec4(0.20f, 0.14f, 0.07f, 1);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0);     /* the game's box leaves the screen as it is */
}

extern "C" int overlay_menu_styled(void) {
    if (g_ready && !g_open && (g_dlog_open || jukebox_page_is_open() || gallery_frame_shown() || card_header_shown() || options_bar_shown() || movie_subtitle())) return 1;   /* the dialogue log, the Jukebox screen, the Gallery's frame, the Load / save header: the game's look */
    return g_ready && g_open && g_look_ok && (g_first || !(g_tab == TAB_SHADER && g_tab_request < 0));
}

/* what the first start's question sets; everything else recommended is the default already. The shader
 * compiles for about 15 s the first time; with the cache a second or so from then on */
static const char *const k_recommended[][2] = {
    {"shader", "eternal-poison/crt-consumer.slangp"},
    {"shader_cache", "true"},
    {"background", "shaders/eternal-poison/backgrounds/ornament-wall.png"},
    {"background_brightness", "80"},
};

extern "C" void overlay_first_start(void) {
    extern double g_title_at;
    static int state;                    /* 0 waiting for the title, 1 done */
    static bool note;                    /* after Yes: the picture changes only when the shader is compiled */
    if (g_first_yes && !g_open) {
        if (shaders_compiling()) { overlay_toast("Preparing the shader...", 1); note = true; }
        else { if (note) overlay_toast(NULL, 0); note = g_first_yes = false; }
    }
    if (state || !g_ready || g_open || g_title_at < 0 || host_seconds() < g_title_at + 2.5) return;
    state = 1;
    const char *test = getenv("EP_FIRST_START");      /* tests: ask in a scripted run; yes / no answers */
    if (!test && (getenv("EP_PAD_SCRIPT") || getenv("EP_RECORD") || config_bool("General", "first_start_asked"))) return;
    char path[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH - 80);
    char *slash = n ? strrchr(path, '\\') : NULL;
    if (!slash) return;
    sprintf(slash + 1, "shaders/%s", k_recommended[0][1]);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
        ep_log("overlay", "first start: no shaders installed, not asked");
        return;
    }
    look_prepare();
    g_first = true;
    g_first_yes = false;
    g_open = 1;
    ep_log("overlay", "first start: asking about the recommended settings");
}

/* the question alone; the answers count after a moment (a button pressed for the title) */
static void first_question(bool look, float width, float height) {
    static const char *const text = "This looks like your first time playing the game.\n"
                                    "Would you like to apply the\nrecommended graphical settings?";
    static double since;
    static bool was;
    double now = ImGui::GetTime();
    if (!was) { was = true; since = now; ImGui::OpenPopup("first"); }
    bool yes = false;
    /* no key has moved a highlight yet: without it ImGui takes no Enter / A */
    ImGui::SetNavCursorVisible(true);
    if (look) yes = look_question("first", text, width, height);
    else {
        ImGui::SetNextWindowPos(ImVec2(width / 2, height / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("first", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
            ImGui::TextUnformatted(text);
            yes = ImGui::Button("Yes");
            ImGui::SameLine();
            if (ImGui::Button("No") || question_back()) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    bool closed = !yes && !ImGui::IsPopupOpen("first");
    const char *test = getenv("EP_FIRST_START");
    if (test && now - since > 2) {       /* as a player would: Enter, or Backspace (BACK) */
        ImGuiKey k = !strcmp(test, "yes") ? ImGuiKey_Enter : ImGuiKey_Backspace;
        since = now;
        ImGui::GetIO().AddKeyEvent(k, true);
        ImGui::GetIO().AddKeyEvent(k, false);
    }
    if (now - since < 0.7 && !test) {
        if (closed) ImGui::OpenPopup("first");
        return;
    }
    if (yes) {
        for (auto &r : k_recommended) config_set("Video", r[0], r[1]);
        shaders_reload();
        g_first_yes = true;
    }
    if (yes || closed) overlay_set_open(0);
}

/* ---- the Jukebox screen (jukebox.c) ---------------------------------------------------
 * The look of the game's OPTIONS screen (docs/SOUNDTRACK.md "Options look"; a GS dump of
 * that screen opening, 2026-12-18): ev107 behind, the banner and its end pieces with the word
 * dropping 96 px, the small corners 120 px with them, the big corners 144 px ten frames
 * later; each p = sin(90 deg x k / 15) over 15 frames (k: 60 Hz frames), faded in with p.
 * The bottom border and the prompt bar rise 120 px with the banner, over black: the game's
 * background (sbg000) goes from its picture to black between rows 392 and 408, so the prompts
 * stand on black; ev107 gets the same. The game's fades to black before and after
 * (jukebox.h), unless [General] improved_menus. Drawn into the picture in the game's
 * own pixels, half a pixel off as the menu (overlay_draw). */
/* ---- the OPTIONS screen's frame, shared by the Jukebox and Gallery screens --------------
 * (owner, 2026-12-19: the same look). Game pixels: W wide, the 640 x 448 picture's centre c, dy
 * below it. p: the banner's slide (0..1), q: the big corners' (10 frames later); m: the
 * brightness of everything (the Gallery's fades to black: the colour times m, as a black layer
 * over it would make it; an opacity would let what lies under show through). */
static ImU32 look_col(float a, float m = 1) {
    int v = (int)(a * 255.0f + 0.5f), g = (int)(m * 255.0f + 0.5f);
    return IM_COL32(g, g, g, v < 0 ? 0 : v > 255 ? 255 : v);
}
static void look_put(ImDrawList *dl, int t, float sx, float sy, float sw, float sh, float x, float y, bool flip, float a, float m = 1) {
    if (a > 0) art_part(dl, t, sx, sy, sw, sh, x, y, x + sw, y + sh, flip, false, look_col(a, m));
}
static void look_pair(ImDrawList *dl, float W, int t, float sx, float sy, float sw, float sh, float x, float y, float a, float m = 1) {
    look_put(dl, t, sx, sy, sw, sh, x, y, true, a, m);
    look_put(dl, t, sx, sy, sw, sh, W - x - sw, y, false, a, m);
}
/* black under the prompts, as on OPTIONS (its background goes to black between rows 392 and 408) */
static void look_black_bottom(ImDrawList *dl, float W, float H, float dy) {
    const ImU32 b0 = IM_COL32(0, 0, 0, 0), b1 = IM_COL32(0, 0, 0, 97), b2 = IM_COL32(0, 0, 0, 255);
    dl->AddRectFilledMultiColor(ImVec2(-1, 392 + dy), ImVec2(W, 400 + dy), b0, b0, b1, b1);
    dl->AddRectFilledMultiColor(ImVec2(-1, 400 + dy), ImVec2(W, 408 + dy), b1, b1, b2, b2);
    dl->AddRectFilled(ImVec2(-1, 408 + dy), ImVec2(W, H), b2);
}
/* the bottom border and its corner shades, rising 120 px with the banner */
static void look_frame_bottom(ImDrawList *dl, float W, float c, float dy, float p, float m) {
    float yf = dy + 120.0f * (1 - p);
    look_put(dl, MENU_PARTS, 0, 208, 256, 48, c - 256, 400 + yf, true, p, m);
    look_put(dl, MENU_PARTS, 0, 208, 256, 48, c, 400 + yf, false, p, m);
    look_pair(dl, W, MENU_PARTS, 152, 0, 64, 120, 0, 328 + yf, p, m);
}
/* the small corners' shadow (sys009 0,160: black, fading downwards) under the banner, as the
 * game's OPTIONS screen has it (over it, it darkened the banner up to an edge); the banner
 * (mirrored left of the centre, wider screens: more of it), its end pieces, the header word
 * (texture word at wx, wy below the banner's top, 640 x 448 picture); the big corners */
static void look_frame_top(ImDrawList *dl, float W, float c, float p, float q, int word, float wx, float wy, float m) {
    look_pair(dl, W, MENU_PARTS, 0, 160, 32, 48, 160 + (c - 320), -120.0f * (1 - p), p, m);
    float yb = -96.0f * (1 - p);
    look_put(dl, MENU_FRAME, 0, 0, 256, 96, c - 256, yb, true, p, m);
    look_put(dl, MENU_FRAME, 0, 0, 256, 96, c, yb, false, p, m);
    for (float x = c - 256; x > 64; x -= 256) look_put(dl, MENU_FRAME, 0, 0, 256, 96, x - 256, yb, false, p, m);
    for (float x = c + 256; x < W - 64; x += 256) look_put(dl, MENU_FRAME, 0, 0, 256, 96, x, yb, true, p, m);
    look_pair(dl, W, MENU_FRAME, 0, 96, 64, 96, 0, yb, p, m);
    if (const MenuTex *wd = menu_art_tex(word))
        look_put(dl, word, 0, 0, (float)wd->w, (float)wd->h, c - 320 + wx, yb + wy, false, p, m);
    float yc = -144.0f * (1 - q);
    look_pair(dl, W, MENU_PARTS, 56, 0, 96, 88, 0, yc, q, m);
    look_pair(dl, W, MENU_PARTS, 32, 160, 64, 48, 96, yc, q, m);
    look_pair(dl, W, MENU_PARTS, 104, 88, 48, 32, 0, yc, q, m);
}

#define JB_WIN_ALPHA 0.75f    /* the song list's window: the stage shows through a little (owner, 2026-12-18) */
static bool jukebox_prepare(void) {
    look_prepare();
    if (!g_look_ok) return false;
    for (int t = MENU_JB_BG; t <= MENU_JB_ICONS; t++) {
        const MenuTex *m = menu_art_tex(t);
        if (!m && t == MENU_JB_ICONS) continue;   /* the icons: only the Pause prompt needs them */
        if (!m) return false;
        if (!g_art[t] || g_art_gen[t] != m->gen) {
            if (g_art[t]) g_art[t]->Release();
            g_art[t] = art_srv(m);
            g_art_gen[t] = m->gen;
        }
        if (!g_art[t]) return false;
    }
    return true;
}
/* the prompt words' look: plain, white with the game's own dark edge (owner, 2026-12-19, over
 * the bar's red-brown edge: as the game's New Game screens) */
static ImFont *prompt_font(void) { return g_gprompt_plain ? g_gprompt_plain : g_gprompt; }
/* a prompt word in the game's letters (eng.dat), its capitals `cap` pixels tall with their top
 * at y, in the prompts' look (prompt_font); returns its width */
static float prompt_word(ImDrawList *dl, const char *text, float x, float y, float cap, float a, bool draw, float m = 1) {
    static float cap24 = 0, top24 = 0;            /* the font's P in its 24-texel cell */
    if (cap24 <= 0) {
        uint8_t cell[24][24];
        int adv, y0 = -1, y1 = -1;
        if (menu_font_cell('P', cell, &adv))
            for (int r = 0; r < 24; r++)
                for (int c = 0; c < 24; c++)
                    if (cell[r][c] > 64) { if (y0 < 0) y0 = r; y1 = r; }
        if (y0 < 0) { y0 = 4; y1 = 19; }
        cap24 = (float)(y1 - y0 + 1);
        top24 = (float)y0;
    }
    float size = 24 * cap / cap24;
    ImFont *f = prompt_font();
    f->CurrentRasterizerDensity = g_look_density;
    if (draw) {
        /* (m: the font's glyphs carry their own colours, which ImGui does not tint: the word
         * fades instead, over a bar darkened the same way) */
        int ai = (int)(a * m * 255.0f + 0.5f);
        dl->AddText(f, size, ImVec2(x, y - top24 * size / 24), IM_COL32(255, 255, 255, ai < 0 ? 0 : ai > 255 ? 255 : ai), text);
    }
    return f->CalcTextSizeA(size, FLT_MAX, 0, text).x;
}

/* The prompt bar's buttons: each of the icon sheet's (sysicn) pasted places, in the prompt style in
 * use, made from its large picture at 1.1x the place (as the game's bar has them: 22 px for a 20 px
 * button) and S times that for a picture S times the game's size, side by side with a clear texel
 * between. Stretching the sheet's own 20 px buttons doubled a row and a column (a bump in the
 * ring; owner, 2026-12-19). The Original style has no large pictures: the bar's buttons are made
 * from the sheet's own texels (each rectangle and a texel round it: the d-pad's ink is 22 px),
 * resampled bicubic to the same 1.1x; texel for texel their flat top row (6 texels, then 10) read
 * as a bump too (owner, 2026-12-19). Kept until the sheet or S changes. */
static ID3D11ShaderResourceView *g_bar_icons;
static unsigned g_bar_icons_gen;
static int g_bar_icons_s, g_bar_icons_w, g_bar_icons_h;
struct BarIcon { int sx, sy, sw, sh;        /* the place in the sheet */
                 int ax, w, h;              /* in the texture: x, and the size in game pixels */
                 bool own; };               /* made from the sheet's texels (no large picture) */
static BarIcon g_bar_icon[32];
static int g_bar_nicons;
/* the bar's buttons in the sheet (look_prompt_bar's items) */
static const int k_bar_rects[][4] = {{2, 2, 20, 20}, {26, 2, 20, 20}, {50, 2, 20, 20}, {74, 2, 20, 20},
                                     {1, 28, 22, 16}, {25, 28, 22, 16}, {2, 50, 20, 20}};
/* Catmull-Rom weight */
static float cubic_w(float x) {
    x = fabsf(x);
    return x < 1 ? 1.5f * x * x * x - 2.5f * x * x + 1 : x < 2 ? -0.5f * x * x * x + 2.5f * x * x - 4 * x + 2 : 0;
}
/* the sheet's rectangle (x, y, w, h) resampled bicubic to dw x dh, premultiplied (texels outside
 * the sheet clear) */
static void texel_picture(const MenuTex *t, int x, int y, int w, int h, int dw, int dh, uint8_t *out, int pitch) {
    const uint8_t *src = (const uint8_t *)t->rgba;
    auto texel = [&](int tx, int ty, float *c) {
        if (tx < 0 || ty < 0 || tx >= t->w || ty >= t->h) { c[0] = c[1] = c[2] = c[3] = 0; return; }
        const uint8_t *q = src + ((size_t)ty * t->w + tx) * 4;
        float a = q[3] / 255.0f;
        c[0] = q[0] * a; c[1] = q[1] * a; c[2] = q[2] * a; c[3] = (float)q[3];
    };
    for (int j = 0; j < dh; j++) {
        float v = y + ((float)j + 0.5f) * h / dh - 0.5f;
        int v0 = (int)floorf(v);
        for (int i = 0; i < dw; i++) {
            float u = x + ((float)i + 0.5f) * w / dw - 0.5f;
            int u0 = (int)floorf(u);
            float sum[4] = {0, 0, 0, 0}, c[4];
            for (int m = -1; m <= 2; m++) {
                float wy = cubic_w(v - (float)(v0 + m));
                for (int k = -1; k <= 2; k++) {
                    float wt = wy * cubic_w(u - (float)(u0 + k));
                    if (wt == 0) continue;
                    texel(u0 + k, v0 + m, c);
                    for (int n = 0; n < 4; n++) sum[n] += c[n] * wt;
                }
            }
            uint8_t *o = out + ((size_t)j * pitch + i) * 4;
            float al = sum[3] < 0 ? 0 : sum[3] > 255 ? 255 : sum[3];
            for (int n = 0; n < 3; n++) {
                float cv = sum[n] < 0 ? 0 : sum[n] > al ? al : sum[n];      /* premultiplied: at most alpha */
                o[n] = (uint8_t)(cv + 0.5f);
            }
            o[3] = (uint8_t)(al + 0.5f);
        }
    }
}
static bool bar_icons(int *S_out) {
    const MenuTex *t = menu_art_tex(MENU_JB_ICONS);
    int S = (int)(g_look_density + 0.5f);
    if (S < 1) S = 1;
    if (S > 6) S = 6;
    *S_out = S;
    if (!t) return false;
    if (g_bar_icons && g_bar_icons_gen == t->gen && g_bar_icons_s == S) return true;
    if (g_bar_icons) { g_bar_icons->Release(); g_bar_icons = NULL; }
    int n = 0, W = 1, H = 0, x, y, w, h;
    auto add = [&](int px, int py, int pw, int ph, bool own) {
        BarIcon &b = g_bar_icon[n++];
        b.sx = px; b.sy = py; b.sw = pw; b.sh = ph; b.own = own;
        b.w = (int)(pw * 1.1f + 0.5f); b.h = (int)(ph * 1.1f + 0.5f);
        b.ax = W;
        W += b.w * S + 1;
        if (b.h * S + 2 > H) H = b.h * S + 2;
    };
    for (int i = 0; n < 24 && t->prompts && prompt_hi_place(t->prompts, i, &x, &y, &w, &h); i++) add(x, y, w, h, false);
    for (const auto &r : k_bar_rects) add(r[0] - 1, r[1] - 1, r[2] + 2, r[3] + 2, true);
    g_bar_nicons = n;
    std::vector<uint8_t> px((size_t)W * H * 4, 0);
    for (int i = 0; i < n; i++) {
        BarIcon &b = g_bar_icon[i];
        uint8_t *o = &px[((size_t)W + b.ax) * 4];
        if (b.own) texel_picture(t, b.sx, b.sy, b.sw, b.sh, b.w * S, b.h * S, o, W);
        else prompt_hi_picture_size(t->prompts, i, b.w * S, b.h * S, o, W);
        for (int j = 0; j < b.h * S; j++)            /* the menu blends straight alpha */
            for (int k = 0; k < b.w * S; k++) {
                uint8_t *q = o + ((size_t)j * W + k) * 4;
                for (int c = 0; c < 3 && q[3]; c++) {
                    int v = (q[c] * 255 + q[3] / 2) / q[3];
                    q[c] = (uint8_t)(v > 255 ? 255 : v);
                }
            }
    }
    g_bar_icons = art_srv_px(px.data(), W, H);
    g_bar_icons_gen = t->gen;
    g_bar_icons_s = S;
    g_bar_icons_w = W;
    g_bar_icons_h = H;
    return g_bar_icons != NULL;
}
/* the button for the sheet's rectangle (u, v, w, h): the large picture's place holding its centre,
 * else the one made from the texels */
static const BarIcon *bar_icon(float u, float v, float w, float h) {
    float cx = u + w / 2, cy = v + h / 2;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < g_bar_nicons; i++) {
            const BarIcon &b = g_bar_icon[i];
            if (b.own != (pass == 1)) continue;
            if (pass == 1 && (b.sx != (int)u - 1 || b.sy != (int)v - 1)) continue;
            if (cx >= b.sx && cx < b.sx + b.sw && cy >= b.sy && cy < b.sy + b.sh) return &b;
        }
    return NULL;
}

/* A prompt bar of the port's pages (owner, 2026-12-19: consistent prompts): each button the icon
 * sheet's (sysicn, in the prompt style in use, no red ring: made at 1.1x its size, bar_icons) and
 * its word
 * (none: the next button follows closely, L1 R1), in a row centred on cx; y the bar's top (the
 * game's: 404), a its opacity, m the darkening (the Gallery's fades). Nothing of the game's strip
 * (its ring and the dark ovals). */
struct PromptItem { float u, v, w, h; const char *word; };
static void look_prompt_bar(ImDrawList *dl, float cx, float y, float a, float m, const PromptItem *it, int n) {
    const MenuTex *ic = menu_art_tex(MENU_JB_ICONS);
    if (!g_gprompt || !ic || a <= 0) return;
    int S;
    const bool big = bar_icons(&S);
    auto size = [&](int i, float *w, float *h) {
        const BarIcon *b = big ? bar_icon(it[i].u, it[i].v, it[i].w, it[i].h) : NULL;
        *w = b ? (float)b->w : it[i].w;
        *h = b ? (float)b->h : it[i].h;
        return b;
    };
    const float gap_word = 4, gap_item = 16;
    float wsum = 0;
    for (int i = 0; i < n; i++) {
        float w, h;
        size(i, &w, &h);
        wsum += w + (it[i].word ? gap_word + prompt_word(dl, it[i].word, 0, 0, 16, 0, false) : 0) +
                (i == n - 1 ? 0 : it[i].word ? gap_item : 2);
    }
    float x = floorf(cx - wsum / 2);
    for (int i = 0; i < n; i++) {
        float iw, ih;
        const BarIcon *b = size(i, &iw, &ih);
        x = floorf(x + 0.5f);                       /* (whole pixels: texel for texel) */
        float iy = y + 20 - floorf(ih / 2);
        if (b) {
            float u0 = (float)b->ax / g_bar_icons_w, u1 = (float)(b->ax + b->w * S) / g_bar_icons_w;
            float v0 = 1.0f / g_bar_icons_h, v1 = (float)(1 + b->h * S) / g_bar_icons_h;
            dl->AddImage(ImTextureRef((ImTextureID)(intptr_t)g_bar_icons), ImVec2(x, iy), ImVec2(x + iw, iy + ih),
                         ImVec2(u0, v0), ImVec2(u1, v1), look_col(a, m));
        } else {
            art_part(dl, MENU_JB_ICONS, it[i].u, it[i].v, it[i].w, it[i].h, x, iy, x + iw, iy + ih, false, false,
                     look_col(a, m));
        }
        x += iw;
        if (it[i].word) x += gap_word + prompt_word(dl, it[i].word, x + gap_word, y + 13, 16, a, true, m) + gap_item;
        else x += 2;
    }
}

static float slide(long k) { return k >= 15 ? 1.0f : k <= 0 ? 0.0f : sinf(1.5707964f * (float)k / 15.0f); }
static float slide_f(float k) { return k >= 15 ? 1.0f : k <= 0 ? 0.0f : sinf(1.5707964f * k / 15.0f); }

/* the settings menu's frame in the game's look (owner, 2026-12-19: as the game's pages): the
 * bottom border and the port's prompt bar (OK, Back, Select, LB RB Page) rising, the banner with
 * the page's name in the OPTIONS lettering coming down, the corners after (p, q: how far in) */
static void look_menu_frame(float W, float H, int tab, float p, float q) {
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float c = floorf(W / 2), dy = H - 448;
    look_frame_bottom(dl, W, c, dy, p, 1);
    static const PromptItem items[] = {{26, 2, 20, 20, "OK"}, {2, 2, 20, 20, "Back"}, {2, 50, 20, 20, "Select"},
                                       {1, 28, 22, 16, 0}, {25, 28, 22, 16, "Page"}};
    look_prompt_bar(dl, c, 404 + dy + 120.0f * (1 - p), p, 1, items, 5);
    int word = tab >= 0 && tab < MENU_F1_WORD_END - MENU_F1_WORD ? MENU_F1_WORD + tab : -1;
    look_frame_top(dl, W, c, p, q, word, f1_header_word_x(), f1_header_word_y(), 1);
}

/* ---- the Gallery's frame (improved menuing) -----------------------------------------------
 * The game's Gallery pages are whole pictures (/dmap/gallery/gathum01-09: the stone backdrop
 * sbg000, a GALLERY header in the Load / Save banner's style, the thumbnails, the page number,
 * a prompt bar). Drawn over them (owner, 2026-12-19: the Jukebox's look): the stone again over
 * the painted header, black under the prompts as on OPTIONS, the OPTIONS frame (banner,
 * corners, GALLERY in the OPTIONS lettering) and the prompt bar with Turn Page. It slides in as
 * OPTIONS' does (the page fading in with the banner), darkens with the game's fades to and
 * from a picture, and is not drawn while a picture is up (gallery.c says when). */
static long g_gal_frames;           /* frames since the Gallery's page first showed (this visit) */
static float g_gal_dark;            /* the game's black fade over the screen, 0..1 */
static bool gallery_frame_shown(void) { return g_ready && gallery_frame(&g_gal_frames, &g_gal_dark) != 0; }
static bool gallery_prepare(void) {
    look_prepare();
    if (!g_look_ok || !menu_art_gallery()) return false;
    for (int t = MENU_JB_BG; t <= MENU_GAL_WORD; t++) {
        const MenuTex *m = menu_art_tex(t);
        if (!m) { if (t == MENU_JB_ICONS) continue; return false; }
        if (!g_art[t] || g_art_gen[t] != m->gen) {
            if (g_art[t]) g_art[t]->Release();
            g_art[t] = art_srv(m);
            g_art_gen[t] = m->gen;
        }
        if (!g_art[t]) return false;
    }
    return true;
}
static void draw_gallery(void *rtv, int width, int height) {
    /* the art read at each visit, as the Jukebox's (the prompt style in use) */
    static int prepared;
    static long last = 0x7fffffff;
    if (g_gal_frames < last) prepared = gallery_prepare();
    last = g_gal_frames;
    if (!prepared) return;
    int rw = width, rh = height;
    g_in_pic = g_pic_next;
    g_pic_next = false;
    if (g_in_pic) { width = g_pic_lw; height = g_pic_lh; }
    g_look_density = g_in_pic ? (float)rh / (float)height : 1;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)width, (float)height);
    io.DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float W = (float)width, H = (float)height, c = floorf(W / 2), dy = H - 448;
    float p = slide(g_gal_frames), q = slide(g_gal_frames - 10), m = 1 - g_gal_dark;
    /* the stone over the painted header (sbg000's 512 columns stretched to 640, as the page),
     * always whole (darkened as the game's fade darkens the page) */
    int g = (int)(m * 255.0f + 0.5f);
    if (menu_art_tex(MENU_BG)) art_part(dl, MENU_BG, 0, 0, 512, 88, c - 320, 0, c + 320, 88, false, false, IM_COL32(g, g, g, 255));
    look_black_bottom(dl, W, H, dy);                  /* (over the painted prompt bar: always) */
    /* the page (the stone and the thumbnails) fading in with the banner, as OPTIONS' screen does */
    if (p < 1) {
        int a = (int)((1 - p) * 255.0f + 0.5f);
        dl->PushClipRect(ImVec2(-1, -1), ImVec2(W, H));
        dl->AddRectFilled(ImVec2(-1, -1), ImVec2(W, H), IM_COL32(0, 0, 0, a));
        dl->PopClipRect();
    }
    look_frame_bottom(dl, W, c, dy, p, m);
    {
        static const PromptItem items[] = {{26, 2, 20, 20, "OK"}, {2, 2, 20, 20, "Back"}, {2, 50, 20, 20, "Select"},
                                           {1, 28, 22, 16, 0}, {25, 28, 22, 16, "Turn Page"}};
        look_prompt_bar(dl, c, 404 + dy + 120.0f * (1 - p), p, m, items, 5);
    }
    look_frame_top(dl, W, c, p, q, MENU_GAL_WORD, gallery_header_word_x(), gallery_header_word_y(), m);
    ImGui::Render();
    if (g_in_pic) {         /* half a game pixel right and down, as the menu */
        ImDrawData *dd = ImGui::GetDrawData();
        float n = g_look_density, off = n > 1.5f ? roundf(0.5f * n) / n : 0.5f;
        dd->DisplayPos.x -= off;
        dd->DisplayPos.y -= off;
    }
    render_to(rtv, rw, rh);
}

/* ---- the Load / save screen's header (improved menuing) -------------------------------------
 * The title's Load Game and the camp's Save and Load (owner, 2026-12-19: as the Gallery): the
 * OPTIONS banner, its corners and LOAD or SAVE in the OPTIONS lettering, sliding in with the
 * screen's own banner (gallery.c follows it); the game's banner, word and corners are not drawn
 * (jukebox.c); its prompt bar the port's too (look_prompt_bar). The rest of the screen is the game's.
 * The Options screen (title and camp) gets only the port's prompt bar, the same way (its own not
 * drawn: jukebox.c). */
static long g_card_frames;          /* frames since its banner began sliding in */
static int g_card_save;             /* SAVE, else LOAD */
static long g_opt_frames;           /* frames since the Options bar began sliding in */
static bool card_header_shown(void) { return g_ready && card_header_frame(&g_card_frames, &g_card_save) != 0; }
static bool options_bar_shown(void) { return g_ready && options_bar_frame(&g_opt_frames) != 0; }
static bool card_prepare(bool words) {
    look_prepare();
    if (!g_look_ok || (words ? !menu_art_card() : !menu_art_jukebox())) return false;   /* (the buttons with the Jukebox's art) */
    static const int need[] = {MENU_JB_ICONS, MENU_LOAD_WORD, MENU_SAVE_WORD};   /* the buttons, the words */
    for (int t : need) {
        if (!words && t != MENU_JB_ICONS) continue;
        const MenuTex *m = menu_art_tex(t);
        if (!m) { if (t == MENU_JB_ICONS && words) continue; return false; }
        if (!g_art[t] || g_art_gen[t] != m->gen) {
            if (g_art[t]) g_art[t]->Release();
            g_art[t] = art_srv(m);
            g_art_gen[t] = m->gen;
        }
        if (!g_art[t]) return false;
    }
    return true;
}
static void draw_card_header(void *rtv, int width, int height, bool opt) {
    static int prepared[2];             /* the art read at each visit, as the Gallery's */
    static long last[2] = {0x7fffffff, 0x7fffffff};
    long fr = opt ? g_opt_frames : g_card_frames;
    if (fr < last[opt]) prepared[opt] = card_prepare(!opt);
    last[opt] = fr;
    if (!prepared[opt]) return;
    int rw = width, rh = height;
    g_in_pic = g_pic_next;
    g_pic_next = false;
    if (g_in_pic) { width = g_pic_lw; height = g_pic_lh; }
    g_look_density = g_in_pic ? (float)rh / (float)height : 1;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)width, (float)height);
    io.DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float W = (float)width, c = floorf(W / 2);
    float H = (float)height, dy = H - 448;
    float p = slide(fr), q = slide(fr - 10);
    int sv = g_card_save;
    {   /* the prompt bar (the game's, sys027 sprites 0 and 2 / sys009 sprites 8 and 9, not drawn:
         * jukebox.c), rising as the game's does */
        static const PromptItem items[] = {{26, 2, 20, 20, "OK"}, {2, 2, 20, 20, "Back"}, {2, 50, 20, 20, "Select"}};
        look_prompt_bar(dl, c, (opt ? 405 : 404) + dy + 120.0f * (1 - p), p, 1, items, 3);   /* (Options' a pixel lower, as the game's) */
    }
    if (!opt) look_frame_top(dl, W, c, p, q, sv ? MENU_SAVE_WORD : MENU_LOAD_WORD, card_header_word_x(sv), card_header_word_y(sv), 1);
    ImGui::Render();
    if (g_in_pic) {         /* half a game pixel right and down, as the menu */
        ImDrawData *dd = ImGui::GetDrawData();
        float n = g_look_density, off = n > 1.5f ? roundf(0.5f * n) / n : 0.5f;
        dd->DisplayPos.x -= off;
        dd->DisplayPos.y -= off;
    }
    render_to(rtv, rw, rh);
}

static void draw_jukebox(void *rtv, int width, int height) {
    static unsigned prepared = 0;
    unsigned opened = jukebox_page_opened();
    if (prepared != opened) {
        prepared = opened;
        if (!jukebox_prepare()) {
            ep_log("overlay", "the Jukebox screen's art could not be shown: closed");
            jukebox_page_close(0);
            return;
        }
    }
    int rw = width, rh = height;
    g_in_pic = g_pic_next;
    g_pic_next = false;
    if (g_in_pic) { width = g_pic_lw; height = g_pic_lh; }
    g_look_density = g_in_pic ? (float)rh / (float)height : 1;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)width, (float)height);
    io.DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float W = (float)width, H = (float)height, c = floorf(W / 2), dy = H - 448;
    long k = jukebox_page_frames(), cl = jukebox_page_closing();
    bool fast = jukebox_page_fast() != 0;
    float black = -1;                   /* a fade to / from black over everything; -1: none */
    bool page = true;
    if (!fast && cl >= JB_CLOSE_BLACK) {                /* back: black while the title starts its rebuild */
        black = 1;
        page = false;
    } else if (!fast && k < JB_OPEN_BLACK) {            /* the title to black */
        black = (float)k / JB_OPEN_BLACK;
        page = false;
    } else if (!fast && cl >= 0) {                      /* the screen to black */
        black = (float)cl / JB_CLOSE_BLACK;
    }
    if (!fast) k -= JB_OPEN_START;
    float p = slide(k), q = slide(k - 10);
    if (!fast && cl >= 0) p = q = slide(JB_CLOSE_BLACK - cl);   /* out: the opening backwards, all at once */
    auto col = [](float a) { int v = (int)(a * 255.0f + 0.5f); return IM_COL32(255, 255, 255, v < 0 ? 0 : v > 255 ? 255 : v); };
    auto put = [&](int t, float sx, float sy, float sw, float sh, float x, float y, bool flip, float a) {
        if (a > 0) art_part(dl, t, sx, sy, sw, sh, x, y, x + sw, y + sh, flip, false, col(a));
    };
    if (page) {
        dl->PushClipRect(ImVec2(-1, -1), ImVec2(W, H));
        dl->AddRectFilled(ImVec2(-1, -1), ImVec2(W, H), IM_COL32(0, 0, 0, 255));
        dl->PopClipRect();
        /* the stage fading in with the banner, black below it as the game's background */
        if (const MenuTex *bg = menu_art_tex(MENU_JB_BG))
            art_part(dl, MENU_JB_BG, 0, 0, (float)bg->w, (float)bg->h, c - 320, 0, c + 320, H, false, false, col(p));
        look_black_bottom(dl, W, H, dy);
        /* the bottom border, its corner shades and the prompt bar, rising with the banner */
        float yf = dy + 120.0f * (1 - p);
        look_frame_bottom(dl, W, c, dy, p, 1);
        /* the prompt bar: OK becomes Play (the game's piece cut after its button, the glow
         * between the words stretched under the new word, the rest moved along); then Square
         * Pause, spaced as the game's Circle Back (34 px of glow, the button, the word 5 px on).
         * The buttons: sysicn's, the game's icon sheet (as the Gallery and most screens show
         * them), not sys009's with their red ring (owner, 2026-12-18): the strip's button
         * columns (30-53, 129-152, 226-250) get its glow and sysicn's button over it, 20 x 20
         * drawn 22 x 22 as the bar's ("grow" 1); read for the prompt style in use. */
        if (g_gprompt && menu_art_tex(MENU_JB_ICONS)) {
            static const PromptItem items[] = {{26, 2, 20, 20, "Play"}, {74, 2, 20, 20, "Pause"}, {2, 2, 20, 20, "Back"},
                                               {2, 50, 20, 20, "Select"}};
            look_prompt_bar(dl, c, 404 + yf, p, 1, items, 4);
        } else if (g_gprompt) {
            const MenuTex *ic = menu_art_tex(MENU_JB_ICONS);
            float wp = prompt_word(dl, "Play", 0, 0, 16, 0, false), d = (wp + 6) - 41;
            float S = ic ? 63 + prompt_word(dl, "Pause", 0, 0, 16, 0, false) : 0;
            float x0 = c - (360 + d + S) / 2, xs = x0 + 97 + d, B = xs + S, y = 404 + yf;
            auto strip = [&](float a, float b, float x) { put(MENU_PARTS, a, 120, b - a, 40, x, y, false, p); };
            auto glow = [&](float x, float w) {
                if (p > 0) art_part(dl, MENU_PARTS, 100, 120, 6, 40, x, y, x + w, y + 40, false, false, col(p));
            };
            auto button = [&](float u, float v, float x) {
                if (p > 0) art_part(dl, MENU_JB_ICONS, u, v, 20, 20, x, y + 10, x + 22, y + 32, false, false, col(p));
            };
            if (ic) {
                strip(0, 30, x0);
                glow(x0 + 30, B - (x0 + 30));
                strip(97, 129, B);
                glow(B + 32, 24);
                strip(153, 226, B + 56);
                glow(B + 129, 25);
                strip(251, 256, B + 154);
                button(26, 2, x0 + 31);         /* Cross */
                button(74, 2, xs + 33);         /* Square */
                button(2, 2, B + 33);           /* Circle */
                button(2, 50, B + 131);         /* the d-pad (its 24 x 24 cell, 2 in) */
                prompt_word(dl, "Pause", xs + 60, y + 13, 16, p, p > 0);
            } else {                            /* (no icon sheet: the bar's own buttons) */
                strip(0, 56, x0);
                glow(x0 + 56, B - (x0 + 56));
                strip(97, 256, B);
            }
            prompt_word(dl, "Play", x0 + 59, y + 13, 16, p, p > 0);
            put(MENU_PARTS, 96, 160, 104, 40, B + 159, y, false, p);
        } else {
            put(MENU_PARTS, 0, 120, 256, 40, c - 180, 404 + yf, false, p);
            put(MENU_PARTS, 96, 160, 104, 40, c + 76, 404 + yf, false, p);
        }
        /* the song list: the camp menus' dark window (sys024 sprite 0, its frame kept at the
         * corners), rows in the game's letters, the Equip screen's cursor on the chosen one (the
         * blue bar, sys020 sprite 7, 5 px above the letters; the gold arrow, sys024 sprite 5,
         * 8 px left of the bar and 3 px above the letters) */
        {
            float x0 = c - 280, x1 = c + 280, y0 = 100, y1 = 384, m = 20;
            float xs[4] = {x0, x0 + m, x1 - m, x1}, ys[4] = {y0, y0 + m, y1 - m, y1};
            float us[4] = {0, m, 256 - m, 256}, vs[4] = {0, m, 120 - m, 120};
            for (int j = 0; j < 3; j++)
                for (int i = 0; i < 3; i++)
                    art_part(dl, MENU_JB_WIN, us[i], vs[j], us[i + 1] - us[i], vs[j + 1] - vs[j], xs[i], ys[j], xs[i + 1],
                             ys[j + 1], false, false, col(p * JB_WIN_ALPHA));
            g_gfont->CurrentRasterizerDensity = g_look_density;
            int n = jukebox_list_count(), top = jukebox_list_top(), cur = jukebox_list_cursor();
            for (int r = 0; r < jukebox_list_rows() && top + r < n; r++) {
                int i = top + r;
                float yt = 116 + 32.0f * r;
                if (i == cur) {
                    art_part(dl, MENU_JB_BAR, 0, 152, 152, 32, c - 248, yt - 5, c + 248, yt + 27, false, false, col(p));
                    put(MENU_JB_WIN, 240, 176, 16, 32, c - 256, yt - 3, false, p);
                }
                ImFont *f = i == jukebox_list_playing() ? g_gyellow : g_gfont;   /* the one playing: the game's yellow */
                f->CurrentRasterizerDensity = g_look_density;
                /* the song's number in this list (owner, 2026-12-18: 01, 02, ... whatever its
                 * disc), then its title; the album's own numbers stay in jukebox_list_track */
                char num[8];
                snprintf(num, sizeof num, "%02d", i + 1);
                float wn = f->CalcTextSizeA(24, FLT_MAX, 0, "00").x;
                dl->AddText(f, 24, ImVec2(c - 224, yt), col(p), num);
                dl->AddText(f, 24, ImVec2(c - 224 + wn + 16, yt), col(p), jukebox_list_title(i));
            }
            /* the scrollbar, as the shop's list has it (Buy: sys020 sprite 4 the track stretched
             * along the rows, sprite 5 the gold handle, its length the share of rows shown) */
            int rows = jukebox_list_rows();
            if (n > rows && p > 0) {
                float t0 = 111, t1 = 116 + 32.0f * rows - 5, len = t1 - t0;
                float h = len * (float)rows / (float)n;
                if (h < 16) h = 16;
                float yh = t0 + (len - h) * (float)top / (float)(n - rows);
                /* the track's solid rows only (148-249: its ends are clear), so the handle stops at its ends */
                art_part(dl, MENU_JB_BAR, 248, 148, 8, 102, c + 258, t0, c + 266, t1, false, false, col(p));
                art_part(dl, MENU_JB_BAR, 248, 0, 8, 80, c + 258, yh, c + 266, yh + h, false, false, col(p));
            }
        }
        /* the banner, its word, the corners */
        look_frame_top(dl, W, c, p, q, MENU_JB_WORD, jukebox_header_word_x(), jukebox_header_word_y(), 1);
    }
    if (black >= 0) {
        int a = (int)(black * 255.0f + 0.5f);
        dl->PushClipRect(ImVec2(-1, -1), ImVec2(W, H));
        dl->AddRectFilled(ImVec2(-1, -1), ImVec2(W, H), IM_COL32(0, 0, 0, a < 0 ? 0 : a > 255 ? 255 : a));
        dl->PopClipRect();
    }
    ImGui::Render();
    if (g_in_pic) {         /* half a game pixel right and down, as the menu */
        ImDrawData *dd = ImGui::GetDrawData();
        float n = g_look_density, off = n > 1.5f ? roundf(0.5f * n) / n : 0.5f;
        dd->DisplayPos.x -= off;
        dd->DisplayPos.y -= off;
    }
    render_to(rtv, rw, rh);
}

/* ---- the dialogue log (dialogue_log.c; owner, 2026-12-21) -----------------------------
 * Triangle while a conversation box waits for Cross: the lines so far over the paused scene,
 * in the Jukebox's window (the camp menus' dark window at JB_WIN_ALPHA: the scene shows
 * through), each the speaker's name in the game's yellow and the box's text under it in the
 * game's letters, a divider where a new scene began; the newest at the bottom; the game's own
 * line hidden meanwhile (dialogue_log.c dlog_hide). Up / Down (the d-pad, the keys as mapped)
 * scroll a row, either stick smoothly; Triangle or Circle (Esc) closes; F1 opens the settings
 * menu over it. Drawn into the picture in the game's own pixels, as the Jukebox. */
extern "C" uint16_t pad_host_buttons(void);   /* iop_pad.c */
extern "C" float pad_host_sticks_y(void);     /* iop_pad.c: the sticks, -1..1 */
static int g_dlog_frames;               /* frames since it opened (0: not drawn yet) */
static float g_dlog_scroll;             /* pixels above the newest line (0: at the bottom) */
static float g_dlog_step_px = 30;       /* one scroll step (a row of text) */
static uint16_t g_dlog_prev;            /* last frame's buttons (presses = new ones) */
static bool g_dlog_armed;               /* Triangle and Circle let go since it opened */
static int g_dlog_hold;                 /* Up / Down held: frames (key repeat) */
extern "C" int overlay_dlog_open(void) {
    if (!g_ready || g_open || g_dlog_open) return 0;
    g_dlog_frames = 0;
    g_dlog_open = 1;
    return 1;
}
extern "C" int overlay_dlog_shown(void) { return g_dlog_open; }
static void dlog_close(void) {
    if (!g_dlog_open) return;
    g_dlog_open = 0;
    g_in_pic = false;
    audio_menu_sound(SND_CANCEL);
    ep_log("overlay", "dialogue log closed");
}
/* scripted runs (the runner): two shots of the open log (present_shot_120: as it opens,
 * present_shot_121: scrolled up three rows), then closed */
static int dlog_test_frame(void) {
    if (!getenv("EP_PAD_SCRIPT")) return -1;
    int f = g_dlog_frames;
    if (f == 10) return 20;
    if (f == 12) g_dlog_scroll += 3 * g_dlog_step_px;
    if (f == 20) return 21;
    if (f >= 24) dlog_close();
    return -1;
}
static void draw_dlog(void *rtv, int width, int height) {
    if (g_dlog_frames == 0) {
        if (!menu_art_jukebox() || !jukebox_prepare()) {
            ep_log("overlay", "dialogue log: the menu art could not be read: closed");
            g_dlog_open = 0;
            return;
        }
        g_dlog_scroll = 0;
        g_dlog_armed = false;
        g_dlog_prev = 0xFFFF;
        g_dlog_hold = 0;
        audio_menu_sound(SND_CONFIRM);
        ep_log("overlay", "dialogue log opened (%d lines)", dlog_count());
    }
    g_dlog_frames++;
    int rw = width, rh = height;
    g_in_pic = g_pic_next;
    g_pic_next = false;
    if (g_in_pic) { width = g_pic_lw; height = g_pic_lh; }
    g_look_density = g_in_pic ? (float)rh / (float)height : 1;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)width, (float)height);
    io.DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    float W = (float)width, H = (float)height, c = floorf(W / 2);
    const ImU32 white = IM_COL32(255, 255, 255, 255);

    /* the window: the Jukebox's (sys024 sprite 0, its frame kept at the corners) */
    const float x0 = c - 300, x1 = c + 300, y0 = 24, y1 = 392, m = 20;
    {
        float xs[4] = {x0, x0 + m, x1 - m, x1}, ys[4] = {y0, y0 + m, y1 - m, y1};
        float us[4] = {0, m, 256 - m, 256}, vs[4] = {0, m, 120 - m, 120};
        for (int j = 0; j < 3; j++)
            for (int i = 0; i < 3; i++)
                art_part(dl, MENU_JB_WIN, us[i], vs[j], us[i + 1] - us[i], vs[j + 1] - vs[j], xs[i], ys[j], xs[i + 1],
                         ys[j + 1], false, false, look_col(JB_WIN_ALPHA));
    }
    /* the lines: the text's size so the widest line fits (the game's box is wider than the
     * window: its lines are broken for it), at most 24 as the Jukebox's rows */
    const float ix0 = x0 + 26, ix1 = x1 - 40, iy0 = y0 + 16, iy1 = y1 - 16;
    for (ImFont *f : {g_gfont, g_gyellow}) f->CurrentRasterizerDensity = g_look_density;
    int n = dlog_count();
    float wmax = 1;
    for (int i = 0; i < n; i++) {
        const char *t = dlog_get(i)->text;
        while (*t) {
            const char *e = strchr(t, '\n');
            if (!e) e = t + strlen(t);
            float w = g_gfont->CalcTextSizeA(24, FLT_MAX, 0, t, e).x;
            if (w > wmax) wmax = w;
            t = *e ? e + 1 : e;
        }
    }
    float ts = 24 * (ix1 - ix0) / wmax;
    ts = ts > 24 ? 24 : ts < 16 ? 16 : floorf(ts);
    const float name_h = 30, line_h = ts + 6, gap = 10, div_h = 18;
    g_dlog_step_px = line_h;
    auto lines_of = [](const char *t) { int k = 1; for (; *t; t++) k += *t == '\n'; return k; };
    float total = 0;
    for (int i = 0; i < n; i++) {
        const DlogLine *l = dlog_get(i);
        total += (l->divider ? div_h : 0) + name_h + line_h * (float)lines_of(l->text) + (i < n - 1 ? gap : 0);
    }
    float view = iy1 - iy0, maxs = total > view ? total - view : 0;

    /* input: the game's buttons as the player has them mapped */
    uint16_t b = pad_host_buttons(), press = (uint16_t)(b & ~g_dlog_prev);
    const uint16_t back = (uint16_t)((1u << B_TRIANGLE) | (1u << B_CIRCLE));
    if (!(b & back)) g_dlog_armed = true;
    bool close = g_dlog_armed && (press & back);
    const uint16_t ud = (uint16_t)((1u << B_UP) | (1u << B_DOWN));
    g_dlog_hold = (b & ud) ? g_dlog_hold + 1 : 0;
    if ((press & ud) || (g_dlog_hold > 18 && g_dlog_hold % 4 == 0)) {
        if (b & (1u << B_UP)) g_dlog_scroll += line_h;
        if (b & (1u << B_DOWN)) g_dlog_scroll -= line_h;
    }
    g_dlog_scroll += pad_host_sticks_y() * 14.0f;  /* either stick: smooth, up to 14 px a frame */
    g_dlog_prev = b;
    g_dlog_scroll = g_dlog_scroll < 0 ? 0 : g_dlog_scroll > maxs ? maxs : g_dlog_scroll;

    /* the entries, the newest at the bottom (from the top while they fit) */
    float y = total <= view ? iy0 : iy1 - total + g_dlog_scroll;
    dl->PushClipRect(ImVec2(ix0 - 8, iy0), ImVec2(ix1 + 8, iy1), true);
    for (int i = 0; i < n; i++) {
        const DlogLine *l = dlog_get(i);
        if (l->divider) {
            dl->AddLine(ImVec2(ix0, floorf(y + div_h / 2) + 0.5f), ImVec2(ix1, floorf(y + div_h / 2) + 0.5f),
                        IM_COL32(200, 160, 90, 170), 1.0f);
            y += div_h;
        }
        dl->AddText(g_gyellow, 24, ImVec2(ix0, y), white, l->name);
        y += name_h;
        const char *t = l->text;
        do {
            const char *e = strchr(t, '\n');
            if (!e) e = t + strlen(t);
            dl->AddText(g_gfont, ts, ImVec2(ix0 + 12, y), white, t, e);
            y += line_h;
            t = *e ? e + 1 : e;
        } while (*t);
        y += gap;
    }
    dl->PopClipRect();
    /* the scrollbar, as the Jukebox's (the shop's list: sys020 sprites 4 and 5) */
    if (maxs > 0) {
        float t0 = iy0, t1 = iy1, len = t1 - t0, h = len * view / total;
        if (h < 16) h = 16;
        float yh = t0 + (len - h) * (maxs - g_dlog_scroll) / maxs;
        art_part(dl, MENU_JB_BAR, 248, 148, 8, 102, x1 - 26, t0, x1 - 18, t1, false, false, white);
        art_part(dl, MENU_JB_BAR, 248, 0, 8, 80, x1 - 26, yh, x1 - 18, yh + h, false, false, white);
    }
    /* the prompts on a dark band at the bottom: Back, and the d-pad to scroll */
    {
        const ImU32 b0 = IM_COL32(0, 0, 0, 0), b1 = IM_COL32(0, 0, 0, 170);
        dl->AddRectFilledMultiColor(ImVec2(-1, 396), ImVec2(W, 412), b0, b0, b1, b1);
        dl->AddRectFilled(ImVec2(-1, 412), ImVec2(W, H), b1);
        static const PromptItem items[] = {{2, 2, 20, 20, "Back"}, {2, 50, 20, 20, "Scroll"}};
        look_prompt_bar(dl, c, 404, 1, 1, items, 2);
    }
    ImGui::Render();
    if (g_in_pic) {         /* half a game pixel right and down, as the menu */
        ImDrawData *dd = ImGui::GetDrawData();
        float nn = g_look_density, off = nn > 1.5f ? roundf(0.5f * nn) / nn : 0.5f;
        dd->DisplayPos.x -= off;
        dd->DisplayPos.y -= off;
    }
    render_to(rtv, rw, rh);
    if (close) dlog_close();
}

/* A movie's subtitle (movie.c): the game's letters as the dialogue log's (their own thin edge,
 * no other outline: owner, 2026-12-21), centred near the bottom of the picture. The FPS counter and notes are drawn over the window as always
 * (overlay_over_picture). */
extern "C" int overlay_over_picture(void) { return g_ready && !g_open && movie_subtitle() && (fps_wanted() || toast_on()); }
static void draw_subtitle(void *rtv, int width, int height, const char *text) {
    static int prepared;                /* 1: the font is there, -1: it could not be read */
    if (!prepared) {
        prepared = menu_art_jukebox() && jukebox_prepare() ? 1 : -1;
        if (prepared < 0) ep_log("overlay", "movie subtitles: the game's font could not be read");
    }
    if (prepared < 0) return;
    int rw = width, rh = height;
    g_in_pic = true;
    width = g_pic_lw; height = g_pic_lh;
    g_look_density = (float)rh / (float)height;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)width, (float)height);
    io.DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    g_gfont->CurrentRasterizerDensity = g_look_density;
    const float W = (float)width, ts = 24, line_h = 27;
    int rows = 1;
    for (const char *t = text; *t; t++) rows += *t == '\n';
    float y = (float)height - 26 - line_h * (float)rows;
    for (const char *t = text; t; y += line_h) {
        const char *e = strchr(t, '\n'), *end = e ? e : t + strlen(t);
        float w = g_gfont->CalcTextSizeA(ts, FLT_MAX, 0, t, end).x, x = floorf((W - w) / 2);
        dl->AddText(g_gfont, ts, ImVec2(x, y), IM_COL32(255, 255, 255, (int)(movie_subtitle_alpha() * 255.0f + 0.5f)), t, end);
        t = e ? e + 1 : NULL;
    }
    ImGui::Render();
    ImDrawData *dd = ImGui::GetDrawData();      /* half a game pixel right and down, as the menu */
    float nn = g_look_density, off = nn > 1.5f ? roundf(0.5f * nn) / nn : 0.5f;
    dd->DisplayPos.x -= off;
    dd->DisplayPos.y -= off;
    render_to(rtv, rw, rh);
}

extern "C" void overlay_draw(void *rtv, int width, int height) {
    if (!g_ready) return;
    if (g_open && g_dlog_open) g_dlog_armed = false;   /* the settings menu over the log: the press that closes it is not the log's */
    if (!g_open && g_dlog_open) { draw_dlog(rtv, width, height); return; }
    if (!g_open && jukebox_page_is_open()) { draw_jukebox(rtv, width, height); return; }
    if (!g_open && gallery_frame_shown()) { draw_gallery(rtv, width, height); return; }
    if (!g_open && card_header_shown()) { draw_card_header(rtv, width, height, false); return; }
    if (!g_open && options_bar_shown()) { draw_card_header(rtv, width, height, true); return; }
    if (!g_open && g_pic_next) {      /* a movie's subtitle, in the picture */
        const char *s = movie_subtitle();
        if (s) draw_subtitle(rtv, width, height, s);
        g_pic_next = false;
        return;
    }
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
    bool look = g_in_pic && g_look_ok;     /* the game's own look (inside the picture only) */
    g_look_frame = look;
    g_look_density = look ? (float)rh / (float)height : 1;
    ImGui::GetStyle() = look ? g_style_game : g_style_plain;
    capture_update();
    ImGuiIO &io = ImGui::GetIO();
    /* while waiting for a controller button the pad must not move the menu */
    if (g_cap_row >= 0 && g_cap_pad) io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    else io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    if (g_anim_close >= 0) { io.ClearInputKeys(); io.ClearInputMouse(); }   /* closing: no input */
    else pad_to_imgui(io);
    ImGui::GetIO().DisplaySize = ImVec2((float)width, (float)height);   /* the back buffer (a minimized window reports 0) */
    ImGui::GetIO().DisplayFramebufferScale = ImVec2((float)rw / (float)width, (float)rh / (float)height);
    ImGui::NewFrame();
    /* letters are rasterised at the vertical density (the texel rows per layout unit): the
     * picture's width may be squeezed, its rows are what the shader shows as lines */
    if (g_in_pic) ImGui::GetMainViewport()->FramebufferScale = ImVec2((float)rh / (float)height, (float)rh / (float)height);
    /* the Shader page: a side panel, smaller text, no dark backdrop (the picture is what is being tuned) */
    bool side = !g_first && g_tab == TAB_SHADER && g_tab_request < 0;
    float fs = height / (side ? 36.0f : 26.0f);
    if (fs < 16) fs = 16;
    if (fs > 44) fs = 44;
    if (look) fs = 24;                     /* the game's letters at their own size */
    /* ImGui gives the picture's density only to the font being pushed; the yellow values, the title
     * and the questions' letters are drawn with theirs directly */
    if (look)
        for (ImFont *f : {g_gfont, g_gtitle, g_gyellow, g_gbare}) f->CurrentRasterizerDensity = g_look_density;
    ImGui::PushFont(look ? g_gfont : NULL, fs);
    if (g_first) {
        first_question(look, (float)width, (float)height);
        ImGui::PopFont();
        menu_sounds(false);
        ImGui::Render();
        render_to(rtv, rw, rh);
        return;
    }
    if (!side && !look)
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), ImVec2((float)width, (float)height),
                                                      IM_COL32(0, 0, 0, 120));
    ImVec2 size = side ? ImVec2(width * 0.40f, height * 0.96f) : ImVec2(width * 0.72f, height * 0.82f);
    if (size.x < fs * 30) size.x = fs * 30 < width ? fs * 30 : (float)width;
    ImVec2 pos = side ? ImVec2(width - size.x - height * 0.02f, (height - size.y) / 2)
                      : ImVec2((width - size.x) / 2, (height - size.y) / 2);
    if (pos.x < 0) pos.x = 0;
    if (look) {                            /* between the banner and the bottom border; the text at */
        pos = ImVec2(30, 102);             /* x 40 as the game's rows, the buttons' row at y 106 */
        size = ImVec2(width - 30.0f - 34.0f, height - 102.0f - 50.0f);
    }
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    bool restore = g_focus_once;
    if (g_focus_once) { ImGui::SetNextWindowFocus(); g_focus_once = false; }
    ImGui::Begin("Settings", NULL, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                       ImGuiWindowFlags_NoSavedSettings |
                                       (look ? ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
                                                   ImGuiWindowFlags_NoScrollWithMouse : 0));
    /* opening: the highlight back where it was when the menu closed (instead of ImGui's
     * first item); the window's scroll is kept by ImGui */
    if (restore && g_saved_nav && g_saved_nav_win && g_saved_nav_win->RootWindow == ImGui::GetCurrentWindow()) {
        ImGuiContext &g = *GImGui;
        ImGui::SetFocusID(g_saved_nav, g_saved_nav_win);
        g.NavInitRequest = false;
        g.NavInitResult.ID = 0;
        ImGui::SetNavCursorVisibleAfterMove();
    }
    /* LB / RB: previous / next page */
    static const char *const tabs[] = {"Controls", "Video", "Audio", "General", "About", "Shader"};
    const int ntabs = 6;
    /* opening and closing (frames at 60 Hz): the page fading in over the game, the frame sliding as
     * the game's OPTIONS screen's (the corners 10 frames after the banner; closing, with it) */
    float anim_p = 1, anim_q = 1;
    if (look && g_f1_art) {
        double tnow = anim_seconds();
        float k = g_anim_close >= 0 ? MENU_ANIM_FRAMES - (float)((tnow - g_anim_close) * 60.0)
                  : g_anim_open >= 0 ? (float)((tnow - g_anim_open) * 60.0) : 99.0f;
        anim_p = slide_f(k);
        anim_q = g_anim_close >= 0 ? anim_p : slide_f(k - 10);
        if (g_anim_open >= 0 && k >= MENU_ANIM_FRAMES + 10) g_anim_open = -1;
        if (g_anim_close >= 0 && k <= 0) {         /* the closing done: closed for real */
            g_close_now = true;
            overlay_set_open(0);
            g_close_now = false;
        }
    }
    if (g_anim_close >= 0 && !(look && g_f1_art)) {   /* (the look gone while closing: closed now) */
        g_close_now = true;
        overlay_set_open(0);
        g_close_now = false;
    }
    if (look) look_backdrop((float)width, (float)height, tabs[g_tab], !g_f1_art);
    /* the frame's vertices: they slide, the rest fades (after ImGui::Render) */
    int frame_v0 = ImGui::GetBackgroundDrawList()->VtxBuffer.Size, frame_v1 = frame_v0;
    if (look && g_f1_art) {
        look_menu_frame((float)width, (float)height, g_tab, anim_p, anim_q);
        frame_v1 = ImGui::GetBackgroundDrawList()->VtxBuffer.Size;
    }
    if (g_cap_row < 0) {
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1)) { g_tab_request = (g_tab + ntabs - 1) % ntabs; sound_request(SND_CURSOR); }
        if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1)) { g_tab_request = (g_tab + 1) % ntabs; sound_request(SND_CURSOR); }
    }
    g_help.clear();
    /* behind a question the game fades its rows' text (not the picture): the same here */
    bool faded = look && (ImGui::IsPopupOpen("restart") || ImGui::IsPopupOpen("quit"));
    if (faded) ImGui::PushStyleVar(ImGuiStyleVar_Alpha, 0.55f);
    if (ImGui::Button("Resume")) overlay_set_open(0);
    if (g_back_req == BACK_TO_RESUME) { focus_here(); g_back_req = BACK_NONE; }
    note_help("Back to the game (also F1, Esc, or Back + Start).");
    ImGui::SameLine();
    if (ImGui::Button("Restart game")) ImGui::OpenPopup("restart");
    note_help("Close the game and start it again (settings marked \"after restart\" take effect). "
              "Save first: the game's own save points are the only saves.");
    ImGui::SameLine();
    if (ImGui::Button("Quit game")) ImGui::OpenPopup("quit");
    note_help("Close the game. Save first: the game's own save points are the only saves.");
    if (shaders_loaded()) {           /* F8 without a keyboard; at the right end of the row */
        /* "###shader": the same ID for both labels, so the highlight stays on it when it flips */
        const char *sl = shaders_enabled() ? "Shader: on###shader" : "Shader: off###shader";
        float bw = ImGui::CalcTextSize(sl, NULL, true).x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SameLine();
        float room = ImGui::GetContentRegionAvail().x - bw;
        if (room > 0) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + room);
        if (ImGui::Button(sl)) shaders_toggle();
        note_help("Switch the shader off and on to compare (F8 on the keyboard).");
    }
    for (int restart = 1; restart >= 0; restart--) {
        const char *name = restart ? "restart" : "quit";
        const char *text = restart ? "Restart the game? Unsaved progress is lost." : "Quit the game? Unsaved progress is lost.";
        bool yes;
        if (look) {
            yes = look_question(name, text, (float)width, (float)height);
        } else {
            if (!ImGui::BeginPopupModal(name, NULL, ImGuiWindowFlags_AlwaysAutoResize)) continue;
            ImGui::TextUnformatted(text);
            yes = ImGui::Button(restart ? "Restart" : "Quit");
            ImGui::SameLine();
            if (ImGui::Button("Cancel") || question_back()) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (yes) {
            if (restart) restart_game();
            ep_log("overlay", "%s from the settings menu", restart ? "restart" : "quit");
            /* as the window's close button: gfx.c's loop exits outside its locks */
            PostMessageA((HWND)ImGui::GetMainViewport()->PlatformHandleRaw, WM_CLOSE, 0, 0);
        }
    }
    ImGui::Separator();
    if (look) ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, 148));   /* a row line */
    g_tabs_top = ImGui::GetCursorScreenPos().y;
    /* the game's look: the bottom line is a fixed note per page (owner, 2026-12-15), none on
     * Audio and About (the page takes the room) */
    const char *foot = NULL;
    if (ImGui::BeginTabBar("pages")) {
        for (int t = 0; t < ntabs; t++) {
            ImGuiTabItemFlags f = g_tab_request == t ? ImGuiTabItemFlags_SetSelected : 0;
            if (t == TAB_SHADER) {      /* at the right end of the row (owner, 2026-12-15): ImGui puts a
                                         * trailing tab right after the others; its place is set here,
                                         * before the tab is drawn from it */
                f |= ImGuiTabItemFlags_Trailing;
                ImGuiTabBar *tb = GImGui->CurrentTabBar;
                for (ImGuiTabItem &ti : tb->Tabs)
                    if (ti.Flags & ImGuiTabItemFlags_Trailing) ti.Offset = ImMax(ti.Offset, tb->BarRect.GetWidth() - ti.Width);
            }
            if (ImGui::BeginTabItem(tabs[t], NULL, f)) {
                g_tab = t;
                g_tab_item_id = ImGui::GetItemID();
                if (g_back_req == BACK_TO_TAB) { focus_here(); g_back_req = BACK_NONE; }
                if (look) ImGui::SetCursorScreenPos(ImVec2(ImGui::GetCursorScreenPos().x, 190));   /* a row line */
                g_page_top = ImGui::GetCursorScreenPos().y;
                g_page_left = ImGui::GetCursorScreenPos().x;
                if (look) foot = t == TAB_CONTROLS ? "Select/Delete to clear"
                                 : t == TAB_VIDEO || t == TAB_GENERAL ? "* = After restart" : NULL;
                float below = !look ? 4.2f : foot ? 1.75f : 0.6f;
                /* the game's look: 4 rows (190, 232, 274, 316: the band's circles 202 - 328) */
                /* (the look: the page stops short of the game's scrollbar, x 596 - 620) */
                ImGui::BeginChild("page", ImVec2(look ? -22.0f : 0.0f, look ? 3 * k_row + fs : -fs * below), ImGuiChildFlags_NavFlattened,
                                  look ? ImGuiWindowFlags_NoScrollbar : 0);   /* the look: the game's bar */
                if (look) {     /* the scroll on a row line before the rows are laid out: ImGui's
                                 * own scrolling (a move past the edge) lands between lines, and a
                                 * correction a frame later showed as a flicker (owner, 2026-12-15) */
                    ImGuiWindow *pw = ImGui::GetCurrentWindow();
                    float q = roundf(pw->Scroll.y / k_row) * k_row;
                    q = q > pw->ScrollMax.y ? pw->ScrollMax.y : q < 0 ? 0 : q;
                    float d = pw->Scroll.y - q;
                    if (fabsf(d) > 0.01f) {
                        pw->Scroll.y = q;
                        pw->DC.CursorPos.y += d; pw->DC.CursorStartPos.y += d; pw->DC.CursorMaxPos.y += d;
                        pw->DC.CursorPosPrevLine.y += d; pw->DC.IdealMaxPos.y += d;
                    }
                    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, k_row - fs));
                }   /* the controller can move into the page */
                if (t == TAB_CONTROLS) page_controls();
                else if (t == TAB_VIDEO) page_groups("Video", k_video_groups, (int)(sizeof k_video_groups / sizeof k_video_groups[0]), true);
                else if (t == TAB_SHADER) page_shader();
                else if (t == TAB_ABOUT) page_about();
                else page_options(tabs[t]);
                if (look) {     /* whole rows: the right stick a row at a time; any other scroll lands on one */
                    ImGui::PopStyleVar();
                    look_scrollbar((float)width);
                    float sy = ImGui::GetScrollY();
                    if (ImGui::IsKeyPressed(ImGuiKey_GamepadRStickDown, ImGuiInputFlags_Repeat)) sy += k_row;
                    if (ImGui::IsKeyPressed(ImGuiKey_GamepadRStickUp, ImGuiInputFlags_Repeat)) sy -= k_row;
                    float q = roundf(sy / k_row) * k_row, qmax = ImGui::GetScrollMaxY();
                    q = q > qmax ? qmax : q < 0 ? 0 : q;
                    if (fabsf(q - ImGui::GetScrollY()) > 0.5f) ImGui::SetScrollY(q);
                } else {        /* the right stick scrolls the page (the text of About, a long list) */
                    float d = ImGui::GetKeyMagnitude2d(ImGuiKey_GamepadRStickLeft, ImGuiKey_GamepadRStickRight,
                                                       ImGuiKey_GamepadRStickUp, ImGuiKey_GamepadRStickDown).y;
                    if (d != 0) ImGui::SetScrollY(ImGui::GetScrollY() + d * fs * 20 * ImGui::GetIO().DeltaTime);
                }
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        }
        g_tab_request = -1;
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    if (g_restart_note && !look) ImGui::TextColored(ImVec4(1, 0.75f, 0.4f, 1), "Some changes take effect at the next start.");
    if (look) {
        if (foot) ImGui::TextDisabled("%s", foot);
    } else {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", g_help.c_str());
        ImGui::PopTextWrapPos();
    }
    if (look) look_cursor();
    if (faded) ImGui::PopStyleVar();
    ImGui::End();
    ImGui::PopFont();
    menu_sounds(capturing);
    ImGui::Render();
    /* opening and closing: the page (background and rows, not the frame) faded in over the game.
     * On the vertices: the rows draw much of themselves in their own colours (style alpha would
     * miss them) */
    if (look && g_f1_art && anim_p < 1) {
        ImDrawData *dd = ImGui::GetDrawData();
        ImDrawList *bg = ImGui::GetBackgroundDrawList();
        for (int l = 0; l < dd->CmdListsCount; l++) {
            ImDrawList *dl = dd->CmdLists[l];
            for (int i = 0; i < dl->VtxBuffer.Size; i++) {
                if (dl == bg && i >= frame_v0 && i < frame_v1) continue;
                ImU32 &col = dl->VtxBuffer.Data[i].col;
                unsigned a = (col >> IM_COL32_A_SHIFT) & 0xff;
                a = (unsigned)((float)a * anim_p + 0.5f);
                col = (col & ~IM_COL32_A_MASK) + (a << IM_COL32_A_SHIFT);
            }
        }
    }
    /* the game's look: everything half a game pixel right and down. The game places its
     * menu pieces at half pixels (its row text at x 38.5) and the GS filters them, so each
     * texel spreads over two pixels; drawn on whole pixels, ours looked sharper than the
     * game's (owner, 2026-12-15). ImGui's sampler is linear: the same softening. */
    if (look) {
        ImDrawData *dd = ImGui::GetDrawData();
        /* (a sharper picture: to its nearest whole texel, or the sharp letters would blur) */
        float n = g_look_density, off = n > 1.5f ? roundf(0.5f * n) / n : 0.5f;
        dd->DisplayPos.x -= off;
        dd->DisplayPos.y -= off;
    }
    render_to(rtv, rw, rh);
}

extern "C" int overlay_menu_in_picture(void) {
    if (g_ready && !g_open && (g_dlog_open || jukebox_page_is_open() || gallery_frame_shown() || card_header_shown() || options_bar_shown() || movie_subtitle())) return 1;
    /* not the Shader page: a side panel over the picture being tuned, as before */
    return g_ready && g_open && (g_first || !(g_tab == TAB_SHADER && g_tab_request < 0));
}

extern "C" void overlay_draw_in_picture(void *rtv, int w, int h, int lw, int lh, int nw, int wx, int wy, int ww, int wh) {
    if (lw <= 0 || lh <= 0 || ww <= 0 || wh <= 0) return;
    g_pic_next = true;
    g_pic_nw = nw;
    if ((g_look_ok || g_dlog_open || jukebox_page_is_open() || gallery_frame_shown() || card_header_shown() || options_bar_shown() || movie_subtitle()) && nw > 0) lw = nw;   /* the game's look: the game's own pixels */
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
