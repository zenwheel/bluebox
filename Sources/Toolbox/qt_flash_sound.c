/*
 * A Flash movie's sounds (qt_flash.c's player), as QuickTime 4 and 5's
 * Flash media handler played them with the movie's own sound.
 *
 * Sounds are what DefineSound defines (uncompressed, Flash's ADPCM, or
 * MP3 through the host's decoder), decoded when first played.  They start
 * from a frame's StartSound (its sound info: stop, no-multiple, in and
 * out points, loops and an envelope), a button's DefineButtonSound (its
 * transitions out of and into over, down and up), or a Sound object's
 * start(); StopSounds and Sound.stop() stop them, and Sound objects'
 * volume, pan and transform (on a clip's sounds, or on all of them) mix
 * them.  A timeline's stream (SoundStreamHead or SoundStreamHead2, and
 * a SoundStreamBlock in each frame) plays while the timeline does: each
 * frame shown puts the stream where that frame's block starts (when it
 * has strayed), and it waits once it reaches past the frames shown.
 *
 * The movie (quicktime.c) asks for the mix a little ahead of the clock,
 * at 44.1 kHz in stereo, and says whether it plays: a frame's sounds and
 * streams start only then (those of the frame showing when it starts
 * play as it starts); a button's start whenever it is clicked.
 * Nellymoser came with Flash 6, which QuickTime 4 and 5 didn't play: its
 * sounds stay silent.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "bbmem.h"
#include "log.h"
#include "qt_codec.h"
#include "qt_flash_internal.h"
#include "tb_internal.h"

#define MAX_VOICES 32
#define MAX_FRAMES 0x2000000u   /* a sound's decoded frames: past 12 minutes at 44.1 kHz */
#define OUT_RATE 44100.0

static const double rates[4] = { 5512.5, 11025, 22050, 44100 };

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* Room for one more in an array growing by doubling (n its count). */
static bool grow(void **arr, int n, size_t size, const bb_type *tag)
{
    if (n & (n - 1) && n) /* not a power of two: room left */
        return true;
    void *g = bb_realloc(*arr, (size_t)(n ? n * 2 : 1) * size, tag);
    if (!g)
        return false;
    *arr = g;
    return true;
}

/* ---- Decoding ---- */

/* Flash's ADPCM: a 2-bit code size (2 to 5 bits), then packets of 4096
 * frames, each channel's first frame whole (16 bits) with a 6-bit step
 * index, the rest codes, channels interleaved, most significant bit first. */
