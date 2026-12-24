/* Eternal Poison PC: load the game's executable into EE RAM and run the
 * recompiled code from its entry point.
 *
 * usage: eternal-poison.exe [path to SLUS_217.79]   (default: read it from the disc image)
 */
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <dbghelp.h>
#include <xmmintrin.h>
#include <pmmintrin.h>
#include "runtime.h"
#include "cpu_check.h"
#include "movie.h"
#include "game_info.h"
#include "watchdog.h"
#include "frame_prof.h"
#include "hw.h"
#include "pad_script.h"
#include "iso.h"
#include "thread_check.h"
void gfx_init(void);

static void load_elf(const char *path) {
    uint8_t *d;
    if (!path) {
        /* straight from the disc image */
        IsoFile e;
        path = GAME_ELF " on the disc";
        if (!iso_find("/" GAME_ELF, &e)) ep_fatal(GAME_ELF " not found: check the disc image or data folder in game.ini");
        d = (uint8_t *)malloc(e.size);
        if (!iso_read(e.lsn, 0, e.size, d)) ep_fatal("cannot read " GAME_ELF " from the disc image");
    } else {
        FILE *f = fopen(path, "rb");
        if (!f) ep_fatal("cannot open %s", path);
        char magic[4] = {0};
        if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "\x7f" "ELF", 4) != 0)
            ep_fatal("%s is not an ELF file (a disc image goes in --iso, EP_ISO or [General] iso)", path);
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        d = (uint8_t *)malloc((size_t)size);
        if (fread(d, 1, (size_t)size, f) != (size_t)size) ep_fatal("short read on %s", path);
        fclose(f);
    }
    if (memcmp(d, "\x7f" "ELF", 4) != 0) ep_fatal("%s is not an ELF file", path);
    uint32_t entry, phoff;
    uint16_t phnum, phentsize;
    memcpy(&entry, d + 24, 4);
    memcpy(&phoff, d + 28, 4);
    memcpy(&phentsize, d + 42, 2);
    memcpy(&phnum, d + 44, 2);
    if (entry != g_entry_point)
        ep_fatal("%s has entry %08x, but the code was recompiled from an executable with entry %08x",
                 path, entry, g_entry_point);
    for (int k = 0; k < phnum; k++) {
        uint32_t ph[8];
        memcpy(ph, d + phoff + k * phentsize, sizeof ph);
        if (ph[0] != 1) continue;       /* PT_LOAD */
        memcpy(g_ram + (ph[2] & 0x01FFFFFF), d + ph[1], ph[4]);
        memset(g_ram + (ph[2] & 0x01FFFFFF) + ph[4], 0, ph[5] - ph[4]);
        ep_log("boot", "loaded %08x..%08x", ph[2], ph[2] + ph[5]);
    }
    free(d);
}

/* how the start went, for recordings made from the start (pad_script.c's header) */
static int g_boot_skip_logos;
/* settings that change the game's timing, for a recording's "# settings:" line */
const char *record_settings(void) {
    static char h[64];
    snprintf(h, sizeof h, "improved_menus=%d", config_bool("General", "improved_menus"));
    return h;
}

const char *record_header(void) {
    static char h[64];
    snprintf(h, sizeof h, "skip_logos=%d lockstep=%d", g_boot_skip_logos, clock_lockstep());
    return h;
}

/* the fast-forward key (Tab) sets the game clock's speed */
static int g_fast_forward;
int fast_forward_active(void) { return g_fast_forward; }
/* on and really faster: not while a movie holds it at normal speed (movie.c) */
int fast_forward_running(void) { return g_fast_forward && !movie_holds_speed(); }

double g_title_at = -1;        /* game second of "title reached" (overlay_first_start) */
/* the first music (the title's) started: the logo skip is off; "title reached" is
 * logged once on every run (test scripts anchor on it) */
void title_reached(void) {
    static int done;
    if (done) return;
    done = 1;
    void logo_skip_enable(int on);
    logo_skip_enable(0);
    g_title_at = host_seconds();
    ep_log("boot", "title reached: %s speed (%.1f s)", g_fast_forward ? "fast forward" : "normal", host_seconds());
}

/* the fast-forward speed: [General] fast_forward_speed, or for tests
 * EP_FAST_FORWARD=N (N > 1: that speed, up to 64) */
