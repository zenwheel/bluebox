/*
 * The host's General MIDI synthesizer where there is no Apple DLS synth
 * (Linux): FluidSynth with a General MIDI SoundFont, mixed as a source of
 * its own into the mixer (host_sound.h).
 *
 * macOS gives each of the machine's synthesizers (a movie's music, the
 * note allocator, a tune player, the MIDI Manager's) a DLS synth of its
 * own.  Here one FluidSynth synthesizer has eight blocks of sixteen
 * channels, a block for each of the machine's synthesizers (the least
 * lately used given to a new one), so the SoundFont is loaded once.
 * (Not sixteen: FluidSynth 2.3 with 256 channels crashes on the first
 * channel message to a synthesizer made after another was deleted.)
 *
 * The machine sends its MIDI a little ahead, each message with its delay;
 * they wait on a queue in the order they are due, counted in the output's
 * frames, and the render plays each at its frame, so their timing is the
 * output's clock (an offline mix, the machine's).  libfluidsynth is opened
 * with dlopen, so only its headers are needed to build; the SoundFont is
 * loaded on a thread of its own as the synthesizer is made, and what comes
 * before it is ready waits (notes due more than a quarter second before
 * are left out).
 */
#include "host_sound.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BLOCKS 8
#define MAX_QUEUED 65536 /* a run whose output stopped pulling: the rest dropped */

/* ---- The SoundFont ---- */

/* Where the distributions put a General MIDI SoundFont: Debian's and
 * Ubuntu's fluid-soundfont-gm (and its alternatives link), Arch's
 * soundfont-fluid, Fedora's fluid-soundfont-gm, then smaller ones. */
static const char *const soundfonts[] = {
    "/usr/share/sounds/sf2/FluidR3_GM.sf2",
    "/usr/share/soundfonts/FluidR3_GM.sf2",
    "/usr/share/soundfonts/FluidR3_GM2-2.sf2",
    "/usr/share/sounds/sf2/default-GM.sf2",
    "/usr/share/soundfonts/default.sf2",
    "/usr/share/sounds/sf3/default-GM.sf3",
    "/usr/share/soundfonts/default.sf3",
    "/usr/share/sounds/sf2/FluidR3_GS.sf2",
    "/usr/share/sounds/sf3/MuseScore_General.sf3",
    "/usr/share/sounds/sf2/TimGM6mb.sf2",
};

