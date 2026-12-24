/* Audio output and the EZMIDI BGM streams.
 *
 * A waveOut device at 44.1 kHz stereo is fed by a mixer thread. BGM files
 * (.ag in DATA\SOUND.DAT) are PS2 ADPCM, stereo, interleaved in 0x4000-byte
 * blocks per channel (found by measuring which block distance repeats the
 * other channel), 44100 Hz (EZMIDI command 0x203). They loop. A reader thread
 * keeps the next AHEAD chunk pairs of every playing stream read (stream_reader); the
 * mixer only decodes what is there, so a slow disc read never stops the sound or
 * holds the lock the game thread needs (owner, 2026-12-15: 20-230 ms reads made both
 * snag). A stream whose read-ahead runs out plays nothing until it is back, counted
 * as a sound gap.
 *
 * EZMIDI side: command 0x201 (kind = slot) loads a file into a stream slot,
 * command 2 {0, slot, volume, frames} fades a slot to a volume (0..255) over
 * a number of 1/60 s frames; volume <= 1 with no fade time stops it.
 * EP_NO_AUDIO=1 disables output.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <mmsystem.h>
#include "runtime.h"
#include "sound_check.h"
#include "iso.h"
#include "thread_check.h"
#include "perf_hud.h"

#define RATE 44100
#define BUF_FRAMES 1024         /* ~23 ms per buffer */
#define NBUF 4
#define SLOTS 8
#define INTERLEAVE 0x4000
#define SAMPLES_PER_CHUNK (INTERLEAVE / 16 * 28)

#define AHEAD 3                 /* chunk pairs read ahead per stream (0.65 s each) */

typedef struct Stream {
    int active;
    uint32_t lsn, size;         /* file: first sector in the image, bytes */
    uint32_t pos;               /* next chunk pair the reader reads (bytes into the file) */
    unsigned head, tail;        /* read-ahead ring (g_ring): chunks tail - head are ready */
    int eof;                    /* the reader reached the end (a jingle) or a read failed */
    int started, starving;      /* first chunk played; the ring ran empty (one gap counted) */
    int16_t pcm[2][SAMPLES_PER_CHUNK];
    int avail, cursor;          /* decoded samples in pcm, next one to play */
    int64_t played;             /* samples played since it started */
    int32_t hist[2][2];         /* ADPCM predictor history per channel */
    float vol, target, step;    /* 0..1, per-sample fade step */
    int paused;                 /* EZMIDI 0x208 with 0, or loaded without autoplay */
    int held;                   /* EZMIDI 0x207 with 1 (resumed by 0x207 with 2) */
    uint16_t len[1024];         /* samples of real audio per chunk (0: all); padding ends a section */
    uint32_t loop;              /* byte offset the stream loops to: the start of its last section */
    uint32_t end;               /* one-shot streams (jingles): stop at this byte offset; 0 = loop */
} Stream;

static Stream g_slot[SLOTS];

/* the read-ahead: raw chunk pairs per slot, filled by the reader thread; the slot at
 * tail % AHEAD belongs to the reader until tail moves past it (under g_lock) */
typedef struct Chunk {
    uint32_t chunk;             /* chunk pair index in the file (for len[]) */
    int reset;                  /* the stream looped here: clear the ADPCM history */
    uint8_t raw[2 * INTERLEAVE];
} Chunk;
static Chunk g_ring[SLOTS][AHEAD];
static unsigned g_gen[SLOTS];   /* changes when a slot starts another stream */
static HANDLE g_reader_ev;      /* wakes the reader: a stream started, or a chunk was used */

/* ---- sound effects: Sony HD/BD banks ------------------------------------------
 * A bank is a .th file (the game's SE table, then a standard Sony HD header:
 * chunks Vers, Head, Vagi, Smpl, Sset, Prog) and a .bd file (PS2 ADPCM
 * samples). Program n -> its first tone -> Sset -> Smpl -> Vagi entry
 * {offset in the BD, sample rate}. Samples are decoded once and cached. */
#define SE_BANKS 16                          /* the SE message is 0xA0 | bank */
#define SE_VOICES 24
static void adpcm_block(const uint8_t *b, int16_t *out, int32_t *hist);
typedef struct SeBank {
    uint8_t *th, *bd;
    uint32_t th_size, bd_size, hd;          /* hd: offset of the HD part in th */
    int16_t *pcm[256];                      /* decoded samples by Vagi index */
    uint32_t pcm_len[256], rate[256];
    uint32_t loop[256];                     /* sample a looping sample repeats from; NO_LOOP: plays once */
} SeBank;
#define NO_LOOP 0xFFFFFFFFu
static SeBank g_bank[SE_BANKS];

/* The game's mixer (EZMIDI 0x001) has a volume per kind of sound: SEs (synth ports 1-3),
 * the streams of one slot kind (music) and of the other (voice clips, battle voice lines) */
enum { MIX_SE, MIX_MUSIC, MIX_VOICE, MIX_KINDS };
static float g_mix[MIX_KINDS] = {1, 1, 1}, g_mix_now[MIX_KINDS] = {1, 1, 1};   /* set; reached (mixer thread) */
static int g_slot_kind[SLOTS] = {-1, -1, -1, -1, -1, -1, -1, -1};             /* EZMIDI 0x203; -1: not set */

/* vl, vr: the voice's own volume; gain: what SE controls (0x401 type 3) set; env: 1, or
 * falling by rel per output sample after a stop (rel = fall, the sample's release) */
typedef struct Voice {
    const int16_t *pcm; uint32_t len, loop; double pos, step; float vl, vr, gain, env, rel, fall;
    int active, slot, kind, handle;         /* slot: -1 for SEs and clips from memory; handle: the game's, SEs */
    int menu;                               /* the settings menu's own sound (its number): plays while the game is paused */
} Voice;
static Voice g_voice[SE_VOICES];