static double fast_forward_speed(void) {
    const char *e = getenv("EP_FAST_FORWARD");
    double n = e ? atof(e) : 0;
    if (n > 1) return n > 64 ? 64 : n;
    return config_num("General", "fast_forward_speed", 1.5, 8);
}

/* the clock's speed as it should be now (also when a movie starts or ends) */
void fast_forward_apply(void) {
    double speed = fast_forward_running() ? fast_forward_speed() : 1.0;
    if (speed != clock_speed()) clock_set_speed(speed);
}

/* Tab in the window: fast forward on/off (Settings [General] fast_forward_speed) */
void fast_forward_toggle(void) {
    g_fast_forward = !g_fast_forward;
    fast_forward_apply();
    ep_log("gfx", "fast forward %s (%gx)%s", g_fast_forward ? "on" : "off", fast_forward_speed(),
           g_fast_forward && movie_holds_speed() ? ", after the movie" : "");
}

/* crash_<date time>.dmp next to game.log: the threads' stacks and registers at the
 * crash, for a bug report (opened with WinDbg or Visual Studio together with the
 * exe). dbghelp.dll is part of Windows; loaded here, not linked. 0: not written. */
static int write_crash_dump(EXCEPTION_POINTERS *e, char *name, size_t n) {
    typedef BOOL(WINAPI * DumpFn)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                  PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
    HMODULE dbg = LoadLibraryA("dbghelp.dll");
    DumpFn dump = dbg ? (DumpFn)(void *)GetProcAddress(dbg, "MiniDumpWriteDump") : NULL;
    if (!dump) return 0;
    SYSTEMTIME t;
    GetLocalTime(&t);
    snprintf(name, n, "crash_%04d-%02d-%02d_%02d-%02d-%02d.dmp", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    HANDLE f = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    MINIDUMP_EXCEPTION_INFORMATION mi = {GetCurrentThreadId(), e, FALSE};
    BOOL ok = dump(GetCurrentProcess(), GetCurrentProcessId(), f,
                   (MINIDUMP_TYPE)(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory), &mi, NULL, NULL);
    CloseHandle(f);
    if (!ok) DeleteFileA(name);
    return ok != 0;
}

/* a crash (access violation etc.): log where, so game.log tells what happened.
 * The address is given as in the exe's symbol table (llvm-nm / profres.py). */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *e) {
    uint64_t pc = (uint64_t)e->ExceptionRecord->ExceptionAddress;
    uint64_t base = (uint64_t)GetModuleHandle(NULL);
    HMODULE m = NULL;
    char mod[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)pc, &m))
        GetModuleFileNameA(m, mod, sizeof mod);
    ep_log("crash", "exception %08lx at %016llx (exe address %llx, in %s), thread %lu, accessing %llx",
           e->ExceptionRecord->ExceptionCode, (unsigned long long)pc,
           (unsigned long long)(pc - base + 0x140000000ull), mod, GetCurrentThreadId(),
           e->ExceptionRecord->NumberParameters > 1 ? (unsigned long long)e->ExceptionRecord->ExceptionInformation[1] : 0ull);
    if (pc < 0x10000) {             /* a call through a NULL pointer: the caller is on the stack */
        uint64_t ret = *(uint64_t *)e->ContextRecord->Rsp;
        ep_log("crash", "called from exe address %llx", (unsigned long long)(ret - base + 0x140000000ull));
    }
    { void wd_crash_report(void); wd_crash_report(); }
    static volatile LONG shown;
    if (!InterlockedExchange(&shown, 1)) {
        char dmp[64], text[400];
        if (write_crash_dump(e, dmp, sizeof dmp)) {
            ep_log("crash", "crash dump written: %s", dmp);
            snprintf(text, sizeof text, "The game crashed.\n\nFor a bug report, please keep game.log and %s "
                     "(both in the game's folder) and say what you were doing.", dmp);
        } else {
            snprintf(text, sizeof text, "The game crashed.\n\nFor a bug report, please keep game.log (in the "
                     "game's folder) and say what you were doing.");
        }
        ep_error_box(text);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Everything the program writes by name (game.log, F12 screenshots and dumps,
 * F9 recordings, profiles, watchdog reports) goes to its own folder, wherever
 * it was started from (a shortcut's "Start in", a command prompt elsewhere):
 * the port is fully portable. EP_OUTPUT_DIR overrides it (the test runner
 * gives each run its own folder). */
static void output_dir_init(void) {
    char dir[MAX_PATH];
    const char *env = getenv("EP_OUTPUT_DIR");
    if (env && *env) {
        snprintf(dir, sizeof dir, "%s", env);
    } else {
        DWORD n = GetModuleFileNameA(NULL, dir, sizeof dir);
        char *slash = n && n < sizeof dir ? strrchr(dir, '\\') : NULL;
        if (!slash) return;
        *slash = 0;
    }
    SetCurrentDirectoryA(dir);
}

int g_restarted;                /* started by the settings menu's Restart (gfx.c window_show) */

#ifdef EP_THREAD_CHECK
/* the thread checker's reports go to the log; the EE thread's add the guest stack */
static void tc_log_line(const char *line) { ep_log("thread", "%s", line); }
static void tc_guest_stack(void) {
    Cpu *c = kernel_current_cpu();
    if (c) ep_log_stack(c);
}
static void tc_at_exit(void) { tc_summary(); }
#endif

int main(int argc, char **argv) {
    /* --compile-shaders <folder>: the GPU renderers' shaders compiled into the folder, then
     * exit (tools/make_package.py: the package ships them, so a first start does not wait
     * ~10 s for the compiler on a slow PC). The exit code is the number that failed. */
    if (argc == 3 && !strcmp(argv[1], "--compile-shaders")) {
        extern int gs_gpu_compile_shaders(const char *dir);
        return gs_gpu_compile_shaders(argv[2]);
    }
    {   /* Windows display scaling (150%/200% on 4K screens) would otherwise give us a
         * smaller virtual screen and stretch the finished picture: CRT shader scanlines
         * and masks drawn at the low size came out as bands (owner, 2026-12-07) */
        HMODULE u32 = GetModuleHandleA("user32.dll");
        typedef BOOL(WINAPI * SetCtx)(HANDLE);
        SetCtx set = u32 ? (SetCtx)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext") : NULL;
        if (!set || !set((HANDLE)-4 /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */)) SetProcessDPIAware();
    }
    {   /* EP_CPU_MASK=<hex> (tests): run on those processors only, as a PC with fewer would
         * (the GS worker count follows the processors the game may use) */
        const char *m = getenv("EP_CPU_MASK");
        if (m) SetProcessAffinityMask(GetCurrentProcess(), (DWORD_PTR)strtoull(m, NULL, 16));
    }
    {   /* started by the settings menu's Restart: wait until the old copy has closed
         * (game.log, the memory cards, the audio device) */
        const char *pid = getenv("EP_RESTART_WAIT");
        if (pid) {
            extern int g_restarted;
            g_restarted = 1;
            HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)strtoul(pid, NULL, 10));
            if (old) { WaitForSingleObject(old, 10000); CloseHandle(old); }
            SetEnvironmentVariableA("EP_RESTART_WAIT", NULL);
            _putenv("EP_RESTART_WAIT=");
        }
    }
    output_dir_init();          /* before anything is written (game.log) */
    /* this thread runs the game; it also does the graphics work until a feed
     * thread takes it over (gfx_init) */
    tc_thread(TC_EE | TC_GFX, "EE");
#ifdef EP_THREAD_CHECK
    tc_log_hook = tc_log_line;
    tc_guest_stack_hook = tc_guest_stack;
    atexit(tc_at_exit);
#endif
    SetUnhandledExceptionFilter(crash_filter);
    extern const int g_build_cpu_level;      /* gs/cpu_level.c */
    int pc_level = cpu_level();
    if (pc_level < g_build_cpu_level) {      /* before the GS code: it is built for that level */
        const char *why = pc_level < 2 ? CPU_TOO_OLD :
            "The game in this folder was set up on a newer PC and cannot run on this PC's processor.\n\n"
            "Extract the whole " GAME_PORT_NAME " download over this folder again and start it: "
            "the game is then set up for this PC. Your saves and settings are kept.";
        ep_log("boot", "built for x86-64-v%d, this PC has v%d: %s", g_build_cpu_level, pc_level, why);
        ep_error_box(why);
        return 1;
    }
    /* switches: --record (record the player's input from the start: EP_RECORD,
     * pad_script.c), --iso PATH (the disc image: EP_ISO, as the tools pass it); the first
     * other argument is an ELF to run (default: from the disc image) */
    const char *elf = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--record")) _putenv("EP_RECORD=1");
        else if (!strcmp(argv[i], "--iso") && i + 1 < argc) {
            static char env[1100];
            snprintf(env, sizeof env, "EP_ISO=%s", argv[++i]);
            _putenv(env);
        }
        else if (!strncmp(argv[i], "--", 2)) ep_log("boot", "unknown switch %s", argv[i]);
        else if (!elf) elf = argv[i];
    }
    /* the EE flushes denormals to zero */
    _MM_SET_FLUSH_ZERO_MODE(_MM_FLUSH_ZERO_ON);
    _MM_SET_DENORMALS_ZERO_MODE(_MM_DENORMALS_ZERO_ON);
    host_seconds();
    ep_log("boot", GAME_PORT_NAME " " GAME_PORT_VERSION ", %u recompiled functions, built for x86-64-v%d (this PC: v%d)",
           g_function_count, g_build_cpu_level, pc_level);
    config_init();
    {   /* a pad script plays with the menus it was recorded with: [General] improved_menus from
         * its header ("improved_menus=1"), else off (scripts made before the setting existed
         * saw the game's own menus). EP_IMPROVED_MENUS, when set, wins. */
        if (getenv("EP_PAD_SCRIPT") && *getenv("EP_PAD_SCRIPT") && !getenv("EP_IMPROVED_MENUS")) {
            int im = pad_script_header_int("improved_menus", 0) != 0;
            _putenv_s("EP_IMPROVED_MENUS", im ? "1" : "0");
            ep_log("boot", "improved menuing %s (as the pad script was recorded)", im ? "on" : "off");
        }
    }
    { void hd_pack_load(void); hd_pack_load(); }   /* a PCSX2 texture pack (hd_pictures.c) */
    {   /* lockstep (log.c): EP_LOCKSTEP=1; recording from the start (the replay must see
         * what the player saw); a pad script recorded that way (its header) */
        const char *r = getenv("EP_RECORD"), *l = getenv("EP_LOCKSTEP");
        int rec = r && *r && strcmp(r, "0") && (!getenv("EP_PAD_SCRIPT") || !strcmp(r, "2"));
        int on = l ? atoi(l) != 0 : rec || pad_script_header_int("lockstep", 0);
        if (on) clock_lockstep_start();
    }
    frame_prof_init("ee");     /* EP_FRAME_PROFILE: per-frame time per component */
    wd_init();                 /* watchdog: scripted runs that get stuck end with a report */
