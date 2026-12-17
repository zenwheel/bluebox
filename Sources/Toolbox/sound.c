/*
 * Sound Manager.
 *
 * Each channel keeps its command queue here and plays sampled sound and
 * notes through the host (machine_set_sound_handler).  The queue is paced
 * by wall-clock time: a command that plays sound keeps the channel busy
 * for the sound's length, and later commands (callbacks included) run at
 * the next safe point after that — the Event Manager calls, TickCount and
 * SystemTask — much as interrupt-time completion did.  Without a host the
 * timing is the same and nothing is heard, except that waiting for a sound
 * to finish (synchronous play, disposing of a channel) doesn't wait.
 *
 * Supported: 'snd ' formats 1 and 2; standard and extended sound headers
 * (8-bit unsigned and 16-bit signed, mono and stereo); compressed headers
 * in IMA 4:1 and the uncompressed 'twos'/'sowt'/'raw ' formats; square-wave
 * and wave-table notes; SysBeep.  MACE 3:1 and 6:1 decode through the
 * MACE target (FFmpeg's decoder, LGPL).  A program's modifier routines
 * (SndAddModifier) see each command before the synthesizer.  The output
 * device's settings (SndGetInfo, GetSoundOutputInfo) are kept here; its
 * volume and mute apply to all that plays.
 */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "machine.h"
#include "mace_decoder.h"
#include "qt_codec.h"
#include "qt_tune.h"
#include "tb_internal.h"
#include "trap.h"

void machine_advance_ticks(void);

enum {
    nullCmd = 0, initCmd = 1, freeCmd = 2, quietCmd = 3, flushCmd = 4, reInitCmd = 5, waitCmd = 10, pauseCmd = 11, resumeCmd = 12,
    callBackCmd = 13, syncCmd = 14, requestNextCmd = 21, availableCmd = 24, versionCmd = 25, totalLoadCmd = 26, loadCmd = 27,
    freqDurationCmd = 40, restCmd = 41, freqCmd = 42, ampCmd = 43, timbreCmd = 44, getAmpCmd = 45, volumeCmd = 46,
    getVolumeCmd = 47, waveTableCmd = 60, soundCmd = 80, bufferCmd = 81, rateCmd = 82, continueCmd = 83,
    doubleBufferCmd = 84, getRateCmd = 85, rateMultiplierCmd = 86, getRateMultiplierCmd = 87, sizeCmd = 90,
    convertCmd = 91,
    getClockComponentCmd = 51,
    filePlayDoneCmd = 0x7FF0, /* ours: SndStartFilePlay's sound has finished */
};
enum { dataPointerFlag = 0x8000 };
enum { squareWaveSynth = 1, waveTableSynth = 3, sampledSynth = 5 };
enum {
    badChannel = -205, queueFull = -203, resProblem = -204, badFormat = -206, notEnoughHardwareErr = -201,
    siInvalidSampleRate = -225, siInvalidSampleSize = -226, siUnknownInfoType = -231,
};

#define MAX_CHANNELS 32
#define QUEUE_LEN 128
#define HEARD_MAX 6                  /* sounds a channel has given the host and it may not have played yet */
#define HEARD_MAX_SAMPLES (8u << 20) /* a longer one is not kept (a gap after resuming instead) */

typedef struct {
    uint16_t cmd;
    int16_t p1;
    int32_t p2;
} sndcmd;

/* A sound given to the host, kept until the machine's clock says it has
 * played: a resumed process gives the host the rest of it again (its
 * host, in the process that hibernated, had it queued). */
typedef struct {
    int16_t *pcm;        /* interleaved */
    uint32_t frames;
    int nch;
    double rate;         /* as played, the rate multiplier applied */
    float volume;
    uint64_t start_ns, end_ns;
} heard_sound;

typedef struct {
    gaddr chan;          /* guest SndChannel */
    int id;              /* for the host */
    bool owned;          /* allocated by us (nil passed to SndNewChannel / SndPlay) */
    sndcmd q[QUEUE_LEN];
    int head, tail;
    uint64_t busy_until; /* ns: the channel is playing until then */
    bool paused;
    int16_t amp;         /* 0..255 */
    uint32_t volume;     /* left in low word, right in high, 0x0100 = full */
    uint8_t wave[512];
    bool has_wave;
    gaddr sound_header;  /* the last sound, for freq/note commands on sampled channels */
    gaddr db;            /* our copy of SndPlayDoubleBuffer's header while it plays */
    int db_index;        /* the buffer to play next */
    gaddr file_buffer;   /* SndStartFilePlay: the sound read from a file */
    gaddr file_completion;
    bool file_playing;
    uint64_t file_start, file_end; /* ns: when the file's sound plays, for SndChannelStatus */
    int32_t init;        /* SndNewChannel's initialization options (scChannelAttributes) */
    uint32_t rate_mult;  /* rateMultiplierCmd's UnsignedFixed, 0x00010000 = as recorded */
    bool sustained;      /* freqCmd's tone is sounding: it gives way to the next sound */
    heard_sound heard[HEARD_MAX]; /* oldest first */
    int nheard;
    /* A synchronous call that gave up waiting for a drain (made again when
     * the machine goes on, it only waits): SndPlay's handle or
     * SndStartFilePlay's file, the handle's state, the result. */
    uint8_t resume_kind;
    uint32_t resume_key;
    int8_t resume_state;
    int16_t resume_err;
} channel;
enum { RESUME_PLAY = 1, RESUME_FILE = 2 };

static channel chans[MAX_CHANNELS];
static int next_id = 1;
/* The slots that may hold a channel, or what one played (tb_internal.h):
 * the pumps look through no more. */
BB_HOST static scan_top chans_top;
static int chans_in_use(void) { return scan_top_of(&chans_top, MAX_CHANNELS); }
BB_HOST static machine_sound_fn sound_fn;
BB_HOST static void *sound_ctx;
static uint16_t beep_state = 1;
static uint32_t beep_volume = 0x01000100;

/* The sound output device, as its component's GetInfo and SetInfo see it:
 * what a program reads back is what it set, and the volume and mute
 * apply to everything played, as the hardware's did.  The format is only
 * reported; the host mixes whatever is played to its own. */
static struct {
    uint32_t rate;     /* UnsignedFixed */
    int16_t size;      /* bits */
    int16_t channels;
    uint32_t quality;
    uint32_t volume;   /* left in low word, right in high, 0x0100 = full */
    bool hardware_mute;
    bool speaker_mute;
} out;

/* SoundSprocket's filter on a channel (siSSpSpeakerSetup '3dst',
 * siSSpLocalization '3dif'): the speakers, and the gains a localized
 * source is heard with on the left and right, from its direction and
 * distance.  Host-side, not saved: a program sets them again as its
 * sources move, and after a resume they play unplaced until it does. */
typedef struct {
    bool localized;
    uint32_t speakers; /* kSSpSpeakerKind_Stereo, Mono, Headphones */
    float left, right;
} ssp_channel;
BB_HOST static ssp_channel ssp[MAX_CHANNELS];

static void output_reset(void)
{
    out.rate = 0xAC440000u; /* 44100 Hz */
    out.size = 16;
    out.channels = 2;
    out.quality = 4; /* the best interpolation */
    out.volume = 0x01000100;
    out.hardware_mute = out.speaker_mute = false;
}

/* The device's share of every channel's loudness, 1.0 at full volume. */
static float output_gain(void)
{
    if (!out.rate)
        output_reset();
    if (out.hardware_mute || out.speaker_mute)
        return 0.0f;
    return (float)((out.volume & 0xFFFF) + (out.volume >> 16)) / 2.0f / 256.0f;
}

/* BLUEBOX_SILENT_SOUND: a host that hears nothing but reads every sample,
 * so headless runs (the corpus walk) go down the same paths a windowed
 * run's sound does; with no handler, sound stops short of the host. */
static void silent_sound(int id, const int16_t *pcm, int frames, int nch, double rate, float volume, void *ctx)
{
    (void)id, (void)rate, (void)volume, (void)ctx;
    if (!pcm)
        return;
    volatile int32_t sum = 0; /* volatile: every sample is really read */
    for (long i = 0; i < (long)frames * nch; i++)
        sum += pcm[i];
}

void machine_set_sound_handler(machine_sound_fn fn, void *ctx)
{
    sound_fn = fn;
    sound_ctx = ctx;
}

static uint64_t now_ns(void) { return machine_time_ns(); }

/* When the sound pump next has something to do (machine ns), worked out
 * at the end of each pump from what is playing and queued; until then a
 * pump (at every TickCount, event call and interrupt) returns at once.
 * Whatever may give it work sooner (a call on a channel, a sound to the
 * host, the Sound Driver, a resume or restore) sets it back to 0, as does
 * the clock going back.  UINT64_MAX: nothing waits on the clock. */
BB_HOST static uint64_t pump_due, pump_at;

void sound_pump_wake(void) { pump_due = 0; }

