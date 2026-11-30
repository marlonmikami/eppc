/* The user's disc image: ISO 9660 lookups and sector reads.
 *
 * The image's path comes from ep.ini (written by tools/build_from_iso.sh,
 * next to the program or in the working directory) or the EP_ISO variable.
 * Nothing is extracted: files are read from the image when the game asks.
 */
#include <ctype.h>
#include <stdlib.h>
#include <windows.h>
#include "runtime.h"
#include "iso.h"

static FILE *g_iso;
static uint32_t g_root_lsn, g_root_size;
static char g_iso_path[1024];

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

int iso_read_sectors(uint32_t lsn, uint32_t count, void *dst) {
    if (!g_iso) return 0;
    if (_fseeki64(g_iso, (long long)lsn * ISO_SECTOR, SEEK_SET) != 0) return 0;
    return fread(dst, ISO_SECTOR, count, g_iso) == count;
}

int iso_read(uint32_t lsn, uint32_t offset, uint32_t size, void *dst) {
    if (!g_iso) return 0;
    if (_fseeki64(g_iso, (long long)lsn * ISO_SECTOR + offset, SEEK_SET) != 0) return 0;
    return fread(dst, 1, size, g_iso) == size;
}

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
            FindClose(h);
            snprintf(out, n, "%s\\place_game_iso_here\\%s", dir, fd.cFileName);
            return;
        }
    }
}

void iso_init(void) {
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
        ep_log("iso", "no disc image configured (ep.ini or EP_ISO): disc reads will fail");
        return;
    }
    g_iso = fopen(path, "rb");
    if (!g_iso) { ep_log("iso", "cannot open %s", path); return; }
    uint8_t pvd[ISO_SECTOR];
    if (!iso_read_sectors(16, 1, pvd) || memcmp(pvd + 1, "CD001", 5) != 0) {
        ep_log("iso", "%s is not an ISO 9660 image", path);
        fclose(g_iso);
        g_iso = NULL;
        return;
    }
    memcpy(&g_root_lsn, pvd + 156 + 2, 4);
    memcpy(&g_root_size, pvd + 156 + 10, 4);
    ep_log("iso", "disc image %s", path);
    snprintf(g_iso_path, sizeof g_iso_path, "%s", path);
}

const char *iso_image_path(void) { return g_iso_path; }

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

int iso_find(const char *path, IsoFile *out) {
    if (!g_iso) return 0;
    /* drop a device prefix ("cdrom0:") */
    const char *colon = strchr(path, ':');
    if (colon) path = colon + 1;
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
