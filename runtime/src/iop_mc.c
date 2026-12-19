/* mcserv (high level) for Sony's libmc, backed by host folders.
 *
 * Memory card port N is the folder <saves>\mcN (saves = EP_SAVES, or a
 * "saves" folder next to the program); each save is a subfolder, as on the
 * card. tools/mcd.py --extract copies saves out of a PCSX2 card image.
 *
 * Requests (libmc, XMCSERV numbering):
 *   name requests  {+0 port, +4 slot, +8 flags, +12 maxent, +16 table/curdir, +20 name[1024]}
 *   file requests  {+0 fd, +4 port, +8 slot, +12 size, +16 offset, +20 origin,
 *                   +24 EE buffer, +28 EE param, +32 data[16]}
 * The result goes to reply word 0 (libmc's sceMcSync returns it).
 *
 * PCSX2: a card folder is also a PCSX2 "folder" memory card (same layout: one
 * subfolder per save). The one thing PCSX2 needs besides the saves is the card's
 * formatted header, the file _pcsx2_superblock (block 0 of a formatted 8 MB
 * card, 0x2000 bytes, no ECC); it is written here when missing. Copy saves\mc0
 * into PCSX2's memcards folder as e.g. Mcd001.ps2 (a folder) and choose it as a
 * folder card; copying a PCSX2 folder card back works the same way. PCSX2's own
 * bookkeeping files (_pcsx2_index, _pcsx2_meta, _pcsx2_deleted_*) are hidden
 * from the game and removed with a deleted save.
 * EP_TRACE_MC=1 logs every call.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "runtime.h"
#include "sif.h"

enum {
    MC_GETINFO = 1, MC_OPEN = 2, MC_CLOSE = 3, MC_SEEK = 4, MC_READ = 5, MC_WRITE = 6, MC_FLUSH = 10,
    MC_CHDIR = 12, MC_GETDIR = 13, MC_SETINFO = 14, MC_DELETE = 15, MC_FORMAT = 16, MC_UNFORMAT = 17,
    MC_GETENTSPACE = 18, MC_RENAME = 20, MC_CHGPRIO = 21, MC_VERSION = 254,
};
enum { RES_OK = 0, RES_NOFORMAT = -2, RES_NOENTRY = -4, RES_DENIED = -5, RES_NOTEMPTY = -6, RES_UPLIMIT = -7 };
enum { O_RD = 1, O_WR = 2, O_CREATE = 0x200, O_MKDIR = 0x40 };

static char g_root[2][MAX_PATH];
static char g_cwd[2][1024] = {"/", "/"};
static struct { FILE *f; int port; } g_fd[32];
static int g_trace;

/* block 0 of a freshly formatted card ("Sony PS2 Memory Card Format 1.2.0.0", 512-byte
 * pages, 2 per cluster, 16 per block, 8192 clusters, data from cluster 41 to 8135, FAT
 * via indirect cluster 8, backup blocks 1023/1022, bad block list empty); the rest of
 * the block is 0xFF, as on a formatted card */
static const uint8_t k_superblock_head[] = {
    0x53, 0x6f, 0x6e, 0x79, 0x20, 0x50, 0x53, 0x32, 0x20, 0x4d, 0x65, 0x6d, 0x6f, 0x72, 0x79, 0x20,
    0x43, 0x61, 0x72, 0x64, 0x20, 0x46, 0x6f, 0x72, 0x6d, 0x61, 0x74, 0x20, 0x31, 0x2e, 0x32, 0x2e,
    0x30, 0x2e, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x02, 0x00, 0x10, 0x00, 0x00, 0xff,
    0x00, 0x20, 0x00, 0x00, 0x29, 0x00, 0x00, 0x00, 0xc7, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xff, 0x03, 0x00, 0x00, 0xfe, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0x02, 0x2b, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00,
    0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x41, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
};

static void write_superblock(const char *dir) {
    char path[MAX_PATH + 32];
    snprintf(path, sizeof path, "%s\\_pcsx2_superblock", dir);
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
    static uint8_t block[0x2000];
    memset(block, 0xFF, sizeof block);
    memcpy(block, k_superblock_head, sizeof k_superblock_head);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(block, 1, sizeof block, f);
    fclose(f);
    ep_log("mc", "%s: PCSX2 folder card header written", path);
}