static channel *find(gaddr chan)
{
    sound_pump_wake(); /* a call on the channel: what it waits for may change */
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (chans[i].chan == chan && chan)
            return &chans[i];
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* What the host has not played yet, for a resumed process */

static void heard_clear(channel *c)
{
    for (int i = 0; i < c->nheard; i++)
        bb_free(c->heard[i].pcm);
    c->nheard = 0;
}

/* Forget what has played by `now`. */
static void heard_trim(channel *c, uint64_t now)
{
    int k = 0;
    while (k < c->nheard && c->heard[k].end_ns <= now)
        bb_free(c->heard[k++].pcm);
    if (k) {
        memmove(&c->heard[0], &c->heard[k], sizeof c->heard[0] * (size_t)(c->nheard - k));
        c->nheard -= k;
    }
}

/* Kept only while a host hears it: headless, nothing is queued anywhere. */
static void heard_keep(channel *c, const int16_t *pcm, int frames, int nch, double rate, float volume, uint64_t start,
                       uint64_t end)
{
    heard_trim(c, now_ns());
    size_t n = (size_t)frames * (size_t)nch;
    if (n > HEARD_MAX_SAMPLES)
        return;
    if (c->nheard == HEARD_MAX) { /* the oldest goes: a gap, if it had not played */
        bb_free(c->heard[0].pcm);
        memmove(&c->heard[0], &c->heard[1], sizeof c->heard[0] * (HEARD_MAX - 1));
        c->nheard--;
    }
    int16_t *copy = bb_malloc(sizeof *copy * n, BB_BYTES);
    if (!copy)
        return;
    memcpy(copy, pcm, sizeof *copy * n);
    c->heard[c->nheard++] = (heard_sound){ copy, (uint32_t)frames, nch, rate, volume, start, end };
}

static channel *add(gaddr chan, bool owned)
{
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (!chans[i].chan) {
            heard_clear(&chans[i]);
            memset(&chans[i], 0, sizeof chans[i]);
            chans[i].chan = chan;
            chans[i].owned = owned;
            chans[i].id = next_id++;
            chans[i].amp = 255;
            chans[i].volume = 0x01000100;
            chans[i].rate_mult = 0x00010000;
            memset(&ssp[i], 0, sizeof ssp[i]);
            scan_top_use(&chans_top, i, MAX_CHANNELS);
            sound_pump_wake();
            return &chans[i];
        }
    return NULL;
}

/* ---------------------------------------------------------------------- */
/* Output */

static void stop_host(channel *c);
static void sound_replay_due(void);

/* A localized channel's sound as stereo with its left and right gains
 * (malloc'd; NULL when it plays as it is). */
static int16_t *ssp_place(channel *c, const int16_t *pcm, int frames, int *nch)
{
    /* The Sound Driver's channel (sd_chan) is not one of chans and is never
     * localized: indexing ssp by it read far outside the array. */
    if (c < chans || c >= chans + MAX_CHANNELS)
        return NULL;
    int i = (int)(c - chans);
    if (!ssp[i].localized || (ssp[i].left == 1 && ssp[i].right == 1) || (*nch != 1 && *nch != 2))
        return NULL;
    int16_t *o = bb_malloc((size_t)frames * 2 * sizeof *o, BB_BYTES);
    if (!o)
        return NULL;
    for (int f = 0; f < frames; f++) {
        float l = pcm[f * *nch], r = pcm[f * *nch + *nch - 1];
        o[2 * f] = (int16_t)lrintf(l * ssp[i].left);
        o[2 * f + 1] = (int16_t)lrintf(r * ssp[i].right);
    }
    *nch = 2;
    return o;
}

/* Sound to the host's handler.  The host's mixer (AVAudioEngine) refuses a
 * player at more than 64 times its output's rate with an exception, the
 * process gone: a rate multiplier of 128 on a 22 kHz sound was enough.  A
 * sound faster than any real rate goes at a fraction of it, k frames
 * averaged into one, as long as it was. */
#define HOST_RATE_MAX 192000.0

static void to_host(int id, const int16_t *pcm, int frames, int nch, double rate, float volume)
{
    if (!sound_fn || !pcm || frames <= 0 || nch < 1 || !(rate > 0) || !isfinite(rate))
        return;
    if (rate <= HOST_RATE_MAX) {
        sound_fn(id, pcm, frames, nch, rate, volume, sound_ctx);
        return;
    }
    double k = ceil(rate / HOST_RATE_MAX);
    int n = (int)(frames / k);
    int16_t *o = n > 0 ? bb_malloc((size_t)n * (size_t)nch * sizeof *o, BB_BYTES) : NULL;
    if (!o)
        return;
    int step = (int)k;
    for (int f = 0; f < n; f++)
        for (int ch = 0; ch < nch; ch++) {
            int64_t sum = 0;
            for (int j = 0; j < step; j++)
                sum += pcm[((size_t)f * (size_t)step + (size_t)j) * (size_t)nch + (size_t)ch];
            o[(size_t)f * (size_t)nch + (size_t)ch] = (int16_t)(sum / step);
        }
    sound_fn(id, o, n, nch, rate / k, volume, sound_ctx);
    bb_free(o);
}

static void emit(channel *c, const int16_t *pcm, int frames, int nch, double rate)
{
    if (frames <= 0 || rate <= 0)
        return;
    /* rateMultiplierCmd plays everything faster or slower, pitch and all. */
    if (c->rate_mult)
        rate *= (double)c->rate_mult / 65536.0;
    if (c->sustained) {
        c->sustained = false;
        stop_host(c);
    }
    sound_replay_due();
    sound_pump_wake(); /* the channel's time, and what the host has to hear */
    uint64_t start = c->busy_until > now_ns() ? c->busy_until : now_ns();
    c->busy_until = start + (uint64_t)((double)frames / rate * 1e9);
    if (sound_fn) {
        float vol = (float)((c->volume & 0xFFFF) + (c->volume >> 16)) / 2.0f / 256.0f * (float)c->amp / 255.0f *
                    output_gain();
        int16_t *placed = ssp_place(c, pcm, frames, &nch);
        if (placed)
            pcm = placed;
        heard_keep(c, pcm, frames, nch, rate, vol, start, c->busy_until);
        to_host(c->id, pcm, frames, nch, rate, vol);
        bb_free(placed);
    }
}

BB_HOST static machine_midi_fn midi_fn;
BB_HOST static void *midi_ctx;

void machine_set_midi_handler(machine_midi_fn fn, void *ctx)
{
    midi_fn = fn;
    midi_ctx = ctx;
}

/* BLUEBOX_SILENT_SOUND's synthesizer: reads every event as the host's
 * would and plays nothing (see silent_sound). */
static void silent_midi(int id, const machine_midi_event *events, int n, void *ctx)
{
    (void)id, (void)ctx;
    volatile uint32_t sum = 0;
    for (int i = 0; i < n; i++)
        sum += events[i].delay_ms + events[i].status + events[i].data1 + events[i].data2;
}

/* What each of the host's synthesizers has been told that lasts: its
 * channels' programs, controllers and pitch bends, and the notes sounding.
 * A resumed process's synthesizers are new (the old ones were in the
 * process that hibernated), and are told it all again before anything
 * else, so a tune goes on with its instruments and its held notes.  Kept
 * headless too (it is small, and a snapshot taken headless may be resumed
 * with a host).  A message sent ahead with a delay counts from when it is
 * sent. */
#define MAX_SYNTHS 32
#define FIRST_MODE_CONTROLLER 120 /* 120 to 127 are actions, not settings */
typedef struct {
    int32_t id;
    uint32_t used;                /* when last sent to, for the table's oldest */
    uint16_t programs, bends;     /* a bit a channel: set */
    uint8_t program[16];
    uint16_t bend[16];
    uint8_t ctl[16][FIRST_MODE_CONTROLLER];
    uint8_t ctl_set[16][FIRST_MODE_CONTROLLER / 8];
    uint8_t held[16][128];        /* a sounding note's velocity, 0 for none */
} synth_state;
static synth_state *synths[MAX_SYNTHS];
static uint32_t synth_clock;

static synth_state *synth_of(int id)
{
    int free_at = -1, oldest = 0;
    for (int i = 0; i < MAX_SYNTHS; i++) {
        if (synths[i] && synths[i]->id == id) {
            synths[i]->used = ++synth_clock;
            return synths[i];
        }
        if (!synths[i] && free_at < 0)
            free_at = i;
        if (synths[i] && synths[oldest] && synths[i]->used < synths[oldest]->used)
            oldest = i;
    }
    int i = free_at >= 0 ? free_at : oldest;
    if (!synths[i])
        synths[i] = bb_malloc(sizeof *synths[i], BB_BYTES);
    if (!synths[i])
        return NULL;
    memset(synths[i], 0, sizeof *synths[i]);
    synths[i]->id = id;
    synths[i]->used = ++synth_clock;
    return synths[i];
}

static void synth_note(synth_state *s, const machine_midi_event *e)
{
    int ch = e->status & 15, kind = e->status & 0xF0;
    uint8_t d1 = e->data1 & 127, d2 = e->data2 & 127;
    switch (kind) {
    case 0x80: s->held[ch][d1] = 0; break;
    case 0x90: s->held[ch][d1] = d2; break; /* velocity 0 is a note off */
    case 0xB0:
        if (d1 < FIRST_MODE_CONTROLLER) {
            s->ctl[ch][d1] = d2;
            s->ctl_set[ch][d1 / 8] |= (uint8_t)(1u << (d1 % 8));
        } else if (d1 == 120 || d1 >= 123) { /* all sound off, all notes off, the modes (which end notes) */
            memset(s->held[ch], 0, sizeof s->held[ch]);
        } else if (d1 == 121) { /* reset all controllers */
            memset(s->ctl_set[ch], 0, sizeof s->ctl_set[ch]);
            s->bends &= (uint16_t)~(1u << ch);
        }
        break;
    case 0xC0:
        s->program[ch] = d1;
        s->programs |= (uint16_t)(1u << ch);
        break;
    case 0xE0:
        s->bend[ch] = (uint16_t)(d1 | d2 << 7);
        s->bends |= (uint16_t)(1u << ch);
        break;
    default: break; /* aftertouch passes */
    }
}

/* The host's synthesizer takes channel messages with data of seven bits:
 * Apple's DLS synthesizer ends the process (an assertion) at a program
 * change past 127, which a program's own MIDI (NASendMIDI) can make.  The
 * rest are dropped and the data masked, as the synth_state keeps them. */
static int midi_for_host(const machine_midi_event *in, int n, machine_midi_event *out)
{
    int k = 0;
    for (int i = 0; i < n; i++)
        if (in[i].status >= 0x80 && in[i].status < 0xF0)
            out[k++] = (machine_midi_event){ in[i].delay_ms, in[i].status, in[i].data1 & 127, in[i].data2 & 127 };
    return k;
}

void sound_host_midi(int id, const machine_midi_event *events, int n)
{
    sound_replay_due();
    synth_state *s = synth_of(id);
    if (s && !n) /* silenced: all notes off */
        memset(s->held, 0, sizeof s->held);
    for (int i = 0; s && i < n; i++)
        synth_note(s, &events[i]);
    if (!midi_fn)
        return;
    if (!n) {
        midi_fn(id, events, 0, midi_ctx);
        return;
    }
    machine_midi_event local[128];
    machine_midi_event *ev = n <= 128 ? local : bb_malloc(sizeof *ev * (size_t)n, BB_TAG(machine_midi_event));
    if (!ev)
        return;
    int k = midi_for_host(events, n, ev);
    if (k)
        midi_fn(id, ev, k, midi_ctx);
    if (ev != local)
        bb_free(ev);
}

/* A new synthesizer told what the old one had been, a channel at a time:
 * the bank, the program, the other controllers, the bend, the notes. */
static void synth_replay(const synth_state *s)
{
    machine_midi_event ev[FIRST_MODE_CONTROLLER + 2 + 128];
    for (int ch = 0; ch < 16; ch++) {
        int k = 0;
        uint8_t st = (uint8_t)(0xB0 | ch);
#define CTL_SET(c) (s->ctl_set[ch][(c) / 8] & (1u << ((c) % 8)))
        if (CTL_SET(0))
            ev[k++] = (machine_midi_event){ 0, st, 0, s->ctl[ch][0] };
        if (CTL_SET(32))
            ev[k++] = (machine_midi_event){ 0, st, 32, s->ctl[ch][32] };
        if (s->programs & (1u << ch))
            ev[k++] = (machine_midi_event){ 0, (uint8_t)(0xC0 | ch), s->program[ch], 0 };
        for (int c = 1; c < FIRST_MODE_CONTROLLER; c++)
            if (c != 32 && CTL_SET(c))
                ev[k++] = (machine_midi_event){ 0, st, (uint8_t)c, s->ctl[ch][c] };
#undef CTL_SET
        if (s->bends & (1u << ch))
            ev[k++] = (machine_midi_event){ 0, (uint8_t)(0xE0 | ch), (uint8_t)(s->bend[ch] & 127),
                                            (uint8_t)(s->bend[ch] >> 7) };
        for (int note = 0; note < 128; note++)
            if (s->held[ch][note])
                ev[k++] = (machine_midi_event){ 0, (uint8_t)(0x90 | ch), (uint8_t)note, s->held[ch][note] };
        if (k && midi_fn)
            midi_fn(s->id, ev, k, midi_ctx);
    }
}

/* Sound for the host from elsewhere (movies), on channels of their own. */
void sound_host_pcm(int id, const int16_t *pcm, int frames, int nch, double rate, float volume)
{
    sound_replay_due();
    to_host(id, pcm, frames, nch, rate, volume * output_gain());
}

void sound_host_stop(int id)
{
    if (sound_fn)
        sound_fn(id, NULL, 0, 0, 0, 0, sound_ctx);
}

static void stop_host(channel *c)
{
    c->busy_until = 0;
    c->sustained = false;
    heard_clear(c);
    if (sound_fn)
        sound_fn(c->id, NULL, 0, 0, 0, 0, sound_ctx); /* NULL: stop */
}

/* A note: square wave, or the channel's wave table. */
static void play_note(channel *c, int note, double seconds)
{
    if (seconds <= 0)
        return;
    double freq = 440.0 * pow(2.0, (note - 69) / 12.0);
    double rate = 22254.5454;
    int frames = (int)(seconds * rate);
    int16_t *pcm = bb_malloc(sizeof *pcm * (size_t)(frames ? frames : 1), BB_BYTES);
    for (int i = 0; i < frames; i++) {
        double ph = fmod(i * freq / rate, 1.0);
        int v;
        if (c->has_wave)
            v = ((int)c->wave[(int)(ph * 512) & 511] - 128) * 192;
        else
            v = ph < 0.5 ? 6000 : -6000;
        /* Fade the edges to avoid clicks. */
        int edge = frames - i < 64 ? frames - i : i < 64 ? i : 64;
        pcm[i] = (int16_t)(v * edge / 64);
    }
    emit(c, pcm, frames, 1, rate);
    bb_free(pcm);
}

static double fixed_rate(uint32_t r) { return (double)r / 65536.0; }

/* IMA 4:1 ('ima4'): packets of 34 bytes per channel, a 2-byte header (the
 * predictor's top 9 bits and the step index) then 64 four-bit samples, low
 * nibble first; stereo packets alternate.  Tables from the IMA standard. */
static const int16_t ima_steps[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t ima_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

static int16_t *decode_ima4(gaddr data, uint32_t packets, int nch)
{
    uint32_t frames = packets * 64;
    int16_t *pcm = bb_malloc(sizeof *pcm * (frames * (uint32_t)nch ? frames * (uint32_t)nch : 1), BB_BYTES);
    for (uint32_t p = 0; p < packets; p++)
        for (int ch = 0; ch < nch; ch++) {
            gaddr pk = data + (p * (uint32_t)nch + (uint32_t)ch) * 34;
            uint16_t hdr = rd16(pk);
            int pred = (int16_t)(hdr & 0xFF80), index = hdr & 0x7F;
            if (index > 88)
                index = 88;
            for (int k = 0; k < 64; k++) {
                int nib = (rd8(pk + 2 + (uint32_t)(k / 2)) >> ((k & 1) * 4)) & 15;
                int step = ima_steps[index], diff = step >> 3;
                if (nib & 1)
                    diff += step >> 2;
                if (nib & 2)
                    diff += step >> 1;
                if (nib & 4)
                    diff += step;
                pred += (nib & 8) ? -diff : diff;
                pred = pred < -32768 ? -32768 : pred > 32767 ? 32767 : pred;
                index += ima_index[nib];
                index = index < 0 ? 0 : index > 88 ? 88 : index;
                pcm[(p * 64 + (uint32_t)k) * (uint32_t)nch + (uint32_t)ch] = (int16_t)pred;
            }
        }
    return pcm;
}

/* Decode a sound header (standard, extended or compressed) to 16-bit PCM
 * (malloc'd).  NULL with *frames 0 when it makes no sense; NULL with the
 * frames, channels and rate set when its format is one we can't decode.
 * *bits is the sound's own sample size. */
static int16_t *decode_header(gaddr h, uint32_t *frames_out, int *nch_out, double *rate_out, int *bits_out)
{
    gaddr data = rd32(h);
    uint8_t encode = rd8(h + 20);
    double rate = fixed_rate(rd32(h + 8));
    if (rate < 1000 || rate > 100000)
        rate = 22254.5454;
    *rate_out = rate;
    *frames_out = 0;
    *nch_out = 1;
    *bits_out = 16;
    if (encode == 0x00) { /* standard: 8-bit unsigned mono, length in bytes */
        uint32_t n = rd32(h + 4);
        if (!data)
            data = h + 22;
        if (n > 0x4000000)
            return NULL;
        int16_t *pcm = bb_malloc(sizeof *pcm * (n ? n : 1), BB_BYTES);
        for (uint32_t i = 0; i < n; i++)
            pcm[i] = (int16_t)(((int)rd8(data + i) - 128) << 8);
        *frames_out = n;
        *bits_out = 8;
        return pcm;
    }
    uint32_t nch = rd32(h + 4);
    uint32_t frames = rd32(h + 22);
    if (nch < 1 || nch > 2 || frames > 0x4000000)
        return NULL;
    *nch_out = (int)nch;
    if (encode == 0xFF) { /* extended */
        int bits = (int16_t)rd16(h + 48);
        if (!data)
            data = h + 64;
        uint32_t n = frames * nch;
        int16_t *pcm = bb_malloc(sizeof *pcm * (n ? n : 1), BB_BYTES);
        for (uint32_t i = 0; i < n; i++)
            pcm[i] = bits == 16 ? (int16_t)rd16(data + i * 2) : (int16_t)(((int)rd8(data + i) - 128) << 8);
        *frames_out = frames;
        *bits_out = bits == 16 ? 16 : 8;
        return pcm;
    }
    /* compressed (0xFE) */
    uint32_t format = rd32(h + 40);
    if (!data)
        data = h + 64;
    if (format == fourcc("ima4")) {
        if (frames > 0x100000)
            return NULL;
        *frames_out = frames * 64; /* frames counts packets */
        return decode_ima4(data, frames, (int)nch);
    }
    if (format == fourcc("twos") || format == fourcc("sowt") || format == fourcc("raw ") || format == fourcc("NONE")) {
        int bits = (int16_t)rd16(h + 62);
        uint32_t n = frames * nch;
        int16_t *pcm = bb_malloc(sizeof *pcm * (n ? n : 1), BB_BYTES);
        for (uint32_t i = 0; i < n; i++) {
            if (bits == 16)
                pcm[i] = format == fourcc("sowt") ? (int16_t)(rd8(data + i * 2) | rd8(data + i * 2 + 1) << 8)
                                                  : (int16_t)rd16(data + i * 2);
            else
                pcm[i] = format == fourcc("twos") ? (int16_t)((int8_t)rd8(data + i) << 8)
                                                  : (int16_t)(((int)rd8(data + i) - 128) << 8);
        }
        *frames_out = frames;
        *bits_out = bits == 16 ? 16 : 8;
        return pcm;
    }
    /* MACE 3:1 and 6:1 (compressionID 3 and 4, or the format): a frame is
     * a packet of 6 samples, 2 bytes (MACE 3) or 1 byte (MACE 6) per
     * channel. */
    int cid = (int16_t)rd16(h + 56);
    bool mace3 = cid == 3 || format == fourcc("MAC3"), mace6 = cid == 4 || format == fourcc("MAC6");
    if (mace3 || mace6) {
        uint32_t bytes = frames * (mace3 ? 2 : 1) * nch;
        uint8_t *in = bb_malloc(bytes ? bytes : 1, BB_BYTES);
        gget(in, data, bytes);
        size_t cap = (size_t)bytes * (mace3 ? 3 : 6) / nch + 6;
        int16_t *pcm = bb_calloc(cap * nch, sizeof *pcm, BB_BYTES);
        *frames_out = (uint32_t)mace_decode(in, bytes, (int)nch, mace3, pcm);
        bb_free(in);
        return pcm;
    }
    *frames_out = frames;
    return NULL;
}

/* Play a sound header. */
static void play_header(channel *c, gaddr h)
{
    c->sound_header = h;
    uint32_t frames;
    int nch, bits;
    double rate;
    int16_t *pcm = decode_header(h, &frames, &nch, &rate, &bits);
    /* Formats we can't decode keep their timing as silence. */
    if (!pcm && frames)
        pcm = bb_calloc((size_t)frames * (size_t)nch, sizeof *pcm, BB_BYTES);
    if (pcm)
        emit(c, pcm, (int)frames, nch, rate);
    bb_free(pcm);
}

/* ---------------------------------------------------------------------- */
/* Commands */

static sndcmd read_cmd(gaddr p)
{
    return (sndcmd){ rd16(p), (int16_t)rd16(p + 2), (int32_t)rd32(p + 4) };
}

static void call_at_interrupt(gaddr fn, uint32_t arg_bytes);

/* The double buffers' playing ends: our copy of their header goes. */
static void db_stop(channel *c)
{
    if (c->db)
        tb_DisposePtr(c->db);
    c->db = 0;
}

static void call_back(channel *c, sndcmd cmd)
{
    gaddr proc = rd32(c->chan + SndChannel_callBack_off);
    if (!proc)
        return;
    gaddr cp = mm_scratch_ptr(SndCommand_SIZEOF, true);
    wr16(cp, cmd.cmd);
    wr16(cp + 2, (uint16_t)cmd.p1);
    wr32(cp + 4, (uint32_t)cmd.p2);
    cpu_push32(g_cpu, c->chan);
    cpu_push32(g_cpu, cp);
    call_at_interrupt(proc, 8);
    tb_DisposePtr(cp);
}

/* Do one command now; returns false if it must wait for the channel. */
static void file_play_done(channel *c, bool call_completion);

static void exec(channel *c, sndcmd cmd, gaddr result_cmd)
{
    switch (cmd.cmd) {
    case quietCmd: stop_host(c); db_stop(c); break;
    case flushCmd: c->head = c->tail = 0; db_stop(c); break;
    case reInitCmd: break;
    case waitCmd: {
        uint64_t start = c->busy_until > now_ns() ? c->busy_until : now_ns();
        c->busy_until = start + (uint64_t)(uint16_t)cmd.p1 * 500000u; /* half-milliseconds */
        break;
    }
    case pauseCmd: c->paused = true; break;
    case resumeCmd: c->paused = false; break;
    case callBackCmd: call_back(c, cmd); break;
    case freqDurationCmd: {
        double secs = (uint16_t)cmd.p1 / 2000.0;
        int note = (int)(cmd.p2 & 0xFF);
        if (c->sound_header && !c->has_wave)
            play_header(c, c->sound_header);
        else
            play_note(c, note, secs);
        break;
    }
    /* A pitch with no duration: it sounds until the next sound or
     * quietCmd, and the commands after it run at once.  Taking a quarter
     * second of the channel each made MacMan, which sends one a frame for
     * its siren, fill the queue and then run at four frames a second,
     * waiting in SndDoCommand for room.  The host gets a few seconds of
     * the tone, cut off by whatever comes next. */
    case freqCmd: {
        uint64_t until = c->busy_until;
        play_note(c, (int)(cmd.p2 & 0xFF), 2.0);
        c->busy_until = until;
        c->sustained = true;
        break;
    }
    case restCmd: {
        uint64_t start = c->busy_until > now_ns() ? c->busy_until : now_ns();
        c->busy_until = start + (uint64_t)(uint16_t)cmd.p1 * 500000u;
        break;
    }
    case ampCmd: c->amp = cmd.p1; break;
    case getAmpCmd: if (cmd.p2) wr16((gaddr)cmd.p2, (uint16_t)c->amp); break;
    case volumeCmd: c->volume = (uint32_t)cmd.p2; break;
    case getVolumeCmd: if (cmd.p2) wr32((gaddr)cmd.p2, c->volume); break;
    case timbreCmd: break;
    case waveTableCmd:
        if (cmd.p2) {
            int n = cmd.p1 > 0 && cmd.p1 <= 512 ? cmd.p1 : 512;
            for (int i = 0; i < 512; i++)
                c->wave[i] = rd8((gaddr)cmd.p2 + (uint32_t)(i * n / 512));
            c->has_wave = true;
        }
        break;
    case soundCmd: c->sound_header = (gaddr)cmd.p2; break;
    case bufferCmd:
        if (cmd.p2) {
            uint64_t start = c->busy_until > now_ns() ? c->busy_until : now_ns();
            play_header(c, (gaddr)cmd.p2);
            if (c->file_playing && (gaddr)cmd.p2 == c->file_buffer) {
                c->file_start = start;
                c->file_end = c->busy_until;
            }
        }
        break;
    case availableCmd: if (result_cmd) wr16(result_cmd + 2, 1); break;
    case versionCmd: if (result_cmd) wr32(result_cmd + 4, 0x00030000); break;
    case getRateCmd: if (cmd.p2) wr32((gaddr)cmd.p2, 0x00010000); break;
    case rateMultiplierCmd: /* 0 would never finish; taken as 1.0 */
        c->rate_mult = (uint32_t)cmd.p2 ? (uint32_t)cmd.p2 : 0x00010000;
        break;
    case getRateMultiplierCmd: if (cmd.p2) wr32((gaddr)cmd.p2, c->rate_mult); break;
    case filePlayDoneCmd: file_play_done(c, true); break;
    case getClockComponentCmd: if (cmd.p2) wr32((gaddr)cmd.p2, qt_clock_open()); break;
    default: break;
    }
}

/* Modifiers (SndAddModifier): each sees a command before the ones after
 * it in the chain and the synthesizer, as FUNCTION Modifier(chan; VAR cmd;
 * mod: ModifierStubPtr): BOOLEAN.  It may change the command, or make it
 * nullCmd to drop it; TRUE asks to be called again, with requestNextCmd
 * (param1 counting the calls), to send another command of its own. */
enum { Stub_nextStub = 0, Stub_code = 4, Stub_userInfo = 8, Stub_count = 12, Stub_every = 16, Stub_flags = 20,
       Stub_hState = 21, Stub_SIZEOF = 22 };
#define MAX_REQUESTS 64 /* requestNextCmds in a row, for a modifier that never says it's done */

/* One call of a modifier; returns its BOOLEAN and leaves the command as it
 * left it in *cmd. */
static bool call_modifier(gaddr chan, gaddr stub, sndcmd *cmd)
{
    gaddr cp = tb_NewPtr(SndCommand_SIZEOF, false, true);
    if (!cp)
        return false;
    wr16(cp, cmd->cmd);
    wr16(cp + 2, (uint16_t)cmd->p1);
    wr32(cp + 4, (uint32_t)cmd->p2);
    gaddr sp0 = g_cpu->a[7];
    cpu_push16(g_cpu, 0);
    cpu_push32(g_cpu, chan);
    cpu_push32(g_cpu, cp);
    cpu_push32(g_cpu, stub);
    guest_call(rd32(stub + Stub_code));
    bool more = (guest_result(sp0, 2) >> 8) != 0;
    *cmd = read_cmd(cp);
    tb_DisposePtr(cp);
    return more;
}

/* A command through the modifiers from stub on, then to the synthesizer. */
static void through(channel *c, sndcmd cmd, gaddr stub, gaddr result_cmd, int depth)
{
    if (!stub || depth > 16) {
        exec(c, cmd, result_cmd);
        return;
    }
    gaddr chan = c->chan, next = rd32(stub + Stub_nextStub);
    for (int n = 1; n <= MAX_REQUESTS; n++) {
        bool more = rd32(stub + Stub_code) && call_modifier(chan, stub, &cmd);
        /* The modifier may have disposed of the channel. */
        if (find(chan) != c)
            return;
        if (cmd.cmd != nullCmd)
            through(c, cmd, next, n == 1 ? result_cmd : 0, depth + 1);
        if (!more)
            return;
        cmd = (sndcmd){ requestNextCmd, (int16_t)n, 0 };
    }
}

/* A command for the channel: its own (filePlayDoneCmd) straight to us,
 * the program's through its modifiers. */
static void dispatch(channel *c, sndcmd cmd, gaddr result_cmd)
{
    /* SndPlay's and SysBeep's private channels have no record. */
    gaddr first = c->chan >= 0xFFFFFFFEu ? 0 : rd32(c->chan + SndChannel_firstMod_off);
    if (cmd.cmd == filePlayDoneCmd || !first)
        exec(c, cmd, result_cmd);
    else
        through(c, cmd, first, result_cmd, 0);
    /* (A modifier's or callback's code may have run a pump meanwhile, with
     * the command not yet done: the pump looks again.) */
    sound_pump_wake();
}

/* Call a program's sound routine (doubleBack, callBack, a completion) at
 * interrupt level, where a Mac ran it: interrupt-time work waits until it
 * returns.  Run at the program's level, the clock pump inside a long one
 * (PlayerPRO's doubleBack mixes its music) refilled the same channel again
 * from within, and the program's half-made buffer state crashed it.
 * The routine is Pascal and takes its arguments (arg_bytes of them, pushed
 * already) off the stack; one that ends in a plain RTS (Leisure Suit Larry
 * 1 Enhanced's doubleBack) leaves them, and the stack is put back as the
 * Sound Manager's interrupt handler left it either way. */
static void call_at_interrupt(gaddr fn, uint32_t arg_bytes)
{
    uint32_t sp = g_cpu->a[7] + arg_bytes;
    uint16_t sr = g_cpu->sr;
    if (!(sr & 0x0700))
        g_cpu->sr = (uint16_t)((sr & ~0x0700) | 0x0100);
    idle_interrupt_enter();
    guest_call(fn);
    idle_interrupt_leave();
    g_cpu->a[7] = sp;
    g_cpu->sr = (uint16_t)((g_cpu->sr & ~0x0700) | (sr & 0x0700));
    sound_pump_wake(); /* (as after a command: the routine may have pumped) */
}

/* Double buffering: each ready buffer goes to the host a little before the
 * one playing ends, then the application's doubleBack refills it. */
#define DB_LEAD_NS 100000000u

static void pump_double(channel *c)
{
    /* A few buffers a time: one with no frames takes no time, and the
     * program must get to run between doubleBack calls, as between
     * interrupts. */
    int rounds = 0;
    while (c->db && !c->paused && now_ns() + DB_LEAD_NS >= c->busy_until && rounds++ < 4) {
        gaddr h = c->db;
        gaddr buf = rd32(h + SndDoubleBufferHeader_dbhBufferPtr_off + (uint32_t)c->db_index * 4);
        uint32_t flags = rd32(buf + SndDoubleBuffer_dbFlags_off);
        if (!(flags & 1)) /* dbBufferReady: not yet; the app is late */
            return;
        int nch = (int16_t)rd16(h + SndDoubleBufferHeader_dbhNumChannels_off);
        int bits = (int16_t)rd16(h + SndDoubleBufferHeader_dbhSampleSize_off);
        double rate = fixed_rate(rd32(h + SndDoubleBufferHeader_dbhSampleRate_off));
        uint32_t frames = rd32(buf + SndDoubleBuffer_dbNumFrames_off);
        if (nch < 1 || nch > 2 || frames > 0x1000000)
            frames = 0;
        if (rate < 1000 || rate > 100000)
            rate = 22254.5454;
        uint32_t n = frames * (uint32_t)(nch > 0 ? nch : 1);
        int16_t *pcm = bb_malloc(sizeof *pcm * (n ? n : 1), BB_BYTES);
        gaddr data = buf + SndDoubleBuffer_dbSoundData_off;
        for (uint32_t i = 0; i < n; i++)
            pcm[i] = bits == 16 ? (int16_t)rd16(data + i * 2) : (int16_t)(((int)rd8(data + i) - 128) << 8);
        emit(c, pcm, (int)frames, nch, rate);
        bb_free(pcm);
        bool last = flags & 4; /* dbLastBuffer */
        wr32(buf + SndDoubleBuffer_dbFlags_off, flags & ~1u);
        c->db_index ^= 1;
        if (last) {
            db_stop(c);
            return;
        }
        gaddr back = rd32(h + SndDoubleBufferHeader_dbhDoubleBack_off);
        if (back) {
            cpu_push32(g_cpu, c->chan);
            cpu_push32(g_cpu, buf);
            call_at_interrupt(back, 8);
        }
    }
}

int16_t tb_SndPlayDoubleBuffer(gaddr chan, gaddr params)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    int bits = (int16_t)rd16(params + SndDoubleBufferHeader_dbhSampleSize_off);
    if (rd16(params + SndDoubleBufferHeader_dbhCompressionID_off) || (bits != 8 && bits != 16))
        return badFormat;
    /* The header is read once, here, as the Sound Manager took it: a
     * program may pass one of its locals and return (Remington Top Shot
     * Demo does), and the doubleBack read from it later was whatever its
     * stack held by then.  The buffers it names stay the program's. */
    gaddr copy = mm_scratch_ptr(SndDoubleBufferHeader_SIZEOF, false);
    if (!copy)
        return memFullErr;
    gmemcpy(copy, params, SndDoubleBufferHeader_SIZEOF);
    db_stop(c);
    c->db = copy;
    c->db_index = 0;
    pump_double(c);
    return noErr;
}

/* Run queued commands whose time has come: those queued before this pump
 * (a callback that queues another callBackCmd gets it at the next). */
/* The queue is kept here, but its place in the guest's channel says
 * whether it is empty, as the Sound Manager's did: qHead -1 when there is
 * nothing waiting.  HyperCard 1.2 waits for that after a quietCmd. */
static void show_queue(const channel *c)
{
    if (!c->chan || c->chan >= 0xFFFFFFFEu) /* gone (a callback disposed it), or private */
        return;
    bool empty = c->head == c->tail;
    wr16(c->chan + SndChannel_qHead_off, empty ? 0xFFFF : (uint16_t)c->head);
    wr16(c->chan + SndChannel_qTail_off, empty ? 0xFFFF : (uint16_t)c->tail);
}

static void pump(channel *c)
{
    sound_replay_due(); /* a wait for the channel may come before any sound pump */
    pump_double(c);
    int end = c->tail;
    while (!c->paused && c->head != end && c->head != c->tail && now_ns() >= c->busy_until) {
        sndcmd cmd = c->q[c->head];
        c->head = (c->head + 1) % QUEUE_LEN;
        dispatch(c, cmd, 0);
    }
    show_queue(c);
}

static bool in_pump;
static void sd_pump(bool at_once);
static void heard_trim_all(void);

/* Called at safe points (Event Manager, TickCount, SystemTask). */
/* Whether a channel is open: its completions and double-buffer refills
 * come at interrupt time, which must go on while the program waits. */
bool sound_busy(void)
{
    for (int i = 0; i < chans_in_use(); i++)
        if (chans[i].chan)
            return true;
    return sound_input_busy();
}

/* Whether a channel has sound playing or commands waiting (a double
 * buffer, a file, a queue): what needs pumping while the program sleeps.
 * An open channel with none of these waits for the program. */
static bool sd_write_on(void);

bool sound_active(void)
{
    uint64_t t = now_ns();
    for (int i = 0; i < chans_in_use(); i++) {
        const channel *c = &chans[i];
        if (c->chan && (c->head != c->tail || t < c->busy_until || c->db || c->file_playing))
            return true;
    }
    return sd_write_on() || qt_tune_playing() || sound_input_busy();
}

static uint64_t pump_next_due(void);

void sound_pump(void)
{
    if (in_pump)
        return;
    /* Nothing due yet: no clock read at all when nothing waits on it.  A
     * recording takes the host's samples as they come, at every pump. */
    if (pump_due && !sound_input_pumping()) {
        if (pump_due == UINT64_MAX)
            return;
        uint64_t t = now_ns();
        if (t < pump_due && t >= pump_at)
            return;
    }
    in_pump = true;
    sound_replay_due();
    heard_trim_all();
    /* (A completion routine may open another channel: the bound is read
     * again each time.) */
    for (int i = 0; i < chans_in_use(); i++)
        if (chans[i].chan)
            pump(&chans[i]);
    int top = chans_in_use();
    while (top > 0 && !chans[top - 1].chan && !chans[top - 1].nheard)
        top--;
    scan_top_trim(&chans_top, top);
    sd_pump(true);
    sound_input_pump();
    qt_tune_pump();
    qt_vdig_pump();
    pump_at = now_ns();
    pump_due = pump_next_due();
    in_pump = false;
}

static int16_t enqueue(channel *c, sndcmd cmd)
{
    sound_pump_wake();
    int next = (c->tail + 1) % QUEUE_LEN;
    if (next == c->head)
        return queueFull;
    c->q[c->tail] = cmd;
    c->tail = next;
    pump(c);
    return noErr;
}

/* A wait gives up its call for a drain at the program's own level, as
 * Delay does: the call is made again when the machine goes on, here or
 * resumed, and waits for the rest.  Elsewhere (a callback, a task) it
 * waits on, and so does one the Toolbox makes for itself and goes on from
 * (sound_play_through). */
static bool hold_waits;
static bool give_up_for_drain(void) { return !hold_waits && drain_wanted() && drain_abandon(); }

/* SndPlay synchronously for the Toolbox itself (the Notification Manager's
 * sound, SndRecord's Play), which goes on with its work after it: never
 * given up for a drain. */
int16_t sound_play_through(gaddr chan, gaddr sndh)
{
    bool held = hold_waits;
    hold_waits = true;
    int16_t err = tb_SndPlay(chan, sndh, false);
    hold_waits = held;
    return err;
}

/* Wait (really) until the channel has played everything queued; false
 * when the wait gave up for a drain. */
static bool drain(channel *c)
{
    for (;;) {
        if (!sound_fn)
            c->busy_until = 0; /* no host to hear it: no need to wait */
        pump(c);
        if (c->head == c->tail && now_ns() >= c->busy_until)
            return true;
        if (give_up_for_drain())
            return false;
        if (!machine_wall_clock()) {
            /* Headless, the clock follows instructions: move it on to the end. */
            if (c->busy_until > now_ns())
                machine_skip_time(c->busy_until - now_ns());
        } else {
            machine_sleep_ns(2000000);
        }
        machine_advance_ticks();
    }
}

/* ---------------------------------------------------------------------- */
/* Traps */

int16_t tb_SndNewChannel(gaddr chanpp, int16_t synth, int32_t init, gaddr userroutinep)
{
    gaddr chan = rd32(chanpp);
    bool owned = !chan;
    if (owned) {
        chan = tb_NewPtr(SndChannel_SIZEOF, false, true);
        if (!chan)
            return memFullErr;
        wr32(chanpp, chan);
    }
    wr32(chan + SndChannel_callBack_off, userroutinep);
    wr32(chan + SndChannel_firstMod_off, 0);
    wr16(chan + SndChannel_qLength_off, 128);
    channel *c = add(chan, owned);
    if (!c)
        return notEnoughHardwareErr;
    c->init = init;
    show_queue(c);
    return noErr;
}

int16_t tb_SndDisposeChannel(gaddr chan, int8_t quitnow)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    if (!quitnow && !drain(c))
        return noErr; /* made again */
    if (quitnow || c->sustained) /* a freqCmd's tone ends with its channel */
        stop_host(c);
    /* Each modifier hears freeCmd, then its stub goes. */
    for (gaddr stub = rd32(chan + SndChannel_firstMod_off), next; stub; stub = next) {
        next = rd32(stub + Stub_nextStub);
        sndcmd cmd = { freeCmd, 0, 0 };
        if (rd32(stub + Stub_code))
            call_modifier(chan, stub, &cmd);
        tb_DisposePtr(stub);
    }
    wr32(chan + SndChannel_firstMod_off, 0);
    c = find(chan);
    if (!c)
        return noErr;
    bool owned = c->owned;
    db_stop(c);
    c->chan = 0;
    if (owned)
        tb_DisposePtr(chan);
    return noErr;
}

