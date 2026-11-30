/*
 * voice.c: spoken announcements. An utterance is a list of clip names; the
 * clips are WAV files (PCM, 16 bit, mono, all at one sample rate) in the
 * voice\ folder next to the exe, rendered on the host by mkvoice.sh. They
 * are joined into one buffer and played through waveOut on a thread of
 * their own, one utterance at a time.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nav.h"
#include <mmsystem.h>

#define NQ 4
static utter_t g_q[NQ];
static int g_qn;
static CRITICAL_SECTION g_lock;
static HANDLE g_wake;
static int g_rate;

typedef struct { char name[20]; short *pcm; int samples; } clip_t;
static clip_t g_clips[64];
static int g_nclips;

static clip_t *load_clip(const char *name)
{
    wchar_t path[MAX_PATH];
    HANDLE h;
    DWORD size, n = 0;
    unsigned char *d;
    clip_t *c;
    for (int i = 0; i < g_nclips; i++)
        if (!strcmp(g_clips[i].name, name)) return &g_clips[i];
    if (g_nclips == 64) return NULL;
    wsprintfW(path, L"%svoice\\%hs.wav", cfg.dir, name);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    size = GetFileSize(h, NULL);
    d = malloc(size);
    if (d) ReadFile(h, d, size, &n, NULL);
    CloseHandle(h);
    if (!d || n != size || size < 44 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) { free(d); return NULL; }
    c = &g_clips[g_nclips];
    c->pcm = NULL;
    for (DWORD off = 12; off + 8 <= size; ) {
        DWORD len = d[off + 4] | (d[off + 5] << 8) | (d[off + 6] << 16) | ((DWORD) d[off + 7] << 24);
        if (!memcmp(d + off, "fmt ", 4) && len >= 16) {
            int fmt = d[off + 8] | (d[off + 9] << 8), ch = d[off + 10], bits = d[off + 22];
            int rate = d[off + 12] | (d[off + 13] << 8) | (d[off + 14] << 16);
            if (fmt != 1 || ch != 1 || bits != 16 || (g_rate && rate != g_rate)) break;
            g_rate = rate;
        } else if (!memcmp(d + off, "data", 4) && g_rate) {
            if (off + 8 + len > size) len = size - off - 8;
            c->samples = (int) (len / 2);
            c->pcm = malloc(len);
            if (c->pcm) memcpy(c->pcm, d + off + 8, len);
            break;
        }
        off += 8 + len + (len & 1);
    }
    free(d);
    if (!c->pcm) return NULL;
    strncpy(c->name, name, sizeof c->name - 1);
    g_nclips++;
    return c;
}

static void dump_wav(const short *pcm, int samples)
{
    wchar_t path[MAX_PATH];
    FILE *f;
    unsigned int v;
    unsigned short s;
    wsprintfW(path, L"%svoice_last.wav", cfg.dir);
    f = _wfopen(path, L"wb");
    if (!f) return;
    fwrite("RIFF", 1, 4, f); v = 36 + samples * 2; fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
    s = 1; fwrite(&s, 2, 1, f); fwrite(&s, 2, 1, f);
    v = g_rate; fwrite(&v, 4, 1, f); v = g_rate * 2; fwrite(&v, 4, 1, f);
    s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); v = samples * 2; fwrite(&v, 4, 1, f);
    fwrite(pcm, 2, samples, f);
    fclose(f);
}

static void play(const utter_t *u)
{
    clip_t *cl[MAX_CLIPS];
    int n = 0, total = 0, gap, pos = 0;
    short *pcm;
    static int no_device_logged;
    for (int i = 0; i < u->nclips; i++) {
        clip_t *c = load_clip(u->clip[i]);
        if (c) { cl[n++] = c; total += c->samples; }
        else nlog("voice: clip '%s' missing", u->clip[i]);
    }
    if (!n) return;
    gap = g_rate * 6 / 100;                 /* 60 ms between clips */
    total += gap * (n - 1) + g_rate / 10;
    pcm = calloc(total, 2);
    if (!pcm) return;
    for (int i = 0; i < n; i++) {
        memcpy(pcm + pos, cl[i]->pcm, cl[i]->samples * 2);
        pos += cl[i]->samples + gap;
    }
    if (cfg.voice_dump) dump_wav(pcm, total);
    {
        WAVEFORMATEX wf;
        HWAVEOUT wo;
        WAVEHDR hdr;
        HANDLE done = CreateEventW(NULL, FALSE, FALSE, NULL);
        MMRESULT mr;
        memset(&wf, 0, sizeof wf);
        wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 1; wf.nSamplesPerSec = g_rate;
        wf.wBitsPerSample = 16; wf.nBlockAlign = 2; wf.nAvgBytesPerSec = g_rate * 2;
        mr = waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR) done, 0, CALLBACK_EVENT);
        if (mr == MMSYSERR_NOERROR) {
            memset(&hdr, 0, sizeof hdr);
            hdr.lpData = (LPSTR) pcm; hdr.dwBufferLength = total * 2;
            waveOutPrepareHeader(wo, &hdr, sizeof hdr);
            waveOutWrite(wo, &hdr, sizeof hdr);
            for (int waited = 0; !(hdr.dwFlags & WHDR_DONE) && waited < 30000; waited += 100)
                WaitForSingleObject(done, 100);
            waveOutReset(wo);
            waveOutUnprepareHeader(wo, &hdr, sizeof hdr);
            waveOutClose(wo);
        } else if (!no_device_logged++) {
            nlog("voice: no audio output (waveOutOpen error %u, %u devices)", mr, waveOutGetNumDevs());
        }
        CloseHandle(done);
    }
    free(pcm);
}

static DWORD WINAPI speaker(LPVOID arg)
{
    int claimed = 0;
    (void) arg;
    for (;;) {
        utter_t u;
        int have = 0;
        EnterCriticalSection(&g_lock);
        if (g_qn) {
            u = g_q[0];
            memmove(&g_q[0], &g_q[1], (--g_qn) * sizeof(utter_t));
            have = 1;
        }
        LeaveCriticalSection(&g_lock);
        if (have) {
            /* announce the sound and give the radio a moment to switch */
            if (!claimed && cfg.audio_claim > 0) { appcom_sound(0); claimed = 1; Sleep(300); }
            play(&u);
        } else if (claimed) {
            /* give the channel back after a second of silence */
            if (WaitForSingleObject(g_wake, 1000) == WAIT_TIMEOUT) { appcom_sound(1); claimed = 0; }
        } else WaitForSingleObject(g_wake, INFINITE);
    }
    return 0;
}

void voice_say(const utter_t *u)
{
    nlog("say: %s", u->text);
    if (!cfg.voice || !u->nclips) return;
    EnterCriticalSection(&g_lock);
    if (g_qn == NQ) memmove(&g_q[0], &g_q[1], (--g_qn) * sizeof(utter_t));   /* drop the oldest */
    g_q[g_qn++] = *u;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_wake);
}

void voice_say_clip(const char *clip)
{
    utter_t u;
    memset(&u, 0, sizeof u);
    u.nclips = 1;
    strncpy(u.clip[0], clip, sizeof u.clip[0] - 1);
    for (int i = 0; voice_clips[i][0]; i++)
        if (!strcmp(voice_clips[i][0], clip)) strncpy(u.text, voice_clips[i][1], sizeof u.text - 1);
    voice_say(&u);
}

void voice_init(void)
{
    InitializeCriticalSection(&g_lock);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, speaker, NULL, 0, NULL));
}