#ifdef EP_DEBUG_STACK
    {
        /* EP_BREAK="1c96c0,1c9850,...": function entries to log (log.c ep_break_hit) */
        extern uint32_t g_ep_break, *g_break_map;
        const char *e = getenv("EP_BREAK");
        if (e) {
            g_break_map = (uint32_t *)calloc(0x40000, 4);
            while (*e) {
                char *end;
                uint32_t a = (uint32_t)strtoul(e, &end, 16);
                if (end == e) break;
                g_ep_break = a;
                g_break_map[(a >> 7) & 0x3FFFF] |= 1u << ((a >> 2) & 31);
                e = *end == ',' ? end + 1 : end;
            }
        }
    }
#endif
    { void prof_start(void); prof_start(); }
    mem_init();
    hw_init();
    iso_init();
    { void audio_init(void); audio_init(); }
    sif_init();
    gfx_init();
    ipu_init();
    { void gfx_wait_shader(void); gfx_wait_shader(); }   /* [Video] shader compiling: wait, game not started */
    /* after the set-up (the first start compiles the GPU shaders, seconds) */
    {   /* [General] skip_logos: skip the logos in the game's own logo sequence
         * (logo_skip.c); EP_SKIP_LOGOS=0/1 overrides it */
        const char *e = getenv("EP_SKIP_LOGOS");
        void logo_skip_enable(int on);
        /* a replay of a recording made from the start does what the recording did */
        int from_script = pad_script_header_int("skip_logos", -1);
        g_boot_skip_logos = e ? atoi(e) != 0 : from_script >= 0 ? from_script : config_bool("General", "skip_logos");
        logo_skip_enable(g_boot_skip_logos);
        if (from_script >= 0 && !e) ep_log("boot", "logos %s (as the pad script was recorded)", from_script ? "skipped" : "shown");
    }
    /* tests: start with fast forward on (EP_FAST_FORWARD=1: the ini's speed; =N: N x; =0: off) */
    { const char *ff = getenv("EP_FAST_FORWARD"); if (ff && strcmp(ff, "0")) fast_forward_toggle(); }
    load_elf(elf);
    kernel_init();
    kernel_run_main(g_entry_point);
}