/* Wait until the channel's queue has room for one command, as the Sound
 * Manager does for SndDoCommand without noWait: not for the whole queue to
 * play (a music driver keeps seconds of notes queued ahead; waiting those
 * out stalled the program, Prince of Persia every half minute). */
static bool wait_for_room(channel *c)
{
    for (;;) {
        /* Interrupts go on while the program waits: a driver's VBL task may
         * be what resumes or feeds the channel. */
        time_pump();
        pump(c);
        if ((c->tail + 1) % QUEUE_LEN != c->head)
            return true;
        if (give_up_for_drain())
            return false;
        if (!machine_wall_clock()) {
            /* Headless, the clock follows instructions: on to when the
             * command playing now ends. */
            uint64_t t = now_ns();
            machine_skip_time(c->busy_until > t ? c->busy_until - t : 1000000);
        } else {
            machine_sleep_ns(1000000);
        }
        machine_advance_ticks();
    }
}

int16_t tb_SndDoCommand(gaddr chan, gaddr cmdp, int8_t nowait)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    int16_t err = enqueue(c, read_cmd(cmdp));
    if (err == queueFull && !nowait) {
        if (!wait_for_room(c))
            return noErr; /* made again */
        err = enqueue(c, read_cmd(cmdp));
    }
    return err;
}

