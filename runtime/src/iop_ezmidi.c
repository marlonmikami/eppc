/* EZMIDI.IRX, the game's own IOP driver (high level).
 *
 * The game built its sound and its disc streaming on Sony's ezmidi sample:
 * RPC server 0x12346 takes 308-byte commands; the command number's high
 * byte is the group (1 = file loads, 2 = transfers, 3/4/5/6 = sound), the low
 * byte the operation. When a load finishes, the real driver calls back into
 * the EE's RPC server 0x12349 (thread 3), whose handler copies data and wakes
 * the requesting thread; here the data goes straight into EE memory and the
 * thread is woken directly.
 *
 * Loads run in the background (since 2026-12-15, owner: slow disc reads on the game
 * thread made the picture snag): a loader thread reads, and the EE thread applies the
 * result (copies it, wakes the thread) at its next kernel poll (ezmidi_poll, through
 * kernel_host_event), in request order. Only requests the game waits for: loads naming a
 * thread to wake, and songs / voice clips, whose slot answers "not ready, still
 * playing" (0x209, 0x205) until they start; a stop meanwhile cancels the start. In
 * lockstep (recorded tests) and with EP_SYNC_LOADS=1, everything at once as before.
 *
 * File request layout (as the EE fills it, see EE 0x0018be60):
 *   +0x04 u16 kind (< 0x100: into EE memory; 0x2xx: sound data for the IOP)
 *   +0x08 EE destination  +0x0c byte position in the file (big files come in chunks)
 *   +0x10 offset of the file in the archive, in 2048-byte sectors
 *   +0x14 size in bytes
 *   +0x18 thread to wake  +0x1c path ("/sound/ETC/mainse.bd")
 */
#include <ctype.h>
#include <stdlib.h>
#include <windows.h>
#include "runtime.h"
#include "movie.h"
#include "prompt_hi.h"
#include "hd_pictures.h"
#include "sound_check.h"
#include "texmap.h"
#include "sif.h"
#include "iso.h"
#include "host_pad.h"
#include "thread_check.h"

static uint32_t rd32(const uint8_t *p, uint32_t off) { uint32_t v; memcpy(&v, p + off, 4); return v; }

/* the archive a path lives in: /<dir>/... -> \DATA\<DIR>.DAT */
static int archive_for(const char *path, IsoFile *out) {
    static struct { char name[32]; IsoFile f; int ok; } cache[32];
    static int ncache;
    while (*path == '/' || *path == '\\') path++;
    char dir[32];
    int n = 0;
    while (path[n] && path[n] != '/' && path[n] != '\\' && n < 31) { dir[n] = (char)toupper((unsigned char)path[n]); n++; }
    dir[n] = 0;
    for (int k = 0; k < ncache; k++)
        if (!strcmp(cache[k].name, dir)) { *out = cache[k].f; return cache[k].ok; }
    char iso_path[64];
    snprintf(iso_path, sizeof iso_path, "cdrom0:/DATA/%s.DAT;1", dir);
    IsoFile f;
    int ok = iso_find(iso_path, &f);
    if (ncache < 32) { snprintf(cache[ncache].name, 32, "%s", dir); cache[ncache].f = f; cache[ncache].ok = ok; ncache++; }
    *out = f;
    return ok;
}


/* Replacement files: a file at mods/<path> next to the program (the game's own
 * path, e.g. mods/status/sysicn.tm2 for "/status/sysicn.tm2") is loaded instead
 * of the archive's copy. The disc data is never changed; deleting the file
 * brings the original back. Same size as the original (the game reads it into
 * a buffer of that size): a shorter file is refused with a log line.
 * The button prompt pictures (tools/prompt_paste.py, made by the setup), one folder per
 * style: mods/prompts (Xbox), mods/prompts_playstation, mods/prompts_nintendo; used
 * for the style [Video] button_prompts names (auto: from the controller in use,
 * prompt_style), after mods/<path> (so a file of the player's own wins). Original:
 * none, the game's own PS2 prompts. Switching takes effect when the game next loads
 * a picture (the next screen); the ones it keeps in memory are exchanged there
 * (prompt_sheets_follow).
 * Returns 1 when it filled buf. */
static int mod_read_from(const char *dir, const char *path, uint32_t pos, uint32_t n, uint8_t *buf);
void jukebox_title_file(const char *path, uint32_t pos, uint8_t *buf, uint32_t n);   /* jukebox.c */

/* the prompt styles: their folders under mods/ and names for the log */
enum { PS_ORIGINAL, PS_NINTENDO, PS_PLAYSTATION, PS_XBOX, PS_COUNT };
static const char *const k_style_dir[PS_COUNT] = {NULL, "prompts_nintendo", "prompts_playstation", "prompts"};
static const char *const k_style_name[PS_COUNT] = {"Original (PS2)", "Nintendo", "PlayStation", "Xbox"};

/* [Video] button_prompts -> a style. auto follows the controller in use (host_pad.c):
 * Xbox, PlayStation or Nintendo pictures for those controllers, the game's own with
 * none or another kind. EP_PROMPTS=1/0 (tests) is xbox / original. Said in the log
 * when it changes. */
static int prompt_style(void) {
    const char *v = config_str("Video", "button_prompts");
    /* EP_PROMPTS_LATER=<s>:<value> (tests): from game second s on, as if the player had
     * chosen <value> in the menu then */
    static double later_t = -1;
    static char later_v[32];
    if (later_t < 0) {
        const char *e = getenv("EP_PROMPTS_LATER");
        later_t = 1e300;
        if (e && strchr(e, ':')) { later_t = atof(e); snprintf(later_v, sizeof later_v, "%s", strchr(e, ':') + 1); }
    }
    if (host_seconds() >= later_t) v = later_v;
    int st;
    if (!_stricmp(v, "auto")) {
        int k = host_pad_kind();
        st = k == HOST_PAD_XBOX ? PS_XBOX : k == HOST_PAD_PLAYSTATION ? PS_PLAYSTATION
           : k == HOST_PAD_NINTENDO ? PS_NINTENDO : PS_ORIGINAL;
    } else if (!_stricmp(v, "xbox") || !_stricmp(v, "true") || !strcmp(v, "1")) st = PS_XBOX;
    else if (!_stricmp(v, "playstation")) st = PS_PLAYSTATION;
    else if (!_stricmp(v, "nintendo")) st = PS_NINTENDO;
    else st = PS_ORIGINAL;
    static int said = -1;
    if (st != said) {
        ep_log("mods", "button prompts: %s (setting %s)", k_style_name[st], v);
        said = st;
    }
    return st;
}

