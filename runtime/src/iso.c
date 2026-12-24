/* The game disc: ISO 9660 lookups and sector reads, from the user's image or
 * from the files extracted out of it (tools/extract_iso.py, the data folder
 * next to the program), so the image is only needed to build.
 *
 * The image's path: [General] iso in game.ini (or EP_ISO), the old
 * ep.ini, or the first .iso in a place_game_iso_here folder. The data folder:
 * [General] data (empty: "data" next to the program); used when it holds a
 * disc_index.txt.
 *
 * Reads are positional (ReadFile with an offset), so any thread may read at
 * any time without a shared file position. A read slower than 4 ms is
 * logged (they can make the game late for a frame).
 *
 * EP_DISC_DELAY=<ms> (tests): a read of the sound archive (/DATA/SOUND.DAT: music,
 * voices) waits that long first, as on a drive that is briefly busy (owner, 2026-12-15:
 * 20-230 ms reads made the sound and the picture snag); EP_DISC_DELAY=<ms>,all: any read.
 * Only reads of 4 KB or more wait (the music, voice clips, sound banks: as in the owner's
 * log; a song's start also checks each 32 KB piece with a 16-byte read, and those stayed
 * fast), and only the first read of each 32 KB piece: later ones would come from Windows'
 * file cache, which a busy drive does not slow down.
 */
#include <ctype.h>
#include <stdlib.h>
#include <windows.h>
#include "runtime.h"
#include "iso.h"
#include "perf_hud.h"

static HANDLE g_img = INVALID_HANDLE_VALUE;     /* image mode */
static uint32_t g_root_lsn, g_root_size;

/* data mode: the disc's files and directories, sorted by first sector */
typedef struct DiscEntry {
    uint32_t lsn, size;
    int is_dir;
    char *path;                 /* disc path, "/DATA/SOUND.DAT" */
    char *host;                 /* the extracted file */
    HANDLE volatile h;          /* opened on first read */
} DiscEntry;
static DiscEntry *g_ent;
static int g_nent, g_data;

static int read_ini_path(const char *ini, char *out, size_t n) {
    FILE *f = fopen(ini, "r");
    if (!f) return 0;
    char line[1024];
    int ok = 0;
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "iso", 3) != 0) continue;
        p += 3;
        while (*p == ' ' || *p == '\t' || *p == '=') p++;
        size_t len = strlen(p);
        while (len && (p[len - 1] == '\n' || p[len - 1] == '\r' || p[len - 1] == ' ')) p[--len] = 0;
        if (len && len < n) { memcpy(out, p, len + 1); ok = 1; }
    }
    fclose(f);
    return ok;
}

