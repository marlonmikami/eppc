/* Movies: the pace of the picture, fast forward, subtitles (docs/MOVIE_SUBTITLES.md).
 *
 * A movie is /movie/sNN/sNN.ipu (picture) and sNN.ag (sound), both played by the game. The
 * sound's start names the movie; the movie is over when its stream is.
 *
 * Pace: the game's player decodes a picture when more than 511 display lines went by since
 * the last one (timer 0 counts lines). On the console the work after each vblank should keep
 * the player waiting a little longer (inferred, not measured there), so the pictures fall on
 * every second vblank: 525 lines, 29.97 a second, the sound's length exactly. A PC does that work in no time: 512 lines,
 * 2.5 % too fast, 3 s ahead of the sound at the end of a 2 minute movie. The code patch
 * movie_pace waits for 525 lines, counted from when the last picture was due rather than
 * from when it was seen, so small delays do not add up.
 *
 * Fast forward speeds up the game's clock, not the sound: it waits until the movie is over
 * (owner, 2026-12-21; Start skips a movie).
 *
 * Subtitles: by the samples of the sound played so far, so a pause (the settings menu, the
 * window switched away) needs nothing special. The text ships locked: each movie's lines are
 * encrypted with a key made from the first 64 KB of that movie's picture file, so they unlock
 * only with the game's own movies (tools/pack_subtitles.py). mods/movie_subtitles.txt next to
 * the program (plain text) replaces them. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"
#include "movie.h"

extern const unsigned char g_subtitle_pack[];      /* generated: tools/pack_subtitles.py */
extern const unsigned g_subtitle_pack_size;
int audio_stream_done(int slot);
double audio_stream_seconds(int slot);

static volatile int g_playing;          /* the movie's number; 0: none */
static int g_slot;
static uint32_t g_size;                 /* its picture file's size: tells the undub's apart (their sound files are as long) */

/* ---- the pace ---- */
#define NTSC_LIMIT 511u
#define TWO_VBLANKS 525u
#define CATCH_UP (8 * TWO_VBLANKS)      /* later than this (a stop, the first picture): start again from now */
uint32_t movie_wait_lines(uint32_t lines) { return lines == NTSC_LIMIT ? TWO_VBLANKS - 1 : lines; }
uint32_t movie_next_mark(uint32_t last, uint32_t now, uint32_t lines) {
    if (lines != TWO_VBLANKS - 1) return now;
    uint32_t due = (last + TWO_VBLANKS) & 0xFFFF;
    return ((now - due) & 0xFFFF) <= CATCH_UP ? due : now;
}

/* ---- the subtitles ---- */
typedef struct { int movie; uint32_t size; double from, to; char *text; } SubLine;
static SubLine *g_sub;
#define FADE_IN 10                      /* vblanks */
#define FADE_OUT 6
static int g_nsub;