/* the settings menu: 1 when a [Video] button_prompts value can be chosen, i.e. its
 * pictures are installed */
int prompt_style_installed(const char *value) {
    for (int st = PS_NINTENDO; st < PS_COUNT; st++) {
        if (_stricmp(value, k_style_name[st])) continue;
        char dir[MAX_PATH + 40];
        DWORD len = GetModuleFileNameA(NULL, dir, MAX_PATH);
        char *slash = len ? strrchr(dir, '\\') : NULL;
        snprintf(slash ? slash + 1 : dir, 40, "mods\\%s", k_style_dir[st]);
        DWORD attr = GetFileAttributesA(dir);
        return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    }
    return 1;       /* auto, original */
}

static int mod_read_ex(const char *path, uint32_t pos, uint32_t n, uint8_t *buf, int prompts);
static int mod_read(const char *path, uint32_t pos, uint32_t n, uint8_t *buf) {
    return mod_read_ex(path, pos, n, buf, prompt_style());
}

/* style: the prompt pictures that apply (prompt_style, asked on the EE thread: the
 * background loader calls this too) */
static int mod_read_ex(const char *path, uint32_t pos, uint32_t n, uint8_t *buf, int style) {
    static char dir[MAX_PATH] = "";
    static int have = -1;
    if (have < 0) {
        DWORD len = GetModuleFileNameA(NULL, dir, sizeof dir);
        char *slash = len ? strrchr(dir, '\\') : NULL;
        if (slash) strcpy(slash, "\\mods"); else strcpy(dir, "mods");
        DWORD attr = GetFileAttributesA(dir);
        have = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
        if (have) {
            ep_log("mods", "replacement files from %s", dir);
            /* the painted words larger, for any prompt style (gs/prompt_hi.c) */
            char words[MAX_PATH + 32];
            snprintf(words, sizeof words, "%s\\words\\sharp.bin", dir);
            prompt_hi_load(words);
        }
    }
    if (have > 0 && mod_read_from(dir, path, pos, n, buf)) return 1;
    if (style <= PS_ORIGINAL || style >= PS_COUNT) return 0;
    /* a style without its pictures made (the setup failed, or a style added since):
     * the game's own prompts, said once per style in the log */
    static int prompts_have[PS_COUNT] = {-1, -1, -1, -1};
    char prompts[MAX_PATH + 32];
    snprintf(prompts, sizeof prompts, "%s\\%s", dir, k_style_dir[style]);
    if (prompts_have[style] < 0) {
        DWORD attr = GetFileAttributesA(prompts);
        prompts_have[style] = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
        if (!prompts_have[style])
            ep_log("mods", "%s button prompts chosen but %s is missing: the game's own prompts (see the README)",
                   k_style_name[style], prompts);
        else {
            /* the same prompts larger, for internal resolutions above 1 (gs/prompt_hi.c): read
             * before the game gets the first picture they belong to */
            char sharp[MAX_PATH + 48];
            snprintf(sharp, sizeof sharp, "%s\\sharp.bin", prompts);
            prompt_hi_load(sharp);
        }
    }
    return prompts_have[style] && mod_read_from(prompts, path, pos, n, buf);
}