static const int16_t ima_steps[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t adpcm_index2[2] = { -1, 2 };
static const int8_t adpcm_index3[4] = { -1, -1, 2, 4 };
static const int8_t adpcm_index4[8] = { -1, -1, -1, -1, 2, 4, 6, 8 };
static const int8_t adpcm_index5[16] = { -1, -1, -1, -1, -1, -1, -1, -1, 1, 2, 4, 6, 8, 10, 13, 16 };

typedef struct {
    const uint8_t *p;
    uint64_t bit, nbits;
} bitrd;

static bool bits(bitrd *b, int n, uint32_t *out)
{
    if (b->bit + (uint64_t)n > b->nbits)
        return false;
    uint32_t v = 0;
    for (int i = 0; i < n; i++, b->bit++)
        v = v << 1 | (uint32_t)(b->p[b->bit >> 3] >> (7 - (b->bit & 7)) & 1);
    *out = v;
    return true;
}

static uint32_t adpcm(const uint8_t *d, uint32_t n, int nch, int16_t **pcm)
{
    *pcm = NULL;
    bitrd b = { d, 0, (uint64_t)n * 8 };
    uint32_t code;
    if (!bits(&b, 2, &code))
        return 0;
    int nb = (int)code + 2, sign = 1 << (nb - 1);
    const int8_t *tab = nb == 2 ? adpcm_index2 : nb == 3 ? adpcm_index3 : nb == 4 ? adpcm_index4 : adpcm_index5;
    uint64_t cap = b.nbits / (uint64_t)(nb * nch) + 2;
    if (cap > MAX_FRAMES)
        cap = MAX_FRAMES;
    int16_t *out = bb_malloc((size_t)cap * (size_t)nch * sizeof *out, BB_BYTES);
    if (!out)
        return 0;
    uint32_t got = 0;
    for (;;) {
        int pred[2], index[2];
        uint32_t v, ix;
        bool ok = true;
        for (int c = 0; c < nch && ok; c++) {
            ok = bits(&b, 16, &v) && bits(&b, 6, &ix);
            pred[c] = (int16_t)v;
            index[c] = (int)ix > 88 ? 88 : (int)ix;
        }
        if (!ok || got >= cap)
            break;
        for (int c = 0; c < nch; c++)
            out[got * (uint32_t)nch + (uint32_t)c] = (int16_t)pred[c];
        got++;
        for (int k = 1; k < 4096 && ok && got < cap; k++) {
            for (int c = 0; c < nch && ok; c++) {
                if (!(ok = bits(&b, nb, &v)))
                    break;
                int step = ima_steps[index[c]], diff = 0;
                for (int m = sign >> 1; m; m >>= 1, step >>= 1)
                    if (v & (uint32_t)m)
                        diff += step;
                diff += step;
                pred[c] += (v & (uint32_t)sign) ? -diff : diff;
                pred[c] = pred[c] < -32768 ? -32768 : pred[c] > 32767 ? 32767 : pred[c];
                index[c] += tab[v & (uint32_t)(sign - 1)];
                index[c] = index[c] < 0 ? 0 : index[c] > 88 ? 88 : index[c];
                out[got * (uint32_t)nch + (uint32_t)c] = (int16_t)pred[c];
            }
            if (ok)
                got++;
        }
        if (!ok)
            break;
    }
    if (!got) {
        bb_free(out);
        return 0;
    }
    *pcm = out;
    return got;
}

/* MPEG audio frames through the host's decoder: the first frame's header
 * gives the rate and channels (the SWF's own fields can't say 48 kHz). */
static uint32_t mp3(const uint8_t *d, uint32_t n, int16_t **pcm, int *nch, double *rate)
{
    static const int mrates[3][4] = { { 44100, 48000, 32000, 0 }, { 22050, 24000, 16000, 0 }, { 11025, 12000, 8000, 0 } };
    *pcm = NULL;
    for (uint32_t i = 0; i + 4 <= n; i++) {
        if (d[i] != 0xFF || (d[i + 1] & 0xE0) != 0xE0)
            continue;
        int ver = (d[i + 1] >> 3) & 3, layer = (d[i + 1] >> 1) & 3, sr = (d[i + 2] >> 2) & 3;
        if (ver == 1 || layer == 0 || sr == 3 || (d[i + 2] >> 4) == 15)
            continue;
        *rate = mrates[ver == 3 ? 0 : ver == 2 ? 1 : 2][sr];
        *nch = (d[i + 3] >> 6) == 3 ? 1 : 2;
        qt_sound_format sf = { 0 };
        sf.format = (uint32_t)'.' << 24 | (uint32_t)'m' << 16 | (uint32_t)'p' << 8 | '3';
        sf.channels = *nch;
        sf.bits = 16;
        sf.rate = *rate;
        int16_t *host = NULL;
        uint32_t got = qt_adec_decode(&sf, d + i, n - i, &host);
        if (got > MAX_FRAMES)
            got = MAX_FRAMES;
        /* our own block, which a snapshot keeps */
        int16_t *out = got ? bb_malloc((size_t)got * (size_t)*nch * sizeof *out, BB_BYTES) : NULL;
        if (out)
            memcpy(out, host, (size_t)got * (size_t)*nch * sizeof *out);
        bb_free(host);
        *pcm = out;
        return out ? got : 0;
    }
    return 0;
}

/* Uncompressed: 8-bit unsigned, or 16-bit little-endian (format 0, the
 * authoring machine's order, was a PC's in practice). */
static uint32_t raw(const uint8_t *d, uint32_t n, int nch, int bits, int16_t **pcm)
{
    uint32_t frames = n / (uint32_t)(nch * (bits / 8));
    if (frames > MAX_FRAMES)
        frames = MAX_FRAMES;
    *pcm = frames ? bb_malloc((size_t)frames * (size_t)nch * sizeof **pcm, BB_BYTES) : NULL;
    if (!*pcm)
        return 0;
    for (uint32_t i = 0; i < frames * (uint32_t)nch; i++)
        (*pcm)[i] = bits == 8 ? (int16_t)((d[i] - 128) << 8) : (int16_t)le16(d + 2 * i);
    return frames;
}

/* A sound's data in its format; MP3 may change the rate and channels. */
static uint32_t decode_data(fl_sound *s, const uint8_t *d, uint32_t n, int16_t **pcm, int *nch, double *rate)
{
    *pcm = NULL;
    *nch = s->nch;
    *rate = s->rate;
    switch (s->format) {
    case 0:
    case 3: return raw(d, n, s->nch, s->bits, pcm);
    case 1: return adpcm(d, n, s->nch, pcm);
    case 2: return mp3(d, n, pcm, nch, rate);
    default: return 0;
    }
}

/* Appends frames of nch channels to a sound's, as its channels. */
static bool append(fl_sound *s, const int16_t *pcm, uint32_t frames, int nch)
{
    if (!frames)
        return true;
    if (s->frames + frames > MAX_FRAMES)
        frames = MAX_FRAMES - s->frames;
    int16_t *g = bb_realloc(s->pcm, (size_t)(s->frames + frames) * s->nch * sizeof *g, BB_BYTES);
    if (!g)
        return false;
    s->pcm = g;
    for (uint32_t i = 0; i < frames; i++)
        for (int c = 0; c < s->nch; c++)
            g[(size_t)(s->frames + i) * s->nch + (size_t)c] = pcm[(size_t)i * (size_t)nch + (size_t)(c < nch ? c : 0)];
    s->frames += frames;
    return true;
}

static bool decode(qt_flash *f, fl_sound *s)
{
    if (s->decoded || s->failed)
        return s->decoded;
    s->failed = true;
    if (s->format != 0 && s->format != 1 && s->format != 2 && s->format != 3) {
        LOGF(LOG_UNIMPL, "Flash: sound %u's format %u (Nellymoser, Flash 6's) isn't played\n", s->id, s->format);
        return false;
    }
    int nch;
    double rate;
    if (s->tl < 0) {
        uint32_t skip = 0, at = s->off, n = s->len;
        if (s->format == 2 && n >= 2) { /* SeekSamples: the encoder's delay */
            skip = (uint32_t)(int16_t)le16(f->swf + at) > 0 ? (uint32_t)(int16_t)le16(f->swf + at) : 0;
            at += 2;
            n -= 2;
        }
        int16_t *pcm;
        uint32_t frames = decode_data(s, f->swf + at, n, &pcm, &nch, &rate);
        if (!frames)
            return false;
        if (skip < frames) {
            memmove(pcm, pcm + (size_t)skip * (size_t)nch, (size_t)(frames - skip) * (size_t)nch * sizeof *pcm);
            frames -= skip;
        }
        s->pcm = pcm;
        s->frames = frames;
        s->nch = (uint8_t)nch;
        s->rate = rate;
    } else if (s->nblocks) {
        s->blk_start = bb_calloc((size_t)s->nblocks, sizeof *s->blk_start, BB_BYTES);
        if (!s->blk_start)
            return false;
        if (s->format == 2) {
            /* MP3: the blocks' frames as one stream; each block's place by
             * the sample counts before it */
            uint32_t total = 0;
            for (int i = 0; i < s->nblocks; i++)
                total += s->blk_len[i];
            uint8_t *all = bb_malloc(total ? total : 1, BB_BYTES);
            if (!all)
                return false;
            uint32_t at = 0, count = 0;
            for (int i = 0; i < s->nblocks; i++) {
                memcpy(all + at, f->swf + s->blk_off[i], s->blk_len[i]);
                at += s->blk_len[i];
                s->blk_start[i] = count;
                count += s->blk_count[i];
            }
            int16_t *pcm;
            uint32_t frames = mp3(all, total, &pcm, &nch, &rate);
            bb_free(all);
            if (!frames)
                return false;
            s->pcm = pcm;
            s->frames = frames;
            s->nch = (uint8_t)nch;
            s->rate = rate;
        } else {
            for (int i = 0; i < s->nblocks; i++) {
                s->blk_start[i] = s->frames;
                int16_t *pcm;
                uint32_t frames = decode_data(s, f->swf + s->blk_off[i], s->blk_len[i], &pcm, &nch, &rate);
                bool ok = append(s, pcm, frames, nch);
                bb_free(pcm);
                if (!ok)
                    return false;
            }
        }
    }
    if (!s->frames)
        return false;
    s->decoded = true;
    s->failed = false;
    return true;
}

/* ---- Definitions ---- */

static int32_t new_sound(qt_flash *f)
{
    fl_sound *g = bb_realloc(f->sounds, (size_t)(f->nsounds + 1) * sizeof *g, BB_TAG(fl_sound));
    if (!g)
        return -1;
    f->sounds = g;
    memset(&g[f->nsounds], 0, sizeof *g);
    g[f->nsounds].tl = -1;
    return f->nsounds++;
}

/* DefineSound: its ID, format, rate, size, channels and frames, then its data. */
int32_t fls_define(qt_flash *f, uint32_t at, uint32_t len)
{
    if (len < 7)
        return -1;
    int32_t k = new_sound(f);
    if (k < 0)
        return -1;
    fl_sound *s = &f->sounds[k];
    const uint8_t *p = f->swf + at;
    s->id = le16(p);
    s->format = p[2] >> 4;
    s->rate = rates[(p[2] >> 2) & 3];
    s->bits = (p[2] & 2) ? 16 : 8;
    s->nch = (p[2] & 1) ? 2 : 1;
    s->count = le32(p + 3);
    s->off = at + 7;
    s->len = len - 7;
    return k;
}

/* SoundStreamHead(2): the stream's own format (the playback one is the
 * player's choice). */
void fls_stream_head(qt_flash *f, int tl, uint32_t at, uint32_t len)
{
    if (len < 4 || tl < 0 || tl >= f->ntls || f->tls[tl].stream1)
        return;
    const uint8_t *p = f->swf + at;
    if (!le16(p + 2) && !(p[1] >> 4) && !(p[1] & 0x0F)) /* an empty head: Flash writes one for every timeline */
        return;
    int32_t k = new_sound(f);
    if (k < 0)
        return;
    fl_sound *s = &f->sounds[k];
    s->format = p[1] >> 4;
    s->rate = rates[(p[1] >> 2) & 3];
    s->bits = (p[1] & 2) ? 16 : 8;
    s->nch = (p[1] & 1) ? 2 : 1;
    s->count = le16(p + 2);
    s->tl = tl;
    f->tls[tl].stream1 = k + 1;
}

/* SoundStreamBlock: a frame's part of its timeline's stream (MP3's with
 * its sample count and seek first). */
void fls_stream_block(qt_flash *f, int tl, int frame, uint32_t at, uint32_t len)
{
    if (tl < 0 || tl >= f->ntls || !f->tls[tl].stream1 || !len)
        return;
    fl_sound *s = &f->sounds[f->tls[tl].stream1 - 1];
    uint32_t count = 0;
    if (s->format == 2) {
        if (len < 4)
            return;
        count = le16(f->swf + at);
        at += 4;
        len -= 4;
    }
    if (!grow((void **)&s->blk_off, s->nblocks, sizeof *s->blk_off, BB_BYTES) ||
        !grow((void **)&s->blk_len, s->nblocks, sizeof *s->blk_len, BB_BYTES) ||
        !grow((void **)&s->blk_count, s->nblocks, sizeof *s->blk_count, BB_BYTES) ||
        !grow((void **)&s->blk_frame, s->nblocks, sizeof *s->blk_frame, BB_BYTES))
        return;
    s->blk_off[s->nblocks] = at;
    s->blk_len[s->nblocks] = len;
    s->blk_count[s->nblocks] = count;
    s->blk_frame[s->nblocks] = frame;
    s->nblocks++;
}

static int32_t sound_of_id(const qt_flash *f, uint16_t id)
{
    for (int i = 0; i < f->nsounds; i++)
        if (f->sounds[i].tl < 0 && f->sounds[i].id == id)
            return i;
    return -1;
}

void fls_free(qt_flash *f)
{
    for (int i = 0; i < f->nsounds; i++) {
        fl_sound *s = &f->sounds[i];
        bb_free(s->pcm);
        bb_free(s->blk_off);
        bb_free(s->blk_len);
        bb_free(s->blk_count);
        bb_free(s->blk_start);
        bb_free(s->blk_frame);
    }
    bb_free(f->sounds);
    bb_free(f->voices);
    f->sounds = NULL;
    f->voices = NULL;
    f->nsounds = f->nvoices = 0;
}

bool qt_flash_has_sound(const qt_flash *f) { return f && f->nsounds > 0; }

/* ---- Starting and stopping ---- */

static void remove_voice(qt_flash *f, int i)
{
    memmove(&f->voices[i], &f->voices[i + 1], (size_t)(f->nvoices - i - 1) * sizeof *f->voices);
    f->nvoices--;
}

static bool clip_alive(const qt_flash *f, int32_t clip, uint32_t gen)
{
    return clip >= 0 && clip < f->nclips && f->clips[clip].used && f->clips[clip].gen == gen;
}

/* A voice for a sound, decoded first; held when the movie stands still
 * and no one clicked (it plays if the movie plays on from this frame). */
static fl_voice *new_voice(qt_flash *f, int32_t snd, int32_t clip)
{
    if (snd < 0 || snd >= f->nsounds || !decode(f, &f->sounds[snd]))
        return NULL;
    if (f->nvoices >= MAX_VOICES) { /* the oldest event sound makes room */
        int i = 0;
        while (i < f->nvoices && f->voices[i].stream)
            i++;
        if (i == f->nvoices)
            return NULL;
        remove_voice(f, i);
    }
    fl_voice *g = bb_realloc(f->voices, (size_t)(f->nvoices + 1) * sizeof *g, BB_TAG(fl_voice));
    if (!g)
        return NULL;
    f->voices = g;
    fl_voice *v = &g[f->nvoices++];
    memset(v, 0, sizeof *v);
    v->snd = snd;
    v->clip = clip_alive(f, clip, clip >= 0 && clip < f->nclips ? f->clips[clip].gen : 0) ? clip : -1;
    v->gen = v->clip >= 0 ? f->clips[v->clip].gen : 0;
    v->out = f->sounds[snd].frames;
    v->want = -1;
    if (!f->snd_live && !f->snd_event) {
        v->held = true;
        v->held_frame = f->snd_frame ? f->snd_frame : f->clips[0].frame;
    }
    return v;
}

void fls_stop(qt_flash *f, int32_t snd, int32_t clip, bool any_clip)
{
    for (int i = 0; i < f->nvoices;) {
        const fl_voice *v = &f->voices[i];
        if ((snd < 0 || v->snd == snd) && (any_clip || v->clip == clip))
            remove_voice(f, i);
        else
            i++;
    }
}

void qt_flash_stop_sounds(qt_flash *f)
{
    if (f)
        fls_stop(f, -1, -1, true);
}

/* A sound by its sound info (StartSound's, a button's): stop it, don't
 * start it again, in and out points (44.1 kHz frames), loops, an envelope. */
static void start_info(qt_flash *f, int32_t clip, uint16_t id, uint32_t at, uint32_t end)
{
    int32_t snd = sound_of_id(f, id);
    if (snd < 0)
        return;
    uint8_t flags = at < end ? f->swf[at++] : 0;
    if (flags & 0x20) { /* SyncStop */
        fls_stop(f, snd, -1, true);
        return;
    }
    if (flags & 0x10) /* SyncNoMultiple */
        for (int i = 0; i < f->nvoices; i++)
            if (f->voices[i].snd == snd && !f->voices[i].held)
                return;
    uint32_t in = 0, out = UINT32_MAX, loops = 1, env_at = 0;
    int nenv = 0;
    if ((flags & 1) && at + 4 <= end)
        in = le32(f->swf + at), at += 4;
    if ((flags & 2) && at + 4 <= end)
        out = le32(f->swf + at), at += 4;
    if ((flags & 4) && at + 2 <= end)
        loops = le16(f->swf + at), at += 2;
    if ((flags & 8) && at < end) {
        nenv = f->swf[at++];
        env_at = at;
        if (at + (uint32_t)nenv * 8 > end)
            nenv = (int)((end - at) / 8);
    }
    fl_voice *v = new_voice(f, snd, clip);
    if (!v)
        return;
    const fl_sound *s = &f->sounds[snd];
    double scale = s->rate / OUT_RATE;
    v->in = fmin(in * scale, s->frames);
    if (out != UINT32_MAX)
        v->out = fmax(v->in, fmin(out * scale, s->frames));
    v->pos = v->in;
    v->loops = loops > 1 ? (int)loops - 1 : 0;
    v->env_at = env_at;
    v->nenv = nenv;
}

/* StartSound: the sound's ID and its sound info. */
void fls_start_tag(qt_flash *f, int32_t clip, uint32_t at, uint32_t len)
{
    if (len >= 3)
        start_info(f, clip, le16(f->swf + at), at + 2, at + len);
}

/* A frame of a timeline with a stream shown: the stream is put where the
 * frame's block starts, and may play to its end. */
void fls_stream_frame(qt_flash *f, int32_t clip, int frame)
{
    if (clip < 0 || clip >= f->nclips || !f->clips[clip].used)
        return;
    const fl_timeline *tl = &f->tls[f->clips[clip].tl];
    if (!tl->stream1)
        return;
    int32_t snd = tl->stream1 - 1;
    fl_sound *s = &f->sounds[snd];
    if (!s->nblocks)
        return;
    int lo = 0, hi = s->nblocks - 1;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (s->blk_frame[mid] < frame)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (s->blk_frame[lo] != frame || !decode(f, s))
        return;
    double from = fmin(s->blk_start[lo], s->frames), to = lo + 1 < s->nblocks ? fmin(s->blk_start[lo + 1], s->frames) : s->frames;
    fl_voice *v = NULL;
    for (int i = 0; i < f->nvoices && !v; i++)
        if (f->voices[i].stream && f->voices[i].clip == clip && f->voices[i].gen == f->clips[clip].gen)
            v = &f->voices[i];
    if (!v) {
        v = new_voice(f, snd, clip);
        if (!v)
            return;
        v->stream = true;
        v->pos = from;
    } else if (v->held) {
        v->held_frame = f->snd_frame ? f->snd_frame : f->clips[0].frame;
    }
    v->want = from;
    v->until = to;
}

/* A button's transition: its DefineButtonSound's sound for it, if any
 * (over up to idle, idle to over up, over up to over down, over down to
 * over up, in that order). */
void fls_button(qt_flash *f, int32_t clip, const fl_button *bt, uint32_t cond)
{
    static const uint32_t order[4] = { BC_OVER_UP_TO_IDLE, BC_IDLE_TO_OVER_UP, BC_OVER_UP_TO_OVER_DOWN,
                                       BC_OVER_DOWN_TO_OVER_UP };
    if (!bt->snd_len)
        return;
    uint32_t at = bt->snd_at, end = bt->snd_at + bt->snd_len;
    for (int i = 0; i < 4 && at + 2 <= end; i++) {
        uint16_t id = le16(f->swf + at);
        at += 2;
        if (!id)
            continue;
        uint32_t info = at;
        uint8_t flags = at < end ? f->swf[at++] : 0;
        at += (flags & 1 ? 4u : 0) + (flags & 2 ? 4u : 0) + (flags & 4 ? 2u : 0);
        if ((flags & 8) && at < end)
            at += 1 + 8u * f->swf[at];
        if (at > end)
            at = end;
        if (cond & order[i])
            start_info(f, clip, id, info, at);
    }
}

/* attachSound's name: an exported sound. */
int32_t fls_export(qt_flash *f, const char *name)
{
    for (int i = 0; name && i < f->nexports; i++)
        if (!strcasecmp(f->exports[i].name, name))
            return sound_of_id(f, (uint16_t)f->exports[i].frame);
    return -1;
}

/* Sound.start(secondOffset, loops). */
void fls_play(qt_flash *f, int32_t snd, int32_t clip, double offset_s, int loops)
{
    fl_voice *v = new_voice(f, snd, clip);
    if (!v)
        return;
    const fl_sound *s = &f->sounds[snd];
    v->in = offset_s > 0 ? fmin(offset_s * s->rate, s->frames) : 0;
    v->pos = v->in;
    v->loops = loops > 1 ? loops - 1 : 0;
}

/* The transform Sound objects set on a clip's sounds (-1: every sound's). */
fl_sndtr *fls_transform(qt_flash *f, int32_t clip)
{
    fl_sndtr *t = clip >= 0 && clip < f->nclips && f->clips[clip].used ? &f->clips[clip].snd : &f->gsnd;
    if (!t->set)
        *t = (fl_sndtr){ true, 100, 0, 100, 0, 100, 0 };
    return t;
}

/* ---- Mixing ---- */

/* m: the left output from left and right, then the right's; a transform
 * applied after it. */
static void transform(const fl_sndtr *t, float m[4])
{
    if (!t->set)
        return;
    float vl = t->vol / 100 * (t->pan > 0 ? 1 - t->pan / 100 : 1), vr = t->vol / 100 * (t->pan < 0 ? 1 + t->pan / 100 : 1);
    float a[4] = { t->ll / 100 * vl, t->rl / 100 * vl, t->lr / 100 * vr, t->rr / 100 * vr };
    float r[4] = { a[0] * m[0] + a[1] * m[2], a[0] * m[1] + a[1] * m[3], a[2] * m[0] + a[3] * m[2],
                   a[2] * m[1] + a[3] * m[3] };
    memcpy(m, r, sizeof r);
}

/* A voice's gains: its clip's transform and those around it, then every
 * sound's. */
static void gains(const qt_flash *f, const fl_voice *v, float m[4])
{
    m[0] = m[3] = 1;
    m[1] = m[2] = 0;
    if (clip_alive(f, v->clip, v->gen))
        for (int32_t c = v->clip, n = 0; c >= 0 && c < f->nclips && f->clips[c].used && n < 64; c = f->clips[c].parent, n++)
            transform(&f->clips[c].snd, m);
    transform(&f->gsnd, m);
}

/* The envelope's levels (0 to 1) at a time: straight between its points. */
static void envelope(const qt_flash *f, const fl_voice *v, double t, float *l, float *r)
{
    const uint8_t *e = f->swf + v->env_at;
    int i = 0;
    while (i < v->nenv && le32(e + 8 * i) <= t)
        i++;
    if (i == 0 || i == v->nenv) {
        const uint8_t *p = e + 8 * (i ? i - 1 : 0);
        *l = le16(p + 4) / 32768.0f;
        *r = le16(p + 6) / 32768.0f;
        return;
    }
    const uint8_t *a = e + 8 * (i - 1), *b = e + 8 * i;
    double t0 = le32(a), t1 = le32(b), u = t1 > t0 ? (t - t0) / (t1 - t0) : 1;
    *l = (float)((le16(a + 4) + (le16(b + 4) - le16(a + 4)) * u) / 32768.0);
    *r = (float)((le16(a + 6) + (le16(b + 6) - le16(a + 6)) * u) / 32768.0);
}

/* One voice into the mix; whether it has finished.  *sounded: it played. */
static bool mix_voice(qt_flash *f, fl_voice *v, float *mix, int frames, int lead, bool *sounded)
{
    const fl_sound *s = &f->sounds[v->snd];
    if (!s->decoded || !s->frames || v->out <= v->in)
        return true;
    double step = s->rate / OUT_RATE;
    double limit = INFINITY;
    if (v->stream) {
        /* with its frames: heard where the frame shown says, lead from now */
        if (v->want >= 0) {
            double target = v->want + lead * step;
            if (fabs(v->pos - target) > s->rate * 0.12)
                v->pos = target;
            v->want = -1;
        }
        limit = v->until + lead * step + s->rate * 0.1;
    }
    float m[4];
    gains(f, v, m);
    int nch = s->nch;
    for (int i = 0; i < frames; i++) {
        if (v->pos >= v->out) {
            if (v->loops <= 0)
                return true;
            v->loops--;
            v->pos = v->in + fmod(v->pos - v->out, v->out - v->in);
        }
        if (v->pos >= limit)
            return false; /* waiting for its timeline's next frame */
        uint32_t k = (uint32_t)v->pos;
        float u = (float)(v->pos - k);
        uint32_t k1 = k + 1 < s->frames ? k + 1 : k;
        const int16_t *a = s->pcm + (size_t)k * (size_t)nch, *b = s->pcm + (size_t)k1 * (size_t)nch;
        float l = (a[0] + (b[0] - a[0]) * u) / 32768.0f;
        float r = nch == 2 ? (a[1] + (b[1] - a[1]) * u) / 32768.0f : l;
        if (v->nenv) {
            float el, er;
            envelope(f, v, v->heard, &el, &er);
            l *= el;
            r *= er;
        }
        mix[2 * i] += m[0] * l + m[1] * r;
        mix[2 * i + 1] += m[2] * l + m[3] * r;
        v->pos += step;
        v->heard += 1;
        *sounded = true;
    }
    return false;
}

bool qt_flash_sound(qt_flash *f, float *mix, int frames, int lead, bool playing)
{
    if (!f)
        return false;
    f->snd_live = playing;
    bool sounded = false;
    for (int i = 0; i < f->nvoices;) {
        fl_voice *v = &f->voices[i];
        bool drop = false;
        if (v->held) {
            /* the frame it was started on plays: it does too */
            if (v->held_frame != f->clips[0].frame)
                drop = true;
            else if (playing)
                v->held = false;
        }
        if (v->stream && ((!playing && !v->held) || !clip_alive(f, v->clip, v->gen)))
            drop = true;
        if (!drop && !v->held)
            drop = mix_voice(f, v, mix, frames, lead, &sounded);
        if (drop)
            remove_voice(f, i);
        else
            i++;
    }
    return sounded;
}