/* ---- the lock (tools/pack_subtitles.py) ---- */
typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; unsigned n; } Sha;
static const uint32_t K256[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
#define ROR(x, k) ((x) >> (k) | (x) << (32 - (k)))
static void sha_block(Sha *c, const uint8_t *p) {
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] +
               (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(v, c->h, sizeof v);
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K256[i] + w[i];
        uint32_t t2 = (ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof *v);
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) c->h[i] += v[i];
}
static void sha_init(Sha *c) {
    static const uint32_t h0[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    memcpy(c->h, h0, sizeof h0);
    c->len = 0;
    c->n = 0;
}
static void sha_add(Sha *c, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    c->len += n;
    while (n--) {
        c->buf[c->n++] = *p++;
        if (c->n == 64) { sha_block(c, c->buf); c->n = 0; }
    }
}
static void sha_end(Sha *c, uint8_t out[32]) {
    uint64_t bits = c->len * 8;
    uint8_t pad = 0x80, z = 0;
    sha_add(c, &pad, 1);
    while (c->n != 56) sha_add(c, &z, 1);
    for (int i = 7; i >= 0; i--) { uint8_t b = (uint8_t)(bits >> (8 * i)); sha_add(c, &b, 1); }
    for (int i = 0; i < 32; i++) out[i] = (uint8_t)(c->h[i / 4] >> (24 - 8 * (i % 4)));
}

/* The first HEAD bytes of the movie's picture file, gathered from the game's own reads of it
 * (the first is 16 bytes, the next goes on from there); then its key. The reads come on the
 * disc thread; the vblank thread unlocks. */
#define HEAD 65536u
static uint8_t g_head[HEAD];
static int g_head_movie;
static uint32_t g_head_have;
static uint8_t g_key[100][32];
static volatile LONG g_key_ready[100];
static void head_read(unsigned m, uint32_t pos, const uint8_t *buf, uint32_t n) {
    if (pos == 0) { g_head_movie = (int)m; g_head_have = 0; }
    if (g_head_movie != (int)m || pos > g_head_have || pos + n <= g_head_have || g_head_have >= HEAD) return;
    uint32_t k = pos + n < HEAD ? pos + n : HEAD;
    memcpy(g_head + g_head_have, buf + (g_head_have - pos), k - g_head_have);
    g_head_have = k;
    if (g_head_have < HEAD || m >= 100) return;
    Sha c;
    sha_init(&c);
    sha_add(&c, "EP subtitles 1", 14);
    sha_add(&c, g_head, HEAD);
    sha_end(&c, g_key[m]);
    InterlockedExchange(&g_key_ready[m], 1);
}

/* the movie's lines from the pack, as text ("[sNN size]" first), when its key opens them; NULL if not */
static char *unlock(int m) {
    const uint8_t *p = g_subtitle_pack;
    if (g_subtitle_pack_size < 8 || memcmp(p, "EPSB", 4)) return NULL;
    uint32_t count, pos = 8;
    memcpy(&count, p + 4, 4);
    for (; count-- && pos + 17 <= g_subtitle_pack_size;) {
        uint32_t size, len;
        memcpy(&size, p + pos + 1, 4);
        memcpy(&len, p + pos + 5, 4);
        const uint8_t *check = p + pos + 9, *body = p + pos + 17;
        if (pos + 17 + len > g_subtitle_pack_size) return NULL;
        int movie = p[pos];
        pos += 17 + len;
        if (movie != m) continue;
        uint8_t h[32], s[32];
        Sha c;
        sha_init(&c);
        sha_add(&c, g_key[m], 32);
        sha_add(&c, "check", 5);
        sha_end(&c, h);
        if (memcmp(h, check, 8)) return NULL;           /* another disc's movie */
        char *t = (char *)malloc(len + 32);
        if (!t) return NULL;
        int at = sprintf(t, "[s%02d %u]\n", m, size);
        for (uint32_t b = 0; b < len; b++) {
            if (b % 32 == 0) {
                uint32_t blk = b / 32;
                sha_init(&c);
                sha_add(&c, g_key[m], 32);
                sha_add(&c, &blk, 4);           /* little-endian, as the packer */
                sha_end(&c, s);
            }
            t[at + b] = (char)(body[b] ^ s[b % 32]);
        }
        t[at + len] = 0;
        return t;
    }
    return NULL;
}

static char *read_mod(void) {
    char p[MAX_PATH + 32];
    if (!GetModuleFileNameA(NULL, p, MAX_PATH)) return NULL;
    char *slash = strrchr(p, '\\');
    strcpy(slash ? slash + 1 : p, "mods\\movie_subtitles.txt");
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *t = n >= 0 && n < (1 << 20) ? (char *)malloc((size_t)n + 1) : NULL;
    if (t) t[fread(t, 1, (size_t)n, f)] = 0;
    fclose(f);
    return t;
}

/* A text's lines, kept for good (the lines point into it):
 *   [s04 74023220]           a movie, its .ipu's size (the undub's has subtitles drawn in: none of ours)
 *   12.30 15.80 Text|below   from, to (seconds of its sound), the text, | between two rows
 *   # a comment */
static int parse(char *t) {
    int movie = 0, cap = g_nsub, n0 = g_nsub;
    uint32_t size = 0;
    if (!memcmp(t, "\xEF\xBB\xBF", 3)) memmove(t, t + 3, strlen(t + 3) + 1);
    for (char *l = t, *next; l && *l; l = next) {
        next = strchr(l, '\n');
        if (next) *next++ = 0;
        l[strcspn(l, "\r")] = 0;
        unsigned m, sz;
        double a, b;
        int at = 0;
        if (sscanf(l, "[s%u %u]", &m, &sz) == 2) { movie = (int)m; size = sz; continue; }
        if (!movie || sscanf(l, "%lf %lf %n", &a, &b, &at) != 2 || !at || !l[at]) continue;
        if (g_nsub == cap) {
            SubLine *n = (SubLine *)realloc(g_sub, (size_t)(cap = cap ? cap * 2 : 64) * sizeof *n);
            if (!n) break;
            g_sub = n;
        }
        for (char *c = l + at; *c; c++) if (*c == '|') *c = '\n';
        g_sub[g_nsub++] = (SubLine){movie, size, a, b, l + at};
    }
    return g_nsub - n0;
}

static int g_from_mod;          /* mods/movie_subtitles.txt replaces the built-in lines */
static void load(void) {
    static int done;
    if (done) return;
    done = 1;
    char *t = read_mod();
    if (t) { g_from_mod = 1; ep_log("movie", "subtitles: %d lines (mods/movie_subtitles.txt)", parse(t)); }
    else if (g_subtitle_pack_size < 8) ep_log("movie", "subtitles: none in this build");
}

/* the playing movie's built-in lines, once its key is there */
static void unlock_now(int m) {
    static uint8_t tried[100];
    if (g_from_mod || m >= 100 || tried[m] || !g_key_ready[m]) return;
    tried[m] = 1;
    char *t = unlock(m);
    if (t) ep_log("movie", "subtitles: s%02d, %d lines", m, parse(t));
    else ep_log("movie", "subtitles: s%02d, none for this disc's movie", m);
}

/* the line for the sound's position now */
static const char *line_now(void) {
    int m = g_playing;
    if (!m || !config_bool("General", "movie_subtitles")) return NULL;
    double t = audio_stream_seconds(g_slot);
    for (int k = 0; k < g_nsub; k++)
        if (g_sub[k].movie == m && g_sub[k].size == g_size && t >= g_sub[k].from && t < g_sub[k].to - FADE_OUT / 60.0) return g_sub[k].text;
    return NULL;
}

/* The line on screen, a step each vblank (so the fades stop with the game, too): a new line fades
 * in; one that is over fades out, gone at its end time, before the next comes */
static const char *volatile g_shown;
static volatile float g_alpha;
static void fade_step(const char *now) {
    if (g_shown && now != g_shown) {
        g_alpha = g_alpha - 1.0f / FADE_OUT;
        if (g_alpha > 0.01f) return;
        g_shown = NULL;
        g_alpha = 0;
    }
    if (!now) return;
    g_shown = now;
    g_alpha = g_alpha + 1.0f / FADE_IN < 1 ? g_alpha + 1.0f / FADE_IN : 1;
}
const char *movie_subtitle(void) { return g_shown; }
float movie_subtitle_alpha(void) { return g_alpha; }

/* ---- the movie playing ---- */
/* the first load of a movie's picture: its header ("ipum", the size after these 8 bytes) */
void movie_file(const char *path, uint32_t pos, const uint8_t *buf, uint32_t n) {
    unsigned m = 0;
    char ext[8] = "";
    if (sscanf(path, "/movie/s%u/s%*u.%7s", &m, ext) != 2 || strcmp(ext, "ipu")) return;
    head_read(m, pos, buf, n);
    if (pos || n < 8 || memcmp(buf, "ipum", 4)) return;
    memcpy(&g_size, buf + 4, 4);
    g_size += 8;
}

void movie_sound(const char *path, int slot) {
    unsigned m = 0;
    if (sscanf(path, "/movie/s%u/", &m) == 1 && m) {
        load();
        g_slot = slot;
        g_playing = (int)m;
        ep_log("movie", "s%02u starts (picture %u bytes)", m, g_size);
    } else if (g_playing && slot == g_slot) g_playing = 0;
    else return;
    fast_forward_apply();
}

void movie_vblank(void) {
    static int patched;
    if (!patched) { patched = 1; code_patch_set("movie_pace", 1); }
    if (!g_playing) { g_shown = NULL; g_alpha = 0; return; }
    unlock_now(g_playing);
    fade_step(line_now());
    if (getenv("EP_MOVIE_LOG")) {           /* the subtitles' changes with the sound's position */
        static const char *was;
        const char *s = line_now();
        if (s != was) ep_log("movie", "s%02d %.2f s: %s", g_playing, audio_stream_seconds(g_slot), s ? s : "-");
        was = s;
        int ipu_pictures(void);         /* and how far the picture is from the sound, every 2 s */
        static int n0, tick, of;
        if (of != g_playing) { of = g_playing; n0 = ipu_pictures(); tick = 0; }
        if (tick++ % 120 == 0)
            ep_log("movie", "s%02d picture %d (%.2f s), sound %.2f s", g_playing, ipu_pictures() - n0,
                   (ipu_pictures() - n0) * 1001 / 30000.0, audio_stream_seconds(g_slot));
    }
    if (audio_stream_done(g_slot)) {
            ep_log("movie", "s%02d over", g_playing);
        g_playing = 0;
        fast_forward_apply();
    }
}

int movie_playing(void) { return g_playing; }
/* EP_MOVIE_FF=1 (the test runner's fast runs): fast forward goes on, the sound left behind */
int movie_holds_speed(void) {
    static int ff = -1;
    if (ff < 0) { const char *e = getenv("EP_MOVIE_FF"); ff = e && e[0] == '1'; }
    return g_playing && !ff;
}