/* ---- reading ----------------------------------------------------------------- */
static double real_ms(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

static int read_at(HANDLE h, uint64_t off, uint32_t size, void *dst) {
    OVERLAPPED ov = {0};
    ov.Offset = (DWORD)off;
    ov.OffsetHigh = (DWORD)(off >> 32);
    DWORD got = 0;
    if (!ReadFile(h, dst, size, &got, &ov)) return 0;
    if (got < size) memset((uint8_t *)dst + got, 0, size - got);
    return 1;
}

static HANDLE entry_handle(DiscEntry *e) {
    if (e->h) return e->h;
    HANDLE h = CreateFileA(e->host, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { ep_log("iso", "cannot open %s", e->host); return h; }
    HANDLE prev = InterlockedCompareExchangePointer((PVOID volatile *)&e->h, h, NULL);
    if (prev) { CloseHandle(h); return prev; }
    return h;
}

/* ---- fixes to the game's own data ----------------------------------------------
 * Faults in the original files, mended as they are read (each byte checked first, so
 * another version of the disc is left alone; docs/PORT_FEATURES.md, "Fixes").
 *
 * The dialog font (DATA/SYSTEM.DAT at 0xf4000: 4-bit, 256x256, two fonts in the two bit
 * pairs of each texel, 24x24 cells): the caron of Z-caron starts one row up, in the last
 * row of z's cell (row 119, x 124 and 128), and three stray dots sit in the last row of
 * ~'s (x 171, 175, 176). The game draws that row with bilinear filtering, so a faint mark
 * showed under every z and ~ (owner, 2026-12-11; PCSX2 too). The cells below never read
 * row 119 (their top row samples row 120), so clearing it changes nothing else. */
typedef struct DataFix {
    const char *path;
    uint32_t off;
    uint8_t from, to;
} DataFix;
static const DataFix k_fixes[] = {
    {"/DATA/SYSTEM.DAT", 0xf7bbe, 0x02, 0x00}, {"/DATA/SYSTEM.DAT", 0xf7bc0, 0x02, 0x00},   /* z */
    {"/DATA/SYSTEM.DAT", 0xf7bd5, 0x10, 0x00}, {"/DATA/SYSTEM.DAT", 0xf7bd7, 0x10, 0x00},   /* ~ */
    {"/DATA/SYSTEM.DAT", 0xf7bd8, 0x01, 0x00},
};
#define N_FIXES (sizeof k_fixes / sizeof k_fixes[0])
static uint64_t g_fix_at[N_FIXES];      /* disc offsets; 0: not found */
static uint64_t g_fix_lo = ~0ull, g_fix_hi;

static void fixes_apply(uint64_t off, uint32_t size, uint8_t *dst) {
    if (off >= g_fix_hi || off + size <= g_fix_lo) return;
    for (size_t k = 0; k < N_FIXES; k++) {
        uint64_t a = g_fix_at[k];
        if (!a || a < off || a >= off + size) continue;
        uint8_t *b = &dst[a - off];
        if (*b == k_fixes[k].from) *b = k_fixes[k].to;
    }
}

/* EP_DISC_DELAY: the test delay for a read of [off, off + size), in ms (0: none) */
static int test_delay(uint64_t off, uint32_t size) {
    static int ms = -1, all, finding;
    static uint64_t lo, hi;
    if (ms < 0) {
        /* set up once the disc can be searched (the first reads are its own set-up);
         * iso_find reads the disc too: no delay while it does */
        if (finding) return 0;
        const char *e = getenv("EP_DISC_DELAY");
        int v = e ? atoi(e) : 0;
        all = e && strstr(e, ",all") != NULL;
        if (v > 0 && !all) {
            IsoFile f;
            finding = 1;
            int found = iso_ready() && iso_find("/DATA/SOUND.DAT", &f);
            finding = 0;
            if (!found) return 0;
            lo = (uint64_t)f.lsn * ISO_SECTOR;
            hi = lo + f.size;
        }
        if (v > 0) ep_log("iso", "EP_DISC_DELAY: %d ms before every read of %s", v, all ? "the disc" : "the sound archive");
        ms = v;
    }
    if (!ms) return 0;
    if (size < 4096 || (!all && !(off < hi && off + size > lo))) return 0;
    /* pieces read before: the file cache (one bit per 32 KB of the disc) */
    static volatile LONG seen[(8ull << 30) / 32768 / 32];      /* 8 GB of disc */
    int fresh = 0;
    for (uint64_t b = off / 32768; b <= (off + size - 1) / 32768 && b < sizeof seen * 8; b++) {
        LONG bit = (LONG)(1u << (b & 31));
        if (!(InterlockedOr(&seen[b >> 5], bit) & bit)) fresh = 1;
    }
    return fresh ? ms : 0;
}

/* bytes [off, off + size) of the disc */
static int disc_read_raw(uint64_t off, uint32_t size, void *dst) {
    double t0 = real_ms();
    ULONG64 c0 = 0, c1 = 0;
    QueryThreadCycleTime(GetCurrentThread(), &c0);
    int ok = 0;
    int delay = test_delay(off, size);
    if (delay) Sleep((DWORD)delay);
    if (!g_data) {
        ok = g_img != INVALID_HANDLE_VALUE && read_at(g_img, off, size, dst);
    } else {
        /* the files overlapping the range; gaps between files read as zeros */
        uint8_t *out = (uint8_t *)dst;
        memset(out, 0, size);
        int lo = 0, hi = g_nent;
        while (lo < hi) {               /* the first entry starting after off */
            int mid = (lo + hi) / 2;
            if ((uint64_t)g_ent[mid].lsn * ISO_SECTOR <= off) lo = mid + 1; else hi = mid;
        }
        ok = 1;
        for (int k = lo > 0 ? lo - 1 : 0; k < g_nent; k++) {
            DiscEntry *e = &g_ent[k];
            uint64_t fs = (uint64_t)e->lsn * ISO_SECTOR, fe = fs + e->size;
            if (fs >= off + size) break;
            if (e->is_dir || fe <= off) continue;
            uint64_t a = off > fs ? off : fs, b = off + size < fe ? off + size : fe;
            HANDLE h = entry_handle(e);
            if (h == INVALID_HANDLE_VALUE || !read_at(h, a - fs, (uint32_t)(b - a), out + (a - off))) ok = 0;
        }
    }
    double dt = real_ms() - t0;
    InterlockedIncrement64((volatile LONG64 *)&g_perf_disc_reads);       /* the performance overlay */
    InterlockedAdd64((volatile LONG64 *)&g_perf_disc_bytes, size);
    if (dt > 4.0) InterlockedIncrement64((volatile LONG64 *)&g_perf_disc_slow);
    if (dt > 4.0) {
        QueryThreadCycleTime(GetCurrentThread(), &c1);
        ep_log("iso", "slow disc read: %u bytes at sector %llu took %.1f ms (thread %lu, %.2f Mcycles on the CPU)", size,
               (unsigned long long)(off / ISO_SECTOR), dt, GetCurrentThreadId(), (double)(c1 - c0) / 1e6);
    }
    return ok;
}

static int disc_read(uint64_t off, uint32_t size, void *dst) {
    int ok = disc_read_raw(off, size, dst);
    if (ok) fixes_apply(off, size, (uint8_t *)dst);
    return ok;
}

int iso_read_sectors(uint32_t lsn, uint32_t count, void *dst) {
    return disc_read((uint64_t)lsn * ISO_SECTOR, count * ISO_SECTOR, dst);
}

int iso_read(uint32_t lsn, uint32_t offset, uint32_t size, void *dst) {
    return disc_read((uint64_t)lsn * ISO_SECTOR + offset, size, dst);
}

/* ---- finding the disc ------------------------------------------------------------- */
/* the first .iso in a "place_game_iso_here" folder next to the program or
 * up to three levels above it (build/Release/, dist/) */
static void find_iso_folder(char *out, size_t n) {
    char dir[MAX_PATH];
    DWORD len = GetModuleFileNameA(NULL, dir, sizeof dir);
    if (!len || len >= sizeof dir) return;
    for (int up = 0; up <= 3; up++) {
        char *slash = strrchr(dir, '\\');
        if (!slash) return;
        *slash = 0;
        char pat[MAX_PATH + 64];
        snprintf(pat, sizeof pat, "%s\\place_game_iso_here\\*.iso", dir);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            snprintf(out, n, "%s\\place_game_iso_here\\%s", dir, fd.cFileName);
            /* several images (e.g. the original and an undub): say which one is
             * used; [General] iso (EP_ISO) chooses */
            int more = 0;
            while (FindNextFileA(h, &fd)) {
                if (!more++) ep_log("iso", "several disc images in place_game_iso_here; using the first by name: %s", out);
                ep_log("iso", "  also there: %s (choose with [General] iso in game.ini)", fd.cFileName);
            }
            FindClose(h);
            return;
        }
    }
}

static int entry_cmp(const void *a, const void *b) {
    const DiscEntry *x = (const DiscEntry *)a, *y = (const DiscEntry *)b;
    return x->lsn < y->lsn ? -1 : x->lsn > y->lsn ? 1 : 0;
}

/* the data folder's index; 1 when the disc is read from there */
static int data_open(void) {
    char dir[MAX_PATH];
    const char *cfg = config_str("General", "data");
    if (cfg[0]) {
        snprintf(dir, sizeof dir, "%s", cfg);
    } else {
        DWORD n = GetModuleFileNameA(NULL, dir, sizeof dir);
        char *slash = n ? strrchr(dir, '\\') : NULL;
        if (slash) strcpy(slash, "\\data"); else strcpy(dir, "data");
    }
    char idx[MAX_PATH + 32];
    snprintf(idx, sizeof idx, "%s\\disc_index.txt", dir);
    FILE *f = fopen(idx, "r");
    if (!f) return 0;
    char line[1200];
    int cap = 0;
    while (fgets(line, sizeof line, f)) {
        char kind, path[1024];
        unsigned lsn, size;
        if (sscanf(line, "%c %u %u %1023[^\r\n]", &kind, &lsn, &size, path) != 4) continue;
        if (g_nent == cap) {
            cap = cap ? cap * 2 : 256;
            g_ent = (DiscEntry *)realloc(g_ent, (size_t)cap * sizeof *g_ent);
        }
        DiscEntry *e = &g_ent[g_nent++];
        e->lsn = lsn; e->size = size; e->is_dir = kind == 'D';
        e->path = _strdup(path);
        char host[MAX_PATH + 1024];
        snprintf(host, sizeof host, "%s%s", dir, path);
        for (char *c = host + strlen(dir); *c; c++) if (*c == '/') *c = '\\';
        e->host = _strdup(host);
        e->h = NULL;
    }
    fclose(f);
    if (!g_nent) return 0;
    qsort(g_ent, (size_t)g_nent, sizeof *g_ent, entry_cmp);
    ep_log("iso", "disc files from %s (%d entries; no image needed)", dir, g_nent);
    return 1;
}

static void disc_open(void) {
    if (data_open()) { g_data = 1; return; }
    char path[1024] = {0};
    const char *env = config_str("General", "iso");     /* or EP_ISO */
    if (env[0]) snprintf(path, sizeof path, "%s", env);
    if (!path[0]) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, exe, sizeof exe);
        if (n && n < sizeof exe) {
            char *slash = strrchr(exe, '\\');
            if (slash) { strcpy(slash + 1, "ep.ini"); read_ini_path(exe, path, sizeof path); }
        }
    }
    if (!path[0]) read_ini_path("ep.ini", path, sizeof path);
    /* a configured path that no longer exists: fall back to the search below */
    if (path[0] && GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
        ep_log("iso", "%s not found, looking in place_game_iso_here", path);
        path[0] = 0;
    }
    if (!path[0]) find_iso_folder(path, sizeof path);
    if (!path[0]) {
        ep_log("iso", "no game data: no data folder and no disc image (place_game_iso_here, or [General] iso)");
        return;
    }
    g_img = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_img == INVALID_HANDLE_VALUE) { ep_log("iso", "cannot open %s", path); return; }
    uint8_t pvd[ISO_SECTOR];
    {   /* a CHD image: the setup reads it (tools/chd.py) and extracts the data folder */
        char magic[8] = {0};
        DWORD got = 0;
        OVERLAPPED ov = {0};
        if (ReadFile(g_img, magic, 8, &got, &ov) && got == 8 && !memcmp(magic, "MComprHD", 8)) {
            ep_log("iso", "%s is a CHD image: the game itself reads .iso images or the data folder; "
                   "the setup extracts the data folder from a CHD (tools/extract_iso.py)", path);
            CloseHandle(g_img);
            g_img = INVALID_HANDLE_VALUE;
            return;
        }
    }
    if (!iso_read_sectors(16, 1, pvd) || memcmp(pvd + 1, "CD001", 5) != 0) {
        ep_log("iso", "%s is not an ISO 9660 image", path);
        CloseHandle(g_img);
        g_img = INVALID_HANDLE_VALUE;
        return;
    }
    memcpy(&g_root_lsn, pvd + 156 + 2, 4);
    memcpy(&g_root_size, pvd + 156 + 10, 4);
    ep_log("iso", "disc image %s", path);
}

