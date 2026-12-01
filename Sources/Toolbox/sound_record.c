/*
 * The record sound backend (--sound record:FILE): what the Sound Manager
 * and the music players give the host, written to a file a line each and
 * played nowhere, so a headless run has a host to hear its sound (the
 * channels then keep what the host has not played, and a resumed run
 * gives it again), and two runs can be compared.  Each line starts with
 * the machine's time in microseconds:
 *
 *   T pcm ID FRAMES CHANNELS RATE VOLUME HASH   16-bit samples (FNV-1a)
 *   T stop ID
 *   T midi ID N DELAY:STATUS:DATA1:DATA2 ...    N messages
 *   T silence ID                                 a synthesizer's notes off
 *   T hibernated                                 the snapshot was written
 *   T resumed                                    this process put one back
 *
 * The wav backend (--sound wav:FILE) mixes the sampled sound instead into
 * a 44.1 kHz stereo WAV file written as the process exits, from the
 * machine's time 0: each channel's sound plays where it was given or
 * where the channel's sound before it ends, whichever is later, at its
 * volume, and a stop cuts the channel off there.  Music (MIDI) isn't in it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bbmem.h"
#include "machine.h"
#include "tb_internal.h"

BB_HOST static FILE *out;

#define WAV_RATE 44100.0
#define WAV_CHANNELS 8
#define WAV_MAX_FRAMES (44100u * 60u * 30u) /* half an hour */

/* A channel's mix (stereo floats from time 0) and where its sound ends. */
typedef struct {
    int id;
    float *pcm;
    uint32_t cap, end;
} wav_track;

BB_HOST static char *wav_path;
BB_HOST static wav_track wav_tracks[WAV_CHANNELS];
BB_HOST static int wav_ntracks;

static unsigned long long micros(void) { return (unsigned long long)(machine_time_ns() / 1000u); }

static uint32_t wav_now(void) { return (uint32_t)((double)machine_time_ns() * WAV_RATE / 1e9); }

static wav_track *wav_track_of(int id)
{
    for (int i = 0; i < wav_ntracks; i++)
        if (wav_tracks[i].id == id)
            return &wav_tracks[i];
    if (wav_ntracks == WAV_CHANNELS)
        return NULL;
    wav_track *t = &wav_tracks[wav_ntracks++];
    memset(t, 0, sizeof *t);
    t->id = id;
    return t;
}

static void wav_pcm(int id, const int16_t *pcm, int frames, int channels, double rate, float volume)
{
    wav_track *t = wav_track_of(id);
    if (!t)
        return;
    uint32_t now = wav_now();
    if (!pcm) {
        if (t->end > now) /* what was queued past now isn't heard */
            memset(t->pcm + 2 * (size_t)now, 0, (size_t)(t->end - now) * 2 * sizeof *t->pcm);
        t->end = now < t->end ? now : t->end;
        return;
    }
    if (frames <= 0 || rate <= 0 || channels < 1)
        return;
    uint32_t at = now > t->end ? now : t->end;
    double step = rate / WAV_RATE;
    uint64_t n = (uint64_t)((double)frames / step);
    if (at >= WAV_MAX_FRAMES)
        return;
    if (at + n > WAV_MAX_FRAMES)
        n = WAV_MAX_FRAMES - at;
    if (at + n > t->cap) {
        uint32_t cap = t->cap ? t->cap : 44100;
        while (cap < at + n)
            cap = cap > WAV_MAX_FRAMES / 2 ? WAV_MAX_FRAMES : cap * 2;
        float *g = bb_host_realloc(t->pcm, (size_t)cap * 2 * sizeof *g);
        if (!g)
            return;
        memset(g + 2 * (size_t)t->cap, 0, (size_t)(cap - t->cap) * 2 * sizeof *g);
        t->pcm = g;
        t->cap = cap;
    }
    for (uint64_t i = 0; i < n; i++) {
        double x = (double)i * step;
        int k = (int)x, k1 = k + 1 < frames ? k + 1 : k;
        float u = (float)(x - k);
        for (int c = 0; c < 2; c++) {
            int ch = c < channels ? c : 0;
            float a = pcm[k * channels + ch], b = pcm[k1 * channels + ch];
            t->pcm[2 * (at + i) + (uint64_t)c] = (a + (b - a) * u) / 32768.0f * volume;
        }
    }
    t->end = at + (uint32_t)n;
}