int16_t tb_SndDoImmediate(gaddr chan, gaddr cmdp)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    dispatch(c, read_cmd(cmdp), cmdp);
    show_queue(c);
    return noErr;
}

int16_t tb_SndControl(int16_t id, gaddr cmdp)
{
    sndcmd cmd = read_cmd(cmdp);
    if (cmd.cmd == availableCmd)
        wr16(cmdp + 2, 1);
    else if (cmd.cmd == versionCmd)
        wr32(cmdp + 4, 0x00030000);
    return noErr;
}

/* SndAddModifier(chan, modifier, id, init).  A modifier routine goes in
 * front of the channel's others and is sent initCmd with init.  Without
 * one, Sound Manager 3 takes only a synthesizer's id, which sets the kind
 * of data the channel plays: ours play every kind, so there is nothing to
 * change.  Any other id named a 'snth' resource, whose code was written for
 * Sound Manager 2's synthesizer interface and has no place to run here:
 * resProblem, as for a resource that won't load. */
int16_t tb_SndAddModifier(gaddr chan, gaddr mod, int16_t id, int32_t init)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    if (!mod)
        return id == squareWaveSynth || id == waveTableSynth || id == sampledSynth ? noErr : resProblem;
    gaddr stub = tb_NewPtr(Stub_SIZEOF, false, true);
    if (!stub)
        return memFullErr;
    wr32(stub + Stub_nextStub, rd32(chan + SndChannel_firstMod_off));
    wr32(stub + Stub_code, mod);
    wr32(chan + SndChannel_firstMod_off, stub);
    sndcmd cmd = { initCmd, 0, init };
    call_modifier(chan, stub, &cmd);
    return noErr;
}

/* The commands of a 'snd ' resource (format 1 or 2), with buffer and sound
 * commands pointing into the resource. */
static int16_t play_resource(channel *c, gaddr sndh)
{
    gaddr p = rd32(sndh);
    int format = (int16_t)rd16(p);
    gaddr q;
    if (format == 1) {
        int nmods = (int16_t)rd16(p + 2);
        q = p + 4 + (uint32_t)nmods * 6;
    } else if (format == 2) {
        q = p + 4;
    } else {
        return badFormat;
    }
    int ncmds = (int16_t)rd16(q);
    q += 2;
    for (int i = 0; i < ncmds; i++, q += 8) {
        sndcmd cmd = read_cmd(q);
        if (cmd.cmd & dataPointerFlag) {
            cmd.cmd &= (uint16_t)~dataPointerFlag;
            cmd.p2 = (int32_t)(p + (uint32_t)cmd.p2);
        }
        int16_t err = enqueue(c, cmd);
        if (err)
            return err;
    }
    return noErr;
}

/* The channel whose synchronous call (kind, key) gave up for a drain, for
 * the call made again: the program's channel, or a private one. */
static channel *gave_up(gaddr chan, int kind, uint32_t key)
{
    sound_pump_wake();
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (chans[i].chan && chans[i].resume_kind == kind && chans[i].resume_key == key &&
            chans[i].chan == (chan ? chan : 0xFFFFFFFFu))
            return &chans[i];
    return NULL;
}

int16_t tb_SndPlay(gaddr chan, gaddr sndh, int8_t async)
{
    if (!sndh || !rd32(sndh))
        return badFormat;
    channel *c = gave_up(chan, RESUME_PLAY, sndh);
    int8_t state;
    bool temp;
    int16_t err;
    if (c) { /* made again after a drain: queued already, playing or played */
        c->resume_kind = 0;
        state = c->resume_state;
        err = c->resume_err;
        temp = c->chan == 0xFFFFFFFFu;
    } else {
        state = tb_HGetState(sndh);
        tb_HLock(sndh);
        c = chan ? find(chan) : NULL;
        temp = !c;
        if (temp)
            c = add(0xFFFFFFFFu, true); /* a private channel */
        if (!c) {
            tb_HSetState(sndh, state);
            return chan ? badChannel : notEnoughHardwareErr;
        }
        err = play_resource(c, sndh);
    }
    if ((temp || !async) && !drain(c)) {
        c->resume_kind = RESUME_PLAY;
        c->resume_key = sndh;
        c->resume_state = state;
        c->resume_err = err;
        return noErr; /* made again */
    }
    if (temp)
        c->chan = 0;
    if (temp || !async)
        tb_HSetState(sndh, state); /* async: the app keeps it locked until done */
    return err;
}

int16_t tb_SndChannelStatus(gaddr chan, int16_t length, gaddr statusp)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    /* At most an SCStatus (24 bytes), whatever length the caller claims;
     * less than one is paramErr, nothing written.  (Classic Daleks passes
     * a stale stack word, 3, for the length, and finding no error read the
     * busy flag it was not given as busy for ever; with the error it asks
     * the channel's queue instead.) */
    if (length < 24)
        return paramErr;
    pump(c);
    bool busy = c->head != c->tail || now_ns() < c->busy_until || c->db;
    /* SCStatus: scStartTime, scEndTime, scCurrentTime (seconds, unsigned
     * Fixed, for a sound from SndStartFilePlay), scChannelBusy at 12,
     * scChannelDisposed, scChannelPaused, scUnused, scChannelAttributes at
     * 16, scCPULoad at 20.  AmoebArena queues its music again whenever the
     * channel says it isn't busy. */
    uint8_t st[24] = { 0 };
    if (c->file_playing && c->file_end > c->file_start) {
        uint64_t t = now_ns(), len = c->file_end - c->file_start;
        uint64_t at = t < c->file_start ? 0 : t - c->file_start > len ? len : t - c->file_start;
        uint32_t end = (uint32_t)((double)len / 1e9 * 65536.0), cur = (uint32_t)((double)at / 1e9 * 65536.0);
        st[4] = (uint8_t)(end >> 24), st[5] = (uint8_t)(end >> 16), st[6] = (uint8_t)(end >> 8), st[7] = (uint8_t)end;
        st[8] = (uint8_t)(cur >> 24), st[9] = (uint8_t)(cur >> 16), st[10] = (uint8_t)(cur >> 8), st[11] = (uint8_t)cur;
    }
    st[12] = busy ? 1 : 0;
    st[14] = c->paused ? 1 : 0;
    uint32_t attr = (uint32_t)c->init;
    st[16] = (uint8_t)(attr >> 24), st[17] = (uint8_t)(attr >> 16), st[18] = (uint8_t)(attr >> 8), st[19] = (uint8_t)attr;
    gput(statusp, st, sizeof st);
    idle_wrote(statusp, sizeof st);
    return noErr;
}