static int mod_read_from(const char *dir, const char *path, uint32_t pos, uint32_t n, uint8_t *buf) {
    char host[MAX_PATH + 300];
    snprintf(host, sizeof host, "%s%s%s", dir, path[0] == '/' ? "" : "\\", path);
    for (char *p = host + strlen(dir); *p; p++) if (*p == '/') *p = '\\';
    FILE *f = fopen(host, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    int ok = size >= (long)(pos + n) && fseek(f, (long)pos, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
    fclose(f);
    if (!ok) ep_log("mods", "%s: %ld bytes, the game reads %u at %u: too short, using the original", host, size, n, pos);
    else ep_log("mods", "\"%s\" replaced (%u bytes from %s)", path, n, host);
    return ok;
}

/* ---- prompt textures the game keeps in memory -----------------------------------------
 * The game reads most pictures again for each screen, but the main icon sheet
 * (/status/sysicn.tm2: LB, RB, Menu, the small face buttons) only at the start, and sends it to
 * the GS again from its own copy (the load's buffer is shared: the copy is somewhere else).
 * When the prompt style changes, EE memory is searched once for the pixels and the palette of
 * each prompt texture loaded so far, exactly as they were, and the new style's are written over
 * them (the same size and layout: prompt_paste.py); the next screen shows it. EE thread only. */
#define KEPT 64                                 /* more than the prompt textures there are */
static struct { char path[128]; uint32_t size, lsn; uint8_t *data; int style; } g_kept[KEPT];

static int is_prompt_texture(const char *path) {
    size_t l = strlen(path);
    if (l < 5 || l >= sizeof g_kept[0].path || _stricmp(path + l - 4, ".tm2")) return 0;
    char dir[MAX_PATH + 400];
    DWORD len = GetModuleFileNameA(NULL, dir, MAX_PATH);
    char *slash = len ? strrchr(dir, '\\') : NULL;
    if (!slash) return 0;
    for (int st = PS_NINTENDO; st < PS_COUNT; st++) {
        snprintf(slash + 1, 300, "mods\\%s%s%s", k_style_dir[st], path[0] == '/' ? "" : "/", path);
        if (GetFileAttributesA(dir) != INVALID_FILE_ATTRIBUTES) return 1;
    }
    return 0;
}

/* a whole file was loaded; lsn: its first sector on the disc (the game's own version) */
static void prompt_sheet_loaded(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n, uint32_t lsn, int style) {
    if (pos || n < 128 || memcmp(buf, "TIM2", 4) || !is_prompt_texture(path)) return;
    int i = 0;
    while (i < KEPT && g_kept[i].data && strcmp(g_kept[i].path, path)) i++;
    if (i == KEPT) return;
    free(g_kept[i].data);
    g_kept[i].data = (uint8_t *)malloc(n);
    if (!g_kept[i].data) return;
    memcpy(g_kept[i].data, buf, n);
    snprintf(g_kept[i].path, sizeof g_kept[i].path, "%s", path);
    g_kept[i].size = n; g_kept[i].lsn = lsn; g_kept[i].style = style;
}

/* every copy of old in EE memory (GS data starts on 16 bytes) becomes now (NULL: only counted); how many */
static int ee_exchange(const uint8_t *old, const uint8_t *now, uint32_t n) {
    uint32_t key = 0;                           /* 16 bytes that are not all the same */
    while (key + 32 <= n && !memcmp(old + key, old + key + 1, 15)) key += 16;
    int found = 0;
    for (uint32_t a = 0x100000; a + n <= 0x02000000u; a += 16) {
        if (memcmp(g_ram + a + key, old + key, 16) || memcmp(g_ram + a, old, n)) continue;
        for (uint32_t k = 0; now && k < n; k++) st8(a + k, now[k]);
        found++;
        a += (n - 1) & ~15u;
    }
    return found;
}

/* once a game frame (hw.c, vblank) */
void prompt_sheets_follow(void) {
    static int last = -1;
    int st = prompt_style();
    if (st == last) return;
    last = st;
    for (int i = 0; i < KEPT && g_kept[i].data; i++) {
        uint32_t n = g_kept[i].size;
        uint8_t *was = g_kept[i].data, *now;
        if (g_kept[i].style == st || !(now = (uint8_t *)malloc(n))) continue;
        uint32_t h = was[5] == 1 ? 128 : 16;        /* the first picture: header, pixels, palette */
        uint32_t clut = rd32(was, h + 4), img = rd32(was, h + 8), px = h + (was[h + 12] | (uint32_t)was[h + 13] << 8);
        if (!(mod_read_ex(g_kept[i].path, 0, n, now, st) || iso_read(g_kept[i].lsn, 0, n, now)) ||
            memcmp(was, now, 16) || !img || (uint64_t)px + img + clut > n) {
            free(now);
            continue;
        }
        /* both or neither: pixels with another style's palette would show wrong colours */
        int a = 0, b = 0;
        if (clut >= 16 && ee_exchange(was + px + img, NULL, clut) && (a = ee_exchange(was + px, now + px, img)) != 0)
            b = ee_exchange(was + px + img, now + px + img, clut);
        if (a) ep_log("mods", "\"%s\" in memory: now the %s prompts (%d / %d copies)", g_kept[i].path, k_style_name[st], a, b);
        free(was);
        g_kept[i].data = now;
        g_kept[i].style = st;
    }
}

/* A file of an archive by the game's path ("/status/sbg000.tm2", "/dmap/ev/ev107.tm2"), read
 * whole, with the replacement files applied as for the game's own loads (mods/, the prompt
 * style in use): the settings menu's art (menu_art.c), the Jukebox screen's. The archive's
 * index X.HED: 44-byte records, each name preceded by three numbers (hash, byte offset,
 * size); the top folder's list starts at record 2 and ends at --DirEnd--; a folder's record
 * holds the record number where its own list starts instead of an offset
 * (tools/dat_extract.py read_paths). Returns a malloc'd buffer (caller frees) or NULL. */
/* where a file of an archive is: its archive, byte offset and size (0: not found) */
static int game_file_find(const char *path, IsoFile *dat, uint32_t *off_out, uint32_t *size_out) {
    IsoFile hed;
    if (!iso_ready() || !archive_for(path, dat)) return 0;
    const char *p = path;
    while (*p == '/' || *p == '\\') p++;
    const char *name = strchr(p, '/');
    if (!name) return 0;
    name++;
    char hp[64];
    int n = (int)(name - 1 - p);
    if (n <= 0 || n > 31) return 0;
    snprintf(hp, sizeof hp, "cdrom0:/DATA/%.*s.HED;1", n, p);
    for (char *c = hp; *c; c++) *c = (char)toupper((unsigned char)*c);
    if (!iso_find(hp, &hed) || hed.is_dir || hed.size < 64 || hed.size > (4u << 20)) return 0;
    uint8_t *h = (uint8_t *)malloc(hed.size);
    if (!h) return 0;
    int found = 0;
    if (iso_read(hed.lsn, 0, hed.size, h)) {
        uint32_t end = 0;
        for (uint32_t k = 0; k + 10 <= hed.size; k++)
            if (!memcmp(h + k, "--DirEnd--", 10)) { end = k; break; }
        if (end >= 8) {
            uint32_t base = end - 44 * ((end - 8) / 44);
            const char *part = name;            /* the path below the folder being searched */
            for (uint32_t i = 2; base + 44 * i + 32 <= hed.size; i++) {
                const char *nm = (const char *)h + base + 44 * i;
                if (!strncmp(nm, "--DirEnd--", 10)) break;
                const char *slash = strchr(part, '/');
                size_t pl = slash ? (size_t)(slash - part) : strlen(part);
                if (pl == 0 || pl >= 32 || base + 44 * i < 12 || _strnicmp(nm, part, pl) || nm[pl]) continue;
                if (slash) {                    /* a folder: on in its own list */
                    uint32_t first = rd32(h, base + 44 * i - 8);
                    if (first < 2 || first == i || base + 44 * first + 32 > hed.size) break;   /* (each folder takes a part of the path: no loop) */
                    part = slash + 1;
                    i = first - 1;
                    continue;
                }
                uint32_t off = rd32(h, base + 44 * i - 8), sz = rd32(h, base + 44 * i - 4);
                if (off % 0x800 || !sz || sz > (64u << 20) || (uint64_t)off + sz > dat->size) break;
                *off_out = off;
                *size_out = sz;
                found = 1;
                break;
            }
        }
    }
    free(h);
    return found;
}

uint8_t *game_file_read(const char *path, uint32_t *size_out) {
    IsoFile dat;
    uint32_t off, sz;
    if (!game_file_find(path, &dat, &off, &sz) || sz > (16u << 20)) return NULL;
    uint8_t *out = (uint8_t *)malloc(sz);
    if (out && (mod_read(path, 0, sz, out) || iso_read(dat.lsn, off, sz, out))) *size_out = sz;
    else { free(out); out = NULL; }
    return out;
}

/* the first sector and size of an archive file on the disc (streams: the Jukebox's music) */
int game_file_place(const char *path, uint32_t *lsn, uint32_t *size) {
    IsoFile dat;
    uint32_t off, sz;
    if (!game_file_find(path, &dat, &off, &sz)) return 0;
    *lsn = dat.lsn + off / 0x800;
    *size = sz;
    return 1;
}

/* ---- loads in the background ------------------------------------------------------ */
enum { J_EE, J_BANK, J_VOICE, J_BGM };
typedef struct Job {
    struct Job *next;
    int type, started;
    volatile LONG done;
    char path[257];
    uint32_t lsn, pos, size, dest, thread;      /* lsn: the file's first sector */
    int prompts;                                /* the prompt style (prompt_style) */
    uint8_t *buf;
    uint32_t got;                               /* bytes read (0: the read failed) */
    int slot, autoplay;                         /* J_VOICE, J_BGM */
    unsigned cancel;                            /* g_slot_cancel[slot] when asked */
    uint32_t rate;
    int bank, is_header;                        /* J_BANK */
    uint32_t ee, ee_size;
    uint8_t *ee_buf;
    void *prep;                                 /* J_BGM: audio_stream_prepare */
    double t0, ms;
} Job;
#define PEND_SLOTS 16
static CRITICAL_SECTION g_jlock;
static Job *g_jhead, *g_jtail;
static HANDLE g_jev;
static int g_slot_pending[PEND_SLOTS];          /* songs / clips not started yet, per slot */
static unsigned g_slot_cancel[PEND_SLOTS];      /* a stop since: drop the start */

static double now_ms(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static int mod_read_ex(const char *path, uint32_t pos, uint32_t n, uint8_t *buf, int prompts);

static DWORD WINAPI loader_thread(LPVOID arg) {
    (void)arg;
    tc_thread(TC_JOB, "disc loader");
    for (;;) {
        WaitForSingleObject(g_jev, INFINITE);
        for (;;) {
            EnterCriticalSection(&g_jlock);
            Job *j = g_jhead;
            while (j && j->started) j = j->next;
            if (j) j->started = 1;
            LeaveCriticalSection(&g_jlock);
            if (!j) break;
            void *audio_stream_prepare(uint32_t lsn, uint32_t size);
            switch (j->type) {
            case J_EE:
                j->buf = (uint8_t *)malloc(j->size ? j->size : 1);
                if (j->size && (mod_read_ex(j->path, j->pos, j->size, j->buf, j->prompts) ||
                                iso_read(j->lsn, j->pos, j->size, j->buf))) j->got = j->size;
                break;
            case J_BANK:
                j->buf = (uint8_t *)malloc(j->size ? j->size : 1);
                if (iso_read(j->lsn, 0, j->size, j->buf)) j->got = j->size;
                if (j->ee_size) {
                    j->ee_buf = (uint8_t *)malloc(j->ee_size + 0x30);
                    if (!iso_read(j->lsn, 0, j->ee_size + 0x30, j->ee_buf)) { free(j->ee_buf); j->ee_buf = NULL; }
                }
                break;
            case J_VOICE:
                j->buf = (uint8_t *)malloc(j->size);
                if (iso_read(j->lsn, j->pos, j->size, j->buf)) j->got = j->size;
                break;
            case J_BGM:
                j->prep = audio_stream_prepare(j->lsn, j->size);
                break;
            }
            j->ms = now_ms() - j->t0;
            InterlockedExchange(&j->done, 1);
            void kernel_host_event(void);
            kernel_host_event();
        }
    }
    return 0;
}

static int loads_async(void) {
    static int sync = -1;
    if (sync < 0) {
        sync = getenv("EP_SYNC_LOADS") && atoi(getenv("EP_SYNC_LOADS"));
        InitializeCriticalSection(&g_jlock);
        g_jev = CreateEventA(NULL, FALSE, FALSE, NULL);
        if (!sync) CreateThread(NULL, 0, loader_thread, NULL, 0, NULL);
    }
    return !sync && !clock_lockstep();
}

static void job_add(Job *j) {
    j->t0 = now_ms();
    if ((j->type == J_VOICE || j->type == J_BGM) && j->slot >= 0 && j->slot < PEND_SLOTS) {
        g_slot_pending[j->slot]++;
        j->cancel = g_slot_cancel[j->slot];
    }
    EnterCriticalSection(&g_jlock);
    if (g_jtail) g_jtail->next = j; else g_jhead = j;
    g_jtail = j;
    LeaveCriticalSection(&g_jlock);
    SetEvent(g_jev);
}

/* a song or clip still loading in a slot (0x205, 0x209) */
static int slot_pending(int slot) { return slot >= 0 && slot < PEND_SLOTS && g_slot_pending[slot] > 0; }
/* a stop for a slot: a song or clip still loading for it does not start */
static void slot_cancel(int slot) { if (slot >= 0 && slot < PEND_SLOTS && g_slot_pending[slot]) g_slot_cancel[slot]++; }

/* the EE thread (kernel.c host_events): finished loads, in request order */
void ezmidi_poll(void) {
    TC_ON(TC_EE);
    for (;;) {
        EnterCriticalSection(&g_jlock);
        Job *j = g_jhead;
        if (!j || !j->done) { LeaveCriticalSection(&g_jlock); return; }
        g_jhead = j->next;
        if (!g_jhead) g_jtail = NULL;
        LeaveCriticalSection(&g_jlock);
        int live = 1;
        if ((j->type == J_VOICE || j->type == J_BGM) && j->slot >= 0 && j->slot < PEND_SLOTS) {
            g_slot_pending[j->slot]--;
            live = j->cancel == g_slot_cancel[j->slot];
        }
        switch (j->type) {
        case J_EE:
            if (j->got) {
                jukebox_title_file(j->path, j->pos, j->buf, j->got);
                for (uint32_t k = 0; k < j->got; k++) st8(j->dest + k, j->buf[k]);
                prompt_sheet_loaded(j->path, j->pos, j->buf, j->got, j->lsn, j->prompts);
                hd_picture_loaded(j->path, j->pos, j->buf, j->got);
                movie_file(j->path, j->pos, j->buf, j->got);
                if (texmap_on()) texmap_file(j->path, j->pos, j->buf, j->got);
            } else if (j->size)
                ep_log("ezmidi", "load \"%s\": read failed", j->path);
            ep_log("ezmidi", "load \"%s\" (%u bytes) -> EE %08x (background, %.1f ms)", j->path, j->size, j->dest, j->ms);
            { void dlog_file(const char *); dlog_file(j->path); }
            free(j->buf);
            break;
        case J_BANK: {
            void audio_se_bank_data(int index, int is_header, uint8_t *buf, uint32_t got);
            audio_se_bank_data(j->bank, j->is_header, j->buf, j->got);
            if (j->ee_buf) for (uint32_t k = 0; k < j->ee_size; k++) st8(j->ee + k, j->ee_buf[0x30 + k]);
            free(j->ee_buf);
            ep_log("ezmidi", "SE bank %d %s \"%s\" (background, %.1f ms)", j->bank, j->is_header ? "header" : "samples",
                   j->path, j->ms);
            break;
        }
        case J_VOICE: {
            void audio_voice_play_data(int slot, uint8_t *raw, uint32_t got, uint32_t rate, int vol, int autoplay);
            if (!j->got) snd_problem("voice clip: disc read failed (\"%s\")", j->path);
            if (live) audio_voice_play_data(j->slot, j->buf, j->got, j->rate, 127, j->autoplay);
            else free(j->buf);
            ep_log("ezmidi", "voice \"%s\" on slot %d %s (background, %.1f ms)", j->path, j->slot,
                   live ? "starts" : "was stopped while loading", j->ms);
            break;
        }
        case J_BGM: {
            void audio_stream_begin(int slot, uint32_t lsn, uint32_t size, void *prep, int autoplay);
            if (live) audio_stream_begin(j->slot, j->lsn, j->size, j->prep, j->autoplay);
            if (live) movie_sound(j->path, j->slot);
            else free(j->prep);
            ep_log("ezmidi", "BGM \"%s\" on slot %d %s (background, %.1f ms)", j->path, j->slot,
                   live ? "starts" : "was stopped while loading", j->ms);
            break;
        }
        }
        if (j->thread && j->thread != 0xFFFFFFFFu) kernel_wakeup_thread((int)j->thread);
        free(j);
    }
}

static Job *job_new(int type, const char *path) {
    Job *j = (Job *)calloc(1, sizeof *j);
    j->type = type;
    snprintf(j->path, sizeof j->path, "%s", path);
    return j;
}

static void file_request(SifRpcCall *c) {
    const uint8_t *r = c->in;
    uint16_t kind; memcpy(&kind, r + 4, 2);
    uint32_t offset = rd32(r, 0x10), size = rd32(r, 0x14), thread = rd32(r, 0x18);
    uint32_t dest = kind < 0x100 ? rd32(r, 0x08) : 0, dest_size = 0;
    char path[257];
    memcpy(path, r + 0x1c, 256);
    path[256] = 0;
    IsoFile dat;
    int waits = thread && thread != 0xFFFFFFFFu;      /* the game sleeps until woken */
    int found = archive_for(path, &dat);
    int voice = c->fno == 0x201 && strlen(path) > 4 && !strcmp(path + strlen(path) - 4, ".ags");
    if (found && loads_async()) {
        Job *j = NULL;
        if (dest && waits) {
            j = job_new(J_EE, path);
            j->lsn = dat.lsn + offset; j->pos = rd32(r, 0x0c); j->size = size; j->dest = dest; j->thread = thread;
            j->prompts = prompt_style();
        } else if (!dest && voice && size >= 16 && size <= (8u << 20)) {
            static int rate = -1;
            if (rate < 0) rate = getenv("EP_VOICE_RATE") ? atoi(getenv("EP_VOICE_RATE")) : 44100;
            j = job_new(J_VOICE, path);
            j->lsn = dat.lsn + offset; j->pos = rd32(r, 0x0c); j->size = size; j->rate = (uint32_t)rate;
            j->slot = (int)rd32(r, 284); j->autoplay = (rd32(r, 288) & 2) != 0; j->thread = thread;
        } else if (!dest && c->fno == 0x201 && !voice) {
            j = job_new(J_BGM, path);
            j->lsn = dat.lsn + offset; j->size = size;
            j->slot = (int)rd32(r, 284); j->autoplay = (rd32(r, 288) & 2) != 0; j->thread = thread;
            title_reached();               /* the first music is the title */
        } else if (!dest && waits && (kind == 0x205 || kind == 0x208) && rd32(r, 0) >= 1 && (rd32(r, 292) >> 16) < 16) {
            j = job_new(J_BANK, path);
            j->lsn = dat.lsn + offset; j->size = size; j->thread = thread;
            j->bank = (int)(rd32(r, 292) >> 16); j->is_header = kind == 0x208;
            uint32_t ee = rd32(r, 296), ee_size = rd32(r, 300);
            if (kind == 0x208 && ee && ee_size && ee_size <= size) { j->ee = ee; j->ee_size = ee_size; }
        }
        if (j) {
            if (getenv("EP_DUMP_EZMIDI"))
                ep_log("ezmidi", "   fno %x request %08x %08x %08x %08x %08x %08x %08x (background)", c->fno, rd32(r, 0),
                       rd32(r, 4), rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24));
            job_add(j);
            return;
        }
    }
    if (!found) {
        ep_log("ezmidi", "load \"%s\": no archive for it", path);
        snd_problem("load \"%s\": no archive for it", path);
    } else if (dest) {
        /* into EE memory */
        uint32_t n = dest_size && dest_size < size ? dest_size : size;
        uint8_t *buf = (uint8_t *)malloc(n ? n : 1);
        if (n && (mod_read(path, rd32(r, 0x0c), n, buf) ||
                  iso_read(dat.lsn + offset, rd32(r, 0x0c), n, buf))) {  /* +0x0c: byte position (chunked loads) */
            jukebox_title_file(path, rd32(r, 0x0c), buf, n);
            for (uint32_t k = 0; k < n; k++) st8(dest + k, buf[k]);
            prompt_sheet_loaded(path, rd32(r, 0x0c), buf, n, dat.lsn + offset, prompt_style());
            hd_picture_loaded(path, rd32(r, 0x0c), buf, n);
            movie_file(path, rd32(r, 0x0c), buf, n);
            if (texmap_on()) texmap_file(path, rd32(r, 0x0c), buf, n);
        } else if (n)
            ep_log("ezmidi", "load \"%s\": read failed", path);
        free(buf);
        ep_log("ezmidi", "load \"%s\" (%u bytes at %x) -> EE %08x", path, n, offset, dest);
        { void dlog_file(const char *); dlog_file(path); }   /* a scene's script: the dialogue log's divider */
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   request %08x %08x %08x %08x %08x %08x %08x", rd32(r, 0), rd32(r, 4), rd32(r, 8), rd32(r, 12),
                   rd32(r, 16), rd32(r, 20), rd32(r, 24));
    } else if (c->fno == 0x201 && strlen(path) > 4 && !strcmp(path + strlen(path) - 4, ".ags")) {
        /* a voice clip on stream slot +284: +0x0c byte position in the .ags
         * archive, +0x14 size (mono PS2 ADPCM). 44.1 kHz by ear (22.05 and 32
         * sounded too deep; EP_VOICE_RATE to override). +288 is the mode:
         * bit 1 set (3: music, 6: most voices) plays as soon as it is loaded;
         * clear (0: movie sound, 4: the enemy's 3D attack voices) loads and
         * waits for 0x208. The game asks 0x209 before that 0x208, so a clip
         * that played and ended early would leave it waiting forever. */
        void audio_voice_play(int slot, uint32_t lsn, uint32_t pos, uint32_t size, uint32_t rate, int vol, int autoplay);
        static int rate = -1;
        if (rate < 0) rate = getenv("EP_VOICE_RATE") ? atoi(getenv("EP_VOICE_RATE")) : 44100;
        uint32_t slot = rd32(r, 284);
        audio_voice_play((int)slot, dat.lsn + offset, rd32(r, 0x0c), size, (uint32_t)rate, 127, (rd32(r, 288) & 2) != 0);
        ep_log("ezmidi", "voice \"%s\" clip at +%x (%u bytes) on slot %u", path, rd32(r, 0x0c), size, slot);
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   fno %x request %08x %08x %08x %08x %08x %08x %08x | +284 %08x %08x %08x %08x %08x", c->fno, rd32(r, 0),
                   rd32(r, 4), rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24), rd32(r, 284), rd32(r, 288),
                   rd32(r, 292), rd32(r, 296), rd32(r, 300));
    } else if (c->fno == 0x201) {
        /* a stream (music, movie sound) into slot +284 (see audio.c) */
        void audio_stream_start(int slot, uint32_t lsn, uint32_t size, int autoplay);
        int slot = (int)rd32(r, 284);
        if (slot == 7) ep_log("ezmidi", "the game plays on stream slot 7, the Jukebox's (jukebox.c JB_SLOT): they would share it");
        audio_stream_start(slot, dat.lsn + offset, size, (rd32(r, 288) & 2) != 0);
        movie_sound(path, slot);
        title_reached();               /* the first music is the title */
        ep_log("ezmidi", "BGM \"%s\" -> stream slot %d (sector %u, %u bytes)", path, slot, dat.lsn + offset, size);
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   fno %x request %08x %08x %08x %08x %08x %08x %08x | +284 %08x %08x %08x %08x %08x %08x", c->fno,
                   rd32(r, 0), rd32(r, 4), rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24), rd32(r, 284),
                   rd32(r, 288), rd32(r, 292), rd32(r, 296), rd32(r, 300), rd32(r, 304));
    } else if ((kind == 0x205 || kind == 0x208) && rd32(r, 0) >= 1) {
        /* sound effect bank: .bd samples (0x205) / .th table + HD header (0x208); the bank
         * number is the top half of +292 (0 mainse, 1 400majin at start; 3 the 3D attack's
         * effect bank, e.g. mg08to10, loaded per attack). Until 2026-12-11 it was taken from
         * the request number, which only matched for the two banks loaded at start: the
         * attack banks went nowhere and their sounds (the hit of a spell) were silent. */
        void audio_se_bank_file(int index, int is_header, uint32_t lsn, uint32_t size);
        int bank = (int)(rd32(r, 292) >> 16);
        if (bank >= 16) snd_problem("SE bank file \"%s\" for bank %d: out of range", path, bank);
        audio_se_bank_file(bank, kind == 0x208, dat.lsn + offset, size);
        /* +296 EE address, +300 size: the start of a .th (the 1 KB SE table after
         * the 0x30-byte header) also goes to the EE (0x602028), which builds its
         * SE number -> (bank, id) map from it in the completion callback */
        uint32_t ee = rd32(r, 296), ee_size = rd32(r, 300);
        if (kind == 0x208 && ee && ee_size && ee_size <= size) {
            uint8_t *buf = (uint8_t *)malloc(ee_size + 0x30);
            if (iso_read(dat.lsn + offset, 0, ee_size + 0x30, buf))
                for (uint32_t k = 0; k < ee_size; k++) st8(ee + k, buf[0x30 + k]);
            free(buf);
        }
        ep_log("ezmidi", "SE bank %d %s \"%s\"", bank, kind == 0x208 ? "header" : "samples", path);
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   fno %x request %08x %08x %08x %08x %08x %08x %08x | +284 %08x %08x %08x %08x %08x %08x", c->fno,
                   rd32(r, 0), rd32(r, 4), rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24), rd32(r, 284),
                   rd32(r, 288), rd32(r, 292), rd32(r, 296), rd32(r, 300), rd32(r, 304));
    } else {
        /* stays on the IOP: sound banks and sequences for the SPU2 */
        ep_log("ezmidi", "load \"%s\" (%u bytes at %x, kind %x) -> IOP (kept for sound)", path, size, offset, kind);
        snd_problem("data for the sound driver not used: \"%s\" (kind %x)", path, kind);
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "   fno %x request %08x %08x %08x %08x %08x %08x %08x | +284 %08x", c->fno, rd32(r, 0), rd32(r, 4),
                   rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24), rd32(r, 284));
    }
    if (thread) kernel_wakeup_thread((int)thread);
}

