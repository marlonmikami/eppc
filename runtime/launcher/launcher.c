/* The launcher: the one program players start, at the top of the player package
 * (GAME_LAUNCHER_EXE, tools/make_package.py):
 *
 *     <package>/GAME_LAUNCHER_EXE      this
 *     <package>/place_game_iso_here/   the player's disc image
 *     <package>/game/                  the game: GAME_EXE, data/, saves, settings
 *     <package>/setup/                 what builds the game (tools/setup.py); deleted after
 *                                      a successful setup, brought back by an update
 *
 * The game is built when game/GAME_EXE exists and game/port_version.txt equals the
 * version setup/ would build (setup/runtime/src/game_info.h): then setup/ is
 * deleted (if still there) and the game started. Otherwise the setup runs, in a
 * window with a progress bar: the disc image is the first .iso in
 * place_game_iso_here, else the player picks it; not needed at all when game/data
 * is a complete copy from an earlier setup (an update). The setup's output goes to
 * game/setup.log; "@progress N text" lines move the bar, "@error text" is shown if
 * it fails; "@error-image text" (the disc image is wrong or unreadable) offers to
 * choose another image and run again. When it succeeds, setup/ is deleted and the
 * window offers "Close Setup" and "Launch Game" (owner, 2026-12-09); later starts go
 * straight to the game. The setup and everything it starts run in a job object, so stopping
 * the launcher stops them; at below-normal priority, so the PC stays usable while
 * it compiles on every core. Our own code only: nothing from the game.
 *
 * RecompLauncher (recomplauncher.json at the package's top, docs/RECOMPLAUNCHER.md):
 * "--prepare [--iso=<image>]" is the same setup without a window: "progress 0.42 text"
 * lines on stdout, "wrong-input game <why>" when the disc image is the problem, the
 * reason last when it fails, "progress 1 Already built" when the game is current. With
 * RECOMPLAUNCHER=1 the launcher waits for the game (so RecompLauncher sees it running)
 * and keeps setup/ (an update is rebuilt from game/data without the disc). */
#define UNICODE
#define _UNICODE
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../src/game_info.h"
#include "../src/cpu_check.h"

#define PL 2048                          /* path buffers (the manifest allows long paths) */
#define APP_PROGRESS (WM_APP + 1)        /* wParam percent, lParam text (malloc'd) */
#define APP_DONE (WM_APP + 2)            /* wParam the setup's exit code */
#define APP_CLEANED (WM_APP + 3)         /* setup/ deleted: the game is ready */
#define ID_CANCEL 100
#define ID_CLOSE 101
#define ID_LAUNCH 102

static wchar_t g_root[PL], g_game[PL], g_exe[PL], g_setup[PL], g_python[PL], g_script[PL];
static const wchar_t *g_title = L"" GAME_PORT_NAME;
static HWND g_win, g_head, g_status, g_bar, g_cancel, g_close, g_launch;
static HFONT g_font;
static HANDLE g_job, g_proc, g_log = INVALID_HANDLE_VALUE;
static int g_running, g_cancelled, g_image_error, g_ready, g_launch_game;
static DWORD g_exit = 1;
static wchar_t g_error[2048];
static wchar_t g_heading[512];

static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

/* started by RecompLauncher (it sets RECOMPLAUNCHER=1 for the game and the setup step) */
static int under_recomplauncher(void)
{
    const wchar_t *v = _wgetenv(L"RECOMPLAUNCHER");
    return v && !wcscmp(v, L"1");
}

/* MessageBoxW's arguments, shown as a task dialog: the same look, but silent
 * (message boxes with an icon play the Windows sound; owner, 2026-12-09) */
