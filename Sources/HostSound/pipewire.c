/*
 * PipeWire streams for the host's sound (host_sound.h): playback pulling
 * the mixer, and capture for the Sound Input Manager.
 *
 * libpipewire-0.3 is opened when sound is first wanted, not linked, so the
 * program starts where it is missing; its headers are only needed to
 * build (the struct layouts, and SPA's pod builders, which are inline).
 * One thread loop, context and connection serve every stream; each
 * stream's process callback runs on PipeWire's data thread (RT_PROCESS):
 * the mixer and the machine's input ring have their own locks.
 */
#include "host_sound.h"

#if defined(__linux__) && __has_include(<pipewire/pipewire.h>)
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

/* The library's calls, found by name when it is opened. */
#define PW_CALLS(X) \
    X(pw_init) X(pw_thread_loop_new) X(pw_thread_loop_get_loop) X(pw_thread_loop_start) \
    X(pw_thread_loop_lock) X(pw_thread_loop_unlock) X(pw_context_new) X(pw_context_connect) \
    X(pw_properties_new) X(pw_stream_new) X(pw_stream_add_listener) X(pw_stream_connect) \
    X(pw_stream_destroy) X(pw_stream_dequeue_buffer) X(pw_stream_queue_buffer) X(pw_stream_set_active)
#define PW_DECLARE(name) static __typeof__(name) *p_##name;
PW_CALLS(PW_DECLARE)

static pthread_mutex_t setup_lock = PTHREAD_MUTEX_INITIALIZER;
static bool tried;
static char failure[160];
static struct pw_thread_loop *loop;
static struct pw_context *context;
static struct pw_core *core;

/* Held: the library opened and a connection made, once; false (and
 * `failure` says why) for good if not. */
static bool setup(void)
{
    if (tried)
        return core != NULL;
    tried = true;
    void *lib = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        snprintf(failure, sizeof failure, "no PipeWire library (%s)", dlerror());
        return false;
    }
#define PW_FIND(name) \
    if (!(p_##name = (__typeof__(name) *)dlsym(lib, #name))) { \
        snprintf(failure, sizeof failure, "the PipeWire library has no %s", #name); \
        return false; \
    }
    PW_CALLS(PW_FIND)
    p_pw_init(NULL, NULL);
    loop = p_pw_thread_loop_new("bluebox-sound", NULL);
    if (!loop) {
        snprintf(failure, sizeof failure, "PipeWire's thread loop: %s", strerror(errno));
        return false;
    }
    context = p_pw_context_new(p_pw_thread_loop_get_loop(loop), NULL, 0);
    if (!context) {
        snprintf(failure, sizeof failure, "PipeWire's context: %s", strerror(errno));
        return false;
    }
    core = p_pw_context_connect(context, NULL, 0);
    if (!core) {
        snprintf(failure, sizeof failure, "no PipeWire server to connect to (%s)", strerror(errno));
        return false;
    }
    if (p_pw_thread_loop_start(loop) < 0) {
        snprintf(failure, sizeof failure, "PipeWire's thread loop did not start");
        core = NULL;
        return false;
    }
    return true;
}

bool hs_pipewire_available(char *why, size_t whylen)
{
    pthread_mutex_lock(&setup_lock);
    bool ok = setup();
    if (!ok && why && whylen)
        snprintf(why, whylen, "%s", failure);
    pthread_mutex_unlock(&setup_lock);
    return ok;
}

struct hs_stream {
    struct pw_stream *stream;
    struct spa_hook listener;
    hs_mixer *mixer;      /* playback */
    hs_input_fn got;      /* capture */
    void *ctx;
    int channels;
    double rate;
    volatile int state;   /* enum pw_stream_state */
    volatile uint64_t cycles;
};

static void on_state(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error)
{
    hs_stream *s = data;
    s->state = state;
    if (state == PW_STREAM_STATE_ERROR)
        fprintf(stderr, "sound: PipeWire stream: %s\n", error ? error : "error");
}

static void on_param(void *data, uint32_t id, const struct spa_pod *param)
{
    hs_stream *s = data;
    struct spa_audio_info_raw info;
    /* The rate and channels a capture stream was given. */
    if (!s->got || !param || id != SPA_PARAM_Format || spa_format_audio_raw_parse(param, &info) < 0)
        return;
    if (info.rate)
        s->rate = info.rate;
    if (info.channels)
        s->channels = (int)info.channels;
}

static void on_playback(void *data)
{
    hs_stream *s = data;
    struct pw_buffer *b = p_pw_stream_dequeue_buffer(s->stream);
    if (!b)
        return;
    struct spa_data *d = &b->buffer->datas[0];
    if (d->data) {
        uint32_t stride = sizeof(float) * 2;
        uint32_t n = d->maxsize / stride;
        if (b->requested && b->requested < n)
            n = (uint32_t)b->requested;
        hs_mixer_render(s->mixer, d->data, (int)n);
        d->chunk->offset = 0;
        d->chunk->stride = (int32_t)stride;
        d->chunk->size = n * stride;
    }
    p_pw_stream_queue_buffer(s->stream, b);
    s->cycles++;
}

static void on_capture(void *data)
{
    hs_stream *s = data;
    struct pw_buffer *b = p_pw_stream_dequeue_buffer(s->stream);
    if (!b)
        return;
    struct spa_data *d = &b->buffer->datas[0];
    if (d->data && d->chunk && s->channels > 0) {
        uint32_t off = d->chunk->offset % (d->maxsize ? d->maxsize : 1);
        uint32_t size = d->chunk->size;
        if (off + size > d->maxsize)
            size = d->maxsize - off;
        int frames = (int)(size / (sizeof(float) * (uint32_t)s->channels));
        if (frames > 0)
            s->got((const float *)((const uint8_t *)d->data + off), frames, s->channels, s->rate, s->ctx);
    }
    p_pw_stream_queue_buffer(s->stream, b);
    s->cycles++;
}

static const struct pw_stream_events playback_events = {
    PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .process = on_playback,
};
static const struct pw_stream_events capture_events = {
    PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .param_changed = on_param, .process = on_capture,
};

static hs_stream *open_stream(const char *name, bool capture, int channels, double rate, struct pw_properties *props,
                              hs_stream *s, char *err, size_t errlen)
{
    s->state = PW_STREAM_STATE_UNCONNECTED;
    s->channels = channels;
    s->rate = rate;
    uint8_t pod[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pod, sizeof pod);
    struct spa_audio_info_raw info = {.format = SPA_AUDIO_FORMAT_F32, .channels = (uint32_t)channels,
                                      .rate = (uint32_t)(rate + 0.5)};
    if (channels == 2) {
        info.position[0] = SPA_AUDIO_CHANNEL_FL;
        info.position[1] = SPA_AUDIO_CHANNEL_FR;
    } else {
        info.position[0] = SPA_AUDIO_CHANNEL_MONO;
    }
    const struct spa_pod *params[1] = {spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info)};

    p_pw_thread_loop_lock(loop);
    s->stream = p_pw_stream_new(core, name, props); /* takes props */
    int r = -1;
    if (s->stream) {
        p_pw_stream_add_listener(s->stream, &s->listener, capture ? &capture_events : &playback_events, s);
        r = p_pw_stream_connect(s->stream, capture ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, PW_ID_ANY,
                                PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                                params, 1);
        if (r < 0) {
            p_pw_stream_destroy(s->stream);
            s->stream = NULL;
        }
    }
    p_pw_thread_loop_unlock(loop);
    if (!s->stream) {
        if (err && errlen)
            snprintf(err, errlen, "PipeWire would not make the stream (%s)", strerror(r < 0 ? -r : errno));
        free(s);
        return NULL;
    }
    return s;
}

