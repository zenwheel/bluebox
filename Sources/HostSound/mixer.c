/*
 * The Sound Manager's channels mixed for the host's output (host_sound.h):
 * what AVAudioEngine's player nodes and main mixer do on macOS, for a host
 * that has only a stream to fill.
 *
 * Called from two threads: the machine's (play, stop) and the output's
 * (render).  One lock guards the voices; nothing is allocated or freed
 * while the output holds it but the buffers it has played, which go on a
 * list the machine's thread frees.
 */
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host_sound.h"

/* Past this many voices, those played out for a second go when another
 * channel comes (a game's SndPlay with no channel opens one a sound). */
#define SWEEP_ABOVE 16
#define IDLE_GRACE_NS 1000000000ull
/* More waiting than this when a buffer comes is sound that fell behind. */
#define MAX_BACKLOG 0.5

typedef struct buf {
    struct buf *next;
    int frames;
    float s[]; /* interleaved, the voice's channels */
} buf;

typedef struct {
    int id;
    int nch;
    double rate;
    float volume;
    buf *head, *tail;
    double pos;      /* source frames into head */
    int64_t queued;  /* source frames in the list */
    uint64_t until;  /* when what it was given will have played (monotonic ns) */
} voice;

struct hs_mixer {
    pthread_mutex_t lock;
    double rate;
    voice *v;
    int nv, cap;
    bool paused;
    buf *played; /* to free, outside render */
    hs_music *music;
};

static uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

hs_mixer *hs_mixer_new(double rate)
{
    if (!(rate > 0))
        return NULL;
    hs_mixer *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    pthread_mutex_init(&m->lock, NULL);
    m->rate = rate;
    return m;
}

static void free_list(buf *b)
{
    while (b) {
        buf *n = b->next;
        free(b);
        b = n;
    }
}

/* Held: the voice's buffers moved to the played list. */
static void voice_drop(hs_mixer *m, voice *v)
{
    if (v->tail) {
        v->tail->next = m->played;
        m->played = v->head;
    }
    v->head = v->tail = NULL;
    v->pos = 0;
    v->queued = 0;
    v->until = 0;
}

void hs_mixer_free(hs_mixer *m)
{
    if (!m)
        return;
    for (int i = 0; i < m->nv; i++)
        free_list(m->v[i].head);
    free_list(m->played);
    free(m->v);
    pthread_mutex_destroy(&m->lock);
    free(m);
}

double hs_mixer_rate(const hs_mixer *m) { return m ? m->rate : 0; }

static voice *find(hs_mixer *m, int id)
{
    for (int i = 0; i < m->nv; i++)
        if (m->v[i].id == id)
            return &m->v[i];
    return NULL;
}

/* Held: the voices whose sound should have played out a while ago removed
 * (by the wall's clock, as the players on macOS: what one still holds was
 * never going to be heard in time). */
static void sweep(hs_mixer *m, uint64_t now)
{
    int j = 0;
    for (int i = 0; i < m->nv; i++) {
        voice *v = &m->v[i];
        if (v->until + IDLE_GRACE_NS < now) {
            voice_drop(m, v);
            continue;
        }
        m->v[j++] = *v;
    }
    m->nv = j;
}

static double voice_backlog(const voice *v)
{
    return v->rate > 0 ? ((double)v->queued - v->pos) / v->rate : 0;
}

void hs_mixer_play(hs_mixer *m, int channel, const int16_t *pcm, int frames, int channels, double rate,
                   float volume)
{
    if (!m)
        return;
    if (!pcm) {
        hs_mixer_stop(m, channel);
        return;
    }
    if (frames <= 0 || channels < 1 || channels > 2 || !isfinite(rate) || rate <= 0 || rate > 192000)
        return;
    buf *b = malloc(sizeof *b + sizeof(float) * (size_t)frames * (size_t)channels);
    if (!b)
        return;
    b->next = NULL;
    b->frames = frames;
    for (long i = 0; i < (long)frames * channels; i++)
        b->s[i] = (float)pcm[i] / 32768.0f;
    double seconds = frames / rate;

    pthread_mutex_lock(&m->lock);
    uint64_t now = mono_ns();
    voice *v = find(m, channel);
    if (!v) {
        if (m->nv >= SWEEP_ABOVE && !m->paused)
            sweep(m, now);
        if (m->nv == m->cap) {
            int cap = m->cap ? m->cap * 2 : 8;
            voice *nv = realloc(m->v, sizeof *nv * (size_t)cap);
            if (!nv) {
                pthread_mutex_unlock(&m->lock);
                free(b);
                return;
            }
            m->v = nv;
            m->cap = cap;
        }
        v = &m->v[m->nv++];
        memset(v, 0, sizeof *v);
        v->id = channel;
        v->nch = channels;
        v->rate = rate;
    } else if (v->nch != channels || v->rate != rate) {
        voice_drop(m, v); /* another format: a new player, as on macOS */
        v->nch = channels;
        v->rate = rate;
    }
    v->until = (v->until > now ? v->until : now) + (uint64_t)(seconds * 1e9);
    /* Sound that piled up while the output couldn't keep up (it starting,
     * or the machine running ahead of the wall) would keep everything
     * after it late: dropped, and on from this buffer. */
    if (!m->paused && voice_backlog(v) > MAX_BACKLOG) {
        voice_drop(m, v);
        v->until = now + (uint64_t)(seconds * 1e9);
    }
    v->volume = volume;
    if (v->tail)
        v->tail->next = b;
    else
        v->head = b;
    v->tail = b;
    v->queued += frames;
    buf *played = m->played; /* what render played, and what was dropped */
    m->played = NULL;
    pthread_mutex_unlock(&m->lock);
    free_list(played);
}