static int box(HWND owner, const wchar_t *text, const wchar_t *title, UINT flags)
{
    TASKDIALOGCONFIG c = {sizeof c};
    c.hwndParent = owner;
    c.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    c.pszWindowTitle = title;
    c.pszContent = text;
    UINT type = flags & MB_TYPEMASK;
    c.dwCommonButtons = type == MB_YESNO ? (TDCBF_YES_BUTTON | TDCBF_NO_BUTTON)
                      : type == MB_OKCANCEL ? (TDCBF_OK_BUTTON | TDCBF_CANCEL_BUTTON) : TDCBF_OK_BUTTON;
    if (type == MB_YESNO)
        c.dwFlags &= ~TDF_ALLOW_DIALOG_CANCELLATION;   /* as a message box: answer Yes or No */
    UINT icon = flags & MB_ICONMASK;
    c.pszMainIcon = icon == MB_ICONERROR ? TD_ERROR_ICON : icon == MB_ICONWARNING ? TD_WARNING_ICON
                  : icon ? TD_INFORMATION_ICON : NULL;
    if (flags & MB_DEFBUTTON2)
        c.nDefaultButton = type == MB_YESNO ? IDNO : IDCANCEL;
    int r = 0;
    if (FAILED(TaskDialogIndirect(&c, &r, NULL, NULL)))
        r = MessageBoxW(owner, text, title, flags);
    return r;
}

static void message(const wchar_t *text, UINT icon)
{
    box(g_win, text, g_title, MB_OK | icon);
}

/* the first line of a small text file, trimmed; "" when missing */
static void read_line(const wchar_t *path, char *out, int n)
{
    out[0] = 0;
    FILE *f = _wfopen(path, L"rb");
    if (!f)
        return;
    if (!fgets(out, n, f))
        out[0] = 0;
    fclose(f);
    size_t l = strlen(out);
    while (l && (out[l - 1] == '\n' || out[l - 1] == '\r' || out[l - 1] == ' '))
        out[--l] = 0;
}

/* can this PC run the game in game/? The setup built it for its PC's processor level
 * (cpu_level.txt); a folder moved to an older PC needs the setup again */
static int game_fits(void)
{
    wchar_t p[PL];
    char level[16];
    swprintf(p, PL, L"%ls\\cpu_level.txt", g_game);
    read_line(p, level, sizeof level);
    return atoi(level) <= cpu_level();
}

/* the version setup/ builds: GAME_PORT_VERSION in its copy of game_info.h */
static void setup_version(char *out, int n)
{
    wchar_t p[PL];
    out[0] = 0;
    swprintf(p, PL, L"%ls\\runtime\\src\\game_info.h", g_setup);
    FILE *f = _wfopen(p, L"rb");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *k = strstr(line, "#define GAME_PORT_VERSION");
        char *q = k ? strchr(k, '"') : NULL;
        char *e = q ? strchr(q + 1, '"') : NULL;
        if (e) {
            int l = (int)(e - q - 1) < n - 1 ? (int)(e - q - 1) : n - 1;
            memcpy(out, q + 1, l);
            out[l] = 0;
            break;
        }
    }
    fclose(f);
}

static int data_complete(void)
{
    wchar_t a[PL], b[PL];
    swprintf(a, PL, L"%ls\\data\\disc_index.txt", g_game);
    swprintf(b, PL, L"%ls\\data\\" GAME_ELF, g_game);
    return exists(a) && exists(b);
}

/* the first .iso or .chd in place_game_iso_here by name (as tools/setup.py does) */
static int find_iso(wchar_t *out)
{
    static const wchar_t *const kinds[] = {L"*.iso", L"*.chd"};
    wchar_t pat[PL], best[MAX_PATH] = L"";
    WIN32_FIND_DATAW fd;
    for (int k = 0; k < 2; k++) {
        swprintf(pat, PL, L"%ls\\place_game_iso_here\\%ls", g_root, kinds[k]);
        HANDLE h = FindFirstFileW(pat, &fd);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && (!best[0] || wcscmp(fd.cFileName, best) < 0))
                wcscpy(best, fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!best[0])
        return 0;
    swprintf(out, PL, L"%ls\\place_game_iso_here\\%ls", g_root, best);
    return 1;
}

static int pick_iso(wchar_t *out);

