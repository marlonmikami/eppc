/* towav: mono 22050 Hz 16-bit WAV from an MP3 (Windows Media Foundation) or a PS2
 * stereo ADPCM stream (.ag: 0x4000 interleave, all-zero padding blocks skipped).
 *   towav mp3 <in.mp3> <out.wav>
 *   towav ag <SOUND.DAT> <offset> <size> <out.wav> */
#define COBJMACROS
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

static int16_t *g_out; static size_t g_n, g_cap;
static void put(int v) {
    if (g_n == g_cap) { g_cap = g_cap ? g_cap * 2 : 1 << 20; g_out = realloc(g_out, g_cap * 2); }
    if (v > 32767) v = 32767; if (v < -32768) v = -32768;
    g_out[g_n++] = (int16_t)v;
}
static int write_wav(const char *path, int rate) {
    FILE *f = fopen(path, "wb"); if (!f) return 1;
    uint32_t data = (uint32_t)(g_n * 2), riff = 36 + data, fmt = 16, br = rate * 2;
    uint16_t pcm = 1, ch = 1, ba = 2, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmt, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&br, 4, 1, f);
    fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(g_out, 2, g_n, f); fclose(f); return 0;
}

static int do_mp3(const char *in, const char *out) {
    wchar_t w[MAX_PATH]; MultiByteToWideChar(CP_UTF8, 0, in, -1, w, MAX_PATH);
    if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED)) || FAILED(MFStartup(MF_VERSION, 0))) return 2;
    IMFSourceReader *r; IMFMediaType *t;
    if (FAILED(MFCreateSourceReaderFromURL(w, NULL, &r))) { fprintf(stderr, "cannot open %s\n", in); return 3; }
    MFCreateMediaType(&t);
    IMFMediaType_SetGUID(t, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(t, &MF_MT_SUBTYPE, &MFAudioFormat_PCM);
    IMFMediaType_SetUINT32(t, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (FAILED(IMFSourceReader_SetCurrentMediaType(r, MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, t))) return 4;
    IMFMediaType *cur; UINT32 rate = 0, chans = 0;
    IMFSourceReader_GetCurrentMediaType(r, MF_SOURCE_READER_FIRST_AUDIO_STREAM, &cur);
    IMFMediaType_GetUINT32(cur, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(cur, &MF_MT_AUDIO_NUM_CHANNELS, &chans);
    double pos = 0, step = rate / 22050.0; long acc = 0; int cnt = 0;
    for (;;) {
        DWORD flags = 0; IMFSample *s = NULL;
        if (FAILED(IMFSourceReader_ReadSample(r, MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s))) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) { if (s) IMFSample_Release(s); break; }
        if (!s) continue;
        IMFMediaBuffer *b; BYTE *p; DWORD len;
        IMFSample_ConvertToContiguousBuffer(s, &b); IMFMediaBuffer_Lock(b, &p, NULL, &len);
        int16_t *x = (int16_t *)p; DWORD frames = len / 2 / chans;
        for (DWORD i = 0; i < frames; i++) {             /* mix to mono, average down to 22050 Hz */
            int m = 0; for (UINT32 c = 0; c < chans; c++) m += x[i * chans + c];
            acc += m / (int)chans; cnt++;
            if ((pos += 1) >= step) { pos -= step; put((int)(acc / cnt)); acc = 0; cnt = 0; }
        }
        IMFMediaBuffer_Unlock(b); IMFMediaBuffer_Release(b); IMFSample_Release(s);
    }
    return write_wav(out, 22050);
}

static int write_wav_st(const char *path) {   /* g_out holds g_n stereo frames at 44100 */
    FILE *f = fopen(path, "wb"); if (!f) return 1;
    uint32_t data = (uint32_t)(g_n * 4), riff = 36 + data, fmt = 16, rate = 44100, br = 44100 * 4;
    uint16_t pcm = 1, ch = 2, ba = 4, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&fmt, 4, 1, f);
    fwrite(&pcm, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&br, 4, 1, f);
    fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
    fwrite(g_out, 4, g_n, f); fclose(f); return 0;
}
static int empty(const uint8_t *b) { if (b[0]) return 0; for (int i = 2; i < 16; i++) if (b[i]) return 0; return 1; }
static int g_full;
static int do_ag(const char *dat, long long off, long size, const char *out) {
    FILE *f = fopen(dat, "rb"); if (!f) return 2;
    uint8_t *d = malloc(size); _fseeki64(f, off, SEEK_SET); fread(d, 1, size, f); fclose(f);
    static const int f0[5] = {0, 60, 115, 98, 122}, f1[5] = {0, 0, -52, -55, -60};
    int h1[2] = {0}, h2[2] = {0}, IL = 0x4000, half = 0; long acc = 0;
    for (long c = 0; c + 2 * IL <= size; c += 2 * IL)
        for (int k = 0; k < IL / 16; k++) {
            const uint8_t *bl[2] = {d + c + k * 16, d + c + IL + k * 16};
            if (empty(bl[0]) && empty(bl[1])) continue;
            int pcm[2][28];
            for (int ch = 0; ch < 2; ch++) {
                const uint8_t *b = bl[ch]; int sh = b[0] & 15, fl = (b[0] >> 4) % 5;
                for (int i = 0; i < 28; i++) {
                    int nib = (b[2 + i / 2] >> ((i & 1) * 4)) & 15;
                    int v = (int16_t)(nib << 12) >> (sh > 12 ? 12 : sh);
                    v += (h1[ch] * f0[fl] + h2[ch] * f1[fl] + 32) / 64;
                    if (v > 32767) v = 32767; if (v < -32768) v = -32768;
                    h2[ch] = h1[ch]; h1[ch] = v; pcm[ch][i] = v;
                }
            }
            if (g_full) { for (int i = 0; i < 28; i++) { put(pcm[0][i]); put(pcm[1][i]); } continue; }
            for (int i = 0; i < 28; i++) {                /* 44100 -> 22050: average pairs */
                acc += (pcm[0][i] + pcm[1][i]) / 2;
                if (++half == 2) { put((int)(acc / 2)); acc = 0; half = 0; }
            }
        }
    if (g_full) { g_n /= 2; int r = write_wav_st(out); return r; }
    return write_wav(out, 22050);
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "mp3")) return do_mp3(argv[2], argv[3]);
    if (argc == 6 && !strcmp(argv[1], "agfull")) { g_full = 1; return do_ag(argv[2], _atoi64(argv[3]), atol(argv[4]), argv[5]); }
    if (argc == 6 && !strcmp(argv[1], "ag")) return do_ag(argv[2], _atoi64(argv[3]), atol(argv[4]), argv[5]);
    fprintf(stderr, "usage: towav mp3 in out | towav ag SOUND.DAT offset size out\n"); return 1;
}