void hs_mixer_stop(hs_mixer *m, int channel)
{
    if (!m)
        return;
    pthread_mutex_lock(&m->lock);
    voice *v = find(m, channel);
    if (v)
        voice_drop(m, v);
    buf *played = m->played;
    m->played = NULL;
    pthread_mutex_unlock(&m->lock);
    free_list(played);
}

void hs_mixer_stop_all(hs_mixer *m)
{
    if (!m)
        return;
    pthread_mutex_lock(&m->lock);
    for (int i = 0; i < m->nv; i++)
        voice_drop(m, &m->v[i]);
    buf *played = m->played;
    m->played = NULL;
    pthread_mutex_unlock(&m->lock);
    free_list(played);
}

void hs_mixer_set_paused(hs_mixer *m, bool paused)
{
    if (!m)
        return;
    pthread_mutex_lock(&m->lock);
    if (m->paused && !paused) {
        /* What waited plays from now (and may not be swept before). */
        uint64_t now = mono_ns();
        for (int i = 0; i < m->nv; i++)
            if (m->v[i].head)
                m->v[i].until = now + (uint64_t)(voice_backlog(&m->v[i]) * 1e9);
    }
    m->paused = paused;
    pthread_mutex_unlock(&m->lock);
}

void hs_mixer_set_music(hs_mixer *m, hs_music *music)
{
    if (!m)
        return;
    pthread_mutex_lock(&m->lock);
    m->music = music;
    pthread_mutex_unlock(&m->lock);
}

int hs_mixer_voices(hs_mixer *m)
{
    if (!m)
        return 0;
    pthread_mutex_lock(&m->lock);
    int n = m->nv;
    pthread_mutex_unlock(&m->lock);
    return n;
}

double hs_mixer_backlog(hs_mixer *m, int channel)
{
    if (!m)
        return 0;
    pthread_mutex_lock(&m->lock);
    voice *v = find(m, channel);
    double s = v ? voice_backlog(v) : 0;
    pthread_mutex_unlock(&m->lock);
    return s;
}

/* Held: the voice's frame k frames on from its head buffer's start (k may
 * reach into the buffers after it); false past the last. */
static bool frame_at(const voice *v, int64_t k, float *l, float *r)
{
    for (const buf *b = v->head; b; b = b->next) {
        if (k < b->frames) {
            const float *f = b->s + k * v->nch;
            *l = f[0];
            *r = v->nch > 1 ? f[1] : f[0];
            return true;
        }
        k -= b->frames;
    }
    return false;
}

/* Held: the voice mixed into out, linearly interpolated from its rate. */
static void voice_render(hs_mixer *m, voice *v, float *out, int frames)
{
    double step = v->rate / m->rate;
    float vol = v->volume;
    for (int i = 0; i < frames && v->head; i++) {
        int64_t k = (int64_t)v->pos;
        float frac = (float)(v->pos - (double)k);
        float l0, r0, l1, r1;
        if (!frame_at(v, k, &l0, &r0))
            break;
        if (!frame_at(v, k + 1, &l1, &r1)) {
            l1 = l0;
            r1 = r0;
        }
        out[2 * i] += (l0 + (l1 - l0) * frac) * vol;
        out[2 * i + 1] += (r0 + (r1 - r0) * frac) * vol;
        v->pos += step;
        while (v->head && v->pos >= v->head->frames) {
            buf *b = v->head;
            v->pos -= b->frames;
            v->queued -= b->frames;
            v->head = b->next;
            if (!v->head)
                v->tail = NULL;
            b->next = m->played;
            m->played = b;
        }
    }
    if (!v->head) {
        v->pos = 0;
        v->queued = 0;
    }
}

void hs_mixer_render(hs_mixer *m, float *out, int frames)
{
    if (frames <= 0)
        return;
    memset(out, 0, sizeof(float) * 2 * (size_t)frames);
    if (!m)
        return;
    pthread_mutex_lock(&m->lock);
    if (!m->paused)
        for (int i = 0; i < m->nv; i++)
            if (m->v[i].head)
                voice_render(m, &m->v[i], out, frames);
    if (!m->paused) /* (the music's own lock is never held while taking this one) */
        hs_music_render(m->music, out, frames);
    pthread_mutex_unlock(&m->lock);
    for (long i = 0; i < 2L * frames; i++) /* clipped, as the device would */
        out[i] = out[i] > 1.0f ? 1.0f : out[i] < -1.0f ? -1.0f : out[i];
}