static int ask_iso(wchar_t *out)
{
    if (box(NULL,
            L"The first time it starts, " GAME_PORT_NAME L" builds the game from your own copy of "
            L"Eternal Poison (USA).\n\n"
            L"No disc image was found in the place_game_iso_here folder. Choose your .iso or .chd file "
            L"in the next window.\n\n"
            L"(With the image in place_game_iso_here, this question is skipped.)",
            g_title, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK)
        return 0;
    return pick_iso(out);
}

static int pick_iso(wchar_t *out)
{
    OPENFILENAMEW ofn = {sizeof ofn};
    out[0] = 0;
    ofn.lpstrFilter = L"Disc images (*.iso, *.chd)\0*.iso;*.chd\0All files (*.*)\0*.*\0";
    ofn.lpstrFile = out;
    ofn.nMaxFile = PL;
    ofn.lpstrTitle = L"Choose your Eternal Poison (USA) disc image";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    return GetOpenFileNameW(&ofn);
}

/* the command line after the program's own name (passed on to the game) */
static const wchar_t *args_after_exe(void)
{
    const wchar_t *c = GetCommandLineW();
    if (*c == L'"') {
        c++;
        while (*c && *c != L'"')
            c++;
        if (*c)
            c++;
    } else {
        while (*c && *c != L' ' && *c != L'\t')
            c++;
    }
    while (*c == L' ' || *c == L'\t')
        c++;
    return c;
}

static int run_game(void)
{
    static wchar_t cmd[PL * 2];
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    swprintf(cmd, PL * 2, L"\"%ls\" %ls", g_exe, args_after_exe());
    AllowSetForegroundWindow(ASFW_ANY);
    if (!CreateProcessW(g_exe, cmd, NULL, NULL, FALSE, 0, NULL, g_game, &si, &pi)) {
        wchar_t t[PL + 128];
        swprintf(t, PL + 128, L"The game could not be started (error %lu):\n%ls", GetLastError(), g_exe);
        message(t, MB_ICONERROR);
        return 1;
    }
    CloseHandle(pi.hThread);
    DWORD code = 0;
    if (under_recomplauncher()) {
        /* RecompLauncher follows this process: play time, and the save backup when it ends */
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hProcess);
    return (int)code;
}

/* setup/ is no longer needed once the game is built (an update brings a new one) */
static void delete_setup(void)
{
    static wchar_t from[PL + 2];
    memset(from, 0, sizeof from);
    wcsncpy(from, g_setup, PL);                     /* double-NUL terminated */
    SHFILEOPSTRUCTW op = {0};
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    SHFileOperationW(&op);                          /* if it fails, the next start tries again */
}

/* ---- the setup's output ---- */

static void handle_line(const char *s)
{
    static wchar_t w[8192];
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 8192))
        return;
    if (!wcsncmp(w, L"@progress ", 10)) {
        wchar_t *end;
        long p = wcstol(w + 10, &end, 10);
        while (*end == L' ')
            end++;
        PostMessageW(g_win, APP_PROGRESS, (WPARAM)p, (LPARAM)_wcsdup(end));
    } else if (!wcsncmp(w, L"@error ", 7)) {
        wcsncpy(g_error, w + 7, 2047);
    } else if (!wcsncmp(w, L"@error-image ", 13)) {
        wcsncpy(g_error, w + 13, 2047);
        g_image_error = 1;
    }
}

static DWORD WINAPI reader(void *pipe)
{
    static char buf[4096], line[16384];
    size_t ln = 0;
    DWORD got;
    while (ReadFile(pipe, buf, sizeof buf, &got, NULL) && got) {
        if (g_log != INVALID_HANDLE_VALUE) {
            DWORD w;
            WriteFile(g_log, buf, got, &w, NULL);
        }
        for (DWORD i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\n') {
                line[ln] = 0;
                handle_line(line);
                ln = 0;
            } else if (c != '\r' && ln < sizeof line - 1) {
                line[ln++] = c;
            }
        }
    }
    if (ln) {
        line[ln] = 0;
        handle_line(line);
    }
    CloseHandle(pipe);
    DWORD code = 1;
    WaitForSingleObject(g_proc, INFINITE);
    GetExitCodeProcess(g_proc, &code);
    PostMessageW(g_win, APP_DONE, code, 0);
    return 0;
}