int16_t tb_SndManagerStatus(int16_t length, gaddr statusp)
{
    if (length > 6) /* an SMStatus */
        length = 6;
    if (length > 0)
        gmemset(statusp, 0, (uint32_t)length);
    if (length >= 2)
        wr16(statusp, 16); /* smMaxCPULoad: any value; we have plenty */
    return noErr;
}

/* 3.2.1 for every program, 68k too: it shipped for 68k Macs as well (an
 * extension for System 7.1 and 7.5, built into 7.6 and 8), programs only
 * ask for at least a version, and the one Sound Manager here does the
 * same for all (SoundJam MP's installer, a 68k program, wanted 3.2). */
int32_t tb_SndSoundManagerVersion(void) { return 0x03218000; }

/* A SoundInfoList: the count, then a handle to the n items of size bytes. */
static void put_list(gaddr info, const uint32_t *items, int n, int size)
{
    gaddr h = tb_NewHandle((int32_t)(n * size), false, true);
    wr16(info, (uint16_t)n);
    wr32(info + 2, h);
    for (int i = 0; h && i < n; i++) {
        if (size == 2)
            wr16(rd32(h) + (uint32_t)(i * 2), (uint16_t)items[i]);
        else
            wr32(rd32(h) + (uint32_t)(i * 4), items[i]);
    }
}

/* The output device's settings by selector (GetSoundOutputInfo, and
 * SndGetInfo for what a channel passes on to its device). */
int16_t sound_output_get_info(uint32_t sel, gaddr info)
{
    if (!out.rate)
        output_reset();
    if (!info)
        return paramErr;
    if (sel == fourcc("srat")) {
        wr32(info, out.rate);
    } else if (sel == fourcc("ssiz")) {
        wr16(info, (uint16_t)out.size);
    } else if (sel == fourcc("chan")) {
        wr16(info, (uint16_t)out.channels);
    } else if (sel == fourcc("comp")) {
        wr32(info, fourcc("NONE"));
    } else if (sel == fourcc("qual")) {
        wr32(info, out.quality);
    } else if (sel == fourcc("volu") || sel == fourcc("hvol")) {
        wr32(info, out.volume);
    } else if (sel == fourcc("hmut")) {
        wr16(info, out.hardware_mute);
    } else if (sel == fourcc("smut")) {
        wr16(info, out.speaker_mute);
    } else if (sel == fourcc("srav")) {
        /* No rates listed: the first two are the ends of a continuous range. */
        uint32_t range[2] = { 0x03E80000u, 0xBB800000u }; /* 1000 to 48000 Hz */
        put_list(info, range, 2, 4);
        wr16(info, 0);
    } else if (sel == fourcc("ssav")) {
        uint32_t sizes[2] = { 8, 16 };
        put_list(info, sizes, 2, 2);
    } else if (sel == fourcc("chav")) {
        uint32_t chans_[2] = { 1, 2 };
        put_list(info, chans_, 2, 2);
    } else if (sel == fourcc("cmav")) {
        uint32_t none = fourcc("NONE");
        put_list(info, &none, 1, 4);
    } else {
        LOGF(LOG_UNIMPL, "Sound Manager: %s info '%c%c%c%c' unknown\n", "get", (char)(sel >> 24), (char)(sel >> 16), (char)(sel >> 8), (char)sel);
        return siUnknownInfoType;
    }
    return noErr;
}

/* GetSoundOutputInfo(outputDevice, selector, infoPtr) and Set: the output
 * device's settings, as the Sound Manager 3 output component reports them
 * (SndGetInfo's selectors, for the device rather than a channel); for 68k
 * programs through SoundDispatch, PowerPC ones through SoundLib. */
int16_t tb_GetSoundOutputInfo(gaddr outputDevice, int32_t selector, gaddr infoPtr)
{
    (void)outputDevice;
    return sound_output_get_info((uint32_t)selector, infoPtr);
}

int16_t tb_SetSoundOutputInfo(gaddr outputDevice, int32_t selector, gaddr infoPtr)
{
    (void)outputDevice;
    return sound_output_set_info((uint32_t)selector, infoPtr);
}

int16_t sound_output_set_info(uint32_t sel, gaddr info)
{
    if (!out.rate)
        output_reset();
    if (!info)
        return paramErr;
    if (sel == fourcc("srat")) {
        uint32_t r = rd32(info);
        if (r < 0x03E80000u || r > 0xBB800000u)
            return siInvalidSampleRate;
        out.rate = r;
    } else if (sel == fourcc("ssiz")) {
        int16_t n = (int16_t)rd16(info);
        if (n != 8 && n != 16)
            return siInvalidSampleSize;
        out.size = n;
    } else if (sel == fourcc("chan")) {
        int16_t n = (int16_t)rd16(info);
        if (n != 1 && n != 2)
            return paramErr;
        out.channels = n;
    } else if (sel == fourcc("qual")) {
        out.quality = rd32(info); /* the host interpolates as it will */
    } else if (sel == fourcc("volu") || sel == fourcc("hvol")) {
        out.volume = rd32(info);
    } else if (sel == fourcc("hmut")) {
        out.hardware_mute = rd16(info) != 0;
    } else if (sel == fourcc("smut")) {
        out.speaker_mute = rd16(info) != 0;
    } else {
        LOGF(LOG_UNIMPL, "Sound Manager: %s info '%c%c%c%c' unknown\n", "set", (char)(sel >> 24), (char)(sel >> 16), (char)(sel >> 8), (char)sel);
        return siUnknownInfoType;
    }
    return noErr;
}

static float rdf(gaddr a)
{
    uint32_t w = rd32(a);
    float f;
    memcpy(&f, &w, 4);
    return f;
}

static void wrf(gaddr a, float f)
{
    uint32_t w;
    memcpy(&w, &f, 4);
    wr32(a, w);
}

/* SSpLocalizationData: its source mode at 24, reference distance at 28,
 * cone at 32 and 36, then the SSpLocationData (elevation, azimuth,
 * distance, projection angle ...) at 40.  A localized source is heard
 * by its distance over the reference one (no louder than recorded),
 * less outside its cone (by coneAttenuation decibels), and panned by its
 * azimuth (positive is left) on stereo speakers or headphones; an
 * ambient one from both sides; the others as they are.  No reverb, Doppler or binaural filtering. */
static void ssp_localize(ptrdiff_t i, gaddr d)
{
    uint32_t mode = rd32(d + 24);
    ssp[i].localized = mode == 1 || mode == 2;
    ssp[i].left = ssp[i].right = 1;
    if (mode == 2) {
        ssp[i].left = ssp[i].right = 0.7071f;
    } else if (mode == 1) {
        float ref = rdf(d + 28), cone = rdf(d + 32), cone_att = rdf(d + 36);
        float az = rdf(d + 44), dist = rdf(d + 48), proj = rdf(d + 52);
        float g = dist > ref && dist > 0 && ref > 0 ? ref / dist : 1;
        if (cone > -1 && cone < 1 && proj < cone && cone_att > 0) /* decibels, positive quieter */
            g *= powf(10, -cone_att / 20);
        float pan = ssp[i].speakers == 1 ? 0 : sinf(az); /* 1 all left, -1 all right */
        pan = pan > 1 ? 1 : pan < -1 ? -1 : pan;
        ssp[i].left = g * sqrtf((1 + pan) / 2) * 1.4142f;
        ssp[i].right = g * sqrtf((1 - pan) / 2) * 1.4142f;
        if (ssp[i].left > 1)
            ssp[i].left = 1;
        if (ssp[i].right > 1)
            ssp[i].right = 1;
    }
}

/* A channel's settings by selector (Sound Manager 3.1).  The channel's
 * own are its volume ('volu', what volumeCmd sets) and rate multiplier
 * ('rmul', rateMultiplierCmd's); the rest go on to the output device, as
 * the channel's component chain passed them on.  A pre-mixer component
 * ('prmx', for Speed Demon) is taken and has no effect: none of ours
 * sits in a chain to be replaced. */
int16_t tb_SndGetInfo(gaddr chan, int32_t selector, gaddr infoPtr)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    uint32_t sel = (uint32_t)selector;
    if (!infoPtr)
        return paramErr;
    if (sel == fourcc("volu"))
        wr32(infoPtr, c->volume);
    else if (sel == fourcc("rmul"))
        wr32(infoPtr, c->rate_mult);
    else if (sel == fourcc("3dll")) /* siSSpCPULoadLimit: the best is allowed */
        wr32(infoPtr, 0);
    else if (sel == fourcc("3dst")) { /* siSSpSpeakerSetup */
        wr32(infoPtr, ssp[c - chans].speakers);
        wrf(infoPtr + 4, ssp[c - chans].speakers == 0 ? 0.5236f : 0); /* 30 degrees either side */
        wr32(infoPtr + 8, 0);
        wr32(infoPtr + 12, 0);
    } else
        return sound_output_get_info(sel, infoPtr);
    return noErr;
}

int16_t tb_SndSetInfo(gaddr chan, int32_t selector, gaddr infoPtr)
{
    channel *c = find(chan);
    if (!c)
        return badChannel;
    uint32_t sel = (uint32_t)selector;
    if (sel == fourcc("prmx"))
        return noErr;
    if (!infoPtr)
        return paramErr;
    if (sel == fourcc("volu"))
        c->volume = rd32(infoPtr);
    else if (sel == fourcc("rmul"))
        c->rate_mult = rd32(infoPtr) ? rd32(infoPtr) : 0x00010000;
    else if (sel == fourcc("3dst")) { /* siSSpSpeakerSetup: SSpSpeakerSetupData */
        if (rd32(infoPtr) > 2)
            return paramErr;
        ssp[c - chans].speakers = rd32(infoPtr);
    } else if (sel == fourcc("3dif")) /* siSSpLocalization: SSpLocalizationData */
        ssp_localize(c - chans, infoPtr);
    else
        return sound_output_set_info(sel, infoPtr);
    return noErr;
}
int32_t tb_MACEVersion(void) { return 0x03218000; }
int32_t tb_SPBVersion(void) { return 0x03218000; }

/* SndDispVersion(dSelector): the version of the tool SoundDispatch reaches
 * by the selector's low word, 0 for one that isn't there. */
int32_t tb_FinaleUnknown1(int16_t dSelector)
{
    switch ((uint16_t)dSelector) {
    case 0x0004: return tb_DirectorUnknown3(); /* the MIDI Manager */
    case 0x0008: return tb_SndSoundManagerVersion();
    case 0x000C: return tb_SpeechManagerVersion();
    case 0x0010: return tb_MACEVersion();
    case 0x0014: return tb_SPBVersion();
    default: return 0;
    }
}

void tb_SndGetSysBeepState(gaddr statep) { wr16(statep, beep_state); }
int16_t tb_SndSetSysBeepState(int16_t state) { beep_state = (uint16_t)state; return noErr; }
int16_t tb_GetSysBeepVolume(gaddr levelp) { wr32(levelp, beep_volume); return noErr; }
int16_t tb_SetSysBeepVolume(int32_t level) { beep_volume = (uint32_t)level; return noErr; }
/* The default output device's volume: its hardware volume ('hvol'). */
int16_t tb_GetDefaultOutputVolume(gaddr levelp)
{
    if (!out.rate)
        output_reset();
    wr32(levelp, out.volume);
    return noErr;
}

int16_t tb_SetDefaultOutputVolume(int32_t level)
{
    if (!out.rate)
        output_reset();
    out.volume = (uint32_t)level;
    return noErr;
}

/* UnsignedFixedMulDiv: value times multiplier over divisor, all unsigned
 * 16.16 (the Sound Manager's rate arithmetic: a sample rate scaled by a
 * ratio).  Past the largest, or over zero, the largest. */
uint32_t tb_UnsignedFixedMulDiv(uint32_t value, uint32_t multiplier, uint32_t divisor)
{
    if (!divisor)
        return 0xFFFFFFFFu;
    uint64_t r = (uint64_t)value * multiplier / divisor;
    return r > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)r;
}

int16_t tb_GetSoundHeaderOffset(gaddr sndh, gaddr offset)
{
    gaddr p = rd32(sndh);
    int format = (int16_t)rd16(p);
    gaddr q = format == 1 ? p + 4 + (uint32_t)(int16_t)rd16(p + 2) * 6 : p + 4;
    int n = (int16_t)rd16(q);
    for (int i = 0; i < n; i++) {
        uint16_t cmd = rd16(q + 2 + (uint32_t)i * 8);
        if ((cmd & 0x7FFF) == bufferCmd || (cmd & 0x7FFF) == soundCmd) {
            wr32(offset, rd32(q + 2 + (uint32_t)i * 8 + 4));
            return noErr;
        }
    }
    wr32(offset, 0);
    return badFormat;
}

/* A Fixed sample rate as an 80-bit extended (AIFFSampleRate). */
static void rate_extended(gaddr x, uint32_t rate)
{
    double v = (double)rate / 65536.0;
    gmemset(x, 0, 10);
    if (v <= 0)
        return;
    int e;
    double m = frexp(v, &e); /* v = m * 2^e, m in [0.5, 1) */
    wr16(x, (uint16_t)(16383 + e - 1));
    uint64_t mant = (uint64_t)ldexp(m, 64);
    wr32(x + 2, (uint32_t)(mant >> 32));
    wr32(x + 6, (uint32_t)mant);
}

/* SetupSndHeader: a format 1 'snd ' (the sampled synthesizer and one
 * bufferCmd) with a standard, extended or compressed sound header for
 * numBytes of samples to follow it; headerLen is where they go.  A handle
 * too small for the header grows. */