int iso_ready(void) { return g_data || g_img != INVALID_HANDLE_VALUE; }

void iso_init(void) {
    disc_open();
    if (!iso_ready()) return;
    int n = 0;
    for (size_t k = 0; k < N_FIXES; k++) {
        IsoFile f;
        if (!iso_find(k_fixes[k].path, &f) || f.is_dir || k_fixes[k].off >= f.size) continue;
        uint64_t a = (uint64_t)f.lsn * ISO_SECTOR + k_fixes[k].off;
        uint8_t b;
        if (!disc_read_raw(a, 1, &b) || b != k_fixes[k].from) continue;    /* another version */
        g_fix_at[k] = a;
        if (a < g_fix_lo) g_fix_lo = a;
        if (a + 1 > g_fix_hi) g_fix_hi = a + 1;
        n++;
    }
    ep_log("iso", "%d of %d data fixes apply", n, (int)N_FIXES);
}

/* ---- lookups ---------------------------------------------------------------------- */
/* compare a path component with a directory record name, ignoring case and
 * the ";1" version suffix */
static int name_eq(const char *comp, size_t clen, const uint8_t *rec, uint8_t rlen) {
    size_t n = rlen;
    for (size_t k = 0; k < rlen; k++)
        if (rec[k] == ';') { n = k; break; }
    if (n && rec[n - 1] == '.') n--;
    if (n != clen) return 0;
    for (size_t k = 0; k < n; k++)
        if (toupper((unsigned char)comp[k]) != toupper(rec[k])) return 0;
    return 1;
}