/* the setup (tools/setup.py) in a job, its output into *rd; g_proc its process */
static int spawn_setup(const wchar_t *iso, HANDLE *rd_out)
{
    static wchar_t cmd[PL * 4];
    /* -X utf8: the output is UTF-8 (paths in messages); -I ignores the player's
     * own Python settings; -u: progress lines arrive as they are printed */
    swprintf(cmd, PL * 4, L"\"%ls\" -I -u -X utf8 \"%ls\" --game \"%ls\"%ls%ls%ls", g_python, g_script, g_game,
             iso ? L" --iso \"" : L"", iso ? iso : L"", iso ? L"\"" : L"");

    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return 0;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE nul = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, NULL);

    g_job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = {0};
    lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &lim, sizeof lim);

    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nul;
    si.hStdOutput = wr;
    si.hStdError = wr;
    BOOL ok = CreateProcessW(g_python, cmd, NULL, NULL, TRUE,
                             CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS,
                             NULL, g_root, &si, &pi);
    CloseHandle(wr);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!ok) {
        CloseHandle(rd);
        return 0;
    }
    AssignProcessToJobObject(g_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    g_proc = pi.hProcess;
    *rd_out = rd;
    return 1;
}

static int start_setup(const wchar_t *iso)
{
    HANDLE rd;
    if (!spawn_setup(iso, &rd))
        return 0;
    g_running = 1;
    CloseHandle(CreateThread(NULL, 0, reader, rd, 0, NULL));
    return 1;
}

/* ---- the window ---- */

static int S(int v, UINT dpi) { return MulDiv(v, (int)dpi, 96); }

enum { CW = 460, CH = 160 };             /* client size at 96 dpi */

static void layout(UINT dpi)
{
    NONCLIENTMETRICSW ncm = {sizeof ncm};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi);
    HFONT f = CreateFontIndirectW(&ncm.lfMessageFont);
    HWND all[] = {g_head, g_status, g_bar, g_cancel, g_close, g_launch};
    for (int i = 0; i < 6; i++)
        SendMessageW(all[i], WM_SETFONT, (WPARAM)f, TRUE);
    if (g_font)
        DeleteObject(g_font);
    g_font = f;
    MoveWindow(g_head, S(16, dpi), S(14, dpi), S(CW - 32, dpi), S(48, dpi), TRUE);
    MoveWindow(g_status, S(16, dpi), S(68, dpi), S(CW - 32, dpi), S(20, dpi), TRUE);
    MoveWindow(g_bar, S(16, dpi), S(92, dpi), S(CW - 32, dpi), S(18, dpi), TRUE);
    MoveWindow(g_cancel, S(CW - 16 - 90, dpi), S(122, dpi), S(90, dpi), S(26, dpi), TRUE);
    MoveWindow(g_launch, S(CW - 16 - 110, dpi), S(122, dpi), S(110, dpi), S(26, dpi), TRUE);
    MoveWindow(g_close, S(CW - 16 - 110 - 8 - 110, dpi), S(122, dpi), S(110, dpi), S(26, dpi), TRUE);
}