int16_t tb_SetupSndHeader(gaddr sndh, int16_t nch, int32_t fixed_rate, int16_t size, int32_t compression,
                          int16_t base, int32_t nbytes, gaddr headerlen)
{
    uint32_t rate = (uint32_t)fixed_rate, comp = (uint32_t)compression;
    enum { initMono = 0x80, initStereo = 0xC0, initMACE3 = 0x300, initMACE6 = 0x400 };
    bool none = comp == fourcc("NONE") || comp == 0;
    int kind = !none ? 2 : (nch == 1 && size == 8) ? 0 : 1; /* standard, extended, compressed */
    uint32_t hlen = 20 + (kind == 0 ? 22 : 64);
    if (headerlen)
        wr16(headerlen, (uint16_t)hlen);
    if (!sndh)
        return noErr; /* just the length */
    if (tb_GetHandleSize(sndh) < (int32_t)hlen) {
        tb_SetHandleSize(sndh, (int32_t)hlen);
        if (!rd32(sndh) || tb_GetHandleSize(sndh) < (int32_t)hlen)
            return memFullErr;
    }
    gaddr p = rd32(sndh);
    gmemset(p, 0, hlen);
    uint32_t init = nch > 1 ? initStereo : initMono;
    if (comp == fourcc("MAC3"))
        init |= initMACE3;
    else if (comp == fourcc("MAC6"))
        init |= initMACE6;
    wr16(p, 1);                                  /* format 1 */
    wr16(p + 2, 1);                              /* one modifier: */
    wr16(p + 4, sampledSynth);
    wr32(p + 6, init);
    wr16(p + 10, 1);                             /* one command: */
    wr16(p + 12, dataPointerFlag | bufferCmd);   /* bufferCmd with the header's offset */
    wr32(p + 16, 20);
    gaddr h = p + 20;
    int channels = nch > 0 ? nch : 1;
    wr32(h + 8, rate);
    wr8(h + 21, (uint8_t)base);
    if (kind == 0) {
        wr32(h + 4, (uint32_t)nbytes);           /* length */
    } else {
        wr32(h + 4, (uint32_t)channels);
        wr8(h + 20, kind == 1 ? 0xFF : 0xFE);    /* encode: extSH or cmpSH */
        uint32_t frames;
        if (kind == 1) {
            int frame = channels * (size > 8 ? (size + 7) / 8 : 1);
            frames = (uint32_t)nbytes / (uint32_t)frame;
            wr16(h + 48, (uint16_t)size);        /* sampleSize */
        } else {
            /* Packets: MACE 3:1 two bytes, 6:1 one byte, IMA 4:1 34 bytes, per channel. */
            uint32_t packet = comp == fourcc("MAC3") ? 2 : comp == fourcc("MAC6") ? 1 :
                              comp == fourcc("ima4") ? 34 : 1;
            frames = (uint32_t)nbytes / (packet * (uint32_t)channels);
            wr32(h + 40, comp);                  /* format */
            int16_t id = comp == fourcc("MAC3") ? 3 : comp == fourcc("MAC6") ? 4 : -1;
            wr16(h + 56, (uint16_t)id);          /* compressionID */
            wr16(h + 62, (uint16_t)size);        /* sampleSize */
        }
        wr32(h + 22, frames);                    /* numFrames */
        rate_extended(h + 26, rate);             /* AIFFSampleRate */
    }
    return noErr;
}

/* SetupAIFFHeader: an AIFF file's header (AIFF-C when the sound is
 * compressed), written at the file's mark, for numBytes of samples to
 * follow it: FORM, the version (AIFF-C), COMM and the start of SSND. */
int16_t tb_SetupAIFFHeader(int16_t refnum, int16_t nch, int32_t fixed_rate, int16_t size, int32_t compression,
                           int32_t nbytes, int32_t nframes)
{
    uint32_t comp = (uint32_t)compression;
    bool aifc = comp && comp != fourcc("NONE");
    const char *name = comp == fourcc("MAC3") ? "MACE 3-to-1" : comp == fourcc("MAC6") ? "MACE 6-to-1"
                       : comp == fourcc("ima4") ? "IMA 4 to 1" : "not compressed";
    uint32_t namelen = aifc ? ((uint32_t)strlen(name) + 2) & ~1u : 0; /* a Pascal string, even */
    uint32_t comm = 18 + (aifc ? 4 + namelen : 0);
    uint32_t len = 12 + (aifc ? 12 : 0) + 8 + comm + 16;
    if (!nframes && nch > 0 && size > 0)
        nframes = nbytes / (nch * ((size + 7) / 8));
    gaddr h = tb_NewPtr((int32_t)len, false, true), pb = tb_NewPtr(80, false, true);
    if (!h || !pb) {
        if (h)
            tb_DisposePtr(h);
        return memFullErr;
    }
    gaddr p = h;
    wr32(p, fourcc("FORM"));
    wr32(p + 4, len - 8 + (uint32_t)nbytes);
    wr32(p + 8, fourcc(aifc ? "AIFC" : "AIFF"));
    p += 12;
    if (aifc) {
        wr32(p, fourcc("FVER"));
        wr32(p + 4, 4);
        wr32(p + 8, 0xA2805140); /* AIFF-C version 1 */
        p += 12;
    }
    wr32(p, fourcc("COMM"));
    wr32(p + 4, comm);
    wr16(p + 8, (uint16_t)nch);
    wr32(p + 10, (uint32_t)nframes);
    wr16(p + 14, (uint16_t)size);
    rate_extended(p + 16, (uint32_t)fixed_rate);
    if (aifc) {
        wr32(p + 26, comp);
        wr8(p + 30, (uint8_t)strlen(name));
        gput(p + 31, name, (uint32_t)strlen(name));
    }
    p += 8 + comm;
    wr32(p, fourcc("SSND"));
    wr32(p + 4, 8 + (uint32_t)nbytes);
    wr32(p + 8, 0);  /* offset */
    wr32(p + 12, 0); /* blockSize */
    wr16(pb + 24, (uint16_t)refnum); /* ioRefNum */
    wr32(pb + 32, h);                /* ioBuffer */
    wr32(pb + 36, len);              /* ioReqCount */
    wr16(pb + 44, 0);                /* ioPosMode: fsAtMark */
    int16_t err = tb_PBWrite(pb, false);
    tb_DisposePtr(pb);
    tb_DisposePtr(h);
    return err;
}

/* bluebox inspect: a resource's sampled sound, decoded as it would play.
 * The first sound or buffer command's header is the sound. */
bool machine_snd_pcm(const uint8_t *snd, size_t len, int16_t **pcm, uint32_t *frames, int *channels,
                     double *rate, int *bits)
{
    *pcm = NULL;
    if (len < 6 || len > 0x4000000)
        return false;
    gaddr p = tb_NewPtr((int32_t)len, false, false);
    if (!p)
        return false;
    gput(p, snd, (uint32_t)len);
    int format = (int16_t)rd16(p);
    gaddr q = format == 1 ? p + 4 + (uint32_t)(int16_t)rd16(p + 2) * 6 : format == 2 ? p + 4 : 0;
    int n = q && q + 2 <= p + len ? (int16_t)rd16(q) : 0;
    gaddr h = 0;
    for (int i = 0; i < n && !h && q + 10 + (uint32_t)i * 8 <= p + len; i++) {
        uint16_t cmd = rd16(q + 2 + (uint32_t)i * 8);
        uint32_t off = rd32(q + 2 + (uint32_t)i * 8 + 4);
        if (((cmd & 0x7FFF) == bufferCmd || (cmd & 0x7FFF) == soundCmd) && off + 22 <= len)
            h = p + off;
    }
    if (h)
        *pcm = decode_header(h, frames, channels, rate, bits);
    tb_DisposePtr(p);
    return *pcm != NULL;
}

/* SysBeep: a short, soft classic beep. */
/* The alert sound chosen (SimpleSound, da_simplesound.c): a 'snd ' handle
 * in the system heap, or 0 for the simple beep below.  Read from its
 * preferences at the first beep. */
static gaddr alert_snd;
static bool alert_known;

void sound_set_alert(gaddr sndh)
{
    if (alert_snd && alert_snd != sndh)
        tb_DisposeHandle(alert_snd);
    alert_snd = sndh;
    alert_known = true;
}

/* A 'snd ' resource's sampled sound played as the beep is: on a channel
 * of its own that nothing waits for.  False if it has none. */
static bool beep_with(gaddr sndh)
{
    gaddr p = sndh ? rd32(sndh) : 0;
    if (!p)
        return false;
    int format = (int16_t)rd16(p);
    gaddr q = format == 1 ? p + 4 + (uint32_t)(int16_t)rd16(p + 2) * 6 : format == 2 ? p + 4 : 0;
    if (!q)
        return false;
    int ncmds = (int16_t)rd16(q);
    q += 2;
    for (int i = 0; i < ncmds && i < 64; i++, q += 8) {
        sndcmd cmd = read_cmd(q);
        if (!(cmd.cmd & dataPointerFlag) || ((cmd.cmd & 0x7FFF) != bufferCmd && (cmd.cmd & 0x7FFF) != soundCmd))
            continue;
        channel *c = add(0xFFFFFFFEu, true);
        if (!c)
            return false;
        uint32_t frames;
        int nch, bits;
        double rate;
        int16_t *pcm = decode_header(p + (uint32_t)cmd.p2, &frames, &nch, &rate, &bits);
        if (!pcm)
            return false;
        emit(c, pcm, (int)frames, nch, rate);
        bb_free(pcm);
        c->chan = 0;
        return true;
    }
    return false;
}

/* The alert sound read from SimpleSound's preferences, once. */
void sound_alert_known(void)
{
    if (!alert_known) {
        alert_known = true;
        simplesound_load_alert();
    }
}

void sound_beep(void)
{
    if (!(beep_state & 1))
        return;
    sound_alert_known();
    if (alert_snd && beep_with(alert_snd))
        return;
    channel *c = add(0xFFFFFFFEu, true);
    if (!c)
        return;
    double rate = 22254.5454, secs = 0.12;
    int frames = (int)(secs * rate);
    int16_t *pcm = bb_malloc(sizeof *pcm * (size_t)frames, BB_BYTES);
    for (int i = 0; i < frames; i++) {
        double t = i / rate;
        double env = exp(-t * 18.0);
        pcm[i] = (int16_t)(sin(2 * M_PI * 880.0 * t) * 9000 * env + (fmod(t * 440.0, 1.0) < 0.5 ? 1 : -1) * 2500 * env);
    }
    emit(c, pcm, frames, 1, rate);
    bb_free(pcm);
    c->chan = 0; /* the host plays it out; we do not wait */
}

/* ---------------------------------------------------------------------- */
/* The Sound Driver (.Sound, refnum -4), from before the Sound Manager:
 * StartSound writes a synthesizer record to it, StopSound kills it.  The
 * record's first word is the mode: free-form (0, a rate and 8-bit
 * samples), four-tone (1, a pointer to an FTSoundRec the program may
 * change as it plays), or square wave (-1, count/amplitude/duration
 * triples, count 0 ending them). */

enum { ffMode = 0, ftMode = 1, swMode = -1, abortErr = -27 };
#define MAC_RATE 22254.5454
static channel sd_chan;
static gaddr sd_pb;            /* the write playing */
/* Whether it was asynchronous: only then does its completion routine run
 * (a synchronous call's ioCompletion is whatever was on the stack: the
 * Reversi games' parameter block lives in their frame). */
static bool sd_async;
static gaddr sd_ft;            /* four-tone: its FTSoundRec */
static uint64_t sd_ft_next;    /* when the next tick of four-tone is due */
static gaddr sd_gave_up;       /* a synchronous write whose wait gave up for a drain, to be made again */
static uint64_t sd_ended;      /* when the last asynchronous write to finish had played out (machine ns), or 0 */
static bool sd_finishing;      /* a write's completion running from the driver */

static bool sd_write_on(void) { return sd_pb != 0; }

/* A tick of four-tone sound, ahead of time: the four voices' wave tables
 * stepped by their rates (fixed point, table positions a sample), the
 * phases and duration written back as the driver did. */
static void ft_render_tick(void)
{
    gaddr r = sd_ft;
    int frames = (int)(MAC_RATE / 60.0);
    int16_t pcm[400];
    uint32_t phase[4], rate[4];
    gaddr wave[4];
    for (int v = 0; v < 4; v++) {
        rate[v] = rd32(r + 2 + (uint32_t)v * 8);
        phase[v] = rd32(r + 6 + (uint32_t)v * 8);
        wave[v] = rd32(r + 34 + (uint32_t)v * 4);
    }
    for (int i = 0; i < frames; i++) {
        int sum = 0;
        for (int v = 0; v < 4; v++) {
            if (wave[v])
                sum += (int)rd8(wave[v] + ((phase[v] >> 16) & 255)) - 128;
            phase[v] += rate[v];
        }
        pcm[i] = (int16_t)(sum * 64);
    }
    for (int v = 0; v < 4; v++)
        wr32(r + 6 + (uint32_t)v * 8, phase[v]);
    emit(&sd_chan, pcm, frames, 1, MAC_RATE);
}

/* The driver's low memory: SoundPtr the record being played, SoundActive
 * nonzero while it is (the glue's SoundDone looks at it). */
static void sd_lowmem(gaddr rec)
{
    wr32(LM_SoundPtr, rec);
    wr8(LM_SoundActive, rec ? 0xFF : 0);
}

/* An asynchronous write waits in the driver's queue (its DCE's, SoundDCE)
 * until its completion has run, as the Device Manager queued it; what
 * finishes is the queue's head then (timemgr.c).  StartSound's glue moves
 * the playing write's block and puts the new one in the queue in its
 * place: the write playing is the queue's last. */
static gaddr sd_queue(void)
{
    gaddr e = driver_dce(-4);
    return e ? e + DCtlEntry_dCtlQHdr_off : 0;
}

static void sd_enqueue(gaddr pb)
{
    gaddr q = sd_queue();
    if (!q)
        return;
    for (gaddr p = rd32(q + 2); p; p = rd32(p))
        if (p == pb)
            return; /* a block already waiting there: never linked to itself */
    wr32(pb, 0); /* qLink */
    gaddr tail = rd32(q + 6);
    if (tail)
        wr32(tail, pb);
    else
        wr32(q + 2, pb);
    wr32(q + 6, pb);
}