static int pcsx2_file(const char *name) { return !strncmp(name, "_pcsx2_", 7); }

/* ---- save backups ([General] save_backups) ------------------------------------------
 * At start, before the game reads a card: <saves>\backups\<date time>\mc0, mc1, a copy
 * of the cards when they changed since the newest copy (a hash of every file's
 * name and contents, kept in the copy's hash.txt). The oldest copies beyond the
 * setting are deleted. Not in scripted test runs (they work on copies anyway). */
static uint64_t tree_hash(const char *dir, uint64_t h, int *files) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return h;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
        for (const char *c = fd.cFileName; *c; c++) h = (h ^ (uint8_t)*c) * 0x100000001B3ull;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { h = tree_hash(path, h * 31, files); continue; }
        FILE *in = fopen(path, "rb");
        if (!in) continue;
        static uint8_t buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, in)) > 0)
            for (size_t k = 0; k < n; k++) h = (h ^ buf[k]) * 0x100000001B3ull;
        fclose(in);
        (*files)++;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return h;
}
static int copy_tree(const char *src, const char *dst) {
    CreateDirectoryA(dst, NULL);
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", src);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f == INVALID_HANDLE_VALUE) return 1;
    int ok = 1;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char a[MAX_PATH], b[MAX_PATH];
        snprintf(a, sizeof a, "%s\\%s", src, fd.cFileName);
        snprintf(b, sizeof b, "%s\\%s", dst, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ok &= copy_tree(a, b);
        else ok &= CopyFileA(a, b, FALSE) != 0;
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    return ok;
}
static void delete_tree(const char *dir) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    if (f != INVALID_HANDLE_VALUE) {
        do {
            if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
            char p[MAX_PATH];
            snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_tree(p);
            else { SetFileAttributesA(p, FILE_ATTRIBUTE_NORMAL); DeleteFileA(p); }
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
    RemoveDirectoryA(dir);
}
/* the backups folder's copies (names "YYYY-MM-DD HH-MM-SS"), oldest first */
static int list_backups(const char *dir, char names[][32], int max) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE f = FindFirstFileA(pat, &fd);
    int n = 0;
    if (f == INVALID_HANDLE_VALUE) return 0;
    do {
        const char *c = fd.cFileName;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || strlen(c) != 19 || c[4] != '-' || c[10] != ' ') continue;
        if (n < max) snprintf(names[n++], 32, "%s", c);
    } while (FindNextFileA(f, &fd));
    FindClose(f);
    qsort(names, (size_t)n, 32, (int (*)(const void *, const void *))strcmp);
    return n;
}
static void backup_cards(const char *base) {
    int keep = (int)config_num("General", "save_backups", 0, 1000);
    if (keep <= 0 || (getenv("EP_PAD_SCRIPT") && !getenv("EP_TEST_BACKUPS"))) return;
    double t0 = GetTickCount64() / 1000.0;
    int files = 0;
    uint64_t h = 0xCBF29CE484222325ull;
    for (int p = 0; p < 2; p++) h = tree_hash(g_root[p], h * 31 + (uint64_t)p, &files);
    if (files <= 1) return;                     /* only the superblock: nothing saved yet */
    char dir[MAX_PATH];
    snprintf(dir, sizeof dir, "%s\\backups", base);
    CreateDirectoryA(dir, NULL);
    static char names[256][32];
    int n = list_backups(dir, names, 256);
    if (n > 0) {
        char hp[MAX_PATH], line[32] = "";
        snprintf(hp, sizeof hp, "%s\\%s\\hash.txt", dir, names[n - 1]);
        FILE *f = fopen(hp, "r");
        if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
        if (strtoull(line, NULL, 16) == h) { ep_log("mc", "save backup: unchanged since %s", names[n - 1]); return; }
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    char name[32], dst[MAX_PATH];
    snprintf(name, sizeof name, "%04d-%02d-%02d %02d-%02d-%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
             st.wSecond);
    snprintf(dst, sizeof dst, "%s\\%s", dir, name);
    int ok = CreateDirectoryA(dst, NULL) != 0;
    for (int p = 0; ok && p < 2; p++) {
        char to[MAX_PATH];
        snprintf(to, sizeof to, "%s\\mc%d", dst, p);
        ok &= copy_tree(g_root[p], to);
    }
    if (ok) {
        char hp[MAX_PATH];
        snprintf(hp, sizeof hp, "%s\\hash.txt", dst);
        FILE *f = fopen(hp, "w");
        if (f) { fprintf(f, "%016llx\n", (unsigned long long)h); fclose(f); }
        snprintf(names[n < 256 ? n : 255], 32, "%s", name);
        if (n < 256) n++;
    } else {
        delete_tree(dst);                       /* never keep a partial copy */
    }
    int removed = 0;
    for (int k = 0; k + keep < n; k++) {
        char old[MAX_PATH];
        snprintf(old, sizeof old, "%s\\%s", dir, names[k]);
        delete_tree(old);
        removed++;
    }
    ep_log("mc", "save backup: %s%s (%d files, %.2f s)%s", ok ? "copied to backups\\" : "FAILED for ", name, files,
           GetTickCount64() / 1000.0 - t0, removed ? ", oldest copies removed" : "");
}

static char g_base[MAX_PATH];

static void init_roots(void) {
    static int done;
    if (done) return;
    done = 1;
    g_trace = getenv("EP_TRACE_MC") ? atoi(getenv("EP_TRACE_MC")) : 0;
    char base[MAX_PATH];
    const char *env = config_str("General", "saves");  /* or EP_SAVES */
    if (env[0]) {
        snprintf(base, sizeof base, "%s", env);
    } else {
        DWORD n = GetModuleFileNameA(NULL, base, sizeof base);
        char *slash = n ? strrchr(base, '\\') : NULL;
        if (slash) strcpy(slash, "\\saves"); else strcpy(base, "saves");
    }
    CreateDirectoryA(base, NULL);
    snprintf(g_base, sizeof g_base, "%s", base);
    for (int p = 0; p < 2; p++) {
        snprintf(g_root[p], sizeof g_root[p], "%s\\mc%d", base, p);
        CreateDirectoryA(g_root[p], NULL);
    }
    write_superblock(g_root[0]);
    ep_log("mc", "memory cards in %s\\mc0, mc1", base);
    backup_cards(base);
}

/* card path (absolute, or relative to the current directory) -> host path */
static void host_path(int port, const char *name, char *out, size_t n) {
    char full[2048];
    if (name[0] == '/') snprintf(full, sizeof full, "%s", name);
    else snprintf(full, sizeof full, "%s%s%s", g_cwd[port], g_cwd[port][strlen(g_cwd[port]) - 1] == '/' ? "" : "/", name);
    /* resolve . and .. */
    char parts[32][64];
    int np = 0;
    for (char *tok = strtok(full, "/"); tok; tok = strtok(NULL, "/")) {
        if (!strcmp(tok, ".")) continue;
        if (!strcmp(tok, "..")) { if (np) np--; continue; }
        if (np < 32) snprintf(parts[np++], 64, "%s", tok);
    }
    snprintf(out, n, "%s", g_root[port]);
    for (int k = 0; k < np; k++) {
        size_t l = strlen(out);
        snprintf(out + l, n - l, "\\%s", parts[k]);
    }
}

static int wild_match(const char *pat, const char *s) {
    if (!*pat) return !*s;
    if (*pat == '*') return wild_match(pat + 1, s) || (*s && wild_match(pat, s + 1));
    if (!*s) return 0;
    if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*s)) return wild_match(pat + 1, s + 1);
    return 0;
}