static DWORD WINAPI cleanup_thread(void *unused)
{
    (void)unused;
    delete_setup();
    PostMessageW(g_win, APP_CLEANED, 0, 0);
    return 0;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE: {
        HINSTANCE hi = ((CREATESTRUCTW *)lp)->hInstance;
        g_head = CreateWindowW(L"STATIC", g_heading, WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 0, 0, h, NULL, hi, NULL);
        g_status = CreateWindowW(L"STATIC", L"Starting", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                 0, 0, 0, 0, h, NULL, hi, NULL);
        g_bar = CreateWindowW(PROGRESS_CLASSW, NULL, WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, h, NULL, hi, NULL);
        SendMessageW(g_bar, PBM_SETRANGE32, 0, 100);
        g_cancel = CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                 0, 0, 0, 0, h, (HMENU)(INT_PTR)ID_CANCEL, hi, NULL);
        g_close = CreateWindowW(L"BUTTON", L"Close Setup", WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
                                0, 0, 0, 0, h, (HMENU)(INT_PTR)ID_CLOSE, hi, NULL);
        g_launch = CreateWindowW(L"BUTTON", L"Launch Game", WS_CHILD | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                 0, 0, 0, 0, h, (HMENU)(INT_PTR)ID_LAUNCH, hi, NULL);
        layout(GetDpiForWindow(h));
        return 0;
    }
    case WM_DPICHANGED: {
        RECT *r = (RECT *)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout(HIWORD(wp));
        return 0;
    }
    case APP_PROGRESS: {
        wchar_t *t = (wchar_t *)lp;
        SendMessageW(g_bar, PBM_SETPOS, wp, 0);
        if (t) {
            SetWindowTextW(g_status, t);
            free(t);
        }
        return 0;
    }
    case APP_DONE:
        g_running = 0;
        g_exit = (DWORD)wp;
        if (g_exit == 0 && !g_cancelled && exists(g_exe)) {
            /* built: remove setup/ (a few seconds), then the two buttons */
            SendMessageW(g_bar, PBM_SETPOS, 100, 0);
            SetWindowTextW(g_status, L"Removing the setup files");
            EnableWindow(g_cancel, FALSE);
            if (under_recomplauncher())
                PostMessageW(h, APP_CLEANED, 0, 0);   /* setup/ stays: updates rebuild from it */
            else
                CloseHandle(CreateThread(NULL, 0, cleanup_thread, NULL, 0, NULL));
            return 0;
        }
        DestroyWindow(h);
        return 0;
    case APP_CLEANED: {
        g_ready = 1;
        SetWindowTextW(g_head, L"The game is ready.\nFrom now on, " GAME_LAUNCHER_EXE L" starts it straight away.");
        SetWindowTextW(g_status, L"Setup complete.");
        ShowWindow(g_cancel, SW_HIDE);
        ShowWindow(g_close, SW_SHOW);
        ShowWindow(g_launch, SW_SHOW);
        SendMessageW(h, DM_SETDEFID, ID_LAUNCH, 0);
        SetFocus(g_launch);
        FLASHWINFO fw = {sizeof fw, h, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
        FlashWindowEx(&fw);                       /* the player may be in another window */
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == ID_CANCEL)
            SendMessageW(h, WM_CLOSE, 0, 0);
        else if (LOWORD(wp) == ID_LAUNCH && g_ready) {
            g_launch_game = 1;
            DestroyWindow(h);
        } else if (LOWORD(wp) == ID_CLOSE && g_ready)
            DestroyWindow(h);
        return 0;
    case WM_CLOSE:
        if (g_running) {
            if (box(h, L"Stop the setup?\n\nIt can be run again later by starting this program; "
                               L"the game files copied so far are kept.",
                            g_title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
                return 0;
            g_cancelled = 1;
            TerminateJobObject(g_job, 1);             /* the reader sees the end and posts APP_DONE */
            return 0;
        }
        if (!g_ready && !IsWindowEnabled(g_cancel))
            return 0;                                 /* removing the setup files: a moment */
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

/* 0: the game is built (g_launch_game: the player chose Launch Game); 1: failed or
 * stopped (already told); 2: the disc image is the problem (g_error says why) */
static int run_setup(HINSTANCE hi, const wchar_t *iso, int update, int have_data)
{
    wchar_t p[PL];
    g_running = g_cancelled = g_image_error = g_ready = g_launch_game = 0;
    g_exit = 1;
    g_error[0] = 0;
    CreateDirectoryW(g_game, NULL);
    swprintf(p, PL, L"%ls\\setup.log", g_game);
    g_log = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log == INVALID_HANDLE_VALUE) {
        swprintf(p, PL, L"This folder cannot be written to:\n%ls\n\nMove the " GAME_PORT_NAME
                 L" folder somewhere you can write to (for example Documents or another drive; "
                 L"not Program Files) and start it again.", g_root);
        message(p, MB_ICONERROR);
        return 1;
    }

    /* space: the game files (~2.6 GB) and the work folder (~1 GB) */
    ULARGE_INTEGER avail;
    double need = have_data ? 1.0 : 4.0;
    if (GetDiskFreeSpaceExW(g_root, &avail, NULL, NULL) && avail.QuadPart / 1073741824.0 < need) {
        swprintf(p, PL, L"Not enough free space on this drive: the setup needs about %.0f GB, "
                 L"%.1f GB are free.", need, avail.QuadPart / 1073741824.0);
        message(p, MB_ICONERROR);
        return 1;
    }

    if (update) {
        char v[64];
        setup_version(v, sizeof v);
        swprintf(g_heading, 512, L"Updating " GAME_PORT_NAME L" to version %hs.\n"
                 L"Your saves and settings are kept. This takes a few minutes.", v);
    } else {
        swprintf(g_heading, 512, L"Building the game from your disc image. This takes a few minutes "
                 L"and is needed only once.");
    }

    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    static WNDCLASSW wc;
    if (!wc.lpfnWndProc) {
        wc.lpfnWndProc = wndproc;
        wc.hInstance = hi;
        wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"EPLauncher";
        RegisterClassW(&wc);
    }

    UINT dpi = GetDpiForSystem();
    RECT r = {0, 0, S(CW, dpi), S(CH, dpi)};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    int w = r.right - r.left, h = r.bottom - r.top;
    g_win = CreateWindowExW(0, wc.lpszClassName, update ? L"" GAME_PORT_NAME L" update" : L"" GAME_PORT_NAME L" setup",
                            style, (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2,
                            w, h, NULL, NULL, hi, NULL);
    if (!g_win)
        return 1;
    ShowWindow(g_win, SW_SHOW);

    if (!start_setup(iso)) {
        swprintf(p, PL, L"The setup could not be started (error %lu). The setup folder may be incomplete: "
                 L"download the package again.", GetLastError());
        message(p, MB_ICONERROR);
        DestroyWindow(g_win);
        return 1;
    }
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(g_win, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    g_win = NULL;
    CloseHandle(g_log);
    g_log = INVALID_HANDLE_VALUE;
    if (g_job) {
        CloseHandle(g_job);
        g_job = NULL;
    }
    if (g_proc) {
        CloseHandle(g_proc);
        g_proc = NULL;
    }
    if (g_cancelled)
        return 1;
    if (g_ready)
        return 0;
    if (g_image_error)
        return 2;
    if (g_exit != 0 || !exists(g_exe)) {
        static wchar_t t[4096];
        swprintf(t, 4096, L"The setup did not finish:\n\n%ls\n\nThe details are in game\\setup.log.",
                 g_error[0] ? g_error : L"it stopped unexpectedly.");
        message(t, MB_ICONERROR);
        return 1;
    }
    return 0;
}

/* ---- RecompLauncher's setup step: --prepare, no window ---- */

static char g_perr[4096];                 /* the setup's last @error / @error-image text */
static int g_perr_image;

static void out(const char *fmt, ...)
{
    char b[8192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 2, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n > (int)sizeof b - 3)
        n = (int)sizeof b - 3;
    b[n++] = '\n';
    DWORD w;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (h && h != INVALID_HANDLE_VALUE)
        WriteFile(h, b, (DWORD)n, &w, NULL);
}

static void to_utf8(const wchar_t *w, char *o, int n)
{
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, o, n, NULL, NULL))
        o[0] = 0;
}

/* a setup line (UTF-8): "@progress N text" -> "progress 0.NN text" */
static void prepare_line(const char *s)
{
    if (!strncmp(s, "@progress ", 10)) {
        char *end;
        long p = strtol(s + 10, &end, 10);
        while (*end == ' ')
            end++;
        out("progress %.2f %s", p / 100.0, end);
    } else if (!strncmp(s, "@error-image ", 13)) {
        snprintf(g_perr, sizeof g_perr, "%s", s + 13);
        g_perr_image = 1;
    } else if (!strncmp(s, "@error ", 7)) {
        snprintf(g_perr, sizeof g_perr, "%s", s + 7);
    } else if (!strncmp(s, "@warning ", 9)) {
        out("Warning: %s", s + 9);
    }
}

/* the value of --iso=<path> or --iso <path>, or NULL */
static const wchar_t *iso_arg(wchar_t **argv, int argc)
{
    for (int i = 1; i < argc; i++) {
        if (!wcsncmp(argv[i], L"--iso=", 6))
            return argv[i] + 6;
        if (!wcscmp(argv[i], L"--iso") && i + 1 < argc)
            return argv[i + 1];
    }
    return NULL;
}

static int prepare(wchar_t **argv, int argc, int have_setup, int have_game)
{
    char built[64], want[64], u[PL * 3];
    wchar_t p[PL];
    swprintf(p, PL, L"%ls\\port_version.txt", g_game);
    read_line(p, built, sizeof built);
    setup_version(want, sizeof want);
    if (have_game && (!have_setup || (want[0] && !strcmp(built, want)))) {
        out("progress 1 Already built");
        return 0;
    }
    if (!have_setup) {
        out("The setup folder is missing. Install the game again (your saves in the game folder are kept).");
        return 1;
    }
    if (cpu_level() < 2) {
        out("%s", CPU_TOO_OLD);
        return 1;
    }
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\EternalPoisonRecompSetup");
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) {
        out("The setup is already running.");
        return 1;
    }
    int have_data = data_complete();
    static wchar_t found[PL];
    const wchar_t *iso = iso_arg(argv, argc);
    if (iso && *iso) {
        if (!exists(iso)) {
            to_utf8(iso, u, sizeof u);
            out("wrong-input game This file cannot be found: %s", u);
            return 1;
        }
    } else if (!have_data) {
        if (!find_iso(found)) {
            out("wrong-input game No disc image was given. Choose your Eternal Poison (USA) disc image (.iso).");
            return 1;
        }
        iso = found;
    } else {
        iso = NULL;                              /* an update: game/data is complete */
    }
    ULARGE_INTEGER avail;
    double need = have_data ? 1.0 : 4.0;
    if (GetDiskFreeSpaceExW(g_root, &avail, NULL, NULL) && avail.QuadPart / 1073741824.0 < need) {
        out("Not enough free space on this drive: the setup needs about %.0f GB, %.1f GB are free.", need,
            avail.QuadPart / 1073741824.0);
        return 1;
    }
    CreateDirectoryW(g_game, NULL);
    swprintf(p, PL, L"%ls\\setup.log", g_game);
    g_log = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    out("progress 0 Starting the setup");
    HANDLE rd;
    if (!spawn_setup(iso, &rd)) {
        out("The setup could not be started (error %lu). Install the game again.", GetLastError());
        return 1;
    }
    static char buf[4096], line[16384];
    size_t ln = 0;
    DWORD got;
    while (ReadFile(rd, buf, sizeof buf, &got, NULL) && got) {
        if (g_log != INVALID_HANDLE_VALUE) {
            DWORD w;
            WriteFile(g_log, buf, got, &w, NULL);
        }
        for (DWORD i = 0; i < got; i++) {
            if (buf[i] == '\n') {
                line[ln] = 0;
                prepare_line(line);
                ln = 0;
            } else if (buf[i] != '\r' && ln < sizeof line - 1) {
                line[ln++] = buf[i];
            }
        }
    }
    if (ln) {
        line[ln] = 0;
        prepare_line(line);
    }
    CloseHandle(rd);
    DWORD code = 1;
    WaitForSingleObject(g_proc, INFINITE);
    GetExitCodeProcess(g_proc, &code);
    if (g_log != INVALID_HANDLE_VALUE)
        CloseHandle(g_log);
    if (code == 0 && exists(g_exe)) {
        out("progress 1 Done");
        return 0;
    }
    if (g_perr_image) {
        out("wrong-input game %s", g_perr);
        return 1;
    }
    out("The setup did not finish: %s (The details are in game\\setup.log.)",
        g_perr[0] ? g_perr : "it stopped unexpectedly.");
    return 1;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev; (void)cmdline; (void)show;
    wchar_t self[PL];
    DWORD n = GetModuleFileNameW(NULL, self, PL);
    if (!n || n >= PL)
        return 1;
    wcscpy(g_root, self);
    *wcsrchr(g_root, L'\\') = 0;
    swprintf(g_game, PL, L"%ls\\game", g_root);
    swprintf(g_exe, PL, L"%ls\\" GAME_EXE, g_game);
    swprintf(g_setup, PL, L"%ls\\setup", g_root);
    swprintf(g_python, PL, L"%ls\\python\\python.exe", g_setup);
    swprintf(g_script, PL, L"%ls\\tools\\setup.py", g_setup);

    int have_setup = exists(g_python) && exists(g_script);
    int have_game = exists(g_exe) && game_fits();
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++)
        if (!wcscmp(argv[i], L"--prepare"))
            return prepare(argv, argc, have_setup, have_game);
    if (cpu_level() < 2) {                               /* before a setup that would be for nothing */
        message(L"" CPU_TOO_OLD, MB_ICONERROR);
        return 1;
    }
    if (!have_setup) {
        if (have_game)
            return run_game();
        message(L"The game is not set up for this PC yet, and the setup folder is missing.\n\n"
                L"Extract the whole " GAME_PORT_NAME L" package again (keep the game folder: "
                L"it has your saves) and start this program.", MB_ICONERROR);
        return 1;
    }

    /* setup/ present: is the game already built from this version? */
    char built[64], want[64];
    wchar_t vf[PL];
    swprintf(vf, PL, L"%ls\\port_version.txt", g_game);
    read_line(vf, built, sizeof built);
    setup_version(want, sizeof want);
    if (have_game && want[0] && !strcmp(built, want)) {
        if (!under_recomplauncher())
            delete_setup();                           /* left over (an earlier delete failed) */
        return run_game();
    }

    /* one setup at a time */
    HANDLE mtx = CreateMutexW(NULL, TRUE, L"Local\\EternalPoisonRecompSetup");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        message(L"The setup is already running.", MB_ICONINFORMATION);
        return 1;
    }

    int have_data = data_complete();               /* an update, or a setup stopped after the copy */
    static wchar_t iso[PL];
    const wchar_t *use_iso = NULL;
    if (!have_data) {
        if (!find_iso(iso) && !ask_iso(iso))
            return 1;
        use_iso = iso;
    }
    for (;;) {
        int r = run_setup(hi, use_iso, have_game, have_data);
        if (r == 0)
            break;
        if (r == 1)
            return 1;
        /* the disc image is wrong or unreadable: say why, offer another */
        static wchar_t t[4096];
        swprintf(t, 4096, L"This disc image cannot be used:\n\n%ls\n\n%ls%ls%ls"
                 L"The game needs Eternal Poison (USA) (the undub works too). Choose another disc image?",
                 g_error, use_iso ? L"File: " : L"", use_iso ? use_iso : L"", use_iso ? L"\n\n" : L"");
        if (box(NULL, t, g_title, MB_YESNO | MB_ICONWARNING) != IDYES || !pick_iso(iso))
            return 1;
        use_iso = iso;
    }
    ReleaseMutex(mtx);
    CloseHandle(mtx);
    return g_launch_game ? run_game() : 0;
}