static gaddr sd_playing(void)
{
    gaddr q = sd_queue();
    if (sd_pb && sd_async && q && rd32(q + 6))
        sd_pb = rd32(q + 6);
    return sd_pb;
}

/* A write finished.  Its completion runs at once when the sound has
 * played out (now, from a pump: as the driver's IODone ran it when the
 * last sample went) unless the program has masked interrupts, else at
 * the next interrupt pump.  Any pump, not only the interrupt pump's: a
 * program waiting in a TickCount loop (Continuum) is pumped there first. */
static void sd_done(int16_t result, bool now)
{
    gaddr pb = sd_playing();
    bool async = sd_async;
    sd_ended = result == noErr && async ? sd_chan.busy_until : 0;
    sd_pb = sd_ft = 0;
    sd_lowmem(0);
    if (!pb)
        return;
    wr16(pb + IOParam_ioResult_off, (uint16_t)result);
    if (!async)
        return;
    if (now && !sd_finishing && !(g_cpu->sr & 0x0700)) {
        sd_finishing = true;
        io_complete_queued_now(driver_dce(-4), pb, result);
        sd_finishing = false;
    } else {
        io_complete_later_queued(driver_dce(-4), pb, result);
    }
}

/* KillIO: the sound stops, and the write's completion runs now.  The
 * Device Manager's KillIO went on until the driver's queue was empty, so
 * a write a completion routine makes then is killed too: Down Hill
 * Racer's sound routines queue the next piece of a sound from the
 * completion, and free the pieces as soon as KillIO returns. */
static void sd_kill_now(void)
{
    for (int n = 0; n < 100000; n++) {
        /* Writes that finished but whose completions have not run yet are
         * ahead of the playing one in the queue: theirs run first. */
        io_complete_now_for(-4);
        gaddr pb = sd_playing();
        stop_host(&sd_chan);
        sd_pb = sd_ft = 0;
        sd_lowmem(0);
        if (!pb)
            return;
        wr16(pb + IOParam_ioResult_off, (uint16_t)abortErr);
        if (!sd_async)
            return;
        io_complete_queued_now(driver_dce(-4), pb, abortErr);
    }
}

/* From the sound pump: four-tone goes on a tick at a time while its
 * duration lasts; a write finishes when its sound has played.  The next
 * write its completion makes is finished here too when its time has come
 * already (the clock moved on several ticks at once), as many as played
 * meanwhile: StartSound's glue queues a sound each tick from Continuum's
 * VBL task and plays them one a write, and a driver finishing one a pump
 * fell behind until its queue's 16-bit length went negative and the next
 * sound was copied over the program's code. */
static void sd_pump(bool at_once)
{
    for (int n = 0; n < 64 && sd_pb; n++) {
        if (sd_ft) {
            while (sd_ft && now_ns() + DB_LEAD_NS / 2 >= sd_ft_next) {
                int16_t left = (int16_t)rd16(sd_ft);
                if (left <= 0) {
                    sd_done(noErr, at_once);
                    break;
                }
                wr16(sd_ft, (uint16_t)(left - 1));
                ft_render_tick();
                sd_ft_next = sd_chan.busy_until;
            }
            if (sd_ft)
                return;
            continue;
        }
        if (now_ns() < sd_chan.busy_until)
            return;
        sd_done(noErr, at_once);
    }
}

static void sd_stop(void)
{
    stop_host(&sd_chan);
    if (sd_pb)
        sd_done(abortErr, false);
}

static int16_t sd_wait(gaddr pb);

static int16_t sd_write(gaddr pb, bool async)
{
    sound_pump_wake();
    if (!async && pb == sd_gave_up) { /* made again after a drain: playing or played */
        sd_gave_up = 0;
        return sd_wait(pb);
    }
    gaddr rec = rd32(pb + IOParam_ioBuffer_off);
    uint32_t len = rd32(pb + IOParam_ioReqCount_off);
    int mode = (int16_t)rd16(rec);
    LOGF(LOG_TRAPS, "  .Sound mode %d, %u bytes%s\n", mode, len, async ? ", async" : "");
    if (sd_pb)
        sd_stop(); /* a new sound replaces the one playing */
    if (!sd_chan.id)
        sd_chan.id = next_id++;
    /* The speaker's volume is SdVolume's three bits (SetSoundVol). */
    sd_chan.amp = (uint8_t)(255 * (rd8(LM_SdVolume) & 7) / 7);
    sd_chan.volume = 0x01000100;
    sd_lowmem(rec);
    wr32(pb + IOParam_ioActCount_off, len);
    if (mode == ffMode && len > 6) {
        double rate = MAC_RATE * fixed_rate(rd32(rec + 2));
        uint32_t n = len - 6;
        int16_t *pcm = bb_malloc(sizeof *pcm * n, BB_BYTES);
        for (uint32_t i = 0; i < n; i++)
            pcm[i] = (int16_t)(((int)rd8(rec + 6 + i) - 128) << 8);
        if (rate > 1000 && rate < 100000)
            emit(&sd_chan, pcm, (int)n, 1, rate);
        bb_free(pcm);
    } else if (mode == swMode) {
        for (gaddr t = rec + 2; t + 6 <= rec + len; t += 6) {
            uint16_t count = rd16(t), amp = rd16(t + 2), ticks = rd16(t + 4);
            if (!count)
                break;
            double freq = 783360.0 / count, secs = ticks / 60.0;
            int frames = (int)(secs * MAC_RATE);
            int16_t *pcm = bb_malloc(sizeof *pcm * (size_t)(frames ? frames : 1), BB_BYTES);
            for (int i = 0; i < frames; i++)
                pcm[i] = (int16_t)((fmod(i * freq / MAC_RATE, 1.0) < 0.5 ? 1 : -1) * (int)(amp & 255) * 24);
            emit(&sd_chan, pcm, frames, 1, MAC_RATE);
            bb_free(pcm);
        }
    } else if (mode == ftMode) {
        sd_ft = rd32(rec + 2);
        sd_ft_next = now_ns();
    }
    /* A write made as the last one finished (from its completion) plays
     * on from where that one ended, as the driver went from one buffer to
     * the next: the pump that saw the end came a little after it, and a
     * sound started then would leave the driver further behind each
     * time. */
    uint64_t t = now_ns();
    if (async && sd_finishing && sd_ended && sd_ended <= t && sd_chan.busy_until > t)
        sd_chan.busy_until -= t - sd_ended;
    sd_ended = 0;
    sd_pb = pb;
    sd_async = async;
    if (async) {
        sd_enqueue(pb);
        wr16(pb + IOParam_ioResult_off, ioInProgress);
        if (sd_finishing)
            return ioInProgress; /* the pump that made the completion looks again */
        sd_pump(false); /* not from inside the call: its completion waits for the pump */
        return sd_pb == pb ? ioInProgress : (int16_t)rd16(pb + IOParam_ioResult_off);
    }
    return sd_wait(pb);
}

/* Synchronous: the sound plays out first, with interrupt-time work going
 * on, as StartSound with no completion routine did. */
static int16_t sd_wait(gaddr pb)
{
    while (sd_pb == pb && !g_cpu->halted) {
        if (give_up_for_drain()) {
            sd_gave_up = pb;
            return noErr; /* made again */
        }
        if (machine_wall_clock()) {
            machine_sleep_ns(5000000);
        } else {
            uint64_t t = now_ns();
            uint64_t until = sd_ft ? sd_ft_next : sd_chan.busy_until;
            if (until > t)
                machine_skip_time(until - t);
        }
        machine_advance_ticks();
        sound_pump();
        time_pump();
    }
    sd_pb = 0;
    return noErr;
}

static int16_t sd_kill(gaddr pb)
{
    sound_pump_wake();
    /* Writes that finished but whose completions have not run yet: those
     * run now, and what they write is killed as well. */
    for (int n = 0; n < 100000; n++) {
        sd_kill_now();
        io_complete_now_for(-4);
        if (!sd_pb)
            break;
    }
    return noErr;
}

static int16_t sd_control(gaddr pb, bool async)
{
    if ((int16_t)rd16(pb + CntrlParam_csCode_off) == 1) /* killCode */
        sd_kill(pb);
    return noErr;
}

/* The compact Macs' sound buffer: 370 samples (the high bytes of 370
 * words) a retrace, played at the Mac's 22.25 kHz; the volume is the VIA's
 * three bits. */
static channel hw_chan;
void sound_hw_play(const uint8_t *samples, int n, int volume)
{
    int16_t pcm[1024];
    if (n > 1024)
        n = 1024;
    if (!hw_chan.id)
        hw_chan.id = next_id++;
    hw_chan.amp = 255;
    hw_chan.volume = 0x01000100;
    for (int i = 0; i < n; i++)
        pcm[i] = (int16_t)(((int)samples[i] - 128) * 192 * (volume + 1) / 8);
    emit(&hw_chan, pcm, n, 1, MAC_RATE);
}

const native_driver sound_driver = { ".Sound", 3, NULL, NULL, sd_control, NULL, NULL, sd_write, sd_kill };

/* ---------------------------------------------------------------------- */
/* After resuming: the host is new, and has heard none of it */

BB_HOST static bool replay_pcm, replay_midi, replay_noted;

void sound_after_resume(void)
{
    sound_pump_wake();
    replay_pcm = replay_midi = replay_noted = true;
    sound_record_note("resumed");
}

/* A save point about to be put back in this process (reattach.c): the
 * synthesizers' notes are this timeline's, and stop; what the save point's
 * synthesizers held is told them again after (sound_after_resume).  The
 * host's players are stopped by the host itself.  SoundSprocket's
 * placing of each channel is this timeline's too: unplaced, as after
 * resuming, until the program places its sources again. */
void sound_before_restore(void)
{
    sound_pump_wake();
    sound_record_note("restore");
    memset(ssp, 0, sizeof ssp);
    for (int i = 0; i < MAX_SYNTHS; i++)
        if (synths[i] && midi_fn)
            midi_fn(synths[i]->id, NULL, 0, midi_ctx);
}

#define REPLAY_GAP_MAX_NS 10000000000ull /* silence before a sound the host would have waited for */

/* The rest of what the channel's old host had queued, from the machine's
 * now (the moment it hibernated), with the silences between. */
static void heard_replay(channel *c)
{
    uint64_t now = now_ns(), at = now;
    heard_trim(c, now);
    for (int i = 0; i < c->nheard; i++) {
        const heard_sound *h = &c->heard[i];
        if (h->start_ns > at && h->start_ns - at < REPLAY_GAP_MAX_NS) {
            double qrate = h->rate < HOST_RATE_MAX ? h->rate : HOST_RATE_MAX;
            uint32_t frames = (uint32_t)((double)(h->start_ns - at) / 1e9 * qrate);
            int16_t *quiet = frames ? bb_calloc((size_t)frames * (size_t)h->nch, sizeof *quiet, BB_BYTES) : NULL;
            if (quiet)
                to_host(c->id, quiet, (int)frames, h->nch, qrate, h->volume);
            bb_free(quiet);
        }
        double played = h->start_ns < now ? (double)(now - h->start_ns) / 1e9 * h->rate : 0;
        uint32_t skip = played < h->frames ? (uint32_t)played : h->frames;
        if (skip < h->frames)
            to_host(c->id, h->pcm + (size_t)skip * (size_t)h->nch, (int)(h->frames - skip), h->nch, h->rate,
                    h->volume);
        at = h->end_ns;
    }
}

/* Before anything new reaches the host after resuming. */
static void sound_replay_due(void)
{
    if (replay_pcm && sound_fn) {
        replay_pcm = false;
        sound_record_note("replay");
        for (int i = 0; i < MAX_CHANNELS; i++)
            if (chans[i].nheard)
                heard_replay(&chans[i]);
        heard_replay(&sd_chan);
        heard_replay(&hw_chan);
        qt_movies_replay_sound();
    }
    if (replay_midi && midi_fn) {
        replay_midi = false;
        sound_record_note("replay midi");
        for (int i = 0; i < MAX_SYNTHS; i++)
            if (synths[i])
                synth_replay(synths[i]);
    }
    if (!replay_pcm && !replay_midi && replay_noted) {
        replay_noted = false;
        sound_record_note("replay end");
    }
}

/* What has played is forgotten (a resumed process without a host keeps
 * none of it either). */
static void heard_trim_all(void)
{
    /* Called at every pump: the clock read only with something kept. */
    bool any = sd_chan.nheard || hw_chan.nheard;
    for (int i = 0; i < chans_in_use() && !any; i++)
        any = chans[i].nheard;
    if (!any)
        return;
    uint64_t now = now_ns();
    for (int i = 0; i < chans_in_use(); i++)
        if (chans[i].nheard)
            heard_trim(&chans[i], now);
    if (sd_chan.nheard)
        heard_trim(&sd_chan, now);
    if (hw_chan.nheard)
        heard_trim(&hw_chan, now);
}

/* When the sound pump next has work (sound_pump): the soonest of a queued
 * command's turn (when the sound before it ends), a double buffer's next
 * hand-over, a kept sound having played, the Sound Driver's next tick or
 * write's end; now for a resume's replay, a tune playing or a digitizer's
 * play-through.  A paused channel waits for a call. */
static uint64_t pump_next_due(void)
{
    if (replay_pcm || replay_midi || replay_noted || qt_tune_playing() || qt_vdig_playing_through())
        return 0;
    uint64_t due = UINT64_MAX;
#define DUE(t) due = (t) < due ? (t) : due
    for (int i = 0; i < chans_in_use(); i++) {
        const channel *c = &chans[i];
        if (c->nheard)
            DUE(c->heard[0].end_ns);
        if (!c->chan || c->paused)
            continue;
        if (c->db)
            DUE(c->busy_until > DB_LEAD_NS ? c->busy_until - DB_LEAD_NS : 0);
        if (c->head != c->tail)
            DUE(c->busy_until);
    }
    if (sd_chan.nheard)
        DUE(sd_chan.heard[0].end_ns);
    if (hw_chan.nheard)
        DUE(hw_chan.heard[0].end_ns);
    if (sd_pb)
        DUE(sd_ft ? (sd_ft_next > DB_LEAD_NS / 2 ? sd_ft_next - DB_LEAD_NS / 2 : 0) : sd_chan.busy_until);
#undef DUE
    return due;
}