static int find_in_dir(uint32_t lsn, uint32_t size, const char *comp, size_t clen, IsoFile *out) {
    uint32_t sectors = (size + ISO_SECTOR - 1) / ISO_SECTOR;
    uint8_t *buf = (uint8_t *)malloc((size_t)sectors * ISO_SECTOR);
    if (!buf || !iso_read_sectors(lsn, sectors, buf)) { free(buf); return 0; }
    int found = 0;
    for (uint32_t i = 0; i < size;) {
        uint8_t len = buf[i];
        if (len == 0) { i = (i / ISO_SECTOR + 1) * ISO_SECTOR; continue; }
        const uint8_t *r = buf + i;
        if (r[32] != 1 || (r[33] != 0 && r[33] != 1)) {
            if (name_eq(comp, clen, r + 33, r[32])) {
                memcpy(&out->lsn, r + 2, 4);
                memcpy(&out->size, r + 10, 4);
                out->is_dir = (r[25] & 2) != 0;
                found = 1;
                break;
            }
        }
        i += len;
    }
    free(buf);
    return found;
}

/* data mode: the normalised path ("/DATA/SOUND.DAT": upper case, no ";1",
 * no trailing dot) against the index */
static int data_find(const char *path, IsoFile *out) {
    char norm[1024];
    size_t n = 0;
    const char *p = path;
    for (;;) {
        while (*p == '\\' || *p == '/') p++;
        if (!*p || n >= sizeof norm - 2) break;
        norm[n++] = '/';
        while (*p && *p != '\\' && *p != '/' && *p != ';' && n < sizeof norm - 1) norm[n++] = (char)toupper((unsigned char)*p++);
        while (*p && *p != '\\' && *p != '/') p++;      /* ";1" */
        if (norm[n - 1] == '.') n--;
    }
    norm[n] = 0;
    if (!n) { out->lsn = 0; out->size = 0; out->is_dir = 1; return 1; }
    for (int k = 0; k < g_nent; k++)
        if (!_stricmp(g_ent[k].path, norm)) {
            out->lsn = g_ent[k].lsn; out->size = g_ent[k].size; out->is_dir = g_ent[k].is_dir;
            return 1;
        }
    return 0;
}

int iso_find(const char *path, IsoFile *out) {
    /* drop a device prefix ("cdrom0:") */
    const char *colon = strchr(path, ':');
    if (colon) path = colon + 1;
    if (g_data) return data_find(path, out);
    if (g_img == INVALID_HANDLE_VALUE) return 0;
    IsoFile cur = {g_root_lsn, g_root_size, 1};
    const char *p = path;
    for (;;) {
        while (*p == '\\' || *p == '/') p++;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != '\\' && *end != '/') end++;
        size_t clen = (size_t)(end - p);
        const char *semi = memchr(p, ';', clen);
        if (semi) clen = (size_t)(semi - p);
        if (!cur.is_dir || !find_in_dir(cur.lsn, cur.size, p, clen, &cur)) return 0;
        p = end;
    }
    *out = cur;
    return 1;
}