hs_stream *hs_output_open(const char *name, hs_mixer *m, int latency, char *err, size_t errlen)
{
    if (!m || !hs_pipewire_available(err, errlen))
        return NULL;
    hs_stream *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->mixer = m;
    char lat[32];
    snprintf(lat, sizeof lat, "%d/%u", latency > 0 ? latency : 1024, (unsigned)(hs_mixer_rate(m) + 0.5));
    struct pw_properties *props = p_pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Game",
        PW_KEY_APP_NAME, "Blue Box", PW_KEY_NODE_LATENCY, lat, NULL);
    return open_stream(name, false, 2, hs_mixer_rate(m), props, s, err, errlen);
}

hs_stream *hs_input_open(const char *name, int channels, double rate, bool sink_monitor, hs_input_fn got, void *ctx,
                         char *err, size_t errlen)
{
    if (!got || channels < 1 || channels > 2 || !(rate > 0) || !hs_pipewire_available(err, errlen))
        return NULL;
    hs_stream *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->got = got;
    s->ctx = ctx;
    struct pw_properties *props = p_pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Communication",
        PW_KEY_APP_NAME, "Blue Box", PW_KEY_STREAM_CAPTURE_SINK, sink_monitor ? "true" : "false", NULL);
    return open_stream(name, true, channels, rate, props, s, err, errlen);
}

void hs_stream_set_active(hs_stream *s, bool active)
{
    if (!s)
        return;
    p_pw_thread_loop_lock(loop);
    p_pw_stream_set_active(s->stream, active);
    p_pw_thread_loop_unlock(loop);
}

bool hs_stream_streaming(hs_stream *s) { return s && s->state == PW_STREAM_STATE_STREAMING; }

uint64_t hs_stream_cycles(hs_stream *s) { return s ? s->cycles : 0; }

void hs_stream_close(hs_stream *s)
{
    if (!s)
        return;
    p_pw_thread_loop_lock(loop);
    p_pw_stream_destroy(s->stream);
    p_pw_thread_loop_unlock(loop);
    free(s);
}

#else /* no PipeWire here: the host has its own sound (macOS), or none */

#include <stdio.h>

bool hs_pipewire_available(char *why, size_t whylen)
{
    if (why && whylen)
        snprintf(why, whylen, "built without PipeWire");
    return false;
}

hs_stream *hs_output_open(const char *name, hs_mixer *m, int latency, char *err, size_t errlen)
{
    hs_pipewire_available(err, errlen);
    return NULL;
}

hs_stream *hs_input_open(const char *name, int channels, double rate, bool sink_monitor, hs_input_fn got, void *ctx,
                         char *err, size_t errlen)
{
    hs_pipewire_available(err, errlen);
    return NULL;
}

void hs_stream_set_active(hs_stream *s, bool active) {}
bool hs_stream_streaming(hs_stream *s) { return false; }
uint64_t hs_stream_cycles(hs_stream *s) { return 0; }
void hs_stream_close(hs_stream *s) {}

#endif