/* sceMcStDateTime {resv, sec, min, hour, day, month, year16} from a FILETIME (JST like the card) */
static void put_time(uint32_t ee, FILETIME ft) {
    SYSTEMTIME st;
    FileTimeToSystemTime(&ft, &st);
    uint8_t t[8] = {0, (uint8_t)st.wSecond, (uint8_t)st.wMinute, (uint8_t)st.wHour, (uint8_t)st.wDay,
                    (uint8_t)st.wMonth, (uint8_t)st.wYear, (uint8_t)(st.wYear >> 8)};
    for (int k = 0; k < 8; k++) st8(ee + (uint32_t)k, t[k]);
}

static void put_entry(uint32_t ee, const WIN32_FIND_DATAA *fd, const char *name) {
    for (int k = 0; k < 64; k += 4) st32(ee + (uint32_t)k, 0);
    put_time(ee, fd->ftCreationTime);
    put_time(ee + 8, fd->ftLastWriteTime);
    int dir = (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    st32(ee + 16, dir ? 0 : fd->nFileSizeLow);
    st16(ee + 20, dir ? 0x8427 : 0x8497);
    for (int k = 0; k < 31 && name[k]; k++) st8(ee + 32 + (uint32_t)k, (uint8_t)name[k]);
}

static int32_t mc_getdir(int port, const char *pattern, int maxent, uint32_t table) {
    /* split "dir/pattern" */
    char dir[1024], pat[256];
    const char *slash = strrchr(pattern, '/');
    if (slash) {
        snprintf(dir, sizeof dir, "%.*s", (int)(slash - pattern), pattern);
        if (!dir[0]) strcpy(dir, "/");
        snprintf(pat, sizeof pat, "%s", slash + 1);
    } else {
        strcpy(dir, ".");
        snprintf(pat, sizeof pat, "%s", pattern);
    }
    char host[MAX_PATH], q[MAX_PATH + 4];
    host_path(port, dir, host, sizeof host);
    snprintf(q, sizeof q, "%s\\*", host);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(q, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    int is_root = !strcmp(host, g_root[port]);
    do {
        const char *nm = fd.cFileName;
        if (is_root && (!strcmp(nm, ".") || !strcmp(nm, ".."))) continue;
        if (pcsx2_file(nm)) continue;          /* PCSX2's bookkeeping, not the game's */
        if (!wild_match(pat, nm)) continue;
        if (n < maxent) put_entry(table + (uint32_t)n * 64, &fd, nm);
        n++;
    } while (FindNextFileA(h, &fd) && n < maxent);
    FindClose(h);
    return n;
}

static int32_t mc_open(int port, const char *name, int flags) {
    char host[MAX_PATH];
    host_path(port, name, host, sizeof host);
    if (flags & O_MKDIR) {
        if (CreateDirectoryA(host, NULL)) return RES_OK;
        return GetLastError() == ERROR_ALREADY_EXISTS ? -4 : RES_NOENTRY;
    }
    DWORD attr = GetFileAttributesA(host);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) return RES_DENIED;
    const char *mode;
    if (attr == INVALID_FILE_ATTRIBUTES) {
        if (!(flags & O_CREATE)) return RES_NOENTRY;
        mode = "w+b";
    } else {
        mode = (flags & O_WR) ? "r+b" : "rb";
    }
    FILE *f = fopen(host, mode);
    if (!f) return RES_NOENTRY;
    for (int k = 0; k < 32; k++)
        if (!g_fd[k].f) { g_fd[k].f = f; g_fd[k].port = port; return k; }
    fclose(f);
    return RES_UPLIMIT;
}

static int32_t mc_delete(int port, const char *name) {
    char host[MAX_PATH];
    host_path(port, name, host, sizeof host);
    DWORD attr = GetFileAttributesA(host);
    if (attr == INVALID_FILE_ATTRIBUTES) return RES_NOENTRY;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        /* PCSX2's files inside a save folder go with it (the game sees it empty) */
        char q[MAX_PATH + 4], sub[MAX_PATH * 2];
        snprintf(q, sizeof q, "%s\\_pcsx2_*", host);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(q, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                snprintf(sub, sizeof sub, "%s\\%s", host, fd.cFileName);
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    char q2[MAX_PATH * 2 + 4], f2[MAX_PATH * 3];
                    snprintf(q2, sizeof q2, "%s\\*", sub);
                    WIN32_FIND_DATAA fd2;
                    HANDLE h2 = FindFirstFileA(q2, &fd2);
                    if (h2 != INVALID_HANDLE_VALUE) {
                        do {
                            if (fd2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                            snprintf(f2, sizeof f2, "%s\\%s", sub, fd2.cFileName);
                            DeleteFileA(f2);
                        } while (FindNextFileA(h2, &fd2));
                        FindClose(h2);
                    }
                    RemoveDirectoryA(sub);
                } else {
                    DeleteFileA(sub);
                }
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        return RemoveDirectoryA(host) ? RES_OK : RES_NOTEMPTY;
    }
    return DeleteFileA(host) ? RES_OK : RES_DENIED;
}

static int32_t mc_chdir(int port, const char *name, uint32_t curdir_ee) {
    if (curdir_ee) for (size_t k = 0; k <= strlen(g_cwd[port]); k++) st8(curdir_ee + (uint32_t)k, (uint8_t)g_cwd[port][k]);
    if (!name[0]) return RES_OK;
    char host[MAX_PATH];
    host_path(port, name, host, sizeof host);
    DWORD attr = GetFileAttributesA(host);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return RES_NOENTRY;
    /* the new current directory, as a card path */
    char card[1024];
    snprintf(card, sizeof card, "%s", host + strlen(g_root[port]));
    for (char *p = card; *p; p++) if (*p == '\\') *p = '/';
    snprintf(g_cwd[port], sizeof g_cwd[port], "%s", card[0] ? card : "/");
    return RES_OK;
}

/* requests served, and those that could change a card (anything but status, folder
 * listings, and files opened to read): menu_fade.c's fast reading checks them */
unsigned long g_mc_requests, g_mc_changes;

static void srv_mcserv(SifRpcCall *c) {
    init_roots();
    uint8_t in[1044] = {0};
    memcpy(in, c->in, c->in_size < sizeof in ? c->in_size : sizeof in);
    if (c->out && c->out_size) memset(c->out, 0, c->out_size);
    uint32_t w[8];
    memcpy(w, in, 32);
    const char *name = (const char *)in + 20;
    int32_t result = RES_OK;
    g_mc_requests++;
    if (!(c->fno == MC_GETINFO || (c->fno == MC_OPEN && w[2] == 1) || c->fno == MC_CLOSE || c->fno == MC_SEEK ||
          c->fno == MC_READ || c->fno == MC_CHDIR || c->fno == MC_GETDIR || c->fno == MC_GETENTSPACE ||
          c->fno == MC_VERSION))
        g_mc_changes++;
    switch (c->fno) {
    case MC_VERSION: {
        /* {result, mcserv version, mcman version}: libmc needs >= 0x20A / 0x20E */
        int32_t v[3] = {0, 0x20B, 0x20E};
        if (c->out && c->out_size >= 12) memcpy(c->out, v, 12);
        return;
    }
    case MC_GETINFO: {
        /* {+4 port, +8 slot, +12/+16/+20 want format/free/type, +28 EE info buffer}:
         * info words 0 type, 1 free clusters, 36 formatted */
        uint32_t port = w[1], buf;
        memcpy(&buf, in + 28, 4);
        static int seen_port[2];
        if (g_trace > 1) ep_log_stack(kernel_current_cpu());   /* EP_TRACE_MC=2, Diag: who asks */
        if (port < 2) {
            st32(buf + 0, 2);           /* PS2 memory card */
            st32(buf + 4, 8000);        /* free 1 KB clusters */
            st32(buf + 144, 1);         /* formatted */
            result = seen_port[port]++ ? 0 : -1;   /* -1: a (new) formatted card */
        }
        /* EP_TEST_MC_NOCARD=<s> (tests): from game second s on, no card in slot 1 either (0:
         * from the start, which the game's start-up check reports before the title) */
        static long nocard = -2;
        if (nocard == -2) nocard = getenv("EP_TEST_MC_NOCARD") ? atol(getenv("EP_TEST_MC_NOCARD")) * 60 : -1;
        extern volatile long g_vblank_count;
        if (port != 0 || (nocard >= 0 && g_vblank_count >= nocard)) {   /* only one card for now */
            st32(buf + 0, 0); st32(buf + 4, 0); st32(buf + 144, 0);
            result = -10;
        }
        break;
    }
    case MC_OPEN:
        result = w[0] ? -10 : mc_open(0, name, (int)w[2]);
        ep_log("mc", "open \"%s\" -> %d", name, result);   /* also an anchor for pad recordings */
        break;
    case MC_CLOSE:
        if (w[0] < 32 && g_fd[w[0]].f) { fclose(g_fd[w[0]].f); g_fd[w[0]].f = NULL; } else result = RES_NOENTRY;
        break;
    case MC_SEEK:
        if (w[0] < 32 && g_fd[w[0]].f) {
            int origin = (int)w[5];
            fseek(g_fd[w[0]].f, (long)(int32_t)w[4], origin == 1 ? SEEK_CUR : origin == 2 ? SEEK_END : SEEK_SET);
            result = (int32_t)ftell(g_fd[w[0]].f);
        } else {
            result = RES_NOENTRY;
        }
        break;
    case MC_READ: {
        uint32_t size = w[3], buf = w[6], param = w[7];
        if (w[0] >= 32 || !g_fd[w[0]].f) { result = RES_NOENTRY; break; }
        uint8_t *tmp = (uint8_t *)malloc(size ? size : 1);
        size_t got = fread(tmp, 1, size, g_fd[w[0]].f);
        for (size_t k = 0; k < got; k++) st8(buf + (uint32_t)k, tmp[k]);
        free(tmp);
        /* libmc copies unaligned head/tail from param {size1, size2, ...}: none here */
        if (param) { st32(param, 0); st32(param + 4, 0); }
        result = (int32_t)got;
        break;
    }
    case MC_WRITE: {
        uint32_t size = w[3], head = w[5], buf = w[6];
        if (w[0] >= 32 || !g_fd[w[0]].f) { result = RES_NOENTRY; break; }
        /* the unaligned head (up to 16 bytes before buf) travels in the request,
         * then `size` bytes from buf: head + size in all, and the game checks the
         * returned count against that (Eternal Poison's system file: 8 + 0xe8c) */
        if (head > 16) head = 16;
        uint8_t *tmp = (uint8_t *)malloc(head + size + 1);
        memcpy(tmp, in + 32, head);
        for (uint32_t k = 0; k < size; k++) tmp[head + k] = ld8(buf + k);
        result = (int32_t)fwrite(tmp, 1, head + size, g_fd[w[0]].f);
        free(tmp);
        break;
    }
    case MC_FLUSH: if (w[0] < 32 && g_fd[w[0]].f) fflush(g_fd[w[0]].f); break;
    case MC_CHDIR: result = mc_chdir(0, name, w[4]); break;
    case MC_GETDIR: result = w[0] ? -10 : mc_getdir(0, name, (int)w[3], w[4]); break;
    case MC_SETINFO: break;                                 /* attributes and times: kept by the host */
    case MC_DELETE: result = mc_delete(0, name); break;
    case MC_GETENTSPACE: result = 1000; break;
    case MC_CHGPRIO: break;
    default:
        ep_log("mc", "unhandled function %u", c->fno);
        break;
    }
    if (g_trace)
        ep_log("mc", "fn %u: %08x %08x %08x %08x %08x %08x %08x %08x '%s' -> %d", c->fno, w[0], w[1], w[2], w[3], w[4],
               w[5], w[6], w[7], (c->fno == MC_OPEN || c->fno == MC_GETDIR || c->fno == MC_CHDIR || c->fno == MC_DELETE)
               ? name : "", result);
    if (c->out && c->out_size >= 4) memcpy(c->out, &result, 4);
}

void iop_mc_register(void) {
    sif_register_server(0x80000400, "mcserv", srv_mcserv);
}

/* A copy of the memory cards (mc0, mc1; not the backups) into dir: an F9 recording
 * keeps the saves it starts from (pad_script.c), so it replays with the same load
 * list however the player's saves change later. */
int mc_copy_saves(const char *dir) {
    init_roots();
    CreateDirectoryA(dir, NULL);
    int ok = 1;
    for (int p = 0; p < 2; p++) {
        char to[MAX_PATH];
        snprintf(to, sizeof to, "%s\\mc%d", dir, p);
        ok &= copy_tree(g_root[p], to);
    }
    ep_log("mc", "saves copied to %s (from %s)%s", dir, g_base, ok ? "" : ": SOME FILES FAILED");
    return ok;
}