static bool regular_file(const char *path)
{
    struct stat st;
    return path && *path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

bool hs_soundfont_path(char *path, size_t len)
{
    const char *env = getenv("BLUEBOX_SOUNDFONT");
    if (env && *env) { /* named: that one or none */
        if (!regular_file(env))
            return false;
        snprintf(path, len, "%s", env);
        return true;
    }
    char user[1024];
    const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (data && *data)
        snprintf(user, sizeof user, "%s/soundfonts/default.sf2", data);
    else if (home && *home)
        snprintf(user, sizeof user, "%s/.local/share/soundfonts/default.sf2", home);
    else
        user[0] = 0;
    if (regular_file(user)) {
        snprintf(path, len, "%s", user);
        return true;
    }
    for (size_t i = 0; i < sizeof soundfonts / sizeof *soundfonts; i++)
        if (regular_file(soundfonts[i])) {
            snprintf(path, len, "%s", soundfonts[i]);
            return true;
        }
    return false;
}

#if defined(__linux__) && __has_include(<fluidsynth.h>)
#include <dlfcn.h>
#include <fluidsynth.h>

/* The library's calls, found by name when it is opened. */
#define FS_CALLS(X) \
    X(new_fluid_settings) X(delete_fluid_settings) X(fluid_settings_setnum) X(fluid_settings_setint) \
    X(new_fluid_synth) X(delete_fluid_synth) X(fluid_synth_sfload) X(fluid_synth_write_float) \
    X(fluid_synth_noteon) X(fluid_synth_noteoff) X(fluid_synth_cc) X(fluid_synth_program_change) \
    X(fluid_synth_pitch_bend) X(fluid_synth_channel_pressure) X(fluid_synth_key_pressure) \
    X(fluid_synth_set_channel_type) X(fluid_set_log_function)
#define FS_DECLARE(name) static __typeof__(name) *p_##name;
FS_CALLS(FS_DECLARE)

static pthread_mutex_t lib_lock = PTHREAD_MUTEX_INITIALIZER;
static bool lib_tried, lib_ok;
static char lib_failure[200];

static bool open_library(void)
{
    if (lib_tried)
        return lib_ok;
    lib_tried = true;
    const char *env = getenv("BLUEBOX_LIBFLUIDSYNTH");
    const char *names[] = { env && *env ? env : "libfluidsynth.so.3", "libfluidsynth.so.2" };
    void *lib = NULL;
    for (size_t i = 0; i < (env && *env ? 1u : 2u) && !lib; i++)
        lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        snprintf(lib_failure, sizeof lib_failure, "no FluidSynth library (%s)", dlerror());
        return false;
    }
#define FS_FIND(name) \
    if (!(p_##name = (__typeof__(name) *)dlsym(lib, #name))) { \
        snprintf(lib_failure, sizeof lib_failure, "the FluidSynth library has no %s", #name); \
        return false; \
    }
    FS_CALLS(FS_FIND)
    /* Its complaints (FluidR3's modulators it doesn't know, a preset a
     * SoundFont lacks) are not the run's business; ours say what failed. */
    p_fluid_set_log_function(FLUID_ERR, NULL, NULL);
    p_fluid_set_log_function(FLUID_WARN, NULL, NULL);
    p_fluid_set_log_function(FLUID_INFO, NULL, NULL);
    p_fluid_set_log_function(FLUID_DBG, NULL, NULL);
    lib_ok = true;
    return true;
}

bool hs_fluidsynth_available(char *why, size_t whylen)
{
    pthread_mutex_lock(&lib_lock);
    bool ok = open_library();
    if (!ok && why && whylen)
        snprintf(why, whylen, "%s", lib_failure);
    pthread_mutex_unlock(&lib_lock);
    return ok;
}

typedef struct {
    uint64_t at;   /* the output's frame it is due at */
    uint32_t seq;  /* the order sent, among those due together */
    int32_t id;    /* the machine's synthesizer */
    int16_t chan;  /* FluidSynth's channel (its block's) */
    uint8_t status, data1, data2;
} pending;

struct hs_music {
    pthread_mutex_t lock;
    double rate;
    char soundfont[1024];
    pthread_t loader;
    bool joined;              /* the loader waited for (hs_music_wait or _free) */
    fluid_settings_t *settings;
    fluid_synth_t *synth;     /* set when loaded, under the lock */
    bool failed;              /* loading failed */
    char failure[200];
    uint64_t frame;           /* frames rendered */
    pending *q;               /* in the order due */
    int nq, capq;
    uint32_t seq;
    struct {
        int32_t id;
        bool used;
        uint64_t last;
    } block[BLOCKS];
    uint64_t clock;
    float *tmp;
    int tmp_frames;
};

static void apply(hs_music *m, const pending *e)
{
    fluid_synth_t *s = m->synth;
    int ch = e->chan;
    uint8_t d1 = e->data1 & 127, d2 = e->data2 & 127;
    switch (e->status & 0xF0) {
    case 0x80: p_fluid_synth_noteoff(s, ch, d1); break;
    case 0x90:
        if (d2)
            p_fluid_synth_noteon(s, ch, d1, d2);
        else
            p_fluid_synth_noteoff(s, ch, d1);
        break;
    case 0xA0: p_fluid_synth_key_pressure(s, ch, d1, d2); break;
    case 0xB0: p_fluid_synth_cc(s, ch, d1, d2); break;
    case 0xC0: p_fluid_synth_program_change(s, ch, d1); break;
    case 0xD0: p_fluid_synth_channel_pressure(s, ch, d1); break;
    case 0xE0: p_fluid_synth_pitch_bend(s, ch, d1 | d2 << 7); break;
    default: break;
    }
}

/* Held: a block's channels as new, General MIDI's: drums on its tenth. */
static void block_reset(hs_music *m, int b)
{
    for (int i = 0; i < 16; i++) {
        int ch = b * 16 + i;
        p_fluid_synth_cc(m->synth, ch, 120, 0); /* all sound off */
        p_fluid_synth_cc(m->synth, ch, 121, 0); /* reset all controllers */
        p_fluid_synth_cc(m->synth, ch, 0, 0);   /* bank 0 */
        p_fluid_synth_pitch_bend(m->synth, ch, 8192);
        p_fluid_synth_set_channel_type(m->synth, ch, i == 9 ? CHANNEL_TYPE_DRUM : CHANNEL_TYPE_MELODIC);
        p_fluid_synth_program_change(m->synth, ch, 0);
    }
}

/* libinstpatch (FluidSynth's DLS loader), set up by FluidSynth's first
 * synthesizer, installs an enum property whose default is not in its enum;
 * GLib 2.86 and later say so in four GLib-GObject criticals on every run
 * (Ubuntu 26.04), about a property nothing here uses.  They are left out
 * while that synthesizer is made, through GLib's own log handlers, found
 * in the process (GTK's GLib, which libinstpatch uses too); other GObject
 * criticals in those milliseconds go with them. */
typedef void (*glib_log_fn)(const char *domain, int level, const char *message, void *data);

static void quiet_log(const char *domain, int level, const char *message, void *data)
{
    (void)domain, (void)level, (void)message, (void)data;
}

static void *process_symbol(const char *name)
{
    void *self = dlopen(NULL, RTLD_LAZY);
    void *f = self ? dlsym(self, name) : NULL;
    if (self)
        dlclose(self);
    return f;
}

static unsigned quiet_gobject(void)
{
    unsigned (*set)(const char *, int, glib_log_fn, void *) =
        (unsigned (*)(const char *, int, glib_log_fn, void *))process_symbol("g_log_set_handler");
    return set ? set("GLib-GObject", 1 << 3 /* G_LOG_LEVEL_CRITICAL */, quiet_log, NULL) : 0;
}

static void unquiet_gobject(unsigned id)
{
    void (*remove)(const char *, unsigned) = (void (*)(const char *, unsigned))process_symbol("g_log_remove_handler");
    if (id && remove)
        remove("GLib-GObject", id);
}

static void *load(void *arg)
{
    hs_music *m = arg;
    fluid_settings_t *settings = p_new_fluid_settings();
    fluid_synth_t *synth = NULL;
    const char *why = NULL;
    if (!settings) {
        why = "FluidSynth's settings";
    } else {
        p_fluid_settings_setnum(settings, "synth.sample-rate", m->rate);
        p_fluid_settings_setint(settings, "synth.midi-channels", BLOCKS * 16);
        p_fluid_settings_setint(settings, "synth.lock-memory", 0);
        p_fluid_settings_setnum(settings, "synth.gain", 0.5);
        unsigned quiet = quiet_gobject();
        synth = p_new_fluid_synth(settings);
        unquiet_gobject(quiet);
        if (!synth)
            why = "FluidSynth would not make a synthesizer";
        else if (p_fluid_synth_sfload(synth, m->soundfont, 1) == FLUID_FAILED)
            why = "FluidSynth could not load the SoundFont";
    }
    pthread_mutex_lock(&m->lock);
    if (why) {
        snprintf(m->failure, sizeof m->failure, "%s (%s)", why, m->soundfont);
        m->failed = true;
        if (synth)
            p_delete_fluid_synth(synth);
        if (settings)
            p_delete_fluid_settings(settings);
    } else {
        m->settings = settings;
        m->synth = synth;
        for (int b = 0; b < BLOCKS; b++)
            block_reset(m, b);
    }
    pthread_mutex_unlock(&m->lock);
    return NULL;
}

hs_music *hs_music_new(double rate, const char *soundfont, char *err, size_t errlen)
{
    if (!(rate >= 8000 && rate <= 96000)) {
        if (err && errlen)
            snprintf(err, errlen, "no synthesizer at %.0f Hz", rate);
        return NULL;
    }
    if (!hs_fluidsynth_available(err, errlen))
        return NULL;
    char path[1024];
    if (soundfont && *soundfont)
        snprintf(path, sizeof path, "%s", soundfont);
    else if (!hs_soundfont_path(path, sizeof path)) {
        if (err && errlen) {
            const char *env = getenv("BLUEBOX_SOUNDFONT");
            if (env && *env)
                snprintf(err, errlen, "no SoundFont at %s (BLUEBOX_SOUNDFONT)", env);
            else
                snprintf(err, errlen, "no General MIDI SoundFont (install fluid-soundfont-gm, or set "
                                      "BLUEBOX_SOUNDFONT to an .sf2)");
        }
        return NULL;
    }
    hs_music *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    pthread_mutex_init(&m->lock, NULL);
    m->rate = rate;
    snprintf(m->soundfont, sizeof m->soundfont, "%s", path);
    if (pthread_create(&m->loader, NULL, load, m) != 0) {
        pthread_mutex_destroy(&m->lock);
        free(m);
        if (err && errlen)
            snprintf(err, errlen, "no thread to load the SoundFont on");
        return NULL;
    }
    return m;
}

bool hs_music_wait(hs_music *m, char *why, size_t whylen)
{
    if (!m)
        return false;
    if (!m->joined) {
        pthread_join(m->loader, NULL);
        m->joined = true;
    }
    pthread_mutex_lock(&m->lock);
    bool ok = m->synth != NULL;
    if (!ok && why && whylen)
        snprintf(why, whylen, "%s", m->failure);
    pthread_mutex_unlock(&m->lock);
    return ok;
}

void hs_music_free(hs_music *m)
{
    if (!m)
        return;
    if (!m->joined)
        pthread_join(m->loader, NULL);
    if (m->synth)
        p_delete_fluid_synth(m->synth);
    if (m->settings)
        p_delete_fluid_settings(m->settings);
    free(m->q);
    free(m->tmp);
    pthread_mutex_destroy(&m->lock);
    free(m);
}

/* Held: the events of a synthesizer still waiting dropped. */
static void drop_queued(hs_music *m, int32_t id)
{
    int j = 0;
    for (int i = 0; i < m->nq; i++)
        if (m->q[i].id != id)
            m->q[j++] = m->q[i];
    m->nq = j;
}

/* Held: e put in its place, after everything due at or before it. */
static void enqueue(hs_music *m, pending e)
{
    if (m->nq == m->capq) {
        if (m->capq >= MAX_QUEUED)
            return;
        int cap = m->capq ? m->capq * 2 : 256;
        pending *q = realloc(m->q, sizeof *q * (size_t)cap);
        if (!q)
            return;
        m->q = q;
        m->capq = cap;
    }
    e.seq = m->seq++;
    int i = m->nq;
    while (i > 0 && m->q[i - 1].at > e.at) {
        m->q[i] = m->q[i - 1];
        i--;
    }
    m->q[i] = e;
    m->nq++;
}

/* Held: the block the synthesizer plays on; a new one is given the least
 * lately used (what that one had waiting dropped, its channels reset). */
static int block_of(hs_music *m, int32_t id)
{
    int oldest = 0;
    for (int b = 0; b < BLOCKS; b++) {
        if (m->block[b].used && m->block[b].id == id) {
            m->block[b].last = ++m->clock;
            return b;
        }
        if (!m->block[b].used) {
            oldest = b;
            break;
        }
        if (m->block[b].last < m->block[oldest].last)
            oldest = b;
    }
    int b = oldest;
    if (m->block[b].used) {
        drop_queued(m, m->block[b].id);
        /* Its channels reset at once: as a new synthesizer's. */
        static const uint8_t reset[][3] = { { 0xB0, 120, 0 }, { 0xB0, 121, 0 }, { 0xB0, 0, 0 },
                                            { 0xE0, 0, 64 }, { 0xC0, 0, 0 } };
        for (int ch = 0; ch < 16; ch++)
            for (size_t k = 0; k < sizeof reset / sizeof *reset; k++)
                enqueue(m, (pending){ .at = m->frame, .id = id, .chan = (int16_t)(b * 16 + ch),
                                      .status = reset[k][0], .data1 = reset[k][1], .data2 = reset[k][2] });
    }
    m->block[b].used = true;
    m->block[b].id = id;
    m->block[b].last = ++m->clock;
    return b;
}

void hs_music_send(hs_music *m, int id, const hs_midi_event *events, int n)
{
    if (!m)
        return;
    pthread_mutex_lock(&m->lock);
    if (m->failed) {
        pthread_mutex_unlock(&m->lock);
        return;
    }
    int b = block_of(m, id);
    if (n <= 0) { /* silence: nothing waiting plays, and all notes off now */
        drop_queued(m, id);
        for (int ch = 0; ch < 16; ch++) {
            enqueue(m, (pending){ .at = m->frame, .id = id, .chan = (int16_t)(b * 16 + ch), .status = 0xB0,
                                  .data1 = 123 });
            enqueue(m, (pending){ .at = m->frame, .id = id, .chan = (int16_t)(b * 16 + ch), .status = 0xB0,
                                  .data1 = 120 });
        }
    }
    for (int i = 0; i < n; i++) {
        const hs_midi_event *e = &events[i];
        if (e->status < 0x80 || e->status >= 0xF0)
            continue; /* channel messages only */
        uint64_t delay = e->delay_ms > 0 ? (uint64_t)((double)e->delay_ms * m->rate / 1000.0) : 0;
        enqueue(m, (pending){ .at = m->frame + delay, .id = id, .chan = (int16_t)(b * 16 + (e->status & 15)),
                              .status = e->status, .data1 = e->data1, .data2 = e->data2 });
    }
    pthread_mutex_unlock(&m->lock);
}

void hs_music_render(hs_music *m, float *out, int frames)
{
    if (!m || frames <= 0)
        return;
    pthread_mutex_lock(&m->lock);
    if (!m->synth) { /* loading (what comes waits, and keeps its time), or failed */
        m->frame += (uint64_t)frames;
        pthread_mutex_unlock(&m->lock);
        return;
    }
    if (m->tmp_frames < frames) {
        float *t = realloc(m->tmp, sizeof(float) * 2 * (size_t)frames);
        if (!t) {
            pthread_mutex_unlock(&m->lock);
            return;
        }
        m->tmp = t;
        m->tmp_frames = frames;
    }
    uint64_t late = (uint64_t)(m->rate / 4);
    int pos = 0, head = 0;
    while (pos < frames) {
        uint64_t now = m->frame + (uint64_t)pos;
        while (head < m->nq && m->q[head].at <= now) {
            const pending *e = &m->q[head++];
            /* A note held up by the loading SoundFont is left out. */
            if ((e->status & 0xF0) == 0x90 && e->data2 && e->at + late < now)
                continue;
            apply(m, e);
        }
        int n = frames - pos;
        if (head < m->nq && m->q[head].at - now < (uint64_t)n)
            n = (int)(m->q[head].at - now);
        p_fluid_synth_write_float(m->synth, n, m->tmp, 0, 2, m->tmp, 1, 2);
        for (int i = 0; i < 2 * n; i++)
            out[2 * pos + i] += m->tmp[i];
        pos += n;
    }
    if (head) {
        memmove(m->q, m->q + head, sizeof *m->q * (size_t)(m->nq - head));
        m->nq -= head;
    }
    m->frame += (uint64_t)frames;
    pthread_mutex_unlock(&m->lock);
}

int hs_music_queued(hs_music *m)
{
    if (!m)
        return 0;
    pthread_mutex_lock(&m->lock);
    int n = m->nq;
    pthread_mutex_unlock(&m->lock);
    return n;
}

#else /* no FluidSynth here: the host has its own synthesizer (macOS), or none */

bool hs_fluidsynth_available(char *why, size_t whylen)
{
    if (why && whylen)
        snprintf(why, whylen, "built without FluidSynth");
    return false;
}

hs_music *hs_music_new(double rate, const char *soundfont, char *err, size_t errlen)
{
    hs_fluidsynth_available(err, errlen);
    return NULL;
}

bool hs_music_wait(hs_music *m, char *why, size_t whylen) { return false; }
void hs_music_free(hs_music *m) {}
void hs_music_send(hs_music *m, int id, const hs_midi_event *events, int n) {}
void hs_music_render(hs_music *m, float *out, int frames) {}
int hs_music_queued(hs_music *m) { return 0; }

#endif