static void put32(FILE *f, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    fwrite(b, 1, 4, f);
}

static void put16(FILE *f, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    fwrite(b, 1, 2, f);
}

/* At exit (or when asked): the channels mixed into the file. */
bool machine_sound_wav_write(void)
{
    FILE *f = wav_path ? fopen(wav_path, "wb") : NULL;
    if (!f)
        return false;
    uint32_t len = 0;
    for (int i = 0; i < wav_ntracks; i++)
        len = wav_tracks[i].end > len ? wav_tracks[i].end : len;
    fwrite("RIFF", 1, 4, f);
    put32(f, 36 + len * 4);
    fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16);
    put16(f, 1);
    put16(f, 2);
    put32(f, (uint32_t)WAV_RATE);
    put32(f, (uint32_t)WAV_RATE * 4);
    put16(f, 4);
    put16(f, 16);
    fwrite("data", 1, 4, f);
    put32(f, len * 4);
    for (uint32_t i = 0; i < len * 2; i++) {
        float x = 0;
        for (int k = 0; k < wav_ntracks; k++)
            if (i < 2 * wav_tracks[k].end)
                x += wav_tracks[k].pcm[i];
        x *= 32767.0f;
        put16(f, (uint16_t)(int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x));
    }
    return !fclose(f);
}

static void wav_write(void) { (void)machine_sound_wav_write(); }

static void wav_clear(void)
{
    for (int i = 0; i < wav_ntracks; i++)
        bb_host_free(wav_tracks[i].pcm);
    wav_ntracks = 0;
}

static void record_pcm(int id, const int16_t *pcm, int frames, int channels, double rate, float volume, void *ctx)
{
    (void)ctx;
    if (wav_path)
        wav_pcm(id, pcm, frames, channels, rate, volume);
    if (!out)
        return;
    if (!pcm) {
        fprintf(out, "%llu stop %d\n", micros(), id);
        return;
    }
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < (size_t)frames * (size_t)channels; i++) {
        h = (h ^ (uint8_t)pcm[i]) * 16777619u;
        h = (h ^ (uint8_t)((uint16_t)pcm[i] >> 8)) * 16777619u;
    }
    fprintf(out, "%llu pcm %d %d %d %.1f %.4f %08x\n", micros(), id, frames, channels, rate, volume, h);
}

static void record_midi(int id, const machine_midi_event *events, int n, void *ctx)
{
    (void)ctx;
    if (!out)
        return;
    if (!n) {
        fprintf(out, "%llu silence %d\n", micros(), id);
        return;
    }
    fprintf(out, "%llu midi %d %d", micros(), id, n);
    for (int i = 0; i < n; i++)
        fprintf(out, " %d:%02x:%02x:%02x", events[i].delay_ms, events[i].status, events[i].data1, events[i].data2);
    fputc('\n', out);
}

bool machine_set_sound_record(const char *path)
{
    if (out && out != stderr)
        fclose(out);
    out = !strcmp(path, "-") ? stderr : fopen(path, "w");
    if (!out)
        return false;
    setvbuf(out, NULL, _IOLBF, 0);
    machine_set_sound_handler(record_pcm, NULL);
    machine_set_midi_handler(record_midi, NULL);
    return true;
}

bool machine_set_sound_wav(const char *path)
{
    if (!path) { /* off: nothing written at exit */
        wav_clear();
        bb_host_free(wav_path);
        wav_path = NULL;
        return true;
    }
    FILE *f = fopen(path, "wb"); /* writable: say so now, not at exit */
    if (!f)
        return false;
    fclose(f);
    wav_clear();
    bool first = !wav_path;
    bb_host_free(wav_path);
    size_t n = strlen(path) + 1;
    wav_path = bb_host_malloc(n);
    if (wav_path)
        memcpy(wav_path, path, n);
    if (!wav_path)
        return false;
    if (first)
        atexit(wav_write);
    machine_set_sound_handler(record_pcm, NULL);
    machine_set_midi_handler(record_midi, NULL);
    return true;
}

void sound_record_note(const char *what)
{
    if (out)
        fprintf(out, "%llu %s\n", micros(), what);
}