/* SndAppDead: the program is gone, and its channels with it. */
void sound_app_dead(void)
{
    for (int i = 0; i < MAX_CHANNELS; i++)
        if (chans[i].chan)
            tb_SndDisposeChannel(chans[i].chan, true);
}

void sound_reset(void)
{
    sound_pump_wake();
    alert_snd = 0; /* the system heap is new */
    alert_known = false;
    sd_pb = sd_ft = sd_gave_up = 0;
    heard_clear(&sd_chan);
    memset(&sd_chan, 0, sizeof sd_chan);
    heard_clear(&hw_chan);
    for (int i = 0; i < MAX_CHANNELS; i++) {
        if (chans[i].chan)
            stop_host(&chans[i]);
        heard_clear(&chans[i]);
    }
    memset(chans, 0, sizeof chans);
    for (int i = 0; i < MAX_SYNTHS; i++) {
        bb_free(synths[i]);
        synths[i] = NULL;
    }
    output_reset();
    sound_input_reset();
    const char *silent = getenv("BLUEBOX_SILENT_SOUND");
    if (silent && *silent && strcmp(silent, "0") != 0) {
        if (!sound_fn)
            machine_set_sound_handler(silent_sound, NULL);
        if (!midi_fn)
            machine_set_midi_handler(silent_midi, NULL);
    }
}


/* ---- Playing from files ---- */

/* The sound is finished (or stopped): free what we read, and tell the
 * application through its completion routine, PROCEDURE (chan). */
static void file_play_done(channel *c, bool call_completion)
{
    if (!c->file_playing)
        return;
    c->file_playing = false;
    if (c->file_buffer) {
        tb_DisposePtr(c->file_buffer);
        c->file_buffer = 0;
    }
    gaddr proc = c->file_completion;
    c->file_completion = 0;
    if (call_completion && proc && c->chan && c->chan != 0xFFFFFFFFu) {
        cpu_push32(g_cpu, c->chan);
        call_at_interrupt(proc, 4);
    }
}

/* Read count bytes at offset of an open file into guest memory at dst. */
static int16_t file_read(int16_t refnum, uint32_t offset, gaddr dst, uint32_t count)
{
    gaddr pb = mm_scratch_ptr(80, true);
    if (!pb)
        return memFullErr;
    wr16(pb + 24, (uint16_t)refnum);       /* ioRefNum */
    wr32(pb + 32, dst);                     /* ioBuffer */
    wr32(pb + 36, count);                   /* ioReqCount */
    wr16(pb + 44, 1);                       /* ioPosMode: fsFromStart */
    wr32(pb + 46, offset);                  /* ioPosOffset */
    int16_t err = tb_PBRead(pb, false);
    if (err == -39 /* eofErr */ && rd32(pb + 40) == count)
        err = noErr;
    tb_DisposePtr(pb);
    return err;
}

static uint32_t file_eof(int16_t refnum)
{
    gaddr pb = mm_scratch_ptr(80, true);
    if (!pb)
        return 0;
    wr16(pb + 24, (uint16_t)refnum);
    uint32_t eof = tb_PBGetEOF(pb, false) ? 0 : rd32(pb + 28); /* ioMisc */
    tb_DisposePtr(pb);
    return eof;
}

/* An 80-bit extended sample rate to a Fixed. */
static uint32_t rate_fixed(const uint8_t *x)
{
    int e = ((x[0] & 0x7F) << 8 | x[1]) - 16383 - 63;
    uint64_t m = 0;
    for (int i = 0; i < 8; i++)
        m = m << 8 | x[2 + i];
    double r = (double)m;
    while (e > 0) { r *= 2; e--; }
    while (e < 0) { r /= 2; e++; }
    return r >= 65536.0 ? 0xFFFFFFFFu : (uint32_t)(r * 65536.0);
}

/* What an AIFF or AIFF-C file says of its sound: the COMM chunk's fields
 * and where the SSND chunk's samples are. */
typedef struct {
    uint8_t comm[26];
    bool aifc;
    uint32_t ssnd_at, ssnd_len, frames;
    uint16_t nch, bits;
    uint32_t format;
} aiff_info;

static int16_t aiff_scan(int16_t refnum, aiff_info *a)
{
    uint8_t form[12];
    gaddr tmp = mm_scratch_ptr(64, true);
    if (!tmp)
        return memFullErr;
    uint32_t eof = file_eof(refnum);
    bool ok = eof >= 12 && !file_read(refnum, 0, tmp, 12);
    gget(form, tmp, 12);
    if (!ok || memcmp(form, "FORM", 4) || (memcmp(form + 8, "AIFF", 4) && memcmp(form + 8, "AIFC", 4))) {
        tb_DisposePtr(tmp);
        return badFormat;
    }
    memset(a, 0, sizeof *a);
    a->aifc = !memcmp(form + 8, "AIFC", 4);
    bool have_comm = false;
    for (uint32_t at = 12; at + 8 <= eof;) {
        uint8_t ck[8];
        if (file_read(refnum, at, tmp, 8))
            break;
        gget(ck, tmp, 8);
        uint32_t len = (uint32_t)ck[4] << 24 | (uint32_t)ck[5] << 16 | (uint32_t)ck[6] << 8 | ck[7];
        if (!memcmp(ck, "COMM", 4)) {
            uint32_t n = len < sizeof a->comm ? len : sizeof a->comm;
            if (file_read(refnum, at + 8, tmp, n))
                break;
            gget(a->comm, tmp, n);
            have_comm = true;
        } else if (!memcmp(ck, "SSND", 4) && len >= 8) {
            uint8_t off[4];
            if (file_read(refnum, at + 8, tmp, 4))
                break;
            gget(off, tmp, 4);
            uint32_t skip = (uint32_t)off[0] << 24 | (uint32_t)off[1] << 16 | (uint32_t)off[2] << 8 | off[3];
            a->ssnd_at = at + 16 + skip;
            a->ssnd_len = len - 8 - skip;
        }
        at += 8 + len + (len & 1);
    }
    tb_DisposePtr(tmp);
    if (!have_comm || !a->ssnd_at || a->ssnd_len > eof)
        return badFormat;
    const uint8_t *comm = a->comm;
    a->nch = (uint16_t)(comm[0] << 8 | comm[1]);
    a->frames = (uint32_t)comm[2] << 24 | (uint32_t)comm[3] << 16 | (uint32_t)comm[4] << 8 | comm[5];
    a->bits = (uint16_t)(comm[6] << 8 | comm[7]);
    a->format = a->aifc ? (uint32_t)comm[18] << 24 | (uint32_t)comm[19] << 16 | (uint32_t)comm[20] << 8 | comm[21]
                        : fourcc("twos");
    if (a->format == fourcc("ima4"))
        a->frames = a->ssnd_len / (34u * (a->nch ? a->nch : 1));
    return noErr;
}

/* ParseAIFFHeader(fRefNum, *sndInfo, *numFrames, *dataOffset): the file's
 * sound as a SoundComponentData (no buffer), its frames (packets when
 * compressed) and where the samples start in the file. */
int16_t tb_ParseAIFFHeader(int16_t fRefNum, gaddr sndInfo, gaddr numFrames, gaddr dataOffset)
{
    aiff_info a;
    int16_t err = aiff_scan(fRefNum, &a);
    if (err)
        return err;
    if (sndInfo) {
        wr32(sndInfo, 0);
        wr32(sndInfo + 4, a.format);
        wr16(sndInfo + 8, a.nch);
        wr16(sndInfo + 10, a.bits);
        wr32(sndInfo + 12, rate_fixed(a.comm + 8));
        wr32(sndInfo + 16, a.frames);
        wr32(sndInfo + 20, 0);
        wr32(sndInfo + 24, 0);
    }
    if (numFrames)
        wr32(numFrames, a.frames);
    if (dataOffset)
        wr32(dataOffset, a.ssnd_at);
    return noErr;
}

/* An AIFF or AIFF-C file as a sound header followed by its samples, in one
 * guest block. */
static gaddr read_aiff(int16_t refnum, int16_t *errp)
{
    aiff_info a;
    *errp = aiff_scan(refnum, &a);
    if (*errp)
        return 0;
    const uint8_t *comm = a.comm;
    uint32_t ssnd_at = a.ssnd_at, ssnd_len = a.ssnd_len, frames = a.frames, format = a.format;
    uint16_t nch = a.nch, bits = a.bits;
    gaddr h = tb_NewPtr((int32_t)(64 + ssnd_len), false, true);
    if (!h) {
        *errp = memFullErr;
        return 0;
    }
    if (file_read(refnum, ssnd_at, h + 64, ssnd_len)) {
        tb_DisposePtr(h);
        *errp = ioErr;
        return 0;
    }
    /* A compressed sound header (encode 0xFE) describes every format. */
    wr32(h + 0, h + 64);                  /* samplePtr */
    wr32(h + 4, nch);                     /* numChannels */
    wr32(h + 8, rate_fixed(comm + 8));    /* sampleRate */
    wr8(h + 20, 0xFE);                    /* encode: cmpSH */
    wr8(h + 21, 60);                      /* baseFrequency */
    wr32(h + 22, frames);
    gput(h + 26, comm + 8, 10);           /* AIFFSampleRate */
    wr32(h + 40, format);                 /* format */
    wr16(h + 62, bits);                   /* sampleSize */
    *errp = noErr;
    return h;
}

/* SndStartFilePlay: a 'snd ' resource (resnum) or an AIFF/AIFF-C file
 * (refnum).  Asynchronous plays end with the completion routine. */
int16_t tb_SndStartFilePlay(gaddr chan, int16_t refnum, int16_t resnum, int32_t buffersize, gaddr bufferp,
                            gaddr selection, gaddr completion, int8_t async)
{
    channel *c = chan ? find(chan) : NULL;
    if (chan && !c)
        return badChannel;
    if (async && !c)
        return badChannel; /* asynchronous play needs the application's channel */
    if (resnum) {
        gaddr h = tb_GetResource((int32_t)fourcc("snd "), resnum);
        if (!h)
            return -192; /* resNotFound */
        int16_t err = tb_SndPlay(chan, h, async);
        if (!err && async) {
            c->file_playing = true;
            c->file_completion = completion;
            enqueue(c, (sndcmd){ filePlayDoneCmd, 0, 0 });
        }
        return err;
    }
    bool temp = !c;
    channel *again = gave_up(chan, RESUME_FILE, (uint32_t)(uint16_t)refnum);
    if (again) { /* made again after a drain: playing or played */
        c = again;
        c->resume_kind = 0;
    } else {
        int16_t err;
        gaddr h = read_aiff(refnum, &err);
        if (!h)
            return err;
        if (temp)
            c = add(0xFFFFFFFFu, true);
        if (!c) {
            tb_DisposePtr(h);
            return notEnoughHardwareErr;
        }
        file_play_done(c, false); /* anything still playing from a file */
        c->file_playing = true;
        c->file_buffer = h;
        c->file_completion = async ? completion : 0;
        enqueue(c, (sndcmd){ bufferCmd, 0, (int32_t)h });
        enqueue(c, (sndcmd){ filePlayDoneCmd, 0, 0 });
    }
    if ((!async || temp) && !drain(c)) {
        c->resume_kind = RESUME_FILE;
        c->resume_key = (uint32_t)(uint16_t)refnum;
        return noErr; /* made again */
    }
    if (temp)
        c->chan = 0;
    return noErr;
}

int16_t tb_SndPauseFilePlay(gaddr chan)
{
    channel *c = find(chan);
    if (!c || !c->file_playing)
        return badChannel;
    c->paused = !c->paused;
    if (c->paused)
        stop_host(c);
    return noErr;
}

int16_t tb_SndStopFilePlay(gaddr chan, int8_t quietNow)
{
    channel *c = find(chan);
    if (!c)
        return noErr;
    if (c->file_playing) {
        stop_host(c);
        c->head = c->tail = 0;
        c->paused = false;
        file_play_done(c, true);
    }
    return noErr;
}

/* ---------------------------------------------------------------------- */
/* MACE expansion for programs that call it themselves (Diamonds) */

/* Exp1to3 and Exp1to6: cnt packets of MACE (2 bytes for 3:1, 1 for 6:1,
 * six samples each) for channel whichChannel of numChannels, whose packets
 * alternate, into 8-bit offset samples in the output, interleaved as the
 * channels are, so a program calls once a channel.  Each call decodes on
 * its own: the state buffers, which carried the predictor from one call
 * to the next, are left alone, and a long sound expanded a few packets at
 * a time may click where the calls meet. */
static void mace_expand(gaddr inp, gaddr outp, int32_t cnt, int32_t nch, int32_t which, bool mace3)
{
    if (cnt <= 0 || nch < 1 || which < 1 || which > nch)
        return;
    uint32_t per = mace3 ? 2 : 1;
    uint32_t bytes = (uint32_t)cnt * per;
    uint8_t *in = bb_malloc(bytes, BB_BYTES);
    int16_t *pcm = bb_malloc((size_t)cnt * 6 * sizeof *pcm, BB_BYTES);
    if (!in || !pcm) {
        bb_free(in);
        bb_free(pcm);
        return;
    }
    for (int32_t k = 0; k < cnt; k++) /* this channel's packets */
        gget(in + (size_t)k * per, inp + ((uint32_t)k * (uint32_t)nch + (uint32_t)(which - 1)) * per, per);
    size_t frames = mace_decode(in, bytes, 1, mace3, pcm);
    for (size_t i = 0; i < frames; i++)
        wr8(outp + (uint32_t)(i * (size_t)nch + (size_t)(which - 1)), (uint8_t)((pcm[i] >> 8) + 128));
    bb_free(in);
    bb_free(pcm);
}

void tb_Exp1to3(gaddr inp, gaddr outp, int32_t cnt, gaddr instatep, gaddr outstatep, int32_t numchannels,
                int32_t whichchannel)
{
    (void)instatep, (void)outstatep;
    mace_expand(inp, outp, cnt, numchannels, whichchannel, true);
}

void tb_Exp1to6(gaddr inp, gaddr outp, int32_t cnt, gaddr instatep, gaddr outstatep, int32_t numchannels,
                int32_t whichchannel)
{
    (void)instatep, (void)outstatep;
    mace_expand(inp, outp, cnt, numchannels, whichchannel, false);
}