static void srv_ezmidi_cmd(SifRpcCall *c);

/* EZMIDI answers every command with the same status block (the RPC returns
 * its address): word 0 the 0x205 result, word 1 the 0x206 result, word 2
 * flags (bit 0: the 0x209 result) */
static uint32_t g_reply[16];

static void reply(SifRpcCall *c) {
    if (c->out && c->out_size) {
        memset(c->out, 0, c->out_size);
        memcpy(c->out, g_reply, c->out_size < sizeof g_reply ? c->out_size : sizeof g_reply);
    }
}

void srv_ezmidi(SifRpcCall *c) {
    srv_ezmidi_cmd(c);
    reply(c);
}

static void srv_ezmidi_cmd(SifRpcCall *c) {
    if (c->fno == 0x600) {
        /* play a clip from EE memory (found 2026-12-11: the characters' battle voice lines,
         * the kvN/ .ags files, which the game loads into EE memory at battle start):
         * +4 EE address, +8 size (mono PS2 ADPCM), +12 sample rate (22050), +16 volume
         * left / right in 16-bit halves (0x100 = full); +0 not known (0x00140014, 0x000a000a,
         * 0x0080000a seen) */
        void audio_clip_play_mem(const uint8_t *raw, uint32_t size, uint32_t rate, float vl, float vr);
        uint32_t ee = rd32(c->in, 4) & 0x1FFFFFF, size = rd32(c->in, 8), rate = rd32(c->in, 12), v = rd32(c->in, 16);
        if (size && size <= (8u << 20) && ee + size <= (32u << 20) && rate >= 4000 && rate <= 96000) {
            float vl = (float)(v & 0xFFFF) / 256.0f, vr = (float)(v >> 16) / 256.0f;
            audio_clip_play_mem(g_ram + ee, size, rate, vl > 1 ? 1 : vl, vr > 1 ? 1 : vr);
        }
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "600: clip at EE %08x, %u bytes, %u Hz, volume %08x, +0 %08x; first bytes %08x %08x %08x %08x",
                   ee, size, rate, v, rd32(c->in, 0), ee + 16 <= (32u << 20) ? *(uint32_t *)(g_ram + ee) : 0,
                   ee + 16 <= (32u << 20) ? *(uint32_t *)(g_ram + ee + 4) : 0,
                   ee + 16 <= (32u << 20) ? *(uint32_t *)(g_ram + ee + 16) : 0,
                   ee + 16 <= (32u << 20) ? *(uint32_t *)(g_ram + ee + 20) : 0);
        return;
    }
    if (c->fno == 0x205) {
        /* is the stream in slot (+284) still playing? EZMIDI polls event flag
         * bit 0x01000000 << slot, which its stream thread sets when a stream
         * starts and clears when it ends: 1 while playing, 0 when done */
        int audio_stream_done(int slot);
        int32_t done = slot_pending((int)rd32(c->in, 284)) || !audio_stream_done((int)rd32(c->in, 284));
        if (getenv("EP_DUMP_205")) {
            static uint8_t last[308];
            if (memcmp(last, c->in, 308)) {
                memcpy(last, c->in, 308);
                char line[1400]; int n = 0;
                for (uint32_t k = 0; k < 308 && n < 1300; k += 4)
                    if (rd32(c->in, k)) n += snprintf(line + n, sizeof line - (size_t)n, "+%u=%08x ", k, rd32(c->in, k));
                ep_log("ezmidi", "205 -> %d: %s", done, line);
                Cpu *kc = kernel_current_cpu();
                if (kc) ep_log_stack(kc);
            }
        }
        g_reply[0] = (uint32_t)done;
        return;
    }
    if (c->fno == 0x202) {
        /* stop the stream or voice in slot +284 (the rest of the buffer is the
         * previous request's: not a file load) */
        void audio_stream_stop(int slot);
        int slot = (int)rd32(c->in, 284);
        slot_cancel(slot);
        audio_stream_stop(slot);
        if (getenv("EP_DUMP_EZMIDI")) ep_log("ezmidi", "stop slot %d", slot);
        return;
    }
    if (c->fno == 0x208) {
        /* play (1) or pause (0) the stream in slot (word 0) */
        void audio_stream_play(int slot, int play);
        audio_stream_play((int)rd32(c->in, 0), rd32(c->in, 4) != 0);
        return;
    }
    if (c->fno == 0x207) {
        /* hold (word 1 == 1) or resume the stream in slot (word 0; -1: every
         * slot). EZMIDI keeps it as a request bit its stream thread acts on:
         * stop feeding the voice and mark the slot held, or restart it. The
         * enemy's 3D attack holds the field music this way. */
        void audio_stream_hold(int slot, int hold);
        audio_stream_hold((int)rd32(c->in, 0), rd32(c->in, 4) == 1);
        if (getenv("EP_DUMP_EZMIDI")) ep_log("ezmidi", "207: slot %d %s", (int)rd32(c->in, 0), rd32(c->in, 4) == 1 ? "held" : "resumed");
        return;
    }
    if (c->fno == 0x209) {
        /* has the stream in slot (word 0) buffered enough to start? (EZMIDI:
         * bit 0 of the slot's event flag, set once the prefill is done.) Our
         * streams read the disc on demand: ready as soon as one is there; a
         * stream loaded without autoplay is held paused until 0x208 */
        int audio_stream_done(int slot);
        int ready = !slot_pending((int)rd32(c->in, 0)) && !audio_stream_done((int)rd32(c->in, 0));
        if (getenv("EP_DUMP_EZMIDI")) {
            static int last = -1;
            int key = (int)rd32(c->in, 0) * 2 + ready;
            if (key != last) ep_log("ezmidi", "209 slot %d -> %d", (int)rd32(c->in, 0), ready);
            last = key;
        }
        g_reply[2] = (g_reply[2] & ~1u) | (uint32_t)ready;
        return;
    }
    if (c->fno == 2) {
        /* stream volume: {0, slot, volume 0..255, fade frames}. The driver has more
         * sub-commands by word 0 (docs/EZMIDI.md): 1, 2, 3 are not modelled */
        if (rd32(c->in, 0) != 0) {
            snd_problem("command 2 sub-command %u (not modelled)", rd32(c->in, 0));
            return;
        }
        void audio_stream_volume(int slot, int volume, int frames);
        int slot = (int)rd32(c->in, 4), vol = (int)rd32(c->in, 8), frames = (int)rd32(c->in, 12);
        if (getenv("EP_DUMP_EZMIDI")) ep_log("ezmidi", "volume: slot %d -> %d over %d frames", slot, vol, frames);
        if (vol <= 1 && frames == 0) slot_cancel(slot);        /* a stop */
        audio_stream_volume(slot, vol, frames);
        return;
    }
    switch (c->fno >> 8) {
    case 1:     /* file loads */
    case 2:
        if ((c->fno & 0xFF) == 1 || (c->fno & 0xFF) == 2) { file_request(c); return; }
        break;
    default:
        break;
    }
    if (c->fno == 0x401) {
        /* per-frame command list the EE SIF-DMAed to IOP 0 / 0x1400 (half in
         * w0), as EZMIDI's msin thread reads it: up to 127 entries of 10 words,
         * ended by command 0; afterwards the driver clears word 0.
         *   {1, handle, bank, id, velocity, pan, volume, ...}  SE on (modsein
         *      message 0xA0|bank, id, note 60, velocity); the handle is the game's
         *      number for the sound (one more each time)
         *   {2, handle, ...} note off, {3, handle, ..., pan +20, volume +24} controls,
         *   {4, ...} all off. Each entry repeats the start's fields. */
        void audio_se_play(int handle, int bank, int prog, int vel);
        void audio_se_control(int handle, int vol, int pan);
        void audio_se_stop(int handle);
        uint32_t *blk = (uint32_t *)(g_iop_ram + (rd32(c->in, 0) & 1) * 0x1400);
        int dump = getenv("EP_DUMP_SEBLK") != NULL;
        for (int e = 0; e < 127; e++) {
            const uint32_t *en = blk + e * 10;
            if (en[0] == 0) break;
            if (dump)
                ep_log("ezmidi", "se cmd %x: %x %x %x %x %x %x %x %x %x", en[0], en[1], en[2], en[3], en[4], en[5],
                       en[6], en[7], en[8], en[9]);
            if (en[0] == 1) audio_se_play((int)en[1], (int)en[2], (int)(en[3] & 0x7F), (int)(en[4] & 0x7F));
            else if (en[0] == 2) audio_se_stop((int)en[1]);
            else if (en[0] == 3) {
                audio_se_control((int)en[1], (int)(en[6] & 0x7F), (int)(en[5] & 0x7F));
                if ((en[6] & 0xFF) != 0x7F) snd_gap(SND_GAP_SE_LEVEL);   /* without the per-sound factor */
            } else if (en[0] == 4) audio_se_stop(-1);
            else snd_problem("SE list entry type %u (the driver knows 1-4)", en[0]);
        }
        blk[0] = 0;
        return;
    }
    if (c->fno == 0x001) {
        /* the mixer: +0 synth port 0 (not used by the game's sounds: SE banks are set on
         * port 1), +4 ports 1-3 (SEs), +8 / +12 the two stream slot kinds, +16 stereo */
        void audio_mix(uint32_t se, uint32_t kind0, uint32_t kind1);
        audio_mix(rd32(c->in, 4), rd32(c->in, 8), rd32(c->in, 12));
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "mixer: %x %x %x %x stereo %u", rd32(c->in, 0), rd32(c->in, 4), rd32(c->in, 8), rd32(c->in, 12), rd32(c->in, 16));
        return;
    }
    if (c->fno == 0x003) {
        /* reverb ("ChgEffParam"): +0 core, +4 mode (0 = off), +8/+10 depth L/R, +12, +16.
         * Not modelled: so far the game only turns it off. Anything else is a sound
         * problem, with the values, so a run that turns it on shows up. */
        uint32_t mode = rd32(c->in, 4);
        if (mode) snd_problem("reverb turned on (not modelled): core %u mode %u depth %08x %08x %08x",
                              rd32(c->in, 0), mode, rd32(c->in, 8), rd32(c->in, 12), rd32(c->in, 16));
    }
    if (c->fno == 0x203) {
        /* allocate a stream slot: +0 slot, +4 stereo, +8 rate, +20 kind (which mixer volume) */
        void audio_slot_kind(int slot, int kind);
        audio_slot_kind((int)rd32(c->in, 0), (int)rd32(c->in, 20));
        if (getenv("EP_DUMP_EZMIDI"))
            ep_log("ezmidi", "slot %u: %s, %u Hz, kind %u", rd32(c->in, 0), rd32(c->in, 4) ? "stereo" : "mono", rd32(c->in, 8), rd32(c->in, 20));
        return;
    }
    if (getenv("EP_DUMP_EZMIDI")) {
        const uint8_t *r = c->in;
        ep_log("ezmidi", "cmd %x in %u: %08x %08x %08x %08x %08x %08x %08x %08x", c->fno, c->in_size, rd32(r, 0), rd32(r, 4),
               rd32(r, 8), rd32(r, 12), rd32(r, 16), rd32(r, 20), rd32(r, 24), rd32(r, 28));
    }
    /* the driver's commands the port does not carry out (docs/EZMIDI.md, from EZMIDI.IRX):
     * 0 no effect on the sound; 1 a known gap (counted); 2 a problem (sound missing or wrong) */
    static const struct { uint32_t fno; int cls; const char *what; } k_cmd[] = {
        {0x000, 0, "bind the EE RPC server"},
        {0x003, 1, "reverb (effect) settings"},
        {0x004, 2, "MIDI sequence (modmidi)"},
        {0x005, 2, "MIDI sequence (modmidi)"},
        {0x006, 0, "disc spin speed"},
        {0x204, 0, "free a stream slot"},
        {0x206, 2, "read a stream slot's volume (answered 0)"},
        {0x300, 0, "start the driver"},
        {0x301, 0, "driver version"},
        {0x302, 2, "MIDI control (modmidi)"},
        {0x303, 2, "MIDI / synth reset (modmidi, modhsyn)"},
        {0x304, 2, "MIDI state query (answered 0)"},
        {0x402, 0, "synth state flag (modhsyn), after SE bank loads"},
        {0x500, 2, "SE sequence start (modsesq)"},
        {0x501, 2, "SE sequence stop"},
        {0x502, 2, "SE sequences: stop all"},
        {0x503, 2, "SE voices: save"},
        {0x504, 2, "SE voices: restore"},
        {0x505, 2, "SE sequence change"},
        {0x601, 0, "nothing (the driver ignores it)"},
        {0x602, 0, "battle voice lines: start"},
        {0x603, 0, "battle voice lines: end"},
    };
    int cls = 2;
    const char *what = "not a command of the driver";
    for (size_t k = 0; k < sizeof k_cmd / sizeof k_cmd[0]; k++)
        if (k_cmd[k].fno == c->fno) { cls = k_cmd[k].cls; what = k_cmd[k].what; break; }
    if (cls == 1) snd_gap(SND_GAP_REVERB);
    if (cls == 2) snd_problem("command %x: %s (not modelled)", c->fno, what);
    static uint32_t seen[64]; static int nseen;
    for (int k = 0; k < nseen; k++) if (seen[k] == c->fno) return;
    if (nseen < 64) seen[nseen++] = c->fno;
    ep_log("ezmidi", "command %x not modelled (answering zeros): %s", c->fno, what);
}