static uint32_t rd32le(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint16_t rd16le(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

/* offset (from the HD start) of chunk 'Head' field k, or 0 */
static uint32_t hd_chunk(const SeBank *b, int field) {
    uint32_t off = rd32le(b->th + b->hd + 0x10 + 0x14 + 4 * (uint32_t)field);
    return off == 0xFFFFFFFFu || b->hd + off + 16 > b->th_size ? 0 : off;
}

/* entry k of a chunk (offset table at chunk+16) */
static const uint8_t *hd_entry(const SeBank *b, uint32_t chunk, uint32_t k) {
    const uint8_t *c = b->th + b->hd + chunk;
    uint32_t maxi = rd32le(c + 12);
    if (k > maxi) return NULL;
    uint32_t off = rd32le(c + 16 + 4 * k);
    if (off == 0xFFFFFFFFu || b->hd + chunk + off >= b->th_size) return NULL;
    return c + off;
}

/* release time of a voice from the sample's ADSR2 (SPU envelope, 48 kHz steps): bits 0-4 the
 * rate, bit 5 exponential (taken as linear). The game's SE samples use rate 0 (a cut), some 4
 * or 10 (1 ms, 43 ms). A 3 ms floor keeps a cut from clicking. Seconds. */
static float adsr_release(uint16_t adsr2) {
    int r = adsr2 & 31;
    double per = r <= 11 ? (double)(8 << (11 - r)) : 8.0 / (double)(1 << (r - 11));   /* level drop per SPU sample */
    double s = 32768.0 / per / 48000.0;
    return (float)(s < 0.003 ? 0.003 : s);
}

/* program -> its sample (Vagi index), the sample's volume (0x80 full) and release time. Sample
 * entry (Smpl): +0 Vagi index, +16 volume, +18 ADSR1, +20 ADSR2 (read from the game's banks:
 * every program has volume 0x80, one tone, centre pan, so the sample entry carries the level) */
static int se_resolve(SeBank *b, int prog, uint32_t *vag, float *svol, float *rel) {
    if (!b->th || !b->bd) return 0;
    uint32_t cprog = hd_chunk(b, 0), csset = hd_chunk(b, 1), csmpl = hd_chunk(b, 2);
    if (!cprog || !csset || !csmpl) return 0;
    const uint8_t *pe = hd_entry(b, cprog, (uint32_t)prog);
    if (!pe) return 0;
    uint32_t hdr = rd32le(pe);                      /* program header size; the first tone follows */
    uint16_t sset = rd16le(pe + hdr);
    const uint8_t *se = hd_entry(b, csset, sset);
    if (!se) return 0;
    uint16_t smpl = rd16le(se + 4);
    const uint8_t *sm = hd_entry(b, csmpl, smpl);
    if (!sm || sm + 22 > b->th + b->th_size) return 0;
    *vag = rd16le(sm);
    *svol = sm[16] >= 0x80 ? 1.0f : sm[16] / 128.0f;
    *rel = adsr_release(rd16le(sm + 20));
    return 1;
}

static const int16_t *se_sample(SeBank *b, uint32_t vag, uint32_t *len, uint32_t *rate, uint32_t *loop) {
    if (vag >= 256) return NULL;
    if (!b->pcm[vag]) {
        uint32_t cvagi = hd_chunk(b, 3);
        if (!cvagi) return NULL;
        const uint8_t *ve = hd_entry(b, cvagi, vag);
        if (!ve) return NULL;
        uint32_t off = rd32le(ve), r = rd16le(ve + 4);
        if (off >= b->bd_size) return NULL;
        /* decode until the end flag (flag bit 0) or the end of the bank. Flags 1|2 at the end
         * (repeat): the sample loops from the last block marked loop start (flag 4) until the
         * game stops it. Of the game's SE samples about 15 loop, all from a point inside;
         * the rest end with flag 1 (then a silent flag-7 block that is not part of them) */
        uint32_t blocks = 0, loop = NO_LOOP;
        for (uint32_t o = off; o + 16 <= b->bd_size; o += 16) {
            if (b->bd[o + 1] & 4) loop = blocks * 28;
            blocks++;
            if (o > off && (b->bd[o + 1] & 1)) { if (!(b->bd[o + 1] & 2)) loop = NO_LOOP; break; }
        }
        if (loop != NO_LOOP && loop >= blocks * 28 - 28) loop = NO_LOOP;   /* nothing to repeat */
        int16_t *out = (int16_t *)malloc((size_t)blocks * 28 * 2);
        int32_t hist[2] = {0, 0};
        for (uint32_t k = 0; k < blocks; k++) adpcm_block(b->bd + off + k * 16, out + k * 28, hist);
        b->pcm[vag] = out; b->pcm_len[vag] = blocks * 28; b->rate[vag] = r ? r : 22050; b->loop[vag] = loop;
    }
    *len = b->pcm_len[vag]; *rate = b->rate[vag]; *loop = b->loop[vag];
    return b->pcm[vag];
}
static CRITICAL_SECTION g_lock;
static int g_ready;
static float g_master = 0.8f;

/* ---- PS2 ADPCM ---------------------------------------------------------------- */
static void adpcm_block(const uint8_t *b, int16_t *out, int32_t *hist) {
    static const int f0[5] = {0, 60, 115, 98, 122}, f1[5] = {0, 0, -52, -55, -60};
    int shift = b[0] & 15, filter = (b[0] >> 4) % 5;
    for (int i = 0; i < 28; i++) {
        int n = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
        if (n >= 8) n -= 16;
        int32_t s = (n << 12) >> shift;
        s += (hist[0] * f0[filter] + hist[1] * f1[filter] + 32) >> 6;
        if (s > 32767) s = 32767;
        if (s < -32768) s = -32768;
        hist[1] = hist[0];
        hist[0] = s;
        out[i] = (int16_t)s;
    }
}

/* the mixer (under g_lock): decodes the next chunk pair (0x4000 + 0x4000 bytes, left,
 * right) from the read-ahead. 0: none ready (the stream ended, or is waiting for the
 * disc: then it plays nothing for now) */
static int stream_refill(Stream *s, int slot) {
    if (s->head == s->tail) {
        if (s->eof) { s->active = 0; return 0; }               /* a jingle has ended */
        if (s->started && !s->starving) {
            s->starving = 1;
            InterlockedIncrement64((volatile LONG64 *)&g_perf_sound_gaps);
            ep_log("audio", "sound gap: stream slot %d is waiting for the disc (%lld gaps so far)", slot,
                   (long long)g_perf_sound_gaps);
        }
        return 0;
    }
    Chunk *c = &g_ring[slot][s->head % AHEAD];
    if (c->reset) memset(s->hist, 0, sizeof s->hist);
    for (int ch = 0; ch < 2; ch++)
        for (int k = 0; k < INTERLEAVE / 16; k++)
            adpcm_block(c->raw + ch * INTERLEAVE + k * 16, &s->pcm[ch][k * 28], s->hist[ch]);
    s->avail = SAMPLES_PER_CHUNK;
    /* a section ends where the padding begins: no gap to the next one or the loop */
    if (c->chunk < 1024 && s->len[c->chunk]) s->avail = s->len[c->chunk];
    s->cursor = 0;
    s->head++;
    s->started = 1;
    s->starving = 0;
    SetEvent(g_reader_ev);
    return 1;
}

/* The reader thread: keeps AHEAD chunk pairs of every active stream read, in file
 * order, looping to the last section as playback does. The disc read is outside the
 * lock; a stream restarted meanwhile (g_gen) drops what was read for the old one. */
static DWORD WINAPI stream_reader(LPVOID arg) {
    (void)arg;
    tc_thread(TC_AUDIO, "stream reader");
    for (;;) {
        WaitForSingleObject(g_reader_ev, 50);
        for (int more = 1; more;) {
            more = 0;
            for (int k = 0; k < SLOTS; k++) {
                EnterCriticalSection(&g_lock);
                Stream *s = &g_slot[k];
                if (!s->active || s->eof || s->tail - s->head >= AHEAD) { LeaveCriticalSection(&g_lock); continue; }
                unsigned gen = g_gen[k];
                uint32_t lsn = s->lsn, pos = s->pos;
                int reset = 0;
                if (s->end && pos >= s->end) { s->eof = 1; LeaveCriticalSection(&g_lock); continue; }
                if (pos + 2 * INTERLEAVE > s->size) { pos = s->loop; reset = 1; }   /* loop to the last section */
                Chunk *c = &g_ring[k][s->tail % AHEAD];
                LeaveCriticalSection(&g_lock);
                int ok = iso_read(lsn, pos, sizeof c->raw, c->raw);
                EnterCriticalSection(&g_lock);
                if (g_gen[k] == gen && s->active) {
                    if (!ok) s->eof = 1;
                    else {
                        c->chunk = pos / (2 * INTERLEAVE);
                        c->reset = reset;
                        s->tail++;
                        s->pos = pos + 2 * INTERLEAVE;
                        more = 1;
                    }
                }
                LeaveCriticalSection(&g_lock);
            }
        }
    }
    return 0;
}

/* Stream files are sections (e.g. an intro and a loop body), each padded to
 * the 0x4000 interleave with all-zero blocks (header byte 0, no data; real
 * audio blocks never are). Playback skips the padding, and the stream loops
 * to the start of its last section. Returns the real samples of a chunk. */
static int is_empty_block(const uint8_t *b) {
    if (b[0]) return 0;
    for (int i = 2; i < 16; i++) if (b[i]) return 0;
    return 1;
}

static int chunk_len(uint32_t lsn, uint32_t chunk, uint8_t *raw) {    /* raw: 2 * INTERLEAVE bytes */
    if (!iso_read(lsn, chunk * 2 * INTERLEAVE, 2 * INTERLEAVE, raw)) return SAMPLES_PER_CHUNK;
    int last = -1;
    for (int ch = 0; ch < 2; ch++)
        for (int k = INTERLEAVE / 16 - 1; k > last; k--) {
            if (!is_empty_block(raw + ch * INTERLEAVE + k * 16)) { last = k; break; }
        }
    return last < 0 ? SAMPLES_PER_CHUNK : (last + 1) * 28;
}

/* fills len[] and the loop point (disc reads: call outside the lock) */
static void stream_sections(uint32_t lsn, uint32_t size, uint16_t *len, uint32_t *loop, uint32_t *end) {
    uint32_t pairs = size / (2 * INTERLEAVE);
    *loop = 0;
    *end = 0;
    uint8_t *raw = (uint8_t *)malloc(2 * INTERLEAVE);     /* any thread may call this */
    if (!raw) return;
    for (uint32_t c = 0; c < pairs && c < 1024; c++) {
        uint8_t b[16];
        len[c] = 0;
        /* padding always reaches the end of the chunk: check its last block */
        if (!iso_read(lsn, c * 2 * INTERLEAVE + INTERLEAVE - 16, 16, b) || !is_empty_block(b)) continue;
        int n = chunk_len(lsn, c, raw);
        if (n < SAMPLES_PER_CHUNK) len[c] = (uint16_t)(n ? n : 28);
        if (c + 1 < pairs) *loop = (c + 1) * 2 * INTERLEAVE;
    }
    /* Music marks every block "repeat" (flag 2). A one-shot stream (the
     * level-up / victory jingles) ends its data with flag 1, "end" without
     * repeat (then a flag-7 stop block): it plays once. Look in the last chunks. */
    for (uint32_t c = pairs; c-- > 0 && c + 2 >= pairs && c < 1024;) {
        if (!iso_read(lsn, c * 2 * INTERLEAVE, INTERLEAVE, raw)) break;
        for (int k = 0; k < INTERLEAVE / 16; k++)
            if ((raw[k * 16 + 1] & 3) == 1) {
                len[c] = (uint16_t)((k + 1) * 28);
                *end = (c + 1) * 2 * INTERLEAVE;
                free(raw);
                return;
            }
    }
    free(raw);
}

static volatile int g_audio_paused;  /* the settings menu is open */
static volatile int g_audio_muted;   /* [General] in_background = mute: silent, the game goes on */
void audio_pause(int on) { g_audio_paused = on; }
void audio_mute(int on) { g_audio_muted = on; }
/* [Audio] volume 0-10 -> gain: 0 silent, 10 the full 0.8, each step 3 dB (hearing
 * judges loudness by ratios: equal gain steps made the low end jump and the top
 * barely change; owner, 2026-12-09). Level 1 is -27 dB. */
static float audio_level_gain(int level) {
    if (level <= 0) return 0.0f;
    if (level > 10) level = 10;
    return 0.8f * powf(10.0f, -3.0f * (float)(10 - level) / 20.0f);
}
void audio_set_volume(int level) { g_master = audio_level_gain(level); }

/* The port's own music fade, over the game's: the Jukebox screen has no music (owner,
 * 2026-12-18), so the title music fades out as the screen opens and back in as it closes.
 * The streams go on underneath (the title's music where it would be). frames: 60 Hz */
static float g_pm_target = 1, g_pm_now = 1, g_pm_step;
#define OWN_SLOT 7                        /* the port's own music (the Jukebox): not faded with the game's */
void audio_port_music(float target, int frames) {
    if (!g_ready) { g_pm_target = g_pm_now = target; return; }
    EnterCriticalSection(&g_lock);
    g_pm_target = target;
    g_pm_step = frames > 0 ? fabsf(target - g_pm_now) / ((float)frames * RATE / 60.0f) : 1.0f;
    LeaveCriticalSection(&g_lock);
}

static void mix(int16_t *out, int frames) {
    int paused = g_audio_paused;     /* the menu open: only its own sounds (audio_menu_sound) */
    float acc[BUF_FRAMES * 2];
    memset(acc, 0, sizeof acc);
    EnterCriticalSection(&g_lock);
    /* the mixer volumes move to a new setting over this buffer (~23 ms): the game sets
     * them in a few steps at once, and a jump would click */
    float m0[MIX_KINDS], md[MIX_KINDS];
    for (int k = 0; k < MIX_KINDS; k++) {
        m0[k] = g_mix_now[k];
        md[k] = (g_mix[k] - m0[k]) / (float)frames;
        g_mix_now[k] = g_mix[k];
    }
    float pm[BUF_FRAMES];                /* the port's music fade, per sample */
    for (int i = 0; i < frames; i++) {
        if (g_pm_now < g_pm_target) { g_pm_now += g_pm_step; if (g_pm_now > g_pm_target) g_pm_now = g_pm_target; }
        else if (g_pm_now > g_pm_target) { g_pm_now -= g_pm_step; if (g_pm_now < g_pm_target) g_pm_now = g_pm_target; }
        pm[i] = g_pm_now;
    }
    for (int k = 0; k < SLOTS && !paused; k++) {
        Stream *s = &g_slot[k];
        if (!s->active || s->paused || s->held) continue;
        int mk = g_slot_kind[k] >= 0 ? g_slot_kind[k] : MIX_MUSIC;
        for (int i = 0; i < frames; i++) {
            if (s->cursor >= s->avail && !stream_refill(s, k)) break;
            if (s->step != 0) {
                s->vol += s->step;
                if ((s->step > 0 && s->vol >= s->target) || (s->step < 0 && s->vol <= s->target)) {
                    s->vol = s->target;
                    s->step = 0;
                }
            }
            float g = s->vol * (m0[mk] + md[mk] * (float)i) * (mk == MIX_MUSIC && k != OWN_SLOT ? pm[i] : 1.0f);
            acc[2 * i] += s->pcm[0][s->cursor] * g;
            acc[2 * i + 1] += s->pcm[1][s->cursor] * g;
            s->cursor++;
            s->played++;
        }
    }
    for (int v = 0; v < SE_VOICES; v++) {
        Voice *vo = &g_voice[v];
        if (!vo->active || (paused && !vo->menu)) continue;
        if (vo->slot >= 0 && (g_slot[vo->slot].paused || g_slot[vo->slot].held)) continue;   /* a clip waits with its slot */
        int mk = vo->kind;
        for (int i = 0; i < frames; i++) {
            uint32_t k = (uint32_t)vo->pos;
            if (k + 1 >= vo->len) {
                if (vo->loop == NO_LOOP) { vo->active = 0; break; }
                vo->pos -= (double)(vo->len - 1 - vo->loop);         /* a looping sample: until stopped */
                k = (uint32_t)vo->pos;
            }
            if (vo->rel > 0) {                                       /* stopped: the release */
                vo->env -= vo->rel;
                if (vo->env <= 0) { vo->active = 0; break; }
            }
            float fr = (float)(vo->pos - k);
            float x = (vo->pcm[k] * (1 - fr) + vo->pcm[k + 1] * fr) * vo->gain * vo->env * (m0[mk] + md[mk] * (float)i);
            acc[2 * i] += x * vo->vl;
            acc[2 * i + 1] += x * vo->vr;
            vo->pos += vo->step;
        }
    }
    LeaveCriticalSection(&g_lock);
    float master = g_audio_muted ? 0.0f : g_master;
    for (int i = 0; i < frames * 2; i++) {
        float v = acc[i] * master;
        out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    /* EP_AUDIO_DUMP=file: raw 16-bit stereo 44.1 kHz copy of the mix as at full volume (before
     * [Audio] volume and the background mute: muted test runs dump it too) */
    static FILE *dump;
    static int dump_init;
    if (!dump_init) { dump_init = 1; if (getenv("EP_AUDIO_DUMP")) dump = fopen(getenv("EP_AUDIO_DUMP"), "wb"); }
    if (dump) {
        int16_t full[BUF_FRAMES * 2];
        float g = audio_level_gain(10);
        for (int i = 0; i < frames * 2; i++) {
            float v = acc[i] * g;
            full[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        fwrite(full, 4, (size_t)frames, dump);
    }
}

static DWORD WINAPI audio_thread(LPVOID arg) {
    tc_thread(TC_AUDIO, "audio");
    (void)arg;
    HANDLE ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    WAVEFORMATEX wf = {0};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = RATE;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = RATE * 4;
    HWAVEOUT wo;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)ev, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        ep_log("audio", "no audio device");
        return 0;
    }
    static int16_t buf[NBUF][BUF_FRAMES * 2];
    WAVEHDR hdr[NBUF];
    for (int k = 0; k < NBUF; k++) {
        memset(&hdr[k], 0, sizeof hdr[k]);
        hdr[k].lpData = (LPSTR)buf[k];
        hdr[k].dwBufferLength = sizeof buf[k];
        mix(buf[k], BUF_FRAMES);
        waveOutPrepareHeader(wo, &hdr[k], sizeof hdr[k]);
        waveOutWrite(wo, &hdr[k], sizeof hdr[k]);
    }
    /* A sound gap: a buffer is about to be queued while no other one is still queued,
     * so the device had run out of sound (NBUF buffers, ~93 ms). Counted for the
     * performance overlay (g_perf_sound_gaps) and logged with the longest mixing of the
     * pass before it. */
    double t_mix = 0;
    LARGE_INTEGER qf;
    QueryPerformanceFrequency(&qf);
    ep_log("audio", "mixer on thread %lu", GetCurrentThreadId());
    for (;;) {
        WaitForSingleObject(ev, 100);
        for (int k = 0; k < NBUF; k++)
            if (hdr[k].dwFlags & WHDR_DONE) {
                LARGE_INTEGER a, b;
                QueryPerformanceCounter(&a);
                mix(buf[k], BUF_FRAMES);
                QueryPerformanceCounter(&b);
                double t = (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)qf.QuadPart;
                if (t > t_mix) t_mix = t;
                int queued = 0;
                for (int j = 0; j < NBUF; j++) queued += j != k && !(hdr[j].dwFlags & WHDR_DONE);
                if (!queued && !g_audio_paused) {
                    InterlockedIncrement64((volatile LONG64 *)&g_perf_sound_gaps);
                    ep_log("audio", "sound gap: the output ran dry (longest mixing before it %.1f ms; %lld gaps so far)",
                           t_mix, (long long)g_perf_sound_gaps);
                }
                waveOutWrite(wo, &hdr[k], sizeof hdr[k]);
            }
        t_mix = 0;
    }
    return 0;
}

/* a bank file kept on the IOP: index = the bank number (iop_ezmidi.c), .bd or .th */
void audio_se_bank_data(int index, int is_header, uint8_t *buf, uint32_t got);
void audio_se_bank_file(int index, int is_header, uint32_t lsn, uint32_t size) {
    if (index < 0 || index >= SE_BANKS || !g_ready) return;
    uint8_t *buf = (uint8_t *)malloc(size ? size : 1);
    size_t got = iso_read(lsn, 0, size, buf) ? size : 0;     /* before the lock: the mixer keeps running */
    audio_se_bank_data(index, is_header, buf, (uint32_t)got);
}

/* a bank file already read (buf: malloc'd, kept by the bank; got 0: a failed read) */
void audio_se_bank_data(int index, int is_header, uint8_t *buf, uint32_t got) {
    if (index < 0 || index >= SE_BANKS || !g_ready) { free(buf); return; }
    if (!got) snd_problem("SE bank %d: disc read failed", index);
    EnterCriticalSection(&g_lock);
    SeBank *b = &g_bank[index];
    if (getenv("EP_DUMP_BANKS")) {              /* game data: keep out of the repo */
        char name[32];
        snprintf(name, sizeof name, "bank%d.%s", index, is_header ? "th" : "bd");
        FILE *f = fopen(name, "wb");
        if (f) { fwrite(buf, 1, got, f); fclose(f); }
    }
    if (is_header) {
        free(b->th); b->th = buf; b->th_size = (uint32_t)got; b->hd = 0;
        for (uint32_t o = 0; o + 8 <= got; o += 16)
            if (!memcmp(buf + o, "IECSsreV", 8)) { b->hd = o; break; }
    } else {
        free(b->bd); b->bd = buf; b->bd_size = (uint32_t)got;
    }
    for (int k = 0; k < 256; k++) {
        if (!b->pcm[k]) continue;
        for (int v = 0; v < SE_VOICES; v++)  /* a bank replaced while one of its sounds plays */
            if (g_voice[v].active && g_voice[v].slot < 0 && g_voice[v].pcm == b->pcm[k]) g_voice[v].active = 0;
        free(b->pcm[k]); b->pcm[k] = NULL;
    }
    LeaveCriticalSection(&g_lock);
}

/* a voice ready to play, everything else left as the caller sets it */
static void voice_init(Voice *vo, const int16_t *pcm, uint32_t len, uint32_t rate, int kind) {
    vo->pcm = pcm; vo->len = len; vo->loop = NO_LOOP; vo->pos = 0; vo->step = (double)rate / RATE;
    vo->vl = vo->vr = vo->gain = vo->env = 1.0f; vo->rel = 0; vo->fall = 1.0f / (0.003f * RATE);
    vo->active = 1; vo->slot = -1; vo->kind = kind; vo->handle = -1; vo->menu = 0;
}

/* left / right gains of a pan 0..127 (64 centre) */
static void pan_gains(int pan, float *l, float *r) {
    *l = pan <= 64 ? 1.0f : (127 - pan) / 63.0f;
    *r = pan >= 64 ? 1.0f : pan / 64.0f;
}

/* sound effect (EZMIDI 0x401 type 1): program <prog> of bank <bank>, velocity 0..127;
 * handle: the game's number for it, which later controls and stops name */
void audio_se_play(int handle, int bank, int prog, int vel) {
    if (bank < 0 || bank >= SE_BANKS) { snd_problem("SE bank %d: out of range", bank); return; }
    if (!g_ready) return;
    EnterCriticalSection(&g_lock);
    uint32_t vag, len, rate, loop;
    float svol, rel;
    const int16_t *pcm;
    if (se_resolve(&g_bank[bank], prog, &vag, &svol, &rel) && (pcm = se_sample(&g_bank[bank], vag, &len, &rate, &loop))) {
        int v;
        for (v = 0; v < SE_VOICES && g_voice[v].active; v++) {}
        if (v == SE_VOICES) v = 0;
        Voice *vo = &g_voice[v];
        voice_init(vo, pcm, len, rate, MIX_SE);
        vo->loop = loop;
        vo->vl = vo->vr = (float)vel / 127.0f * svol;
        vo->handle = handle;
        vo->fall = 1.0f / (rel * RATE);
        if (getenv("EP_TRACE_SE"))
            ep_log("audio", "SE %d: bank %d program %d -> sample %u (%u samples at %u Hz%s) velocity %d, sample volume %.2f, release %.0f ms",
                   handle, bank, prog, vag, len, rate, loop == NO_LOOP ? "" : ", loops", vel, svol, rel * 1000);
    } else {
        if (getenv("EP_TRACE_SE")) ep_log("audio", "SE bank %d program %d: not found", bank, prog);
        snd_problem("SE bank %d program %d: %s", bank, prog, g_bank[bank].th && g_bank[bank].bd ? "not in the bank" : "bank not loaded");
    }
    LeaveCriticalSection(&g_lock);
}

/* The settings menu's sounds, the game's own (owner, 2026-12-15): its menus play bank 0
 * (the system bank, loaded at boot) through f_00196438(n) = program n, at these
 * velocities (EP_TRACE_SE on the main and character menus): 1 confirm (69), 2 cursor
 * (127), 3 cancel (89). Played while the game is paused (mix: menu voices only), on a
 * free voice (never one of the game's), at the game's current SE level. Quietly
 * nothing when the bank is not there (no sound problem: the game asked for nothing). */
void audio_menu_sound(int prog) {
    static const int vel[4] = {0, 69, 127, 89};
    if (!g_ready || prog < 1 || prog > 3) return;
    EnterCriticalSection(&g_lock);
    uint32_t vag, len, rate, loop;
    float svol, rel;
    const int16_t *pcm;
    SeBank *b = &g_bank[0];
    if (b->th && b->bd && se_resolve(b, prog, &vag, &svol, &rel) && (pcm = se_sample(b, vag, &len, &rate, &loop))) {
        int v;
        /* menu sounds ring out over each other, as in the game's own menus: a tab's sound is not
         * cut by the next move (owner, 2026-12-16). Only the same sound again within 90 ms (Down
         * held: the key repeat, 40-50 ms) fades the one before over 5 ms, so they do not pile up;
         * cut at once it clicked (owner, 2026-12-15) */
        for (v = 0; v < SE_VOICES; v++) {
            Voice *o = &g_voice[v];
            if (o->active && o->menu == prog && o->rel == 0 && o->pos < o->step * 0.09 * RATE) {
                o->rel = 1.0f / (0.005f * RATE);
                if (getenv("EP_TRACE_SE")) ep_log("audio", "menu sound %d again: the one before fades out", prog);
            }
        }
        for (v = 0; v < SE_VOICES && g_voice[v].active; v++) {}            /* a free voice */
        if (v == SE_VOICES)                                                 /* else a menu one */
            for (v = 0; v < SE_VOICES && !g_voice[v].menu; v++) {}
        if (v < SE_VOICES) {
            Voice *vo = &g_voice[v];
            voice_init(vo, pcm, len, rate, MIX_SE);
            vo->menu = prog;
            vo->vl = vo->vr = (float)vel[prog] / 127.0f * svol;
            vo->fall = 1.0f / (rel * RATE);
            if (getenv("EP_TRACE_SE")) ep_log("audio", "menu sound %d (bank 0 program %d, voice %d, %.0f ms)", prog, prog, v, len * 1000.0 / rate);
        }
    } else if (getenv("EP_TRACE_SE")) ep_log("audio", "menu sound %d: bank 0 not loaded", prog);
    LeaveCriticalSection(&g_lock);
}

/* Lockstep (log.c): "has the stream / clip in a slot finished?" from the virtual
 * clock, not from the audio thread playing it in real time (which made runs differ).
 * Each slot's length (a clip's samples, a jingle's samples to its end; music: no
 * end) and the game time it has played, counted only while not paused or held.
 * Kept also without a sound device, so runs match on every PC. EE thread only. */
typedef struct VSlot { int on, stream, paused, held; double len, played, mark; } VSlot;
static VSlot g_vs[SLOTS];
static void vs_sync(VSlot *v) {
    double now = host_seconds();
    if (v->on && !v->paused && !v->held) v->played += now - v->mark;
    v->mark = now;
}
static void vs_start(int slot, int stream, double len, int autoplay) {
    VSlot *v = &g_vs[slot];
    v->on = 1; v->stream = stream; v->paused = !autoplay; v->held = 0;
    v->len = len; v->played = 0; v->mark = host_seconds();
}
/* samples of a stream up to its end byte (a jingle), from stream_sections' lengths */
static double stream_seconds(const uint16_t *len, uint32_t end) {
    if (!end) return -1;                       /* music loops: never ends */
    double n = 0;
    for (uint32_t c = 0; c < end / (2 * INTERLEAVE) && c < 1024; c++) n += len[c] ? len[c] : SAMPLES_PER_CHUNK;
    return n / RATE;
}

/* a voice clip: mono PS2 ADPCM at a byte position in a .ags archive, played once */
static int16_t *g_clip_pcm[SE_VOICES];
static int g_slot_voice[SLOTS];     /* voice index + 1 playing a clip on a stream slot */
void audio_voice_play_data(int slot, uint8_t *raw, uint32_t got, uint32_t rate, int vol, int autoplay);
void audio_voice_play(int slot, uint32_t lsn, uint32_t pos, uint32_t size, uint32_t rate, int vol, int autoplay) {
    int ls = clock_lockstep() && slot >= 0 && slot < SLOTS;
    if ((!g_ready && !ls) || size < 16 || size > (8u << 20)) return;
    uint8_t *raw = (uint8_t *)malloc(size);
    size_t got = iso_read(lsn, pos, size, raw) ? size : 0;   /* before the lock: the mixer keeps running */
    if (!got) snd_problem("voice clip: disc read failed (sector %u +%u, %u bytes)", lsn, pos, size);
    if (ls) {                                  /* its length: blocks up to the end flag */
        uint32_t nb = 0, blocks = (uint32_t)got / 16;
        for (uint32_t k = 0; k < blocks; k++) { nb++; if (k && (raw[k * 16 + 1] & 1)) break; }
        vs_start(slot, 0, rate ? nb * 28.0 / rate : 0, autoplay);
    }
    audio_voice_play_data(slot, raw, (uint32_t)got, rate, vol, autoplay);
}

/* a voice clip already read (raw: malloc'd, freed here; got 0: a failed read) */
void audio_voice_play_data(int slot, uint8_t *raw, uint32_t got, uint32_t rate, int vol, int autoplay) {
    if (!g_ready) { free(raw); return; }
    EnterCriticalSection(&g_lock);
    uint32_t blocks = (uint32_t)got / 16;
    int16_t *pcm = (int16_t *)malloc((size_t)blocks * 28 * 2 + 2);
    int32_t hist[2] = {0, 0};
    uint32_t n = 0;
    for (uint32_t k = 0; k < blocks; k++) {
        adpcm_block(raw + k * 16, pcm + n, hist);
        n += 28;
        if (k && (raw[k * 16 + 1] & 1)) break;     /* end flag */
    }
    int v;
    for (v = SE_VOICES - 1; v > 0 && g_voice[v].active; v--) {}
    free(g_clip_pcm[v]);
    g_clip_pcm[v] = pcm;
    Voice *vo = &g_voice[v];
    int kind = slot >= 0 && slot < SLOTS && g_slot_kind[slot] >= 0 ? g_slot_kind[slot] : MIX_VOICE;
    voice_init(vo, pcm, n, rate, kind);
    vo->vl = vo->vr = (float)vol / 127.0f;
    if (slot >= 0 && slot < SLOTS) {
        g_slot_voice[slot] = v + 1;
        g_slot[slot].active = 0;
        g_slot[slot].paused = !autoplay;   /* without autoplay it waits for 0x208 */
        g_slot[slot].held = 0;
        vo->slot = slot;
    }
    if (getenv("EP_TRACE_SE")) ep_log("audio", "voice clip of %u bytes -> %u samples at %u Hz", got, n, rate);
    LeaveCriticalSection(&g_lock);
    free(raw);
}

/* a one-shot clip from memory (EZMIDI 0x600: battle voice lines kept in EE memory):
 * mono PS2 ADPCM, played once like a sound effect */
void audio_clip_play_mem(const uint8_t *raw, uint32_t size, uint32_t rate, float vl, float vr) {
    if (!g_ready || size < 16) return;
    uint32_t blocks = size / 16, n = 0;
    int16_t *pcm = (int16_t *)malloc((size_t)blocks * 28 * 2 + 2);
    int32_t hist[2] = {0, 0};
    for (uint32_t k = 0; k < blocks; k++) {           /* before the lock: the mixer keeps running */
        adpcm_block(raw + k * 16, pcm + n, hist);
        n += 28;
        if (k && (raw[k * 16 + 1] & 1)) break;         /* end flag */
    }
    EnterCriticalSection(&g_lock);
    int v;
    for (v = SE_VOICES - 1; v > 0 && g_voice[v].active; v--) {}
    free(g_clip_pcm[v]);
    g_clip_pcm[v] = pcm;
    Voice *vo = &g_voice[v];
    voice_init(vo, pcm, n, rate, MIX_VOICE);    /* the driver scales these by the voice volume (mixer +12) */
    vo->vl = vl; vo->vr = vr;
    if (getenv("EP_TRACE_SE")) ep_log("audio", "clip from memory: %u bytes -> %u samples at %u Hz", size, n, rate);
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x401 type 3: the controls of the SE with this handle: volume 0..127 and pan
 * 0..127 (64 centre). The driver scales the volume by a per-sound value from a table the
 * game sends at run time (not modelled: taken as full, docs/EZMIDI.md) */
void audio_se_control(int handle, int vol, int pan) {
    if (!g_ready) return;
    EnterCriticalSection(&g_lock);
    for (int v = 0; v < SE_VOICES; v++) {
        Voice *vo = &g_voice[v];
        if (!vo->active || vo->kind != MIX_SE || vo->handle != handle) continue;
        float l, r;
        pan_gains(pan, &l, &r);
        float base = vo->vl > vo->vr ? vo->vl : vo->vr;     /* velocity x sample volume */
        vo->vl = base * l; vo->vr = base * r;
        vo->gain = (float)vol / 127.0f;
    }
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x401 type 2 (handle >= 0) and type 4 (every SE, handle -1): stop, with the
 * sample's release. Most SE samples are shorter than the game's ~2 s until it stops them;
 * the longer ones and the looping ones end here, as on the PS2 */
void audio_se_stop(int handle) {
    if (!g_ready) return;
    EnterCriticalSection(&g_lock);
    for (int v = 0; v < SE_VOICES; v++) {
        Voice *vo = &g_voice[v];
        if (vo->active && vo->kind == MIX_SE && !vo->menu && (handle < 0 || vo->handle == handle) && vo->rel == 0) vo->rel = vo->fall;
    }
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x001, the game's mixer: +4 the SE ports' volume, +8 and +12 the master volumes of
 * the two stream slot kinds (0x100 = full) */
void audio_mix(uint32_t se, uint32_t kind0, uint32_t kind1) {
    float g[3] = {se / 256.0f, kind0 / 256.0f, kind1 / 256.0f};
    for (int k = 0; k < 3; k++) g[k] = g[k] > 1 ? 1 : g[k];
    if (!g_ready) return;
    EnterCriticalSection(&g_lock);
    g_mix[MIX_SE] = g[0]; g_mix[MIX_MUSIC] = g[1]; g_mix[MIX_VOICE] = g[2];
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x203: a stream slot's kind (+20): 0 takes the mixer's +8 (the game's music slots
 * 3 and 4, stereo), 1 its +12 (voice clips: slots 1 and 2, mono) */
void audio_slot_kind(int slot, int kind) {
    if (slot < 0 || slot >= SLOTS) return;
    if (kind != 0 && kind != 1) { snd_problem("stream slot %d: kind %d (the driver's are 0 and 1)", slot, kind); return; }
    if (!g_ready) return;
    EnterCriticalSection(&g_lock);
    g_slot_kind[slot] = kind ? MIX_VOICE : MIX_MUSIC;
    for (int v = 0; v < SE_VOICES; v++)
        if (g_voice[v].active && g_voice[v].slot == slot) g_voice[v].kind = g_slot_kind[slot];
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x205: has the stream on a slot finished (1) or is it still playing (0)?
 * Music loops, so a slot playing music never finishes; jingles do. */
int audio_stream_done(int slot) {
    if (slot < 0 || slot >= SLOTS) return 1;
    if (clock_lockstep()) {
        VSlot *v = &g_vs[slot];
        if (!v->on) return 1;
        vs_sync(v);
        return v->len >= 0 && v->played >= v->len;
    }
    EnterCriticalSection(&g_lock);
    int playing = g_slot[slot].active || (g_slot_voice[slot] && g_voice[g_slot_voice[slot] - 1].active);
    LeaveCriticalSection(&g_lock);
    return !playing;
}

/* seconds of a stream heard since it started: mixed, less what the output still holds */
double audio_stream_seconds(int slot) {
    if (!g_ready || slot < 0 || slot >= SLOTS) return 0;
    EnterCriticalSection(&g_lock);
    int64_t n = g_slot[slot].active ? g_slot[slot].played : 0;
    LeaveCriticalSection(&g_lock);
    n -= NBUF * BUF_FRAMES;
    return n > 0 ? (double)n / RATE : 0;
}

void audio_init(void) {
    InitializeCriticalSection(&g_lock);
    snd_check_start();
    if (getenv("EP_NO_AUDIO")) return;
    if (!iso_ready()) { ep_log("audio", "no game data: no sound"); return; }
    g_master = audio_level_gain((int)config_num("Audio", "volume", 0, 10));
    if (getenv("EP_VOLUME")) g_master = (float)atof(getenv("EP_VOLUME"));     /* raw gain, for tests */
    g_ready = 1;
    g_reader_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    CreateThread(NULL, 0, stream_reader, NULL, 0, NULL);
    CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
}

/* a stream file into a slot, at the slot's current volume: EZMIDI keeps a
 * volume per slot (music sets it low, starts, then fades in; movies set it
 * to full before starting) */
/* A stream's layout from the disc (audio_stream_prepare: disc reads, any thread; the
 * EZMIDI loader thread calls it), then the stream on its slot (audio_stream_begin). */
typedef struct StreamPrep { uint16_t len[1024]; uint32_t loop, end; } StreamPrep;
void *audio_stream_prepare(uint32_t lsn, uint32_t size) {
    StreamPrep *p = (StreamPrep *)calloc(1, sizeof *p);
    if (p) stream_sections(lsn, size, p->len, &p->loop, &p->end);
    return p;
}

static void stream_begin(int slot, uint32_t lsn, uint32_t size, const uint16_t *len, uint32_t loop, uint32_t end,
                         int autoplay);
void audio_stream_begin(int slot, uint32_t lsn, uint32_t size, void *prep, int autoplay) {
    StreamPrep *p = (StreamPrep *)prep;
    if (p && g_ready && slot >= 0 && slot < SLOTS) stream_begin(slot, lsn, size, p->len, p->loop, p->end, autoplay);
    free(p);
}

void audio_stream_start(int slot, uint32_t lsn, uint32_t size, int autoplay) {
    if (slot < 0 || slot >= SLOTS) return;
    int ls = clock_lockstep();
    if (!g_ready && !ls) return;
    static uint16_t len[1024];
    uint32_t loop, end;
    stream_sections(lsn, size, len, &loop, &end);   /* disc reads: outside the lock */
    if (ls) vs_start(slot, 1, stream_seconds(len, end), autoplay);
    if (!g_ready) return;
    stream_begin(slot, lsn, size, len, loop, end, autoplay);
}

static void stream_begin(int slot, uint32_t lsn, uint32_t size, const uint16_t *len, uint32_t loop, uint32_t end,
                         int autoplay) {
    EnterCriticalSection(&g_lock);
    Stream *s = &g_slot[slot];
    float vol = s->vol, target = s->target, step = s->step;
    LeaveCriticalSection(&g_lock);
    EnterCriticalSection(&g_lock);
    memset(s, 0, sizeof *s);
    memcpy(s->len, len, sizeof s->len);
    s->loop = loop;
    s->end = end;
    s->lsn = lsn; s->size = size;
    s->active = 1;
    s->paused = !autoplay;          /* without autoplay it waits for 0x208 */
    g_slot_voice[slot] = 0;
    s->vol = vol; s->target = target; s->step = step;
    g_gen[slot]++;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_reader_ev);          /* the reader fetches its first chunks */
}

/* The game's music streams from their start (the Jukebox screen closing: the title's music
 * starts again as after the game's own screens, which rebuild the title). Each music slot
 * playing (not the port's own) begins again with its sections as they were: no disc reads. */
void audio_music_restart(void) {
    if (!g_ready) return;
    static uint16_t len[1024];
    for (int k = 0; k < SLOTS; k++) {
        if (k == OWN_SLOT) continue;
        EnterCriticalSection(&g_lock);
        Stream *s = &g_slot[k];
        int music = s->active && !s->held && (g_slot_kind[k] < 0 || g_slot_kind[k] == MIX_MUSIC) && !g_slot_voice[k];
        uint32_t lsn = s->lsn, size = s->size, loop = s->loop, end = s->end;
        int autoplay = !s->paused;
        if (music) memcpy(len, s->len, sizeof len);
        LeaveCriticalSection(&g_lock);
        if (!music) continue;
        if (clock_lockstep()) vs_start(k, 1, stream_seconds(len, end), autoplay);
        stream_begin(k, lsn, size, len, loop, end, autoplay);
        ep_log("audio", "music on slot %d from its start", k);
    }
}

/* EZMIDI 0x202: stop the stream or voice clip in a slot */
void audio_stream_stop(int slot) {
    if (slot >= 0 && slot < SLOTS) g_vs[slot].on = 0;
    if (!g_ready || slot < 0 || slot >= SLOTS) return;
    EnterCriticalSection(&g_lock);
    g_slot[slot].active = 0;
    if (g_slot_voice[slot]) { g_voice[g_slot_voice[slot] - 1].active = 0; g_slot_voice[slot] = 0; }
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x208: play (1) or pause (0) the stream in a slot */
void audio_stream_play(int slot, int play) {
    if (slot >= 0 && slot < SLOTS) { vs_sync(&g_vs[slot]); g_vs[slot].paused = !play; }
    if (!g_ready || slot < 0 || slot >= SLOTS) return;
    EnterCriticalSection(&g_lock);
    g_slot[slot].paused = !play;
    LeaveCriticalSection(&g_lock);
}

/* EZMIDI 0x207: hold (1) or resume the stream or clip in a slot; slot -1: every slot */
void audio_stream_hold(int slot, int hold) {
    for (int k = 0; k < SLOTS; k++)
        if (slot < 0 || k == slot) { vs_sync(&g_vs[k]); g_vs[k].held = hold; }
    if (!g_ready || slot < -1 || slot >= SLOTS) return;
    EnterCriticalSection(&g_lock);
    for (int k = 0; k < SLOTS; k++)
        if (slot < 0 || k == slot) g_slot[k].held = hold;
    LeaveCriticalSection(&g_lock);
}

void audio_stream_volume(int slot, int volume, int frames) {
    if (slot >= 0 && slot < SLOTS && volume <= 1 && frames == 0 && g_vs[slot].stream) g_vs[slot].on = 0;   /* a stop */
    if (!g_ready || slot < 0 || slot >= SLOTS) return;
    EnterCriticalSection(&g_lock);
    Stream *s = &g_slot[slot];
    float target = volume >= 255 ? 1.0f : (float)volume / 255.0f;
    if (volume <= 1 && frames == 0) {
        s->active = 0;                  /* stop; the slot keeps this volume */
        s->vol = s->target = target; s->step = 0;
    } else if (frames <= 0) {
        s->vol = s->target = target; s->step = 0;
    } else {
        s->target = target;
        s->step = (target - s->vol) / ((float)frames * RATE / 60.0f);
        if (s->step == 0) s->vol = target;
    }
    LeaveCriticalSection(&g_lock);
}
