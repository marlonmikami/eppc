/* Audio output and the EZMIDI BGM streams.
 *
 * A waveOut device at 44.1 kHz stereo is fed by a mixer thread. BGM files
 * (.ag in DATA\SOUND.DAT) are PS2 ADPCM, stereo, interleaved in 0x4000-byte
 * blocks per channel (found by measuring which block distance repeats the
 * other channel), 44100 Hz (EZMIDI command 0x203). They are decoded straight
 * from the disc image on the mixer thread's own file handle and loop.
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
#include "iso.h"

#define RATE 44100
#define BUF_FRAMES 1024         /* ~23 ms per buffer */
#define NBUF 4
#define SLOTS 8
#define INTERLEAVE 0x4000
#define SAMPLES_PER_CHUNK (INTERLEAVE / 16 * 28)

typedef struct Stream {
    int active;
    uint32_t lsn, size;         /* file: first sector in the image, bytes */
    uint32_t pos;               /* next chunk pair to read (bytes into the file) */
    int16_t pcm[2][SAMPLES_PER_CHUNK];
    int avail, cursor;          /* decoded samples in pcm, next one to play */
    int32_t hist[2][2];         /* ADPCM predictor history per channel */
    float vol, target, step;    /* 0..1, per-sample fade step */
} Stream;

static Stream g_slot[SLOTS];
static CRITICAL_SECTION g_lock;
static FILE *g_disc;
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

/* decodes the next 0x4000 + 0x4000 bytes (left, right); loops at the end */
static void stream_refill(Stream *s) {
    static uint8_t raw[2 * INTERLEAVE];
    if (s->pos + 2 * INTERLEAVE > s->size) s->pos = 0;
    _fseeki64(g_disc, (long long)s->lsn * 2048 + s->pos, SEEK_SET);
    if (fread(raw, 1, sizeof raw, g_disc) != sizeof raw) { s->active = 0; return; }
    s->pos += 2 * INTERLEAVE;
    for (int ch = 0; ch < 2; ch++)
        for (int k = 0; k < INTERLEAVE / 16; k++)
            adpcm_block(raw + ch * INTERLEAVE + k * 16, &s->pcm[ch][k * 28], s->hist[ch]);
    s->avail = SAMPLES_PER_CHUNK;
    s->cursor = 0;
}

static void mix(int16_t *out, int frames) {
    float acc[BUF_FRAMES * 2];
    memset(acc, 0, sizeof acc);
    EnterCriticalSection(&g_lock);
    for (int k = 0; k < SLOTS; k++) {
        Stream *s = &g_slot[k];
        if (!s->active) continue;
        for (int i = 0; i < frames; i++) {
            if (s->cursor >= s->avail) { stream_refill(s); if (!s->active) break; }
            if (s->step != 0) {
                s->vol += s->step;
                if ((s->step > 0 && s->vol >= s->target) || (s->step < 0 && s->vol <= s->target)) {
                    s->vol = s->target;
                    s->step = 0;
                }
            }
            acc[2 * i] += s->pcm[0][s->cursor] * s->vol;
            acc[2 * i + 1] += s->pcm[1][s->cursor] * s->vol;
            s->cursor++;
        }
    }
    LeaveCriticalSection(&g_lock);
    for (int i = 0; i < frames * 2; i++) {
        float v = acc[i] * g_master;
        out[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
    /* EP_AUDIO_DUMP=file: raw 16-bit stereo 44.1 kHz copy of the output */
    static FILE *dump;
    static int dump_init;
    if (!dump_init) { dump_init = 1; if (getenv("EP_AUDIO_DUMP")) dump = fopen(getenv("EP_AUDIO_DUMP"), "wb"); }
    if (dump) fwrite(out, 4, (size_t)frames, dump);
}

static DWORD WINAPI audio_thread(LPVOID arg) {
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
    for (;;) {
        WaitForSingleObject(ev, 100);
        for (int k = 0; k < NBUF; k++)
            if (hdr[k].dwFlags & WHDR_DONE) {
                mix(buf[k], BUF_FRAMES);
                waveOutWrite(wo, &hdr[k], sizeof hdr[k]);
            }
    }
    return 0;
}

void audio_init(void) {
    InitializeCriticalSection(&g_lock);
    if (getenv("EP_NO_AUDIO")) return;
    const char *path = iso_image_path();
    if (!path[0] || !(g_disc = fopen(path, "rb"))) { ep_log("audio", "no disc image: no music"); return; }
    if (getenv("EP_VOLUME")) g_master = (float)atof(getenv("EP_VOLUME"));
    g_ready = 1;
    CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
}

/* a BGM file into a slot, silent until the game fades it in */
void audio_stream_start(int slot, uint32_t lsn, uint32_t size) {
    if (!g_ready || slot < 0 || slot >= SLOTS) return;
    EnterCriticalSection(&g_lock);
    Stream *s = &g_slot[slot];
    memset(s, 0, sizeof *s);
    s->lsn = lsn; s->size = size;
    s->active = 1;
    s->vol = s->target = 0;
    LeaveCriticalSection(&g_lock);
}

void audio_stream_volume(int slot, int volume, int frames) {
    if (!g_ready || slot < 0 || slot >= SLOTS) return;
    EnterCriticalSection(&g_lock);
    Stream *s = &g_slot[slot];
    float target = (float)volume / 255.0f;
    if (volume <= 1 && frames == 0) {
        s->active = 0;
    } else if (frames <= 0) {
        s->vol = s->target = target; s->step = 0;
    } else {
        s->target = target;
        s->step = (target - s->vol) / ((float)frames * RATE / 60.0f);
        if (s->step == 0) s->vol = target;
    }
    LeaveCriticalSection(&g_lock);
}
